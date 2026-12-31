#include "mgmp_expedition_store.h"
#ifdef MGMP_GEAR_EVIDENCE
#include "mgmp_inspect_gear.h"
#endif
#include "mgmp_recovery.h"
#include "mgmp_proto.h"
#include <windows.h>
#include <winsqlite/winsqlite3.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <set>

namespace mgmp::expedition {
namespace {
constexpr auto kInvalid = "Unsupported or damaged Mewgenics save. No slot changed.";
constexpr auto kHomeOnly = "Choose an existing save at home, outside an adventure.";
constexpr auto kWrongCat = "Cat identity or party mismatch. No slot changed.";
constexpr auto kInventory = "Unrecognized inventory or invalid loot. No slot changed.";
constexpr auto kMaxResource = 1000000000;
struct Failure { const char* message; };
void require(bool ok, const char* reason = kInvalid) {
    if (!ok) throw Failure{reason};
}

template<class F> const char* checked(F operation) {
    try { operation(); return nullptr; }
    catch (const Failure& e) { return e.message; }
    catch (...) { return "Could not process the temporary save. No slot changed."; }
}

struct Query {
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> stmt{nullptr, sqlite3_finalize};
    Query(sqlite3* db, const char* sql) {
        sqlite3_stmt* p = nullptr;
        auto rc = sqlite3_prepare_v2(db, sql, -1, &p, nullptr);
        stmt.reset(p);
        require(rc == SQLITE_OK && p);
    }
    void key(const char* name) {
        require(sqlite3_bind_text(stmt.get(), 1, name, -1, SQLITE_TRANSIENT) == SQLITE_OK);
    }
    void key(int64_t id) { require(sqlite3_bind_int64(stmt.get(), 1, id) == SQLITE_OK); }
    void set(const Bytes& b) {
        require(!b.empty() && b.size() <= kMaxSaveBytes &&
                sqlite3_bind_blob(stmt.get(), 2, b.data(), int(b.size()), SQLITE_TRANSIENT) == SQLITE_OK);
    }
    bool row() {
        const auto rc = sqlite3_step(stmt.get());
        require(rc == SQLITE_ROW || rc == SQLITE_DONE);
        return rc == SQLITE_ROW;
    }
    int64_t integer() {
        require(sqlite3_column_type(stmt.get(), 0) == SQLITE_INTEGER);
        return sqlite3_column_int64(stmt.get(), 0);
    }
    Bytes bytes(size_t limit) {
        require(sqlite3_column_type(stmt.get(), 0) == SQLITE_BLOB);
        const auto* b = static_cast<const uint8_t*>(sqlite3_column_blob(stmt.get(), 0));
        const int n = sqlite3_column_bytes(stmt.get(), 0);
        require(b && n > 0 && size_t(n) <= limit);
        return Bytes(b, b+n);
    }
};

// Never open a peer-supplied DB from disk or run SQL supplied by a peer.
// Only the host sandbox and our *own* before-image are writable. Disable
// triggers/views and bound VM work on every snapshot, including house syncs.
struct Database {
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db{nullptr, sqlite3_close};
    int budget = 2000;
    uint8_t mode = 1;

