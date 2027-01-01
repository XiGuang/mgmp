#pragma once
// One local message type. No payload strings, filenames, addresses, script
// text, ports or button identifiers are accepted from the controlling process.
#include "mgmp_lab_jobs.h"
#include "mgmp_lab_levels.h"
#include "mgmp_lab_skills.h"
#include "mgmp_inspect_map.h"
#include <cstdint>
#include <string>

namespace mgmp::control {
enum class Op : uint32_t {
    Play=1, LoadLab, Host, Join, Disconnect, BoxAdd, BoxRemove, Prepare, Ready, Propose, Accept,
    SteamHost,SteamJoin,SteamApprove,PrepFocus,ClassSelect,ClassConfirm,Launch,EndTurn,SoloEndTurn,MapSelect,
    SelectSkill,SoloSelectSkill,ConfirmTarget,SoloConfirmTarget,LevelSelect,
#ifdef MGMP_LOCAL_HOME_PROBE
    Suspend,EventSelect,EventFinish,TreasureOpen,ShopExit,Pick,Approve,Apply,Reopen,ResumeBattle
#endif
};
struct Arguments {
    uint64_t cat=0,run=0,round=0;
    uint32_t act=0,level=0; // ClassSelect reuses act for the fixed job index.
    bool operator==(const Arguments& a) const {
        return cat==a.cat && run==a.run && round==a.round && act==a.act && level==a.level;
    }
};
inline bool end_op(Op op) {return op==Op::EndTurn || op==Op::SoloEndTurn;}
inline bool select_op(Op op) {return op==Op::SelectSkill || op==Op::SoloSelectSkill;}
inline bool confirm_op(Op op) {return op==Op::ConfirmTarget || op==Op::SoloConfirmTarget;}
inline bool battle_op(Op op) {return end_op(op) || select_op(op) || confirm_op(op);}
inline bool solo_battle_op(Op op) {return op==Op::SoloEndTurn || op==Op::SoloSelectSkill || op==Op::SoloConfirmTarget;}
inline bool box_op(Op op) { return op==Op::BoxAdd || op==Op::BoxRemove; }
inline bool depart_op(Op op) { return op==Op::Prepare || op==Op::Ready; }
inline bool route_op(Op op) { return op==Op::Propose || op==Op::Accept; }
inline bool steam_op(Op op) { return op==Op::SteamHost || op==Op::SteamJoin || op==Op::SteamApprove; }
inline bool prep_op(Op op) {return op==Op::PrepFocus || op==Op::ClassSelect || op==Op::ClassConfirm || op==Op::Launch;}
inline bool has_cat(Op op) {return box_op(op) || op==Op::PrepFocus || op==Op::ClassSelect;}
#ifdef MGMP_LOCAL_HOME_PROBE
inline bool settlement_op(Op op) {return op>=Op::Pick && op<=Op::Reopen;}
inline bool shop_op(Op op) {return op==Op::TreasureOpen || op==Op::ShopExit;}
inline bool event_op(Op op) {return op==Op::EventSelect || op==Op::EventFinish || shop_op(op);}
#endif
inline bool allowed(Op op,const Arguments& a) {
#ifdef MGMP_LOCAL_HOME_PROBE
    if (op==Op::ResumeBattle) return a==Arguments{};
    if (settlement_op(op)) return a.run && a.round<=4096 && !a.act && !a.level &&
        (op==Op::Pick?a.cat<4096:!a.cat);
    if (op==Op::Suspend) return a.run && !a.cat && !a.round && !a.act && !a.level;
    if (shop_op(op))
        return a.run && a.round && a.round<UINT32_MAX && a.act<512 && !a.cat && !a.level;
    // Bind to the ordered offer, entry sequence, node and exact option count.
    if (event_op(op))
        return a.run && a.round && a.round<UINT32_MAX && a.act<512 && a.cat<a.level && a.level<=64;
#endif
    // EndTurn: cat = actor slot (zero based), run = battle id, round = turn,
    // act = local poll request, level = cumulative applied action count.
    // SoloEndTurn binds run/level to ordinal/native_applies instead and
    // has no paired RPC mapping.
    // SelectSkill packs the requested ability with the actor in cat.
    if (battle_op(op)) return (end_op(op)?a.cat<254:confirm_op(op)?lab::valid_confirmation(a.cat):lab::valid_selection(a.cat)) &&
        a.run && a.round<UINT32_MAX &&
        a.act && a.act<UINT32_MAX && a.level<UINT32_MAX;
    // LevelSelect: the station supplies the battle id from its own observation.
    if (op==Op::LevelSelect) return a.run && lab::level_fields(a.cat,a.round,a.act,a.level);
    // MapSelect: cat = node, run = fingerprint, round = current index, act = node type.
    if (op==Op::MapSelect) return a.run && a.cat<512 && a.round<512 && a.cat!=a.round &&
        inspect::selectable_node(a.act) && !a.level;
    if (op==Op::ClassConfirm || op==Op::Launch) return a==Arguments{};
    if (op==Op::PrepFocus || op==Op::ClassSelect)
        return a.cat && a.cat<=INT64_MAX && !a.run && !a.round && !a.level &&
            (op==Op::ClassSelect?lab::job_choice(a.act):!a.act);
    if (steam_op(op)) return a==Arguments{};
    if (route_op(op))
        return !a.cat && a.run && a.act>=1 && a.act<=3 && a.level<4 &&
               (op==Op::Propose?a.round<UINT64_MAX:a.round!=0);
    return op>=Op::Play && op<=Op::Ready && !a.run && !a.round && !a.act && !a.level &&
           (box_op(op)?a.cat>0 && a.cat<=INT64_MAX:a.cat==0);
}
inline std::wstring endpoint(uint32_t pid) {
    return LR"(\\.\pipe\mgmp-control-v3-)"+std::to_wstring(pid);
}
constexpr uint32_t version=3, max_reply=1024, max_wait_ms=20000;
struct Request {
    uint32_t schema=version,pid=0;
    uint64_t id=0,deadline=0;
    Op op{};
    uint32_t reserved=0;
    Arguments args{};
    char key[32]{};
};
static_assert(sizeof(Request)==96);
} // namespace mgmp::control
