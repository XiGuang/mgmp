#pragma once
// Mewgenics 1.1.21239. The SQLite cats.key is the registry UID. The first
// 64-bit field of the *payload* is a separate persistent identity. Re-keying
// an imported cat must never overwrite that field with the registry UID.
#include "mgmp_proto.h"
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace mgmp::expedition {

using Bytes = std::vector<uint8_t>;
constexpr size_t kRecordLimit = 65536;

struct Cat {
    uint64_t key = 0;
    Bytes record;
};
// The five inline cat slots and the three inventory buckets share the
// native v5 Equipment format. Keep all fields, including charges and wear.
struct Item {
    std::string name;
    Bytes bytes;
    bool empty() const { return name.empty(); }
    bool quest() const { return bytes.size() >= 18 && bytes[bytes.size()-2] != 0xff; }
    bool fresh_grant() const;
    bool same_departure_copy(const Item& other) const;
    std::string stock_name() const;
    WornHint hint() const;
};
using Outfit = std::array<Item,5>;
using Items = std::vector<Item>;
// Bounded allowances from the four native v19 passive slots at launch.
std::vector<std::string> launch_bonus_names(const Bytes& record);
bool read_items(const Bytes& bucket, Items& items);
bool append_items(Bytes& bucket, const Items& items);
// Input is the uncompressed v19 stream from SerializeCatData, before
// ReturnToHouseSuccess can move items from cat slots into storage.
bool worn_hints(const Bytes& raw, uint64_t identity, WornHint* five);
struct Details {
    uint64_t identity = 0;
    std::string name, job;
    uint32_t level = 0;
    int64_t birthday = 0;
    uint64_t flags = 0;
    bool missing() const { return (flags & (0x20 | 0x4000)) != 0; } // dead or donated
    bool retired() const { return (flags & 2) != 0; }
    bool eligible(int64_t day) const {
        // Native age 1 is still a kitten. Day zero adults have negative birthdays.
        return !missing() && !retired() && day >= 0 && day <= 1000000 &&
               birthday <= day - 2 && birthday >= day - 1000000;
    }
};

// Read-only v19 campaign values, in STR DEX CON INT SPD CHA LCK order.
// Class, item and conditional effects are not folded into these arrays.
// The game stores unhurt cats with a sentinel instead of a numeric max.
struct CatProfile {
    std::array<int32_t,7> base{}, growth{}, injury{};
    int32_t hp = 0;
    bool full_hp() const { return hp == 0x3fffffff; }
    std::array<std::string,2> basic{}; // move, attack
    std::array<std::string,4> active{}, inherited{};
    std::array<std::string,2> passive{}, mutation{};
    std::array<int32_t,2> passive_rank{}, mutation_rank{};
};

// All transformations operate on private byte arrays, never a live CatData*.
bool describe(const Bytes& record, Details& info, Outfit* outfit = nullptr);
// Optional display details. Failure leaves out unchanged and does not
// invalidate a cat whose name, class and outfit can still be decoded.
bool cat_profile(const Bytes& record, CatProfile& out);
// Native display clones use the same validated v19 data as a boxed resident.
bool preview_record(const Bytes& raw, Bytes& record);
bool preview_raw(const Bytes& record, uint64_t expected, Bytes& raw);
bool travel_cat(const Bytes& record, int64_t from_day, int64_t to_day, Bytes& result);
bool return_cat(const Bytes& original, const Bytes& survivor, const Outfit& outfit, Bytes& result);

} // namespace mgmp::expedition