    explicit Database(const Bytes& snapshot, bool write = false) {
        require(snapshot.size() >= 512 && snapshot.size() <= kMaxSaveBytes &&
                !std::memcmp(snapshot.data(), "SQLite format 3", 16) &&
                (snapshot[18] == 1 || snapshot[18] == 2) && snapshot[18] == snapshot[19]);
        sqlite3* handle = nullptr;
        const int rc = sqlite3_open_v2(":memory:", &handle, SQLITE_OPEN_READWRITE |
                                       SQLITE_OPEN_CREATE | SQLITE_OPEN_NOMUTEX, nullptr);
        db.reset(handle);
        require(rc == SQLITE_OK && handle);
        // Delay-bind the two newer exports. Older Windows builds can still
        // play the original shared-save game even if independent saves cannot.
        auto module = GetModuleHandleW(L"winsqlite3.dll");
        auto load = reinterpret_cast<decltype(&sqlite3_deserialize)>(
            GetProcAddress(module, "sqlite3_deserialize"));
        require(load && sqlite3_libversion_number() >= 3037000,
                "Own cats requires Windows SQLite 3.37 or newer.");
        sqlite3_limit(handle, SQLITE_LIMIT_LENGTH, kMaxSaveBytes);
        sqlite3_limit(handle, SQLITE_LIMIT_ATTACHED, 0);
        sqlite3_limit(handle, SQLITE_LIMIT_COLUMN, 128);
        sqlite3_progress_handler(handle, 1000, [](void* ctx) -> int {
            return --*static_cast<int*>(ctx) <= 0;
        }, &budget);
        require(sqlite3_db_config(handle, SQLITE_DBCONFIG_DEFENSIVE, 1, nullptr) == SQLITE_OK);
        require(sqlite3_db_config(handle, SQLITE_DBCONFIG_TRUSTED_SCHEMA, 0, nullptr) == SQLITE_OK);
        require(sqlite3_db_config(handle, SQLITE_DBCONFIG_ENABLE_TRIGGER, 0, nullptr) == SQLITE_OK);
        mode = snapshot[18];
        const int capacity = write ? int(kMaxSaveBytes) : int(snapshot.size());
        auto* copy = static_cast<unsigned char*>(sqlite3_malloc(capacity));
        require(copy != nullptr);
        std::memcpy(copy, snapshot.data(), snapshot.size());
        // SQLite cannot deserialize WAL format. Only accept checkpointed main
        // files, switch this private copy to rollback mode and restore on export.
        copy[18] = copy[19] = 1;
        const unsigned flags = SQLITE_DESERIALIZE_FREEONCLOSE |
                               (write ? 0u : SQLITE_DESERIALIZE_READONLY);
        require(load(handle, "main", copy, snapshot.size(), capacity, flags) == SQLITE_OK);
        Query invalid(handle, "SELECT 1 FROM sqlite_schema WHERE type IN ('trigger','view') "
                              "OR upper(sql) LIKE '%VIRTUAL TABLE%' LIMIT 1");
        require(!invalid.row());
        Query check(handle, "PRAGMA quick_check(1)");
        require(check.row());
        auto* status = sqlite3_column_text(check.stmt.get(), 0);
        require(status && !std::strcmp(reinterpret_cast<const char*>(status), "ok"));
    }
    Bytes export_bytes() {
        auto dump = reinterpret_cast<decltype(&sqlite3_serialize)>(
            GetProcAddress(GetModuleHandleW(L"winsqlite3.dll"), "sqlite3_serialize"));
        require(dump != nullptr);
        sqlite3_int64 size = 0;
        std::unique_ptr<unsigned char, decltype(&sqlite3_free)> data(
            dump(db.get(), "main", &size, 0), sqlite3_free);
        require(data && size >= 512 && size <= kMaxSaveBytes);
        data.get()[18] = data.get()[19] = mode;
        return Bytes(data.get(), data.get()+size);
    }
    int64_t property(const char* name, bool optional = false) {
        Query q(db.get(), "SELECT data FROM properties WHERE key=?1");
        q.key(name);
        if (!q.row()) { require(optional); return 0; }
        const auto value = q.integer();
        require(!q.row() && value >= 0 && value <= kMaxResource);
        return value;
    }
    void update(Query& q) {
        require(!q.row() && sqlite3_changes(db.get()) == 1);
    }
    void add(const char* key, uint32_t gain) {
        if (!gain) return;
        require(property(key)+gain <= kMaxResource);
        Query q(db.get(), "UPDATE properties SET data=data+?2 WHERE key=?1");
        q.key(key);
        require(sqlite3_bind_int64(q.stmt.get(), 2, gain) == SQLITE_OK);
        update(q);
    }
    Bytes file(const char* name, bool optional = false) {
        Query q(db.get(), "SELECT data FROM files WHERE key=?1");
        q.key(name);
        if (!q.row()) { require(optional,kHomeOnly); return {}; }
        auto b = q.bytes(kMaxSaveBytes);
        require(!q.row());
        return b;
    }
    Items items(const char* name) {
        const auto bytes = file(name,true);
        Items items;
        require(bytes.empty() || read_items(bytes,items),kInventory);
        return items;
    }
    void deposit(const char* name, const Items& incoming) {
        if (incoming.empty()) return;
        auto bytes = file(name,true);
        const bool create = bytes.empty();
        if (create) bytes.resize(4);
        require(append_items(bytes,incoming),kInventory);
        Query q(db.get(),create ? "INSERT INTO files(key,data) VALUES(?1,?2)" :
                                  "UPDATE files SET data=?2 WHERE key=?1");
        q.key(name); q.set(bytes); update(q);
    }
    size_t free_storage() {
        // (3 + upgrades)^2, capped at 400. Do not guess at bonus slots
        // unlocked via other progression data outside the properties table.
        const auto side = (std::min)(int64_t(20),property("house_storage_upgrades",true)+3);
        const auto capacity = size_t(side*side);
        const auto used = items("inventory_storage").size();
        return capacity > used ? capacity-used : 0;
    }
    Bytes cat(uint64_t key, bool optional = false) {
        Query q(db.get(), "SELECT data FROM cats WHERE key=?1");
        q.key(int64_t(key));
        if (!q.row()) { require(optional, kWrongCat); return {}; }
        return q.bytes(kRecordLimit);
    }
    void put(uint64_t key, const Bytes& record, bool insert) {
        Query q(db.get(), insert ? "INSERT INTO cats(key,data) VALUES(?1,?2)" :
                                   "UPDATE cats SET data=?2 WHERE key=?1");
        q.key(int64_t(key)); q.set(record);
        update(q);
    }
    uint64_t next_key() {
        Query q(db.get(), "SELECT max(key) FROM cats");
        require(q.row());
        const auto last = q.integer();
        require(last > 0 && last <= INT64_MAX-2);
        return uint64_t(last+1);
    }
    int64_t current_day() {
        const auto day = property("current_day");
        require(day <= 1000000);
        return day;
    }
    int64_t home_day() {
        require(property("on_adventure", true) == 0, kHomeOnly);
        return current_day();
    }
};

bool progress_key(Query& q,std::string& key) {
    auto* s=q.stmt.get();
    if (sqlite3_column_type(s,0)!=SQLITE_TEXT || sqlite3_column_bytes(s,0)>128) return false;
    auto p=sqlite3_column_text(s,0);
    if (!p) return false;
    key.assign(reinterpret_cast<const char*>(p),sqlite3_column_bytes(s,0));
    return progress::known(key);
}
progress::State read_progress(Database& db) {
    progress::State s;
    s.npc=db.file("npc_progress",true);
    s.unlocks=db.file("unlocks",true);
    Query q(db.db.get(),"SELECT key,data FROM properties");
    std::string key;
    while (q.row()) if (progress_key(q,key)) {
        require(sqlite3_column_type(q.stmt.get(),1)==SQLITE_INTEGER);
        const auto n=sqlite3_column_int64(q.stmt.get(),1);
        require(n>=0 && n<=kMaxResource && s.flags.emplace(key,n).second);
    }
    return s;
}
void write_progress(Database& db,const progress::State& local,const progress::Delta& d) {
    for (const auto& [key,n]:d.flags) {
        require(progress::known(key));
        Query q(db.db.get(),local.flags.count(key) ? "UPDATE properties SET data=?2 WHERE key=?1" :
                "INSERT INTO properties(key,data) VALUES(?1,?2)");
        q.key(key.c_str());
        require(sqlite3_bind_int64(q.stmt.get(),2,n)==SQLITE_OK);
        db.update(q);
    }
    auto replace=[&](const char* name,const Bytes& data) {
        if (data.empty()) return;
        Query q(db.db.get(),"UPDATE files SET data=?2 WHERE key=?1");
        q.key(name);q.set(data);
        db.update(q);
    };
    replace("npc_progress",d.npc);
    replace("unlocks",d.unlocks);
}

template<class T> T take(const Bytes& b, size_t& pos) {
    require(pos <= b.size() && b.size()-pos >= sizeof(T));
    T v;
    std::memcpy(&v, b.data()+pos, sizeof(v));
    pos += sizeof(v);
    return v;
}

// house_state v0: count, then [registry ID, room name, three doubles] per
// resident. An empty room is an outdoor stray. Do not silently lose a trailer.
struct Placement { uint64_t key; Bytes data; bool indoor; };
using Rooms = std::vector<Placement>;
Rooms rooms(Database& db) {
    auto b = db.file("house_state");
    size_t pos = 0;
    require(take<uint32_t>(b,pos) == 0);
    const auto count = take<uint32_t>(b,pos);
    require(count <= 4096);
    Rooms list;
    std::set<uint64_t> seen;
    for (uint32_t i=0; i<count; ++i) {
        const size_t start = pos;
        auto key = take<uint64_t>(b,pos);
        require(key && key <= INT64_MAX && seen.insert(key).second);
        auto n = take<uint64_t>(b,pos);
        require(n <= 512 && n <= b.size()-pos);
        pos += size_t(n);
        for (int axis=0; axis<3; ++axis) require(std::isfinite(take<double>(b,pos)));
        list.push_back({key, Bytes(b.begin()+start,b.begin()+pos), n != 0});
    }
    require(pos == b.size());
    return list;
}
const Placement* find(const Rooms& places, uint64_t key) {
    for (const auto& p : places) if (p.key == key) return &p;
    return nullptr;
}

// Equipment object IDs are regenerated by the game. Match by serialized
// fields first, then reserve the remaining count by GON name. This protects
// old gear even when charges, wear, order or the wearer changed.
using Outfits = std::array<Outfit,4>;
void record_stock(Database& db, const Outfits& outfits, Inventory& baseline, WornGear& slots) {
    Inventory now;
    auto add = [&](const Item& item) {
        if (item.empty()) return;
        auto& stock = now[item.stock_name()];
        ++stock.count;
        ++stock.variants[item.hint().fields];
    };
    size_t index = 0;
    for (const auto& outfit : outfits) for (const auto& item : outfit) {
        slots[index++] = item.hint();
        add(item);
    }
    for (const auto* key : {"inventory_storage","inventory_backpack","inventory_trash"})
        for (const auto& item : db.items(key)) add(item);
    // The same item can move between the staging and launch checkpoints.
    // Only reserve the larger count, never the sum.
    for (const auto& [name,stock] : now) {
        auto& old = baseline[name];
        old.count = (std::max)(old.count,stock.count);
        for (auto [id,n] : stock.variants)
            old.variants[id] = (std::max)(old.variants[id],n);
    }
}

void collect_loot(Database& finish, const Party& party, const Outfits& outfits,
                  const WornGear& hints, Result& result) {
    struct Found {
        Item item;
        WornHint hint;
        int cat, slot;
    };
    std::vector<Found> found;
    auto add = [&](const Item& item, int cat, int slot) {
        if (!item.empty() && !item.quest())
            found.push_back({item,item.hint(),cat,slot});
    };
    // Resolve old copies in storage before crediting interchangeable copies
    // on a cat. Only kept copies count. A discarded duplicate should never
    // make an unchanged item in the host's storage available to the guest.
    for (const auto* key : {"inventory_storage","inventory_backpack"})
        for (const auto& item : finish.items(key)) add(item,-1,-1);
    for (int cat=0; cat<4; ++cat)
        for (int slot=0; slot<5; ++slot) add(outfits[cat][slot],cat,slot);

    auto already_worn = [&](int i, const WornHint& hint) {
        return hint.name && (party.original_worn[i].name == hint.name ||
                             party.departure_worn[i].name == hint.name);
    };
    auto old = party.brought;
    for (bool exact : {true,false}) {
        // Reserve unchanged slots first, then loose copies, then other cats.
        // For example, a mage may have brought an eye and a tank may have
        // found a second one. The first wearer cannot claim the new eye.
        for (int priority=0; priority<3; ++priority) for (auto& f : found) {
            if (f.item.empty()) continue;
            const int rank = f.cat<0 ? 1 : already_worn(f.cat*5+f.slot,f.hint) ? 0 : 2;
            if (priority != rank) continue;
            auto it = old.find(f.item.stock_name());
            if (it == old.end() || !it->second.count) continue;
            auto& stock = it->second;
            if (exact) {
                auto variant = stock.variants.find(f.hint.fields);
                if (variant == stock.variants.end() || !variant->second) continue;
                --variant->second;
            }
            --stock.count;
            f.item = {};
        }
    }
    // Auto-unequipped loot still belongs to the wearer. Never synthesize
    // an item from a hint or credit a slot twice. A destroyed item is gone.
    std::array<bool,20> available{};
    for (int i=0; i<20; ++i)
        available[i] = hints[i].name && !already_worn(i,hints[i]) && outfits[i/5][i%5].empty();
    for (bool exact : {true,false}) {
        for (int i=0; i<20; ++i) {
            if (!available[i]) continue;
            auto match = [&](const WornHint& h) {
                return h.name == hints[i].name && (!exact || h.fields == hints[i].fields);
            };
            auto candidate = [&](const Found& f) {
                return !f.item.empty() && f.cat == -1 && match(f.hint);
            };
            auto f = std::find_if(found.begin(),found.end(),candidate);
            if (f == found.end()) continue;
            // If both players have indistinguishable claims and fewer
            // surviving copies, leave the ambiguous remainder in the draft.
            size_t needed = 0;
            bool contested = false;
            for (int j=0; j<20; ++j) if (available[j] && match(hints[j])) {
                ++needed;
                contested |= (j/10 != i/10);
            }
            if (contested && size_t(std::count_if(f,found.end(),candidate)) < needed) continue;
            f->cat = i/5;
            available[i] = false;
        }
    }
    for (auto& f : found) {
        if (f.item.empty()) continue;
        if (f.cat >= 0) result.worn.push_back({std::move(f.item),f.cat,f.slot});
        else result.choices.push_back({std::move(f.item)});
    }
    require(result.choices.size() <= kMaxLoot,kInventory);
}

// Once both sides know the picks, append only our share to our private copy.
// No pre-existing storage or trash record is removed or reordered.
void deposit_loot(bool guest, Result& r) {
    require(r.updated.empty() && !r.pending.empty(),kInventory);
    Database db(r.pending,true);
    const size_t room = db.free_storage();
    Items stored = r.stored, overflow;
    auto add = [&](const Item& item) {
        (stored.size() < room ? stored : overflow).push_back(item);
    };
    for (const auto& award : r.worn)
        if (award.cat/2 == int(guest) && award.slot == -1) add(award.item);
    for (const auto& choice : r.choices) {
        require(choice.owner == 0 || choice.owner == 1,kInventory);
        if (choice.owner == int(guest)) add(choice.item);
    }
    require(stored.size() <= room,kInventory);
    db.deposit("inventory_storage",stored);
    db.deposit("inventory_trash",overflow);
    r.updated = db.export_bytes();
    r.pending.clear();
    r.stored = std::move(stored);
    r.overflow = std::move(overflow);
}

void validate_keys(const Keys& keys) {
    std::set<uint64_t> unique;
    for (auto k : keys) require(k > 0 && k <= INT64_MAX && unique.insert(k).second, kWrongCat);
}
void validate_pair(const Pair& pair) {
    require(pair[0].key && pair[1].key && pair[0].key != pair[1].key &&
            pair[0].key <= INT64_MAX && pair[1].key <= INT64_MAX, kWrongCat);
}

} // namespace

const char* starting_routes(const Bytes& home, uint8_t& mask) {
    mask=0;
    return checked([&] {
        Database db(home);
        require(!db.property("on_adventure",true),kHomeOnly);
        // Missing flags are normal on a new home. Check both values, even
        // when chapter two is locked. The third act requires both unlocks.
        const auto desert=db.property("mapflag_DesertUnlocked",true);
        const auto lab=db.property("mapflag_LabUnlocked",true);
        require(desert<=1 && lab<=1);
        mask=desert ? (lab ? 7 : 3) : 1;
    });
}

const char* read_home(const Bytes& snapshot, Home& home, bool allow_small) {
    home = {};
    // Ineligible cards are common. Report them directly without triggering
    // the game's first-chance exception logger for a normal menu preview.
    const char* unavailable = nullptr;
    const char* error = checked([&] {
        Database db(snapshot);
        if (db.property("on_adventure",true)) { unavailable = kHomeOnly; return; }
        Home h;
        h.day = db.current_day();
        h.gold = db.property("house_gold");
        h.food = db.property("house_food");
        // The native box accepts today's adult strays immediately. An empty
        // room is a valid placement. Never enumerate the historical cats table.
        for (const auto& place : rooms(db)) {
            Candidate c;
            c.cat = {place.key, db.cat(place.key)};
            c.saved_outdoor = !place.indoor;
            if (describe(c.cat.record, c.info) && c.info.eligible(h.day))
                h.cats.push_back(std::move(c));
        }
        if (!allow_small && h.cats.size() < 2) {
            unavailable = "Need two adult, unretired cats. Adult strays count.";
            return;
        }
        home = std::move(h);
    });
    return error ? error : unavailable;
}

const char* check_solo(const Bytes& image) {
    return checked([&] {
        Database db(image);
        db.current_day();
        db.property("house_gold");
        db.property("house_food");
        const auto running=db.property("on_adventure",true);
        require(running<=1);
        if (!running) { rooms(db); return; }
        const auto state=db.file("adventure_state");
        size_t at=0;
        require(take<uint32_t>(state,at)==5);
        const auto count=take<uint64_t>(state,at);
        require(count>=1 && count<=4 && at+8*count<=state.size());
        for (size_t i=0;i<count;++i) db.cat(take<uint64_t>(state,at));
    });
}

const char* lab_home(const Bytes& snapshot, Bytes& output, Home& home) {
    output.clear();
    home = {};
    Bytes candidate;
    if (auto error = checked([&] {
        Database db(snapshot,true);
        if (!db.property("on_adventure",true)) { candidate=snapshot; return; }
        require(db.property("on_adventure")==1);
        const auto run=db.file("adventure_state");
        size_t pos=0;
        require(take<uint32_t>(run,pos)==5 && take<uint64_t>(run,pos)==4);
        Keys ids{};
        for (auto& id : ids) id=take<uint64_t>(run,pos);
        validate_keys(ids);
        // Keep the actual cat records, including jobs, skills, equipment,
        // birthdays and IDs. Only the private lab image changes their location.
        const auto layout=rooms(db);
        auto indoor=std::find_if(layout.begin(),layout.end(),
                                 [](const Placement& p) { return p.indoor; });
        require(indoor!=layout.end());
        auto placements=db.file("house_state");
        uint32_t count=uint32_t(layout.size());
        for (auto id : ids) {
            Details d;
            require(describe(db.cat(id),d),kWrongCat);
            if (find(layout,id) || d.missing()) continue;
            auto p=indoor->data;
            std::memcpy(p.data(),&id,8);
            const double x = 2.0 + double(count%6);
            std::memcpy(p.data()+p.size()-24,&x,8);
            placements.insert(placements.end(),p.begin(),p.end());
            ++count;
        }
        std::memcpy(placements.data()+4,&count,4);
        Query q(db.db.get(),"UPDATE files SET data=?2 WHERE key=?1");
        q.key("house_state"); q.set(placements); db.update(q);
        Query reset(db.db.get(),"UPDATE properties SET data=0 WHERE key='on_adventure'");
        db.update(reset);
        Query erase(db.db.get(),"DELETE FROM files WHERE key='adventure_state'");
        db.update(erase);
        candidate=db.export_bytes();
    })) return error;
    if (auto e=read_home(candidate,home)) return e;
    output.swap(candidate);
    return nullptr;
}

const char* assemble(const Bytes& host, const Pair& mine, const Pair& visiting,
                     int64_t guest_day, Keys& keys, Bytes& sandbox) {
    return checked([&] {
        validate_pair(mine);
        validate_pair(visiting);
        Database db(host, true);
        const auto day = db.home_day();
        const auto places = rooms(db);
        const auto next = db.next_key();
        Keys ids{mine[0].key, mine[1].key, next, next+1};
        validate_keys(ids);
        // Only these four cats appear in the temporary house. The host's
        // underlying registry and pedigree entries are never repurposed.
        Bytes layout{0,0,0,0,4,0,0,0};
        for (int i=0; i<4; ++i) {
            auto* original = find(places, mine[i%2].key);
            require(original, kWrongCat);
            auto placement = original->data;
            if (i < 2) {
                Details info;
                require(mine[i].record == db.cat(ids[i]) &&
                        describe(mine[i].record, info) && info.eligible(day), kWrongCat);
            } else {
                Bytes translated;
                require(travel_cat(visiting[i-2].record, guest_day, day, translated), kWrongCat);
                db.put(ids[i], translated, true);
                std::memcpy(placement.data(), &ids[i], 8);
                // Move half a tile toward the centre of the existing room.
                double x;
                auto* where = placement.data()+placement.size()-24;
                std::memcpy(&x, where, 8);
                x += x > 0 ? -0.5 : 0.5;
                std::memcpy(where, &x, 8);
            }
            layout.insert(layout.end(), placement.begin(), placement.end());
        }
        Query q(db.db.get(), "UPDATE files SET data=?2 WHERE key=?1");
        q.key("house_state"); q.set(layout); db.update(q);
        auto image = db.export_bytes();
        keys = ids;
        sandbox = std::move(image);
    });
}

const char* inspect_party(const Bytes& sandbox, const Keys& keys, const Pair& local,
                          bool guest, int64_t local_day, Party& party) {
    return checked([&] {
        validate_keys(keys);
        validate_pair(local);
        Database db(sandbox);
        Party p{};
        p.keys = keys;
        p.day = db.home_day();
        p.gold = db.property("house_gold");
        p.food = db.property("house_food");
        Outfits outfits{};
        const auto places = rooms(db);
        require(places.size() == 4, kWrongCat);
        for (int i=0; i<4; ++i) {
            const auto* place = find(places, keys[i]);
            auto record = db.cat(keys[i]);
            Details d;
            require(place && describe(record,d,&outfits[i]) && d.eligible(p.day), kWrongCat);
            p.identities[i] = d.identity;
            p.cats[i] = d;
            if (guest == (i>=2)) {
                Bytes expect;
                require(travel_cat(local[i%2].record, local_day, p.day, expect) &&
                        expect == record, kWrongCat);
            }
        }
        record_stock(db,outfits,p.brought,p.original_worn);
        party = std::move(p);
    });
}

namespace {
constexpr auto kRoute = "Select the same starting route on both PCs. Originals preserved.";
constexpr auto kLaunch = "Unsupported private start checkpoint. Original preserved.";
void file_set(Database& db,const char* key,const Bytes& data) {
    Query q(db.db.get(), db.file(key,true).empty() ?
        "INSERT INTO files(key,data) VALUES(?1,?2)" : "UPDATE files SET data=?2 WHERE key=?1");
    q.key(key); q.set(data); db.update(q);
}
Bytes bucket_bytes(const Items& items) {
    Bytes b(4);
    require(append_items(b,items),kInventory);
    return b;
}
std::string launch_route(Database& db) {
    require(db.property("on_adventure")==1,kLaunch);
    const auto started=db.property("adventure_started",true);
    require(started<=1,kLaunch);
    const auto b=db.file("chapter_map");
    size_t at=32; // four simulation seed words then the native chapter filename
    auto n=take<uint64_t>(b,at);
    require(n && n<=96 && at+n<=b.size(),kLaunch);
    const std::string name(reinterpret_cast<const char*>(b.data()+at),size_t(n));
    at+=size_t(n);
    // The stable map callback can arrive AFTER the native start flag flips.
    // The v10 first-chapter position identifies the start. An actual day-26
    // native start had 21 coins and 12 food before even entering a node.
    constexpr auto wrong="Private map is not at its initial start node. Original preserved.";
    require(b.size()-at>=34 && take<uint32_t>(b,at)==10 &&
            take<uint32_t>(b,at)==1 && take<uint8_t>(b,at)==0 &&
            take<uint64_t>(b,at)==5 && !std::memcmp(b.data()+at,"start",5),wrong);
    at+=5;
    require(take<uint32_t>(b,at)==0 && take<uint64_t>(b,at)>0,wrong);
    require(!db.property("savescumlocation",true),wrong);
    for (auto field:{"adventure_coins","adventure_food","adventure_furniture_boxes"})
        db.property(field,true); // retain bounds/type checks, not a position marker
    return name;
}
// The v5 native start checkpoint has BOTH a current and an initial roster.
// Check the two vectors independently. Never replace arbitrary UID bytes.
template<size_t N>
void roster(const Bytes& b,const std::array<uint64_t,N>& ids) {
    constexpr size_t span=8+N*8;
    require(b.size()>=4+span*2 && std::equal(b.begin()+4,b.begin()+4+span,b.end()-span),kLaunch);
    size_t at=0;
    require(take<uint32_t>(b,at)==5 && take<uint64_t>(b,at)==N,kLaunch);
    auto actual=ids;
    for (auto& id:actual) id=take<uint64_t>(b,at);
    require(std::is_permutation(ids.begin(),ids.end(),actual.begin()),kWrongCat);
}
Items shared_bag(const Loadouts& both) {
    Items bag=both[0].bag;
    bag.insert(bag.end(),both[1].bag.begin(),both[1].bag.end());
    require(bag.size()<=32,kInventory);
    return bag;
}

// Use identical per-side grant accounting at private submission and on both
// copies of the joint map. Bonus serials must remain in native bag order.
void record_bag(const Loadout& kit,int side,std::vector<Party::Carried>& carried) {
    std::map<std::string,size_t> allowance;
    for (const auto& cat:kit.cats)
        for (const auto& name:launch_bonus_names(cat.record)) ++allowance[name];
    for (const auto& item:kit.bag) {
        // A passive grant is created directly in the native launch bag.
        // The v5 source marker and unset sort position disappear later.
        auto& remaining=allowance[item.name];
        const bool bonus=remaining && item.fresh_grant();
        if (bonus) --remaining;
        carried.push_back({item,side,-1,-1,bonus});
    }
}
}
const char* private_launch(const Bytes& image,const Pair& mine,Loadout& loadout) {
    return checked([&] {
        Database db(image);
        validate_pair(mine);
        roster(db.file("adventure_state"),std::array<uint64_t,2>{mine[0].key,mine[1].key});
        Loadout l;
        l.day=uint32_t(db.current_day());
        l.route=launch_route(db);
        for (int i=0;i<2;++i) {
            auto& cat=l.cats[i];
            cat={mine[i].key,db.cat(mine[i].key)};
            Details before,after;
            require(describe(mine[i].record,before) && describe(cat.record,after) &&
                    before.identity==after.identity && after.eligible(l.day),kWrongCat);
        }
        l.bag=db.items("inventory_backpack");
        require(l.bag.size()<=32,kInventory);
        loadout=std::move(l);
    });
}
const char* merge_launch(const Bytes& host,const Loadouts& both,Keys& keys,Bytes& image) {
    return checked([&] {
        Database db(host,true);
        require(launch_route(db)==both[0].route && both[0].route==both[1].route,kRoute);
        const auto first=db.next_key();
        Keys ids{both[0].cats[0].key,both[0].cats[1].key,first,first+1};
        validate_keys(ids);
        auto b=db.file("adventure_state");
        roster(b,std::array<uint64_t,2>{ids[0],ids[1]});
        const auto day=db.current_day();
        for (int i=0;i<2;++i) {
            Bytes moved;
            require(travel_cat(both[1].cats[i].record,both[1].day,day,moved),kWrongCat);
            db.put(ids[2+i],moved,true);
        }
        // Keep native host order, then guest order, independent of local UID collisions.
        Bytes vector(40);
        vector[0]=4;
        std::memcpy(vector.data()+8,b.data()+12,16);
        std::memcpy(vector.data()+24,ids.data()+2,16);
        Bytes merged(b.begin(),b.begin()+4);
        merged.insert(merged.end(),vector.begin(),vector.end());
        merged.insert(merged.end(),b.begin()+28,b.end()-24);
        merged.insert(merged.end(),vector.begin(),vector.end());
        file_set(db,"adventure_state",merged);
        file_set(db,"house_state",Bytes(8));
        file_set(db,"inventory_storage",Bytes(4));
        file_set(db,"inventory_trash",Bytes(4));
        file_set(db,"inventory_backpack",bucket_bytes(shared_bag(both)));
        image=db.export_bytes();
        keys=ids;
    });
}
const char* inspect_launch(const Bytes& image,const Loadouts& both,const Keys& keys,Party& party) {
    return checked([&] {
        validate_keys(keys);
        Database db(image);
        require(launch_route(db)==both[0].route && both[0].route==both[1].route,kRoute);
        roster(db.file("adventure_state"),keys);
        require(rooms(db).empty() && db.items("inventory_storage").empty() &&
                db.items("inventory_trash").empty() &&
                db.file("inventory_backpack")==bucket_bytes(shared_bag(both)),kInventory);
        Party p;
        p.keys=keys; p.day=db.current_day(); p.separate=true;
        require(p.day==both[0].day,kWrongCat);
        for (int i=0;i<4;++i) {
            const auto& kit=both[i/2];
            Bytes translated;
            Outfit outfit;
            require(travel_cat(kit.cats[i%2].record,kit.day,p.day,translated) &&
                    translated==db.cat(keys[i]) && describe(translated,p.cats[i],&outfit),kWrongCat);
            p.identities[i]=p.cats[i].identity;
            for (int slot=0;slot<5;++slot)
                if (!outfit[slot].empty()) p.carried.push_back({outfit[slot],i/2,i,slot});
        }
        for (int side=0;side<2;++side) record_bag(both[side],side,p.carried);
        require(std::set<uint64_t>(p.identities.begin(),p.identities.end()).size()==4,kWrongCat);
        require(verify_departure(image,p),kLaunch);
        // Only the host map survives the merge. Exclude its initial purse
        // from both payouts. Never import the guest's private map balance.
        p.gold+=db.property("adventure_coins",true);
        p.food+=db.property("adventure_food",true);
        require(p.gold<=kMaxResource && p.food<=kMaxResource,kLaunch);
        party=std::move(p);
    });
}

// Check a *map* without assuming this is the starting chapter. The first
// roster can shrink when a cat dies. The final initial roster stays immutable.
bool valid_map(const Bytes& image,const Party& party) {
    return !checked([&] {
        Database db(image);
        require(party.separate && db.current_day()==party.day && db.property("on_adventure")==1 &&
                db.property("adventure_started",true)<=1 && rooms(db).empty());
        const auto state=db.file("adventure_state");
        size_t at=0;
        require(take<uint32_t>(state,at)==5);
        const auto count=take<uint64_t>(state,at);
        require(count>=1 && count<=4 && at+count*8+40<=state.size());
        std::set<uint64_t> seen;
        for (uint64_t i=0;i<count;++i) {
            const auto uid=take<uint64_t>(state,at);
            Details cat;
            require(uid && seen.insert(uid).second && describe(db.cat(uid),cat));
            auto it=std::find(party.keys.begin(),party.keys.end(),uid);
            if (it!=party.keys.end()) require(cat.identity==party.identities[it-party.keys.begin()]);
        }
        at=state.size()-40;
        require(take<uint64_t>(state,at)==4);
        Keys initial{};
        for (auto& id:initial) id=take<uint64_t>(state,at);
        require(std::is_permutation(initial.begin(),initial.end(),party.keys.begin()));
        const auto map=db.file("chapter_map");
        at=32;
        auto n=take<uint64_t>(map,at);
        require(n>0 && n<=96 && at+n<=map.size());
        for (auto name:{"inventory_backpack","inventory_storage","inventory_trash"}) db.items(name);
    });
}

namespace {
constexpr const char* bucket_names[]={"inventory_backpack","inventory_storage","inventory_trash"};
constexpr const char* balance_names[]={"adventure_coins","adventure_food","adventure_furniture_boxes"};
}
const char* read_map_kit(const Bytes& image,const Party& party,MapKit& kit) {
    return checked([&] {
        require(valid_map(image,party),kLaunch);
        Database db(image);
        const auto state=db.file("adventure_state");
        size_t at=4;
        const auto count=take<uint64_t>(state,at);
        MapKit sample{};
        for (uint64_t i=0;i<count;++i) {
            const auto key=take<uint64_t>(state,at);
            sample.roster.push_back({key,db.cat(key)});
        }
        for (int i=0;i<3;++i) {
            sample.buckets[i]=db.file(bucket_names[i],true);
            if (sample.buckets[i].empty()) sample.buckets[i].resize(4);
            sample.balances[i]=int32_t(db.property(balance_names[i],true));
        }
        kit=std::move(sample);
    });
}
const char* refresh_map_kit(const Bytes& image,const Party& party,const MapKit& kit,Bytes& result) {
    return checked([&] {
        Database db(image,true);
        const auto chapter=db.file("chapter_map");
        const auto state=db.file("adventure_state");
        size_t at=4;
        require(!kit.roster.empty() && kit.roster.size()<=4 &&
                take<uint64_t>(state,at)==kit.roster.size(),kWrongCat);
        for (const auto& c:kit.roster) {
            require(c.key==take<uint64_t>(state,at),kWrongCat);
            auto original=db.cat(c.key);
            if (c.record==original) continue;
            Details before,after;
            require(describe(original,before) && describe(c.record,after) &&
                    before.identity==after.identity,kWrongCat);
            db.put(c.key,c.record,false);
        }
        for (int i=0;i<3;++i) {
            const auto& data=kit.buckets[i];
            Items items;
            require(data.size()<=kMaxInvBytes && read_items(data,items),kInventory);
            if (data!=db.file(bucket_names[i],true)) file_set(db,bucket_names[i],data);
            const auto value=kit.balances[i];
            require(value>=0 && value<=kMaxResource,kInventory);
            if (value==db.property(balance_names[i],true)) continue;
            Query q(db.db.get(),"INSERT OR REPLACE INTO properties(key,data) VALUES(?1,?2)");
            q.key(balance_names[i]);
            require(sqlite3_bind_int64(q.stmt.get(),2,value)==SQLITE_OK);
            db.update(q);
        }
        auto next=db.export_bytes();
        require(valid_map(next,party) && Database(next).file("chapter_map")==chapter,kLaunch);
        result=std::move(next);
    });
}

bool verify_house_sync(const Bytes& checkpoint, const Party& party) {
    // An ordinary House or Prep update can change equipment and placement.
    // It cannot silently switch homes or rebind a member of the selected team.
    return !checked([&] {
        Database db(checkpoint);
        validate_keys(party.keys);
        require(db.property("current_day") >= party.day);
        for (size_t i=0; i<party.keys.size(); ++i) {
            Details info;
            require(describe(db.cat(party.keys[i]), info) &&
                    info.identity == party.identities[i], kWrongCat);
        }
    });
}

bool verify_departure(const Bytes& checkpoint, Party& party) {
    return !checked([&] {
        const auto& keys = party.keys;
        validate_keys(keys);
        Database db(checkpoint);
        require(db.property("on_adventure") == 1);
        auto b = db.file("adventure_state");
        size_t pos = 0;
        require(take<uint32_t>(b,pos) == 5 && take<uint64_t>(b,pos) == 4);
        Keys actual{};
        for (auto& id : actual) id = take<uint64_t>(b,pos);
        require(std::is_permutation(keys.begin(), keys.end(), actual.begin()));
        Outfits outfits{};
        std::array<CatSnapshot,4> departed{};
        for (size_t i=0; i<keys.size(); ++i) {
            const auto record=db.cat(keys[i]);
            auto& info=departed[i].info;
            require(describe(record,info,&outfits[i]) && info.identity == party.identities[i] &&
                    !info.missing(), kWrongCat);
            // The earlier box selection predates levels and skills granted
            // during native preparation. Always start at the four-cat map.
            departed[i].detailed=cat_profile(record,departed[i].profile);
        }
        // Neither sales before departure nor spending temporary resources
        // during prep should give either home extra gold or food on return.
        const auto gold = db.property("house_gold"), food = db.property("house_food");
        record_stock(db,outfits,party.brought,party.departure_worn);
        party.at_launch=read_progress(db);
        party.gold = (std::max)(party.gold, gold);
        party.food = (std::max)(party.food, food);
        party.departed=std::move(departed);
    });
}

namespace {
constexpr auto kConflict = "Cannot identify original gear safely. Both originals preserved.";
constexpr auto kBackpack = "inventory_backpack";
Items apply_bucket(const Items& original,int bucket,const std::vector<Debit>& debits) {
    Items out=original;
    std::set<size_t> seen;
    for (const auto& d:debits) if (d.bucket==bucket) {
        require(d.index<out.size() && seen.insert(d.index).second &&
                out[d.index].bytes==d.before.bytes,kConflict);
        out[d.index]=d.after;
    }
    out.erase(std::remove_if(out.begin(),out.end(),[](const Item& i){return i.empty();}),out.end());
    return out;
}
void apply_debits(Database& db,const Pair& local,const std::vector<Debit>& debits) {
    if (debits.empty()) return;
    std::set<size_t> serials;
    for (const auto& d:debits) {
        require(d.bucket>=0 && d.bucket<4 && !d.before.empty() && !d.before.quest() &&
                (d.after.empty() || (!d.after.quest() && d.before.stock_name()==d.after.stock_name())) &&
                serials.insert(d.serial).second,kConflict);
    }
    for (int i=0;i<2;++i) {
        auto* key=i ? kBackpack : "inventory_storage";
        if (std::any_of(debits.begin(),debits.end(),[&](const Debit& d){return d.bucket==i;}))
            file_set(db,key,bucket_bytes(apply_bucket(db.items(key),i,debits)));
        Outfit slots;
        Details info;
        require(db.cat(local[i].key)==local[i].record && describe(local[i].record,info,&slots),kWrongCat);
        bool change=false;
        std::set<size_t> seen;
        for (const auto& d:debits) if (d.bucket==2+i) {
            require(d.index<5 && seen.insert(d.index).second &&
                    slots[d.index].bytes==d.before.bytes,kConflict);
            slots[d.index]=d.after.empty()?Item{"",Bytes{5,0,0,0,0}}:d.after;
            change=true;
        }
        if (change) {
            Bytes changed;
            require(return_cat(local[i].record,local[i].record,slots,changed),kConflict);
            db.put(local[i].key,changed,false);
        }
    }
}

// Both the preflight and the eventual debit must consider the same original
// copies, in the same order. Trash and unselected cats are never sources.
std::vector<Debit> gear_sources(Database& db,const Pair& local) {
    std::vector<Debit> pool;
    for (int i=0;i<2;++i) {
        Details info;
        Outfit pre;
        require(describe(local[i].record,info,&pre),kWrongCat);
        for (size_t j=0;j<5;++j) if (!pre[j].empty()) pool.push_back({2+i,j,0,pre[j]});
    }
    for (int i=0;i<2;++i) {
        auto list=db.items(i ? "inventory_backpack":"inventory_storage");
        for (size_t j=0;j<list.size();++j) pool.push_back({i,j,0,list[j]});
    }
    return pool;
}

// An exact copy in storage outranks a different condition in the original
// slot. Use the old debit rule only if a historical launch has no exact copy.
auto gear_source(std::vector<Debit>& pool,const Party::Carried& a) {
    auto exact=pool.end(),fallback=pool.end();
    const auto fields=a.item.hint().fields;
    for (auto it=pool.begin();it!=pool.end();++it) {
        if (it->before.quest() || it->before.hint().fields!=fields) continue;
        const bool same_slot=a.cat>=0 && it->bucket==2+a.cat%2 && it->index==size_t(a.slot);
        if (it->before.same_departure_copy(a.item)) {
            if (same_slot) return it;
            exact=it;
        }
        if (same_slot || fallback==pool.end()) fallback=it;
    }
    return exact!=pool.end()?exact:fallback;
}

// LAB-007. Stock 1.1.21239 StartAdventure (0x3B1136) advances
// BRAND_NEW to condition 1. A home copy can still show 0. Limit this
// exception to one unambiguous item in its original outfit slot or bag.
// Do not relax box equality, grant accounting or return/debit matching.
bool native_first_use(const Debit& source,const Party::Carried& carried,
                      const std::vector<Debit>& original) {
    const auto& before=source.before;
    const auto& after=carried.item;
    if (carried.bonus || before.quest() || after.quest() ||
        before.name!=after.name || before.bytes.size()<18 ||
        before.bytes.size()!=after.bytes.size() || before.bytes.back()!=0 ||
        after.bytes.back()!=1 || !std::equal(before.bytes.begin(),before.bytes.end()-1,
                                              after.bytes.begin())) return false;
    if (carried.cat<0) {
        if (source.bucket!=1) return false;
    } else if (source.bucket!=2+carried.cat || source.index!=size_t(carried.slot)) return false;
    const auto family=before.stock_name();
    return std::count_if(original.begin(),original.end(),[&](const Debit& d) {
        return d.before.stock_name()==family;
    })==1;
}

struct ReturnedCopy {
    Item item;
    int cat,slot;
    bool used=false,stored=false;
};

// Native return reindexes the backpack in storage. A single used original
// alongside a fresh drop can be distinguished when both the condition change
// and the relative sort positions agree. A sort key alone is never an ID.
int resolve_backpack_pair(const Party& party,const Item& original,const MapKit& map,
                          const std::vector<ReturnedCopy>& found) {
    const auto family=original.stock_name();
    const auto& bytes=original.bytes;
    if (bytes.size()<18 || bytes[bytes.size()-2]!=0xff || bytes.back()!=1 ||
        map.roster.empty() || map.roster.size()>4) return -1;
    if (std::count_if(party.carried.begin(),party.carried.end(),[&](const Party::Carried& a){
            return a.item.stock_name()==family;
        })!=1) return -1;
    auto identical=[&](const Item& x) {
        return bytes.size()==x.bytes.size() && x.bytes[x.bytes.size()-2]==0xff &&
               std::equal(bytes.begin(),bytes.end()-6,x.bytes.begin());
    };
    for (const auto& cat:map.roster) {
        Details info;
        Outfit outfit;
        if (!describe(cat.record,info,&outfit)) return -1;
        for (const auto& x:outfit) if (!x.empty() && x.stock_name()==family) return -1;
    }
    auto position=[](const Item& x) {
        uint32_t n;
        std::memcpy(&n,x.bytes.data()+x.bytes.size()-6,sizeof n);
        return int64_t(n);
    };
    // Before home there must be precisely one pristine and one used copy,
    // both loose in the backpack. Exclude variants and competing sources.
    int64_t before[2]={-1,-1};
    for (size_t i=0;i<map.buckets.size();++i) {
        Items items;
        if (!read_items(map.buckets[i],items)) return -1;
        for (const auto& x:items) if (x.stock_name()==family) {
            if (i || !identical(x)) return -1;
            const auto condition=x.bytes.back();
            if (condition>1 || before[condition]!=-1) return -1;
            before[condition]=position(x);
        }
    }
    if (before[0]<0 || before[1]<0 || before[0]==before[1]) return -1;
    int after[2]={-1,-1};
    for (size_t j=0;j<found.size();++j) {
        const auto& x=found[j];
        if (x.item.stock_name()!=family) continue;
        if (!x.stored || x.used || !identical(x.item)) return -1;
        const auto condition=x.item.bytes.back();
        if (condition!=1 && condition!=3) return -1;
        auto& match=after[condition==3];
        if (match!=-1) return -1;
        match=int(j);
    }
    if (after[0]<0 || after[1]<0 ||
        position(found[after[1]].item)-before[1]!=position(found[after[0]].item)-before[0])
        return -1;
    return after[1];
}

// Reconcile each actual carried copy once. Slot + owner identifies its source,
// never the game's transient object ID. Refuse non-equivalent ambiguous wear.
void reconcile(Database& db,Database& finish,const Pair& local,const Party& party,
               bool guest,const std::array<Bytes,4>& survivors,Outfits& outfits,
               WornGear& hints,Result& result,const MapKit* home_map) {
    auto pool=gear_sources(db,local);
    std::vector<ReturnedCopy> found;
    for (const char* key:{"inventory_storage","inventory_backpack","inventory_trash"})
        for (auto& item:finish.items(key)) if (!item.quest())
            found.push_back({item,-1,-1,false,std::strcmp(key,"inventory_storage")==0});
    for (int c=0;c<4;++c) for (int s=0;s<5;++s)
        if (!outfits[c][s].empty() && !outfits[c][s].quest()) found.push_back({outfits[c][s],c,s});
    auto same=[](const Item& a,const Item& b) {
        return a.hint().fields==b.hint().fields && a.bytes.back()==b.bytes.back();
    };
    const auto& old=party.carried;
    require(old.size()<=52 && !(party.exhausted>>old.size()),kConflict);
    std::vector<int> matches(old.size(),-1);
    // Prefer exact original slot, then exact fields, then a known charge transition.
    for (int pass=0;pass<3;++pass) for (size_t i=0;i<old.size();++i) {
        if (old[i].bonus || matches[i]>=0 || (party.exhausted & (uint64_t(1)<<i))) continue;
        const auto& a=old[i];
        require(!a.item.quest(),kConflict);
        int candidate=-1;
        for (size_t j=0;j<found.size();++j) {
            const auto& f=found[j];
            if (f.used || a.item.stock_name()!=f.item.stock_name()) continue;
            if (pass==0 && (a.cat<0 || a.cat!=f.cat || a.slot!=f.slot)) continue;
            if (pass<2 && a.item.hint().fields!=f.item.hint().fields) continue;
            if (candidate>=0) {
                if (!same(found[candidate].item,f.item)) {
                    require(pass==1 && home_map,kConflict);
                    candidate=resolve_backpack_pair(party,a.item,*home_map,found);
                    require(candidate>=0,kConflict);
                    break;
                }
                continue;
            }
            candidate=int(j);
        }
        if (candidate<0) continue;
        auto& chosen=found[candidate];
        if (pass>0) {
            for (size_t k=i+1;k<old.size();++k) {
                if (old[k].bonus || matches[k]>=0 || a.owner==old[k].owner ||
                    a.item.stock_name()!=old[k].item.stock_name() ||
                    (pass==1 && a.item.hint().fields!=old[k].item.hint().fields)) continue;
                // Indistinguishable copies can be credited only when everyone
                // has a surviving equivalent copy.
                auto count=std::count_if(found.begin(),found.end(),[&](const ReturnedCopy& f) {
                    return !f.used && same(chosen.item,f.item);
                });
                require(count>=std::count_if(old.begin()+i,old.end(),[&](const Party::Carried& t) {
                    return !t.bonus && a.item.stock_name()==t.item.stock_name();
                }),kConflict);
            }
        }
        matches[i]=candidate; chosen.used=true;
        if (chosen.cat>=0) outfits[chosen.cat][chosen.slot]={};
    }
    for (size_t i=0;i<old.size();++i) {
        const auto& a=old[i];
        // A surviving bonus follows the same wearer/draft rules as loot.
        // It has no original to debit. Never mint a copy for a lost grant.
        if (a.bonus || a.owner!=int(guest)) continue;
        auto candidate=gear_source(pool,a);
        require(candidate!=pool.end(),kConflict);
        auto debit=*candidate;
        pool.erase(candidate);
        debit.serial=i;
        if (debit.bucket>=2 && survivors[2*int(guest)+debit.bucket-2].empty()) continue;
        if (matches[i]>=0) {
            debit.after=found[matches[i]].item;
            // The position belongs to the private inventory, not the temporary map.
            std::copy_n(debit.before.bytes.end()-6,4,debit.after.bytes.end()-6);
        }
        result.debits.push_back(std::move(debit));
    }
    apply_debits(db,local,result.debits);
    // Reuse the normal wearer and auto-unequip logic on unclaimed items only.
    Items loose;
    for (const auto& f:found) if (!f.used && f.cat<0) loose.push_back(f.item);
    file_set(finish,"inventory_storage",bucket_bytes(loose));
    file_set(finish,"inventory_backpack",Bytes(4));
    Party fresh;
    collect_loot(finish,fresh,outfits,hints,result);
}
}

const char* verify_private_loadout(const Bytes& original,const Pair& mine,const Loadout& kit) {
#ifdef MGMP_GEAR_EVIDENCE
    inspect::gear::last={};
#endif
    return checked([&] {
        constexpr auto kOrigin = "Cannot verify departure gear against your home inventory. Original preserved.";
        validate_pair(mine);
        Database db(original);
        const auto day=db.home_day();
        const auto places=rooms(db);
        require(day==kit.day,kWrongCat);
        require(kit.bag.size()<=32,kInventory);
        std::vector<Party::Carried> carried;
        for (int i=0;i<2;++i) {
            Details before,after;
            Outfit outfit;
            const auto& cat=kit.cats[i];
            require(cat.key==mine[i].key && find(places,cat.key) && db.cat(cat.key)==mine[i].record &&
                    describe(mine[i].record,before) && describe(cat.record,after,&outfit) &&
                    before.eligible(day) && after.eligible(day) && before.identity==after.identity,kWrongCat);
            for (int slot=0;slot<5;++slot)
                if (!outfit[slot].empty()) carried.push_back({outfit[slot],0,i,slot});
        }
        record_bag(kit,0,carried);
        const auto original_gear=gear_sources(db,mine);
        auto pool=original_gear;
        for (const auto& entry:carried) {
            const auto& item=entry.item;
            require(!item.empty() && item.bytes.size()>=18,kInventory);
            require(!item.quest(),"Quest items cannot depart in a shared adventure. Original preserved.");
            if (entry.bonus) continue;
            const auto source=gear_source(pool,entry);
            const bool verified=source!=pool.end() && (source->before.same_departure_copy(item) ||
                native_first_use(*source,entry,original_gear));
#ifdef MGMP_GEAR_EVIDENCE
            if (!verified) {
                // The original decision and error below are authoritative.
                // Optional evidence collection cannot replace either one.
                try {inspect::gear::rejected(kit,carried,entry,original_gear,pool);}
                catch (...) {inspect::gear::last={};}
            }
#endif
            require(verified,kOrigin);
            pool.erase(source);
        }
    });
}

const char* settle(const Bytes& original, const Pair& local, const Party& party,
                   bool guest, const Bytes& returned, Result& result, const WornGear& worn,
                   const MapKit* home_map) {
    result = {};
    return checked([&] {
        validate_keys(party.keys);
        validate_pair(local);
        Database db(original, true), finish(returned,party.separate);
        const auto day = db.home_day();
        require(finish.home_day() >= party.day && party.day >= 0);
        const auto before = rooms(db), after = rooms(finish);
        Result r;
        // The host's launch balance already includes any starting purse.
        // Compute both deltas before touching either private balance.
        auto gain = [&](const char* prop, int64_t baseline) {
            require(baseline >= 0 && baseline <= kMaxResource);
            return (std::max)(int64_t(0), finish.property(prop)-baseline);
        };
        const auto coins=gain("house_gold",party.gold);
        const auto food=gain("house_food",party.food);
        const bool historical=party.payout==Payout::HistoricalSplit;
        r.gold=uint32_t(historical ? (coins+!guest)/2 : coins);
        // Nearest whole unit to 4/5, using a 64-bit intermediate on both peers.
        r.food=uint32_t(party.payout==Payout::Food80 ? (food*4+2)/5 : (food+guest)/2);
        db.add("house_gold",r.gold);
        db.add("house_food",r.food);
        const auto prior_progress=read_progress(db);
        r.permanent=progress::merge(prior_progress,party.at_launch,read_progress(finish),historical,
                                    party.separate && !party.legacy_progress);
        // A journal change must also be reproducible using just the two
        // local snapshots. An unsupported story entry cannot block normal loot.
        if (!r.permanent.npc.empty() || !r.permanent.unlocks.empty() || !r.permanent.flags.empty()) {
            auto expected=prior_progress;
            for (const auto& [key,value]:r.permanent.flags) expected.flags[key]=value;
            if (!r.permanent.npc.empty()) expected.npc=r.permanent.npc;
            if (!r.permanent.unlocks.empty()) expected.unlocks=r.permanent.unlocks;
            progress::Delta verified;
            if (!progress::audit(prior_progress,expected,verified,historical)) {
                r.permanent={};
                r.permanent.partial=true;
            }
        }
        write_progress(db,prior_progress,r.permanent);
        // Both peers derive the same ownership list, including partner
        // survivors. Never attribute a stored item to a missing cat.
        Outfits outfits{};
        std::array<Bytes,4> records;
        WornGear hints{};
        for (int idx=0; idx<4; ++idx) {
            const auto key = party.keys[idx];
            if (!find(after,key)) continue;
            auto record = finish.cat(key,true);
            if (record.empty()) continue;
            Details post;
            Outfit outfit;
            require(describe(record,post,&outfit) && post.identity == party.identities[idx],kWrongCat);
            if (post.missing()) continue;
            r.arrived[idx].info=std::move(post);
            r.arrived[idx].detailed=cat_profile(record,r.arrived[idx].profile);
            records[idx] = std::move(record);
            outfits[idx] = std::move(outfit);
            std::copy_n(worn.begin()+5*idx,5,hints.begin()+5*idx);
        }
        if (party.separate) reconcile(db,finish,local,party,guest,records,outfits,hints,r,home_map);
        else collect_loot(finish,party,outfits,hints,r);
        const size_t room = db.free_storage();
        for (int i=0; i<2; ++i) {
            const auto idx = i + (guest ? 2 : 0);
            const auto& own = local[i];
            Details pre;
            Outfit slots;
            const auto amended=db.cat(own.key);
            require(find(before, own.key) && (party.separate || amended==own.record) &&
                    describe(amended,pre,&slots) && pre.eligible(day) &&
                    pre.identity == party.identities[idx], kWrongCat);
            if (records[idx].empty()) continue;
            for (auto& award : r.worn) {
                if (award.cat != idx || award.slot < 0) continue;
                auto& prior = slots[award.slot];
                if (!prior.empty()) {
                    // Original gear must never become disposable overflow.
                    if (r.stored.size() >= room) { award.slot = -1; continue; }
                    r.stored.push_back(prior);
                }
                prior = award.item;
            }
            Bytes updated;
            require(return_cat(own.record,records[idx],slots,updated),kWrongCat);
            db.put(own.key, updated, false);
            r.survivor[i] = true;
            require(describe(updated,r.returned[i]), kWrongCat);
        }
        r.pending = db.export_bytes();
        if (r.choices.empty()) deposit_loot(guest,r);
        result = std::move(r);
    });
}

const char* complete_loot(bool guest, Result& result) {
    return checked([&] { deposit_loot(guest,result); });
}

const char* audit_settlement(const Bytes& before, const Bytes& after, SettlementAudit& audit,
                             const std::vector<Debit>& debits, const Pair& local, bool archive) {
    audit = {};
    return checked([&] {
        Database a(before,!debits.empty()), b(after);
        apply_debits(a,local,debits);
        SettlementAudit check;
        check.day = b.home_day();
        require(check.day == a.home_day());
        check.gold = b.property("house_gold") - a.property("house_gold");
        check.food = b.property("house_food") - a.property("house_food");
        require(check.gold >= 0 && check.food >= 0);
        auto identical = [](Query& x, Query& y, int col) {
            auto* l = x.stmt.get();
            auto* r = y.stmt.get();
            int kind = sqlite3_column_type(l,col);
            if (kind != sqlite3_column_type(r,col)) return false;
            if (kind == SQLITE_NULL) return true;
            if (kind == SQLITE_INTEGER)
                return sqlite3_column_int64(l,col) == sqlite3_column_int64(r,col);
            if (kind == SQLITE_FLOAT)
                return sqlite3_column_double(l,col) == sqlite3_column_double(r,col);
            const auto* p = sqlite3_column_blob(l,col);
            const auto* q = sqlite3_column_blob(r,col);
            const int len = sqlite3_column_bytes(l,col);
            return len == sqlite3_column_bytes(r,col) && (!len || (p && q && !std::memcmp(p,q,len)));
        };
        require(progress::audit(read_progress(a),read_progress(b),check.permanent,archive));
        for (bool props:{false,true}) {
            const auto* sql=props?
                "SELECT key,data FROM properties WHERE key NOT IN ('house_gold','house_food') ORDER BY key":
                "SELECT key,data FROM files WHERE key NOT IN ('inventory_storage','inventory_trash','npc_progress','unlocks') ORDER BY key";
            Query x(a.db.get(),sql), y(b.db.get(),sql);
            auto next=[&](Query& q) {
                std::string key;
                while (q.row()) if (!props || !progress_key(q,key)) return true;
                return false;
            };
            while (next(x)) require(next(y) && identical(x,y,0) && identical(x,y,1));
            require(!next(y));
        }
        auto additions = [&](const char* name) {
            auto old = a.items(name), now = b.items(name);
            require(now.size() >= old.size(),kInventory);
            for (size_t i=0; i<old.size(); ++i)
                require(old[i].bytes == now[i].bytes,kInventory);
            now.erase(now.begin(),now.begin()+old.size());
            return now;
        };
        auto stored = additions("inventory_storage");
        auto overflow = additions("inventory_trash");
        check.stored = stored.size();
        check.overflow = overflow.size();
        const char* sql = "SELECT key,data FROM cats ORDER BY key";
        Query x(a.db.get(),sql), y(b.db.get(),sql);
        while (x.row()) {
            require(y.row() && identical(x,y,0),kWrongCat);
            ++check.cats;
            if (identical(x,y,1)) continue;
            require(check.changed.size()<2 && x.integer()>0,kWrongCat);
            ChangedCat c{};
            c.key = uint64_t(x.integer());
            Outfit pre,post;
            require(describe(a.cat(c.key),c.before,&pre) && describe(b.cat(c.key),c.after,&post) &&
                    c.before.eligible(check.day) && !c.after.missing() &&
                    c.before.identity == c.after.identity && c.before.birthday == c.after.birthday,kWrongCat);
            for (size_t i=0; i<pre.size(); ++i) {
                if (pre[i].bytes == post[i].bytes) continue;
                if (!pre[i].empty()) {
                    // Displaced originals must be safe in storage, never trash.
                    auto pos = std::find_if(stored.begin(),stored.end(),
                                            [&](const Item& f) { return f.bytes==pre[i].bytes; });
                    require(pos != stored.end(),kInventory);
                    stored.erase(pos);
                }
                if (!post[i].empty()) check.gains.push_back(post[i]);
            }
            check.changed.push_back(std::move(c));
        }
        require(!y.row(),kWrongCat);
        check.gains.insert(check.gains.end(),stored.begin(),stored.end());
        check.gains.insert(check.gains.end(),overflow.begin(),overflow.end());
        audit = std::move(check);
    });
}

bool result_matches(const SettlementAudit& audit, const Pair& local, bool guest, const Result& r) {
    if (audit.permanent.flags!=r.permanent.flags || audit.permanent.npc!=r.permanent.npc ||
        audit.permanent.unlocks!=r.permanent.unlocks) return false;
    if (audit.gold != r.gold || audit.food != r.food || audit.stored != r.stored.size() ||
        audit.overflow != r.overflow.size()) return false;
    for (const auto& c : audit.changed) {
        int i = local[0].key == c.key ? 0 : 1;
        if (local[i].key != c.key || !r.survivor[i] || c.after.identity != r.returned[i].identity ||
            c.after.level != r.returned[i].level) return false;
    }
    // Compare exact byte multiplicities, including the condition and uses
    // of identical-looking items, independently of their final destinations.
    std::map<Bytes,size_t> expected;
    for (const auto& a : r.worn) if (a.cat/2 == int(guest)) ++expected[a.item.bytes];
    for (const auto& c : r.choices) if (c.owner == int(guest)) ++expected[c.item.bytes];
    for (const auto& item : audit.gains) {
        auto it = expected.find(item.bytes);
        if (it==expected.end()) return false;
        if (!--it->second) expected.erase(it);
    }
    return expected.empty();
}


namespace {
void verified(const char* error) {
    if (error) throw Failure{error};
}
constexpr auto kBird="BonusBirdsKilled";
Bytes award_bird(const Bytes& input) {
    Database copy(input,true);
    Query exists(copy.db.get(),"SELECT data FROM properties WHERE key='BonusBirdsKilled'");
    if (exists.row()) {
        require(!exists.row());
        copy.add(kBird,1);
    } else {
        Query q(copy.db.get(),"INSERT INTO properties(key,data) VALUES('BonusBirdsKilled',1)");
        copy.update(q);
    }
    return copy.export_bytes();
}
// A fresh copy can contain one independently evidenced counter in addition
// to normal P48 rewards. Validate the rest against the usual local audit.
void validate_auxiliary_tables(Database& a,Database& b) {
    for (const auto* table:{"furniture","winning_teams"}) {
        std::string sql=std::string("SELECT key,data FROM ")+table+" ORDER BY key";
        Query x(a.db.get(),sql.c_str()),y(b.db.get(),sql.c_str());
        while (x.row()) {
            require(y.row() && x.integer()==y.integer());
            auto* l=x.stmt.get();auto* r=y.stmt.get();
            require(sqlite3_column_type(l,1)==SQLITE_BLOB && sqlite3_column_type(r,1)==SQLITE_BLOB);
            const int length=sqlite3_column_bytes(l,1);
            const auto* p=sqlite3_column_blob(l,1);
            const auto* q=sqlite3_column_blob(r,1);
            require(length==sqlite3_column_bytes(r,1) && (!length || (p && q && !memcmp(p,q,length))));
        }
        require(!y.row());
    }
}
}
const char* audit_recovery(const Bytes& original,const Bytes& proposed,
                           SettlementAudit& audit,bool& bird) {
    audit={};bird=false;
    return checked([&] {
        Database before(original),after(proposed);
        validate_auxiliary_tables(before,after);
        auto diff=after.property(kBird,true)-before.property(kBird,true);
        require(diff==0 || diff==1);
        bird=diff==1;
        if (bird) verified(audit_settlement(award_bird(original),proposed,audit,{},{},true));
        else verified(audit_settlement(original,proposed,audit,{},{},true));
        require(audit.changed.size()==2,kWrongCat);
        for (const auto& cat:audit.changed) require(cat.after.retired() && cat.after.level>0,kWrongCat);
    });
}

const char* recover_adventure(const Bytes& host,const Bytes& guest,const Bytes& departure,
        const Bytes& last_battle,const Bytes& returned,uint32_t coins,uint32_t food,Recovery& out) {
    out={};
    return checked([&] {
        Recovery plan;
        const Bytes* originals[]{&host,&guest};
        verified(read_home(host,plan.homes[0]));
        verified(read_home(guest,plan.homes[1]));
        Database launch(departure),late(last_battle),finish(returned,true);
        const auto day=plan.homes[0].day;
        const auto elapsed=finish.home_day()-day;
        require(launch.current_day()==day && late.current_day()==day &&
                (elapsed==0 || elapsed==1),"Checkpoint dates do not match.");
        const auto members=launch.file("adventure_state");
        size_t pos=0;
        require(take<uint32_t>(members,pos)==5 && take<uint64_t>(members,pos)==4,kWrongCat);
        Keys keys{};
        for (auto& uid:keys) uid=take<uint64_t>(members,pos);
        validate_keys(keys);
        // Visiting cats were inserted after max(host.cats.key) at assembly.
        // Do not assume that the guest's personal IDs differ from the host's.
        std::sort(keys.begin(),keys.end());
        std::set<uint64_t> matched;
        for (size_t i=0;i<4;++i) {
            Details traveler;
            require(describe(launch.cat(keys[i]),traveler) &&
                    matched.insert(traveler.identity).second,kWrongCat);
            const auto& local=plan.homes[i/2];
            const Candidate* found=nullptr;
            for (const auto& c:local.cats) if (c.info.identity==traveler.identity) {
                require(!found,kWrongCat);
                found=&c;
            }
            require(found && (i>=2 || found->cat.key==keys[i]) &&
                    found->info.birthday-local.day==traveler.birthday-day &&
                    found->info.name==traveler.name,kWrongCat);
            plan.selections[i/2][i%2]=found->cat;
        }
        Keys actual{};
        Bytes sandbox;
        verified(assemble(host,plan.selections[0],plan.selections[1],plan.homes[1].day,actual,sandbox));
        require(actual==keys,kWrongCat);
        Party common,remote;
        verified(inspect_party(sandbox,keys,plan.selections[0],false,day,common));
        verified(inspect_party(sandbox,keys,plan.selections[1],true,plan.homes[1].day,remote));
        require(common.identities==remote.identities && verify_departure(departure,common),kWrongCat);
        Party check_late=common;
        require(verify_departure(last_battle,check_late),kWrongCat);
        WornGear worn{};
        std::array<Outfit,4> outfits{};
        for (size_t i=0;i<4;++i) {
            Details previous,survivor;
            require(describe(late.cat(keys[i]),previous,&outfits[i]) &&
                    describe(finish.cat(keys[i]),survivor) && survivor.identity==common.identities[i] &&
                    previous.identity==survivor.identity && previous.job==survivor.job &&
                    previous.level<=survivor.level && previous.birthday==survivor.birthday &&
                    !survivor.missing() && survivor.retired(),kWrongCat);
            for (size_t slot=0;slot<5;++slot) worn[i*5+slot]=outfits[i][slot].hint();
        }
        // Only compensate the single overnight feeding gap, using the last
        // shared home-entry inventory. Do not replay any other day change.
        const auto gap=common.food+food-finish.property("house_food");
        require(finish.property("house_gold")==common.gold+coins && gap>=0 && gap<=4*elapsed,
                "Inventory and return balances cannot be reconciled.");
        plan.overnight_food=uint32_t(gap);
        finish.add("house_food",plan.overnight_food);
        const auto snapshot=finish.export_bytes();
        auto birds=launch.property(kBird,true);
        plan.bird=late.property(kBird,true)==birds+1 && finish.property(kBird,true)==birds+1;
        const auto final_progress=read_progress(finish);
        std::multiset<Bytes> payouts;
        for (int side=0;side<2;++side) {
            const Bytes& base=*originals[side];
            auto& r=plan.sides[side];
            auto party=common;
            party.payout=Payout::HistoricalSplit;
            Database local(base);
            // Completed boss requirements must not accrue more repeats just
            // because the host's permanent progress was behind the guest.
            for (const auto* key:{"sfunlockcounter_boss_unlock_ratking","sfunlockcounter_boss_unlock_queenhippo"}) {
                auto it=final_progress.flags.find(key);
                if (it!=final_progress.flags.end() &&
                    local.property(key,true)>=(std::strstr(key,"ratking")?1:3))
                    party.at_launch.flags[key]=it->second;
            }
            verified(settle(base,plan.selections[side],party,side!=0,snapshot,r,worn));
            require(r.survivor[0] && r.survivor[1] && r.choices.empty() && !r.updated.empty(),
                    "Missing survivor or unresolved draft. No award was guessed.");
            for (const auto& award:r.worn) {
                require(award.cat>=0 && award.cat<4 && award.slot==-1,kInventory);
                // Refuse name-only guesses. Require exactly one matching
                // owner/slot, excluding the native sort position and wear.
                const auto hint=award.item.hint();
                size_t claims=0;
                for (size_t j=0;j<worn.size();++j)
                    if (hint.name && hint.name==worn[j].name && hint.fields==worn[j].fields) {
                        ++claims;
                        require(int(j/5)==award.cat,kInventory);
                    }
                require(claims==1,kInventory);
            }
            if (plan.bird) r.updated=award_bird(r.updated);
            SettlementAudit audit;
            bool bird=false;
            verified(audit_recovery(base,r.updated,audit,bird));
            require(bird==plan.bird && result_matches(audit,plan.selections[side],side!=0,r),
                    "Settlement audit failed.");
            for (const auto& gain:audit.gains) payouts.insert(gain.bytes);
        }
        auto& a=plan.sides[0];auto& b=plan.sides[1];
        require(a.gold+b.gold==coins && a.food+b.food==food && a.worn.size()==b.worn.size());
        std::set<std::pair<int,uint64_t>> unique;
        for (size_t i=0;i<a.worn.size();++i) {
            const auto& x=a.worn[i];const auto& y=b.worn[i];
            auto p=payouts.find(x.item.bytes);
            require(x.cat==y.cat && x.item.bytes==y.item.bytes && p!=payouts.end() &&
                    unique.emplace(x.cat,x.item.hint().fields).second,kInventory);
            payouts.erase(p);
        }
        require(payouts.empty(),kInventory);
        out=std::move(plan);
    });
}
} // namespace mgmp::expedition
