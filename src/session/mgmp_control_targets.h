#pragma once
#include "mgmp_inspect_targets.h"

namespace mgmp::control {
#ifdef MGMP_OBSERVER_FIXTURE
inline bool target_adapter_ready() noexcept {return true;}
#else
void install_target_adapter(uintptr_t base) noexcept;
bool target_adapter_ready() noexcept;
#endif
// Called only during the native input update, or by the synthetic test brain.
bool targeting() noexcept;
uint64_t target_cursor(const void* brain,uint32_t mode,inspect::TargetPoint& cursor) noexcept;
bool target_edge(const void* brain,uint64_t id,bool pressed) noexcept;
} // namespace mgmp::control
