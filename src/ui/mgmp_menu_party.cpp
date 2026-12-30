#include "mgmp_menu_flow.h"
#include "mgmp_menu_skin.h"
#include "mgmp_menu_inspect.h"
#include "mgmp_menu_route.h"
#include "mgmp_config.h"
#include "mgmp_continuity.h"
#include "mgmp_expedition.h"
#include "mgmp_leave.h"
#include "mgmp_net.h"
#include "mgmp_session.h"
#include "mgmp_steam.h"
#include "mgmp_ui.h"
#include "imgui.h"

namespace mgmp::menu {
namespace {
using namespace expedition;
using skin::Style;

int count(const Box::Side& side) {
    return int(side.cats[0].key!=0)+int(side.cats[1].key!=0);
}
std::string progress(const Box::Side& local, const Box::Side& remote) {
    switch (box_task(count(local),count(remote),local.ready,remote.ready)) {
    case Task::Pick: return count(local)==1?tr("Add one more cat to your box","再放一只猫进冒险箱"):
        tr("Put two cats in your box","请把两只猫放进冒险箱");
    case Task::Partner: return count(remote)==1?tr("Waiting for one more cat","等队友再选一只猫"):
        tr("Waiting for your partner's cats","等队友选择两只猫");
    case Task::Depart: return tr("4/4 · Both click Adventure. Confirm the short-party prompt for your pair.",
        "4/4 已齐 · 各自点出发，原版提示「不足四只」时可确认继续。");
    case Task::Wait: return tr("Ready · Waiting for your partner to depart","已确认出发，等队友点出发");
    case Task::Prepare: return tr("Preparing both pairs…","双方已确认，正在进入整备…");
    }
    return {};
}
void run_controls() {
    const auto& t=trip();
    for (bool remote:{false,true}) {
        const auto i=(remote!=t.guest())?2:0;
        ImGui::SeparatorText(remote?tr("Partner","队友"):tr("Your cats","我方"));
        ImGui::TextWrapped("%s     %s",t.party().cats[i].name.c_str(),t.party().cats[i+1].name.c_str());
    }
    ImGui::Spacing();
    ImGui::TextWrapped(tr("Shared checkpoint %llu · Both actions need your partner's approval.",
        "共同断点 %llu · 重打和退出均需队友同意。"),continuity::view().generation);
    if (continuity::can_retry() && skin::button(tr("Retry this battle","重新挑战本场战斗")))
        continuity::request(continuity::Action::Retry);
    if (continuity::can_suspend() && skin::button(tr("Save and exit together","保存并退出联机冒险")))
        continuity::request(continuity::Action::Suspend);
}
} // namespace

bool can_leave() {
    const auto s=expedition::trip().stage();
    return !session_native_box() || s==Stage::Off || s==Stage::Picking || s==Stage::Aborted ||
        (s==Stage::Local && !expedition::box().together());
}

std::string party_tag() {
    if (session_native_box() && (trip().stage()==Stage::Local || trip().stage()==Stage::Prep))
        return std::string(trip().stage()==Stage::Prep?tr("Gear\n","整备\n"):tr("Party\n","队伍\n"))+
            std::to_string(count(box().local())+count(box().remote()))+"/4";
    return tr("Party","队伍");
}

std::string party_note() {
    const auto stage=trip().stage();
    if (stage==Stage::Aborted && box().packed(false) && box().packed(true)) {
        const auto& kits=box().kits();
        auto conflict=route_conflict(kits[trip().guest()].route,kits[!trip().guest()].route);
        if (!conflict.empty()) return conflict;
    }
    if (stage==Stage::Aborted && status_is_error()) return problem(status());
    if (private_map_pending()) {
        if (stage==Stage::Aborted || !session_native_box())
            return tr("Party stopped. Press Esc, return to the main menu and reopen your save.",
                      "合队中止。请按 Esc 回主菜单，重新选择原存档。");
        if (leave_map_equipment_open()) return tr("Close the backpack to finish forming the party.",
            "请关闭背包，回到地图后自动合队。");
        if (stage==Stage::Prep) {
            if (!box().packed(false)) return tr("Checking your starting map and gear…","正在核对我方路线与装备…");
            if (!box().packed(true))
                return route_label(box().kits()[trip().guest()].route)+
                    tr(" · Your gear is locked. Waiting for your partner."," · 我方装备已锁定，等待队友出发。");
            return tr("Combining both loadouts…","正在合并四只猫的出发配置…");
        }
        if (waiting_for_peer_map()) return tr("Your map is ready. Waiting for your partner to load…",
                                              "我方已载入四猫地图，等待队友载入…");
        return tr("Loading the four-cat map · Keep the backpack closed.","正在载入四猫地图 · 请保持背包关闭。");
    }
    if (status_is_error()) return problem(status());
    if (!session_native_box()) return {};
    if (stage==Stage::Local) return progress(box().local(),box().remote());
    if (stage==Stage::Picking) return tr("Choose a home save.","请点开始游戏，选择在家的存档。");
    if (stage==Stage::Loading) return tr("Loading the shared map…","正在载入共同地图…");
    if (stage!=Stage::Prep) return {};
    const auto agreed=route_view();
    if (agreed.phase==RoutePhase::Agreed)
        return departure::reminder(agreed);
    if (box().packed(true))
        return std::string(tr("Your partner chose ","队友已选"))+
            route_label(box().kits()[!trip().guest()].route)+tr(" · Choose the same route."," · 请选同一起始路线。");
    const auto& p=box().equipment(true);
    if (p.count==2 && PrepStage(p.stage)==PrepStage::StorageItems)
        return tr("Partner is equipping cats · Choose the same starting route.","队友正在穿装备 · 请选同一起始路线");
    if (p.count==2 && PrepStage(p.stage)==PrepStage::ClassChooser)
        return tr("Partner is choosing classes · Click a partner cat or open the paw tab to inspect.",
                  "队友正在选择职业 · 点击队友的猫或右侧猫爪查看属性");
    if (p.count==2 && PrepStage(p.stage)==PrepStage::ActSelection)
        return tr("Partner is choosing a route · Pick the same starting route.",
                  "队友正在选路线 · 请选同一起始路线");
    return tr("Choose the same starting route.","请双方选择相同的起始路线。");
}

void draw_party(int port) {
    const auto& t=trip();
    const auto stage=t.stage();
    if (auto id=steam::peer_id())
        ImGui::TextWrapped(tr("Partner   %s  (%llu)","队友   %s  (%llu)"),steam::persona(id),id);
    if (!session_own_cats()) {
        ImGui::TextWrapped(tr("Host campaign · %u players · Progress stays with the host.",
                              "共用房主档 · %u 人 · 进度由房主保存。"),unsigned(net_peer_count()));
        if (!steam::active() && net_role()==NetRole::Host)
            ImGui::Text(tr("TCP port %u","TCP 端口 %u"),unsigned(port));
    } else if (stage==Stage::Aborted) {
        ImGui::TextWrapped("%s",party_note().c_str());
        ImGui::TextWrapped("%s",tr("Return to the main menu and reconnect from your original slot.",
                                   "请回主菜单，从原存档重新组队。"));
    } else if (!session_native_box() || stage==Stage::Picking) {
        draw_legacy();
    } else if (stage==Stage::Adventure) {
        run_controls();
    } else if (stage==Stage::Prep || stage==Stage::Local) {
        ImGui::TextWrapped("%s",party_note().c_str());
        if (stage==Stage::Local && box().local().ready && !box().together() &&
            skin::button(tr("Cancel ready","取消准备"),Style::Normal,0,36)) cancel_ready();
        draw_roster();
        ImGui::Spacing();
        ImGui::Checkbox(tr("Show partner cats and gear","显示队友的原生猫咪和装备"),&ui_show_partner());
    } else ImGui::TextWrapped("%s",party_note().c_str());
    if (can_leave() && skin::button(stage==Stage::Aborted?tr("Disconnect…","断开联机…"):
        tr("Leave party…","离开队伍…"),Style::Quiet)) navigate(Page::Leave);
}
}
