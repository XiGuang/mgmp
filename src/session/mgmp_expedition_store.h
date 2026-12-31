#pragma once
#include "mgmp_expedition_cat.h"
#include "mgmp_expedition_progress.h"
#include <array>
#include <filesystem>
#include <map>

namespace mgmp::expedition {

using Pair = std::array<Cat, 2>;
using Keys = std::array<uint64_t, 4>;
struct Candidate {
    Cat cat;
    Details info;
    // Only read_home populates this from house_state. No room name,
    // coordinates or new fields on the network or in the save format.
    bool saved_outdoor = false;
};
struct Home {
    int64_t day = 0, gold = 0, food = 0;
    std::vector<Candidate> cats;
};

// Both players derive this from the identical temporary checkpoint. Indexes
// 0,1 are the host, 2,3 the guest. Local keys never come from the network.
struct Stock {
    size_t count = 0;
    std::map<uint64_t,size_t> variants;
};
using Inventory = std::map<std::string,Stock>;
// Read-only projections of the verified launch and return archives. These
// never enter the wire, the journal, reward arithmetic or a local slot.
// A missing identity means there was no verified resident in this seat.
struct CatSnapshot {
    Details info;
    CatProfile profile;
    bool detailed = false;
};
// Only already-pinned reviews or explicit historical recovery use old rules.
enum class Payout { Food80, SplitFood, HistoricalSplit };
struct Party {
    // Preserve the original serial order even for native bonus items.
    // Existing journals use the index in this vector for exhausted bits.
    struct Carried { Item item; int owner, cat, slot; bool bonus=false; };
    std::vector<Carried> carried;
    uint64_t exhausted = 0;
    bool separate = false;
    Payout payout = Payout::Food80;
    bool legacy_progress = false; // already pinned before hard-path support
    Keys keys{}, identities{};
    std::array<Details,4> cats{};
    Inventory brought;
    progress::State at_launch;
    // Keep slot ownership as well as aggregate counts. A second copy of a
    // worn item can drop and be equipped by the other player during a run.
    WornGear original_worn{}, departure_worn{};
    int64_t day = 0, gold = 0, food = 0;
    std::array<CatSnapshot,4> departed{};
};

// A private native launch exports only these two records and selected bag.
struct Loadout {
    Pair cats{};
    uint32_t day = 0;
    std::string route;
    Items bag;
};
using Loadouts = std::array<Loadout,2>;
// MapMarker has already moved when EnterNode fires. Keep the game's last
// committed map and refresh the mutable inventory and cats in RAM only.
struct MapKit {
    std::vector<Cat> roster;
    std::array<Bytes,3> buckets;
    std::array<int32_t,3> balances{};
};
bool valid_map(const Bytes& image,const Party& party);
const char* read_map_kit(const Bytes& image,const Party& party,MapKit& kit);
const char* refresh_map_kit(const Bytes& image,const Party& party,const MapKit& kit,Bytes& result);
struct Debit {
    // Only computed from this player's validated before-image, never wire indices.
    int bucket = 0; // 0 storage, 1 backpack, 2/3 one of the original cats
    size_t index = 0, serial = 0;
    Item before, after;
};
struct Award {
    Item item;
    int cat = -1, slot = -1; // party index, -1 slot for native auto-storage
};
struct Choice {
    Item item;
    int owner = -1; // -1 available, 0 host, 1 guest
};
struct Result {
    progress::Delta permanent;
    uint32_t gold = 0, food = 0;
    bool survivor[2]{};
    std::array<Details,2> returned{};
    std::vector<Award> worn;
    std::vector<Choice> choices;
    Items stored, overflow;
    std::vector<Debit> debits;
    Bytes pending, updated; // no writable image until every choice is assigned
    std::array<CatSnapshot,4> arrived{}; // in the same seat order as Party::departed
};

// The SQLite APIs below only operate on in-memory private copies.
// Errors are printable static strings. nullptr means success.
const char* read_home(const Bytes& snapshot, Home& home, bool allow_small = false);
// Read the local pre-departure image only. Bits 0..2 are the standard
// first maps (Alley, Desert, Lab). Zero means verification failed.
const char* starting_routes(const Bytes& home, uint8_t& mask);
// Native single-player checkpoints can be mid-run, including fewer than four cats.
const char* check_solo(const Bytes& image);
const char* private_launch(const Bytes& image, const Pair& mine, Loadout& loadout);
// Check the local player's final kit against their frozen home before publishing it.
// The other side never receives this inventory or any of its source indices.
const char* verify_private_loadout(const Bytes& original, const Pair& mine, const Loadout& kit);
const char* merge_launch(const Bytes& host, const Loadouts& both, Keys& keys, Bytes& image);
const char* inspect_launch(const Bytes& image, const Loadouts& both, const Keys& keys, Party& party);
// Offline preflight only. Derive a test home in memory from a verified
// backup. This does not start, finish or award a real adventure.
const char* lab_home(const Bytes& snapshot, Bytes& output, Home& home);
const char* assemble(const Bytes& host, const Pair& mine, const Pair& visiting,
                     int64_t guest_day, Keys& keys, Bytes& sandbox);
const char* inspect_party(const Bytes& sandbox, const Keys& keys, const Pair& local,
                          bool guest, int64_t local_day, Party& party);
bool verify_departure(const Bytes& checkpoint, Party& party);
bool verify_house_sync(const Bytes& checkpoint, const Party& party);
const char* settle(const Bytes& original, const Pair& local, const Party& party,
                   bool guest, const Bytes& returned, Result& result, const WornGear& worn = {},
                   const MapKit* home_map = nullptr);
const char* complete_loot(bool guest, Result& result);

// Reopen the two snapshots independently. Never trust the UI's reward
// counts as evidence of what actually made it into a local campaign.
struct ChangedCat {
    uint64_t key = 0;
    Details before, after;
};
struct SettlementAudit {
    progress::Delta permanent;
    int64_t day = 0, gold = 0, food = 0;
    size_t cats = 0, stored = 0, overflow = 0;
    std::vector<ChangedCat> changed;
    Items gains; // includes equipped items, excludes relocated originals
};
const char* audit_settlement(const Bytes& before, const Bytes& after, SettlementAudit& audit,
                             const std::vector<Debit>& debits = {}, const Pair& local = {}, bool archive = false);
bool result_matches(const SettlementAudit& audit, const Pair& local, bool guest, const Result& result);

// Only paths obtained from this machine's native slot picker. Disk writes
// are restricted to explicit local confirmation after a successful return.
using Path = std::filesystem::path;
const char* read_slot(const Path& path, Bytes& bytes);
// One short, new filename per process and trip. Never reuse a WAL or a
// mirror left behind by an older process with the same PID.
enum class Archive { Home, Launch, Return, Approved };
bool preserve_copy(const Path& slot,uint64_t run,Archive kind,const Bytes& image);
bool stage_mirror(const Path& slot, uint64_t run, const Bytes& image, char (&name)[16]);
bool mirror_matches(const Path& slot, const char* name, const Bytes& image);
const char* apply_result(const Path& slot, uint64_t run, const Bytes& expected,
                         const Result& result, Path& backup);

} // namespace mgmp::expedition
