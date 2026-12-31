// mgmp_session.cpp -- see mgmp_session.h.

#include "mgmp_cursor.h"
#include "mgmp_house.h"
#include "mgmp_overlay.h"
#include "mgmp_session.h"
#include "mgmp_net.h"
#include "mgmp_steam.h"
#include "mgmp_expedition.h"
#include "mgmp_continuity.h"
#include "mgmp_addresses.h"
#include "mgmp_resolve.h"
#include "mgmp_catsync.h"
#include "mgmp_invsync.h"
#include "mgmp_aim.h"
#include "mgmp_nodehash.h"
#include "mgmp_runhist.h"
#include "mgmp_lockstep.h"
#include "mgmp_follow.h"
#include "mgmp_draft.h"
#include "mgmp_choice.h"
#include "mgmp_savefile.h"
#include "mgmp_leave.h"
#include "mgmp_config.h"
#include "mgmp_hooks.h"     // hooks_install_late, for a session started from the panel
#include "mgmp_tuning.h"
#include "mgmp_rng.h"
#include "mgmp_log.h"

#include <windows.h>
#include <bcrypt.h>
#include <cstdio>
#include <cstdarg>
#include <cstring>

namespace mgmp {
#if defined(MGMP_SESSION_TEST)
const wchar_t* test_session_root();
#endif
namespace {

enum class Phase { Off, Waiting, HelloSent, Ready, Refused, Disconnected };

// A runtime host/join/disconnect asked for by the debug panel, applied at the
// top of session_update. See the note on session_request_host in the header for
// why it cannot be applied where it is asked for.
enum class Request : uint8_t {
    None, Host, Join, SteamHost, SteamJoin, RoomHost, RoomJoin, Approve, Reject, Disconnect
};

struct State {
    Phase    phase = Phase::Off;
    bool     started = false;
    bool     own_cats = false;
    bool     gameplay = false;
    uint64_t nonce = 0, peer_nonce = 0;
    std::array<uint8_t,16> challenge{},peer_challenge{};
    bool continuing=false;
    bool     host_verified = false;
    bool     checked_save_support = false;
    ULONGLONG hello_sent_at = 0;
    char     status[192] = "off";
    uint64_t gpak_hash = 0;
    uint64_t build_hash = 0;
    // One bit per message type already reported as dropped pre-Ready, so the
    // warning is one line and not one line per frame.
    uint32_t dropped_types = 0;

    Request  request = Request::None;
    char     req_addr[64] = {};
    uint16_t req_port = 0;
    uint64_t req_friend = 0;
    uint64_t req_attempt = 0;
    char     req_code[96] = {};
    char     last_action[128] = {};
};

State g;

uint64_t fnv1a(const void* p, size_t n, uint64_t h = 1469598103934665603ULL) {
    const uint8_t* b = (const uint8_t*)p;
    for (size_t i = 0; i < n; ++i) { h ^= b[i]; h *= 1099511628211ULL; }
    return h;
}

// Identity of the shipped game data.
//
// NOT a content hash: resources.gpak is ~5 GB and hashing it would stall
// startup for minutes. This hashes the file SIZE plus the first 1 MiB, which
// covers the whole index -- u32 count then per entry {u16 namelen, char name[],
// u32 size} -- so any change to which assets exist, their names, or their sizes
// moves it. Two different builds, or a modded archive, will not collide in
// practice. It will NOT catch a byte edited inside a payload without changing
// its length; if that ever matters, hash the index properly rather than the
// first megabyte.
uint64_t hash_gpak() {
    wchar_t exe[MAX_PATH] = {};
#if defined(MGMP_SESSION_TEST)
    wcscpy_s(exe, test_session_root());
#else
    if (!GetModuleFileNameW(nullptr, exe, MAX_PATH)) return 0;
    wchar_t* slash = wcsrchr(exe, L'\\');
    if (!slash) return 0;
    *slash = 0;
#endif

    wchar_t path[MAX_PATH];
    _snwprintf_s(path, _TRUNCATE, L"%s\\resources.gpak", exe);

    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        log_line("SESSION", "!! resources.gpak not found next to the exe -- "
                            "data identity cannot be checked");
        return 0;
    }

    LARGE_INTEGER size{};
    GetFileSizeEx(h, &size);
    uint64_t acc = fnv1a(&size.QuadPart, sizeof(size.QuadPart));

