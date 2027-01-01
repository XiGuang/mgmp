// Opt-in, lab-only command channel, independent of the outbound observer.
// FrameBegin never waits for I/O. Native UI actions are claimed once in their
// own updated callback, with the original button and save redirect guards.
#include "mgmp_control.h"
#ifdef MGMP_LOCAL_HOME_PROBE
#include "mgmp_local_event.h"
#include "mgmp_local_resume.h"
#endif
#ifdef MGMP_LAB_PAIR
#include "mgmp_pair.h"
#include "mgmp_pair_link.h"
#endif
#include "mgmp_control_wire.h"
#include "mgmp_control_box.h"
#include "mgmp_control_prep.h"
#include "mgmp_control_battle.h"
#include "mgmp_control_targets.h"
#include "mgmp_inspect_prep.h"
#include "mgmp_inspect_map.h"
#include "mgmp_inspect_level.h"
#include "mgmp_lab_pipe.h"
#include "mgmp_addresses.h"
#include "mgmp_config.h"
#include "mgmp_inspect.h"
#include "mgmp_mem.h"
#include "mgmp_hooks.h"
#include "mgmp_house.h"
#include "mgmp_leave.h"
#include "mgmp_resolve.h"
#include "mgmp_session.h"
#include "mgmp_continuity.h"
#include "mgmp_lockstep.h"
#include "mgmp_savefile.h"
#include "mgmp_net.h"
#include "mgmp_steam.h"
#include <atomic>
#include <cstdio>
#include <cstring>
#include <string_view>

