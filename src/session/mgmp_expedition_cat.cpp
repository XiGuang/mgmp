#include "mgmp_expedition_cat.h"
#include <windows.h>
#include <algorithm>
#include <cstring>

namespace mgmp::expedition {
namespace {

template<class T> T get(const Bytes& b, size_t at) {
    T value{};
    if (at <= b.size() && sizeof(T) <= b.size() - at)
        std::memcpy(&value, b.data()+at, sizeof(value));
    return value;
}

// A cats.data record is [u32 raw size][one raw LZ4 block]. Bound output
// before allocating. Matches can overlap, so memcpy/memmove is insufficient.
bool unpack(const Bytes& record, Bytes& b) {
    const size_t size = get<uint32_t>(record, 0);
    if (size < 512 || size > kRecordLimit || record.size() > kRecordLimit) return false;
    b.clear();
    b.reserve(size);
    size_t pos = 4;
    auto length = [&](size_t& n) {
        if (n != 15) return true;
        uint8_t more;
        do {
            if (pos == record.size()) return false;
            more = record[pos++];
            n += more;
            if (n > size) return false;
        } while (more == 255);
        return true;
    };
    while (pos < record.size()) {
        const uint8_t tag = record[pos++];
        size_t n = tag >> 4;
        if (!length(n) || n > record.size()-pos || n > size-b.size()) return false;
        b.insert(b.end(), record.begin()+pos, record.begin()+pos+n);
        pos += n;
        if (pos == record.size()) return b.size() == size && n >= 5;
        if (record.size()-pos < 2) return false;
        const size_t distance = get<uint16_t>(record, pos);
        pos += 2;
        if (!distance || distance > b.size()) return false;
        n = tag & 15;
        if (!length(n) || n+4 > size-b.size()) return false;
        for (size_t i=0; i<n+4; ++i) b.push_back(b[b.size()-distance]);
    }
    return false;
}

// Native reads accept a final all-literal sequence. Only the two returning
// records are re-encoded, so no dependency on a separate compression DLL.
bool pack(const Bytes& b, Bytes& out) {
    if (b.size() < 512 || b.size() > kRecordLimit) return false;
    const uint32_t size = uint32_t(b.size());
    out.resize(4);
    std::memcpy(out.data(), &size, 4);
    out.push_back(0xf0);
    size_t n = b.size()-15;
    for (; n >= 255; n -= 255) out.push_back(255);
    out.push_back(uint8_t(n));
    out.insert(out.end(), b.begin(), b.end());
    return out.size() <= kRecordLimit;
}

struct Layout {
    size_t equipment = 0, after_equipment = 0, birthday = 0;
    Outfit slots;
    Details info;
};

bool read_string(const Bytes& b, size_t& at, size_t limit, bool empty = false) {
    if (at > b.size() || b.size()-at < 8) return false;
    const auto len = get<uint64_t>(b, at);
    at += 8;
    if ((!len && !empty) || len > limit || len > b.size()-at) return false;
    for (size_t i=0; i<len; ++i) {
        const uint8_t ch = b[at+i];
        if (ch < 32 || ch >= 127) return false;
    }
    at += size_t(len);
    return true;
}

bool read_item(const Bytes& b, size_t& at, Item& item) {
    if (at > b.size() || b.size()-at < 5 || get<uint32_t>(b,at) != 5 || b[at+4] > 1)
        return false;
    const auto start = at;
    at += 5;
    if (b[at-1]) {
        const auto text = at+8;
        if (!read_string(b,at,256)) return false;
        item.name.assign(reinterpret_cast<const char*>(b.data()+text),at-text);
        if (!read_string(b,at,1024,true) || b.size()-at < 18) return false;
        at += 18;
    }
    item.bytes.assign(b.begin()+start,b.begin()+at);
    return true;
}

// Locate the versioned, variable-width equipment block by parsing all five
// slots, then the class and the v19 trailer. Refuse ambiguous/unknown layouts
// instead of searching for a class name and patching an arbitrary match.
bool read_tail(const Bytes& b, size_t at, Layout& out) {
    const auto begin = at;
    Outfit slots;
    for (auto& slot : slots) if (!read_item(b,at,slot)) return false;
    const size_t end = at;
    if (!read_string(b, at, 96) || b.size()-at < 115) return false;
    const auto level = get<uint32_t>(b, at);
    const auto birthday = get<int64_t>(b, at+12);
    if (level > 10000 || birthday < -1000000 || birthday > 1000000 ||
        get<int64_t>(b, at+20) != -1) return false;
    out.equipment = begin;
    out.slots = std::move(slots);
    out.after_equipment = end;
    out.birthday = at+12;
    out.info.job.assign(reinterpret_cast<const char*>(b.data()+end+8), at-end-8);
    out.info.level = level;
    out.info.birthday = birthday;
    return true;
}

bool parse_raw(const Bytes& b, Layout& out) {
    if (b.size() < 512 || b.size() > kRecordLimit || get<uint32_t>(b, 0) != 19) return false;
    const auto n = get<uint64_t>(b, 12);
    if (!n || n > 128 || n*2+44 > b.size()) return false;
    out.info.identity = get<uint64_t>(b, 4);
    if (!out.info.identity) return false;
    wchar_t name[128]{};
    std::memcpy(name, b.data()+20, size_t(n)*2);
    for (size_t i=0; i<n; ++i) if (name[i] < 32) return false;
    char utf8[512];
    int len = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, name, int(n),
                                  utf8, sizeof(utf8), nullptr, nullptr);
    if (!len) return false;
    out.info.name.assign(utf8, len);
    out.info.flags = get<uint64_t>(b, 20+size_t(n)*2+16);
    for (size_t i=20+size_t(n)*2+24; i+148 <= b.size(); ++i) {
        if (b[i] != 5) continue;
        const bool already_found = out.equipment != 0;
        if (read_tail(b, i, out) && already_found) return false;
    }
    return out.equipment != 0;
}

bool parse(const Bytes& record, Bytes& b, Layout& out) {
    return unpack(record,b) && parse_raw(b,out);
}

} // namespace

