// Exercise the production menu controller, including its native callbacks.
// Only the view and game/session boundaries are fakes. No window or socket.
#include "mgmp_menu.h"
#include "mgmp_menu_skin.h"
#include "mgmp_menu_route.h"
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
#include <cstdio>
#include <cstdlib>
#include <cstring>

using namespace mgmp;
using namespace mgmp::menu;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr,"navigation failure %d: %s\n",__LINE__,#x); std::exit(1); } } while (0)

namespace {
struct Fixture {
    bool own=true, home=false, pending=false, connected=false, ready=false, isolated=false, safe=false;
    int plays=0, creates=0, disconnects=0;
    bool pinned_hint=false, zh=false, inside=true;
    expedition::RouteView route;
    int routes=0, withdrawals=0, cancellations=0, rosters=0;
    uint8_t act=0, difficulty=0;
    expedition::Trip run;
    std::string click, visible, note, mouse_target;
    ImVec2 target_center{};
    unsigned char play[kBtn_State+sizeof(int)]{};
} f;

void press_play(void* button,bool force) {
    CHECK(button==f.play && !force);
    ++f.plays;
}
std::string frame(const char* click="",bool escape=false,float dt=.4f) {
    f.click=click;
    f.visible.clear();
    f.note.clear();
    const bool show=update(false);
    ImGui::GetIO().DeltaTime=dt;
    ImGui::NewFrame();
    if (show) draw(escape);
    ImGui::EndFrame();
    return f.visible;
}
}

namespace mgmp {
const Config& config() { static Config c; return c; }
bool hooks_is_live(int) { return true; }
bool mem_read(const void* src,void* dst,size_t size) {
    std::memcpy(dst,src,size);
    return true;
}
bool mem_read_std_string(const void* src,char* dst,size_t size) {
    return src==f.play+kBtn_Name && strcpy_s(dst,size,kBtnName_MainMenuPlay)==0;
}
uintptr_t addr_of_call(Call call) {
    CHECK(call==C_ButtonClick);
    return reinterpret_cast<uintptr_t>(&press_play);
}
bool leave_find_scene(const char*,const void**,bool*) { return false; }
bool follow_on_map() { return false; }
int house_local_count() { return 0; }
bool house_box_home() { return f.home; }
bool ui_partner_visible() { return true; }
bool savefile_local_selected() { return f.home; }
bool savefile_local_ready() { return f.home; }
bool savefile_local_selecting() { return false; }
const char* savefile_solo_issue() { return nullptr; }
bool net_active() { return f.connected; }
NetRole net_role() { return f.connected?NetRole::Host:NetRole::None; }
bool session_request_pending() { return f.pending; }
bool session_ready() { return f.ready; }
bool session_wants_own_cats() { return f.own; }
bool session_own_cats() { return f.own && f.connected; }
bool session_native_box() { return session_own_cats(); }
void session_set_own_cats(bool own) { f.own=own; }
const char* session_status() { return "off"; }
void session_request_room(const char* code) {
    CHECK(!code && !f.pending && !f.connected && (!f.own || f.home));
    ++f.creates;
    f.pending=true;
}
void session_request_disconnect() { ++f.disconnects; f.pending=true; }
namespace steam {
bool active() { return false; }
bool in_room() { return false; }
uint64_t invited_by() { return 0; }
const char* persona(uint64_t) { return "Partner"; }
const std::vector<room::Request>& requests() { static std::vector<room::Request> empty; return empty; }
}
namespace continuity {
bool blocks_input() { return false; }
}
namespace expedition {
const Trip& trip() { return f.run; }
RouteView route_view() { return f.route; }
void request_route(uint8_t act,uint8_t difficulty) { ++f.routes;f.act=act;f.difficulty=difficulty; }
void withdraw_route() { ++f.withdrawals; }
void cancel_route() { ++f.cancellations; }
const char* Trip::enter_home(const Path&,int,const Bytes*) { stage_=Stage::Local; return nullptr; }
const char* Trip::depart(const Pair&,const Bytes&) { stage_=Stage::Prep; return nullptr; }
void Trip::abort() { stage_=Stage::Aborted; }
bool private_map_pending() { return f.isolated; }
bool private_map_blocks_input() { return f.isolated && f.safe; }
bool status_is_error() { return false; }
}
namespace menu {
bool chinese() { return f.zh; }
const char* tr(const char* en,const char* zh) { return f.zh?zh:en; }
const ItemText& catalog() { static ItemText db;return db; }
const char* problem(const char* s) { return s; }
std::string party_note() { return f.route.phase==expedition::RoutePhase::Agreed?departure::reminder(f.route):""; }
std::string party_tag() { return "Party"; }
bool can_leave() { return true; }
void draw_party(int) { if (f.click=="Leave") navigate(Page::Leave); }
void close_inspection() {}
bool dismiss_roster_hint() {bool old=f.pinned_hint;f.pinned_hint=false;return old;}
bool inspection_hit(float x,float) {return x==103;}
void inspect_hover(bool) {}
void draw_waiting_roster() {f.visible="Assembling";}
void draw_roster() {++f.rosters;}
void draw_lobby(Lobby& lobby) {
    if (lobby.page==Page::Home && f.click=="Create") navigate(Page::Create);
}
namespace skin {
float scale() { return 1; }
void begin(const char* id,const char* title,float w,float h,bool) {
    f.visible=title; ImGui::SetNextWindowSize({w,h}); ImGui::Begin(id);
}
void end() { ImGui::End(); }
bool entry(const char* label,bool,bool) { f.visible=label; return f.click=="Open"; }
ImVec4 entry_rect() { return {10,10,50,50}; }
bool button(const char* label,Style,float width,float height) {
    if (f.mouse_target.empty()) return f.click==label;
    // Use ImGui's pressed/released IDs just like skin::button so replacing
    // a proposal between mouse-down and mouse-up is exercised for real.
    const bool pressed=ImGui::InvisibleButton(label,{width,height});
    if (f.mouse_target==label) {
        const auto a=ImGui::GetItemRectMin(), b=ImGui::GetItemRectMax();
        f.target_center={(a.x+b.x)*.5f,(a.y+b.y)*.5f};
    }
    return pressed;
}
bool close_button() { return f.click=="Close"; }
bool over_paper() { return f.inside; }
void center(const char*) {}
void note(const char* message) { f.note=message; }
}
}
}

