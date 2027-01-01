// Only the native button can end a turn. This file verifies the live
// poll, current session and actual decision receipt. No actor is retained.
#include "mgmp_control_battle.h"
#include "mgmp_control.h"
#ifdef MGMP_LOCAL_HOME_PROBE
#include "mgmp_local_event.h"
#endif
#include "mgmp_addresses.h"
#include "mgmp_continuity.h"
#include "mgmp_hooks.h"
#include "mgmp_config.h"
#include "mgmp_tuning.h"
#include <cstring>
#include "mgmp_inspect.h"
#include "mgmp_leave.h"
#include "mgmp_lockstep.h"
#include "mgmp_net.h"
#include "mgmp_savefile.h"
#include "mgmp_session.h"
#include "mgmp_steam.h"
#ifdef MGMP_LAB_PAIR
#include "mgmp_pair.h"
#endif

namespace mgmp::control {
namespace {
inspect::Control self() noexcept {
    if (net_role()==NetRole::Host) return inspect::Control::Host;
    if (net_role()==NetRole::Client) return inspect::Control::Guest;
    return net_active()?inspect::Control::Unknown:inspect::Control::Solo;
}

// LAB-006: 25143593 keeps these layers input-enabled on a stationary
// map. Esc blocks the underlying page. Never infer that a page accepts
// input just from the presence of its overlay or of a native button.
bool adventure_page(const char* page) {
    bool found=false,pause=false,covered=false;
    const bool level=!std::strcmp(page,"LevelUp");
    for (const auto& s:inspect::scenes()) {
        if (s.name==page) {
            if (found || s.suspended || !s.controllable) return false;
            found=true;
            continue;
        }
        if (level && s.name=="Map") {
            if (covered || s.controllable) return false;
            covered=true;
            continue;
        }
        if (s.name=="PauseMenu") {
            if (pause) return false;
            pause=true;
            continue;
        }
        if (s.suspended) continue;
        if (s.name!="Shared" && s.name!="Base" && s.name!="Tutorial" &&
            s.name!="ToolTip" && s.name!="Transition" && s.name!="PostProcess" &&
            s.name!="DebugOverlay") return false;
    }
    // scenes() omits dying layers. Wait for sidebar teardown as well.
    return found && (!level || covered) && (pause || !leave_scene_attached("PauseMenu"));
}
} // namespace

bool combat_session(uint64_t run) {
    if (session_request_pending() || savefile_switching() || savefile_solo_issue()) return false;
    if (!run) {
        const auto start=inspect::start_progress();
        return !steam::active() && !net_active() && !session_own_cats() && session_wants_own_cats() &&
            expedition::trip().stage()==expedition::Stage::Off && inspect_solo_home() &&
            start.count==1 && start.returned;
    }
    return expedition::trip().id()==run && expedition::trip().stage()==expedition::Stage::Adventure &&
        session_ready() && session_native_box() && net_peer_count()==2 &&
        (self()==inspect::Control::Host || self()==inspect::Control::Guest) &&
        expedition::trip().guest()==(net_role()==NetRole::Client);
}

bool map_page(uint64_t run) {
    if (!combat_session(run) || continuity::blocks_input() || continuity::block_gameplay() ||
        !hooks_is_live(T_ButtonUpdate) || !hooks_is_live(T_MapUpdate) || !hooks_is_live(T_EnterNode) ||
        (run && (net_role()!=NetRole::Host || expedition::private_map_pending()))) return false;
#ifdef MGMP_LAB_PAIR
    if (!pair::writes_allowed() || (steam::active() && !pair::room_matches())) return false;
#else
    if (steam::active()) return false;
#endif
    return leave_map_inventory_safe() && adventure_page("Map");
}

static bool level_hooks() noexcept {
    return tune::kChoice && hooks_is_live(T_LevelUpdate) &&
           hooks_is_live(T_LevelSelect) && hooks_is_live(T_ButtonUpdate);
}

#ifdef MGMP_LOCAL_HOME_PROBE
bool local_levels() noexcept {return local_pair() && level_hooks();}
bool local_events() noexcept {
    return local_pair() && tune::kChoice && hooks_is_live(T_EventUpdate) &&
        hooks_is_live(T_EventChoice) && hooks_is_live(T_ButtonUpdate);
}
bool event_page(uint64_t run,bool treasure) {
    return run && local_events() && combat_session(run) &&
        (!treasure || hooks_is_live(T_ShopUpdate)) &&
        !continuity::blocks_input() && !continuity::block_gameplay() &&
        !leave_scene_attached("Battle") && adventure_page(treasure?"Shop":"Event");
}
#endif

bool level_page(uint64_t run) {
#ifdef MGMP_LAB_PAIR
    const bool allowed=config().pair_station && pair::writes_allowed() && pair::room_matches();
#elif defined(MGMP_LOCAL_HOME_PROBE)
    const bool allowed=local_pair();
#else
    constexpr bool allowed=false;
#endif
    return allowed && run && level_hooks() && combat_session(run) && !lockstep_halted() &&
           !continuity::blocks_input() && !continuity::block_gameplay() &&
           !leave_scene_attached("Battle") && adventure_page("LevelUp");
}

bool combat_page(uint64_t run) {
    if (!combat_session(run) || continuity::blocks_input() || continuity::block_gameplay() ||
        !hooks_is_live(T_PlayerOnRequestAction) || !hooks_is_live(T_ApplyAction) ||
        !hooks_is_live(T_ButtonUpdate) || !hooks_is_live(T_CombatMenuUpdate)) return false;
#ifdef MGMP_LAB_PAIR
    if (!pair::writes_allowed() || (steam::active() && !pair::room_matches())) return false;
#else
    if (steam::active()) return false;
#endif
    return adventure_page("Battle");
}

const char* plan_input(const Arguments& a,BattlePlan& plan,const inspect::EndButton* button,
                       bool confirm,const void* brain,bool edge) noexcept {
    const auto skill=lab::skill_of(lab::selected(a.cat));
    const auto input=inspect::battle_input(button,skill);
    if (!input.valid || !input.id || input.id!=a.run || input.turn!=a.round ||
        input.actor!=lab::actor_of(a.cat) || input.request!=a.act) return "stale_battle_input";
    if (input.link.active) {
        if (input.link.applied!=a.level || input.link.sent>=UINT32_MAX || input.link.sent>a.level)
            return "stale_battle_input";
    } else if (input.native_applies!=a.level) return "stale_battle_input";
    if (input.owner!=self()) return "wrong_battle_owner";
    plan={input.owner,input.link.sent,input.native_applies,input.poll_sequence,input.preview};
    if (skill.kind) {
        if (!input.can_select || !input.skill_ready) return "skill_unavailable";
        if (confirm) {
            const auto goal=lab::goal_of(a.cat);
            if (!lab::same_slot(input.preview,skill) ||
                !inspect::battle_aim(a.act,skill,goal.mode,{goal.x,goal.y},plan.aim,brain,edge))
                return "target_unavailable";
        } else if (lab::same_slot(input.preview,skill)) return "skill_already_selected";
    } else if (!input.button_ready) return "end_button_unavailable";
    return nullptr;
}

BattleResult observe_selection(const Arguments& a,const BattlePlan& plan,uint64_t clicked_poll) noexcept {
    const auto input=inspect::battle_input();
    if (!input.valid || input.id!=a.run || input.turn!=a.round || input.actor!=lab::actor_of(a.cat) ||
        input.request!=a.act || input.native_applies!=plan.native || input.owner!=self() ||
        input.owner!=plan.owner || input.link.sent!=plan.sent ||
        (input.link.active?input.link.applied!=a.level:input.native_applies!=a.level))
        return BattleResult::Changed;
    if (input.poll_sequence<=clicked_poll) return BattleResult::Waiting;
    if (!input.can_select) return BattleResult::Changed;
    if (lab::same_slot(input.preview,lab::skill_of(a.cat))) return BattleResult::Observed;
    return lab::same_slot(input.preview,plan.preview)?BattleResult::Waiting:BattleResult::Changed;
}

BattleResult observe_action(const Arguments& a,const BattlePlan& plan,bool confirm) noexcept {
    const auto input=inspect::battle_input();
    const bool matches=input.player_actor==lab::actor_of(a.cat) &&
        (confirm ? !input.player_ended && lab::same_slot(input.player_skill,lab::skill_of(lab::selected(a.cat))) &&
                    input.player_target==plan.aim.target && input.player_direction==plan.aim.direction :
                   input.player_ended);
    const auto& link=input.link;
    if (plan.owner==inspect::Control::Solo) {
        if (self()!=plan.owner || link.active || input.id!=a.run || input.native_applies<a.level)
            return BattleResult::Changed;
        if (input.native_applies==a.level) return BattleResult::Waiting;
        return input.player_sequence==a.level+1 && input.player_request==a.act &&
               input.player_owner==plan.owner && input.player_turn==a.round &&
               matches?BattleResult::Observed:BattleResult::Changed;
    }
    if (!link.active || link.id!=a.run || link.halted || link.diverged || link.desyncs ||
        self()!=plan.owner || link.sent<plan.sent || link.sent>plan.sent+1 ||
        link.applied<a.level || link.applied>a.level+1) return BattleResult::Changed;
    if (link.applied==a.level) return BattleResult::Waiting;
    // The original may already be polling another actor or running AI.
    // The last native application alone does not prove which player acted.
    if (input.id==a.run && input.player_sequence==a.level+1 && input.player_request==a.act &&
        input.player_turn==a.round && matches && input.player_owner==plan.owner &&
        link.sent==plan.sent+1 && !link.outstanding)
        return BattleResult::Observed;
    return BattleResult::Changed;
}
} // namespace mgmp::control