std::vector<std::string> launch_bonus_names(const Bytes& record) {
    Layout layout;
    Bytes raw;
    if (!parse(record,raw,layout)) return {};
    // Four length-prefixed names and their u32 ranks immediately precede
    // equipment in v19. A passive name elsewhere in CatData proves nothing.
    // Unknown or ambiguous formats grant no exceptions to stock matching.
    const auto end=layout.equipment;
    constexpr size_t span=4*(8+256+4);
    bool parsed=false;
    std::vector<std::string> result;
    for (size_t start=end>span?end-span:0; start+4*(8+1+4)<=end; ++start) {
        size_t at=start;
        int slots=0;
        std::vector<std::string> names;
        for (;slots<4;++slots) {
            const size_t pos=at+8;
            if (!read_string(raw,at,256) || at+4>end) break;
            const auto rank=get<uint32_t>(raw,at);
            if (rank!=1 && rank!=2) break;
            const std::string passive(reinterpret_cast<const char*>(raw.data()+pos),at-pos);
            at+=4;
            // bonus_items in the installed Fighter and Hunter definitions.
            if (passive=="Smash") names.insert(names.end(),3,"Stick");
            else if (passive=="WeaponMaster" && rank==1) names.emplace_back("Pipe");
            else if (passive=="Host") names.emplace_back(rank==1?"SpiderEgg":"SpiderWebber");
            else if (passive=="Survivalist") {
                if (rank==1) {
                    names.insert(names.end(),6,"FoodMedium");
                    names.emplace_back("WaterBottle_Full");
                } else names.insert(names.end(),4,"FoodBig");
            }
        }
        if (slots!=4 || at!=end) continue;
        if (parsed) return {};
        parsed=true;
        result.swap(names);
    }
    return result;
}

bool preview_record(const Bytes& raw,Bytes& record) {
    Layout parsed{};
    record.clear();
    return raw.size()>=512 && raw.size()<=kRecordLimit && parse_raw(raw,parsed) && pack(raw,record);
}
bool preview_raw(const Bytes& record,uint64_t expected,Bytes& raw) {
    raw.clear();
    Layout parsed{};
    Bytes decoded;
    if (!expected || !parse(record,decoded,parsed) || parsed.info.identity!=expected) return false;
    raw.swap(decoded);
    return true;
}

