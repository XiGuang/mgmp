// mgmp_net.cpp -- Winsock TCP transport. See mgmp_net.h for the design rule.

#include "mgmp_net.h"
#include "mgmp_steam.h"
#include "mgmp_log.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <cstdio>
#include <deque>
#include <vector>

#pragma comment(lib, "ws2_32.lib")

namespace mgmp {
namespace {

// The receive queue. Fixed capacity, no allocation on the receive path.
// 256 messages is far more than a turn can produce -- run E's whole 15-turn
// battle was 49 actions -- so overflow means the game thread has stopped
// draining, which is a bug worth counting rather than growing a buffer for.
// A House checkpoint can be followed by one record per live cat before
// the game thread finishes reloading.
constexpr uint32_t kQueueCap = kMaxHouseCats + 256;
// SAVEFILE and a few other messages own variable-size buffers. Bound their
// aggregate wire size independently of the number of small input messages.
constexpr uint32_t kMaxQueuedBytes = 4u * kMaxSaveBytes;

// A save can use the entire SAVEFILE limit plus its header and envelope.
constexpr uint32_t kMaxFrame = kMaxSaveBytes + 256;
static_assert(kMaxFrame <= kMaxPayload, "frame cap must fit the protocol cap");

// One connection. On the host there is one per client and `id` is that client's
// peer id; on a client there is exactly one, links[0], and it is the host.
//
// Each link owns a receive thread for its whole lifetime, rather than one thread
// select()ing over all of them. Three sockets do not justify a readiness loop,
// and a thread per link keeps the per-link byte stream strictly ordered with no
// interleaving logic to get wrong -- which matters because the relay runs on
// this thread.
// Per-peer outbound queue cap. If a stalled client falls 8 MiB behind, we drop
// that link rather than growing memory unboundedly or blocking other peers.
constexpr size_t kMaxSendQueueBytes = 8u << 20;

// Steam accepts a send before the other game has queued it. Cover CONTROL,
// ACTION and HASH together, in one ordered sequence per direction per Steam
// connection. Two identical casts are distinct. Replaying a lost receipt
// never repeats either cast. The outer Steam wire checks both session epochs.
constexpr uint8_t kBattleData = 0xfc, kBattleReceipt = 0xfd;
constexpr size_t kBattleWindow = 128;
constexpr uint32_t kBattlePrefix = 5; // tag + little-endian sequence
bool battle_frame(uint8_t type) {
    return type==MSG_CONTROL || type==MSG_ACTION || type==MSG_HASH;
}
struct BattleDelivery {
    uint32_t sent=0, confirmed=0, received=0;
    uint64_t last_progress=0, last_retry=0;
    bool receipt_due=false;
    std::deque<std::vector<uint8_t>> unconfirmed;
};

struct Link {
    bool          steam_link = false;
    SOCKET        sock   = INVALID_SOCKET;
    HANDLE        thread = nullptr;
    uint8_t       id     = kNoPeer;
    volatile LONG live   = 0;
    volatile LONG admitted = 0;  // host side: pending 0, accepted 1, refused -1
    volatile LONG hello_seen = 0;
    uint64_t      connection = 0;
    ULONGLONG     connected_at = 0;

    CRITICAL_SECTION     send_cs{};
    bool                 send_cs_ready = false;
    HANDLE               send_event    = nullptr;
    HANDLE               send_thread   = nullptr;
    volatile LONG        send_stop     = 0;
    std::vector<uint8_t> send_buf;
    BattleDelivery battle; // outbound state protected by send_cs
};

struct State {
    NetRole  role  = NetRole::None;
    volatile LONG state = (LONG)NetState::Idle;

    SOCKET   listener = INVALID_SOCKET;
    uint8_t  player_limit = kMaxPeers;
    uint64_t next_connection = 0;
    uint64_t hello_connection[kMaxPeers]{};

    Link     links[kMaxPeers];
    uint8_t  self     = kNoPeer;     // our own peer id; kHostPeer on the host

    HANDLE   accept_thread  = nullptr;
    HANDLE   connect_thread = nullptr;
    SOCKET   dial_sock      = INVALID_SOCKET;
    char     dial_addr[128] = {};
    uint16_t dial_port      = 0;
    volatile LONG stop = 0;

    CRITICAL_SECTION cs;
    bool     cs_ready = false;

    NetMsg   queue[kQueueCap];
    uint32_t wire_bytes[kQueueCap]{}, queued_bytes = 0;
    uint32_t head = 0, count = 0;

    // Membership, host-side. Rebroadcast to everyone whenever it changes.
    PeersMsg roster;
    bool     roster_valid = false;

    char     error[256] = {};
    NetStats stats;

