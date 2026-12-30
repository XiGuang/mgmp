#include "mgmp_steam.h"
#include "mgmp_steam_wire.h"
#include "mgmp_log.h"
#ifdef MGMP_LAB_PAIR
#include "mgmp_pair.h"
#include "mgmp_pair_link.h"
#endif
#include <windows.h>
#include <bcrypt.h>
#include <atomic>
#include <ctime>
#include <cstdio>
#include <algorithm>

#pragma comment(lib, "bcrypt.lib")

namespace mgmp::steam {
#ifdef MGMP_STEAM_TEST
// Simulate multiple SDK timeouts without making the fixture wait 90 seconds.
uint64_t test_clock_offset = 0;
#endif
namespace {
uint64_t clock_ms() {
#ifdef MGMP_STEAM_TEST
    return GetTickCount64() + test_clock_offset;
#else
    return GetTickCount64();
#endif
}
constexpr uint64_t kPeerTimeoutMs = 90000;
// Only use the flat exports already loaded and initialized by Mewgenics.
// Win64 SteamNetworkingMessages002 ABI. Read just the public prefix of
// SteamNetworkingMessage_t. Steam owns and releases the complete object.
struct Identity { int type, size; uint32_t storage[32]; };
struct Message { void* data; int size; uint32_t connection; Identity peer; };
static_assert(sizeof(void*) == 8 && sizeof(Identity) == 136 &&
              offsetof(Message, peer) == 16);
constexpr int kChannel = 0x4d47;
constexpr int kFriend = 4, kReliable = 8;
constexpr int kOK = 1, kNoConnection = 3, kLimitExceeded = 25, kConnectFailed = 35;
constexpr int kClosedByPeer = 4, kProblemDetectedLocally = 5;
constexpr int kNoNagle = 1, kAutoRestartBrokenSession = 32;

// SteamNetConnectionInfo_t, Win64. Only read the numeric reason. The
// description strings can contain IPs, names and account identifiers.
struct ConnectionInfo {
    Identity identity;
    int64_t user_data;
    uint32_t socket;
    uint8_t address_and_pad[20];
    uint32_t remote_pop, relay_pop;
    int state, end_reason;
    char debug[128], description[128];
    uint32_t flags, reserved[63];
};
static_assert(sizeof(ConnectionInfo)==696 && offsetof(ConnectionInfo,end_reason)==180);

// Win64 CCallbackBase ABI. Steam dispatches these on its own callback loop.
// The thunks only copy bounded data. All decisions happen in the frame pump.
struct Callback {
    virtual void run(void*) = 0;
    virtual void run(void* p, bool failed, uint64_t) { if (!failed) run(p); }
    virtual int size() = 0;
    uint8_t flags = 0;
    int number = 0;
};
static_assert(sizeof(Callback) == 16);
struct JoinRequested { uint64_t id; char connect[256]; };
std::atomic<uint64_t> invitation{0};
struct OnInvite : Callback {
    void run(void* data) override {
        const auto* p = static_cast<const JoinRequested*>(data);
        if (!p || !p->id) return;
        char expected[64]{};
        sprintf_s(expected, "+mgmp_join %llu", (unsigned long long)p->id);
        if (std::memcmp(p->connect, expected, std::strlen(expected)+1) == 0)
            invitation.store(p->id);
    }
    int size() override { return sizeof(JoinRequested); }
} on_invite;

struct OnSession : Callback {
    SRWLOCK lock = SRWLOCK_INIT;
    Identity batch[16]{};
    int count = 0;
    void run(void* data) override {
        if (!data) return;
        AcquireSRWLockExclusive(&lock);
        if (count < 16) std::memcpy(&batch[count++], data, sizeof(Identity));
        ReleaseSRWLockExclusive(&lock);
    }
    int size() override { return sizeof(Identity); }
    int take(Identity* ids) {
        AcquireSRWLockExclusive(&lock);
        const int n = count;
        if (ids) std::memcpy(ids, batch, size_t(n) * sizeof(Identity));
        count = 0;
        ReleaseSRWLockExclusive(&lock);
        return n;
    }
} on_session;

// FriendGameInfo_t. Only consume the public game identifier.
struct Played { uint64_t game; uint8_t unused[16]; };
static_assert(sizeof(Played)==24);
struct Api {
    void *friends = nullptr, *user = nullptr, *messages = nullptr;
    int (*count)(void*, int);
    uint64_t (*by_index)(void*, int, int);
    const char* (*name)(void*, uint64_t);
    bool (*has)(void*, uint64_t, int);
    bool (*played)(void*, uint64_t, Played*);
    bool (*invite)(void*, uint64_t, const char*);
    bool (*online)(void*);
    uint64_t (*id)(void*);
    uint32_t (*app)(void*);
    void (*set_id)(Identity*, uint64_t);
    uint64_t (*get_id)(const Identity*);
    int (*send)(void*, const Identity*, const void*, uint32_t, int, int);
    int (*connection_info)(void*, const Identity*, ConnectionInfo*, void*);
    int (*receive)(void*, int, Message**, int);
    bool (*close)(void*, const Identity*, int);
    bool (*close_failed)(void*, const Identity*);
    void (*release)(Message*);
    bool (*accept)(void*, const Identity*);
    bool (*info)(void*, uint64_t, bool);
    void (*subscribe)(Callback*, int);
    void (*unsubscribe)(Callback*);
};
Api api{};
Wire wire;
Identity peer{};
uint64_t selected = 0, last_sent = 0, last_seen = 0, last_check = 0;
room::Door door;
std::string code_text;
bool invite_listening = false;
bool room_delivered = false;
bool send_failed = false;
uint64_t last_restart = 0;
// net_stats counts enqueued frames. These counters instead measure Steam
// stream packets at the SDK boundary. No identities, tokens or payloads.
struct StreamStats {
    uint64_t sent = 0, received = 0, bytes_out = 0, bytes_in = 0, ignored = 0;
    bool first_large_out = false, first_large_in = false;
    void packet(bool out, size_t size) {
        auto& total = out ? bytes_out : bytes_in;
        auto& count = out ? sent : received;
        auto& large = out ? first_large_out : first_large_in;
        total += size;
        ++count;
        if (!large && size >= 512) {
            large = true;
            log_line("STEAM","first large stream %s packet=%llu size=%llu total=%llu",
                     out ? "out" : "in",count,uint64_t(size),total);
        }
    }
} stream_stats;
// A local stop invalidates both epochs synchronously. Only the SDK channel
// outlives the match, briefly, to let it deliver Bye/Cancel before closing.
// Never close a channel underneath a fresh attempt to the same player.
struct Closing { uint64_t id = 0, deadline = 0; Identity identity{}; };
std::array<Closing,room::kMaxRequests> closing{};
size_t closing_count = 0;
void reuse_channel(uint64_t id) {
    for (size_t i=0; i<closing_count; ++i) {
        if (closing[i].id != id) continue;
        closing[i] = closing[--closing_count];
        return;
    }
}
void finish_later() {
    if (closing_count == closing.size()) {
        api.close(api.messages, &closing[0].identity, kChannel);
        closing[0] = closing[--closing_count];
    }
    closing[closing_count++] = {selected,GetTickCount64()+1500,peer};
}
struct Packet { Header header; uint8_t bytes[kChunk]; };
static_assert(offsetof(Packet, bytes) == sizeof(Header));

HMODULE steam_module() {
#ifdef MGMP_STEAM_TEST
    return GetModuleHandleW(nullptr); // test executable provides stub exports
#else
    return GetModuleHandleW(L"steam_api64.dll");
#endif
}

const char* bind_api() {
    const auto dll = steam_module();
    if (!dll) return "Steam API not loaded. Start Mewgenics with Steam running.";
    using Get = void* (*)();
    Get user, friends, messages, utils;
#define LOAD(field, symbol) \
    field = reinterpret_cast<decltype(field)>(GetProcAddress(dll, "SteamAPI_" #symbol)); \
    if (!field) return "Missing Steam API: " #symbol
    LOAD(user, SteamUser_v023);
    LOAD(friends, SteamFriends_v018);
    LOAD(messages, SteamNetworkingMessages_SteamAPI_v002);
    LOAD(utils, SteamUtils_v010);
    LOAD(api.online, ISteamUser_BLoggedOn);
    LOAD(api.id, ISteamUser_GetSteamID);
    LOAD(api.app, ISteamUtils_GetAppID);
    LOAD(api.count, ISteamFriends_GetFriendCount);
    LOAD(api.by_index, ISteamFriends_GetFriendByIndex);
    LOAD(api.name, ISteamFriends_GetFriendPersonaName);
    LOAD(api.has, ISteamFriends_HasFriend);
    api.played = reinterpret_cast<decltype(api.played)>(
        GetProcAddress(dll,"SteamAPI_ISteamFriends_GetFriendGamePlayed"));
    LOAD(api.invite, ISteamFriends_InviteUserToGame);
    LOAD(api.set_id, SteamNetworkingIdentity_SetSteamID64);
    LOAD(api.get_id, SteamNetworkingIdentity_GetSteamID64);
    LOAD(api.send, ISteamNetworkingMessages_SendMessageToUser);
    api.connection_info = reinterpret_cast<decltype(api.connection_info)>(
        GetProcAddress(dll,"SteamAPI_ISteamNetworkingMessages_GetSessionConnectionInfo"));
    LOAD(api.receive, ISteamNetworkingMessages_ReceiveMessagesOnChannel);
    LOAD(api.close, ISteamNetworkingMessages_CloseChannelWithUser);
    api.close_failed = reinterpret_cast<decltype(api.close_failed)>(
        GetProcAddress(dll,"SteamAPI_ISteamNetworkingMessages_CloseSessionWithUser"));
    LOAD(api.release, SteamNetworkingMessage_t_Release);
    LOAD(api.accept, ISteamNetworkingMessages_AcceptSessionWithUser);
    LOAD(api.info, ISteamFriends_RequestUserInformation);
    LOAD(api.subscribe, RegisterCallback);
    LOAD(api.unsubscribe, UnregisterCallback);
#undef LOAD
    void* util = utils();
    if (!util || api.app(util) != 686060) return "Steam is not running Mewgenics (686060).";
    api.user = user();
    api.friends = friends();
    api.messages = messages();
    if (!api.user || !api.friends || !api.messages || !api.online(api.user))
        return "Steam unavailable. Sign in and refresh.";
    return nullptr;
}

bool allowed(uint64_t id) {
    return id && id != api.id(api.user) && api.has(api.friends, id, kFriend);
}

int diagnose(const char* phase, int rc, int* reason = nullptr) {
    ConnectionInfo info{};
    const int state = api.connection_info ?
        api.connection_info(api.messages,&peer,&info,nullptr) : -1;
    log_line("STEAM","%s mode=%s role=%s result=%d state=%d end=%d",phase,
             in_room() ? "room" : "friend",wire.hosting ? "host" : "guest",
             rc,state,info.end_reason);
    if (reason) *reason = info.end_reason;
    return state;
}

int send_packet(const void* data, uint32_t n, bool opening = false, bool final = false) {
    int rc = api.send(api.messages, &peer, data, n, kReliable | (final ? kNoNagle : 0), kChannel);
    // Closing a channel doesn't acknowledge a failed Steam session. Retry
    // only the initial offer/room request, never a live stream or approval.
    // A retry keeps the same destination and epoch and still needs consent.
    if ((rc == kNoConnection || rc == kConnectFailed) && opening &&
        !wire.ready && !wire.remote) {
        int reason = 0;
        const int state = diagnose("opening session unavailable",rc,&reason);
        const auto now = clock_ms();
        // An invited friend can take several SDK connection cycles to accept
        // in Steam and confirm in the panel. Only repeat for an observed
        // transport timeout. Neither retry nor queueing extends last_seen.
        const bool timed_out = rc == kConnectFailed && state == kProblemDetectedLocally &&
                               reason == 5003;
        if (last_restart && (!timed_out || now-last_restart < 4000 ||
                             now-last_seen >= kPeerTimeoutMs)) {
            send_failed = true;
            diagnose("open failed",rc);
            return rc;
        }
        // Real Steam client: a timed-out session returned ConnectFailed
        // (35), state 5, end 5003 even on the next explicit open. Acknowledge
        // only terminal sessions. A healthy SDK session may have other channels.
        if (rc == kConnectFailed && api.close_failed &&
            (state == kClosedByPeer || state == kProblemDetectedLocally))
            api.close_failed(api.messages, &peer);
        last_restart = now;
        room_delivered = false;
        rc = api.send(api.messages,&peer,data,n,kReliable | kAutoRestartBrokenSession,kChannel);
        if (rc == kOK) log_line("STEAM","opening packet queued after Steam session restart");
    }
    if (rc == kOK) last_sent = clock_ms();
    else if (rc != kLimitExceeded || opening) {
        send_failed = true;
        diagnose(opening ? "open failed" : "send failed",rc);
    }
    return rc;
}
int send_control(Header h) {
    const bool opening = (h.magic == kMagic && (h.kind == Host || h.kind == Guest)) ||
                         (h.magic == room::kMagic && h.kind == room::Ask);
    const bool final = (h.magic == kMagic && h.kind == Bye) ||
                       (h.magic == room::kMagic && h.kind == room::Cancel);
    return send_packet(&h,sizeof(h),opening,final);
}
bool control(Header h) { return send_control(h) == kOK; }

uint64_t random_id() {
    uint64_t value = 0;
    if (BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&value), sizeof(value),
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) return 0;
    return value;
}

void select_peer(uint64_t id) {
    reuse_channel(id);
    stream_stats = {};
    selected = id;
    send_failed = false;
    last_restart = 0;
    peer = {};
    api.set_id(&peer, id);
    last_seen = last_check = clock_ms();
    last_sent = 0;
}

void respond(uint64_t id, uint64_t epoch, room::Control kind) {
    reuse_channel(id);
    Identity target{};
    api.set_id(&target, id);
    const Header h{room::kMagic, kind, wire.local, epoch};
    api.send(api.messages, &target, &h, sizeof(h), kReliable, kChannel);
}

Header room_handshake() {
    if (wire.hosting) return {room::kMagic, room::Admit, wire.local, wire.remote};
    if (wire.remote) return wire.make(Ack);
    return {room::kMagic, room::Ask, wire.local, door.code.token};
}

// A player can withdraw between the approval click and the two-way ACK.
// Keep the room open with its original deadline for the next applicant.
void release_reservation(uint64_t now) {
    door.dismiss(selected,wire.remote,now);
    api.close(api.messages,&peer,kChannel);
    selected = wire.remote = 0;
    peer = {};
}

const char* admission(uint64_t id, const Header& h, uint64_t now) {
    if (!h.source || !room::individual(id)) return nullptr;
    if (wire.hosting) {
        if (id == door.code.host) return nullptr;
        if (h.kind == room::Cancel && h.destination == door.code.token) {
            if (!wire.ready && id == selected && h.source == wire.remote)
                release_reservation(now);
            else if (door.take(id,h.source,now))
                door.dismiss(id,h.source,now);
            return nullptr;
        }
        if (h.kind != room::Ask) return nullptr;
        if (id == selected && h.source == wire.remote && h.destination == door.code.token) {
            if (!wire.ready) control(room_handshake());
            return nullptr;
        }
        const auto before = door.queue.size();
        const auto result = door.ask(id, h.source, h.destination, now, selected != 0);
        if (result == room::Waiting && door.queue.size() > before)
            api.info(api.friends, id, true);
        respond(id, h.source, result);
        return nullptr;
    }
    if (id != selected || h.destination != wire.local || wire.ready)
        return nullptr;
    if (wire.remote)
        return h.source == wire.remote && h.kind == room::Expired ? "Room closed or code expired." : nullptr;
    switch (h.kind) {
        case room::Waiting:
            if (!room_delivered) log_line("STEAM","room request received by host");
            room_delivered = true;
            last_seen = now;
            break;
        case room::Admit:
            room_delivered = true;
            wire.remote = h.source;
            last_seen = now;
            if (!control(room_handshake())) return "Room acknowledgement failed.";
            break;
        case room::Reject: return "The host declined your request.";
        case room::Full: return "Room or request list full.";
        case room::Expired: return "Room closed or code expired.";
    }
    return nullptr;
}

const char* incoming(const Message& m, Frame frame, uint64_t now) {
    const auto id = api.get_id(&m.peer);
    const auto* bytes = static_cast<const uint8_t*>(m.data);
    if (door.code.token) {
        if (!bytes || m.size < int(sizeof(Header))) return nullptr;
        Header h;
        std::memcpy(&h, bytes, sizeof(h));
        if (h.magic == room::kMagic && m.size == sizeof(Header))
            return admission(id, h, now);
        // No ordinary offers, stream data or ACKs can bypass the door. Once
        // approved, BOTH epochs are pinned, even during the first ACK.
        if (!selected || id != selected || !wire.remote || h.magic != kMagic ||
            h.source != wire.remote || h.destination != wire.local ||
            h.kind == Host || h.kind == Guest) {
            if (h.magic == kMagic && h.kind == Stream) ++stream_stats.ignored;
            return nullptr;
        }
    }
    if (!selected || id != selected) return nullptr;
    if (!in_room() && bytes && m.size == sizeof(Header)) {
        Header h;
        std::memcpy(&h,bytes,sizeof(h));
        if (h.magic == room::kMagic) return nullptr; // late response from a previous room
    }
    const bool was_ready = wire.ready;
    bool current = false;
    const auto error = wire.receive(bytes, m.size, control, frame, current);
    if (current && !error && m.size > sizeof(Header))
        stream_stats.packet(false,m.size-sizeof(Header));
    if (current) last_seen = now;
    if (wire.peer_left) {
        log_line("STEAM","peer closed the current session (Bye)");
    }
    if (!error && door.code.token && wire.hosting && !was_ready && wire.ready &&
        !control(wire.make(Ack))) return "Could not confirm room admission.";
    return error;
}
} // namespace

const char* friends(std::vector<Friend>& out) {
    out.clear();
    if (auto error = bind_api()) return error;
    const int count = api.count(api.friends, kFriend);
    if (count < 0) return "Steam friend list unavailable.";
    for (int i = 0; i < count; ++i) {
        auto id = api.by_index(api.friends, i, kFriend);
        if (!id) continue;
        Played played{};
        const bool playing = api.played && api.played(api.friends,id,&played) && played.game==686060;
        auto name = api.name(api.friends, id);
        out.push_back({id, name ? name : "?", playing});
    }
    std::sort(out.begin(), out.end(), [](const Friend& a, const Friend& b) {
        if (a.playing!=b.playing) return a.playing;
        return a.name==b.name ? a.id<b.id : a.name<b.name;
    });
    return nullptr;
}

bool in_room() { return door.code.token != 0; }
bool room_request_delivered() { return in_room() && !wire.hosting && room_delivered; }
bool active() { return selected != 0 || in_room(); }
bool ready() { return active() && wire.ready; }
unsigned friend_seconds_left() {
    if (!selected || in_room() || wire.ready) return 0;
    const auto elapsed = clock_ms() - last_seen;
    return elapsed >= kPeerTimeoutMs ? 0 : unsigned((kPeerTimeoutMs-elapsed+999)/1000);
}
uint64_t peer_id() { return selected; }
uint64_t local_id() {
    if (!api.user && bind_api()) return 0;
    return api.user ? api.id(api.user) : 0;
}
const char* room_code() { return code_text.c_str(); }
const std::vector<room::Request>& requests() { return door.queue; }
unsigned room_seconds_left() {
    const uint64_t now = GetTickCount64();
    return now >= door.deadline ? 0 : unsigned((door.deadline - now + 999) / 1000);
}
const char* persona(uint64_t id) {
    auto name = id && api.friends ? api.name(api.friends, id) : nullptr;
    return name && name[0] ? name : "?";
}

void listen_for_invites() {
    if (invite_listening || active()) return;
    static uint64_t next_try = 0;
    const auto now = GetTickCount64();
    if (now < next_try) return;
    next_try = now + 3000;
    const auto dll = steam_module();
    if (!dll) return;
    auto user = reinterpret_cast<int(*)()>(GetProcAddress(dll, "SteamAPI_GetHSteamUser"));
    if (!user || !user() || bind_api()) return;
    on_invite.number = 337;    // GameRichPresenceJoinRequested_t
    api.subscribe(&on_invite, on_invite.number);
    invite_listening = true;
}

uint64_t invited_by() {
    auto id = invitation.load();
    if (id && (!invite_listening || !allowed(id))) {
        invitation.compare_exchange_strong(id, 0);
        return 0;
    }
    return id;
}
void dismiss_invite() { invitation.store(0); }

const char* start(bool host, uint64_t id) {
    if (active()) return "Disconnect Steam first.";
    if (auto error = bind_api()) return error;
    if (!allowed(id)) return "Select a current Steam friend.";
    wire = {};
    wire.hosting = host;
    wire.local = random_id();
    if (!wire.local) return "Steam session ID generation failed.";
    select_peer(id);
    if (!control(wire.offer())) {
        stop(true);
        return "Steam connection failed. Check Steam and retry.";
    }
    dismiss_invite();
    return nullptr;
}

const char* start_room(const char* code) {
    if (active()) return "Disconnect Steam first.";
    if (auto error = bind_api()) return error;
    const auto me = api.id(api.user);
    if (!room::individual(me)) return "Sign in to a public Steam user account.";
    const auto utc = uint64_t(std::time(nullptr));
    const bool host = !code || !*code;
    room::Code c{};
    if (host) {
        c = {me, random_id(), uint16_t((utc + room::kLifetime + 59) / 60)};
        if (!c.token) return "Room code generation failed.";
    } else {
        if (auto error = room::decode(code, utc, c)) return error;
        if (c.host == me) return "You cannot join your own room.";
    }
    wire = {};
    wire.hosting = host;
    wire.local = random_id();
    if (!wire.local) return "Steam session ID generation failed.";
    door = {};
    door.code = c;
    door.deadline = GetTickCount64() + room::kLifetime * 1000;
    code_text = room::encode(c);
    if (host) {
        last_check = GetTickCount64();
        on_session.take(nullptr);
        on_session.number = 1251;  // SteamNetworkingMessagesSessionRequest_t
        api.subscribe(&on_session, on_session.number);
    } else {
        select_peer(c.host);
        api.info(api.friends, c.host, true);
        if (!control(room_handshake())) {
            stop(true);
            return "Could not contact the Steam room.";
        }
    }
    dismiss_invite();
    return nullptr;
}

bool decide(uint64_t id, uint64_t epoch, bool approve) {
    if (!in_room() || !wire.hosting || selected ||
        !door.take(id, epoch, GetTickCount64())) return false;
    if (!approve) {
        door.dismiss(id,epoch,GetTickCount64());
        respond(id, epoch, room::Reject);
        return true;
    }
    select_peer(id);
    wire.remote = epoch;
    if (!control(room_handshake())) {
        selected = wire.remote = 0;
        return false;
    }
    for (const auto& r : door.queue) respond(r.id, r.epoch, room::Full);
    door.queue.clear();
    return true;
}

bool invite() {
    if (!active() || in_room() || !wire.hosting || ready() || !allowed(selected)) return false;
    char text[64];
    sprintf_s(text, "+mgmp_join %llu", (unsigned long long)api.id(api.user));
    const bool sent = api.invite(api.friends, selected, text);
    log_line("STEAM","Steam invite %s",sent ? "submitted" : "failed");
    return sent;
}

void drain_closing_channels(uint64_t now) {
    if (!closing_count || !steam_module()) return;
    for (size_t i=0; i<closing_count;) {
        auto& item = closing[i];
        if (now < item.deadline) { ++i; continue; }
        if (item.id != selected) api.close(api.messages,&item.identity,kChannel);
        item = closing[--closing_count];
    }
}

void stop(bool notify) {
    if (!active()) return;
    if (notify && (stream_stats.sent || stream_stats.received || stream_stats.ignored))
        log_line("STEAM","stream packets out=%llu in=%llu bytes out=%llu in=%llu room ignored=%llu",
                 stream_stats.sent,stream_stats.received,stream_stats.bytes_out,
                 stream_stats.bytes_in,stream_stats.ignored);
    if (notify && steam_module()) {
        if (in_room() && wire.hosting) {
            api.unsubscribe(&on_session);
            for (const auto& r : door.queue) respond(r.id, r.epoch, room::Expired);
        }
        if (selected) {
            bool drain = false;
            if (ready()) {
                if (!wire.peer_left && !send_failed) drain = control(wire.make(Bye));
            } else if (in_room() && wire.hosting) {
                respond(selected,wire.remote,room::Expired);
                drain = true;
            } else if (in_room() && !send_failed) {
                drain = control({room::kMagic, room::Cancel, wire.local, door.code.token});
            }
            if (drain) finish_later();
            else api.close(api.messages, &peer, kChannel);
        }
    }
    selected = 0;
    stream_stats = {};
    room_delivered = false;
    door = {};
    code_text.clear();
    wire = {};
}

const char* pump(Frame frame) {
    if (!active()) return nullptr;
    const auto now = clock_ms();
    if (now - last_check >= 3000) {
        last_check = now;
        if (!api.online(api.user)) return "Steam disconnected.";
        if (!in_room() && !allowed(selected)) return "Steam friend unavailable";
    }
    if (in_room() && wire.hosting) {
        if (selected && !ready() && now - last_seen > 30000) {
            respond(selected,wire.remote,room::Expired);
            release_reservation(now);
        }
        if (!selected && door.expired(now)) return "Room expired. Create a new code.";
        door.prune(now);
        // Accept Steam's transport only to read admission packets. The channel
        // is private to mgmp, and incoming() gates the independent game stream.
        Identity ids[16];
        const int count = on_session.take(ids);
        for (int i = 0; i < count; ++i) {
            auto id = api.get_id(&ids[i]);
            if (room::individual(id) && id != door.code.host) {
                reuse_channel(id);
                api.accept(api.messages, &ids[i]);
            }
        }
    }
    // Bound per-frame work even when the remote player sends a large save.
    for (int i = 0; i < 64; ++i) {
        Message* m = nullptr;
        int n = api.receive(api.messages, kChannel, &m, 1);
        if (!n) break;
        if (n < 0 || !m) return "Steam receive failed";
        const char* error = incoming(*m, frame, now);
        api.release(m);
        if (error) return error;
    }
    if (!selected) return nullptr;
    if (now - last_seen >= kPeerTimeoutMs) {
        diagnose("timeout",0);
        return "Steam timed out. Both players should reconnect.";
    }
    if (last_sent <= now && now - last_sent >= (ready() ? 5000u : 2000u)) {
        const auto h = ready() ? wire.make(Pulse) : in_room() ? room_handshake() : wire.offer();
        int rc = send_control(h);
        if (rc != kOK && rc != kLimitExceeded) return "Steam connection lost";
    }
    return nullptr;
}

const char* flush(const uint8_t* data, size_t length, size_t& consumed) {
    consumed = 0;
    if (!ready() || !length) return nullptr;
    Packet p;
    p.header = wire.make(Stream);
    for (int i = 0; i < 4 && consumed < length; ++i) {
        const auto n = (std::min)(length - consumed, size_t(kChunk));
        std::memcpy(p.bytes, data + consumed, n);
        int rc = send_packet(&p, uint32_t(sizeof(Header) + n));
        if (rc == kLimitExceeded) break; // retry after Steam drains its queue
        if (rc != kOK) return "Steam send failed";
        stream_stats.packet(true,n);
        consumed += n;
    }
    return nullptr;
}
#ifdef MGMP_LAB_PAIR
#include "mgmp_lab_steam.inl"
#endif
} // namespace mgmp::steam