// Launch only. v5 native grants have the creation tag and no assigned
// sort position. This marker alone never exempts an item from a debit.
// A changed inventory sort position doesn't change the item. All other
// fields, including charge count, affix and condition, must match.
bool Item::same_departure_copy(const Item& other) const {
    return name==other.name && bytes.size()>=18 && bytes.size()==other.bytes.size() &&
           std::equal(bytes.begin(),bytes.end()-6,other.bytes.begin()) &&
           std::equal(bytes.end()-2,bytes.end(),other.bytes.end()-2);
}

bool Item::fresh_grant() const {
    const size_t n=bytes.size();
    return !empty() && n>=18 && !quest() && bytes.back()==0 &&
        get<uint32_t>(bytes,n-14)==0 && get<uint32_t>(bytes,n-10)==6 &&
        get<uint32_t>(bytes,n-6)==9999999;
}

std::string Item::stock_name() const {
    // Explicit native charge-state transitions in data/items/*.gon. Never
    // strip arbitrary suffixes: similarly named equipment can be unrelated.
    if (name=="WaterBottle_Half" || name=="WaterBottle_Empty") return "WaterBottle_Full";
    if (name=="EstusFlask_Half" || name=="EstusFlask_Empty") return "EstusFlask_Full";
    if (name=="MoneyBag_Small" || name=="MoneyBag_Medium" || name=="MoneyBag_Large")
        return "MoneyBag_Huge";
    if (name=="NuclearKnife_Glowing") return "NuclearKnife";
    if (name=="BlackShard_Glowing") return "BlackShard";
    if (name=="JarOfNothing") return "JarOfChaos";
    return name;
}

WornHint Item::hint() const {
    if (empty() || bytes.size() < 18) return {};
    // The final six bytes include native sort position and condition, both
    // liable to change when an item enters storage.
    const auto family = stock_name();
    return {savefile_hash(family.data(),uint32_t(family.size())),
            savefile_hash(bytes.data(),uint32_t(bytes.size()-6))};
}

bool worn_hints(const Bytes& raw, uint64_t identity, WornHint* five) {
    Layout l;
    if (!five || !parse_raw(raw,l) || l.info.identity != identity) return false;
    for (size_t i=0; i<l.slots.size(); ++i) five[i] = l.slots[i].hint();
    return true;
}

bool read_items(const Bytes& bucket, Items& items) {
    items.clear();
    if (bucket.size() < 4 || bucket.size() > kMaxSaveBytes) return false;
    const auto count = get<uint32_t>(bucket,0);
    if (count > kMaxLoot || count > (bucket.size()-4)/5) return false;
    size_t at = 4;
    Items parsed(count);
    for (auto& item : parsed)
        if (!read_item(bucket,at,item) || item.empty()) return false;
    if (at != bucket.size()) return false;
    items = std::move(parsed);
    return true;
}

bool append_items(Bytes& bucket, const Items& items) {
    Items old;
    if (!read_items(bucket,old) || items.size() > kMaxLoot-old.size()) return false;
    Bytes next = bucket;
    for (const auto& item : items) {
        if (item.empty() || item.bytes.size() > kMaxSaveBytes-next.size()) return false;
        next.insert(next.end(),item.bytes.begin(),item.bytes.end());
    }
    const auto count = uint32_t(old.size()+items.size());
    std::memcpy(next.data(),&count,4);
    if (!read_items(next,old)) return false;
    bucket = std::move(next);
    return true;
}

bool describe(const Bytes& record, Details& info, Outfit* outfit) {
    Bytes b;
    Layout layout;
    if (!parse(record, b, layout)) return false;
    info = layout.info;
    if (outfit) *outfit = std::move(layout.slots);
    return true;
}