    static uint8_t buf[1u << 20];
    DWORD got = 0;
    if (ReadFile(h, buf, sizeof(buf), &got, nullptr) && got)
        acc = fnv1a(buf, got, acc);
    CloseHandle(h);
    return acc;
}

// Identity of the executable: its size and PE timestamp. Enough to catch "one
// of us updated the game", which is the case that matters -- every address the
// mod hooks is pinned to one build.
uint64_t hash_build() {
    HMODULE base = GetModuleHandleW(nullptr);
    if (!base) return 0;
    auto* dos = (IMAGE_DOS_HEADER*)base;
    auto* nt  = (IMAGE_NT_HEADERS*)((uint8_t*)base + dos->e_lfanew);
    struct { uint32_t stamp, size; } id{
        nt->FileHeader.TimeDateStamp,
        nt->OptionalHeader.SizeOfImage
    };
    return fnv1a(&id, sizeof(id));
}

void set_status(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf_s(g.status, sizeof(g.status), _TRUNCATE, fmt, ap);
    va_end(ap);
}

// Configured TCP sessions start opening their sockets before hook installation.
// Check support once on the first live frame, before either side sends HELLO.
// In particular never auto-click a guest card without the redirect in place.
bool save_support() {
    if (!g.own_cats && net_role()==NetRole::Host) return true;
    if (!hooks_is_live(T_SaveSelUpdate) || !hooks_is_live(T_SaveSlotClick) ||
        !hooks_is_live(T_MewDirectorInit)) return false;
    if (!g.own_cats) return true;
    if (config().net_native_box && (!hooks_is_live(T_ButchBoxPlace) ||
        !hooks_is_live(T_GoOnAdventure) || !hooks_is_live(T_EnterNode) ||
        !hooks_is_live(T_MapUpdate) || !hooks_is_live(T_ButtonUpdate) || !addr_of_call(C_ButtonClick) ||
        !hooks_is_live(T_HousePassDay) || !addr_of_call(C_StrAssign) ||
        !addr_of_call(C_PodBuf8Resize) || !addr_of_call(C_VecStrPushBack))) return false;
    return hooks_is_live(T_StartAdventureCb) && hooks_is_live(T_ReturnHouseSuccess) &&
           hooks_is_live(T_ReturnHouseFail) && addr_of_data(D_MewDirectorPtr) &&
           addr_of_call(C_SQLiteWalCheckpoint) && addr_of_call(C_SaveAdventure) &&
           addr_of_call(C_ComponentDestroy) && addr_of_call(C_SceneCreateEntity) &&
           addr_of_call(C_SceneCreateMewDirector) && addr_of_call(C_MewDirectorContinueSave);
}

bool check_peer(const Hello& h, char* why, size_t why_size) {
    if (h.proto != kProtoVersion) {
        _snprintf_s(why, why_size, _TRUNCATE,
                    "protocol %u, this build speaks %u", h.proto, kProtoVersion);
        return false;
    }
    if (!!h.expedition_nonce != g.own_cats || h.native_box!=(g.own_cats && config().net_native_box)) {
        _snprintf_s(why, why_size, _TRUNCATE, "Both players must use the same Own cats setting.");
        return false;
    }
    if (h.native_box && (bool(h.continuing)!=g.continuing || h.challenge==std::array<uint8_t,16>{} ||
                         h.challenge==g.challenge)) {
        _snprintf_s(why,why_size,_TRUNCATE,"Both players must choose the same suspended adventure first.");
        return false;
    }
    if (g.own_cats && (h.expedition_nonce == g.nonce || !h.gpak_hash || !g.gpak_hash ||
                       !h.build_hash || !g.build_hash)) {
        _snprintf_s(why, why_size, _TRUNCATE, "Cannot verify expedition or game identity.");
        return false;
    }
    if (g.build_hash && h.build_hash && h.build_hash != g.build_hash) {
        _snprintf_s(why, why_size, _TRUNCATE,
                    "different Mewgenics build (%016llx vs %016llx)",
                    (unsigned long long)h.build_hash, (unsigned long long)g.build_hash);
        return false;
    }
    if (g.gpak_hash && h.gpak_hash && h.gpak_hash != g.gpak_hash) {
        _snprintf_s(why, why_size, _TRUNCATE,
                    "different resources.gpak (%016llx vs %016llx)",
                    (unsigned long long)h.gpak_hash, (unsigned long long)g.gpak_hash);
        return false;
    }
    return true;
}

Hello our_hello() {
    Hello h{};
    h.proto      = kProtoVersion;
    h.gpak_hash  = g.gpak_hash;
    h.build_hash = g.build_hash;
    h.expedition_nonce = g.nonce;
    h.native_box = g.own_cats && config().net_native_box;
    h.continuing=g.continuing; h.challenge=g.challenge;
    _snprintf_s(h.name, sizeof(h.name), _TRUNCATE, "%s",
                net_role() == NetRole::Host ? "host" : "client");
    return h;
}

void send_our_hello() {
    net_send_hello(our_hello());
    g.hello_sent_at = GetTickCount64();
    g.phase = Phase::HelloSent;
}

void go_ready(const char* how) {
    // Idempotent. With one client this only ever ran once, so nothing guarded
    // it. With three, every accepted HELLO reaches here -- and re-running it
    // mid-run would re-init lockstep, follow, savefile, catsync and invsync
    // underneath a battle that is already in progress, wiping the roster
    // snapshot and the epoch that the whole desync check is keyed on. A player
    // joining must not disturb the players already playing.
    if (g.phase == Phase::Ready) return;
    g.phase = Phase::Ready;
    set_status("ready (%s)", how);
    log_line("SESSION", "handshake complete -- %s", how);
    savefile_init();
    if (!session_native_box()) session_gameplay(true);
    if (g.own_cats) expedition::init(net_role() == NetRole::Client, g.nonce ^ g.peer_nonce);
}

// Refuse one peer. On the host the session survives it -- the other players keep
// playing and the refused peer is simply never welcomed. On a client, being
// refused by the host is the end of the session, because the host is the only
// peer it has.
void refuse_peer(uint8_t peer, const char* why) {
    log_line("SESSION", "!! refusing peer %u: %s", (unsigned)peer, why);
    net_send_refuse_to(peer, why);
    if (net_role() != NetRole::Host) {
        g.phase = Phase::Refused;
        set_status("refused: %s", why);
    }
}

// Accept (or refuse) one peer's HELLO.
//
// Pulled out of session_update's poll loop because that loop STOPS RUNNING once
// this peer is Ready -- session_update returns early and lockstep_pump drains
// the queue instead. A HELLO arriving after that fell through lockstep's switch
// into `default: break;` and was discarded in silence, so the second client to
// join a host was never accepted, never welcomed, and never told why. It sat
// there having printed "connected" while the host printed nothing after "peer N
// connected".
//
// So this must be reachable from BOTH drain sites, which is what
// session_on_hello exists for.
void handle_hello(uint8_t from, const Hello& h) {
    char why[160];
    if (!check_peer(h, why, sizeof(why))) {
        // Refuse THAT peer, not the session. With one client those were the
        // same thing; with three they are not, and dropping everyone because a
        // latecomer showed up on the wrong build would be a worse bug than the
        // one being refused.
        refuse_peer(from, why);
        return;
    }
    log_line("SESSION", "peer %u '%s' accepted (proto %u)",
             (unsigned)from, h.name[0] ? h.name : "?", h.proto);

    if (g.own_cats && (g.phase == Phase::Ready || (g.peer_nonce && g.peer_nonce != h.expedition_nonce))) {
        if (h.expedition_nonce == g.peer_nonce) return; // duplicate HELLO
        refuse_peer(from, "Own cats requires a fresh session for both players.");
        return;
    }
    g.peer_nonce = h.expedition_nonce;
    g.peer_challenge=h.challenge;
    if (net_role() != NetRole::Host) {
        g.host_verified = from == kHostPeer;
        return;
    }

    // Answer with OUR hello, to this peer specifically.
    //
    // The broadcast in session_update only fires while the host is still in
    // Phase::Waiting, so it reaches the FIRST client and nobody after it. A
    // second player would then never see the host's build and gpak hashes and
    // would skip the compatibility check entirely -- the check that caught a
    // stale DLL presenting itself as a turn-0 desync. Every client must get
    // this, whatever phase the host is in.
    net_send_hello_to(from, our_hello());

    // The host owns the run, so it publishes the simulation stream. The client
    // does not need to reproduce the host's RNG *history*, only to arrive at
    // the same state -- and entering a battle does not re-seed (measured across
    // four launches, all entering at s0=967e2d6d328620b1).
    Welcome w{};
    if (uint64_t* s = rng_global_stream())
        for (int i = 0; i < 4; ++i) w.rng_state[i] = s[i];
    const Config& cfg = config();
    // Each peer's own net_control governs that peer. This list is the HOST's,
    // sent so the client can cross-check it: two cats claimed by both sides
    // would have both players driving one cat and is refused on receipt. A cat
    // claimed by neither is not detectable here -- it shows up as that cat
    // never acting, which is at least diagnosable from the roster both peers
    // print at battle start.
    w.cat_count = 0;
    for (uint32_t i = 0; i < cfg.net_control_count && i < 32; ++i)
        w.cats[w.cat_count++] = cfg.net_control[i];
    // To that peer only. A broadcast would re-welcome the players already in
    // the battle and hand them a fresh RNG state mid-run.
    if (!net_send_welcome_to(from, w)) {
        log_line("SESSION", "peer %u went away before admission", (unsigned)from);
        if (g.phase != Phase::Ready) g.peer_nonce = 0;
        return;
    }

    // Ordering matters: go_ready is what arms the savefile module on the very
    // first peer, and it is a no-op on every peer after that. Either way it has
    // to have happened before the catch-up send.
    go_ready("host");
    // Neither independent slot, nor the campaign from a previous session,
    // is a catch-up checkpoint. Wait for both native slot choices.
    if (g.own_cats) return;

    // Route joiner catch-up by host phase: when the host is in House or
    // adventure preparation, publish the active House checkpoint + live
    // House baseline instead of the adventure-only follow/runhist burst.
    if (house_catchup(from)) return;

    // A peer that joined after the save was already published gets it now.
    // Without this it would be accepted and welcomed and then sit forever on a
    // save-selection screen whose input is suppressed, waiting for a broadcast
    // that already happened.
    savefile_catchup(from);

    // ...and the run state on top of it. THE SAVE IS NOT ENOUGH, in either
    // direction, which is why both of these happen and neither replaces the
    // other:
    //
    //   * a peer whose PROCESS restarted has nothing and needs the save -- it
    //     is the only way to construct a run, and it is what carries the map,
    //     whose per-node MapNode+0x118 seeds are what make two peers roll the
    //     same battle;
    //   * a peer that only lost the SOCKET still has its run, declines the
    //     save (see savefile_on_message) and needs exactly this: the cats and
    //     the inventory as they stand now, rather than at whatever node it was
    //     last told about.
    //
    // The forget() calls are load-bearing. Both publishers dedupe against the
    // last push, and that cache is per-RUN, not per-peer -- so without them a
    // reconnecting peer would be told only about whatever happened to change
    // since the last map node, and nothing about the rest.
    //
    // Both publish by broadcast, so peers already in the session are re-sent
    // state they already have. That is idempotent (the client resolves by cat
    // id and applies over itself) and a reconnect is rare; a per-peer push
    // would be the better shape if this ever runs hot.
    catsync_forget();
    invsync_forget();
    runhist_forget();
    catsync_publish("a peer joined or reconnected");
    invsync_publish("a peer joined or reconnected");
    // The used-event list belongs in the same burst and for the same reason: a
    // peer whose process restarted has the history that was in the save, which
    // is the run's state at the last checkpoint rather than now.
    runhist_publish("a peer joined or reconnected");

    // ...and finally WHERE the run is. Order is load-bearing and it is the
    // same order follow_on_enter_node uses for the live path: save, then cats
    // and inventory, then the node. The joiner acts on the node the moment it
    // can, and a battle built before its cats arrive is a battle built from the
    // wrong cats.
    follow_catchup(from);
    draft_catchup(from);

    // The decisions already taken in the battle it is walking into. Must come
    // after the node -- these name a battle_id the peer does not recognise
    // until it has entered that node, and until then they would sit in its
    // pending queue as "a battle we have not reached". Which is survivable
    // (they are held, not dropped) but the ordering makes the log readable.
    lockstep_catchup(from);
}

} // namespace

