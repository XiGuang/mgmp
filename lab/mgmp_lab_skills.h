#pragma once
// The existing 32-byte paired call and 96-byte pipe message have one
// actor word for battle commands. Select uses 8 bits for the actor and
// 1..67 for the skill. Confirm also identifies one observed tile or
// direction. No button ids, screen coordinates or addresses.
#include "../src/determinism/mgmp_ability.h"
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
// The low 15 bits are the exact selection. A clear bit 15 reserves
// the high two bytes for a tile. A set bit 15 selects one of two
// direction modes with a 3x3 code (excluding the center).
struct Goal { unsigned mode=0; int x=0,y=0; };
inline constexpr uint32_t selected(uint64_t word) {return uint32_t(word&0x7fff);}
inline constexpr uint32_t confirmation(uint64_t slot,unsigned mode,int x,int y) {
    if (!valid_selection(slot)) return 0;
    if (!mode) {
        if (x<0 || x>255 || y<0 || y>255) return 0;
        return uint32_t(slot) | (uint32_t(x)<<16) | (uint32_t(y)<<24);
    }
    if (mode>2 || x< -1 || x>1 || y< -1 || y>1 || (!x && !y)) return 0;
    return uint32_t(slot) | 0x8000u | (uint32_t(x+1+(y+1)*3)<<16) | ((mode-1)<<20);
}
inline constexpr Goal goal_of(uint64_t word) {
    if (!(word&0x8000u)) return {0,int((word>>16)&255),int((word>>24)&255)};
    const int n=int((word>>16)&15);
    return {1+unsigned((word>>20)&1),n%3-1,n/3-1};
}
inline constexpr bool valid_confirmation(uint64_t word) {
    const auto point=goal_of(word);
    return word && confirmation(selected(word),point.mode,point.x,point.y)==word;
}
} // namespace mgmp::lab