    bool     wsa_up = false;
};

State g;

bool admitted(Link& link) { return InterlockedCompareExchange(&link.admitted,0,0) == 1; }

void begin_connection(Link& link) {
    link.connection = ++g.next_connection;
    link.connected_at = GetTickCount64();
    InterlockedExchange(&link.hello_seen, 0);
    InterlockedExchange(&link.admitted, g.role == NetRole::Host ? 0 : 1);
}

// A transport connection is not a seat in the game. Before the session has
// checked the build, resources and game mode, only negotiation may pass.
bool may_receive(Link& link, uint8_t type) {
    if (g.role == NetRole::Client) return true;
    // Reject host-authored state at the transport boundary, including while
    // playing. Choices, drag moves, furniture, phase ACKs and draft picks
    // really do travel from a guest, even in a host-authoritative campaign.
    switch (type) {
        case MSG_PEERS: case MSG_SAVEFILE: case MSG_WELCOME: case MSG_HOSTLEFT:
        case MSG_ENTERNODE: case MSG_CATDATA: case MSG_INVENTORY: case MSG_RUNHIST:
        case MSG_HOUSE_BASELINE: case MSG_HOUSE_POSE: case MSG_HOUSE_PREP:
        case MSG_HOUSE_GRAB_RESP: case MSG_HOUSE_DROP_RESP:
        case MSG_HOUSE_INTERSTITIALS: case MSG_DRAFT_STATE: return false;
        default: break;
    }
    if (type == MSG_HELLO) return InterlockedExchange(&link.hello_seen,1) == 0;
    return type == MSG_REFUSE || admitted(link);
}

bool may_send(Link& link, uint8_t type) {
    return admitted(link) || type == MSG_HELLO || type == MSG_REFUSE;
}

void set_state(NetState s) { InterlockedExchange(&g.state, (LONG)s); }

void fail(const char* what, int err) {
    _snprintf_s(g.error, sizeof(g.error), _TRUNCATE, "%s failed (WSA %d)", what, err);
    set_state(NetState::Failed);
    log_line("NET", "!! %s", g.error);
}

bool wsa_init() {
    if (g.wsa_up) return true;
    WSADATA wsa{};
    int rc = WSAStartup(MAKEWORD(2, 2), &wsa);
    if (rc != 0) { fail("WSAStartup", rc); return false; }
    g.wsa_up = true;
    return true;
}

bool replaceable_house_sample(uint8_t type) {
    return type == MSG_HOUSE_CURSOR || type == MSG_HOUSE_DRAG_MOVE;
}

bool same_house_stream(const NetMsg& queued, const NetMsg& incoming) {
    if (queued.type != incoming.type || queued.from != incoming.from) return false;
    if (incoming.type == MSG_HOUSE_CURSOR)
        return queued.house_cursor.generation == incoming.house_cursor.generation;
    const auto& a = queued.house_drag_move;
    const auto& b = incoming.house_drag_move;
    return a.generation == b.generation && a.cat_id == b.cat_id &&
           a.capture_id == b.capture_id;
}

bool queue_push(const NetMsg& m, uint32_t bytes = 0) {
    EnterCriticalSection(&g.cs);
    g.stats.bytes_received += bytes;
    if (replaceable_house_sample(m.type)) {
        // Keep motion on its original side of reliable control messages.
        for (uint32_t i = g.count; i > 0; --i) {
            auto& queued = g.queue[(g.head + i - 1) % kQueueCap];
            if (!replaceable_house_sample(queued.type)) break;
            if (!same_house_stream(queued, m)) continue;
            if (m.type == MSG_HOUSE_CURSOR ||
                m.house_drag_move.seq > queued.house_drag_move.seq)
                queued = m;
            ++g.stats.received;
            ++g.stats.house_samples_coalesced;
            LeaveCriticalSection(&g.cs);
            return true;
        }
    }
    if (g.count >= kQueueCap || bytes > kMaxQueuedBytes - g.queued_bytes) {
        // Drop the newest rather than the oldest. Losing the oldest would
        // reorder the action stream, and an out-of-order ACTION is a desync;
        // a dropped one is at least detectable as a stall at the turn barrier.
        ++g.stats.dropped;
        LeaveCriticalSection(&g.cs);
        // The frame is ours by the time it reaches here, so dropping it means
        // freeing it -- a dropped SAVEFILE that leaked would be 45 KB gone with
        // nothing to say so.
        NetMsg dead = m;
        net_msg_release(dead);
        return false;
    }
    const auto tail = (g.head + g.count) % kQueueCap;
    g.queue[tail] = m;
    g.wire_bytes[tail] = bytes;
    g.queued_bytes += bytes;
    ++g.count;
    ++g.stats.received;
    LeaveCriticalSection(&g.cs);
    return true;
}

// --- link table -------------------------------------------------------------
//
// Live flags are published atomically. Membership snapshots and admission
// decisions are serialized with g.cs. Only the sender touches blocking send().

int link_slot_of(uint8_t peer) {
    for (int i = 0; i < kMaxPeers; ++i)
        if (InterlockedCompareExchange(&g.links[i].live, 0, 0) && g.links[i].id == peer)
            return i;
    return -1;
}

int free_link_slot() {
    for (int i = 0; i < kMaxPeers; ++i)
        if (!InterlockedCompareExchange(&g.links[i].live, 0, 0)) return i;
    return -1;
}

const char* wsa_err_name(int e) {
    switch (e) {
        case WSAEINTR:        return "WSAEINTR";
        case WSAECONNABORTED: return "WSAECONNABORTED";
        case WSAECONNRESET:   return "WSAECONNRESET";
        case WSAENETRESET:    return "WSAENETRESET";
        case WSAENOTCONN:     return "WSAENOTCONN";
        case WSAESHUTDOWN:    return "WSAESHUTDOWN";
        case WSAETIMEDOUT:    return "WSAETIMEDOUT";
        case WSAECONNREFUSED: return "WSAECONNREFUSED";
        case WSAENETUNREACH:  return "WSAENETUNREACH";
        case WSAEHOSTUNREACH: return "WSAEHOSTUNREACH";
        default:              return nullptr;
    }
}

// Read exactly n bytes, or fail. Returns false on close/error/stop.
bool recv_exact(Link& link, uint8_t* p, uint32_t n, char* reason, size_t reason_cap) {
    uint32_t got = 0;
    while (got < n) {
        if (InterlockedCompareExchange(&g.stop, 0, 0) ||
            InterlockedCompareExchange(&link.send_stop, 0, 0)) {
            if (reason) _snprintf_s(reason, reason_cap, _TRUNCATE, "local shutdown");
            return false;
        }
        // On Winsock shutdown(SD_BOTH) need not wake a pending synchronous
        // recv. A bounded readiness wait also handles a stalled partial frame.
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(link.sock,&readable);
        timeval limit{0,100000};
        const int ready = select(0,&readable,nullptr,nullptr,&limit);
        if (!ready) continue;
        int r = ready < 0 ? SOCKET_ERROR : recv(link.sock, (char*)(p + got), (int)(n - got), 0);
        if (r == 0) {
            if (reason) _snprintf_s(reason, reason_cap, _TRUNCATE, "peer closed connection cleanly (EOF)");
            return false;
        }
        if (r < 0) {
            int e = WSAGetLastError();
            if (e == WSAEINTR) continue;
            const char* name = wsa_err_name(e);
            if (reason) {
                if (name) _snprintf_s(reason, reason_cap, _TRUNCATE, "recv error WSA %d (%s)", e, name);
                else      _snprintf_s(reason, reason_cap, _TRUNCATE, "recv error WSA %d", e);
            }
            return false;
        }
        got += (uint32_t)r;
    }
    return true;
}

bool decode_into(const uint8_t* buf, uint32_t len, NetMsg& m) {
    if (len < 1) return false;
    Reader r(buf, len);
    m.type = r.u8v();
    switch (m.type) {
        case MSG_HELLO:   return dec_hello(r, m.hello);
        case MSG_WELCOME: return dec_welcome(r, m.welcome);
        case MSG_ACTION:  return dec_action(r, m.action);
        case MSG_HASH:    return dec_hash(r, m.hash);
        case MSG_CONTROL: return dec_control(r, m.control);
        case MSG_CURSOR:  return dec_cursor(r, m.cursor);
        case MSG_AIM:     return dec_aim(r, m.aim);
        case MSG_ENTERNODE: return dec_enter_node(r, m.enter_node);
        case MSG_CHOICE:    return dec_choice(r, m.choice);
        case MSG_SAVEFILE: return dec_savefile(r, m.savefile);
        case MSG_EXPEDITION: return dec_expedition(r, m.expedition);
        case MSG_CATDATA:  return dec_catdata(r, m.catdata);
        case MSG_INVENTORY: return dec_inventory(r, m.inventory);
        case MSG_RUNHIST:   return dec_runhist(r, m.runhist);
        case MSG_STATEDUMP: return dec_statedump(r, m.statedump);
        case MSG_NODEHASH:  return dec_nodehash(r, m.nodehash);
        case MSG_HOSTLEFT:  return dec_hostleft(r, m.hostleft);
        case MSG_HOUSE_BASELINE: return dec_house_baseline(r, m.house_baseline);
        case MSG_HOUSE_POSE:     return dec_house_pose(r, m.house_pose);
        case MSG_HOUSE_GRAB_REQ: return dec_house_grab_req(r, m.house_grab_req);
        case MSG_HOUSE_GRAB_RESP:return dec_house_grab_resp(r, m.house_grab_resp);
        case MSG_HOUSE_DRAG_MOVE:return dec_house_drag_move(r, m.house_drag_move);
        case MSG_HOUSE_DROP_REQ: return dec_house_drop_req(r, m.house_drop_req);
        case MSG_HOUSE_DROP_RESP:return dec_house_drop_resp(r, m.house_drop_resp);
        case MSG_HOUSE_CURSOR:   return dec_house_cursor(r, m.house_cursor);
        case MSG_HOUSE_PREP: {
            m.house_prep = (HousePrepMsg*)calloc(1, sizeof(HousePrepMsg));
            if (!m.house_prep) return false;
            if (!dec_house_prep(r, *m.house_prep)) {
                free(m.house_prep);
                m.house_prep = nullptr;
                return false;
            }
            return true;
        }
        case MSG_HOUSE_PHASE:    return dec_house_phase(r, m.house_phase);
        case MSG_HOUSE_INTERSTITIALS: return dec_house_interstitials(r, m.house_interstitials);
        case MSG_HOUSE_POOP_POP: return dec_house_poop_pop(r, m.house_poop_pop);
        case MSG_HOUSE_FURNITURE: return dec_house_furniture(r, m.house_furniture);
        case MSG_HOUSE_PIPE: return dec_house_pipe(r, m.house_pipe);
        case MSG_SCREEN_PING: return dec_screen_ping(r, m.screen_ping);
        case MSG_DRAFT_PICK:  return dec_draft_pick(r, m.draft_pick);
        case MSG_DRAFT_STATE: return dec_draft_state(r, m.draft_state);
        case MSG_PEERS:
            // Only client-bound rosters travel on the wire. A host's
            // single-seat roster is enqueued locally in host_publish_roster.
            return dec_peers(r, m.peers) && m.peers.count >= 2 &&
                   m.peers.ids[0] == kHostPeer && m.peers.you != kHostPeer &&
                   m.peers.ids[m.peers.count - 1] < kMaxPeers;
        case MSG_HALT:    return dec_halt(r, m.halt);
        case MSG_REFUSE:  r.str(m.refuse, sizeof(m.refuse)); return r.ok;
        case MSG_PING:    return true;
        default:          return false;
    }
}

// Direct blocking send for a single unlinked socket (used only for the
// "session is full" REFUSE in accept_thread).
bool send_framed_direct(SOCKET s, uint8_t from, const uint8_t* payload, uint32_t len) {
    if (s == INVALID_SOCKET || len == 0) return false;
    uint32_t n = len + kEnvelopeBytes;
    const char* parts[3] = { (const char*)&n, (const char*)&from, (const char*)payload };
    int         sizes[3] = { 4, (int)kEnvelopeBytes, (int)len };
    for (int i = 0; i < 3; ++i) {
        int off = 0;
        while (off < sizes[i]) {
            int r = send(s, parts[i] + off, sizes[i] - off, 0);
            if (r <= 0) return false;
            off += r;
        }
    }
    return true;
}

// Enqueue one framed message onto a link's non-blocking outbound buffer.
// Never blocks on socket I/O, so a stalled client cannot slow down the game
// thread or any other peer's relay.
bool send_framed_link(Link& l, uint8_t from, const uint8_t* payload, uint32_t len) {
    if (len == 0 || !l.send_cs_ready) return false;
    if (!InterlockedCompareExchange(&l.live, 0, 0)) return false;

    const bool tracked = l.steam_link && battle_frame(*payload);
    const uint32_t n = len + kEnvelopeBytes + (tracked ? kBattlePrefix : 0);
    const size_t total = 4u + size_t(n);

    EnterCriticalSection(&l.send_cs);
    if (!InterlockedCompareExchange(&l.live, 0, 0) || !may_send(l, *payload) ||
        InterlockedCompareExchange(&l.send_stop, 0, 0) ||
        (!l.steam_link && l.sock == INVALID_SOCKET)) {
        LeaveCriticalSection(&l.send_cs);
        return false;
    }
    auto& delivery=l.battle;
    if (tracked && (len>256 || delivery.unconfirmed.size()>=kBattleWindow ||
                    delivery.sent==UINT32_MAX)) {
        InterlockedExchange(&l.send_stop,1);
        LeaveCriticalSection(&l.send_cs);
        log_line("NET","Steam battle delivery window exhausted");
        return false;
    }
    if (l.send_buf.size() + total > kMaxSendQueueBytes) {
        InterlockedExchange(&l.send_stop, 1);
        SOCKET s = l.sock;
        LeaveCriticalSection(&l.send_cs);
        log_line("NET", "!! send queue overflow (>%u B) for peer %u -- closing",
                 (unsigned)kMaxSendQueueBytes, (unsigned)l.id);
        if (s != INVALID_SOCKET) shutdown(s, SD_BOTH);
        return false;
    }
    const size_t old = l.send_buf.size();
    l.send_buf.resize(old + total);
    uint8_t* dst = l.send_buf.data() + old;
    std::memcpy(dst, &n, 4);
    dst[4] = from;
    auto* body=dst+4+kEnvelopeBytes;
    if (tracked) {
        ++delivery.sent;
        body[0]=kBattleData;
        std::memcpy(body+1,&delivery.sent,4);
        body+=kBattlePrefix;
    }
    std::memcpy(body,payload,len);
    if (tracked) {
        if (delivery.unconfirmed.empty())
            delivery.last_progress=delivery.last_retry=GetTickCount64();
        delivery.unconfirmed.emplace_back(dst,dst+total);
    }
    if (l.send_event) SetEvent(l.send_event);
    LeaveCriticalSection(&l.send_cs);

    if (g.cs_ready) {
        EnterCriticalSection(&g.cs);
        ++g.stats.sent;
        g.stats.bytes_sent += n + 4;
        LeaveCriticalSection(&g.cs);
    }
    return true;
}

DWORD WINAPI send_thread_proc(LPVOID param) {
    Link& l = *(Link*)param;
    std::vector<uint8_t> batch;
    for (;;) {
        EnterCriticalSection(&l.send_cs);
        if (!l.send_buf.empty()) {
            batch.swap(l.send_buf);
        }
        const bool stopping = InterlockedCompareExchange(&l.send_stop, 0, 0) != 0 ||
                              InterlockedCompareExchange(&g.stop, 0, 0) != 0;
        // Sample admission with the queue. A REFUSE enqueued just after an
        // empty swap still has to be drained on the next iteration.
        const auto admission = InterlockedCompareExchange(&l.admitted, 0, 0);
        LeaveCriticalSection(&l.send_cs);

        if (!batch.empty()) {
            size_t off = 0;
            bool ok = true;
            while (off < batch.size()) {
                if (InterlockedCompareExchange(&l.send_stop, 0, 0) ||
                    InterlockedCompareExchange(&g.stop, 0, 0)) {
                    ok = false;
                    break;
                }
                const int chunk = (batch.size() - off > 65536u) ? 65536 : (int)(batch.size() - off);
                int r = send(l.sock, (const char*)(batch.data() + off), chunk, 0);
                if (r <= 0) {
                    int e = (r < 0) ? WSAGetLastError() : 0;
                    const char* name = (r < 0) ? wsa_err_name(e) : nullptr;
                    if (name)
                        log_line("NET", "!! send failed for peer %u (r=%d, WSA %d %s) -- closing",
                                 (unsigned)l.id, r, e, name);
                    else
                        log_line("NET", "!! send failed for peer %u (r=%d, WSA %d) -- closing",
                                 (unsigned)l.id, r, e);
                    ok = false;
                    break;
                }
                off += (size_t)r;
            }
            batch.clear();
            if (!ok) {
                InterlockedExchange(&l.send_stop, 1);
                if (l.sock != INVALID_SOCKET) shutdown(l.sock, SD_BOTH);
                break;
            }
            continue;
        }
        if (stopping) break;
        // Drain REFUSE before closing the socket. A silent client should not
        // occupy the last seat in a two-player session forever either.
        if (admission < 0 || (admission == 0 && GetTickCount64()-l.connected_at > 90000)) {
            InterlockedExchange(&l.send_stop, 1);
            break;
        }
        if (l.send_event) WaitForSingleObject(l.send_event, 100);
        else break;
    }
    return 0;
}

// A timeout is diagnostic, not permission to reuse a live worker's socket,
// events or critical section. The worker must stop before they can be freed.
void join_worker(HANDLE& worker, const char* label) {
    if (!worker) return;
    if (WaitForSingleObject(worker, 2500) == WAIT_TIMEOUT) {
        log_line("NET", "!! waiting for %s to exit", label);
        CancelSynchronousIo(worker);
        WaitForSingleObject(worker, INFINITE);
    }
    CloseHandle(worker);
    worker = nullptr;
}

void stop_link_sender(Link& l) {
    InterlockedExchange(&l.send_stop, 1);
    if (l.send_event) SetEvent(l.send_event);
    join_worker(l.send_thread, "send thread");
    if (l.send_event) {
        CloseHandle(l.send_event);
        l.send_event = nullptr;
    }
    if (l.send_cs_ready) {
        EnterCriticalSection(&l.send_cs);
        l.send_buf.clear();
        LeaveCriticalSection(&l.send_cs);
    }
}

// Which messages the host passes on to the other clients.
//
// Only the ones a CLIENT can author and another client needs. Everything else
// is either host-authored and already going to everyone (SAVEFILE, CATDATA,
// INVENTORY, ENTERNODE, PEERS, WELCOME) or strictly point to point (HELLO,
// REFUSE). Relaying a host-authored message would deliver it twice.
bool relayed(uint8_t type) {
    switch (type) {
        case MSG_ACTION:
        case MSG_HASH:
        case MSG_CONTROL:
        case MSG_CURSOR:
        // AIM, like CURSOR, is authored by whichever peer is aiming and is for
        // everyone else to look at.
        case MSG_AIM:
        case MSG_HALT:
        // STATEDUMP is authored by whichever peer hit a desync; in 3-4p every
        // other client needs it too for full diagnostics.
        case MSG_STATEDUMP:
        // NODEHASH is symmetric -- every peer authors its own -- so with more
        // than two players a client's has to reach the other clients, exactly
        // like the per-turn HASH above it.
        case MSG_NODEHASH:
        case MSG_HOUSE_CURSOR:
        case MSG_SCREEN_PING:
        case MSG_CHOICE:
            return true;
        default:
            return false;
    }
}

void host_relay(uint8_t from, const uint8_t* payload, uint32_t len) {
    for (int i = 0; i < kMaxPeers; ++i) {
        Link& l = g.links[i];
        if (!InterlockedCompareExchange(&l.live, 0, 0)) continue;
        if (l.id == from) continue;              // not back to its author
        send_framed_link(l, from, payload, len);
    }
}

// Build the current membership and tell everyone, including ourselves.
//
// Each client gets its own copy because `you` differs; the host queues one
// locally so the session layer learns the membership through exactly the same
// path on both sides rather than by reaching into the transport.
//
// Called on the game thread after a successful HELLO and on the receive
// thread after departure. Serialize them so rosters cannot overtake each other.
void host_publish_roster() {
    if (g.role != NetRole::Host) return;
    EnterCriticalSection(&g.cs);

    PeersMsg roster{};
    roster.ids[roster.count++] = kHostPeer;
    for (uint8_t want = 1; want < kMaxPeers; ++want) {
        for (int i = 0; i < kMaxPeers; ++i) {
            Link& l = g.links[i];
            if (!InterlockedCompareExchange(&l.live, 0, 0) || !admitted(l)) continue;
            if (l.id != want || l.id == kHostPeer) continue;
            roster.ids[roster.count++] = l.id;   // ascending by construction
        }
    }

    g.roster = roster;
    g.roster_valid = true;

    for (int i = 0; i < kMaxPeers; ++i) {
        Link& l = g.links[i];
        if (!InterlockedCompareExchange(&l.live, 0, 0) || !admitted(l)) continue;
        PeersMsg mine = roster;
        mine.you = l.id;
        uint8_t p[64];
        uint32_t n = enc_peers(p, sizeof(p), mine);
        if (n) send_framed_link(l, kHostPeer, p, n);
    }

    NetMsg self{};
    self.type      = MSG_PEERS;
    self.from      = kHostPeer;
    self.peers     = roster;
    self.peers.you = kHostPeer;
    queue_push(self);
    LeaveCriticalSection(&g.cs);
}

// The receive loop for ONE link. Owns that link's socket for its lifetime.
void recv_loop(Link& link) {
    // Sized for MSG_SAVEFILE, which is the only frame that is not a few hundred
    // bytes. Heap rather than stack: a receive thread's stack is not the place
    // for a megabyte, and now there is one of these per peer, so it cannot be
    // `static` any more either.
    uint8_t* buf = (uint8_t*)malloc(kMaxFrame);
    if (!buf) { log_line("NET", "!! could not allocate a receive buffer"); return; }

    char reason[128] = "local shutdown";
    for (;;) {
        if (InterlockedCompareExchange(&g.stop, 0, 0)) {
            _snprintf_s(reason, sizeof(reason), _TRUNCATE, "local shutdown");
            break;
        }

        uint32_t len = 0;
        if (!recv_exact(link, (uint8_t*)&len, 4, reason, sizeof(reason))) break;
        if (len < kEnvelopeBytes || len > kMaxFrame) {
            log_line("NET", "!! bad frame length %u from peer %u -- closing",
                     len, (unsigned)link.id);
            _snprintf_s(reason, sizeof(reason), _TRUNCATE, "bad frame length %u", len);
            break;
        }
        if (!recv_exact(link, buf, len, reason, sizeof(reason))) break;

        uint8_t         from    = buf[0];
        const uint8_t*  payload = buf + kEnvelopeBytes;
        uint32_t        plen    = len - kEnvelopeBytes;
        if (plen == 0) continue;                 // envelope with no message

        // A client may only speak for itself. Believing a forged `from` would
        // let one peer inject another's decisions, so the host overwrites it
        // with the id it handed that socket rather than trusting what arrived.
        if (g.role == NetRole::Host) {
            from = link.id;
            if (!may_receive(link, *payload)) {
                strcpy_s(reason, "client sent an unexpected frame");
                break;
            }
        } else if (from >= kMaxPeers || (from != kHostPeer && !relayed(*payload))) {
            strcpy_s(reason, "invalid frame sender");
            break;
        }

        NetMsg m{};
        if (!decode_into(payload, plen, m)) {
            log_line("NET", "!! undecodable %s frame from peer %u, %u bytes -- closing",
                     msg_name(payload[0]), (unsigned)from, plen);
            _snprintf_s(reason, sizeof(reason), _TRUNCATE, "undecodable %s frame", msg_name(payload[0]));
            break;
        }
        m.from = from;
        m.connection = link.connection;
        if (g.role == NetRole::Host && relayed(m.type))
            host_relay(from, payload, plen);
        if (replaceable_house_sample(m.type)) m.received_ms = GetTickCount64();
        queue_push(m, len + 4);
    }

    free(buf);

    const uint8_t departed = link.id;
    EnterCriticalSection(&g.cs);
    const bool member = admitted(link);
    InterlockedExchange(&link.live, 0);
    LeaveCriticalSection(&g.cs);
    if (link.sock != INVALID_SOCKET) shutdown(link.sock, SD_BOTH);
    stop_link_sender(link);
    if (member && g.role == NetRole::Host && !InterlockedCompareExchange(&g.stop, 0, 0)) {
        NetMsg event{};
        event.type = kNetPeerDisconnected;
        event.from = departed;
        queue_push(event);
    }
    if (link.sock != INVALID_SOCKET) { closesocket(link.sock); link.sock = INVALID_SOCKET; }

    if (!InterlockedCompareExchange(&g.stop, 0, 0)) {
        log_line("NET", "peer %u disconnected (%s)", (unsigned)departed, reason);
        if (g.role == NetRole::Host) {
            // One client leaving is not the end of the session for the others.
            // Whether the RUN can continue is the session layer's call; the
            // transport only reports the membership change.
            if (member) host_publish_roster();
        } else {
            _snprintf_s(g.error, sizeof(g.error), _TRUNCATE, "%s", reason);
            set_state(NetState::Closed);
        }
    }
}

DWORD WINAPI link_thread(LPVOID param) {
    recv_loop(*(Link*)param);
    return 0;
}

void nodelay_on(SOCKET s) {
    // Turn off Nagle. A turn-based game sends one small message and then waits
    // for the reply, which is precisely the pattern Nagle's 200 ms delayed-ACK
    // interaction punishes hardest -- it would add latency to every decision
    // for no throughput gain.
    BOOL nodelay = TRUE;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*)&nodelay, sizeof(nodelay));
    const DWORD send_timeout_ms = 2000;
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&send_timeout_ms),
               sizeof(send_timeout_ms));
}