// ---------------------------------------------------------------------------

void session_on_hello(uint8_t from, const Hello& h) { handle_hello(from, h); }

namespace {

void note_action(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf_s(g.last_action, sizeof(g.last_action), _TRUNCATE, fmt, ap);
    va_end(ap);
    log_line("SESSION", "%s", g.last_action);
}

// Open a socket in one role and arm the handshake. The one path into a live
// session, whether the ini asked for it at launch or somebody pressed a button
// forty minutes in -- so a runtime connect cannot drift from the launch one.
bool begin(bool host, const char* addr, uint16_t port, uint64_t friend_id = 0,
           const char* code = nullptr) {
    g.host_verified = false;
    g.checked_save_support = false;
    g.nonce = g.peer_nonce = 0;
    g.challenge=g.peer_challenge={};
    g.continuing=continuity::reconnecting();
    if (!continuity::connect_as(host,friend_id!=0 || code!=nullptr) ||
        (g.continuing && (!g.own_cats || !config().net_native_box))) {
        set_status("Resume requires the original role and transport.");
        return false;
    }
    if (!g.continuing && g.own_cats && config().net_native_box && savefile_local_selected() && !savefile_local_ready()) {
        set_status("Select your own save and connect from home before adventure.");
        config_clear_role();
        return false;
    }
    if (g.own_cats && (!config().ui || !config().net_control_auto ||
                        !config().net_follow || !tune::kHouseCoop)) {
        set_status("Own cats requires UI, follow and auto control.");
        config_clear_role();
        return false;
    }
    if (g.own_cats && (BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&g.nonce),
                       sizeof(g.nonce), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0 || !g.nonce ||
                       (config().net_native_box && BCryptGenRandom(nullptr,g.challenge.data(),
                           ULONG(g.challenge.size()),BCRYPT_USE_SYSTEM_PREFERRED_RNG)!=0))) {
        set_status("Could not generate an expedition ID.");
        config_clear_role();
        return false;
    }
    g.started       = true;
    g.dropped_types = 0;   // a fresh session gets a fresh set of warnings

