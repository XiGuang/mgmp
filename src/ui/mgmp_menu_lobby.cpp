// Player-facing lobby. Connection changes are queued for session_update().
// Only the local form fields survive closing and reopening the paper.
#include "mgmp_menu.h"
#include "mgmp_menu_skin.h"
#include "mgmp_config.h"
#include "mgmp_net.h"
#include "mgmp_session.h"
#include "mgmp_steam.h"
#include "imgui.h"

#include <cstring>
#include <ctime>
#include <string>
#include <vector>

namespace mgmp::menu {
namespace {
using skin::Style;
using skin::button;

float half_row() {
    return (ImGui::GetContentRegionAvail().x-ImGui::GetStyle().ItemSpacing.x) / (2*skin::scale());
}

void trust_note() {
    skin::center(tr("The host shares a campaign copy. Play with trusted partners.",
                    "联机会发送房主的存档副本，请只与可信玩家组队。"));
}

void home() {
    // Following an invitation from the title still goes through the normal
    // save selection gate. The user confirms the current identity in Friends.
    if (steam::invited_by() && button(tr("View Steam invitation","查看 Steam 邀请"),Style::Normal,0,35))
        navigate(Page::Friends);
    if (button(tr("Create room","创建房间"),Style::Primary,0,56)) navigate(Page::Create);
    if (button(tr("Join room","加入房间"),Style::Join,0,52)) navigate(Page::Join);
    const float w=half_row();
    if (button(tr("Steam friends","Steam 好友"),Style::Quiet,w)) navigate(Page::Friends);
    ImGui::SameLine();
    if (button(tr("Direct IP","IP 直连"),Style::Quiet,w)) navigate(Page::Direct);
    trust_note();
}

void join_room() {
    static char code[96]{};
    ImGui::TextUnformatted(tr("Steam room code","Steam 房间码"));
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##room_code",tr("Enter or paste the code","输入或粘贴房间码"),code,sizeof(code));
    if (button(tr("Paste from clipboard","从剪贴板粘贴"),Style::Quiet,0,35)) {
        if (const char* clip=ImGui::GetClipboardText()) strncpy_s(code,clip,_TRUNCATE);
    }
    steam::room::Code parsed{};
    const char* error=steam::room::decode(code,uint64_t(std::time(nullptr)),parsed);
    if (!code[0])
        ImGui::TextWrapped("%s",tr("24 characters, with or without dashes. No friend request needed.",
                                   "共 24 个字符，可省略连字符。无需添加好友。"));
    else if (error) ImGui::TextWrapped("%s",problem(error));
    else ImGui::TextWrapped(tr("Host Steam ID  %llu","房主 Steam ID  %llu"),parsed.host);
    trust_note();
    ImGui::BeginDisabled(error!=nullptr);
    if (button(tr("Request to join","申请加入"),Style::Primary)) {
        session_request_room(code);
        navigate(Page::Waiting);
    }
    ImGui::EndDisabled();
}

void connect_friend(bool host,uint64_t id) {
    session_request_steam(host,id);
    navigate(Page::Waiting);
}

void friends() {
    static std::vector<steam::Friend> list;
    static uint64_t selected=0;
    static const char* error=nullptr;
    static bool loaded=false;
    const float w=half_row();
    trust_note();
    if (auto id=steam::invited_by()) {
        ImGui::PushID(int(id));
        ImGui::TextWrapped(tr("Invitation from %s  (%llu)","%s 发来了邀请  (%llu)"),steam::persona(id),id);
        if (button(tr("Accept and join","接受并加入"),Style::Primary,w)) connect_friend(false,id);
        ImGui::SameLine();
        if (button(tr("Dismiss","忽略"),Style::Quiet,w)) steam::dismiss_invite();
        ImGui::PopID();
        ImGui::Separator();
    }
    if (button(tr("Refresh friends","刷新好友列表"),Style::Quiet,0,35) || !loaded) {
        selected=0;
        error=steam::friends(list);
        loaded=true;
    }
    if (error || list.empty()) {
        ImGui::TextWrapped("%s",error?problem(error):tr("No Steam friends found.","未找到 Steam 好友。"));
        return;
    }
    if (ImGui::BeginListBox("##friends",ImVec2(-1,112*skin::scale()))) {
        for (const auto& f:list) {
            ImGui::PushID(int(f.id));
            std::string name=f.playing ? tr("[Playing] ","[游戏中] ") : "";
            name+=f.name;
            if (ImGui::Selectable(name.c_str(),selected==f.id)) selected=f.id;
            ImGui::PopID();
        }
        ImGui::EndListBox();
    }
    if (selected) ImGui::TextWrapped("%s  (%llu)",steam::persona(selected),selected);
    else ImGui::TextWrapped("%s",tr("Select each other. One player hosts and the other joins.",
                                    "请互选好友，一人作为房主，另一人加入。"));
    ImGui::BeginDisabled(!selected);
    if (button(tr("Host for friend","作为房主"),Style::Primary,w)) connect_friend(true,selected);
    ImGui::SameLine();
    if (button(tr("Join friend","加入好友"),Style::Normal,w)) connect_friend(false,selected);
    ImGui::EndDisabled();
}

void direct(Lobby& l) {
    ImGui::TextWrapped("%s",session_wants_own_cats()
        ? tr("Own cats · 2 players","独立带猫 · 2 人")
        : tr("Shared campaign · 2–4 players","共用房主档 · 2 至 4 人"));
    ImGui::TextWrapped("%s",tr("Use a trusted LAN or private VPN. TCP has no authentication or encryption.",
                               "TCP 直连没有身份验证或加密，请仅在可信局域网或私人 VPN 使用。"));
    trust_note();
    ImGui::TextUnformatted(tr("Host address (joining only)","房主地址（加入时填写）"));
    ImGui::SetNextItemWidth(-1);
    ImGui::InputText("##address",l.addr,sizeof(l.addr),ImGuiInputTextFlags_CharsNoBlank);
    ImGui::TextUnformatted(tr("Port","端口"));
    ImGui::SetNextItemWidth(-1);
    ImGui::InputInt("##port",&l.port,0,0);
    const bool valid=l.port>=1 && l.port<=65535;
    if (!valid) ImGui::TextWrapped("%s",tr("Use a port from 1 to 65535.","请输入 1 至 65535 的端口号。"));
    if (config().net_loopback_only)
        ImGui::TextWrapped("%s",tr("Hosting is limited to this PC.","当前设置仅允许本机连接此主机。"));
    const float w=half_row();
    ImGui::BeginDisabled(!valid);
    if (button(tr("Host","创建主机"),Style::Primary,w)) {
        session_request_host(uint16_t(l.port));
        navigate(Page::Waiting);
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!l.addr[0]);
    if (button(tr("Join host","加入主机"),Style::Normal,w)) {
        session_request_join(l.addr,uint16_t(l.port));
        navigate(Page::Waiting);
    }
    ImGui::EndDisabled();
    ImGui::EndDisabled();
}

void room_host(uint64_t partner) {
    const char* code=steam::room_code();
    const unsigned left=steam::room_seconds_left();
    static double feedback_until=0;
    static bool copied=false;
    static std::string last_code;
    skin::center(code);
    ImGui::Text(tr("Expires in %u min %02u s","房间码剩余 %u 分 %02u 秒"),left/60,left%60);
    ImGui::BeginDisabled(!left);
    if (button(tr("Copy room code","复制房间码"),Style::Normal,0,39)) {
        ImGui::SetClipboardText(code);
        const char* clip=ImGui::GetClipboardText();
        copied=clip && !std::strcmp(clip,code);
        last_code=code;
        feedback_until=ImGui::GetTime()+1.8;
    }
    if (feedback_until>ImGui::GetTime() && code==last_code)
        skin::center(copied?tr("Copied","已复制"):tr("Copy failed","复制失败"));
    ImGui::TextWrapped("%s",tr("Anyone with the code can apply. Check the Steam ID before sharing a campaign copy.",
                               "持码玩家均可申请。批准后将共享存档副本，请先核对 Steam ID。"));
    if (steam::requests().empty()) skin::center(tr("Waiting for requests…","等待队友申请…"));
    for (const auto& r:steam::requests()) {
        // Preserve the full attempt identity across list reorder and retries.
        ImGui::PushID(int(r.id));
        ImGui::PushID(int(r.id>>32));
        ImGui::PushID(int(r.epoch));
        ImGui::PushID(int(r.epoch>>32));
        ImGui::Separator();
        ImGui::TextWrapped("%s  (%llu)",steam::persona(r.id),r.id);
        const float w=half_row();
        const bool mismatch=partner && partner!=r.id;
        ImGui::BeginDisabled(mismatch);
        if (button(tr("Approve","允许加入"),Style::Primary,w)) session_room_decide(r.id,r.epoch,true);
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (button(tr("Decline","拒绝"),Style::Normal,w)) session_room_decide(r.id,r.epoch,false);
        if (mismatch) ImGui::TextWrapped("%s",tr("Only the original partner can resume.","续玩时只能允许原队友加入。"));
        ImGui::PopID();
        ImGui::PopID();
        ImGui::PopID();
        ImGui::PopID();
    }
    ImGui::EndDisabled();
}

void waiting(const Lobby& l) {
    const bool host=net_role()==NetRole::Host;
    const auto id=steam::peer_id();
    if (steam::in_room() && host && !id) {
        room_host(l.partner);
    } else if (steam::active()) {
        ImGui::TextWrapped("%s  (%llu)",steam::persona(id),id);
        if (steam::ready() || (steam::in_room() && host)) {
            skin::center(tr("Verifying connection…","正在核对联机信息…"));
        } else if (steam::in_room()) {
            ImGui::TextWrapped("%s",steam::room_request_delivered()
                ? tr("Request received. Waiting for approval.","房主已收到申请，正在等待批准。")
                : tr("Contacting the host…","正在联系房主…"));
        } else {
            ImGui::Text(tr("Waiting for friend · %u s","等待好友 · 剩余 %u 秒"),steam::friend_seconds_left());
            if (host) {
                ImGui::TextWrapped("%s",tr("Ask your friend to choose Join friend or send an invitation.",
                                           "请对方点「加入好友」，也可以发送邀请。"));
                static double feedback_until=0;
                static uint64_t recipient=0;
                static bool sent=false;
                if (button(tr("Send Steam invite","发送 Steam 邀请"),Style::Primary)) {
                    sent=steam::invite();
                    recipient=id;
                    feedback_until=ImGui::GetTime()+4;
                }
                if (recipient==id && feedback_until>ImGui::GetTime())
                    ImGui::TextWrapped("%s",sent
                        ? tr("Invite sent. Accept in Steam, then confirm in Co-op.","邀请已发出。请好友先在 Steam 接受，再到多人合作中确认。")
                        : tr("Invite failed. Ask your friend to join manually.","邀请失败，请好友手动加入。"));
            } else ImGui::TextWrapped("%s",tr("Ask your friend to host.","请好友选择「作为房主」。"));
        }
    } else if (net_state()==NetState::Connected) {
        skin::center(tr("Verifying connection…","正在核对联机信息…"));
    } else if (host) {
        ImGui::TextWrapped(tr("Waiting for a player on port %d…","等待队友连接 · 端口 %d"),l.port);
    } else if (net_role()==NetRole::Client) {
        ImGui::TextWrapped(tr("Connecting to %s on port %d…","正在连接 %s · 端口 %d"),l.addr,l.port);
    } else skin::center(tr("Connecting…","正在连接…"));
    if (session_last_action()[0]=='!') ImGui::TextWrapped("%s",problem(session_last_action()));
    if (button(host?tr("Close room","关闭房间"):tr("Cancel connection","取消连接"),Style::Quiet))
        session_request_disconnect();
}
} // namespace

void draw_lobby(Lobby& l) {
    // No second request during the frame between a click and session_update().
    ImGui::BeginDisabled(session_request_pending() || (l.page!=Page::Waiting && net_active()));
    switch (l.page) {
    case Page::Home: home(); break;
    case Page::Join: join_room(); break;
    case Page::Friends: friends(); break;
    case Page::Direct: direct(l); break;
    case Page::Waiting: waiting(l); break;
    default: break;
    }
    ImGui::EndDisabled();
}

} // namespace mgmp::menu
