// Only the native button can end a turn. This file verifies the live
// poll, current session and actual decision receipt. No actor is retained.
#include "mgmp_control_battle.h"
#include "mgmp_addresses.h"
#include "mgmp_continuity.h"
#include "mgmp_hooks.h"
#include "mgmp_inspect.h"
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
    bool map=false;
    for (const auto& s:inspect::scenes()) {
        if (s.suspended) continue;
        if (s.name=="Map") {
            if (map || !s.controllable) return false;
            map=true;
        } else if (s.controllable || s.name=="PauseMenu" || s.name=="YesNoPrompt" ||
                   s.name=="Inventory" || s.name=="Cutscene" || s.name=="Tutorial") return false;
    }
    return map;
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
    bool battle=false;
    for (const auto& s:inspect::scenes()) {
        if (s.suspended) continue;
        if (s.name=="Battle") {
            if (!s.controllable || battle) return false;
            battle=true;
        } else if (s.controllable || s.name=="PauseMenu" || s.name=="YesNoPrompt" ||
                   s.name=="Cutscene" || s.name=="Tutorial") return false;
    }
    return battle;
}

const char* plan_end(const Arguments& a,EndPlan& plan,const inspect::EndButton* button) noexcept {
    const auto input=inspect::battle_input(button);
    if (!input.valid || !input.id || input.id!=a.run || input.turn!=a.round ||
        input.actor!=a.cat || input.request!=a.act) return "stale_battle_input";
    if (input.link.active) {
        if (input.link.applied!=a.level || input.link.sent>=UINT32_MAX || input.link.sent>a.level)
            return "stale_battle_input";
    } else if (input.native_applies!=a.level) return "stale_battle_input";
    if (input.owner!=self()) return "wrong_battle_owner";
    if (!input.button_ready) return "end_button_unavailable";
    plan={input.owner,input.link.sent};
    return nullptr;
}

EndResult observe_end(const Arguments& a,const EndPlan& plan) noexcept {
    const auto input=inspect::battle_input();
    const auto& link=input.link;
    if (plan.owner==inspect::Control::Solo) {
        if (self()!=plan.owner || link.active || input.id!=a.run || input.native_applies<a.level)
            return EndResult::Changed;
        if (input.native_applies==a.level) return EndResult::Waiting;
        return input.player_sequence==a.level+1 && input.player_request==a.act &&
               input.player_owner==plan.owner && input.player_turn==a.round &&
               input.player_actor==a.cat && input.player_ended?EndResult::Observed:EndResult::Changed;
    }
    if (!link.active || link.id!=a.run || link.halted || link.diverged || link.desyncs ||
        self()!=plan.owner || link.sent<plan.sent || link.sent>plan.sent+1 ||
        link.applied<a.level || link.applied>a.level+1) return EndResult::Changed;
    if (link.applied==a.level) return EndResult::Waiting;
    // The original may already be polling another actor or running AI.
    // The last native application alone does not prove which player acted.
    if (input.id==a.run && input.player_sequence==a.level+1 && input.player_request==a.act &&
        input.player_turn==a.round && input.player_actor==a.cat && input.player_owner==plan.owner &&
        input.player_ended && link.sent==plan.sent+1 && !link.outstanding)
        return EndResult::Observed;
    return EndResult::Changed;
}
} // namespace mgmp::control
