#pragma once
#include <cstdint>
#include "mgmp_lab_levels.h"

// Only the game thread sees screen or option addresses. Retain copied values
// and process-local serials across frames, never an address or RNG stream.
namespace mgmp::inspect::level {
constexpr unsigned limit=lab::max_level_options;
struct Selection {uint32_t request=0,index=0;};
void updated(const void* screen) noexcept;
Selection selecting(const void* screen,const void* option) noexcept;
void selected(Selection observed) noexcept;

struct Choice {
    uint64_t battle=0,index=0,sequence=0;
    uint32_t request=0,frame=0;
};
const char* available(const Choice& q) noexcept;
bool confirmed(const Choice& q) noexcept;
struct Binding {void* button=nullptr;bool press=false;};
// Valid only on the current LevelUpScreen::update stack.
Binding resolve(void* screen,const Choice& q);
} // namespace mgmp::inspect::level