bool start_link(int slot, SOCKET s, uint8_t id) {
    Link& l = g.links[slot];
    // Reap a previous link's exited thread handle if this slot is being reused.
    join_worker(l.thread, "previous receive thread");
    l.sock = s;
    l.id   = id;
    InterlockedExchange(&l.send_stop, 0);
    if (l.send_cs_ready) {
        EnterCriticalSection(&l.send_cs);
        l.send_buf.clear();
        LeaveCriticalSection(&l.send_cs);
    }
    l.send_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!l.send_event) {
        closesocket(s);
        l.sock = INVALID_SOCKET;
        fail("CreateEvent", (int)GetLastError());
        return false;
    }
    nodelay_on(s);
    begin_connection(l);
    InterlockedExchange(&l.live, 1);
    l.send_thread = CreateThread(nullptr, 0, send_thread_proc, &l, 0, nullptr);
    if (!l.send_thread) {
        InterlockedExchange(&l.live, 0);
        CloseHandle(l.send_event);
        l.send_event = nullptr;
        closesocket(s);
        l.sock = INVALID_SOCKET;
        fail("CreateThread(send)", (int)GetLastError());
        return false;
    }
    l.thread = CreateThread(nullptr, 0, link_thread, &l, 0, nullptr);
    if (!l.thread) {
        InterlockedExchange(&l.live, 0);
        stop_link_sender(l);
        closesocket(s);
        l.sock = INVALID_SOCKET;
        fail("CreateThread", (int)GetLastError());
        return false;
    }
    return true;
}