bool cat_profile(const Bytes& record, CatProfile& out) {
    Bytes raw;
    Layout layout;
    if (!parse(record,raw,layout)) return false;

    // The existing tail parser independently locates the first equipped
    // slot. The optional details must end exactly there, even if a length
    // field or the layout of an earlier section changes.
    Reader r(raw.data(),uint32_t(layout.equipment));
    r.pos=20+2*uint32_t(get<uint64_t>(raw,12)); // already checked UTF-16 name
    auto skip=[&](uint64_t bytes) {
        if (!r.ok || bytes>r.len-r.pos) return false;
        r.pos+=uint32_t(bytes);
        return true;
    };
    auto skip_text=[&] {return skip(r.u64v());};
    if (!skip_text() || !skip(16) || !skip_text() || // nameplate, sex/flags, tag
        !skip(4+8*8+3*4) ||                         // traits and palette
        !skip(14*5*4+2*4) || !skip_text() || !skip(8)) return false; // parts and voice

    CatProfile p;
    for (auto* row:{&p.base,&p.growth,&p.injury}) for (auto& value:*row) {
        value=r.i32v();
        if (!r.ok || value < -10000 || value > 10000) return false;
    }
    if (!skip_text()) return false; // last injury
    p.hp=r.i32v();
    const auto dead=r.u8v();
    if (dead>1 || !skip(1+4)) return false;
    if (dead) p.hp=0;
    if (p.hp<0 || p.hp>0x3fffffff) return false;
    const auto modifiers=r.u32v();
    if (!r.ok || modifiers>256) return false;
    for (uint32_t i=0;i<modifiers;++i)
        if (!skip_text() || !skip(4)) return false;

    auto key=[&](std::string& name) {
        const auto length=r.u64v();
        const auto begin=r.pos;
        if (length>256 || !skip(length)) return false;
        for (auto i=begin;i<r.pos;++i)
            if (raw[i]<32 || raw[i]>=127) return false;
        name.assign(reinterpret_cast<const char*>(raw.data()+begin),size_t(length));
        if (name=="None" || name=="none") name.clear();
        return true;
    };
    for (auto& name:p.basic) if (!key(name)) return false;
    for (auto& name:p.active) if (!key(name)) return false;
    for (auto& name:p.inherited) if (!key(name)) return false;
    auto ranked=[&](auto& names,auto& ranks) {
        for (size_t i=0;i<names.size();++i) {
            if (!key(names[i])) return false;
            const auto rank=r.i32v();
            if (!r.ok || rank<0 || rank>2) return false;
            if (!names[i].empty()) ranks[i]=rank;
        }
        return true;
    };
    if (!ranked(p.passive,p.passive_rank) || !ranked(p.mutation,p.mutation_rank) ||
        r.pos!=r.len) return false;
    out=std::move(p);
    return true;
}

bool travel_cat(const Bytes& record, int64_t from_day, int64_t to_day, Bytes& result) {
    Bytes b;
    Layout l;
    if (from_day < 0 || from_day > 1000000 || to_day < 0 || to_day > 1000000 ||
        !parse(record, b, l) || !l.info.eligible(from_day)) return false;
    // Preserve age when the two houses are on different calendar days.
    if (from_day == to_day) { result = record; return true; }
    const int64_t birthday = l.info.birthday + to_day - from_day;
    std::memcpy(b.data()+l.birthday, &birthday, 8);
    return pack(b, result);
}

bool return_cat(const Bytes& original, const Bytes& survivor, const Outfit& outfit, Bytes& result) {
    Bytes before, after;
    Layout a, b;
    if (!parse(original, before, a) || !parse(survivor, after, b) ||
        a.info.identity != b.info.identity || b.info.missing()) return false;
    // Keep the native post-run stats, class, abilities, injuries and retirement.
    // Only use slots reconciled against the common departure inventory.
    std::memcpy(after.data()+b.birthday, &a.info.birthday, 8);
    after.erase(after.begin()+b.equipment, after.begin()+b.after_equipment);
    size_t at = b.equipment;
    for (const auto& item : outfit) {
        after.insert(after.begin()+at,item.bytes.begin(),item.bytes.end());
        at += item.bytes.size();
    }
    if (!pack(after, result)) return false;
    Details verified;
    Outfit check;
    if (!describe(result, verified, &check)) return false;
    for (size_t i=0; i<check.size(); ++i)
        if (check[i].bytes != outfit[i].bytes) return false;
    return verified.identity == a.info.identity &&
           verified.birthday == a.info.birthday && verified.level == b.info.level;
}

} // namespace mgmp::expedition
