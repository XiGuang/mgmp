// mgmp_savefile.cpp -- see mgmp_savefile.h.

#include "mgmp_savefile.h"
#include "mgmp_expedition.h"
#include "mgmp_continuity.h"
#if defined(MGMP_LOCAL_HOME_PROBE) && defined(MGMP_LIVE_CONTROL)
#include "mgmp_local_resume.h"
#endif
#include "mgmp_leave.h"
#include "mgmp_lockstep.h"
#include "mgmp_invsync.h"
#include "mgmp_session.h"
#include "mgmp_house.h"
#include "mgmp_hooks.h"
#include "mgmp_steam.h"
#include "mgmp_net.h"
#include "mgmp_config.h"
#include "mgmp_tuning.h"
#include "mgmp_mem.h"
#include "mgmp_log.h"
#include "mgmp_addresses.h"
#include "mgmp_resolve.h"
#include "mgmp_follow.h"   // follow_on_map
// A slot click starts a run, which makes the three per-run dedupe caches stale.
// See the block in savefile_on_slot_click.
#include "mgmp_catsync.h"
#include "mgmp_invsync.h"
#include "mgmp_runhist.h"

#include <windows.h>
#include <shlobj.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace mgmp {
#if defined(MGMP_SESSION_TEST)
const wchar_t* test_session_root();
#endif
namespace {

// SaveSelection+0x38 is a std::vector<std::string>: { begin@0x38, end@0x40,
// cap_end@0x48 }, stride 32. Read three ways that agree --
//   * SaveSelection::init assigns three elements into it via the vector
//     assign helper at 0x1400EC700 (rcx = this+0x38, r8d = 3), once for the
//     campaignNN.sav array and once for steamcampaignNN.sav;
//   * init then computes the element count as (end - begin) >> 5 at 0x1401B9A07;
//   * the ContinueFile transition lambda indexes it as
//     `(slot << 5) + [this+0x38]` and hands the result to MewDirector::init.
constexpr uintptr_t kSaveSel_NamesBegin = 0x38;
constexpr uintptr_t kSaveSel_NamesEnd   = 0x40;
constexpr size_t    kStdStringSize      = 32;

// More than the three the screen shows, so a build with more slots is read
// rather than silently truncated.
constexpr uint32_t kMaxSlots = SaveSlotPanel::capacity;

struct Names {
    uint32_t count = 0;
    char     v[kMaxSlots][64] = {};
};

#ifdef MGMP_LOCAL_HOME_PROBE
// One trip, one native Play, one previewed lab card. Never accept a filename
// from a peer or let a later session inherit a queued request.
uint64_t probe_play_run = 0;
bool probe_requested = false;
#endif

struct SlotList {
    SaveSlotPanel panel;
    Names names;
    int pending = -1;
    ULONGLONG visible_until = 0;
    bool refresh = false;
};
// There can be many FrameBegin calls per native SaveSelection::update on a
// high-refresh-rate display. Expire by elapsed time, not by render count.
constexpr ULONGLONG kSlotPageGraceMs = 750;

bool read_slot_names(const void* ss, Names& out) {
    out.count = 0;
    if (!ss) return false;
    const uint8_t* begin = nullptr;
    const uint8_t* end   = nullptr;
    if (!mem_read((const uint8_t*)ss + kSaveSel_NamesBegin, &begin, sizeof(begin))) return false;
    if (!mem_read((const uint8_t*)ss + kSaveSel_NamesEnd,   &end,   sizeof(end)))   return false;
    if (!begin || end < begin) return false;

    size_t bytes = (size_t)(end - begin);
    if (bytes % kStdStringSize) return false;              // not this vector
    size_t n = bytes / kStdStringSize;
    if (n == 0 || n > kMaxSlots) return false;

    for (size_t i = 0; i < n; ++i) {
        if (!mem_read_std_string(begin + i * kStdStringSize, out.v[i], sizeof(out.v[i])))
            return false;
        // Every shipped slot name ends in .sav. Checking it is what stops a
        // wrong offset from being mistaken for a valid roster of file names --
        // the same "gate on evidence, not on the offset being right" rule the
        // per-turn state hash follows.
        size_t len = strlen(out.v[i]);
        if (len < 5 || _stricmp(out.v[i] + len - 4, ".sav") != 0) return false;
    }
    out.count = (uint32_t)n;
    return true;
}

// --- the save directory ----------------------------------------------------
//
// <roaming appdata>\Glaiel Games\Mewgenics\<account id>\saves.
//
// TWO HALVES, RESOLVED TWO DIFFERENT WAYS, BOTH DELIBERATE.
//
// The root comes from SHGetFolderPathW(CSIDL_APPDATA) because that is the call
// the GAME makes: it reaches it through SDL_GetPrefPath, and the binary
// contains no "APPDATA" string anywhere -- so the environment variable is a
// proxy for the answer, not the answer. They agree on an ordinary desktop and
// diverge exactly where it would be hardest to debug (a launcher that overrides
// the variable, a roaming profile, a service context). Matching the game's own
// API means we cannot write a save into a directory the game will never read.
// The variable is kept only as a fallback for the case where the shell call
// fails outright.
//
// Match the active Steam account first. Without Steam, independent saves
// require an unambiguous local directory. Shared mode retains its fallback.
bool resolve_save_dir(wchar_t* out, size_t out_len) {
    out[0] = 0;
    wchar_t appdata[MAX_PATH] = {};
#if defined(MGMP_SESSION_TEST)
    // The link test must never fall through to a user's real AppData.
    wcscpy_s(appdata, test_session_root());
#else
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr,
                                SHGFP_TYPE_CURRENT, appdata)) || !appdata[0]) {
        // Only if the shell call fails. Logged, because from here on we are no
        // longer guaranteed to be looking where the game looks.
        if (!GetEnvironmentVariableW(L"APPDATA", appdata, MAX_PATH)) {
            log_line("SAVEFILE", "!! neither SHGetFolderPath(CSIDL_APPDATA) nor "
                                 "%%APPDATA%% resolved -- cannot find the save directory");
            return false;
        }
        log_line("SAVEFILE", "!! SHGetFolderPath(CSIDL_APPDATA) failed; falling back "
                             "to %%APPDATA%%, which is not necessarily where the "
                             "game looks");
    }

#endif
    wchar_t root[MAX_PATH];
    _snwprintf_s(root, _TRUNCATE, L"%s\\Glaiel Games\\Mewgenics", appdata);

    wchar_t glob[MAX_PATH];
    _snwprintf_s(glob, _TRUNCATE, L"%s\\*", root);

    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(glob, &fd);
    if (h == INVALID_HANDLE_VALUE) {
        log_line("SAVEFILE", "!! no Mewgenics app-data directory under %ls", root);
        return false;
    }

    wchar_t  best[MAX_PATH] = {};
    const auto account = steam::local_id();
    wchar_t active[32]{};
    if (account) swprintf_s(active, L"%llu", (unsigned long long)account);
    bool matched = false;
    FILETIME best_time{};
    int      found = 0;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        if (fd.cFileName[0] == L'.') continue;

        wchar_t cand[MAX_PATH];
        _snwprintf_s(cand, _TRUNCATE, L"%s\\%s\\saves", root, fd.cFileName);
        DWORD attr = GetFileAttributesW(cand);
        if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) continue;

        ++found;
        if (account && !wcscmp(active, fd.cFileName)) {
            wcscpy_s(best, cand);
            matched = true;
            break;
        }
        if (found == 1 || CompareFileTime(&fd.ftLastWriteTime, &best_time) > 0) {
            wcscpy_s(best, cand);
            best_time = fd.ftLastWriteTime;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    if ((session_own_cats() || config().test_copy || session_wants_own_cats()) && !matched && (account || found > 1)) {
        log_line("SAVEFILE", "!! could not uniquely identify the local Steam account");
        return false;
    }

    if (!found) {
        log_line("SAVEFILE", "!! found no <account>\\saves directory under %ls", root);
        return false;
    }
    if (!matched && found > 1)
        log_line("SAVEFILE", "%d account directories under %ls -- using the most "
                             "recently written one", found, root);
    wcscpy_s(out, out_len, best);
    return true;
}

// --- whole-file I/O --------------------------------------------------------

uint8_t* read_whole_file(const wchar_t* path, uint32_t& size_out, uint64_t& mtime_out) {
    size_out = 0; mtime_out = 0;
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return nullptr;

    LARGE_INTEGER sz{};
    FILETIME      ft{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || sz.QuadPart > (LONGLONG)kMaxSaveBytes) {
        CloseHandle(h);
        return nullptr;
    }
    if (GetFileTime(h, nullptr, nullptr, &ft))
        mtime_out = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;

    uint32_t n = (uint32_t)sz.QuadPart;
    uint8_t* buf = (uint8_t*)malloc(n);
    if (!buf) { CloseHandle(h); return nullptr; }

    DWORD got = 0;
    bool ok = ReadFile(h, buf, n, &got, nullptr) && got == n;
    CloseHandle(h);
    if (!ok) { free(buf); return nullptr; }
    size_out = n;
    return buf;
}

bool write_whole_file(const wchar_t* path, const uint8_t* data, uint32_t n) {
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, nullptr,
                           CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD put = 0;
    bool ok = WriteFile(h, data, n, &put, nullptr) && put == n;
    if (ok) ok = FlushFileBuffers(h) != FALSE;
    const DWORD error = ok ? ERROR_SUCCESS : GetLastError();
    CloseHandle(h);
    if (!ok) DeleteFileW(path);
    SetLastError(error);
    return ok;
}

