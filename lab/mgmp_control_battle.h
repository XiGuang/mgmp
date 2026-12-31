#pragma once
#include "mgmp_control_wire.h"
#include "mgmp_inspect_bar.h"
#include "mgmp_inspect_battle.h"

namespace mgmp::control {
struct BattlePlan {
    inspect::Control owner=inspect::Control::Unknown;
    uint32_t sent=0;
    uint64_t native=0,poll=0;
    AbilitySlot preview{};
    inspect::Aim aim{};
    bool matches(const BattlePlan& next) const {
        return owner==next.owner && sent==next.sent && native==next.native &&
               lab::same_slot(preview,next.preview) && aim.origin==next.aim.origin;
    }
};
bool combat_session(uint64_t run);
bool map_page(uint64_t run);
bool level_page(uint64_t run);
bool combat_page(uint64_t run);
const char* plan_input(const Arguments&,BattlePlan&,const inspect::EndButton* button=nullptr,
                       bool confirm=false,const void* brain=nullptr,bool edge=false) noexcept;
enum class BattleResult { Waiting, Observed, Changed };
BattleResult observe_selection(const Arguments&,const BattlePlan&,uint64_t clicked_poll) noexcept;
BattleResult observe_action(const Arguments&,const BattlePlan&,bool confirm) noexcept;
} // namespace mgmp::control