    // BEFORE the socket, because five modules and six hooks read the role and
    // not the socket. A session started from the panel in a process launched
    // with role = off used to leave config().net_role saying "off" forever:
    // net_role() was right, so cursors, follow, choice and lockstep worked, and
    // savefile, catsync, invsync, runhist and aim quietly never armed. The
    // client connected, saw the host's mouse, and never received the run.
    //
    // Doing it here rather than in apply_request covers session_start() too,
    // where it is a no-op because the file already said host or client.
    if (config_set_role(host)) {
        log_line("SESSION", "role set to %s by the connect button -- mgmp.json said "
                            "'off', so the co-op hooks were skipped at startup and "
                            "are being installed now",
                 host ? "host" : "client");
        const int late = hooks_install_late();
        if (late)
            log_line("SESSION", "installed %d hook(s) that role = off had skipped",
                     late);
        else if (!hooks_is_live(T_SFStoreBlob) || !hooks_is_live(T_SFLoadBlob))
            log_line_lvl(LogLevel::Error, "SESSION",
                         "!! no hooks could be installed late -- this session will "
                         "run without the inventory serializer, the facing freeze "
                         "and the combat lock. Set net.role in mgmp.json and "
                         "restart.");
    }

    // Computed once per process, not per session: hashing the gpak index is
    // ~1 MiB of file read and neither hash can change while the process lives.
    if (!g.gpak_hash && !g.build_hash) {
        g.gpak_hash  = hash_gpak();
        g.build_hash = hash_build();
        log_line("SESSION", "data identity: gpak %016llx build %016llx",
                 (unsigned long long)g.gpak_hash, (unsigned long long)g.build_hash);
    }

