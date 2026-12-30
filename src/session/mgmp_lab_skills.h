#pragma once
// The existing 32-byte paired call and 96-byte pipe message have one
// actor word for battle commands. Select uses 8 bits for the actor and
// 1..67 for the skill. No button ids, aim coordinates or addresses.
#include "../determinism/mgmp_ability.h"
#include <string_view>

namespace mgmp::lab {
inline constexpr const char* skill_names[]={"","move","attack","bonus","spell"};
inline constexpr unsigned actor_of(uint64_t v) {return unsigned(v&255);}
inline constexpr bool valid_selection(uint64_t v) {
    return actor_of(v)<254 && (v>>8)>=SLOT_MOVE && (v>>8)<=SLOT_SPELL+63;
}
inline constexpr AbilitySlot skill_of(uint64_t v) {
    if (!valid_selection(v)) return {};
    const auto n=uint8_t(v>>8);
    if (n<SLOT_SPELL) return {n,0};
    return {SLOT_SPELL,uint8_t(n-SLOT_SPELL)};
}
inline uint32_t selection(uint64_t actor,std::string_view name,uint64_t index) {
    if (actor>=254 || index>63) return 0;
    for (unsigned i=SLOT_MOVE;i<=SLOT_SPELL;++i)
        if (name==skill_names[i] && (i==SLOT_SPELL || !index))
            return uint32_t(actor|((i+index)<<8));
    return 0;
}
inline constexpr bool same_slot(AbilitySlot a,AbilitySlot b) {
    return a.kind==b.kind && a.index==b.index;
}
} // namespace mgmp::lab
