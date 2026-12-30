#pragma once
#include "mgmp_control_wire.h"
#include "mgmp_inspect_bar.h"
#include "mgmp_inspect_battle.h"

namespace mgmp::control {
struct EndPlan {
    inspect::Control owner=inspect::Control::Unknown;
    uint32_t sent=0;
};
bool combat_session(uint64_t run);
bool map_page(uint64_t run);
bool combat_page(uint64_t run);
const char* plan_end(const Arguments&,EndPlan&,const inspect::EndButton* button=nullptr) noexcept;
enum class EndResult { Waiting, Observed, Changed };
EndResult observe_end(const Arguments&,const EndPlan&) noexcept;
} // namespace mgmp::control