int main() {
    ImGui::CreateContext();
    auto& io=ImGui::GetIO();
    io.IniFilename=io.LogFilename=nullptr;
    io.DisplaySize={1280,720};
    io.BackendFlags|=ImGuiBackendFlags_RendererHasTextures;
    io.Fonts->AddFontDefault();
    init("localhost",27600);
    const size_t length=sizeof(kBtnName_MainMenuPlay)-1;
    std::memcpy(f.play+kBtn_Name+16,&length,sizeof(length));
    observe_button(f.play);
    CHECK(frame("Open")=="Multiplayer" && hit(25,25) && !hit(120,120));
    observe_button(f.play);
    CHECK(frame("Create")=="Play together" && f.plays==0 && !f.creates);
    for (int i=0;i<2;++i) { observe_button(f.play); frame(); }
    CHECK(f.plays==1 && !f.creates);
    observe_selection(false);
    CHECK(frame().empty() && !modal());
    observe_selection(true);
    CHECK(frame().empty() && !f.creates);
    f.home=true;
    frame();
    CHECK(f.pending && f.creates==1);
    f.pending=false;
    f.connected=true;
    CHECK(frame("Close")=="My room");
    CHECK(frame("Open")=="Room" && !f.disconnects && !modal());
    CHECK(frame()=="My room" && f.creates==1);

    f.ready=true;
    f.run.enter_home({},0);
    CHECK(frame("Open")=="Party");
    CHECK(frame()=="Party loadouts" && modal());
    f.pinned_hint=true;
    CHECK(frame("",true)=="Party loadouts" && modal() && !f.pinned_hint);
    CHECK(frame("",true)=="Party" && !f.disconnects);
    CHECK(hit(103,104));
    f.run.depart({},{});
    f.home=false;
    using expedition::RoutePhase;
    auto& v=f.route;
    v.run=11;
    v.phase=RoutePhase::Waiting;
    v.local_mask=7;
    CHECK(frame("Open")=="Starting route" && modal() && f.rosters==1 && hit(1260,708));
    CHECK(frame("Propose · The Alley")=="Starting route" && f.routes==0);
    v.peer_mask=3;
    v.phase=RoutePhase::Editing;
    frame("Hard");
    frame("Partner locked · The Lab");
    CHECK(!f.routes);
    frame("Propose · The Desert");
    CHECK(f.routes==1 && f.act==2 && f.difficulty==1);
    v.phase=RoutePhase::Proposed;
    v.round=1;v.act=2;v.difficulty=1;
    frame("Proposed · The Desert");
    CHECK(f.routes==1);
    frame("Withdraw proposal");
    CHECK(f.withdrawals==1);
    v.suggestion=1;v.suggested_difficulty=2;
    frame("Propose suggestion");
    CHECK(f.routes==2 && f.act==1 && f.difficulty==2);
    v.guest=true;v.suggestion=0;
    v.round=2;v.act=1;v.difficulty=3;
    f.mouse_target="Accept · The Alley";
    frame();
    CHECK(f.target_center.x>0 && f.target_center.y>0);
    io.AddMousePosEvent(f.target_center.x,f.target_center.y);
    frame();
    io.AddMouseButtonEvent(0,true);
    frame();
    ++v.round; // Withdraw/re-propose the exact same settings before release.
    io.AddMouseButtonEvent(0,false);
    frame();
    CHECK(f.routes==2);
    io.AddMouseButtonEvent(0,true);
    frame();
    io.AddMouseButtonEvent(0,false);
    frame();
    CHECK(f.routes==3 && f.act==1 && f.difficulty==3);
    f.mouse_target.clear();
    frame("Suggest · The Desert");
    CHECK(f.routes==4 && f.act==2 && f.difficulty==3);
    v.suggestion=2;v.suggested_difficulty=3;
    frame("Reset both choices");
    CHECK(f.withdrawals==2);
    v.suggestion=0;
    frame("Normal");
    frame("Accept host proposal");
    CHECK(f.routes==5 && f.act==1 && f.difficulty==3);
    v.phase=RoutePhase::Accepted;
    frame("Withdraw acceptance");
    CHECK(f.withdrawals==3);
    v.phase=RoutePhase::Locking;
    frame("Withdraw acceptance");
    frame("Suggest · The Desert");
    CHECK(f.routes==5 && f.withdrawals==3);
    // Two direct starts are handled automatically, even while locking.
    v.phase=RoutePhase::Proposed;
    v.local_mask=v.peer_mask=1;
    v.difficulty=0;
    frame("Accept · The Alley");
    v.guest=false;
    frame("Withdraw proposal");
    CHECK(f.routes==5 && f.withdrawals==3);
    // A different run cannot inherit a previous difficulty or confirmation.
    v.run=12;v.round=0;v.guest=false;v.act=0;v.difficulty=0;v.local_mask=7;v.peer_mask=1;
    v.phase=RoutePhase::Editing;
    f.zh=true;
    frame("困难");
    frame("提议 · 小巷");
    CHECK(f.routes==6 && f.act==1 && f.difficulty==0);
    f.pinned_hint=true;
    CHECK(frame("",true)=="共同选路" && !f.pinned_hint);
    f.inside=false;
    io.AddMouseButtonEvent(0,true);
    CHECK(frame()=="共同选路" && modal());
    io.AddMouseButtonEvent(0,false);
    f.inside=true;
    CHECK(frame("",true)=="取消本次出发？" && modal());
    frame("确认取消双方出发",false,.01f);
    CHECK(!f.cancellations);
    CHECK(frame("",true)=="共同选路" && !f.disconnects);
    frame("取消本次出发…");
    CHECK(frame("确认取消双方出发")=="取消本次出发？" && f.cancellations==1);
    v.phase=RoutePhase::Agreed;v.act=1;
    frame();
    CHECK(f.note.find("小巷 · 普通")!=std::string::npos);
    f.zh=false;
    CHECK(frame()=="Party" && !modal() && !hit(1260,708));
    CHECK(f.note.find("The Alley · Normal")!=std::string::npos);
    f.isolated=true;
    CHECK(frame().empty() && !hit(103,104)); // backpack still open
    f.safe=true;
    CHECK(frame()=="Assembling" && !modal() && hit(20,220));
    f.run.abort();
    f.ready=false;
    CHECK(frame("Open")=="Party");
    CHECK(frame("Leave")=="Our party");
    CHECK(frame("Disconnect")=="Leave the party?" && f.disconnects==1);

    // A shared campaign has no private home and can lose its socket mid-run.
    f.pending=f.connected=f.isolated=false;
    f.run={};
    observe_button(f.play);
    CHECK(frame("Open")=="Multiplayer");
    observe_button(f.play);
    frame("Host's save");
    observe_button(f.play);
    frame("Create");
    CHECK(!f.own && f.creates==2 && f.plays==1);
    f.pending=false;
    f.ready=f.connected=true;
    CHECK(frame()=="Party");
    f.ready=f.connected=false;
    CHECK(frame("Open")=="Rejoin");
    CHECK(frame()=="Play together" && f.disconnects==1 && f.creates==2);
    ImGui::DestroyContext();
}
