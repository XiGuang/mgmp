#pragma once
#include <cstdint>

namespace mgmp::inspect {
struct TargetPoint {
    int32_t x=0,y=0;
    bool operator==(const TargetPoint& b) const noexcept {return x==b.x && y==b.y;}
};
static_assert(sizeof(TargetPoint)==8);
constexpr unsigned target_limit=256;
struct TargetList {
    bool observed=false;
    uint32_t mode=0,count=0;
    TargetPoint origin{},points[target_limit]{};
};
// MS x64 native array returned by value. Ownership stays with PlayerBrain.
struct NativeTargets {
    uint32_t capacity,count;
    const TargetPoint* data;
};
static_assert(sizeof(NativeTargets)==16);
void install_target_observer(uintptr_t base) noexcept;
void battle_targets(const void* ability,const NativeTargets* values,uint32_t mode,
                    TargetPoint from={}) noexcept;
} // namespace mgmp::inspect