// Never truncate or remove an existing .tmp file. Only clean up the specific
// file that this attempt created, including on a sharing violation.
bool replace_mirror(const wchar_t* path, const uint8_t* bytes, uint32_t size) {
    wchar_t temp[MAX_PATH];
    static uint64_t attempt = 0;
    if (_snwprintf_s(temp, _TRUNCATE, L"%s.%llu.%llu.tmp", path,
                     GetTickCount64(), ++attempt) < 0 || !write_whole_file(temp, bytes, size))
        return false;
    if (MoveFileExW(temp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        return true;
    const DWORD error = GetLastError();
    DeleteFileW(temp);
    SetLastError(error);
    return false;
}

bool back_up(const wchar_t* dir, const wchar_t* name) {
    // Own cats creates a new unique mirror. Repeated House ticks must not
    // accumulate full copies beside the player's actual settlement backup.
    if (session_own_cats()) return true;
    wchar_t src[MAX_PATH];
    if (_snwprintf_s(src, _TRUNCATE, L"%s\\%s", dir, name)<0) return false;
    if (GetFileAttributesW(src) == INVALID_FILE_ATTRIBUTES) return true;   // nothing there

    wchar_t bdir[MAX_PATH];
    if (_snwprintf_s(bdir, _TRUNCATE, L"%s\\mgmp_backups", dir)<0) return false;
    CreateDirectoryW(bdir, nullptr);

    SYSTEMTIME t{};
    GetLocalTime(&t);
    wchar_t dst[MAX_PATH];
    if (_snwprintf_s(dst, _TRUNCATE, L"%s\\%s.%04u%02u%02u-%02u%02u%02u-%03u.bak",
                     bdir, name, t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond,
                     t.wMilliseconds)<0) return false;

    if (!CopyFileW(src, dst, TRUE)) {
        log_line("SAVEFILE", "!! could not back up %ls (win32 %lu) -- NOT overwriting it",
                 name, GetLastError());
        return false;
    }
    log_line("SAVEFILE", "backed up the local %ls to mgmp_backups", name);
    return true;
}

// The file the client's copy of the host's run lives in.
//
// Deliberately not one of the game's own names, and deliberately short: at <=15
// characters it fits MSVC's small-string optimisation, so the std::string image
// we hand to MewDirector::init is entirely self-contained -- 16 bytes of
// inline text, no heap pointer, nothing for the game's allocator to own or
// free. A longer name would need a heap buffer, and a callee that move-assigned
// from it would then try to free our memory with its allocator.
char staged_name[16]{};
const char* coop_save_name() {
    if (staged_name[0]) return staged_name;
    static char name[16]{};
    if (!name[0]) sprintf_s(name, "mg%08lx.sav", GetCurrentProcessId());
    return name;
}

// MSVC std::string, the 32-byte layout already confirmed as the stride of
// SaveSelection's name vector: { union { char buf[16]; char* ptr; }, size, cap }.
struct StdStringImage {
    char     buf[16];
    uint64_t size;
    uint64_t cap;
};

// ---------------------------------------------------------------------------

using WalCheckpoint = int(__fastcall*)(void*, const char*, int, int*, int*);

struct State {
    WalCheckpoint wal_checkpoint = nullptr;
    bool on        = false;
    bool is_client = false;
    bool inited    = false;   // ensure_state has run, NOT "the handshake finished"
    bool announced = false;   // savefile_init printed the banner line

    wchar_t dir[MAX_PATH] = {};
    bool    have_dir  = false;
    bool    dir_tried = false;

    // --- host ---
    bool     have_slot   = false;
    uint32_t slot        = 0;
    char     name[64]    = {};
    uint64_t click_mtime = 0;     // the file's mtime when the host committed
    bool     published   = false;
    uint32_t publish_tries = 0;
    // sub_1403B9CE0(MewDirector*), resolved once and prologue-checked. Null
    // means "do not call it", which is a degraded publish (a stale checkpoint,
    // announced as such) rather than a disabled feature.
    void   (*save_adventure)(void*) = nullptr;
    const void** director_slot = nullptr;
    bool     said_no_flush = false;
    bool     said_mid_node = false;

    // --- client ---
    uint8_t* blob      = nullptr;
    uint32_t blob_size = 0;
    uint64_t blob_hash = 0;
    uint32_t peer_slot = 0;
    char     peer_name[64] = {};
    bool     pending   = false;   // a save arrived and has not been applied
    // The verified first image must outlive a faster host sending a second
    // House snapshot while the guest is still on the native selection card.
    expedition::Bytes initial, switch_image;
    char active_name[64]{},next_name[64]{};
    bool switch_home=false, enter_local=false;
    expedition::Bytes resume_image;
    bool staged() const { return !initial.empty(); }
    bool     applied   = false;   // we clicked; do not click again
    uint32_t refused   = 0;       // saves declined because we are already in the run
    uint32_t suppressed = 0;
    bool     said_waiting = false;

    bool     printed_names = false;   // the one-shot roster line
    SlotList list;

    // Armed just before the injected slot click and disarmed by the first
    // MewDirector::init that follows it. Single-shot on purpose: a load the
    // client starts any other way must not be redirected.
    bool           redirect_armed = false;
    StdStringImage redirect_name{};

    // --- pressing Play (see savefile_on_button_update) ---
    void   (*button_click)(void*, bool) = nullptr;
    uint32_t play_presses  = 0;
    uint32_t play_cooldown = 0;
    bool     said_gave_up  = false;
    bool     said_no_click = false;
};

// How hard to try. The first press is immediate; if the Play button is still
// ticking kPlayRetryFrames later then the transition did not start, so press
// again -- up to kPlayMaxPresses, and then stop and say so.
//
// A cap rather than an endless retry because the two reasons a press can fail
// need opposite responses from the player, and neither is helped by a loop:
// either the button refused (Button::Click's own guards), or the click landed
// and something further down did not. Both are worth one loud line and a
// human, not a machine pressing a button forever.
constexpr uint32_t kPlayRetryFrames = 120;   // ~2 s at 60 Hz
constexpr uint32_t kPlayMaxPresses  = 5;

State g;

// This selection has a longer lifetime than a failed invite or socket. It is
// invalidated when we leave for private prep, never by starting a connection.
struct LocalPlay {
    expedition::Path path,dir;
    int slot=-1;
    char name[64]{};
    expedition::Bytes baseline;
    ULONGLONG due=0;
    const char* issue=nullptr;
} solo;
ULONGLONG selecting_until=0;
uint64_t local_sequence() {
    static uint64_t last=0;
    FILETIME clock{};
    GetSystemTimeAsFileTime(&clock);
    auto now=(uint64_t(clock.dwHighDateTime)<<32)|clock.dwLowDateTime;
    if (now<=last) now=last+1;
    last=now;
    return now^(uint64_t(GetCurrentProcessId())<<36);
}

void ensure_dir() {
    if (g.dir_tried) return;
    g.dir_tried = true;                 // one attempt, one log line, whatever happens
    g.have_dir = resolve_save_dir(g.dir, MAX_PATH);
    if (g.have_dir) log_line("SAVEFILE", "save directory: %ls", g.dir);
}

// Role and enablement come from the CONFIG, not from the session, and that is
// the whole point of this function.
//
// savefile_init() runs at go_ready -- i.e. when a peer has connected. But the
// host picks its save file whenever it feels like it, which is routinely BEFORE
// anyone has joined, and a client must have its own picks swallowed from the
// first frame the screen is up rather than from whenever the socket comes
// alive. Waiting for the handshake to arm this module would therefore miss the
// single event it exists to observe. config().net_role is already parsed by the
// time any menu exists, so it is the right source here.
// RECOMPUTED ON EVERY CALL, NOT LATCHED. It used to run once and keep the
// answer, which was correct while the role could only come from the file --
// and wrong the moment the panel's connect buttons could set it. A process
// launched with role = off called this from the first save-selection frame,
// latched g.on = false, and stayed off for the rest of its life however many
// sessions it went on to join. Two _stricmp per call is not worth a latch.
void ensure_state() {
    g.inited = true;
    const Config& cfg = config();
    bool host   = _stricmp(cfg.net_role, "host")   == 0;
    bool client = _stricmp(cfg.net_role, "client") == 0;
    g.is_client = client;
    // Unconditional: see mgmp_config.h. A peer in a session always shares the
    // save, because that is how the client gets the run.
    g.on        = (host || client);
}

void wide(const char* s, wchar_t* out, size_t n) {
    MultiByteToWideChar(CP_UTF8, 0, s, -1, out, (int)n);
}

expedition::Path local_slot(const char* name, int index) {
    if (config().test_copy) {
        // Never fall through to a real slot if the external fixture is
        // missing, the account has changed, or the card index is unexpected.
        const auto id = steam::local_id();
        const expedition::Path root(config().test_root);
        if (index || !id || !root.is_absolute() || !g.have_dir) return {};
        auto account = root / std::to_wstring(id);
        for (const auto& p : {root,account}) {
            const auto a = GetFileAttributesW(p.c_str());
            if (a == INVALID_FILE_ATTRIBUTES || !(a & FILE_ATTRIBUTE_DIRECTORY) ||
                (a & FILE_ATTRIBUTE_REPARSE_POINT)) return {};
        }
        return account / L"campaign01.sav";
    }
    wchar_t file[128]{};
    wide(name,file,128);
    const expedition::Path local(file);
    if (!g.have_dir || local.empty() || local != local.filename()) return {};
    return expedition::Path(g.dir) / local;
}

// A test campaign lives outside AppData. Only the unique mx*.sav mirror
// belongs in the native game's saves directory. Never use this path for
// baseline reads, settlement, backups or any native slot selection.
expedition::Path mirror_anchor() {
    const auto& t = expedition::trip();
    if (!config().test_copy) return t.path();
    if (!g.have_dir || t.path().empty() || local_slot("",t.slot()) != t.path()) return {};
    return expedition::Path(g.dir) / t.path().filename();
}

void show_slots(void* screen) {
    // The panel covers the first card at some resolutions. Offer a second
    // way to select the same index without clicking through to the game.
    // Only inspect saves on screen entry or refresh, never every frame.
    auto& list = g.list;
    const auto now = GetTickCount64();
    if (now >= list.visible_until) list = {};
    list.visible_until = now + kSlotPageGraceMs;
    if (list.panel.count && list.pending < 0 && !list.refresh) return;
    Names names{};
    ensure_dir();
    if (!g.have_dir || !read_slot_names(screen,names)) {
        list = {};
        expedition::interrupt("Could not identify the local account or campaign slot.");
        return;
    }
    const int pick = list.pending;
    list.pending = -1;
    if (pick >= 0 && unsigned(pick) < names.count && unsigned(pick) < list.names.count &&
        !strcmp(names.v[pick],list.names.v[pick])) {
        savefile_on_slot_click(screen,pick);
        if (!expedition::status_is_error()) return;
    }
    list.refresh = false;
    list.names = names;
    list.panel = {};
    list.panel.count = config().test_copy ? 1u : names.count;
    for (uint32_t i = 0; i < list.panel.count; ++i) {
        auto& slot = list.panel.slots[i];
        const auto path = local_slot(names.v[i],int(i));
        if (config().test_copy && path.empty()) {
            slot.issue = "Run mgmp_preflight before using the lab copy.";
            continue;
        }
        if (!path.empty() && GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES &&
            GetLastError() == ERROR_FILE_NOT_FOUND) {
            slot.issue = "Empty slot.";
            continue;
        }
        expedition::Bytes snapshot;
        expedition::Home home;
        slot.issue = expedition::read_slot(path,snapshot);
        if (!slot.issue) slot.issue = expedition::read_home(snapshot,home,session_native_box());
        if (!slot.issue) {
            slot.eligible = uint32_t(home.cats.size());
            slot.day = home.day;
        }
    }
    list.visible_until = GetTickCount64() + kSlotPageGraceMs;
    log_line("SAVEFILE", "previewed %u %s slots (read-only)", list.panel.count,
             config().test_copy ? "lab" : "local");
}

// Host: read the named file and put it on the wire. Returns false when there is
// nothing to send YET, which is not an error -- a brand-new game has no file on
// disk until the game writes one.
// `to` is kNoPeer for the initial broadcast, or a specific peer when catching a
// late joiner up.
// Make the file on disk equal to the host's LIVE run before we read it.
//
// Without this, publish() ships whatever the game last checkpointed, which for
// a peer joining mid-adventure is the wrong run state entirely -- measured on
// 2026-08-25, where a reconnect at map node 108 re-sent hash f5e46cf8 for a
// session that had started on 90d7c35c. The module already detected that (the
// click_mtime warning below) and shipped it anyway.
//
// sub_1403B9CE0 is write-through to the .sav: MewSaveFile::Store reaches
// `INSERT OR REPLACE INTO <table> VALUES (:key, :data);` through
// SQLSaveFile::SQL. It is what the game itself calls on every ReturnToMap, so
// this is the game's own save path on the game's own schedule, just asked for
// a moment early.
//
// Returns false when it could not be done, which is a reason to ANNOUNCE a
// stale transfer, not to refuse one: a stale save still beats no save for a
// client sitting on a suppressed selection screen.
// A NON-NULL MewDirector IS NOT A LOADED ADVENTURE, and assuming it was
// overwrote a player's save file.
//
// MewDirector is a singleton that exists from startup, so `director != nullptr`
// is true while the player is still sitting on the SAVE SELECTION SCREEN. The
// initial publish runs from exactly there -- savefile_pump fires on the slot
// click, before MewDirector::init has loaded anything -- so the flush called
// save_adventure on an EMPTY director and wrote its blank chapter_map,
// adventure_state and on_adventure straight over the slot the player had just
// chosen. The run then had a map it could neither enter nor advance past.
//
// Measured 2026-08-26 (host log 022438): CATSYNC said "could not read the run's
// cat list" at seq 21 -- there was demonstrably no run -- and SAVEFILE still
// reported "flushed the host's live run to disk first" at seq 35, twelve lines
// later, against the same director.
//
// The flush exists for the RECONNECT path, where an adventure really is loaded
// and the last checkpoint really is stale. It has no business running on the
// selection screen, where the file on disk is already exactly what we want to
// send: the run as the player last left it.
//
// So the test is not "is there a director" but "is there a RUN" -- the same
// question catsync asks with run_cats(), using the same pinned offsets. A slot
// click has no cat id list; a live adventure has a few dozen.
bool adventure_is_loaded_impl() {
    if (!g.director_slot) return false;
    const void* director = nullptr;
    if (!mem_read(g.director_slot, &director, sizeof(director)) || !director)
        return false;

    const uint8_t* d = (const uint8_t*)director;
    const void* registry = nullptr;
    const void* ids      = nullptr;
    uint32_t    count    = 0;
    if (!mem_read(d + kDir_CatRegistry, &registry, sizeof(registry))) return false;
    if (!mem_read(d + kDir_CatIdCount,  &count,    sizeof(count)))    return false;
    if (!mem_read(d + kDir_CatIdData,   &ids,      sizeof(ids)))      return false;

    // Same implausibility bound as run_cats: a five-digit count means the
    // offsets moved, and that is exactly when not to call a function that
    // writes the player's save file.
    if (!registry || !ids) return false;
    return count > 0 && count <= 4096;
}

bool flush_live_run() {
    if (!g.save_adventure || !g.director_slot) return false;
    if (!adventure_is_loaded_impl())
        return false;   // on the menu: the file on disk is already the right one

    // AND ONLY BETWEEN NODES. This is the one that actually cost a run.
    //
    // save_adventure is a NODE-BOUNDARY function: the game calls it from
    // ReturnToMap and nowhere else, so every state it has ever written is a
    // state where the player is standing on the map with nothing in progress.
    // We were calling it at an arbitrary moment -- whenever a peer connected --
    // and on 2026-08-26 a client pressed `join` at turn 2 of a battle, which
    // ran savefile_catchup -> publish -> flush from inside the fight.
    //
    // What that persists is "inside node N, unresolved". Reload it and the run
    // comes up on the map standing at a node it cannot enter (the battle is
    // over as far as the map is concerned) and cannot move past (the node was
    // never completed). The adventure is intact; it is wedged.
    //
    // Freshness loses to safety here, and it is not a close call: a joiner that
    // gets the last checkpoint is still caught up by CATDATA, INVENTORY and the
    // replayed ACTIONs, whereas a host whose run is wedged has lost the run.
    if (!follow_on_map()) {
        if (!g.said_mid_node) {
            g.said_mid_node = true;
            log_line("SAVEFILE", "not flushing: the run is inside a node, and "
                                 "save_adventure is a node-boundary function -- "
                                 "writing here would persist an unresolved node "
                                 "and wedge the run. Sending the last checkpoint; "
                                 "the joiner is caught up by CATDATA + the action "
                                 "replay.");
        }
        return false;
    }

    const void* director = nullptr;
    if (!mem_read(g.director_slot, &director, sizeof(director)) || !director)
        return false;
    g.save_adventure((void*)director);
    return true;
}

bool publish(uint8_t to, bool fresh, bool flush_adventure = true,
             ExpeditionOp event = ExpeditionOp::Sync) {
    if (session_own_cats() && (!expedition::can_publish() ||
        _stricmp(g.name, coop_save_name()) != 0)) return false;
    ensure_dir();
    if (!g.have_dir) return false;

    const bool flushed = flush_adventure ? flush_live_run() : false;
    if (flush_adventure && !flushed && !g.said_no_flush) {
        g.said_no_flush = true;
        // Not a warning on the normal path. Publishing from the save-selection
        // screen SHOULD skip the flush: there is no adventure loaded, and the
        // file on disk is already exactly the run the player chose. It is only
        // worth noticing when a peer is being caught up mid-run, and that case
        // says so with its own line at the call site.
        log_line("SAVEFILE", "no adventure loaded -- sending the file as it is on "
                             "disk (this is the normal path from the save screen; "
                             "the flush is for catching a peer up mid-run)");
    }

    wchar_t wname[128];
    wide(g.name, wname, 128);
    wchar_t path[MAX_PATH];
    _snwprintf_s(path, _TRUNCATE, L"%s\\%s", g.dir, wname);

    uint32_t size = 0;
    uint64_t mtime = 0;
    uint8_t* data = read_whole_file(path, size, mtime);
    if (!data) return false;

    SaveFileMsg m{};
    m.slot  = g.slot;
    m.size  = size;
    m.hash  = savefile_hash(data, size);
    m.fresh = fresh ? 1 : 0;
    strncpy_s(m.name, g.name, _TRUNCATE);
    m.data = data;

    if (!expedition::publish_marker(event, m)) { free(data); return false; }
    const uint64_t started_ms = GetTickCount64();
    const bool ok = (to == kNoPeer) ? net_send_savefile(m) : net_send_savefile_to(to, m);
    const auto stats = net_stats();
    log_line("SAVEFILE", "checkpoint send %u bytes took %llu ms; House samples coalesced=%u, max queue=%llu ms",
             size, (unsigned long long)(GetTickCount64() - started_ms),
             stats.house_samples_coalesced, (unsigned long long)stats.house_sample_max_queue_ms);
    free(data);
    if (!ok) {
        expedition::interrupt("Could not send the checkpoint. Original preserved.");
        log_line("SAVEFILE", "!! failed to send %s (%u bytes)", g.name, size);
        return false;
    }

    if (to == kNoPeer)
        log_line("SAVEFILE", "-> sent slot %u '%s', %u bytes, hash %016llx (%s)",
                 g.slot, g.name, size, (unsigned long long)m.hash,
                 fresh ? "a fresh pick -- the client drops any run it has and "
                         "follows this one"
                       : "a catch-up copy");
    else
        log_line("SAVEFILE", "-> re-sent slot %u '%s', %u bytes, hash %016llx to peer %u "
                             "(joined after the first publish)",
                 g.slot, g.name, size, (unsigned long long)m.hash, (unsigned)to);

    // The transfer is exact only when the file has not moved since the host
    // committed to it. If it has, the host is already partway through a run and
    // the client is getting the last checkpoint, not the host's live state --
    // which is the gap RUNSTATE exists to close, and is worth saying out loud
    // rather than discovering as a desync three battles later.
    if (flushed) {
        // Said once per send rather than warned: it is the normal path now,
        // and the hash in the line above is the host's live position.
        log_line("SAVEFILE", "   (flushed the host's live run to disk first -- "
                             "this is the host's current position, not a "
                             "checkpoint)");
    } else if (g.click_mtime && mtime != g.click_mtime) {
        log_line("SAVEFILE", "!! the host has saved progress since choosing this "
                             "file and the live run could not be flushed -- the "
                             "client gets that checkpoint, not the host's live "
                             "run; start the session from the save screen if the "
                             "two must match exactly");
    }
    return true;
}

} // namespace

// ---------------------------------------------------------------------------

// A SECOND, INDEPENDENT ANSWER TO "IS THIS PEER IN A RUN", exported because
// mgmp_leave needs one that does not go through the loaded-scene list.
//
// The two disagree in useful ways rather than redundantly: this one reads the
// run's cat-id list off the MewDirector, so it is true from the moment
// ContinueAdventure has populated it and says nothing about which SCREEN is up;
// the scene walk says exactly which screen is up and nothing about the run. A
// module that has both can answer when either offset has drifted.
bool savefile_adventure_is_loaded() { return adventure_is_loaded_impl(); }


void savefile_init() {
    ensure_state();
    g.list = {};
    if (session_own_cats()) {
        g.published = g.have_slot = g.applied = false;
        g.dir_tried = g.have_dir = false;
        g.announced = true;
        log_line("SAVEFILE", "independent slots armed -- waiting for local selection");
        return;
    }
    if (g.announced) return;            // the host may have picked before this
    g.announced = true;
    if (g.is_client)
        log_line_lvl(LogLevel::Trace, "SAVEFILE",
                             "armed -- waiting for the host's save; local save-file "
                             "input is suppressed and the run will load from '%s', "
                             "leaving this machine's own saves alone", coop_save_name());
    else
        log_line_lvl(LogLevel::Trace, "SAVEFILE",
                             "armed -- will publish this peer's save file to the client");
    if (!g.is_client && g.have_slot)
        log_line_lvl(LogLevel::Trace, "SAVEFILE",
                             "the host had already chosen slot %u '%s' before the "
                             "peer connected -- publishing it now", g.slot, g.name);
}

void savefile_shutdown() {
    const auto& t=expedition::trip();
    if (session_native_box() && t.stage()==expedition::Stage::Local) savefile_local_saved();
    if (g.on) {
        // THE ONE LINE IN THIS MODULE A PLAYER MUST NOT MISS. A client that
        // never received a save never joined the run -- it is the whole failure
        // reported from the wild on 2026-08-28, and it used to be Info, sitting
        // in a wall of identical-looking summaries. Same for a host that never
        // published: there is a peer waiting on a file that is not coming.
        //
        // TWO CASES THAT LOOK IDENTICAL IN THE COUNTERS AND ARE NOT FAILURES,
        // both excluded here rather than left to be re-diagnosed later:
        //
        //   * g.announced is set by savefile_init, which runs at go_ready --
        //     i.e. only once a peer has actually connected. Without this test a
        //     host who opened a socket and was never joined reports "published
        //     nothing" as an error, which is just an accurate description of
        //     having played alone.
        //   * a RECONNECTING client declines the save on purpose (it is already
        //     in the run and a save cannot be applied off the selection screen)
        //     and resynchronises from the per-node pushes instead. That is
        //     g.applied == false with g.refused > 0, and it is a success.
        const bool failed = !session_own_cats() && g.announced &&
                            (g.is_client ? (!g.applied && !g.refused)
                                         : !g.published);
        const char* summary =
#ifdef MGMP_LOCAL_HOME_PROBE
            // g.applied records scheduling, not a transfer from the host.
            g.applied ? "local lab mirror scheduled" : "no local lab mirror scheduled";
#else
            g.is_client ? (g.applied ? "loaded the host's save" : "never received a save")
                        : (g.published ? "published our save" : "published nothing");
#endif
        log_line_lvl(failed ? LogLevel::Error : LogLevel::Trace, "SAVEFILE",
                 "done: %s, %u local pick(s) suppressed, %u save(s) "
                 "declined as already-in-run",
                 summary, g.suppressed, g.refused);
    }
    g.on = false;
    if (g.blob) { free(g.blob); g.blob = nullptr; }
    g.blob_size = 0;
    g.pending = false;
    expedition::Bytes{}.swap(g.initial);
    g.list = {};
    staged_name[0] = 0;
    g.active_name[0]=g.next_name[0]=0;
    g.enter_local=false;
    g.resume_image.clear();
    g.switch_image.clear();
    g.announced = g.have_slot = g.published = false;
    g.dir_tried = g.have_dir = false;
    g.name[0] = 0;
    g.publish_tries = g.play_presses = g.play_cooldown = 0;
    if (session_own_cats()) g.applied = false;
}

// A peer that joined after the host already published would otherwise never see
// the save at all: savefile_pump publishes exactly once and then latches
// g.published forever, which was correct when a session was two peers that
// connected before anything happened and is wrong the moment a third arrives.
//
// Nothing happens if the host has not published yet -- that peer is early, not
// late, and the ordinary broadcast will include it.
void savefile_set_base(uintptr_t base) {
    ensure_state();
    g.save_adventure = nullptr;
    g.director_slot  = nullptr;

    // This is the target the second signature window existed for:
    // save_adventure and MewDirector::ContinueAdventure are byte-identical for
    // their first TWENTY-ONE bytes, and ContinueAdventure destroys the House
    // scene and frees the live cat registry. The signature resolver cannot make
    // that mistake by construction -- it refuses anything that matches more
    // than once, so a pattern that cannot tell the two apart never resolves at
    // all rather than resolving to the wrong one.
    const uintptr_t addr = addr_of_call(C_SaveAdventure);
    if (!addr) {
        // Non-fatal: without it the host publishes the last checkpoint, which
        // is what it did before this existed. Refusing to publish at all would
        // turn a degraded transfer into no session.
        log_line("SAVEFILE", "!! %s did not resolve by signature -- "
                             "publishing the last checkpoint instead of the live run",
                 kCalls[C_SaveAdventure].name);
        return;
    }
    g.save_adventure = (void(*)(void*))addr;
    g.director_slot  = (const void**)addr_of_data(D_MewDirectorPtr);
    g.wal_checkpoint = reinterpret_cast<WalCheckpoint>(addr_of_call(C_SQLiteWalCheckpoint));

    // glaiel::Button::Click, for pressing Play on a client stuck on the menu.
    // Its own feature turns itself off by name if it does not resolve, which is
    // the graded-refusal rule: a client that cannot press Play is back to where
    // it was before this existed -- waiting for a human -- and the log has to
    // say that rather than let the player wonder.
    g.button_click = nullptr;
    const uintptr_t click = addr_of_call(C_ButtonClick);
    if (!click)
        log_line_lvl(LogLevel::Error, "SAVEFILE",
                     "!! %s did not resolve by signature -- this peer cannot press "
                     "Play for itself and a client will have to do it by hand",
                     kCalls[C_ButtonClick].name);
    else
        g.button_click = (void(*)(void*, bool))click;
}

void savefile_catchup(uint8_t peer) {
    if (session_own_cats()) return;
    ensure_state();
    if (!g.on || g.is_client) return;
    if (!g.published || !g.have_slot) return;
    if (!net_active()) return;
    // fresh = false: this peer is being caught up, not told to restart. A
    // client already in the run must keep it and resync from the per-node
    // pushes; only a slot click means "drop what you have".
    publish(peer, /*fresh=*/false);
}

bool savefile_publish_active(uint8_t peer, bool fresh, bool flush_adventure, ExpeditionOp event) {
    ensure_state();
    if (!expedition::can_publish()) return false;
    if (!g.on || g.is_client || !net_active()) return false;
    // The roster includes the host. Keep deferred broadcasts pending until a
    // client is present, without checkpointing SQLite or logging every frame.
    if (peer == kNoPeer && net_peer_count() <= 1) return false;
    if (!g.director_slot) return false;
    const void* director = nullptr;
    if (!mem_read(g.director_slot, &director, sizeof(director)) || !director)
        return false;

    // Ensure any outer SQLite transaction is committed and no async backup is
    // currently reading/copying the database.
    int32_t tx_stack = 0;
    if (!mem_read((const uint8_t*)director + kDir_SaveFile_Db + kSQLSF_TransactionStack,
                  &tx_stack, sizeof(tx_stack)) || tx_stack != 0)
        return false;
    uint8_t backing_up = 0;
    if (mem_read((const uint8_t*)director + kDir_SaveFile_Backup, &backing_up, 1) &&
        backing_up)
        return false;

    // Read the live slot even after SaveSelection has published a previous slot.
    {
        char fname[128] = {};
        if (!mem_read_std_string((const uint8_t*)director + kDir_SaveFile_Filename, fname, sizeof(fname)) ||
            !fname[0])
            return false;
        // MewSaveFile::filename can include "saves/" prefix or be a bare filename;
        // strip any directory prefix so it joins cleanly with g.dir.
        const char* base = fname;
        for (const char* p = fname; *p; ++p)
            if (*p == '/' || *p == '\\') base = p + 1;
        if (!base[0]) return false;
        if (session_own_cats() && _stricmp(base, coop_save_name()) != 0) return false;
        strncpy_s(g.name, base, _TRUNCATE);
        g.have_slot = true;
    }

    void* sqlite = nullptr;
    if (!g.wal_checkpoint ||
        !mem_read(static_cast<const uint8_t*>(director) + kDir_SaveFile_Db,
                  &sqlite, sizeof(sqlite)) || !sqlite)
        return false;
    // PASSIVE returns immediately if a reader pins the WAL. Copy the main
    // file only after all committed pages are in it, and retry on a later tick.
    int total = -1, copied = -1;
    if (g.wal_checkpoint(sqlite, "main", 0, &total, &copied) != 0 || total != copied)
        return false;

    if (!publish(peer, fresh, flush_adventure, event))
        return false;
    g.published = true;
    return true;
}

bool savefile_switching() { return !g.switch_image.empty(); }

bool savefile_queue_switch(const expedition::Bytes& image,bool home) {
    const auto& t=expedition::trip();
    if (!session_native_box() || !g.have_dir || g.redirect_armed || savefile_switching() ||
        image.empty() || t.path().empty()) return false;
    char next[64]{};
    if (home && !config().test_copy) {
        expedition::Bytes check;
        if (expedition::read_slot(t.path(),check) || image!=check) return false;
        strcpy_s(next,t.path().filename().u8string().c_str());
    } else {
        char file[16]{};
        if (!expedition::stage_mirror(mirror_anchor(),t.id()^(home?0xa30000000ULL:
                t.stage()==expedition::Stage::Prep?0xb20000000ULL:0xc10000000ULL),image,file)) return false;
        strcpy_s(next,file);
    }
    g.switch_home=home && !config().test_copy;
    strcpy_s(g.next_name,next);
    g.switch_image=image;
    return true;
}

namespace {
// The live file is chosen locally. A lobby cannot provide its name. Refuse
// to attach to an old selection, a different account, or a transient mirror.
bool live_named(const char* expected) {
    const uint8_t* d=nullptr;
    char path[256]{};
    return expected && *expected && g.director_slot &&
           mem_read(g.director_slot,&d,sizeof(d)) && d &&
           mem_read_std_string(d+kDir_SaveFile_Filename,path,sizeof(path)) &&
           expedition::Path(path).filename()==expedition::Path(expected);
}
bool read_live(const expedition::Path& dir,const char* expected,expedition::Bytes& image) {
    if (!g.director_slot || !g.wal_checkpoint || g.redirect_armed ||
        savefile_switching() || !expected || !*expected || dir.empty()) return false;
    const uint8_t* d=nullptr;
    int32_t depth=-1;
    uint8_t backup=1;
    char path[256]{};
    void* db=nullptr;
    if (!mem_read(g.director_slot,&d,sizeof(d)) || !d ||
        !mem_read(d+kDir_SaveFile_Db+kSQLSF_TransactionStack,&depth,4) || depth ||
        !mem_read(d+kDir_SaveFile_Backup,&backup,1) || backup ||
        !mem_read_std_string(d+kDir_SaveFile_Filename,path,sizeof(path)) ||
        !mem_read(d+kDir_SaveFile_Db,&db,sizeof(db)) || !db) return false;
    const auto name=expedition::Path(path).filename();
    if (name!=expedition::Path(expected)) return false;
    int pages=-1,flushed=-1;
    if (g.wal_checkpoint(db,"main",0,&pages,&flushed)!=0 || pages!=flushed) return false;
    uint32_t n=0;
    uint64_t time=0;
    auto* bytes=read_whole_file((dir/name).c_str(),n,time);
    if (!bytes) return false;
    image.assign(bytes,bytes+n);
    free(bytes);
    return true;
}
bool remember_local(int slot,const expedition::Path& path,const char* name,const expedition::Bytes& baseline) {
    if (!g.have_dir || slot<0 || path.empty() || !name || !*name) return false;
    solo={};
    solo.dir=g.dir;
    solo.path=path;
    solo.slot=slot;
    strcpy_s(solo.name,name);
    if (config().test_copy) solo.baseline=baseline;
    return true;
}
bool solo_click(void* screen,int index) {
    const bool lab=config().test_copy;
    if (g.redirect_armed || savefile_switching()) return false;
    if (lab && index!=0) return false;
    savefile_solo_pump(true);
    if (lab && solo.slot>=0 && solo.issue) return false;
    solo={};
    Names names{};
    g.have_dir=g.dir_tried=false;
    ensure_dir();
    if (!g.have_dir || !read_slot_names(screen,names) || unsigned(index)>=names.count) {
        if (lab) solo.issue="Could not identify the local account or campaign slot.";
        return !lab;
    }
    const auto path=local_slot(names.v[index],index);
    if (!path.empty() && continuity::inspect(path,index)) return false;
    if (!lab) {
        // No interception of native single-player saves, including a new
        // campaign or Continue in the middle of a solo adventure.
        remember_local(index,path,names.v[index],{});
        return true;
    }
    // A lab card may only load a newly created mirror. Fail closed before
    // the game's own slot callback if we cannot guarantee the redirect.
    expedition::Bytes bytes;
    char file[16]{};
    if (path.empty() || !hooks_is_live(T_MewDirectorInit) ||
        expedition::read_slot(path,bytes) || expedition::check_solo(bytes) ||
        !expedition::stage_mirror(expedition::Path(g.dir)/path.filename(),local_sequence(),bytes,file) ||
        !remember_local(index,path,file,bytes)) {
        solo.issue="Run mgmp_preflight before using the lab copy.";
        log_line("SOLO","!! refused unverified lab slot");
        return false;
    }
    g.redirect_name={};
    strcpy_s(g.redirect_name.buf,file);
    g.redirect_name.size=strlen(file);
    g.redirect_name.cap=15;
    g.redirect_armed=true;
    log_line("SOLO","opening private lab campaign, no connection");
    return true;
}
const char* flush_solo(const expedition::Bytes& image) {
    if (!config().test_copy) return nullptr;
    if (!g.have_dir || solo.dir!=g.dir || solo.slot!=0 || solo.path!=local_slot("",0) ||
        solo.baseline.empty()) return "Could not identify the local account or campaign slot.";
    if (image==solo.baseline) return nullptr;
    if (auto e=expedition::check_solo(image)) return e;
    expedition::Path backup;
    expedition::Result r;
    r.updated=image;
    if (auto e=expedition::apply_result(solo.path,local_sequence(),solo.baseline,r,backup)) return e;
    solo.baseline=image;
    log_line("SOLO","lab checkpoint saved with verified backup");
    return nullptr;
}
}

bool savefile_live_copy(expedition::Bytes& image) {
    return session_native_box() && g.have_dir && !expedition::trip().path().empty() &&
           read_live(g.dir,g.active_name,image);
}
bool savefile_resume_map(const expedition::Bytes& image) {
    const auto& t=expedition::trip();
    ensure_dir();
    if (!session_native_box() || !g.have_dir || g.redirect_armed || savefile_switching() ||
        t.stage()!=expedition::Stage::Loading || t.path().empty() || !hooks_is_live(T_MewDirectorInit) ||
        !expedition::valid_map(image,t.party())) return false;
    // A retry may load the same bytes many times in this process. Never
    // reopen the previous mx*.sav or reuse its WAL, even for the same node.
    char fresh[16]{};
    if (!expedition::stage_mirror(mirror_anchor(),local_sequence(),image,fresh)) return false;
    strcpy_s(staged_name,fresh);
    strcpy_s(g.active_name,fresh);
    g.resume_image=image;
    g.enter_local=true; g.applied=false;
    g.play_cooldown=g.play_presses=0;
    g.list={}; solo={};
    return true;
}
bool savefile_reopened() {
    return !g.enter_local && !g.redirect_armed && g.applied && g.resume_image.empty() &&
           live_named(g.active_name);
}
bool savefile_stable_map() {
    if (!session_native_box() || expedition::trip().stage()!=expedition::Stage::Adventure ||
        g.redirect_armed || savefile_switching() || !g.have_dir ||
        std::strncmp(g.active_name,"mx",2) || !live_named(g.active_name)) return false;
    // lockstep_in_battle tracks a roster until the NEXT node. Only the
    // native unsuspended map plus the full scene list proves we're back.
    return house_box_map() && follow_on_map() && leave_map_inventory_safe();
}
bool savefile_capture_map(expedition::Bytes& image,const char*& reason) {
    // MapMarker::update moves the marker BEFORE EnterNode. Calling
    // save_adventure here would persist an unresolved destination and start
    // a new asynchronous backup on each retry. The native ReturnToMap save
    // (or the verified launch/resume mirror) still has the safe position.
    reason="waiting for unsuspended map";
    if (!savefile_stable_map()) return false;
    expedition::Bytes committed;
    reason="waiting for committed mirror (transaction, backup or WAL)";
    if (!savefile_live_copy(committed)) return false;
    const auto& party=expedition::trip().party();
    expedition::MapKit kit;
    if (auto e=expedition::read_map_kit(committed,party,kit)) { reason=e;return false; }
    reason="waiting for active cats and inventory";
    if (!invsync_checkpoint(kit)) return false;
    reason="map changed while sampling";
    if (!savefile_stable_map()) return false;
    if (auto e=expedition::refresh_map_kit(committed,party,kit,image)) { reason=e;return false; }
    // A passive checkpoint must not occupy the seedless ENTERNODE slot:
    // it would suppress every same-map refresh until the next entry.
    invsync_publish_node(false);
    reason=nullptr;
    return true;
}

bool savefile_local_selected() { return solo.slot>=0; }
#if defined(MGMP_LIVE_INSPECT) || defined(MGMP_SESSION_TEST)
// The inspector must not request a SQLite WAL checkpoint or a save.
const expedition::Bytes* inspect_solo_home() {
    if (!config().test_copy || solo.slot<0 || solo.issue || g.redirect_armed ||
        savefile_switching() || solo.baseline.empty() || !live_named(solo.name)) return nullptr;
    return &solo.baseline;
}
#endif
bool savefile_local_selecting() { return selecting_until>GetTickCount64(); }
void savefile_local_saved() {
    const auto& t=expedition::trip();
    if (config().test_copy && t.stage()==expedition::Stage::Local &&
        solo.path==t.path() && !strcmp(solo.name,g.active_name)) solo.baseline=t.baseline();
}
bool savefile_local_ready() {
    if (!savefile_local_selected() || g.redirect_armed || savefile_switching() ||
        !house_box_home() || !live_named(solo.name)) return false;
    const int count=house_local_count();
    return count>=0 && count<=2;
}
const char* savefile_solo_issue() { return solo.issue; }
void savefile_solo_pump(bool force) {
    if (!config().test_copy || solo.slot<0 || g.redirect_armed || savefile_switching() ||
        expedition::trip().stage()!=expedition::Stage::Off) return;
    const auto now=GetTickCount64();
    if (!force && now<solo.due) return;
    solo.due=now+900;
    ensure_dir();
    expedition::Bytes snapshot;
    if (!read_live(solo.dir,solo.name,snapshot)) return;
    const auto prior=solo.issue;
    solo.issue=flush_solo(snapshot);
    if (solo.issue && prior!=solo.issue) log_line("SOLO","!! %s",solo.issue);
}
const char* savefile_local_attach(expedition::Trip& trip) {
    ensure_dir();
    if (!session_native_box() || !savefile_local_ready() || !g.have_dir ||
        solo.dir!=g.dir || local_slot(solo.name,solo.slot)!=solo.path)
        return "Select your own save and connect from home before adventure.";
    expedition::Bytes snapshot;
    if (!read_live(solo.dir,solo.name,snapshot))
        return "Local save is busy. Retry from home.";
    expedition::Home home;
    if (auto e=expedition::read_home(snapshot,home,true)) return e;
    if (auto e=flush_solo(snapshot)) return e;
    if (config().test_copy) {
        expedition::Bytes verify;
        if (expedition::read_slot(solo.path,verify) || verify!=solo.baseline)
            return "Local slot changed since departure. Nothing was overwritten.";
    }
    if (auto e=trip.enter_home(solo.path,solo.slot,&snapshot)) return e;
    strcpy_s(g.active_name,solo.name);
    g.applied=true;
    log_line("SOLO","attached current home slot=%d test=%u without reload",solo.slot,unsigned(config().test_copy));
    return nullptr;
}

const char* savefile_coop_name() { return session_native_box()?g.active_name:coop_save_name(); }

bool savefile_stage_expedition(const SaveFileMsg& m) {
    ensure_state();
    const auto& t = expedition::trip();
    if (!g.on || !session_own_cats() || !g.have_dir || g.staged() || t.slot() < 0 ||
        t.stage() != expedition::Stage::Staging || t.guest() != g.is_client ||
        !m.data || !m.size || m.size > kMaxSaveBytes || savefile_hash(m.data,m.size) != m.hash)
        return false;
    expedition::Bytes image(m.data,m.data+m.size);
    if (!expedition::stage_mirror(mirror_anchor(),t.id(),image,staged_name)) return false;
    g.initial.swap(image);
    free(g.blob);
    g.blob = nullptr;
    g.blob_size = 0;
    g.blob_hash = 0;
    g.slot = g.peer_slot = uint32_t(t.slot());
    g.peer_name[0] = 0;
    strcpy_s(g.name,coop_save_name());
    g.have_slot = g.published = !g.is_client;
    g.pending = true;
    g.applied = false;
    catsync_forget();
    invsync_forget();
    runhist_forget();
    return true;
}

bool savefile_has_pending() {
    ensure_state();
    if (session_native_box()) return savefile_switching();
    return g.pending && (!session_own_cats() ||
                         (!g.staged() && !g.redirect_armed && expedition::trip().in_sandbox()));
}

bool savefile_write_pending_coop() {
    ensure_state();
    if (session_native_box()) {
        if (!savefile_switching()) return false;
        if (g.switch_home) {
            expedition::Bytes verify;
            if (expedition::read_slot(expedition::trip().path(),verify) || verify!=g.switch_image) return false;
            staged_name[0]=0;
        } else {
            if (!expedition::mirror_matches(mirror_anchor(),g.next_name,g.switch_image)) return false;
            strcpy_s(staged_name,g.next_name);
        }
        strcpy_s(g.active_name,g.next_name);
        // A private prep or joint run is NEVER eligible for local single
        // player autosave. Only a verified return restores that capability.
        solo={};
        if (expedition::trip().stage()==expedition::Stage::Applied) {
            const auto& t=expedition::trip();
            remember_local(t.slot(),t.path(),g.active_name,g.switch_image);
        }
        g.switch_image.clear();
        g.applied=true;
        return true;
    }
    if (!g.on || !g.is_client || !g.pending || !g.blob || !g.blob_size ||
        (session_own_cats() && (g.staged() || g.redirect_armed)))
        return false;
    ensure_dir();
    if (!g.have_dir) { g.pending = false; return false; }

    wchar_t wcoop[64];
    wide(coop_save_name(), wcoop, 64);
    if (!back_up(g.dir, wcoop)) return false;

    wchar_t path[MAX_PATH];
    if (_snwprintf_s(path, _TRUNCATE, L"%s\\%s", g.dir, wcoop)<0) return false;
    if (!replace_mirror(path, g.blob, g.blob_size)) {
        DWORD e = GetLastError();
        if (e == ERROR_SHARING_VIOLATION)
            log_line("SAVEFILE", "!! %ls is still open (win32 sharing violation)", path);
        else
            log_line("SAVEFILE", "!! could not write %ls (win32 %lu)", path, e);
        return false;
    }

    log_line("SAVEFILE", "wrote the host's House checkpoint to %ls (%u bytes)",
             path, g.blob_size);
    g.pending = false;
    g.applied = true;
    return true;
}

void savefile_pump() {
    ensure_state();

    // COUNTED HERE, ABOVE THE HOST-ONLY RETURN, because it is a FRAME counter
    // and savefile_on_button_update runs once per BUTTON per frame. Decremented
    // there, a menu with ten live buttons drained a 120-frame cooldown in
    // twelve, so all five allowed presses landed inside a fifth of a second --
    // the same press five times, before the first could have done anything.
    // This function runs exactly once a frame on both roles, which is the unit
    // kPlayRetryFrames is written in.
    if (g.play_cooldown) --g.play_cooldown;
    if (session_own_cats()) {
        if (g.list.visible_until && GetTickCount64() >= g.list.visible_until) g.list = {};
        return;
    }

    if (!g.on || g.is_client) return;
    if (g.published) return;
    if (!net_active() || net_peer_count() <= 1) return;

    // THE SILENT STALL. g.have_slot is set by savefile_on_slot_click and by
    // nothing else, so a host that never passed through the save-selection
    // screen IN THIS PROCESS publishes nothing, forever, and used to do it
    // without a single line in either log -- the client sat on "waiting for the
    // host to choose a save file" and the host said nothing at all.
    //
    // It is reachable: `mgmp_loader.exe --attach <pid>` is documented in the
    // README, and a host who attached to a game that was already in a run has
    // no click for the hook to see. Every drop site must say what it dropped.
    if (!g.have_slot) {
        if (++g.publish_tries == 300) {          // ~5 s of a live session
            log_line_lvl(LogLevel::Error, "SAVEFILE",
                     "!! a peer is connected and this host has not chosen a save "
                     "slot in this process, so there is nothing to publish and the "
                     "client is waiting on a file that is not coming. This is what "
                     "attaching to an already-running game looks like: go out to "
                     "the main menu and pick your save again, or relaunch through "
                     "the loader.");
        }
        return;
    }

    // Retried rather than attempted once, because the file may not exist yet:
    // starting a NEW game means the click names a slot the game has not written
    // to disk. Once a second is often enough for a transfer that happens once.
    if (++g.publish_tries % 60 != 1) return;

    // fresh = true: the only way g.have_slot is set is savefile_on_slot_click,
    // so everything this path publishes is a slot the host just chose.
    if (publish(kNoPeer, /*fresh=*/true)) {
        g.published = true;
        return;
    }
    if (g.publish_tries == 1)
        log_line("SAVEFILE", "'%s' is not on disk yet -- will keep trying "
                             "(a new game has no save file until the game writes one)",
                 g.name);
}

const SaveSlotPanel* savefile_slot_panel() {
    if (!g.list.panel.count || GetTickCount64() >= g.list.visible_until || !session_ready() ||
        expedition::trip().stage() != expedition::Stage::Picking) return nullptr;
    return &g.list.panel;
}

bool savefile_request_slot(uint32_t index) {
    const auto* panel = savefile_slot_panel();
    if (!panel || index >= panel->count || panel->slots[index].issue) return false;
    g.list.pending = int(index);
    return true;
}

void savefile_refresh_slots() {
    if (savefile_slot_panel()) {
        g.list.pending = -1;
        g.list.refresh = true;
    }
}

bool savefile_on_slot_click(void* ss, int slot) {
    ensure_state();
    if (!g.on && config().net_native_box && session_wants_own_cats() && slot>=0) {
        const auto chosen=solo_click(ss,slot);
        if (chosen) selecting_until=0;
        return chosen;
    }
    if (!g.on && !config().test_copy && slot>=0) solo={};
    if (!session_own_cats() && slot>=0 && !config().test_copy) {
        // Shared-save mode must not work around a suspended native slot.
        Names local{};
        ensure_dir();
        if (g.have_dir && read_slot_names(ss,local) && uint32_t(slot)<local.count &&
            continuity::inspect(local_slot(local.v[slot],slot),slot)) return false;
    }
    if (config().test_copy && (!g.on || !session_own_cats() || slot != 0)) return false;
    if (!g.on || slot < 0) return true;

    Names names{};
    bool  have_names = read_slot_names(ss, names);

    // In Own cats mode BOTH native slot clicks are selectors only. The slot
    // index and filename come from this local game's vector, never a packet.
    if (session_own_cats()) {
        if (!session_ready() || expedition::trip().stage() != expedition::Stage::Picking)
            return false;
        ensure_dir();
        if (!g.have_dir || !have_names || (uint32_t)slot >= names.count) {
            expedition::interrupt("Could not identify the local account or campaign slot.");
            return false;
        }
        g.list.pending = -1;
        const auto path=local_slot(names.v[slot],slot);
        if (!path.empty() && continuity::inspect(path,slot)) return false;
        expedition::pick_slot(path,slot);
        if (session_native_box() && expedition::trip().stage()==expedition::Stage::Local) {
            const auto& t=expedition::trip();
            if (config().test_copy) {
                if (!expedition::stage_mirror(mirror_anchor(),t.id(),t.baseline(),staged_name)) {
                    expedition::interrupt("Cannot stage the test home."); return false;
                }
                strcpy_s(g.active_name,staged_name);
            } else strcpy_s(g.active_name,names.v[slot]);
            g.enter_local=true;
            g.list={};
        }
        return false;
    }

    // --- the client: swallow it ------------------------------------------
    //
    // The host owns the run, so a local pick here would put the two peers on
    // different saves -- which no amount of battle-layer lockstep can recover
    // from, because the seed travels with the save. Swallowing rather than
    // disabling the buttons keeps the change to one function, and it holds even
    // while we are still waiting for the host's file.
    if (g.is_client) {
        ++g.suppressed;
        log_line("SAVEFILE", "suppressed local save pick: slot %d (%s) -- the host's "
                             "save is used%s",
                 slot,
                 (have_names && (uint32_t)slot < names.count) ? names.v[slot] : "?",
                 g.pending ? "" : " (not received yet)");
        return false;
    }

    // --- the host: remember it, publish when there is a peer --------------
    if (!have_names || (uint32_t)slot >= names.count) {
        log_line("SAVEFILE", "!! could not read the save-file names off SaveSelection "
                             "%p (slot %d) -- nothing to share", ss, slot);
        return true;
    }

    g.have_slot = true;
    g.slot      = (uint32_t)slot;
    strncpy_s(g.name, names.v[slot], _TRUNCATE);
    g.published     = false;
    g.publish_tries = 0;
    g.click_mtime   = 0;

    ensure_dir();
    if (g.have_dir) {
        wchar_t wname[128]; wide(g.name, wname, 128);
        wchar_t path[MAX_PATH];
        _snwprintf_s(path, _TRUNCATE, L"%s\\%s", g.dir, wname);
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        if (GetFileAttributesExW(path, GetFileExInfoStandard, &fad))
            g.click_mtime = ((uint64_t)fad.ftLastWriteTime.dwHighDateTime << 32) |
                            fad.ftLastWriteTime.dwLowDateTime;
    }

    // A SLOT CLICK STARTS A RUN, SO THE PER-RUN DEDUPE CACHES ARE NOW LIES.
    //
    // catsync, invsync and runhist all skip a push whose bytes match the last
    // one they sent, and that cache is keyed on the RUN, not on the peer or the
    // session -- the same reason session.cpp forgets them before catching a
    // reconnecting peer up. A host that goes back to the menu and picks a
    // different slot would otherwise carry the previous run's hashes into the
    // new one and silently skip pushing every cat and item that happens to
    // match, leaving the client holding state from a run nobody is playing.
    //
    // Cheap and unconditional: the worst case is one redundant full push at the
    // first node, which is the same cost a joiner already pays.
    catsync_forget();
    invsync_forget();
    runhist_forget();

    log_line("SAVEFILE", "host chose slot %u '%s' -- publishing it and forgetting "
                         "the per-run cat/inventory/history caches, because this "
                         "starts a run", g.slot, g.name);
    return true;
}

void savefile_on_message(const SaveFileMsg& m) {
    ensure_state();
    if (!g.on) return;
    if (!g.is_client) {
        // Symmetric message, asymmetric authority -- the same failure mode
        // mgmp_follow reports when both peers think they own the run.
        log_line("SAVEFILE", "!! received a save file while hosting -- both peers "
                             "believe they own the run");
        return;
    }
    if (!m.data || !m.size) return;

    uint64_t h = savefile_hash(m.data, m.size);
    if (h != m.hash) {
        expedition::interrupt("Damaged checkpoint. No slot changed.");
        log_line("SAVEFILE", "!! save file arrived corrupt (hash %016llx, expected "
                             "%016llx) -- ignoring it",
                 (unsigned long long)h, (unsigned long long)m.hash);
        return;
    }
    if (session_own_cats() && (g.staged() || g.redirect_armed) &&
        expedition::trip().stage() == expedition::Stage::Adventure) {
        expedition::interrupt("Return before loading the party. Original preserved.");
        return;
    }
    if (session_native_box() && continuity::incoming(m)) return;
    if (!expedition::accept_checkpoint(m)) return;
    // A joint launch has its own staged switch. Return is a receipt-only
    // snapshot: never load the host's automatic storage cleanup on the guest.
    if (session_native_box()) return;
    // Only the Party itself is already on disk. After Enter, an early House
    // or Launch must wait in g.blob until the staged load has consumed its
    // redirect. Discarding it here would strand a slower guest in the house.
    if (g.staged() && expedition::trip().stage() == expedition::Stage::Staging) return;

    // Already in the host's run: this is a reconnect, not a cold join.
    //
    // Applying it would mean loading a save from underneath a live adventure,
    // and there is no path to do that -- savefile_autoselect only runs from
    // the SaveSelection::update hook, so off that screen the blob would sit in
    // g.blob forever with nothing to apply it and NOTHING SAYING SO. That
    // silence is the bug this branch exists to remove: the log used to show
    // `<- host's save: ...` and then behave as though the save had been taken.
    //
    // The run is kept and the host's per-node CATDATA/INVENTORY/ENTERNODE
    // pushes resynchronise it, which is what a reconnect actually needs.
    if (g.applied && !m.fresh) {
        ++g.refused;
        if (g.refused == 1)
            log_line("SAVEFILE", "<- host's save (slot %u '%s', hash %016llx) "
                                 "DECLINED -- this peer is already in the run and "
                                 "a save cannot be applied off the selection "
                                 "screen; staying put and following the host's "
                                 "per-node pushes instead",
                     m.slot, m.name, (unsigned long long)h);
        return;
    }

    // A FRESH PICK OVERRIDES THE LATCH. The host went back to the menu and
    // chose a slot, so it is no longer in the run this peer is holding -- and
    // g.applied, which is set once per process, was the whole reason the second
    // save was declined. Clear it and re-arm the auto-Play so the client can
    // follow the host back through the save screen.
    if (g.applied && m.fresh && session_own_cats()) {
        // Accepted House, Launch and Return snapshots are fresh mirrors.
        // The reload pump handles them in place without a second selection.
        log_line("SAVEFILE", "queued a verified expedition checkpoint for live reload");
    } else if (g.applied && m.fresh) {
        g.applied      = false;
        g.play_presses = 0;
        g.play_cooldown = 0;
        g.said_gave_up = false;
        log_line_lvl(LogLevel::Warn, "SAVEFILE",
                 "the host picked a save again -- it has left the run this peer "
                 "was in, so that run is being dropped and reloaded from the "
                 "host's new pick");

        // The residual limit, stated rather than hidden. autoselect only runs
        // from SaveSelection::update and the auto-Play only from the main menu's
        // Button::update, so a client standing inside an adventure has no screen
        // either of them can act on. The blob is kept and applies the moment the
        // player gets back to the menu -- but nothing can drag them there, so
        // this has to be said out loud.
        if (adventure_is_loaded_impl())
            log_line_lvl(LogLevel::Error, "SAVEFILE",
                     "!! this peer is INSIDE a run and a save can only be applied "
                     "from the save-selection screen -- quit to the main menu and "
                     "the host's new run will load on its own");
    }

    if (g.blob) free(g.blob);
    g.blob = (uint8_t*)malloc(m.size);
    if (!g.blob) {
        g.blob_size = 0;
        g.pending = false;
        expedition::interrupt("Could not queue the temporary checkpoint.");
        return;
    }
    memcpy(g.blob, m.data, m.size);
    g.blob_size = m.size;
    g.blob_hash = h;
    g.peer_slot = m.slot;
    strncpy_s(g.peer_name, m.name, _TRUNCATE);
    if (session_own_cats()) {
        g.peer_slot = uint32_t(expedition::trip().slot());
        g.peer_name[0] = 0;
    }
    g.pending = true;
    g.applied = false;

    log_line("SAVEFILE", "<- host's save: slot %u '%s', %u bytes, hash %016llx",
             m.slot, m.name, m.size, (unsigned long long)h);
}

int savefile_autoselect(void* ss) {
    ensure_state();
    if (!g.on && ss && config().test_copy && config().net_native_box)
        selecting_until=GetTickCount64()+kSlotPageGraceMs;
    if (!g.on || !ss || continuity::leaving()) return -1;

    // Print the slot names once, the first time the screen exists, exactly as
    // the battle layer prints its roster -- and for the same reason. Every
    // offset in this module hangs off SaveSelection+0x38 being a
    // std::vector<std::string> of file names, which was read statically; three
    // plausible ".sav" names in the log is the cheapest possible confirmation
    // that it is, and a missing line is the cheapest possible refutation.
    if (!g.printed_names) {
        g.printed_names = true;
        Names n{};
        if (read_slot_names(ss, n)) {
            for (uint32_t i = 0; i < n.count; ++i)
                log_line("SAVEFILE", "slot %u = %s", i, n.v[i]);
        } else {
            log_line("SAVEFILE", "!! could not read the save-file names off "
                                 "SaveSelection %p -- this module cannot work "
                                 "until that offset is re-derived", ss);
        }
    }

    if (session_own_cats() && expedition::trip().stage() == expedition::Stage::Picking) {
        if (session_ready()) show_slots(ss);
#ifdef MGMP_LOCAL_HOME_PROBE
        if (!probe_requested && probe_play_run && probe_play_run == expedition::trip().id()) {
            const auto* panel = savefile_slot_panel();
            if (panel && panel->count == 1) {
                probe_requested = true;
                if (savefile_request_slot(0))
                    log_line("HOME", "verified selector names and lab preview");
                else
                    log_line("HOME", "rejected preview: %s", panel->slots[0].issue ?
                             panel->slots[0].issue : "slot unavailable");
            }
        }
#endif
        return -1;
    }
    if (session_native_box()) {
        const auto& t=expedition::trip();
        const bool resume=!g.resume_image.empty() && t.stage()==expedition::Stage::Loading;
#ifdef MGMP_LOCAL_HOME_PROBE
        if (!probe_play_run || probe_play_run!=t.id() || t.slot()!=0) return -1;
#ifdef MGMP_LIVE_CONTROL
        if (resume ? !control::bound_resume() : !probe_requested) return -1;
#else
        if (resume || !probe_requested) return -1;
#endif
#endif
        if (!session_ready() || !g.enter_local || (!resume && t.stage()!=expedition::Stage::Local)) return -1;
        Names roster{};
        if (!read_slot_names(ss,roster)) return -1;
        g.enter_local=false;
        expedition::Bytes verify;
        if (uint32_t(t.slot())>=roster.count || local_slot(roster.v[t.slot()],t.slot())!=t.path() ||
            expedition::read_slot(t.path(),verify) || verify!=t.baseline() ||
            ((resume || config().test_copy) && !expedition::mirror_matches(mirror_anchor(),staged_name,
                                                                         resume?g.resume_image:verify))) {
            expedition::interrupt("Local slot changed before load."); return -1;
        }
        if (resume || config().test_copy) {
            g.redirect_name={};
            strcpy_s(g.redirect_name.buf,staged_name);
            g.redirect_name.size=strlen(staged_name); g.redirect_name.cap=15;
            g.redirect_armed=true;
        }
        g.applied=true;
        if (resume) {
            g.resume_image.clear();
            log_line("RESUME","redirect ready slot=%d, fresh mirror verified",t.slot());
            return t.slot();
        }
        remember_local(t.slot(),t.path(),g.active_name,t.baseline());
        log_line("BOX","opening own home slot=%d test=%u",t.slot(),unsigned(config().test_copy));
        return t.slot();
    }
    if ((!g.is_client && !session_own_cats()) || g.applied) return -1;
    // A later sync belongs to the live House reload path. If a player
    // manually returned to a menu, never auto-load it through a real card.
    if (session_own_cats() && (!g.staged() || !expedition::trip().in_sandbox())) return -1;

    if (!g.pending) {
        // Say it once. The screen sits there doing nothing until the host picks
        // a file, and a silent stall is exactly the failure the map layer's
        // late-join gap taught us to narrate.
        if (!g.said_waiting) {
            g.said_waiting = true;
            log_line("SAVEFILE", "waiting for the host to choose a save file; "
                                 "this screen will advance on its own");
        }
        return -1;
    }

    Names names{};
    if (!read_slot_names(ss, names)) return -1;   // screen not built yet

    // Which card gets clicked. This is now cosmetic rather than load-bearing --
    // the redirect decides what is opened -- but matching the host's choice
    // keeps "the host is on file 2" true on both screens. Resolve by NAME
    // first and fall back to the slot index: SaveSelection::init builds either
    // campaignNN.sav or steamcampaignNN.sav depending on the build, so a Steam
    // host and a non-Steam client agree on the slot and not on the filename.
    int slot = -1;
    if (g.staged()) {
        if (g.peer_slot >= names.count) {
            expedition::interrupt("Local slot changed before the temporary load.");
            return -1;
        }
        slot = int(g.peer_slot); // own selection, no peer filename by design
    }
    for (uint32_t i = 0; slot < 0 && i < names.count; ++i)
        if (_stricmp(names.v[i], g.peer_name) == 0) { slot = (int)i; break; }

    if (slot < 0) {
        if (g.peer_slot < names.count) {
            slot = (int)g.peer_slot;
            log_line("SAVEFILE", "the host's '%s' is not one of our slot names -- "
                                 "falling back to slot %u ('%s')",
                     g.peer_name, g.peer_slot, names.v[slot]);
        } else {
            // Any card would do, since the redirect decides the file -- so a
            // roster we cannot match is a reason to fall back, not to give up.
            slot = 0;
            log_line("SAVEFILE", "the host's slot %u is out of range here (%u slots) "
                                 "and '%s' matches none of them -- clicking slot 0; "
                                 "the redirect makes the card irrelevant",
                     g.peer_slot, names.count, g.peer_name);
        }
    }

    ensure_dir();
    if (!g.have_dir) { g.pending = false; return -1; }

    // The host's run goes into OUR file, not into the slot the host was
    // playing. names[slot] is only used to pick which card on the screen gets
    // clicked; what actually gets opened is decided by the redirect below.
    wchar_t wcoop[64];
    wide(coop_save_name(), wcoop, 64);
    if (!g.staged() && !back_up(g.dir, wcoop)) return -1;

    wchar_t path[MAX_PATH];
    if (_snwprintf_s(path, _TRUNCATE, L"%s\\%s", g.dir, wcoop)<0) return -1;
    const auto load_size = g.staged() ? uint32_t(g.initial.size()) : g.blob_size;
    const bool queued = g.staged() && g.blob != nullptr;
    if (g.staged()) {
        if (!expedition::mirror_matches(mirror_anchor(), staged_name, g.initial)) {
            expedition::interrupt("Temporary copy changed before load. Original preserved.");
            return -1;
        }
        expedition::Bytes{}.swap(g.initial);
    } else if (!replace_mirror(path, g.blob, g.blob_size)) {
        expedition::interrupt("Could not write the temporary co-op save.");
        DWORD e = GetLastError();
        if (e == ERROR_SHARING_VIOLATION)
            log_line("SAVEFILE", "!! the mirror %ls is still open", path);
        else
            log_line("SAVEFILE", "!! could not write %ls (win32 %lu)", path, e);
        g.pending = false;
        return -1;
    }

    // Arm the substitution. Without it this click would load the client's own
    // names[slot], which is the player's real save and has nothing to do with
    // the host's run.
    memset(&g.redirect_name, 0, sizeof(g.redirect_name));
    strcpy_s(g.redirect_name.buf, coop_save_name());
    g.redirect_name.size = strlen(g.redirect_name.buf);
    g.redirect_name.cap  = 15;                 // SSO: the text is inline, no heap
    g.redirect_armed     = true;

    log_line("SAVEFILE", "wrote the host's save to %ls (%u bytes) -- clicking slot "
                         "%d ('%s') and redirecting the load to '%s'; the local "
                         "save files are not touched",
             path, load_size, slot, names.v[slot], coop_save_name());

    g.pending = queued;
    g.applied = !queued;
    return slot;
}

const void* savefile_redirect_load() {
    // Disconnecting between ContinueSlot and its delayed transition must
    // never turn a scheduled mirror load into a real campaign load.
    if (!g.redirect_armed) return nullptr;
    g.redirect_armed = false;
    log_line("SAVEFILE", "redirecting MewDirector::init to '%s'", g.redirect_name.buf);
    return &g.redirect_name;
}

void savefile_on_button_update(void* button) {
#ifdef MGMP_LOCAL_HOME_PROBE
    // The test runner publishes the lab directory only after verifying both
    // processes, the same live run and the established loopback connection.
    // A reconnect briefly has a fresh Picking trip while authenticating.
    // Never bind the Play receipt to that transient run.
    bool allow_play=expedition::trip().stage()==expedition::Stage::Picking && !continuity::block_gameplay();
#ifdef MGMP_LIVE_CONTROL
    // A resumed slot must pass the same private profile and button checks.
    if (!g.resume_image.empty()) allow_play=continuity::awaiting_map() && g.enter_local && control::bound_resume() &&
        expedition::trip().stage()==expedition::Stage::Loading;
#endif
    if (!probe_play_run && button && g.button_click && g.on && session_ready() && session_native_box() &&
        config().test_copy && allow_play &&
        hooks_is_live(T_SaveSelUpdate) && hooks_is_live(T_SaveSlotClick) && hooks_is_live(T_MewDirectorInit)) {
        char label[64]{};
        if (!mem_read_std_string((const uint8_t*)button+kBtn_Name,label,sizeof(label)) ||
            strcmp(label,kBtnName_MainMenuPlay)) return;
        const auto root = expedition::Path(config().test_root);
        if (GetFileAttributesW(root.c_str())==INVALID_FILE_ATTRIBUTES) return;
        ensure_dir();
        const auto path = local_slot("",0);
        if (path.empty() || GetFileAttributesW(path.c_str())==INVALID_FILE_ATTRIBUTES) return;
        const auto marker = expedition::Path(g.dir).parent_path()/L".mgmp-local-pair";
        char role[8]{};
        DWORD n=0;
        const auto file=CreateFileW(marker.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,
                                    OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
        if (file==INVALID_HANDLE_VALUE) return;
        const bool ok=ReadFile(file,role,sizeof(role),&n,nullptr)!=0;
        CloseHandle(file);
        const char* expected=g.is_client?"guest":"host";
        if (!ok || n!=strlen(expected) || memcmp(role,expected,n)) return;
        probe_play_run=expedition::trip().id();
        log_line("HOME","verified private profile and Play button");
        g.button_click(button,false);
    }
    return;
#endif
    // THE CHEAP TESTS FIRST, AND THE ORDER IS THE POINT. This runs for every
    // button in the game on every frame, so everything above the name read is
    // a load and a branch, and g.pending is false for all of a normal session.
    const bool resume=session_native_box() && g.enter_local && !g.resume_image.empty() &&
                      expedition::trip().stage()==expedition::Stage::Loading;
    if (!g.on || continuity::leaving() || (!resume && (!g.is_client && !g.staged()))) return;
    if ((!resume && !g.pending) || g.applied) return;
    if (!resume && session_own_cats() && (!g.staged() || !expedition::trip().in_sandbox())) return;
    if (!button) return;

    if (!g.button_click) {
        // Said once. savefile_set_base already reported the resolve failure;
        // this is the moment it actually costs something, and the player is
        // looking at the menu right now.
        if (!g.said_no_click) {
            g.said_no_click = true;
            log_line_lvl(LogLevel::Error, "SAVEFILE",
                         "the host's save is here but Button::Click did not "
                         "resolve -- press Play yourself to load into the run");
        }
        return;
    }

    if (g.play_presses >= kPlayMaxPresses) {
        if (!g.said_gave_up) {
            g.said_gave_up = true;
            log_line_lvl(LogLevel::Error, "SAVEFILE",
                         "pressed Play %u times and this peer is still on the main "
                         "menu -- press it yourself; the host's save is loaded and "
                         "waiting, and the save screen will advance on its own once "
                         "it is up", g.play_presses);
        }
        return;
    }

    if (g.play_cooldown) return;             // counted down in savefile_pump

    // Identify by NAME, never by pointer or by position in the panel -- the
    // fourth time this project has settled on that. MainMenu::init assigns
    // "MainMenu_Button_Play" to Button+504 and Button::Click reads its length
    // from Button+520 to build the click sound, so the offset has two readings.
    char name[64];
    if (!mem_read_std_string((const uint8_t*)button + kBtn_Name, name, sizeof(name)))
        return;                                // not a named button, or not one
    if (strcmp(name, kBtnName_MainMenuPlay) != 0) return;

    // From here we know: we are a client, on the main menu, with the host's run
    // already written to disk and nothing to do but open it.
    ++g.play_presses;
    g.play_cooldown = kPlayRetryFrames;
    log_line("SAVEFILE", "%s -- pressing '%s' for you%s",
             resume?"reopening verified checkpoint":"the host's save is in", name,
             g.play_presses > 1 ? " (again; the first press did not take)" : "");

    // force = 0, exactly as Button::update calls it. See the C_ButtonClick note
    // in mgmp_addresses.h: forcing would bypass a guard the game set for a
    // reason and would hide a refusal we want to hear about.
    g.button_click(button, false);
}

} // namespace mgmp