    const bool opened = (friend_id || code) ? net_steam_start(host, friend_id, code)
                                            : (host ? net_host(port, config().net_loopback_only, g.own_cats)
                                                    : net_join(addr, port));
    if (!opened) {
        set_status("failed: %s", net_error());
        net_shutdown();
        config_clear_role();
        g.phase = Phase::Off;
        // Left started = false so another attempt is possible. A failed dial is
        // the single most likely thing to want to retry, and the reconnect
        // testing this exists for consists mostly of retrying.
        g.started = false;
        return false;
    }

    g.phase = Phase::Waiting;
    if (code) set_status(host ? "waiting for room requests" : "waiting for host approval");
    else if (friend_id) set_status("waiting for Steam friend");
    else if (host) set_status("hosting on port %u", (unsigned)port);
    else      set_status("joining %s:%u", addr, (unsigned)port);
    return true;
}

// Apply whatever the panel asked for, at the top of a frame rather than in the
// middle of one. See the header note on session_request_host.
void apply_request() {
    const Request req = g.request;
    if (req == Request::None) return;
    g.request = Request::None;

    if (req == Request::Approve || req == Request::Reject) {
        const bool approve = req == Request::Approve;
        if (!steam::decide(g.req_friend, g.req_attempt, approve))
            note_action("!! Room request expired or Steam unavailable.");
        else {
            if (approve) set_status("connecting to approved player");
            note_action(approve ? "Room request approved." : "Room request declined.");
        }
        return;
    }

    // Always tear down first, whichever way round. Host-while-hosting and
    // join-while-joined both mean "start over" -- that is what the button is
    // for during a reconnect test -- and net_host would otherwise fail to bind
    // a port this process still holds.
    if (g.started || net_active()) {
        steam::stop(true);
        session_shutdown();
        if (req == Request::Disconnect)
            note_action("disconnected on request from the panel");
    } else if (req == Request::Disconnect) {
        note_action("disconnect requested, but there was no session");
        return;
    }

    if (req == Request::Disconnect) return;

    if (req == Request::RoomHost || req == Request::RoomJoin) {
        const bool host = req == Request::RoomHost;
        if (begin(host, nullptr, 0, 0, g.req_code))
            note_action(host ? "Steam room created." : "Steam room request sent.");
        else note_action("!! %s", g.status);
        return;
    }
    if (req == Request::SteamHost || req == Request::SteamJoin) {
        const bool host = req == Request::SteamHost;
        if (g.req_friend && begin(host, nullptr, 0, g.req_friend))
            note_action("Steam %s requested", host ? "host" : "join");
        else note_action("!! Steam failed: %s", g.status);
        return;
    }
    const bool host = (req == Request::Host);
    if (begin(host, g.req_addr, g.req_port)) {
        if (host) note_action("hosting on port %u (from the panel)", (unsigned)g.req_port);
        else      note_action("dialling %s:%u (from the panel)", g.req_addr,
                              (unsigned)g.req_port);
    } else {
        note_action("!! could not %s: %s", host ? "host" : "connect", g.status);
    }
}

} // namespace

bool session_start() {
    if (g.started) return g.phase != Phase::Off;

    const Config& cfg = config();
    g.own_cats = cfg.net_own_cats;
    bool host   = _stricmp(cfg.net_role, "host") == 0;
    bool client = _stricmp(cfg.net_role, "client") == 0;
    if (!host && !client) {
        // The default. No socket is opened -- but the panel's connect controls
        // can still open one later, which is why session_start's `started`
        // latch is no longer set on this path.
        set_status("off");
        return false;
    }

    return begin(host, cfg.net_addr, cfg.net_port);
}

void session_request_host(uint16_t port) {
    g.request  = Request::Host;
    g.req_port = port;
}

void session_request_join(const char* addr, uint16_t port) {
    g.request  = Request::Join;
    g.req_port = port;
    _snprintf_s(g.req_addr, sizeof(g.req_addr), _TRUNCATE, "%s", addr ? addr : "");
}

void session_request_steam(bool host, uint64_t friend_id) {
    if (!friend_id) return;
    g.req_friend = friend_id;
    g.request = host ? Request::SteamHost : Request::SteamJoin;
}