namespace mgmp::control {
namespace {
bool enabled() noexcept {
    const auto& c=config();
    return c.test_copy && c.live_inspect && c.live_control && c.control_key[0] && c.test_root[0] &&
        c.net_native_box && c.net_own_cats && c.net_loopback_only && c.net_control_auto &&
        c.net_follow && c.net_join_barrier && c.net_desync_halt && c.ui &&
        c.net_port>=1024 && !strcmp(c.net_addr,"127.0.0.1");
}

enum class Page { Other, Menu, Picker, Home, Prep, Prompt };
Page page() {
    if (savefile_switching() || continuity::blocks_input() || continuity::block_gameplay() ||
        lockstep_halted()) return Page::Other;
#ifdef MGMP_LAB_PAIR
    if (steam::active() && !pair::room_matches()) return Page::Other;
#else
    if (steam::active()) return Page::Other;
#endif
    Page p=Page::Other;
    for (const auto& s:inspect::scenes()) {
        if (!s.controllable) continue;
        const auto& n=s.name;
        if (n=="Inventory" || n=="Map" || n=="Battle" || n=="Shop" || n=="WorldEvent" || n=="Event" ||
            n=="NPCOffice") return Page::Other;
        Page found=n=="YesNoPrompt"?Page::Prompt:n=="MainMenu"?Page::Menu:n=="SaveSelectionScreen"?Page::Picker:
                   n=="House"?Page::Home:(n=="ClassChooser" || n=="StorageItems" ||
                   n=="ActSelection")?Page::Prep:Page::Other;
        if (found==Page::Other) continue;
        if (p!=Page::Other) return Page::Other;
        p=found;
    }
    return p;
}

bool solo() {
    return enabled() && !net_active() && !session_own_cats() && session_wants_own_cats() &&
           !session_request_pending() && !savefile_solo_issue();
}
bool redirect_ready() {
    return hooks_is_live(T_SaveSlotClick) && hooks_is_live(T_SaveSelUpdate) &&
           hooks_is_live(T_MewDirectorInit);
}
struct Departure {
    uint64_t a=0,b=0,run=0,roster=0;
    bool operator==(const Departure& d) const {
        return a==d.a && b==d.b && run==d.run && roster==d.roster;
    }
};
bool departure(Op op,Departure& out,bool prompt=false) {
    uint64_t keys[4]{};
    size_t n=0;
    if (!hooks_is_live(T_GoOnAdventure) || !hooks_is_live(T_ButtonUpdate) ||
        (!prompt && !house_box_home()) || !inspect_solo_box(keys,n) || n!=2 ||
        !keys[0] || !keys[1] || keys[0]==keys[1]) return false;
    out={keys[0],keys[1]};
    if (op==Op::Prepare) return solo() && (prompt || savefile_local_ready()) && inspect_solo_home();
    if (op!=Op::Ready || !session_native_box() || !session_ready() || net_peer_count()!=2 ||
        expedition::trip().stage()!=expedition::Stage::Local) return false;
    const auto& box=expedition::box();
    out.run=expedition::trip().id();
    out.roster=box.fingerprint();
    return out.run && out.roster && !box.local().ready && !box.together() &&
           box.local().cats[0].key==keys[0] && box.local().cats[1].key==keys[1];
}
PrepParty prepared;
bool storage_confirmed=false;
bool owns_prep() {
    if (!prepared.valid() || !hooks_is_live(T_ButtonUpdate)) return false;
    const auto& trip=expedition::trip();
    if (!prepared.run) return trip.stage()==expedition::Stage::Off && solo() &&
        savefile_local_selected() && inspect_solo_home();
    const auto& box=expedition::box();
    return session_ready() && session_native_box() && net_peer_count()==2 &&
        trip.stage()==expedition::Stage::Prep && trip.id()==prepared.run &&
        expedition::route_view().phase==expedition::RoutePhase::Agreed &&
        !expedition::private_map_pending() && !box.packed(false) && box.together() &&
        box.fingerprint()==prepared.roster && box.local().cats[0].key==prepared.ids[0] &&
        box.local().cats[1].key==prepared.ids[1];
}
uint64_t action_run() {
#ifdef MGMP_LOCAL_HOME_PROBE
    if (resumed_battle()) return expedition::trip().id();
#endif
    return prepared.run;
}
bool permitted(Op op) {
#ifdef MGMP_LAB_PAIR
    if (!pair::writes_allowed()) return false;
#endif
    if (!enabled() || !redirect_ready() || session_request_pending()) return false;
#ifdef MGMP_LOCAL_HOME_PROBE
    if (op==Op::Disconnect) return net_active() && session_native_box() &&
        expedition::trip().stage()==expedition::Stage::Picking && page()==Page::Menu;
    if (op==Op::Host || op==Op::Join || op==Op::ResumeBattle)
        return solo() && !savefile_local_selected() && page()==Page::Menu;
    if (!local_pair()) return false;
    if (settlement_op(op)) return bound_resume();
    if (resumed_battle()) {
        if (op==Op::LevelSelect) return level_page(action_run());
        if (battle_op(op)) return !solo_battle_op(op) && combat_page(action_run());
    }
    if (op==Op::MapSelect && bound_resume()) return map_page(expedition::trip().id());
    if (event_op(op)) return prepared.valid() && event_page(prepared.run,shop_op(op));
    if (op==Op::Suspend) {
        const auto v=continuity::view();
        if (!prepared.valid() || !prepared.run || !combat_session(prepared.run) ||
            !v.generation || v.target.node.node_count || v.review || v.retry || v.approved ||
            leave_scene_attached("Battle") || !savefile_stable_map()) return false;
        return v.guest ? v.panel==continuity::Panel::Vote && !v.mine && v.seconds :
            v.panel==continuity::Panel::None && continuity::can_suspend() && map_page(prepared.run);
    }
    if (box_op(op) || op==Op::Ready) {
        const auto& trip=expedition::trip();
        const auto& box=expedition::box();
        const auto* mirror=inspect_solo_home();
        if (trip.stage()!=expedition::Stage::Local || !mirror || *mirror!=trip.baseline() ||
            box.local().ready || (box_op(op) && box.remote().ready)) return false;
    } else if (!route_op(op) && !prep_op(op) && op!=Op::MapSelect && op!=Op::LevelSelect &&
               !(battle_op(op) && !solo_battle_op(op))) return false;
#endif
    if (op==Op::Play || op==Op::LoadLab)
        return solo() && !savefile_local_selected() && page()==(op==Op::Play?Page::Menu:Page::Picker);
    if (op==Op::MapSelect) return prepared.valid() && map_page(prepared.run);
    if (op==Op::LevelSelect) return prepared.valid() && level_page(prepared.run);
    if (battle_op(op)) return prepared.valid() && bool(prepared.run)!=solo_battle_op(op) &&
        combat_page(prepared.run);
    if (op==Op::Launch && (!storage_confirmed || !hooks_is_live(T_StartAdventureCb))) return false;
    if (prep_op(op)) return page()==Page::Prep && !leave_scene_attached("YesNoPrompt") && owns_prep();
    if (page()!=Page::Home) return false;
#ifdef MGMP_LAB_PAIR
    if (steam_op(op)) {
        const auto& p=pair::link();
        if (!p.ready() || p.hosting()!=(op!=Op::SteamJoin)) return false;
        if (op==Op::SteamApprove)
            return pair::room_matches() && net_role()==NetRole::Host && !steam::peer_id() && !session_ready();
        uint64_t keys[4]{};
        size_t n=0;
        return solo() && !steam::active() && savefile_local_ready() && inspect_solo_home() &&
            inspect_solo_box(keys,n) && n==2 && keys[0] && keys[1] && keys[0]!=keys[1];
    }
#endif
    if (route_op(op)) return session_native_box() && session_ready() && net_peer_count()==2 &&
        expedition::trip().stage()==expedition::Stage::Prep && house_box_home() &&
        !leave_scene_attached("YesNoPrompt");
    if (depart_op(op)) return !leave_scene_attached("YesNoPrompt");
    if (box_op(op)) {
#ifndef MGMP_LOCAL_HOME_PROBE
        if (!solo()) return false;
#endif
        return savefile_local_ready() && inspect_solo_home() &&
               hooks_is_live(T_HouseCatClickUpd) && hooks_is_live(T_ButchBoxPlace) &&
               hooks_is_live(T_HouseRoomRemove);
    }
    if (op==Op::Disconnect)
        return net_active() && session_own_cats() && !session_ready() && net_role()==NetRole::Host &&
               net_peer_count()<=1;
    return (op==Op::Host || op==Op::Join) && solo() && savefile_local_ready() && inspect_solo_home();
}

struct Result {
    uint64_t id=0,deadline=0;
    Op op{};
    Arguments args{};
    uint64_t other=0;
    Departure departure{};
    PrepParty party{};
    PrepPlan plan{};
    BattlePlan battle{};
    inspect::MapChoice map{};
    unsigned starts=0;
    bool dispatched=false,confirmed=false;
    const char* status=nullptr;
    const char* reason=nullptr;
    void finish(const char* value,const char* why) noexcept {status=value;reason=why;}
};
Result latest;
#ifdef MGMP_LOCAL_HOME_PROBE
uint64_t suspend_run=0;
#endif
// This process never reuses a player poll ID. A click whose result was
// lost or timed out must not be submitted again under a new RPC number.
uint32_t spent_request=0;
// A successful preview can grant one separate confirmation. Bind it to
// every original input field. No unacknowledged click grants a follow-up.
Arguments preview_grant{};
bool spent(Op op,const Arguments& a) {
    if (!confirm_op(op)) return a.act<=spent_request;
    auto selected=a;
    selected.cat=lab::selected(a.cat);
    return a.act!=spent_request || !(selected==preview_grant);
}
inspect::level::Choice upgrade(const Arguments& a) noexcept {
    return {a.run,a.cat,a.round,a.act,a.level};
}
// A lost callback or rebuilt page must not allow a second choice, even
// when its request serial changes. Only a real native receipt advances it.
inspect::level::Choice spent_level;
bool level_spent(const Arguments& a) {
    return spent_level.battle==a.run && spent_level.sequence>=a.round;
}
inspect::MapChoice spent_map;
bool consumed(const inspect::MapChoice& m) {
    return spent_map.fingerprint==m.fingerprint && spent_map.at==m.at && spent_map.entry==m.entry;
}
std::atomic<Op> armed{};
std::atomic<bool> pending_prompt{};
SRWLOCK mutex=SRWLOCK_INIT;
struct Lock {
    Lock() { AcquireSRWLockExclusive(&mutex); }
    ~Lock() { ReleaseSRWLockExclusive(&mutex); }
};

void finish(const char* status,const char* reason) noexcept {
    Lock lock;
    if (!latest.id || latest.status) return;
    armed.store(Op{});
    pending_prompt.store(false);
    if (select_op(latest.op) && latest.dispatched && !std::strcmp(status,"success"))
        preview_grant=latest.args;
    latest.finish(status,reason);
}

// No remembered native object and no native call under the command lock.
bool claim(Op op,uint64_t id=0,uint64_t other=0,const inspect::Aim* aim=nullptr) noexcept {
    if (armed.load()!=op) return false;
    bool valid=false;
    Departure d;
    try { valid=permitted(op) && (!depart_op(op) || departure(op,d)); } catch (...) {}
    Lock lock;
    if (armed.load()!=op || latest.status || latest.dispatched || (id && latest.id!=id)) return false;
    armed.store(Op{});
    if (GetTickCount64()>=latest.deadline) latest.finish("timeout","deadline");
    else if (!valid || (depart_op(op) && !(d==latest.departure)))
        latest.finish("refused","scene_or_profile_changed");
    else if (op==Op::LevelSelect && level_spent(latest.args)) latest.finish("refused","level_choice_spent");
    else if (op==Op::MapSelect && consumed(latest.map)) latest.finish("refused","map_choice_spent");
    else if (battle_op(op) && spent(op,latest.args))
        latest.finish("refused","battle_input_spent");
    else {
        if (battle_op(op)) {
            spent_request=latest.args.act;
            preview_grant={};
            if (aim) latest.battle.aim=*aim;
        }
        if (op==Op::LevelSelect) spent_level=upgrade(latest.args);
        if (op==Op::MapSelect) spent_map=latest.map;
        latest.dispatched=true;
        latest.other=other;
    }
    return latest.dispatched;
}

void confirm_prompt(void* button,void(*click)(void*,bool)) {
    Result r;
    {Lock lock;r=latest;}
    if (r.status || !r.dispatched || r.confirmed || page()!=Page::Prompt) return;
#ifdef MGMP_LOCAL_HOME_PROBE
    if (r.op==Op::MapSelect && r.map.type==4) {
        if (!local_pair() || !bound_resume() || net_role()!=NetRole::Host || !combat_session(expedition::trip().id()))
            return finish("failed","roster_or_session_changed");
        if (auto why=home_prompt(button,r.map)) return finish("failed",why);
    } else
#endif
    {
        Departure current;
        if (!depart_op(r.op) || !enabled() || !redirect_ready() || session_request_pending() ||
            !departure(r.op,current,true) || !(current==r.departure))
            return finish("failed","roster_or_session_changed");
        if (auto why=departure_prompt(button,current.a,current.b)) return finish("failed",why);
    }
    {
        Lock lock;
        if (latest.id!=r.id || latest.status || !pending_prompt.exchange(false)) return;
        if (GetTickCount64()>=r.deadline) return latest.finish("timeout","deadline");
        latest.confirmed=true;
    }
    click(button,false);
}

const char* route_refusal(Op op,const Arguments& a) {
    using expedition::RoutePhase;
    const auto v=expedition::route_view();
    if (a.run!=v.run || v.run!=expedition::trip().id() || v.round!=a.round) return "stale_route";
    if (v.guest!=(op==Op::Accept) || v.guest!=(net_role()==NetRole::Client))
        return "wrong_role";
    if ((v.phase!=RoutePhase::Editing && v.phase!=RoutePhase::Proposed) ||
        (v.local_mask==1 && v.peer_mask==1)) return "route_not_editable";
    if (!(v.local_mask&v.peer_mask&(1u<<(a.act-1))) ||
        (a.level && (v.local_mask==1 || v.peer_mask==1))) return "route_unavailable";
    const bool same=v.act==a.act && v.difficulty==a.level;
    if (op==Op::Accept && (!same || v.phase!=RoutePhase::Proposed)) return "stale_route";
    if (op==Op::Propose && same && v.phase==RoutePhase::Proposed) return "already_proposed";
    return nullptr;
}
void start(Op op,const Arguments& args) {
    Departure d;
    if (!permitted(op) || (depart_op(op) && !departure(op,d))) return finish("refused","precondition");
#ifdef MGMP_LOCAL_HOME_PROBE
    if (settlement_op(op) && !settlement_ready(op,args)) return finish("refused","stale_review");
    if (op==Op::MapSelect && (bound_resume()!=(args.act==4))) return finish("refused","wrong_route");
    if (op==Op::Suspend && args.run!=prepared.run) return finish("refused","stale_run");
    if (op==Op::Suspend && !local_pause_partner(config().net_port,expedition::trip().guest(),false))
        return finish("refused","pause_peer_unavailable");
    if (event_op(op)) {
        EventClick unused;
        if (auto why=event_button(op,args,nullptr,unused)) return finish("refused",why);
    }
    if (op==Op::MapSelect && ((args.act==9 && !local_events()) ||
        ((args.act==12 || args.act==13) && (!local_events() || !hooks_is_live(T_ShopUpdate))) ||
        (args.act==12 && !hooks_is_live(T_ShopExit))))
        return finish("refused","event_unavailable");
#endif
#ifdef MGMP_LAB_PAIR
    std::string code;
    uint64_t attempt=0;
    if (op==Op::SteamJoin) {
        const auto& p=pair::link();
        if (p.room().host!=p.peer() || (code=steam::room::encode(p.room())).empty())
            return finish("refused","room_unavailable_for_pair");
    }
    if (op==Op::SteamApprove && !(attempt=pair::applicant()))
        return finish("refused","paired_request_missing");
#endif
    if (route_op(op)) if (auto why=route_refusal(op,args)) return finish("refused",why);
    PrepParty party;
    PrepPlan plan;
    BattlePlan battle;
    inspect::MapChoice map;
    if (op==Op::LevelSelect) {
        if (auto why=inspect::level::available(upgrade(args))) return finish("refused",why);
    }
    if (op==Op::MapSelect) {
        map={args.run,0,uint32_t(args.round),uint32_t(args.cat),args.act};
        if (!inspect::map_choice(map)) return finish("refused","map_choice_unavailable");
    }
    if (battle_op(op)) {
        if (confirm_op(op) && !target_adapter_ready()) return finish("refused","target_adapter_unavailable");
        if (auto why=plan_input(args,battle,nullptr,confirm_op(op))) return finish("refused",why);
    }
    if (depart_op(op)) {
        prepared={};
        storage_confirmed=false;
        party=capture_party(d.a,d.b,d.run,d.roster);
    }
    if (prep_op(op)) {
        PrepTarget unused;
        if (auto why=plan_prep(prepared,op,args,plan,unused)) return finish("refused",why);
    }
    {
        Lock lock;
        if (GetTickCount64()>=latest.deadline) return latest.finish("timeout","deadline");
        if (battle_op(op) && spent(op,args)) return latest.finish("refused","battle_input_spent");
        if (op==Op::LevelSelect && level_spent(args)) return latest.finish("refused","level_choice_spent");
        if (op==Op::MapSelect && consumed(map)) return latest.finish("refused","map_choice_spent");
        if (op==Op::Play || op==Op::LoadLab || box_op(op) || depart_op(op) || prep_op(op) ||
#ifdef MGMP_LOCAL_HOME_PROBE
            event_op(op) ||
#endif
            battle_op(op) || op==Op::MapSelect || op==Op::LevelSelect) {
            latest.map=map;
            latest.battle=battle;
            latest.departure=d;
            latest.party=party;
            latest.plan=plan;
            if (op==Op::Launch) latest.starts=inspect::start_progress().count;
            armed.store(op);
            return;
        }
        latest.dispatched=true;
    }
#ifdef MGMP_LAB_PAIR
    if (op==Op::SteamHost) session_request_room(nullptr);
    if (op==Op::SteamJoin) session_request_room(code.c_str());
    if (op==Op::SteamApprove) session_room_decide(pair::link().peer(),attempt,true);
#endif
#ifdef MGMP_LOCAL_HOME_PROBE
    if (op==Op::ResumeBattle) {
        if (!select_resume(false,true) && !select_resume(true,true)) return finish("refused","invalid_resume");
        return finish("success","battle_slot_presented");
    }
    if ((op==Op::Host || op==Op::Join) && !select_resume(op==Op::Join))
        return finish("refused","invalid_resume");
    if (settlement_op(op)) settle(op,args);
#else
    if (op==Op::Host) session_request_host(config().net_port);
    if (op==Op::Join) session_request_join("127.0.0.1",config().net_port);
#endif
    if (op==Op::Disconnect) session_request_disconnect();
#ifdef MGMP_LOCAL_HOME_PROBE
    if (op==Op::Suspend) continuity::request(expedition::trip().guest()?
        continuity::Action::Yes:continuity::Action::Suspend);
#endif
    if (route_op(op)) expedition::request_route(uint8_t(args.act),uint8_t(args.level));
}

// The banner can contain remote strings, names and identity hashes. Only
// expose a fixed classification after an actual Join attempt has ended.
const char* join_failure() {
    std::string_view status=session_status();
    for (std::string_view prefix:{"peer refused: ","refused: "}) {
        if (status.substr(0,prefix.size())!=prefix) continue;
        status.remove_prefix(prefix.size());
        if (status.find("different Mewgenics build (")==0) return "build_incompatible";
        if (status.find("different resources.gpak (")==0) return "resources_incompatible";
        return "handshake_refused";
    }
    return "connection_unavailable";
}

void advance() {
    Result r;
    {Lock lock;r=latest;}
    if (!r.id || r.status) return;
    if (GetTickCount64()>=r.deadline) return finish("timeout","deadline");
#ifdef MGMP_LAB_PAIR
    if (!pair::writes_allowed()) return finish("failed","safety_gate");
#endif
    if (!enabled() || lockstep_halted() || savefile_solo_issue())
        return finish("failed","safety_gate");
    if (!r.dispatched) {
#ifdef MGMP_LOCAL_HOME_PROBE
        if (event_op(r.op)) {
            EventClick unused;
            if (auto why=event_button(r.op,r.args,nullptr,unused)) return finish("refused",why);
        }
#endif
        if ((prep_op(r.op) || battle_op(r.op) || r.op==Op::MapSelect || r.op==Op::LevelSelect) && !permitted(r.op))
            return finish("refused","scene_or_profile_changed");
        if (r.op==Op::LevelSelect) {
            if (auto why=inspect::level::available(upgrade(r.args))) return finish("refused",why);
        }
        if (r.op==Op::MapSelect) {
            auto current=r.map;
            if (!inspect::map_choice(current) || current.entry!=r.map.entry || current.press!=r.map.press)
                return finish("refused","map_choice_changed");
        }
        if (battle_op(r.op)) {
            BattlePlan now;
            if (auto why=plan_input(r.args,now,nullptr,confirm_op(r.op))) return finish("refused",why);
            if (!end_op(r.op) && !r.battle.matches(now)) return finish("refused","stale_battle_input");
        }
        return;
    }
    switch (r.op) {
#ifdef MGMP_LOCAL_HOME_PROBE
        case Op::Pick:
        case Op::Approve:
        case Op::Apply:
        case Op::Reopen:
            if (!local_pair()) return finish("failed","roster_or_session_changed");
            if (settled(r.op,r.args)) finish("success",r.op==Op::Apply?"private_save_verified":
                r.op==Op::Reopen?"home_requested":"review_observed");
            break;
        case Op::EventFinish:
        case Op::TreasureOpen:
        case Op::ShopExit:
            if (!combat_session(prepared.run)) return finish("failed","roster_or_session_changed");
            if (!leave_scene_attached(shop_op(r.op)?"Shop":"Event") && leave_scene_attached("Map"))
                finish("success",r.op==Op::TreasureOpen?"treasure_returned":r.op==Op::ShopExit?"shop_returned":"event_closed");
            break;
        case Op::Suspend: {
            const auto v=continuity::view();
            if (expedition::trip().id()!=r.args.run || v.retry || v.review)
                return finish("failed","suspend_changed");
            if (v.guest ? continuity::leaving() : v.panel==continuity::Panel::Vote && v.mine && v.approved) {
                suspend_run=r.args.run;
                finish("success",v.guest?"suspend_committed":"suspend_proposed");
            }
            break;
        }
#endif
        case Op::LevelSelect:
            if (!combat_session(action_run()) || !inspect::level::confirmed(upgrade(r.args)))
                return finish("failed","level_choice_changed");
            return finish("success","level_choice_observed");
        case Op::MapSelect: {
#ifdef MGMP_LOCAL_HOME_PROBE
            if (r.map.type==4) {
                if (!local_pair() || !bound_resume()) return finish("failed","roster_or_session_changed");
            } else
#endif
            if (!combat_session(prepared.run)) return finish("failed","roster_or_session_changed");
            const auto result=inspect::map_result(r.map);
            if (result==inspect::MapResult::Entered) finish("success","node_entry_observed");
            else if (result==inspect::MapResult::Changed) finish("failed","map_entry_changed");
            break;
        }
        case Op::SelectSkill:
        case Op::SoloSelectSkill: {
            if (!combat_page(action_run())) return finish("failed","scene_or_profile_changed");
            const auto result=observe_selection(r.args,r.battle,r.other);
            if (result==BattleResult::Observed) finish("success","skill_preview_observed");
            else if (result==BattleResult::Changed) finish("failed","skill_preview_changed");
            break;
        }
        case Op::SoloConfirmTarget:
        case Op::ConfirmTarget:
        case Op::SoloEndTurn:
        case Op::EndTurn: {
            if (!combat_session(action_run()))
                return finish("failed","roster_or_session_changed");
            const auto verdict=observe_action(r.args,r.battle,confirm_op(r.op));
            if (verdict==BattleResult::Observed)
                finish("success",confirm_op(r.op)?"ability_applied":"end_turn_observed");
            else if (verdict==BattleResult::Changed) finish("failed","battle_receipt_changed");
            break;
        }
        case Op::Propose:
        case Op::Accept: {
            using expedition::RoutePhase;
            const auto v=expedition::route_view();
            const auto& a=r.args;
            const auto round=a.round+(r.op==Op::Propose?1:0);
            if (!session_ready() || !session_native_box() || v.run!=a.run ||
                v.guest!=(r.op==Op::Accept) || v.phase==RoutePhase::Off)
                finish("failed","roster_or_session_changed");
            else if (v.round!=round || v.act!=a.act || v.difficulty!=a.level ||
                     v.phase==RoutePhase::Editing || v.phase==RoutePhase::Waiting)
                finish("failed","route_changed");
            else if (r.op==Op::Propose) finish("success","proposal_observed");
            else if (v.phase==RoutePhase::Agreed) finish("success","route_agreed");
            break;
        }
        case Op::Launch: {
            if (prepared.run && (!session_ready() || expedition::trip().id()!=prepared.run ||
                expedition::trip().stage()==expedition::Stage::Aborted))
                return finish("failed","roster_or_session_changed");
            const auto edge=inspect::start_progress();
            if (edge.count!=r.starts) {
                if (edge.count!=r.starts+1) return finish("failed","multiple_starts");
                if (edge.returned) finish("success","native_start_returned");
                break;
            }
            if (page()==Page::Prompt) return finish("failed","unexpected_prompt");
            if (page()==Page::Prep && owns_prep())
                for (const auto& s:inspect::scenes()) if (s.controllable && s.name=="ActSelection")
                    return finish("success","chapter_page_observed");
            break;
        }
        case Op::PrepFocus:
        case Op::ClassSelect:
        case Op::ClassConfirm:
            if (prepared.run && (!session_ready() || expedition::trip().id()!=prepared.run ||
                expedition::trip().stage()==expedition::Stage::Aborted))
                finish("failed","roster_or_session_changed");
            else if (page()==Page::Prompt) finish("failed","unexpected_prompt");
            else if (permitted(r.op) && observed_prep(prepared,r.op,r.args,r.plan)) {
                if (r.op==Op::ClassConfirm) storage_confirmed=true;
                finish("success",r.op==Op::ClassSelect?"class_observed":
                       r.op==Op::PrepFocus?"focus_observed":"storage_observed");
            }
            break;
        case Op::Prepare:
            if (!solo()) finish("failed","scene_or_profile_changed");
            else if (page()==Page::Prep) {prepared=r.party;finish("success","prep_observed");}
            break;
        case Op::Ready:
            if (!session_ready() || !session_native_box() ||
                expedition::trip().id()!=r.departure.run ||
                expedition::box().fingerprint()!=r.departure.roster)
                finish("failed","roster_or_session_changed");
            else if (expedition::box().local().ready) {prepared=r.party;finish("success","ready_observed");}
            break;
        case Op::BoxAdd:
        case Op::BoxRemove:
            if (!permitted(r.op)) finish("failed","scene_or_profile_changed");
            else if (observed_placement(r.op,r.args.cat,r.other))
                finish("success",r.op==Op::BoxAdd?"box_add_observed":"box_remove_observed");
            else finish("failed","box_mismatch");
            break;
        case Op::Play:
            if (page()==Page::Picker) finish("success","picker_observed");
            break;
        case Op::LoadLab:
            if (page()==Page::Home && savefile_local_selected() && inspect_solo_home())
                finish("success","lab_home_observed");
            break;
        case Op::SteamHost:
        case Op::SteamJoin:
        case Op::SteamApprove:
#ifdef MGMP_LAB_PAIR
            if (session_request_pending()) break;
            if (!pair::room_matches() || !net_active())
                finish("failed","room_open_failed");
            else if (r.op==Op::SteamHost && net_role()==NetRole::Host && steam::room_seconds_left())
                finish("success","room_created");
            else if (r.op==Op::SteamJoin && net_role()==NetRole::Client && steam::room_request_delivered())
                finish("success","request_delivered");
            else if (r.op==Op::SteamApprove) {
                if (steam::peer_id()!=pair::link().peer()) finish("failed","paired_handshake_failed");
                else if (session_ready() && net_role()==NetRole::Host && net_peer_count()==2)
                    finish("success","paired_connected");
            }
#else
            finish("refused","precondition");
#endif
            break;
        case Op::Host:
        case Op::Join:
#ifdef MGMP_LOCAL_HOME_PROBE
            if (connect_resume(r.op==Op::Join)) break;
#endif
            if (session_request_pending()) break;
            if (!net_active()) finish("failed",r.op==Op::Join?join_failure():"connection_unavailable");
            else if (r.op==Op::Host && net_role()==NetRole::Host)
                finish("success","loopback_listener");
            else if (r.op==Op::Join && net_role()==NetRole::Client && session_ready())
                finish("success","connected");
            break;
        case Op::Disconnect:
            if (!session_request_pending() && !net_active()) finish("success","disconnected");
            break;
    }
}

struct Server {
    HANDLE pipe=INVALID_HANDLE_VALUE;
    uint64_t since=0,retry=0;
    bool serving=false,written=false,replayed=false;
    ~Server() {if (pipe!=INVALID_HANDLE_VALUE) CloseHandle(pipe);}
    void close() noexcept {
        if (serving) {
            Lock lock;
            if (!latest.dispatched && !latest.status) {
                armed.store(Op{});
                latest.finish("refused","reader_left");
            } else if (!latest.status && pending_prompt.exchange(false)) {
                latest.finish("failed","reader_left");
            }
        }
        if (pipe!=INVALID_HANDLE_VALUE) DisconnectNamedPipe(pipe);
        serving=written=replayed=false;
        since=0;
    }
    void reply(const Result& r) {
        char data[max_reply]{},proof[128]{};
        if (confirm_op(r.op) && r.dispatched && !strcmp(r.status,"success")) {
            // observe_action already compared these exact values against the
            // actual native receipt. Preserve the original controller's facing
            // for cross-machine checks, even on an immediate return to Map.
            const auto& a=r.battle.aim;
            const int size=std::snprintf(proof,sizeof(proof),
                R"(,"target":[%d,%d],"direction":[%d,%d])",a.target.x,a.target.y,a.direction.x,a.direction.y);
            if (size<=0 || size>=int(sizeof(proof))) return close();
        }
        int n=std::snprintf(data,sizeof(data),
            R"({"id":%llu,"ok":%s,"result":"%s","reason":"%s","dispatched":%s,"replayed":%s,"confirmation_dispatched":%s%s})",
            static_cast<unsigned long long>(r.id),!strcmp(r.status,"success")?"true":"false",
            r.status,r.reason,r.dispatched?"true":"false",replayed?"true":"false",r.confirmed?"true":"false",proof);
        DWORD sent=0;
        if (n<=0 || n>=int(sizeof(data)) || !WriteFile(pipe,data,DWORD(n),&sent,nullptr) || sent!=DWORD(n))
            return close();
        written=true;
        since=GetTickCount64();
    }
    void accept(const Request& q) {
        Result r{q.id,q.deadline,q.op,q.args};
        const auto now=GetTickCount64();
#ifdef MGMP_LAB_PAIR
        ULONG caller=0;
        if (config().pair_station && (!GetNamedPipeClientProcessId(pipe,&caller) || !pair::authorized(caller,q))) {
            r.finish("refused","invalid_request");
            return reply(r);
        }
#endif
        if (q.schema!=version || q.pid!=GetCurrentProcessId() || !q.id || !allowed(q.op,q.args) || q.reserved ||
            memcmp(q.key,config().control_key,sizeof(q.key))) r.finish("refused","invalid_request");
        else if (q.deadline<=now || q.deadline-now>max_wait_ms) r.finish("timeout","deadline");
        else {
            Lock lock;
            if (q.id==latest.id && q.op==latest.op && q.args==latest.args) replayed=true;
            else if (q.id<=latest.id) r.finish("refused","stale_or_conflicting_id");
            else if (latest.id && !latest.status) r.finish("refused","busy");
            else latest=r;
        }
        if (r.status) return reply(r);
        serving=true;
        if (!replayed) start(q.op,q.args);
    }
    void poll() {
        advance();
        const auto now=GetTickCount64();
        if (now<retry) return;
        if (pipe==INVALID_HANDLE_VALUE) {
            pipe=lab::local_pipe(endpoint(GetCurrentProcessId()),max_reply,sizeof(Request));
            if (pipe==INVALID_HANDLE_VALUE) {retry=now+5000;return;}
        }
        if (!since) {
            if (ConnectNamedPipe(pipe,nullptr)) return;
            const auto e=GetLastError();
            if (e==ERROR_PIPE_LISTENING) return;
            if (e!=ERROR_PIPE_CONNECTED) return close();
            since=now;
        }
        DWORD bytes=0;
        if (!PeekNamedPipe(pipe,nullptr,0,nullptr,&bytes,nullptr)) return close();
        if (written) {
            if (now-since>=1500) close();
            return;
        }
        if (!serving) {
            if (!bytes) {if (now-since>=1000) close();return;}
            Request q{};
            DWORD n=0;
            if (bytes!=sizeof(q) || !ReadFile(pipe,&q,sizeof(q),&n,nullptr) || n!=sizeof(q)) return close();
            accept(q);
            SecureZeroMemory(q.key,sizeof(q.key));
        }
        if (serving && !written) {
            Result r;
            {Lock lock;r=latest;}
            if (r.status) reply(r);
        }
    }
};
} // namespace

#ifdef MGMP_LOCAL_HOME_PROBE
bool owns_pause() noexcept {return suspend_run!=0;}
bool local_pair() noexcept {
    const auto& t=expedition::trip();
    return enabled() && redirect_ready() && !steam::active() && !session_request_pending() &&
        session_ready() && session_native_box() && net_peer_count()==2 && t.id() && t.slot()==0 &&
        t.stage()!=expedition::Stage::Aborted && !lockstep_halted() && !savefile_solo_issue() &&
        net_role()==(t.guest()?NetRole::Client:NetRole::Host);
}
#endif

void tick() noexcept {
    if (!enabled()) return;
#ifdef MGMP_LAB_PAIR
    pair::tick();
#endif
    static Server server;
    try {
        server.poll();
#ifdef MGMP_LOCAL_HOME_PROBE
        if (suspend_run) {
            const auto v=continuity::view();
            if (!local_pair() || expedition::trip().id()!=suspend_run ||
                (!continuity::leaving() && (v.panel!=continuity::Panel::Vote || v.retry || !v.approved)))
                suspend_run=0;
            else if (v.waiting_menu) {
                suspend_run=0;
                local_pause_partner(config().net_port,expedition::trip().guest(),true);
            }
        }
#endif
    }
    catch (...) {
        finish("failed","control_error");
        server.close();
    }
}

bool targeting() noexcept {return confirm_op(armed.load());}

namespace {
bool target_plan(const void* brain,const Result& r,BattlePlan& now,bool edge) {
    if (!permitted(r.op)) {finish("refused","scene_or_profile_changed");return false;}
#ifdef MGMP_LAB_PAIR
    if (config().pair_station && !pair::link().allows(r.id,rpc::Kind::ConfirmTarget,GetTickCount64())) {
        finish("refused","safety_gate");return false;
    }
#endif
    if (auto why=plan_input(r.args,now,nullptr,true,brain,edge)) {finish("refused",why);return false;}
    if (!r.battle.matches(now)) {finish("refused","stale_battle_input");return false;}
    if (GetTickCount64()>=r.deadline) {finish("timeout","deadline");return false;}
    return true;
}
} // namespace

uint64_t target_cursor(const void* brain,uint32_t mode,inspect::TargetPoint& cursor) noexcept {
    if (!targeting() || !brain) return 0;
    try {
        Result r;
        {Lock lock;r=latest;}
        if (!confirm_op(r.op) || r.dispatched || r.status || lab::goal_of(r.args.cat).mode!=mode) return 0;
        BattlePlan now;
        if (!target_plan(brain,r,now,false)) return 0;
        cursor=now.aim.cursor;
        return r.id;
    } catch (...) {finish("failed","control_error");return 0;}
}

bool target_edge(const void* brain,uint64_t id,bool pressed) noexcept {
    if (!targeting() || !id || !brain) return false;
    try {
        Result r;
        {Lock lock;r=latest;}
        if (r.id!=id || !confirm_op(r.op) || r.dispatched || r.status) return false;
        // A physical press is always passed through by the input adapter.
        // It cannot acknowledge a command.
        if (pressed) {finish("failed","concurrent_input");return false;}
        BattlePlan now;
        if (!target_plan(brain,r,now,true)) return false;
        return claim(r.op,r.id,0,&now.aim);
    } catch (...) {finish("failed","control_error");return false;}
}

void level_updated(void* screen) noexcept {
#if defined(MGMP_LAB_PAIR) || defined(MGMP_LOCAL_HOME_PROBE)
    constexpr auto op=Op::LevelSelect;
    if (armed.load()!=op) return;
    try {
        Result r;
        {Lock lock;r=latest;}
        if (r.op!=op || r.status || r.dispatched) return;
        if (!permitted(op)) return finish("refused","scene_or_profile_changed");
        const auto target=inspect::level::resolve(screen,upgrade(r.args));
        if (!target.button) return finish("refused","level_choice_changed");
        const auto click=reinterpret_cast<void(*)(void*,bool)>(addr_of_call(C_ButtonClick));
        if (!click) return finish("refused","button_unavailable");
#ifdef MGMP_LAB_PAIR
        if (!pair::link().allows(r.id,rpc::Kind::LevelSelect,GetTickCount64()))
            return finish("refused","safety_gate");
#endif
        // This is the original owning player's button. The existing
        // LevelSelect hook still performs ownership and network replication.
        if (claim(op,r.id)) click(target.button,target.press);
    } catch (...) {finish("failed","control_error");}
#endif
}

void button_updated(void* button) {
    const auto op=armed.load();
#ifdef MGMP_LOCAL_HOME_PROBE
    if (button && event_op(op)) {
        Result r;
        {Lock lock;r=latest;}
        if (r.op!=op || r.status || r.dispatched) return;
        EventClick target;
        if (auto why=event_button(op,r.args,button,target)) return finish("refused",why);
        if (!target.screen) return;
        const auto click=reinterpret_cast<void(*)(void*,bool)>(addr_of_call(C_ButtonClick));
        if (!click) return finish("refused","button_unavailable");
        if (!claim(op,r.id)) return;
        if (!select_event(target,button,r.args.round,click)) finish("failed","missing_event_callback");
        else if (op==Op::EventSelect) finish("success","event_choice_observed");
        // Result, chest and shop exit clicks wait for native scene removal in tick().
        return;
    }
#endif
    if (button && op==Op::MapSelect) {
        Result r;
        {Lock lock;r=latest;}
        if (r.op!=op || r.status || r.dispatched) return;
        const auto result=inspect::map_button(r.map,button);
        if (result==inspect::MapMatch::Other) return;
        if (result!=inspect::MapMatch::Ready) return finish("refused","map_choice_changed");
        if (!permitted(op)) return finish("refused","scene_or_profile_changed");
#ifdef MGMP_LAB_PAIR
        if (config().pair_station && !pair::link().allows(r.id,rpc::Kind::MapSelect,GetTickCount64()))
            return finish("refused","safety_gate");
#endif
        const auto click=reinterpret_cast<void(*)(void*,bool)>(addr_of_call(C_ButtonClick));
        if (!click) return finish("refused","button_unavailable");
        if (claim(op,r.id)) {
            click(button,r.map.press);
#ifdef MGMP_LOCAL_HOME_PROBE
            if (r.map.type==4) pending_prompt.store(true);
#endif
        }
        return;
    }
    if (button && select_op(op)) {
        try {
            Result r;
            {Lock lock;r=latest;}
            if (r.op!=op || r.status || r.dispatched) return;
            bool press=false;
            const auto match=inspect::current_skill_button(button,lab::skill_of(r.args.cat),press);
            if (match==inspect::SkillMatch::Other) return;
            if (match!=inspect::SkillMatch::Ready) return finish("refused","skill_binding_changed");
            if (!permitted(op)) return finish("refused","scene_or_profile_changed");
            BattlePlan now;
            if (auto why=plan_input(r.args,now)) return finish("refused",why);
            if (!r.battle.matches(now)) return finish("refused","stale_battle_input");
#ifdef MGMP_LAB_PAIR
            if (config().pair_station && !pair::link().allows(r.id,rpc::Kind::SelectSkill,GetTickCount64()))
                return finish("refused","safety_gate");
#endif
            const auto click=reinterpret_cast<void(*)(void*,bool)>(addr_of_call(C_ButtonClick));
            if (!click) return finish("refused","button_unavailable");
            if (claim(op,r.id,now.poll)) click(button,press);
        } catch (...) {finish("failed","control_error");}
        return;
    }
    if (button && end_op(op)) {
        try {
            const auto current=inspect::inspect_end_button(button);
            if (!current.found) return;
            if (current.blocked) return finish("refused","end_button_unavailable");
            Result r;
            {Lock lock;r=latest;}
            if (r.op!=op || r.status || r.dispatched) return;
            BattlePlan now;
            if (!permitted(op)) return finish("refused","scene_or_profile_changed");
            if (auto why=plan_input(r.args,now,&current)) return finish("refused",why);
            if (r.battle.sent!=now.sent || r.battle.owner!=now.owner) return finish("refused","stale_battle_input");
#ifdef MGMP_LAB_PAIR
            if (config().pair_station && !pair::link().allows(r.id,rpc::Kind::EndTurn,GetTickCount64()))
                return finish("refused","safety_gate");
#endif
            const auto click=reinterpret_cast<void(*)(void*,bool)>(addr_of_call(C_ButtonClick));
            if (!click) return finish("refused","button_unavailable");
            if (claim(op,r.id)) click(button,current.press);
        } catch (...) {finish("failed","control_error");}
        return;
    }
    if (button && prep_op(op)) {
        try {
            if (!inspect::prep::candidate(button,op==Op::ClassSelect?"class_tag":
                    op==Op::PrepFocus?"selector_2":op==Op::Launch?"storage_1":"chooser_1")) return;
            Result r;
            {Lock lock;r=latest;}
            if (r.op!=op || r.status || r.dispatched) return;
            if (!permitted(op)) return finish("refused","scene_or_profile_changed");
            PrepTarget target;
            PrepPlan now;
            if (auto why=plan_prep(prepared,op,r.args,now,target)) return finish("refused",why);
            if (!(now==r.plan)) return finish("refused","prep_changed");
            if (target.button!=button) return;
            const auto click=reinterpret_cast<void(*)(void*,bool)>(addr_of_call(C_ButtonClick));
            if (!click) return finish("refused","button_unavailable");
            // Mirror the native press handler's call only for a press-bound
            // tag with no additional press callback. Button::Click itself
            // rechecks input ownership, scene, state, mode and cooldown.
            if (op==Op::Launch && inspect::start_progress().count!=r.starts)
                return finish("refused","prep_changed");
            if (claim(op,r.id)) {
                // An ambiguous result must not permit another departure click.
                if (op==Op::Launch) storage_confirmed=false;
                click(button,target.press);
            }
        } catch (...) {finish("failed","control_error");}
        return;
    }
    const bool prompt=pending_prompt.load();
    if (!button || (!prompt && op!=Op::Play && !depart_op(op))) return;
    const char* target=op==Op::Play?kBtnName_MainMenuPlay:"Depart_Sign";
    auto* b=static_cast<const uint8_t*>(button);
    char name[64]{};
    int state=0;
    if (!mem_read(b+kBtn_State,&state,sizeof(state)) || state==kBtnState_Disabled) return;
    if (prompt) {
        if (!prompt_yes_button(button)) return;
    } else if (!mem_read_std_string(b+kBtn_Name,name,sizeof(name)) || strcmp(name,target)) return;
    const auto click=reinterpret_cast<void(*)(void*,bool)>(addr_of_call(C_ButtonClick));
    if (!click) return finish("refused","button_unavailable");
    if (prompt) {
        try {confirm_prompt(button,click);}
        catch (...) {finish("failed","control_error");}
    } else if (claim(op)) {
        click(button,false);
        if (depart_op(op)) pending_prompt.store(true);
    }
}
void selector_updated(void* selector,Click click) {
    if (!selector || !click || armed.load()!=Op::LoadLab) return;
    if (claim(Op::LoadLab)) click(selector,0,0);
}
void house_click_updated(void* manager) {
    if (!manager || !box_op(armed.load())) return;
    Result r;
    {Lock lock;r=latest;}
    if (!box_op(r.op) || r.status || r.dispatched) return;
    try {
        if (!permitted(r.op)) return finish("refused","scene_or_profile_changed");
        Placement p;
        if (auto why=plan_placement(manager,r.op,r.args.cat,p)) return finish("refused",why);
        if (!claim(r.op,r.id,p.other)) return;
        if (auto why=perform_placement(p)) finish("failed",why);
    } catch (...) {finish("failed","control_error");}
}
} // namespace mgmp::control