DWORD WINAPI accept_thread(LPVOID) {
    set_state(NetState::Listening);
    log_line("NET", "listening for up to %u peer(s) on the host", (unsigned)(g.player_limit - 1));

    for (;;) {
        if (InterlockedCompareExchange(&g.stop, 0, 0)) break;

        SOCKET c = accept(g.listener, nullptr, nullptr);
        if (c == INVALID_SOCKET) {
            if (!InterlockedCompareExchange(&g.stop, 0, 0))
                fail("accept", WSAGetLastError());
            break;
        }

        // Lowest free id rather than a monotonic counter, so an id is always
        // below kMaxPeers and every per-peer table in the mod can be a flat
        // array indexed by it. Reuse is safe because the roster is republished
        // on every membership change, and because position -- not id -- is what
        // the control split is derived from.
        uint8_t id = kNoPeer;
        for (uint8_t cand = kHostPeer + 1; cand < g.player_limit; ++cand) {
            if (link_slot_of(cand) < 0) { id = cand; break; }
        }

        int slot = free_link_slot();
        if (slot < 0 || id == kNoPeer) {
            // Refuse politely rather than dropping the socket: a player who
            // turns up to a full session should be told, not left staring at a
            // connect that appears to succeed and then does nothing.
            uint8_t p[128];
            uint32_t n = enc_refuse(p, sizeof(p), "session is full");
            if (n) send_framed_direct(c, kHostPeer, p, n);
            log_line("NET", "!! refused a connection -- the session already has "
                            "%u peer(s), the maximum", (unsigned)g.player_limit);
            closesocket(c);
            continue;
        }

        if (!start_link(slot, c, id)) continue;

        log_line("NET", "peer %u connected", (unsigned)id);
        set_state(NetState::Connected);
    }
    return 0;
}

void ensure_cs() {
    if (!g.cs_ready) { InitializeCriticalSection(&g.cs); g.cs_ready = true; }
    for (int i = 0; i < kMaxPeers; ++i) {
        if (!g.links[i].send_cs_ready) {
            InitializeCriticalSection(&g.links[i].send_cs);
            g.links[i].send_cs_ready = true;
        }
    }
}

DWORD WINAPI connect_thread_proc(LPVOID) {
    char port_str[16];
    _snprintf_s(port_str, sizeof(port_str), _TRUNCATE, "%u", (unsigned)g.dial_port);

    addrinfo hints{};
    hints.ai_family   = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    addrinfo* res = nullptr;
    int rc = getaddrinfo(g.dial_addr, port_str, &hints, &res);
    if (rc != 0 || !res) {
        if (!InterlockedCompareExchange(&g.stop, 0, 0)) {
            _snprintf_s(g.error, sizeof(g.error), _TRUNCATE,
                        "could not resolve '%s' (WSA %d)", g.dial_addr, rc);
            set_state(NetState::Failed);
            log_line("NET", "!! %s", g.error);
        }
        return 0;
    }

    SOCKET connected = INVALID_SOCKET;
    int last_err = 0;
    for (addrinfo* ai = res; ai; ai = ai->ai_next) {
        if (InterlockedCompareExchange(&g.stop, 0, 0)) break;
        SOCKET s = WSASocketW(ai->ai_family,ai->ai_socktype,ai->ai_protocol,nullptr,0,
                              WSA_FLAG_OVERLAPPED|WSA_FLAG_NO_HANDLE_INHERIT);
        if (s == INVALID_SOCKET) { last_err = WSAGetLastError(); continue; }

        EnterCriticalSection(&g.cs);
        if (InterlockedCompareExchange(&g.stop, 0, 0)) {
            LeaveCriticalSection(&g.cs);
            closesocket(s);
            break;
        }
        g.dial_sock = s;
        LeaveCriticalSection(&g.cs);

        if (connect(s, ai->ai_addr, (int)ai->ai_addrlen) == 0) {
            EnterCriticalSection(&g.cs);
            g.dial_sock = INVALID_SOCKET;
            LeaveCriticalSection(&g.cs);
            connected = s;
            break;
        }
        last_err = WSAGetLastError();
        EnterCriticalSection(&g.cs);
        if (g.dial_sock == s) {
            g.dial_sock = INVALID_SOCKET;
            closesocket(s);
        }
        LeaveCriticalSection(&g.cs);
    }
    freeaddrinfo(res);

    if (InterlockedCompareExchange(&g.stop, 0, 0)) {
        if (connected != INVALID_SOCKET) closesocket(connected);
        return 0;
    }
    if (connected == INVALID_SOCKET) {
        fail("connect", last_err);
        return 0;
    }

    if (start_link(0, connected, kHostPeer)) {
        // Connected promises that the first HELLO can be queued immediately.
        InterlockedCompareExchange(&g.state,(LONG)NetState::Connected,(LONG)NetState::Connecting);
        log_line("NET", "connected");
    }
    return 0;
}

} // namespace

