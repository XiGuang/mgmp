#pragma once
#include "mgmp_control_wire.h"
#include <array>

namespace mgmp::control {
// Only native departures commanded in the current lab can authorize prep.
// Remember keys and original jobs, never a live component or a callback.
struct PrepParty {
    std::array<uint64_t,2> ids{};
    std::array<uint32_t,2> original{};
    uint64_t run=0,roster=0;
    bool valid() const {return ids[0] && ids[1] && ids[0]!=ids[1];}
};
struct PrepPlan {
    bool classes=false;
    int32_t index=0;
    uint64_t focus=0;
    std::array<uint32_t,2> jobs{};
    bool operator==(const PrepPlan& p) const {
        return classes==p.classes && index==p.index && focus==p.focus && jobs==p.jobs;
    }
};
// Only used during the Button::update callback that owns the native button.
struct PrepTarget {const void* button=nullptr;bool press=false;};
PrepParty capture_party(uint64_t a,uint64_t b,uint64_t run,uint64_t roster) noexcept;
const char* plan_prep(const PrepParty&,Op,const Arguments&,PrepPlan&,PrepTarget&);
bool observed_prep(const PrepParty&,Op,const Arguments&,const PrepPlan&);
} // namespace mgmp::control
