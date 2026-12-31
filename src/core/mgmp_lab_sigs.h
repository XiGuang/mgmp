#pragma once
// Optional diagnostics on Steam 25143593. The generated production table
// remains independent. Verify these unique windows with tools/verify_sigs.py.
#include "mgmp_sigscan.h"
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
} // namespace mgmp::inspect::signatures