// ---------------------------------------------------------------------------

bool net_steam_start(bool host, uint64_t friend_id, const char* room_code) {
    if (g.role != NetRole::None) return false;
    if (room_code && (friend_id || host != !room_code[0])) {
        strcpy_s(g.error, "Enter a room code first.");
        set_state(NetState::Failed);
        return false;
    }
    if (const char* error = room_code ? steam::start_room(room_code)
                                       : steam::start(host, friend_id)) {
        strcpy_s(g.error, error);
        set_state(NetState::Failed);
        return false;
    }
    ensure_cs();
    g.error[0] = 0;
    g.role = host ? NetRole::Host : NetRole::Client;
    g.self = host ? kHostPeer : kNoPeer;
    auto& link = g.links[0];
    link.id = host ? 1 : kHostPeer;
    link.steam_link = true;
    link.battle = {};
    begin_connection(link);
    InterlockedExchange(&link.send_stop, 0);
    InterlockedExchange(&g.stop, 0);
    set_state(NetState::Connecting);
    return true;
}

// A single authenticated remote peer. Never trust the envelope sender ID.
// We use the same frame decoder, send queue and membership messages as TCP.
static bool steam_frame(const uint8_t* frame, uint32_t n) {
    if (n <= kEnvelopeBytes || n > kMaxFrame) return false;
    auto data = frame + kEnvelopeBytes;
    auto& link=g.links[0];
    auto& delivery=link.battle;
    if (!may_receive(link,*data) || battle_frame(*data)) return false;
    uint32_t length=n-kEnvelopeBytes;
    const bool tracked=*data==kBattleData;
    if (tracked || *data==kBattleReceipt) {
        if (length<kBattlePrefix || !admitted(link)) return false;
        uint32_t seq;
        std::memcpy(&seq,data+1,4);
        length-=kBattlePrefix;
        data+=kBattlePrefix;
        if (!tracked) {
            if (length) return false;
            EnterCriticalSection(&link.send_cs);
            const bool valid=seq<=delivery.sent;
            if (valid && seq>delivery.confirmed) {
                while (delivery.confirmed<seq) {
                    delivery.unconfirmed.pop_front();
                    ++delivery.confirmed;
                }
                delivery.last_progress=GetTickCount64();
            }
            LeaveCriticalSection(&link.send_cs);
            return valid;
        }
        if (!seq || !length || length>256 || !battle_frame(*data)) return false;
        // Go-back-N: never deliver a later end-turn or hash past a gap.
        // Re-ack duplicates even if the sender has nothing else to send.
        delivery.receipt_due=true;
        if (seq<=delivery.received || seq-delivery.received!=1) return true;
    }
    NetMsg msg{};
    if (!decode_into(data, length, msg)) return false;
    msg.from = g.links[0].id;
    msg.connection = g.links[0].connection;
    if (replaceable_house_sample(msg.type)) msg.received_ms = GetTickCount64();
    if (queue_push(msg,n+4) && tracked) ++delivery.received;
    return true;
}

// Called on the game thread under send_cs, including idle polls. Receipts
// use the ordinary stream but never require a receipt of their own.
static const char* steam_delivery_tick(Link& link) {
    auto& d=link.battle;
    auto& buf=link.send_buf;
    if (d.receipt_due) {
        constexpr uint32_t n=kEnvelopeBytes+kBattlePrefix;
        if (buf.size()+4+n>kMaxSendQueueBytes) return "Steam receipt queue full";
        const auto pos=buf.size();
        buf.resize(pos+4+n);
        auto* p=buf.data()+pos;
        std::memcpy(p,&n,4);
        p[4]=g.self;
        p[4+kEnvelopeBytes]=kBattleReceipt;
        std::memcpy(p+5+kEnvelopeBytes,&d.received,4);
        d.receipt_due=false;
    }
    if (d.unconfirmed.empty()) return nullptr;
    const auto now=GetTickCount64();
    if (now-d.last_progress>=45000) return "Steam battle acknowledgement timed out";
    if (now-d.last_retry<750) return nullptr;
    d.last_retry=now;
    log_line("NET","Steam battle retry seq=%u..%u received=%u",d.confirmed+1,d.sent,d.received);
    for (const auto& bytes:d.unconfirmed) {
        if (buf.size()+bytes.size()>kMaxSendQueueBytes) return "Steam retry queue full";
        buf.insert(buf.end(),bytes.begin(),bytes.end());
    }
    return nullptr;
}

void net_steam_pump() {
    steam::drain_closing_channels(GetTickCount64());
    if (!steam::active()) return;
    auto& link = g.links[0];
    const char* error = steam::pump(steam_frame);
    if (!error && steam::ready() && net_state() == NetState::Connecting) {
        InterlockedExchange(&link.live, 1);
        set_state(NetState::Connected);
        link.connected_at = GetTickCount64();
    }
    if (!error && InterlockedCompareExchange(&link.send_stop, 0, 0))
        error = "Steam link closed";
    if (!error && steam::ready()) {
        EnterCriticalSection(&link.send_cs);
        size_t sent = 0;
        auto& buf = link.send_buf;
        error = steam_delivery_tick(link);
        if (!error) error = steam::flush(buf.data(), buf.size(), sent);
        if (sent) buf.erase(buf.begin(), buf.begin() + sent);
        if (!error && buf.empty() && InterlockedCompareExchange(&link.admitted,0,0) < 0)
            error = "Steam handshake rejected";
        if (!error && !admitted(link) && GetTickCount64()-link.connected_at > 90000)
            error = "Steam handshake timed out";
        LeaveCriticalSection(&link.send_cs);
    }
    if (error) {
        InterlockedExchange(&link.live, 0);
        strcpy_s(g.error, error);
        log_line("NET", "%s", error);
        steam::stop(true);
        g.roster_valid = false;
        set_state(NetState::Failed);
    }
}

bool net_host(uint16_t port, bool loopback_only, bool two_players) {
    if (g.role != NetRole::None) return false;
    ensure_cs();
    g.player_limit = two_players ? 2 : kMaxPeers;
    g.error[0] = 0;
    if (!wsa_init()) return false;

    // A child with an inherited listener can keep a blocking accept alive
    // after the host closes its handle. Never share a game socket implicitly.
    g.listener = WSASocketW(AF_INET,SOCK_STREAM,IPPROTO_TCP,nullptr,0,
                            WSA_FLAG_OVERLAPPED|WSA_FLAG_NO_HANDLE_INHERIT);
    if (g.listener == INVALID_SOCKET) { fail("socket", WSAGetLastError()); return false; }

    // SO_REUSEADDR so a crashed session's TIME_WAIT does not lock the port for
    // the next run. During desync hunting the game gets restarted constantly.
    BOOL reuse = TRUE;
    setsockopt(g.listener, SOL_SOCKET, SO_REUSEADDR, (const char*)&reuse, sizeof(reuse));

    sockaddr_in a{};
    a.sin_family      = AF_INET;
    a.sin_addr.s_addr = htonl(loopback_only ? INADDR_LOOPBACK : INADDR_ANY);
    a.sin_port        = htons(port);
    if (bind(g.listener, (sockaddr*)&a, sizeof(a)) == SOCKET_ERROR) {
        fail("bind", WSAGetLastError()); closesocket(g.listener);
        g.listener = INVALID_SOCKET; return false;
    }
    if (listen(g.listener, kMaxPeers) == SOCKET_ERROR) {
        fail("listen", WSAGetLastError()); closesocket(g.listener);
        g.listener = INVALID_SOCKET; return false;
    }

    g.role = NetRole::Host;
    g.self = kHostPeer;
    log_line("NET", "hosting on port %u", (unsigned)port);

    InterlockedExchange(&g.stop, 0);
    set_state(NetState::Listening);
    g.accept_thread = CreateThread(nullptr, 0, accept_thread, nullptr, 0, nullptr);
    if (!g.accept_thread) { fail("CreateThread", (int)GetLastError()); return false; }
    return true;
}

