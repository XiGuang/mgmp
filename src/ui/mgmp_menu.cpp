// The player sheet follows the session. Closing it never changes the session.
#include "mgmp_menu_flow.h"
#include "mgmp_menu_skin.h"
#include "mgmp_menu_inspect.h"
#include "mgmp_menu_route.h"
#include "mgmp_ui.h"
#include "mgmp_addresses.h"
#include "mgmp_config.h"
#include "mgmp_continuity.h"
#include "mgmp_expedition.h"
#include "mgmp_follow.h"
#include "mgmp_hooks.h"
#include "mgmp_house.h"
#include "mgmp_leave.h"
#include "mgmp_mem.h"
#include "mgmp_net.h"
#include "mgmp_resolve.h"
#include "mgmp_savefile.h"
#include "mgmp_session.h"
#include "mgmp_steam.h"
#include "imgui.h"
#include <windows.h>
#include <cstring>
#include <utility>

namespace mgmp::menu {
namespace {
using expedition::Stage;
using skin::Style;
struct Menu {
    Lobby lobby{};
    Selection selection;
    bool open=false, initial=false, saw_play=false, saw_picker=false;
    bool title=false, home=false, ready=false, entry=false, modal=false;
    bool notify=false, shared=false;
    bool inspect=false, assembling=false;
    expedition::RouteView route{};
    departure::Ballot ballot;
    uint64_t last_model=0;
    uint64_t title_until=0;
    ImVec4 bounds{};
    Stage last=Stage::Off;
    uint64_t message_until=0;
    std::string message;
} m;

void flash(const char* text) {
    m.message=text;
    m.message_until=GetTickCount64()+3400;
}
bool independent() { return session_wants_own_cats() && config().net_native_box; }
bool available() { return !savefile_solo_issue() && savefile_local_ready(); }
bool waiting() { return net_active() || steam::active() || session_request_pending(); }
bool title_enabled(bool live_button) {
    // The director may not exist before the first campaign. In that case the
    // live, enabled Play button is the only evidence of the active title.
    const void* scene=nullptr;
    bool suspended=false;
    if (!leave_find_scene(kScene_MainMenu,&scene,&suspended)) return live_button;
    const auto* s=static_cast<const uint8_t*>(scene);
    uint8_t paused=0, blocked=0;
    return s && !suspended &&
        mem_read(s+kScene_Paused,&paused,1) && !paused &&
        mem_read(s+kScene_ControlsPrevented,&blocked,1) && !blocked;
}

const char* caption(Page page) {
    switch (page) {
    case Page::Home:    return tr("Play together","多人合作");
    case Page::Join:    return tr("Join a room","加入房间");
    case Page::Friends: return tr("Steam friends","Steam 好友");
    case Page::Direct:  return tr("Direct IP","IP 直连");
    case Page::Waiting: return net_role()==NetRole::Host?tr("My room","我的房间"):tr("Joining","加入房间");
    case Page::Party:   return tr("Our party","冒险小队");
    case Page::Leave:   return tr("Leave the party?","离开队伍？");
    default:            return "";
    }
}
void back() {
    switch (m.lobby.page) {
    case Page::Leave:   m.lobby.page=Page::Party; break;
    case Page::Direct:
    case Page::Join:
    case Page::Friends: m.lobby.page=Page::Home; break;
    default:            m.open=false;
    }
}
void mode() {
    if (m.shared) {
        skin::center(tr("Reconnect to the host campaign","重新连接共用房主档"));
    } else if (config().test_copy) {
        skin::center(tr("Two cats each  /  Test copy","各带两只猫 · 测试副本"));
    } else if (m.title && !waiting()) {
        const bool own=session_wants_own_cats();
        const float half=(ImGui::GetContentRegionAvail().x-ImGui::GetStyle().ItemSpacing.x)/(2*skin::scale());
        if (skin::button(tr("Own cats","各带两只猫"),own?Style::Normal:Style::Quiet,half,36))
            session_set_own_cats(true);
        ImGui::SameLine();
        if (skin::button(tr("Host's save","共用房主档"),own?Style::Quiet:Style::Normal,half,36))
            session_set_own_cats(false);
        skin::center(session_wants_own_cats()
            ?tr("Two players, two homes","双人合作，各自使用自己的存档")
            :tr("The host picks and saves the campaign","房主选择存档，进度由房主保存"));
    } else {
        skin::center(tr("Two cats each  /  Local save","各带两只猫 · 本机存档"));
    }
    ImGui::Spacing();
}
void leave_page() {
    ImGui::TextWrapped("%s",expedition::trip().stage()==Stage::Aborted
        ?tr("Disconnect, then return to the menu and choose your original save.","断开后请回主菜单，重新选择自己的原存档。")
        :session_native_box()
        ?tr("Your party will split up. You can keep playing solo at home.",
            "离开后双方将断开连接，可以在各自的住宅继续单机游玩。")
        :tr("This ends your connection. Any unsaved progress may be lost.",
            "这将断开本次联机，未保存的进度可能丢失。"));
    ImGui::Spacing();
    if (skin::button(tr("Stay in party","留在队伍"),Style::Primary)) back();
    ImGui::BeginDisabled(!can_leave() || session_request_pending());
    if (skin::button(tr("Disconnect","确认断开"),Style::Danger)) {
        session_request_disconnect();
        m.open=false;
    }
    ImGui::EndDisabled();
}
void paper() {
    const auto page=m.lobby.page;
    const bool compact=page==Page::Leave;
    const bool front=page==Page::Home;
    const bool party=page==Page::Party;
    const auto id="##coop-page-"+std::to_string(int(page));
    const float home_height=(m.title && !config().test_copy ? 420.f : 375.f)
        +(steam::invited_by()?43.f:0.f)+(chinese()?0.f:24.f);
    const float height=compact?320.f:front?home_height:page==Page::Waiting?460.f:
        page==Page::Join?415.f:568.f;
    const bool roster=party && m.inspect;
    skin::begin(id.c_str(),roster?tr("Party loadouts","共同整备"):caption(page),
                roster?934.f:party?640.f:576.f,roster?(expedition::trip().stage()==Stage::Local?656.f:596.f):height,front);
    const bool close=skin::close_button();
    if (compact) leave_page();
    else if (party) draw_party(m.lobby.port);
    else {
        if (front) mode();
        const bool unavailable=independent() && !m.title && page!=Page::Waiting && !available();
        if (unavailable) {
            ImGui::TextWrapped("%s",savefile_solo_issue()?problem(savefile_solo_issue()):
                house_local_count()>2?tr("Keep at most two cats in your box before connecting.",
                    "联机前请先将冒险箱里的猫减少到两只以内。"):
                tr("Wait until your home is ready.","请先回到可操作的住宅。"));
        }
        ImGui::BeginDisabled(unavailable);
        draw_lobby(m.lobby);
        ImGui::EndDisabled();
        if (page!=Page::Waiting && !net_active() && strcmp(session_status(),"off"))
            ImGui::TextWrapped("%s",problem(session_status()));
        if (!front && page!=Page::Waiting && skin::button(tr("Back","返回"),Style::Quiet,0,34)) back();
        if (page==Page::Waiting && skin::button(tr("Fold away","收起"),Style::Quiet,0,34)) m.open=false;
    }
    const bool away=!skin::over_paper() && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    skin::end();
    if (close || away) {
        dismiss_roster_hint();
        m.open=false;
    }
}
} // namespace

void init(const char* address, int port) {
    m.initial=config().ui_visible;
    strncpy_s(m.lobby.addr,address,_TRUNCATE);
    m.lobby.port=port;
}

// Called after the real Button::update. As in savefile_on_button_update,
// never cache the Button, bypass a native guard or choose a slot for the user.
void observe_button(void* button) {
    if (!button || m.saw_play || net_active()) return;
    const auto* b=static_cast<const uint8_t*>(button);
    size_t length=0;
    if (!mem_read(b+kBtn_Name+16,&length,sizeof(length)) || length!=sizeof(kBtnName_MainMenuPlay)-1) return;
    char name[48]{};
    int state=0;
    if (!mem_read_std_string(b+kBtn_Name,name,sizeof(name)) || strcmp(name,kBtnName_MainMenuPlay)) return;
    if (!mem_read(b+kBtn_State,&state,sizeof(state)) || state==kBtnState_Disabled) {
        m.title_until=0;
        return;
    }
    if (continuity::blocks_input()) return;
    m.saw_play=true;
    if (m.selection.active() && title_enabled(true) && m.selection.take_play(GetTickCount64())) {
        const auto click=reinterpret_cast<void(*)(void*,bool)>(addr_of_call(C_ButtonClick));
        if (click) click(button,false);
    }
}
void observe_selection(bool opened) {
    m.saw_picker=true;
    m.selection.observe(opened,GetTickCount64());
}

void navigate(Page page) {
    if (page==Page::Create || page==Page::Join || page==Page::Friends || page==Page::Direct) {
        if (waiting()) return;
        if (independent()) {
            if (m.title) {
                m.selection.start(page,GetTickCount64());
                m.open=false;
                return;
            }
            if (!m.home || !available()) return;
        }
        if (page==Page::Create) {
            session_request_room(nullptr);
            page=Page::Waiting;
        }
    }
    m.lobby.page=page;
}

void clear_hit() { m.modal=false; m.inspect=m.assembling=false; m.bounds={}; }
bool modal() { return m.modal; }
bool hit(float x, float y) {
    return m.modal || m.assembling || (m.inspect && ui_partner_visible() && inspection_hit(x,y)) ||
        (x>=m.bounds.x && y>=m.bounds.y && x<m.bounds.z && y<m.bounds.w);
}

bool update(bool blocked) {
    const auto now=GetTickCount64();
    const bool play=std::exchange(m.saw_play,false);
    const bool picker=std::exchange(m.saw_picker,false);
    const bool online=waiting();
    const bool ready=session_ready();
    const auto stage=expedition::trip().stage();
    const bool aborted=stage==Stage::Aborted;
    const bool isolated=expedition::private_map_pending();
    const bool forming=isolated && (stage==Stage::Prep || stage==Stage::Loading);
    clear_hit();
    m.route=!blocked && !isolated && ready && session_native_box() && stage==Stage::Prep?
        expedition::route_view():expedition::RouteView{};
    if (!m.route.active()) m.ballot={};
    m.inspect=!blocked && !isolated && ready && session_native_box() &&
        !m.route.active() && (stage==Stage::Local || stage==Stage::Prep);
    m.assembling=!blocked && forming && ready && session_native_box() &&
        !expedition::status_is_error() && expedition::private_map_blocks_input();
    if (!m.inspect || stage!=m.last) close_inspection();
    if (m.inspect && ui_partner_visible()) m.last_model=now;
    else if (m.inspect && now-m.last_model>350) close_inspection();
    if (ready) m.shared=!session_own_cats();
    // SwapWindow can run between native menu ticks. Keep its entry steady
    // between updates but never carry it onto the save picker.
    if (picker || online || blocked) m.title_until=0;
    else if (play) m.title_until=now+175;
    if (blocked) {
        m.open=false;
        m.initial=false;
        m.selection.cancel();
        m.ready=ready;
        m.last=stage;
        return false;
    }
    const bool recent=now<m.title_until;
    m.title=!online && !picker && (recent || !hooks_is_live(T_ButtonUpdate)) && title_enabled(recent);
    if (m.title) {
        m.shared=false;
        if (independent()) m.lobby.page=Page::Home;
    }
    m.home=!online && !picker && !m.title && independent() && savefile_local_selected() && house_box_home();
    if (m.initial && (m.title || online || picker || m.home)) {
        m.initial=false;
        m.open=m.title;
    }
    const auto destination=m.selection.advance(now,!independent() || online,m.title,picker,m.home,
        m.selection.active() && !picker && !m.title && !m.home && (follow_on_map() || leave_find_scene(kScene_Battle)));
    if (destination!=Page::Home) {
        m.open=true;
        m.lobby.page=Page::Home;
        navigate(destination);
    }
    if (ready && !m.ready) {
        m.open=false;
        flash(session_own_cats()?tr("Party connected","队友已加入"):
            net_role()==NetRole::Host?tr("Connected. Choose the campaign.","已连接，请房主选择存档。"):
            tr("Connected. Waiting for the host's save.","已连接，等待房主选择存档。"));
    }
    if (stage!=m.last && stage==Stage::Adventure && session_native_box()) {
        m.open=false;
        flash(tr("Party ready. The host picks the route.","四只猫已到齐，房主可以选路了。"));
    }
    if (stage!=m.last && (stage==Stage::Local || stage==Stage::Prep || stage==Stage::Loading)) m.open=false;
    if (!config().net_native_box && session_own_cats() && stage!=m.last &&
        (stage==Stage::Review || stage==Stage::Prepared)) m.open=true;
    m.ready=ready;
    m.last=stage;
    if (ready || aborted) {
        if (m.lobby.page!=Page::Leave || !can_leave()) m.lobby.page=Page::Party;
    } else if (waiting()) m.lobby.page=Page::Waiting;
    else if (m.lobby.page==Page::Waiting || m.lobby.page==Page::Party || m.lobby.page==Page::Leave) {
        m.lobby.page=Page::Home;
        if (strcmp(session_status(),"off")) flash(problem(session_status()));
    }
    m.notify=(steam::in_room() && !steam::requests().empty()) || (!online && steam::invited_by()!=0);
    m.entry=!m.route.active() && show_entry(aborted,forming,m.selection.active(),m.title || m.home || online || m.shared);
    if (!m.entry) {
        m.open=false;
        if (!online) m.lobby.page=Page::Home;
    }
    return m.route.active() || m.entry || m.selection.active() || (isolated && !m.title && !picker) || savefile_solo_issue() ||
        (config().test_copy && savefile_local_selecting());
}

void draw(bool escape) {
    if (m.route.active()) {
        m.modal=true;
        m.ballot.draw(m.route,escape);
        return;
    }
    if (m.assembling) {
        // Map input is already guarded by the session. Keep the overlay
        // non-modal so Escape can still open the native sidebar.
        draw_waiting_roster();
        return;
    }
    if (escape && m.open && !(m.lobby.page==Page::Party && dismiss_roster_hint())) back();
    if (m.open) {
        close_inspection();
        m.modal=true;
        paper();
        return;
    }
    if (m.entry) {
        auto label=m.title?std::string(tr("Multiplayer","多人合作")):
            m.notify?tr("Notice","消息"):m.lobby.page==Page::Waiting?tr("Room","房间"):
            m.lobby.page==Page::Party?party_tag():m.shared?tr("Rejoin","重连"):tr("Co-op","联机");
        if (skin::entry(label.c_str(),m.title,m.notify)) m.open=true;
        m.bounds=skin::entry_rect();
    }
    if (m.inspect && !m.open && ui_partner_visible()) inspect_hover(escape);
    const char* issue=savefile_solo_issue();
    if (issue && !net_active()) skin::note(problem(issue));
    else if (m.selection.active() || (config().test_copy && savefile_local_selecting()))
        skin::note(config().test_copy?tr("Test copy · Select slot 1","测试副本 · 请选 1 号存档"):
            m.title?tr("Click Play, then choose your own save","请点开始游戏，再选择自己的存档"):
            tr("Choose your own save to continue at home","请选择自己的存档，回家后继续组队"));
    else if (m.notify) {
        const bool request=steam::in_room() && !steam::requests().empty();
        const auto who=request?steam::requests().front().id:steam::invited_by();
        if (who) {
            std::string message=steam::persona(who);
            message+=request?tr(" wants to join your room"," 申请加入你的房间"):
                             tr(" invited you to play"," 邀请你一起冒险");
            skin::note(message.c_str());
        }
    }
    else if ((expedition::private_map_pending() && !m.title) || expedition::status_is_error() ||
             m.route.phase==expedition::RoutePhase::Agreed) {
        const auto msg=party_note();
        if (!msg.empty()) skin::note(msg.c_str());
    } else if (GetTickCount64()<m.message_until) skin::note(m.message.c_str());
    else if (m.lobby.page==Page::Party) {
        const auto msg=party_note();
        if (!msg.empty()) skin::note(msg.c_str());
    }
}
}