void session_request_room(const char* code) {
    if (net_active() || session_request_pending()) return;
    g.request = code ? Request::RoomJoin : Request::RoomHost;
    strncpy_s(g.req_code, code ? code : "", _TRUNCATE);
}

void session_room_decide(uint64_t id, uint64_t attempt, bool approve) {
    if (!steam::in_room() || session_request_pending()) return;
    g.req_friend = id;
    g.req_attempt = attempt;
    g.request = approve ? Request::Approve : Request::Reject;
}

void session_request_disconnect() { g.request = Request::Disconnect; }

bool        session_request_pending() { return g.request != Request::None; }
const char* session_last_action()     { return g.last_action; }

bool session_native_box() { return session_own_cats() && config().net_native_box; }

expedition::Partners session_partners() {
    expedition::Partners p;
    if (!session_native_box()) return p;
    const bool host=net_role()==NetRole::Host;
    p.build=g.build_hash; p.resources=g.gpak_hash;
    if (steam::active()) {
        p.host=host?steam::local_id():steam::peer_id();
        p.guest=host?steam::peer_id():steam::local_id();
        if (!p.host || !p.guest) return {};
    }
    const auto& a=host?g.challenge:g.peer_challenge;
    const auto& b=host?g.peer_challenge:g.challenge;
    std::copy(a.begin(),a.end(),p.key.begin());
    std::copy(b.begin(),b.end(),p.key.begin()+a.size());
    return p;
}

void session_gameplay(bool active) {
    if (active==g.gameplay) return;
    g.gameplay=active;
    if (active) {
        lockstep_init();
        follow_init();
        draft_init();
        leave_init();
        catsync_init();
        invsync_init();
        runhist_init();
        nodehash_init();
        aim_init();
        choice_init();
        cursor_init();
        overlay_init();
        house_init();
        if (session_native_box()) { catsync_forget(); invsync_forget(); runhist_forget(); }
        return;
    }
    // A native retry really leaves the battle. A shared-campaign rejoin,
    // by contrast, must retain its live roster across a socket reconnect.
    if (session_native_box()) lockstep_leave_run();
    cursor_shutdown();
    overlay_shutdown();
    house_shutdown();
    leave_shutdown();
    catsync_shutdown();
    invsync_shutdown();
    runhist_shutdown();
    nodehash_shutdown();
    aim_shutdown();
    follow_shutdown();
    draft_shutdown();
    choice_shutdown();
    lockstep_shutdown();
}

void session_shutdown() {
    if (!g.started) return;
    continuity::disconnect();
    session_gameplay(false);
    savefile_shutdown();
    expedition::reset();
    net_shutdown();
    config_clear_role();
    set_status("off");
    g.phase = Phase::Off;
    g.started = false;
}