bool net_join(const char* addr, uint16_t port) {
    if (g.role != NetRole::None) return false;
    if (!addr || !addr[0]) {
        _snprintf_s(g.error, sizeof(g.error), _TRUNCATE, "empty address");
        set_state(NetState::Failed);
        log_line("NET", "!! %s", g.error);
        return false;
    }
    ensure_cs();
    g.error[0] = 0;
    if (!wsa_init()) return false;

    _snprintf_s(g.dial_addr, sizeof(g.dial_addr), _TRUNCATE, "%s", addr);
    g.dial_port = port;
    g.dial_sock = INVALID_SOCKET;

    g.role = NetRole::Client;
    g.self = kNoPeer;
    InterlockedExchange(&g.stop, 0);
    set_state(NetState::Connecting);
    log_line("NET", "connecting to %s:%u (async)", g.dial_addr, (unsigned)port);

    g.connect_thread = CreateThread(nullptr, 0, connect_thread_proc, nullptr, 0, nullptr);
    if (!g.connect_thread) {
        fail("CreateThread(connect)", (int)GetLastError());
        g.role = NetRole::None;
        return false;
    }
    return true;
}

// The transport learns our own id from the same PEERS message the session layer
// sees; net_poll calls this so the two can never disagree.
void net_note_self(uint8_t id) { g.self = id; }
uint8_t net_self() { return g.self; }
static PeersMsg membership() {
    if (!g.cs_ready) return {};
    EnterCriticalSection(&g.cs);
    const auto value = g.roster_valid ? g.roster : PeersMsg{};
    LeaveCriticalSection(&g.cs);
    return value;
}
uint8_t net_peer_count() { return membership().count; }

bool net_link_active(uint8_t peer) {
    if (!g.cs_ready || !net_active() || peer >= kMaxPeers) return false;
    EnterCriticalSection(&g.cs);
    const int slot = link_slot_of(peer);
    const bool live = slot >= 0 && admitted(g.links[slot]) &&
                      !InterlockedCompareExchange(&g.links[slot].send_stop, 0, 0);
    LeaveCriticalSection(&g.cs);
    return live;
}

// Our INDEX in the sorted membership list, not our id.
//
// The two can differ once someone has disconnected. Until that id is reused a
// session that loses peer 1 keeps ids {0,2,3} while the positions stay {0,1,2}.
// The control split is computed from position precisely so that the departure
// of one player does not silently hand another player somebody else's cats.
uint8_t net_peer_pos() {
    const auto roster = membership();
    for (uint8_t i = 0; i < roster.count; ++i)
        if (roster.ids[i] == g.self) return i;
    return 0;
}

bool net_peer_ids(uint8_t* out, uint8_t cap) {
    const auto roster = membership();
    if (!roster.count || !out) return false;
    for (uint8_t i = 0; i < roster.count && i < cap; ++i) out[i] = roster.ids[i];
    return true;
}

void net_shutdown() {
    if (g.role == NetRole::None && !g.cs_ready && !g.wsa_up) return;
    // Runtime disconnect closes the channel before teardown. On process
    // detach do not enter Steam under the loader lock.
    steam::stop(false);
    g.links[0].steam_link = false;
    InterlockedExchange(&g.stop, 1);

    // Abort any in-progress async connect().
    if (g.cs_ready) {
        EnterCriticalSection(&g.cs);
        if (g.dial_sock != INVALID_SOCKET) {
            closesocket(g.dial_sock);
            g.dial_sock = INVALID_SOCKET;
        }
        LeaveCriticalSection(&g.cs);
    }

    // Stop new connections before touching individual link state. Receive
    // workers observe g.stop on every bounded wait and own their sender.
    if (g.listener != INVALID_SOCKET) { closesocket(g.listener); g.listener = INVALID_SOCKET; }
    join_worker(g.connect_thread, "connect thread");
    join_worker(g.accept_thread, "accept thread");
    for (int i = 0; i < kMaxPeers; ++i) {
        Link& l = g.links[i];
        join_worker(l.thread, "receive thread");
        stop_link_sender(l);
        if (l.sock != INVALID_SOCKET) { closesocket(l.sock); l.sock = INVALID_SOCKET; }
        InterlockedExchange(&l.live, 0);
    }

    NetStats s = net_stats();
    log_line("NET", "closed: %u sent / %u received / %u dropped, %llu B out / %llu B in",
             s.sent, s.received, s.dropped,
             (unsigned long long)s.bytes_sent, (unsigned long long)s.bytes_received);

    // Anything still queued is ours to free.
    if (g.cs_ready) {
        EnterCriticalSection(&g.cs);
        while (g.count) {
            net_msg_release(g.queue[g.head]);
            g.queue[g.head].type = 0;
            g.head = (g.head + 1) % kQueueCap;
            --g.count;
        }
        g.queued_bytes = 0;
        LeaveCriticalSection(&g.cs);
    }

    for (int i = 0; i < kMaxPeers; ++i) {
        if (g.links[i].send_cs_ready) {
            DeleteCriticalSection(&g.links[i].send_cs);
            g.links[i].send_cs_ready = false;
        }
    }
    if (g.cs_ready) { DeleteCriticalSection(&g.cs); g.cs_ready = false; }
    if (g.wsa_up)   { WSACleanup(); g.wsa_up = false; }

    g.role = NetRole::None;
    g.self = kNoPeer;
    g.roster_valid = false;
    g.stats = {};
    set_state(NetState::Idle);
}

NetState    net_state() { return (NetState)InterlockedCompareExchange(&g.state, 0, 0); }
NetRole     net_role()  { return g.role; }
const char* net_error() { return g.error; }

bool net_active() {
    if (g.role == NetRole::None) return false;
    NetState s = net_state();
    return s != NetState::Failed && s != NetState::Closed && s != NetState::Idle;
}

// Send to everyone we are connected to.
//
// On a client that is one socket, the host, and this is the old behaviour
// unchanged. On the host it is every live client -- which is what makes every
// existing host-authored call site (SAVEFILE, CATDATA, INVENTORY, ENTERNODE,
// HASH, CONTROL) reach all the players without any of them being edited.
//
// Returns true if it reached at least one peer. A host with no clients yet
// returns false, which every caller already treats as "nothing sent".
bool net_send(const uint8_t* payload, uint32_t len) {
    if (len == 0) return false;
    bool any = false, failed = false;
    for (int i = 0; i < kMaxPeers; ++i) {
        Link& l = g.links[i];
        if (!InterlockedCompareExchange(&l.live, 0, 0)) continue;
        if (!may_send(l, *payload)) continue;
        if (send_framed_link(l, g.self, payload, len)) any = true;
        else failed = true;
    }
    if (failed) log_line("NET", "!! send enqueue failed");
    return any;
}

void net_disconnect_peer(uint8_t peer, uint64_t connection) {
    if (g.role != NetRole::Host) return;
    EnterCriticalSection(&g.cs);
    const int slot = link_slot_of(peer);
    if (slot >= 0 && (!connection || g.links[slot].connection == connection)) {
        log_line("NET", "disconnecting peer %u locally", (unsigned)peer);
        InterlockedExchange(&g.links[slot].send_stop, 1);
    }
    LeaveCriticalSection(&g.cs);
}

bool net_send_peer(uint8_t peer, const uint8_t* payload, uint32_t len) {
    int slot = link_slot_of(peer);
    if (slot < 0) return false;
    return send_framed_link(g.links[slot], g.self, payload, len);
}

bool net_send_expedition(const ExpeditionMsg& m) {
    if (!expedition_valid(m) || net_peer_count() != 2) return false;
    const bool host = g.role == NetRole::Host;
    if (!expedition_allowed(m.op, host)) return false;
    const auto extra = expedition_payload(m.op) ? m.size[0] :
                       m.op == ExpeditionOp::Offer ? m.size[0] + m.size[1] :
                       m.op == ExpeditionOp::Return ? sizeof(m.worn) : 0;
    std::vector<uint8_t> p(64 + extra);
    const auto n = enc_expedition(p.data(), uint32_t(p.size()), m);
    return n && net_send_peer(host ? 1 : kHostPeer, p.data(), n);
}

// Every encoder writes into a stack buffer and hands the result to net_send.
// 512 bytes covers every phase-4 message; RUNSTATE will need its own path.
#define MGMP_SEND_WITH(encoder, arg)                       \
    uint8_t p[512];                                        \
    uint32_t n = encoder(p, sizeof(p), arg);               \
    return n && net_send(p, n)

