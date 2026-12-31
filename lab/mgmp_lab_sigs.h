#pragma once
// Optional diagnostics on Steam 25143593. The generated production table
// remains independent. Verify these unique windows with tools/verify_sigs.py.
#include "mgmp_sigscan.h"
#include "mgmp_resolve.h"
namespace mgmp::inspect::signatures {
inline constexpr SigTargetDesc target_sites[]={
    {0x00039440, "Ability tile list",
     "40 53 48 83 EC 30 48 8B 41 10 48 8B DA 4C 8B 40 60 48 8B 01 4D 8B 40 48 FF 50 78 48 8B C3 48 83 C4 30 5B C3"},
    {0x0003A110, "Ability direction list",
     "48 89 5C 24 18 48 89 6C 24 20 48 89 54 24 10 56 57 41 54 41 56 41 57 48 83 EC 40 0F 29 74 24 30 49 8B D8 48 8B FA 4C 8B F1 33 C0 89 44 24 20 48 89 02 48 89 42 08"},
    // Each call window ends at the nop immediately following the native
    // virtual call. Only the decision loop is evidence, never AI or drawing.
    {0x007794E7, "PlayerBrain tiles",
     "8B 81 D0 00 00 00 85 C0 0F 85 ? ? ? ? 48 8B 01 48 8D 55 B8 FF 90 80 00 00 00 90"},
    {0x007798F8, "PlayerBrain directions",
     "49 89 8E 58 03 00 00 49 8B 8E D8 03 00 00 48 8B 01 4D 8B 40 60 4D 8B 40 48 48 8D 55 18 FF 90 98 00 00 00 90"},
    {0x00779B82, "PlayerBrain secondary directions",
     "49 89 8E 58 03 00 00 49 8B 8E D8 03 00 00 48 8B 01 4D 8B 40 60 4D 8B 40 48 48 8D 54 24 50 FF 90 98 00 00 00 90"}
};
// Control only. The four call windows include both the direct call and
// consumption of the native result. Relative displacements are pinned too.
inline constexpr SigTargetDesc control_sites[]={
    {0x00778DA0, "PlayerBrain input update",
     "48 8B C4 55 53 56 57 41 54 41 55 41 56 41 57 48 8D A8 F8 FD FF FF 48 81 EC C8 02 00 00 0F 29 70 A8 0F 29 78 98 44 0F 29 40 88 4C 8B F1 45 33 E4 44 0F B6 B9 D1 03 00 00"},
    {0x008ABC50, "Battle cursor tile",
     "4C 89 44 24 18 53 57 41 56 41 57 48 81 EC 88 00 00 00 4D 8B F0 48 8B FA 48 8B D9 E8 00 54 90 FF"},
    {0x00059E50, "Battle confirm edge",
     "48 83 EC 28 E8 97 BC 92 00 84 C0 74 10 E8 2E BC 92 00 84 C0 75 07 B0 01 48 83 C4 28 C3 32 C0 48 83 C4 28 C3"},
    {0x00779585, "PlayerBrain tile cursor",
     "4C 8D 44 24 70 48 8D 55 18 49 8B CD E8 BA 26 13 00 48 8B 38 48 89 7D D8 48 89 7C 24 48 49 8B 8E D8 03 00 00"},
    {0x00779882, "PlayerBrain direction cursor",
     "4C 8D 44 24 50 48 8D 95 18 02 00 00 49 8B CD E8 BA 23 13 00 48 8B 38 48 89 7D D8 48 89 7D A0 48 89 7C 24 48"},
    {0x00779AB6, "PlayerBrain secondary cursor",
     "4C 8D 44 24 70 48 8D 95 18 02 00 00 49 8B CD E8 86 21 13 00 48 8B 38 48 89 7D D8 48 89 BD 18 02 00 00 48 89 7C 24 48"},
    {0x00779E92, "PlayerBrain confirm poll",
     "4C 8B 9D 80 00 00 00 49 8D 8B 08 03 00 00 E8 AB FF 8D FF 84 C0 0F 84 A6 00 00 00 84 DB 74 47"}
};
#ifdef MGMP_LOCAL_MENU_PROBE
// c3a41e only. Same native results and caller boundaries. Keep the six
// changed relative-call windows exact, including their displacements.
inline constexpr SigTargetDesc legacy_targets[]={
    {0x393F0, target_sites[0].name, target_sites[0].pattern},
    {0x3A0C0, target_sites[1].name, target_sites[1].pattern},
    {0x7765F7,target_sites[2].name, target_sites[2].pattern},
    {0x776A08,target_sites[3].name, target_sites[3].pattern},
    {0x776C92,target_sites[4].name, target_sites[4].pattern}
};
inline constexpr SigTargetDesc legacy_control[]={
    {0x775EB0,control_sites[0].name,control_sites[0].pattern},
    {0x8A8010,control_sites[1].name,
     "4C 89 44 24 18 53 57 41 56 41 57 48 81 EC 88 00 00 00 4D 8B F0 48 8B FA 48 8B D9 E8 20 86 90 FF"},
    {0x59E00,control_sites[2].name,
     "48 83 EC 28 E8 B7 38 92 00 84 C0 74 10 E8 4E 38 92 00 84 C0 75 07 B0 01 48 83 C4 28 C3 32 C0 48 83 C4 28 C3"},
    {0x776695,control_sites[3].name,
     "4C 8D 44 24 70 48 8D 55 18 49 8B CD E8 6A 19 13 00 48 8B 38 48 89 7D D8 48 89 7C 24 48 49 8B 8E D8 03 00 00"},
    {0x776992,control_sites[4].name,
     "4C 8D 44 24 50 48 8D 95 18 02 00 00 49 8B CD E8 6A 16 13 00 48 8B 38 48 89 7D D8 48 89 7D A0 48 89 7C 24 48"},
    {0x776BC6,control_sites[5].name,
     "4C 8D 44 24 70 48 8D 95 18 02 00 00 49 8B CD E8 36 14 13 00 48 8B 38 48 89 7D D8 48 89 BD 18 02 00 00 48 89 7C 24 48"},
    {0x776FA2,control_sites[6].name,
     "4C 8B 9D 80 00 00 00 49 8D 8B 08 03 00 00 E8 4B 2E 8E FF 84 C0 0F 84 A6 00 00 00 84 DB 74 47"}
};
#endif

#if defined(MGMP_LOCAL_HOME_PROBE) && defined(MGMP_LIVE_CONTROL)
inline constexpr auto& targets=legacy_targets;
inline constexpr auto& controls=legacy_control;
inline bool supported(uintptr_t base) {
    return !resolve_is_pinned_build() && addr_of(T_ApplyAction)==base+0x8E1190 &&
           addr_of(T_CombatMenuUpdate)==base+0x2B12F0 && addr_of(T_FrameBegin)==base+0x9A9D80;
}
#else
inline constexpr auto& targets=target_sites;
inline constexpr auto& controls=control_sites;
inline bool supported(uintptr_t) {return resolve_is_pinned_build();}
#endif
} // namespace mgmp::inspect::signatures
