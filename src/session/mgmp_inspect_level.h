#pragma once
#include <cstdint>

// Only the game thread sees screen or option addresses. Retain copied values
// and process-local serials across frames, never an address or RNG stream.
namespace mgmp::inspect::level {
constexpr unsigned limit=8;
struct Selection {uint32_t request=0,index=0;};
void updated(const void* screen) noexcept;
Selection selecting(const void* screen,const void* option) noexcept;
void selected(Selection observed) noexcept;
} // namespace mgmp::inspect::level