bool net_send_hello  (const Hello& h)     { MGMP_SEND_WITH(enc_hello,   h); }
bool net_send_welcome(const Welcome& w)   { MGMP_SEND_WITH(enc_welcome, w); }
bool net_send_action (const ActionMsg& a) { MGMP_SEND_WITH(enc_action,  a); }
bool net_send_hash   (const HashMsg& h)   { MGMP_SEND_WITH(enc_hash,    h); }
bool net_send_halt   (const HaltMsg& h)   { MGMP_SEND_WITH(enc_halt,    h); }
bool net_send_control(const ControlMsg& c) { MGMP_SEND_WITH(enc_control, c); }
bool net_send_cursor (const CursorMsg& c)  { MGMP_SEND_WITH(enc_cursor,  c); }
bool net_send_aim    (const AimMsg& m)     { MGMP_SEND_WITH(enc_aim,     m); }
bool net_send_enter_node(const EnterNodeMsg& m) { MGMP_SEND_WITH(enc_enter_node, m); }
bool net_send_choice(const ChoiceMsg& m) { MGMP_SEND_WITH(enc_choice, m); }
bool net_send_nodehash(const NodeHashMsg& m) { MGMP_SEND_WITH(enc_nodehash, m); }
// Not in relayed() above: host-authored, so net_send already reaches every
// client and a relay would deliver it twice.
bool net_send_hostleft(const HostLeftMsg& m) { MGMP_SEND_WITH(enc_hostleft, m); }
bool net_send_refuse (const char* reason) { MGMP_SEND_WITH(enc_refuse,  reason); }

#undef MGMP_SEND_WITH

bool net_send_hello_to(uint8_t peer, const Hello& h) {
    uint8_t p[512];
    uint32_t n = enc_hello(p, sizeof(p), h);
    return n && net_send_peer(peer, p, n);
}

// To one peer, for replaying a battle already under way to a joiner. A
// broadcast would re-inject decisions into peers that already applied them --
// pend_take cannot tell a replay from a live decision, correctly, because
// there is no difference except who still needs it.
bool net_send_action_to(uint8_t peer, const ActionMsg& a) {
    uint8_t p[512];
    uint32_t n = enc_action(p, sizeof(p), a);
    return n && net_send_peer(peer, p, n);
}

bool net_send_control_from(uint8_t to_peer, uint8_t from_peer, const ControlMsg& c) {
    int slot = link_slot_of(to_peer);
    if (slot < 0) return false;
    uint8_t p[512];
    uint32_t n = enc_control(p, sizeof(p), c);
    return n && send_framed_link(g.links[slot], from_peer, p, n);
}

// To one peer: telling a joiner where the run is standing. A broadcast would
// re-drive peers that are already in that node back into it.
bool net_send_enter_node_to(uint8_t peer, const EnterNodeMsg& m) {
    uint8_t p[512];
    uint32_t n = enc_enter_node(p, sizeof(p), m);
    return n && net_send_peer(peer, p, n);
}

bool net_send_welcome_to(uint8_t peer, const Welcome& w) {
    if (g.role != NetRole::Host || !peer || peer >= kMaxPeers) return false;
    uint8_t p[512];
    uint32_t n = enc_welcome(p, sizeof(p), w);
    if (!n) return false;
    bool ok = false;
    EnterCriticalSection(&g.cs);
    const auto slot = link_slot_of(peer);
    if (slot >= 0) {
        auto& l = g.links[slot];
        // A disconnected socket can leave its HELLO in the queue. Do not
        // let it admit a new owner of the same numeric player ID.
        EnterCriticalSection(&l.send_cs);
        if (l.connection == g.hello_connection[peer] &&
            InterlockedCompareExchange(&l.admitted,1,0) == 0) {
            host_publish_roster();
            ok = send_framed_link(l,kHostPeer,p,n);
        }
        LeaveCriticalSection(&l.send_cs);
    }
    LeaveCriticalSection(&g.cs);
    return ok;
}

bool net_send_refuse_to(uint8_t peer, const char* reason) {
    uint8_t p[512];
    uint32_t n = enc_refuse(p, sizeof(p), reason);
    if (g.role != NetRole::Host) return n && net_send_peer(peer, p, n);
    if (!n || !peer || peer >= kMaxPeers) return false;
    EnterCriticalSection(&g.cs);
    const auto slot = link_slot_of(peer);
    bool sent = false;
    if (slot >= 0) {
        auto& l = g.links[slot];
        if (l.connection == g.hello_connection[peer] && !admitted(l)) {
            sent = send_framed_link(l, kHostPeer, p, n);
            InterlockedExchange(&l.admitted,-1);
            if (l.send_event) SetEvent(l.send_event);
        }
    }
    LeaveCriticalSection(&g.cs);
    return sent;
}

bool net_send_house_baseline(const HouseBaselineMsg& m) {
    uint32_t cap = 64u + (uint32_t)m.count * 200u;
    if (cap > kMaxPayload) cap = kMaxPayload;
    uint8_t* p = (uint8_t*)malloc(cap);
    if (!p) return false;
    uint32_t n = enc_house_baseline(p, cap, m);
    bool ok = n && net_send(p, n);
    free(p);
    return ok;
}

bool net_send_house_baseline_to(uint8_t peer, const HouseBaselineMsg& m) {
    uint32_t cap = 64u + (uint32_t)m.count * 200u;
    if (cap > kMaxPayload) cap = kMaxPayload;
    uint8_t* p = (uint8_t*)malloc(cap);
    if (!p) return false;
    uint32_t n = enc_house_baseline(p, cap, m);
    bool ok = n && net_send_peer(peer, p, n);
    free(p);
    return ok;
}

bool net_send_house_pose(const HousePoseMsg& m) {
    uint32_t cap = 64u + (uint32_t)m.count * 200u;
    if (cap > kMaxPayload) cap = kMaxPayload;
    uint8_t* p = (uint8_t*)malloc(cap);
    if (!p) return false;
    uint32_t n = enc_house_pose(p, cap, m);
    bool ok = n && net_send(p, n);
    free(p);
    return ok;
}

bool net_send_house_grab_req(const HouseGrabReqMsg& m) {
    uint8_t p[256];
    uint32_t n = enc_house_grab_req(p, sizeof(p), m);
    return n && net_send(p, n);
}

bool net_send_house_grab_resp(const HouseGrabRespMsg& m) {
    uint8_t p[256];
    uint32_t n = enc_house_grab_resp(p, sizeof(p), m);
    return n && net_send(p, n);
}

bool net_send_house_grab_resp_to(uint8_t peer, const HouseGrabRespMsg& m) {
    uint8_t p[256];
    uint32_t n = enc_house_grab_resp(p, sizeof(p), m);
    return n && net_send_peer(peer, p, n);
}

bool net_send_house_drag_move(const HouseDragMoveMsg& m) {
    uint8_t p[256];
    uint32_t n = enc_house_drag_move(p, sizeof(p), m);
    return n && net_send(p, n);
}

bool net_send_house_drop_req(const HouseDropReqMsg& m) {
    uint8_t p[256];
    uint32_t n = enc_house_drop_req(p, sizeof(p), m);
    return n && net_send(p, n);
}

bool net_send_house_drop_resp(const HouseDropRespMsg& m) {
    uint8_t p[256];
    uint32_t n = enc_house_drop_resp(p, sizeof(p), m);
    return n && net_send(p, n);
}

bool net_send_house_cursor(const HouseCursorMsg& m) {
    uint8_t p[256];
    uint32_t n = enc_house_cursor(p, sizeof(p), m);
    return n && net_send(p, n);
}

bool net_send_house_prep(const HousePrepMsg& m) {
    uint8_t p[4096];
    uint32_t n = enc_house_prep(p, sizeof(p), m);
    return n && net_send(p, n);
}

bool net_send_house_prep_to(uint8_t peer, const HousePrepMsg& m) {
    uint8_t p[4096];
    uint32_t n = enc_house_prep(p, sizeof(p), m);
    return n && net_send_peer(peer, p, n);
}

bool net_send_house_phase(const HousePhaseMsg& m) {
    uint8_t p[64];
    uint32_t n = enc_house_phase(p, sizeof(p), m);
    return n && net_send(p, n);
}

bool net_send_house_phase_to(uint8_t peer, const HousePhaseMsg& m) {
    uint8_t p[64];
    uint32_t n = enc_house_phase(p, sizeof(p), m);
    return n && net_send_peer(peer, p, n);
}

namespace {
bool send_house_interstitials_frame(const HouseInterstitialsMsg& m, bool broadcast, uint8_t peer) {
    uint32_t need = house_interstitials_frame_size(m);
    if (need > kMaxFrame) {
        log_line("NET", "!! house interstitials payload is %u bytes, over the %u-byte frame cap",
                 m.size, kMaxFrame);
        return false;
    }
    uint8_t* p = (uint8_t*)malloc(need);
    if (!p) return false;
    uint32_t n = enc_house_interstitials(p, need, m);
    bool ok = n && (broadcast ? net_send(p, n) : net_send_peer(peer, p, n));
    free(p);
    return ok;
}
} // namespace

bool net_send_house_interstitials(const HouseInterstitialsMsg& m) {
    return send_house_interstitials_frame(m, true, kNoPeer);
}

bool net_send_house_interstitials_to(uint8_t peer, const HouseInterstitialsMsg& m) {
    return send_house_interstitials_frame(m, false, peer);
}

