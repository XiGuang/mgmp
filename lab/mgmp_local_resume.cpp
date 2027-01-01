// Local control build only. Re-enter through the normal slot, lobby and
// continuity handshake. Never accept a path, account, endpoint or image over IPC.
#include "mgmp_local_resume.h"
#include "mgmp_config.h"
#include "mgmp_continuity.h"
#include "mgmp_expedition.h"
#include "mgmp_session.h"
#include "mgmp_steam.h"
#include <windows.h>

namespace mgmp::control {
namespace {
using expedition::Stage;
uint64_t run=0, generation=0;
bool client=false, connecting=false, combat=false;
expedition::Path mirror;
expedition::Path slot(bool guest) {
    const expedition::Path root(config().test_root);
    auto id=steam::local_id();
    if (!config().test_copy || !root.is_absolute() || !id) return {};
    auto account=root/std::to_wstring(id);
    auto path=account/L"campaign01.sav";
    for (const auto& p:{root,account,path,account/L"mgmp_runs"}) {
        auto attr=GetFileAttributesW(p.c_str());
        if (attr==INVALID_FILE_ATTRIBUTES || (attr&FILE_ATTRIBUTE_REPARSE_POINT)) return {};
    }
    if (root.parent_path().filename()!=(guest?L"guest":L"host")) return {};
    return path;
}
}
bool select_resume(bool guest,bool battle) {
    if (run || continuity::blocks_input()) return false;
    auto path=slot(guest);
    expedition::Journal j;
    if (path.empty() || j.open(path,0)!=expedition::Suspended::Adventure || j.guest!=guest ||
        j.partners.host || j.partners.guest || !j.run || j.points.empty() ||
        (battle ? (!j.points.back().target.battle() || !j.points.back().opening)
                // Native continuity restores an event on its pre-choice map.
                : (j.points.back().target.node.node_count!=0 && j.points.back().target.node.type!=9)) ||
        j.sequence!=j.points.back().seq ||
        !continuity::inspect(path,0)) return false;
    auto v=continuity::view();
    if (v.panel!=continuity::Panel::Slot || v.review || v.guest!=guest || v.generation!=j.sequence) return false;
    run=j.run; generation=j.sequence; client=guest; mirror=path;
    combat=battle;
    if (battle) return true; // The two players own the slot and lobby buttons.
    connecting=true;
    continuity::request(continuity::Action::Resume);
    return true;
}
bool connect_resume(bool guest) {
    if (!connecting || continuity::view().error) return false;
    if (continuity::reconnecting() && guest==client && continuity::connect_as(!guest,false)) {
        connecting=false;
        if (guest) session_request_join("127.0.0.1",config().net_port);
        else session_request_host(config().net_port);
    }
    return true;
}
bool bound_resume() {
    auto& t=expedition::trip();
    return run && t.id()==run && t.guest()==client && t.slot()==0 && t.path()==mirror &&
        (t.stage()!=Stage::Loading || continuity::view().generation==generation);
}
bool resumed_battle(bool map) {
    if (!bound_resume() || expedition::trip().stage()!=Stage::Adventure) return false;
    const auto v=continuity::view();
    // Only the selected opening or the first combat entered on the restored map.
    const auto entry=generation+uint64_t(!combat);
    if (map && !v.target.node.node_count) return v.generation==entry+1;
    return v.target.battle() && v.generation==entry;
}
bool settlement_ready(Op op,const Arguments& a) {
    const auto& t=expedition::trip();
    if (!bound_resume() || slot(client)!=mirror || t.review_hash()!=a.run ||
        t.picked()!=a.round || expedition::awaiting_delivery()) return false;
    if (op==Op::Reopen) return t.stage()==Stage::Applied && t.remote_applied();
    if (t.stage()!=Stage::Review) return false;
    if (op==Op::Pick) return t.my_turn() && a.cat<t.result().choices.size() &&
        t.result().choices[a.cat].owner==-1;
    if (op==Op::Approve) return !t.drafting() && !t.approved();
    return op==Op::Apply && expedition::ready_to_write() && !t.result().updated.empty();
}
void settle(Op op,const Arguments& a) {
    if (op==Op::Pick) expedition::request_pick(uint32_t(a.cat));
    if (op==Op::Approve) expedition::request_approval();
    if (op==Op::Apply) expedition::request_apply();
    if (op==Op::Reopen) expedition::back_home();
}
bool settled(Op op,const Arguments& a) {
    const auto& t=expedition::trip();
    if (!bound_resume() || expedition::awaiting_delivery()) return false;
    if (op==Op::Pick) return t.picked()==a.round+1 && t.review_hash()!=a.run &&
        a.cat<t.result().choices.size() && t.result().choices[a.cat].owner==int(client);
    if (t.review_hash()!=a.run || t.picked()!=a.round) return false;
    if (op==Op::Approve) return t.approved();
    if (op==Op::Reopen) return t.stage()==Stage::Applied && t.remote_applied();
    if (t.stage()!=Stage::Applied || t.backup().empty()) return false;
    expedition::Path backup;
    expedition::Home home;
    const auto& updated=t.result().updated;
    return slot(client)==mirror && updated!=t.baseline() && !expedition::read_home(updated,home,true) &&
        expedition::applied_before(mirror,run,t.baseline(),updated,backup) && backup==t.backup();
}
}
