#pragma once
// A projection of a failed comparison, never an input to the verifier.
// Only the explicitly instrumented static library and its callers use it.
#include "mgmp_expedition_store.h"
#include <algorithm>

namespace mgmp::inspect::gear {
using namespace expedition;
enum class Cause : unsigned {None,Missing,Spent,Variant,Fields,Condition};
inline const char* name(Cause c) {
    switch (c) {
        case Cause::Missing:return "missing";
        case Cause::Spent:return "spent";
        case Cause::Variant:return "variant";
        case Cause::Fields:return "fields";
        case Cause::Condition:return "condition";
        default:return "none";
    }
}
enum Difference : unsigned {Variant=1,Prefix=2,Charges=4,Meta=8,Origin=16,Sort=32,Quest=64,Wear=128};
struct Fault {
    Cause cause=Cause::None;
    unsigned destination=0,slot=0,sources=0,remaining=0,differences=0,also=0;
    unsigned grants=0,used=0;
    bool fresh=false;
    // Only expose byte values for a unique candidate with no other
    // substantive differences. An inventory index is never recorded.
    unsigned wear_from=0,wear_to=0;
    bool transition=false,same_slot=false;
};
// The verifier and the observer run on FrameBegin. Do not retain a single
// item, name, inventory index or pointer after comparison.
inline thread_local Fault last{};

inline unsigned changes(const Item& a,const Item& b) {
    const auto& x=a.bytes;
    const auto& y=b.bytes;
    if (x.size()<18 || y.size()<18) return Prefix;
    unsigned bits=a.name!=b.name?Variant:0;
    if (!bits && (x.size()!=y.size() || !std::equal(x.begin(),x.end()-18,y.begin()))) bits|=Prefix;
    auto diff=[&](int at,int length) {
        return !std::equal(x.end()-at,x.end()-at+length,y.end()-at);
    };
    if (diff(18,4)) bits|=Charges;
    if (diff(14,4)) bits|=Meta;
    if (diff(10,4)) bits|=Origin;
    if (diff(6,4)) bits|=Sort;
    if (diff(2,1)) bits|=Quest;
    if (diff(1,1)) bits|=Wear;
    return bits;
}

inline void rejected(const Loadout& kit,const std::vector<Party::Carried>& entries,
                     const Party::Carried& target,const std::vector<Debit>& original,
                     const std::vector<Debit>& available) {
    Fault f;
    const auto& item=target.item;
    const auto family=item.stock_name();
    f.destination=target.cat<0?2u:unsigned(target.cat);
    if (target.cat<0) {
        for (auto& c:kit.cats)
            for (auto& bonus:launch_bonus_names(c.record)) if (bonus==item.name) ++f.grants;
        for (const auto& c:entries) {
            if (&c==&target) break;
            if (c.cat<0) {
                if (c.bonus && c.item.name==item.name) ++f.used;
                ++f.slot;
            }
        }
        f.fresh=item.fresh_grant();
    } else f.slot=unsigned(target.slot);
    // Distinguish a copy already assigned to an earlier slot from an
    // unrelated fallback of the same family. Do not use it for admission.
    f.cause=Cause::Missing;
    for (auto& d:original) if (!d.before.quest() && d.before.same_departure_copy(item)) {
        f.cause=Cause::Spent;
        f.sources|=1u<<d.bucket;
    }
    unsigned best=0;
    for (auto& d:available) {
        if (d.before.quest() || d.before.stock_name()!=family) continue;
        ++f.remaining;
        if (f.cause==Cause::Spent) continue;
        const auto mask=changes(d.before,item);
        unsigned quality=(mask&Variant)?1:(mask&~(Sort|Wear))?2:3;
        if (quality<best) continue;
        if (quality>best) {
            best=quality;
            f.cause=best==1?Cause::Variant:best==2?Cause::Fields:Cause::Condition;
            f.differences=mask;
            f.sources=f.also=0;
        }
        if (quality==3 && (mask&Wear) && f.remaining==1) {
            f.wear_from=d.before.bytes.back();
            f.wear_to=item.bytes.back();
            f.same_slot=target.cat>=0 && d.bucket==2+target.cat && d.index==size_t(target.slot);
            f.transition=true;
        }
        f.sources|=1u<<d.bucket;
        f.differences&=mask;
        f.also|=mask;
    }
    f.also&=~f.differences;
    if (f.remaining!=1) {
        f.transition=f.same_slot=false;
        f.wear_from=f.wear_to=0;
    }
    last=f;
}
} // namespace mgmp::inspect::gear