bool net_send_house_poop_pop(const HousePoopPopMsg& m) {
    uint8_t p[64];
    uint32_t n = enc_house_poop_pop(p, sizeof(p), m);
    return n && net_send(p, n);
}

namespace {
bool send_house_furniture_frame(const HouseFurnitureMsg& m, bool broadcast, uint8_t peer) {
    uint32_t need = house_furniture_frame_size(m);
    if (need > kMaxFrame) {
        log_line("NET", "!! house furniture payload is %u bytes, over the %u-byte frame cap",
                 m.size, kMaxFrame);
        return false;
    }
    uint8_t* p = (uint8_t*)malloc(need);
    if (!p) return false;
    uint32_t n = enc_house_furniture(p, need, m);
    bool ok = n && (broadcast ? net_send(p, n) : net_send_peer(peer, p, n));
    free(p);
    return ok;
}
} // namespace

bool net_send_house_furniture(const HouseFurnitureMsg& m) {
    return send_house_furniture_frame(m, true, kNoPeer);
}

bool net_send_house_furniture_to(uint8_t peer, const HouseFurnitureMsg& m) {
    return send_house_furniture_frame(m, false, peer);
}

bool net_send_screen_ping(const ScreenPingMsg& m) {
    uint8_t p[64];
    uint32_t n = enc_screen_ping(p, sizeof(p), m);
    return n && net_send(p, n);
}

bool net_send_draft_pick(const DraftPickMsg& m) {
    uint8_t p[64];
    uint32_t n = enc_draft_pick(p, sizeof(p), m);
    return n && net_send(p, n);
}

bool net_send_draft_state(const DraftStateMsg& m) {
    uint8_t p[256];
    uint32_t n = enc_draft_state(p, sizeof(p), m);
    return n && net_send(p, n);
}

bool net_send_draft_state_to(uint8_t peer, const DraftStateMsg& m) {
    uint8_t p[256];
    uint32_t n = enc_draft_state(p, sizeof(p), m);
    return n && net_send_peer(peer, p, n);
}

bool net_send_house_pipe(const HousePipeMsg& m) {
    uint8_t p[128];
    uint32_t n = enc_house_pipe(p, sizeof(p), m);
    return n && net_send(p, n);
}

bool net_send_house_pipe_to(uint8_t peer, const HousePipeMsg& m) {
    uint8_t p[128];
    uint32_t n = enc_house_pipe(p, sizeof(p), m);
    return n && net_send_peer(peer, p, n);
}

namespace {
// Shared by the broadcast and the point-to-point form so the frame cap check
// and the malloc live in exactly one place.
bool send_savefile_frame(const SaveFileMsg& m, bool broadcast, uint8_t peer) {
    uint32_t need = savefile_frame_size(m);
    if (need > kMaxFrame) {
        log_line("NET", "!! save file is %u bytes, over the %u-byte frame cap",
                 m.size, kMaxFrame);
        return false;
    }
    uint8_t* p = (uint8_t*)malloc(need);
    if (!p) return false;
    uint32_t n = enc_savefile(p, need, m);
    bool ok = n && (broadcast ? net_send(p, n) : net_send_peer(peer, p, n));
    free(p);
    return ok;
}
} // namespace

bool net_send_savefile(const SaveFileMsg& m) {
    return send_savefile_frame(m, true, kNoPeer);
}

// To one peer. A player who joins after the host has already published needs
// the save, but the peers already in the run must NOT be sent it again -- on a
// client that arrives as a fresh redirect-and-load of the whole run.
bool net_send_savefile_to(uint8_t peer, const SaveFileMsg& m) {
    return send_savefile_frame(m, false, peer);
}

bool net_send_catdata(const CatDataMsg& m, uint8_t peer) {
    uint32_t need = catdata_frame_size(m);
    if (need > kMaxFrame) {
        log_line("NET", "!! serialized cat is %u bytes, over the %u-byte frame cap",
                 m.size, kMaxFrame);
        return false;
    }
    uint8_t* p = (uint8_t*)malloc(need);
    if (!p) return false;
    uint32_t n = enc_catdata(p, need, m);
    bool ok = n && (peer == kNoPeer ? net_send(p, n) : net_send_peer(peer, p, n));
    free(p);
    return ok;
}

bool net_send_runhist(const RunHistMsg& m) {
    uint32_t need = runhist_frame_size(m);
    if (need > kMaxFrame) {
        log_line("NET", "!! serialized run history is %u bytes, over the %u-byte "
                        "frame cap", m.size, kMaxFrame);
        return false;
    }
    uint8_t* p = (uint8_t*)malloc(need);
    if (!p) return false;
    uint32_t n = enc_runhist(p, need, m);
    bool ok = n && net_send(p, n);
    free(p);
    return ok;
}

bool net_send_statedump(const StateDumpMsg& m) {
    uint32_t need = statedump_frame_size(m);
    if (need > kMaxFrame) {
        log_line("NET", "!! state dump is %u bytes, over the %u-byte frame cap",
                 need, kMaxFrame);
        return false;
    }
    uint8_t* p = (uint8_t*)malloc(need);
    if (!p) return false;
    uint32_t n = enc_statedump(p, need, m);
    bool ok = n && net_send(p, n);
    free(p);
    return ok;
}

bool net_send_inventory(const InventoryMsg& m) {
    uint32_t need = inventory_frame_size(m);
    if (need > kMaxFrame) {
        log_line("NET", "!! serialized inventory is %u bytes, over the %u-byte "
                        "frame cap", need, kMaxFrame);
        return false;
    }
    uint8_t* p = (uint8_t*)malloc(need);
    if (!p) return false;
    uint32_t n = enc_inventory(p, need, m);
    bool ok = n && net_send(p, n);
    free(p);
    return ok;
}

void net_msg_release(NetMsg& m) {
    switch (m.type) {
        case MSG_EXPEDITION:
            free(m.expedition.data);
            m.expedition.data = nullptr;
            break;
        case MSG_SAVEFILE:
            if (m.savefile.data) { free(m.savefile.data); m.savefile.data = nullptr; }
            break;
        case MSG_CATDATA:
            if (m.catdata.data) { free(m.catdata.data); m.catdata.data = nullptr; }
            break;
        case MSG_RUNHIST:
            if (m.runhist.data) { free(m.runhist.data); m.runhist.data = nullptr; }
            break;
        case MSG_STATEDUMP:
            if (m.statedump.data) { free(m.statedump.data); m.statedump.data = nullptr; }
            break;
        case MSG_HOUSE_BASELINE:
            if (m.house_baseline.cats) { free(m.house_baseline.cats); m.house_baseline.cats = nullptr; }
            break;
        case MSG_HOUSE_POSE:
            if (m.house_pose.cats) { free(m.house_pose.cats); m.house_pose.cats = nullptr; }
            break;
        case MSG_HOUSE_PREP:
            if (m.house_prep) { free(m.house_prep); m.house_prep = nullptr; }
            break;
        case MSG_HOUSE_INTERSTITIALS:
            if (m.house_interstitials.data) { free(m.house_interstitials.data); m.house_interstitials.data = nullptr; }
            break;
        case MSG_HOUSE_FURNITURE:
            if (m.house_furniture.data) { free(m.house_furniture.data); m.house_furniture.data = nullptr; }
            break;
        case MSG_INVENTORY:
            for (uint32_t i = 0; i < kInvBuckets; ++i)
                if (m.inventory.data[i]) { free(m.inventory.data[i]); m.inventory.data[i] = nullptr; }
            break;
        default:
            break;
    }
}

bool net_poll(NetMsg& out) {
    if (!g.cs_ready) return false;
    EnterCriticalSection(&g.cs);
    bool got = g.count > 0;
    if (got) {
        out = g.queue[g.head];
        if (out.received_ms) {
            const uint64_t age = GetTickCount64() - out.received_ms;
            if (age > g.stats.house_sample_max_queue_ms)
                g.stats.house_sample_max_queue_ms = age;
        }
        // Hand ownership over to `out`; clearing `type` ensures net_shutdown
        // will never double-free a slot that has already been popped.
        g.queue[g.head].type = 0;
        g.queued_bytes -= g.wire_bytes[g.head];
        g.head = (g.head + 1) % kQueueCap;
        --g.count;
    }
    if (got && out.type == MSG_HELLO && g.role == NetRole::Host && out.from < kMaxPeers)
        g.hello_connection[out.from] = out.connection;
    // Learn our own id here rather than in the session layer, so the transport's
    // idea of `self` -- which it stamps into every outgoing envelope -- can
    // never lag behind what the rest of the mod believes.
    if (got && out.type == MSG_PEERS && g.role == NetRole::Client && out.peers.you != kNoPeer) {
        g.self = out.peers.you;
        g.roster = out.peers;
        g.roster_valid = true;
    }
    LeaveCriticalSection(&g.cs);
    return got;
}

NetStats net_stats() {
    NetStats s{};
    if (!g.cs_ready) return s;
    EnterCriticalSection(&g.cs);
    s = g.stats;
    LeaveCriticalSection(&g.cs);
    return s;
}

} // namespace mgmp