void session_update() {
    // Drop failed sessions on the game thread, outside any queue drain. The
    // save-selection hook follows config().net_role even without a socket.
    // Leaving it set to "client" would eat solo clicks after a failed join.
    if (g.phase == Phase::Refused || g.phase == Phase::Disconnected) {
        char reason[sizeof(g.status)]{};
        strcpy_s(reason, g.status);
        if (steam::active()) {
            net_steam_pump(); // give an outgoing REFUSE a chance to flush
            steam::stop(true);
        }
        session_shutdown();
        set_status("%s", reason);
        note_action("!! %s", reason);
    }
    // BEFORE the early return below, deliberately: a Host or Join pressed with
    // no session at all arrives with phase == Off, which is precisely the state
    // that return exists to skip.
    continuity::offline_pump();
    apply_request();
    if (g.phase==Phase::Waiting && !g.checked_save_support) {
        g.checked_save_support = true;
        if (!save_support()) {
            steam::stop(true);
            session_shutdown();
            set_status("Required save hooks unavailable. Check the game build.");
            note_action("!! %s", g.status);
            return;
        }
    }
    net_steam_pump();
    if (config().ui && !net_active()) steam::listen_for_invites();

    if (g.phase == Phase::Off) { savefile_solo_pump(); return; }

    // Send our HELLO as soon as the socket is up. Both sides do this
    // unconditionally, so neither has to know who speaks first.
    if (g.phase == Phase::Waiting && net_state() == NetState::Connected)
        send_our_hello();

    if (g.phase == Phase::Ready) {
        if (g.gameplay) lockstep_pump();
        else {
            // Private homes never dispatch House/Inventory/Action frames.
            NetMsg m{};
            while (net_poll(m)) {
                if (m.type==MSG_EXPEDITION) expedition::receive(m.from,m.expedition);
                else if (m.type==MSG_SAVEFILE) savefile_on_message(m.savefile);
                else if (m.type==MSG_HELLO) session_on_hello(m.from,m.hello);
                else if (m.type==MSG_HOSTLEFT) expedition::interrupt("Host left.",false);
                // Pump transitions before reading the next packet. A route
                // commit can precede a prep preview in the very same burst,
                // just as MapLoaded can precede the first gameplay packet.
                const bool barrier=m.type==MSG_EXPEDITION &&
                    (m.expedition.op==ExpeditionOp::MapLoaded || m.expedition.op==ExpeditionOp::HomeLoaded ||
                     m.expedition.op==ExpeditionOp::Continuity || m.expedition.op==ExpeditionOp::Route);
                net_msg_release(m);
                if (barrier) break;
            }
        }
        expedition::pump();
        if (g.gameplay) draft_tick();
        // The host's save is published from here rather than at the click,
        // because the click routinely happens before a peer has connected --
        // and, on a new game, before the file it names exists on disk.
        savefile_pump();
        // Watches the loaded-scene list on both roles: the host for its own
        // departure, the client for its arrival back on the menu.
        if (g.gameplay) leave_pump();

        const NetState ns = net_state();
        if (ns == NetState::Closed || ns == NetState::Failed) {
            g.phase = Phase::Disconnected;
            if (g.own_cats) {
                // On the next frame teardown resets the expedition's review
                // panel. Keep the local outcome visible through that reset.
                set_status(expedition::trip().stage() == expedition::Stage::Applied
                           ? "Disconnected after saving locally. See mgmp_backups beside the save."
                           : "Partner disconnected. Original preserved. Start a new session.");
                log_line("SESSION", "!! %s (%s)", g.status, net_error());
            } else if (ns == NetState::Failed) {
                set_status("failed: %s", net_error());
                log_line("SESSION", "!! connection failed in Ready phase: %s", net_error());
            } else {
                const char* why = net_error();
                if (why && why[0]) {
                    set_status("disconnected (%s) -- press Join to reconnect", why);
                    log_line("SESSION", "!! connection closed in Ready phase (%s) -- ready to reconnect", why);
                } else {
                    set_status("disconnected -- press Join to reconnect");
                    log_line("SESSION", "!! connection closed in Ready phase -- ready to reconnect");
                }
            }
        }
        return;
    }

    // Handshake messages are drained here rather than in lockstep_pump, so
    // lockstep never has to know about a state it cannot act in.
    NetMsg m{};
    while (net_poll(m)) {
        switch (m.type) {
            case MSG_HELLO:
                handle_hello(m.from, m.hello);
                // WELCOME can already have elicited a resume Auth. Leave the
                // rest of the queue for the Ready handler, as the client does.
                if (g.phase == Phase::Ready || g.phase == Phase::Refused) {
                    net_msg_release(m);
                    return;
                }
                break;


            // Membership changed: someone joined or left. Logged on every peer
            // because the control split is derived from this list, so a session
            // that splits cats wrongly is diagnosed by comparing these lines
            // before anything else.
            case MSG_PEERS: {
                char list[64] = {};
                int  off = 0;
                for (uint8_t i = 0; i < m.peers.count && off < (int)sizeof(list) - 8; ++i)
                    off += _snprintf_s(list + off, sizeof(list) - off, _TRUNCATE,
                                       "%s%u", i ? "," : "", (unsigned)m.peers.ids[i]);
                log_line("SESSION", "peers: %u in session [%s] -- we are peer %u%s",
                         (unsigned)m.peers.count, list, (unsigned)m.peers.you,
                         m.peers.you == kHostPeer ? " (host)" : "");
                break;
            }

            case MSG_WELCOME:
                if (net_role() == NetRole::Client) {
                    if (m.from != kHostPeer || !g.host_verified || net_self() == kNoPeer ||
                        (g.own_cats && (net_self() != 1 || net_peer_count() != 2))) {
                        refuse_peer(m.from, "Missing compatible host HELLO or roster.");
                        return;
                    }
                    // Refuse an overlapping split before anything else: two
                    // players driving one cat produces two decisions for one
                    // brain, which is a desync on the very first turn either
                    // of them acts.
                    const Config& cfg = config();
                    for (uint8_t i = 0; i < m.welcome.cat_count; ++i) {
                        for (uint32_t j = 0; j < cfg.net_control_count; ++j) {
                            if (m.welcome.cats[i] != cfg.net_control[j]) continue;
                            char why[160];
                            _snprintf_s(why, sizeof(why), _TRUNCATE,
                                        "both peers claim cat %u in net_control",
                                        (unsigned)m.welcome.cats[i]);
                            refuse_peer(m.from, why);
                            return;
                        }
                    }
                    log_line("SESSION", "host controls %u cat(s)", m.welcome.cat_count);

                    // The host's simulation stream is REPORTED, not adopted.
                    //
                    // Adopting it here would be wrong: the handshake happens
                    // whenever both instances are up -- at the main menu, most
                    // likely -- and the battle starts much later. Between the
                    // two, each peer consumes TLS+0x178 independently (cat
                    // generation, cosmetics, menu rolls), so a state copied at
                    // connect is stale long before the first roll that matters.
                    // Worse, writing another peer's state into a live stream
                    // mid-menu perturbs whatever the local game was mid-way
                    // through.
                    //
                    // The first milestone gets its shared seed the documented
                    // way instead: copy the host's save file. Entering a battle
                    // does not re-seed -- measured across four launches, all
                    // entering at s0=967e2d6d328620b1 -- so the seed travels
                    // with the save. What this comparison buys is that a
                    // MISMATCH is reported here, at connect, with an actionable
                    // message, rather than as an inexplicable desync on turn 3.
                    // Reported, never compared. The handshake completes during
                    // the loading screen -- measured: both peers connected
                    // before either had loaded a save -- so at this moment
                    // neither stream has been seeded from a save file yet and a
                    // difference here means nothing at all. An earlier version
                    // warned "the two saves are not the same file" here, which
                    // was alarming and wrong on both counts.
                    //
                    // The comparison that does mean something is the per-turn
                    // HASH, whose rng_hash covers this same 32-byte state at a
                    // point where both peers are in the same battle.
                    if (uint64_t* s = rng_global_stream())
                        log_line("SESSION", "sim stream at connect: ours s0=%016llx, "
                                 "host s0=%016llx (informational -- no save is "
                                 "loaded yet; the turn hash is the real check)",
                                 (unsigned long long)s[0],
                                 (unsigned long long)m.welcome.rng_state[0]);
                    go_ready("client");
                    // STOP DRAINING HERE.
                    //
                    // go_ready does not end this loop, and everything after
                    // WELCOME in the host's burst -- SAVEFILE, CATDATA,
                    // INVENTORY -- has no case in this switch. They would fall
                    // into `default` and be dropped, while this peer was
                    // already Ready and perfectly able to handle them.
                    //
                    // Measured 2026-08-26: a client reconnecting to a host
                    // mid-adventure sat on "waiting for the host to choose a
                    // save file" while its own byte counter showed the 73728
                    // byte save had arrived. Breaking out lets lockstep_pump,
                    // which owns the Ready path, take the rest of the queue on
                    // the very next line.
                    net_msg_release(m);
                    if (g.gameplay) lockstep_pump();
                    return;
                }
                break;

            case MSG_REFUSE:
                if (net_role() == NetRole::Host) {
                    // A mismatched client refusing our HELLO must not wedge the
                    // host into Phase::Refused -- otherwise session_update stops
                    // draining the queue and no reconnecting client can ever
                    // complete a handshake until the host restarts.
                    log_line("SESSION", "!! peer %u refused us: %s (dropping peer, host stays up)",
                             (unsigned)m.from, m.refuse);
                    net_disconnect_peer(m.from, m.connection);
                    break;
                }
                g.phase = Phase::Refused;
                set_status("peer refused: %s", m.refuse);
                log_line("SESSION", "!! peer refused us: %s", m.refuse);
                return;

            // NOT silent, deliberately.
            //
            // This is the second time a quiet `default` in a drain loop cost a
            // session: once when a second client's HELLO fell through
            // lockstep_pump's, and again when a reconnecting client's SAVEFILE
            // fell through this one. A message this peer is not ready for is a
            // fact worth one line -- and exactly one, because the sender may
            // repeat it.
            default:
                if (m.type < 32 && !(g.dropped_types & (1u << m.type))) {
                    g.dropped_types |= (1u << m.type);
                    log_line("SESSION", "!! dropped a type-%u message from peer %u "
                                        "that arrived before this peer was ready "
                                        "-- if the run misbehaves, this is why",
                             (unsigned)m.type, (unsigned)m.from);
                }
                break;
        }
        // MSG_SAVEFILE owns memory, and it CAN arrive here: the host's
        // savefile_catchup sends from inside its HELLO handler, which is well
        // before this peer reaches Ready. The comment that used to sit here
        // said the opposite and was the premise the drop above relied on.
        net_msg_release(m);
    }

    if (net_state() == NetState::Failed) {
        g.phase = Phase::Disconnected;
        set_status("failed: %s", net_error());
    } else if (net_state() == NetState::Closed) {
        g.phase = Phase::Disconnected;
        const char* why = net_error();
        if (why && why[0]) set_status("peer disconnected (%s)", why);
        else               set_status("peer disconnected");
    } else if (g.phase==Phase::HelloSent && net_role()==NetRole::Client &&
               GetTickCount64()-g.hello_sent_at > 90000) {
        g.phase = Phase::Disconnected;
        set_status("Host handshake timed out. Check both mod versions.");
    }
}

bool session_ready() {
    // Phase::Ready keeps draining traffic for an established session, even
    // after the last client leaves a TCP host. It is not a playable party.
    if (g.phase != Phase::Ready || !net_active() || net_peer_count() < 2) return false;
    if (!g.own_cats) return true;
    return expedition::trip().stage() != expedition::Stage::Aborted &&
           net_link_active(net_role() == NetRole::Host ? 1 : kHostPeer);
}
bool        session_own_cats() { return g.started && g.own_cats; }
bool        session_wants_own_cats() { return g.own_cats; }
void        session_set_own_cats(bool value) {
    if (config().test_copy) value = true;
    if (!g.started && !net_active() && !session_request_pending()) g.own_cats = value;
}
const char* session_status() { return g.status; }

} // namespace mgmp
