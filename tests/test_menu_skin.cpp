// Drive the actual paper and lobby with mouse down/up frames. No game, OS
// clipboard, Steam runtime, GL backend or network connection is involved.
#include "mgmp_menu.h"
#include "mgmp_menu_skin.h"
#include "mgmp_config.h"
#include "mgmp_net.h"
#include "mgmp_session.h"
#include "mgmp_steam.h"
#include "imgui.h"
#include "imgui_internal.h"
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <map>
#include <string>

using namespace mgmp;
using namespace mgmp::menu;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr,"menu failure %d: %s\n",__LINE__,#x); std::exit(1); } } while (0)

namespace {
constexpr auto account=steam::room::kIndividual+42;
struct Fixture {
    Lobby lobby{};
    Page target=Page::Home;
    NetRole role=NetRole::None;
    bool busy=false,open=false,title=false,long_names=false;
    unsigned enters=0,closes=0,actions=0,remaining=500;
    uint64_t id=0,attempt=0,invitation=0;
    bool approved=false;
    std::string code,clipboard,submitted,address;
    uint16_t port=0;
    std::vector<steam::room::Request> requests;
    float scroll=0,maximum=0;
} f;
std::map<std::string,ImVec2> positions;
}

// Resolve item positions from ImGui itself. These are the four hooks exposed
// by the vendored ImGui when IMGUI_ENABLE_TEST_ENGINE is set for this test.
void ImGuiTestEngineHook_ItemInfo(ImGuiContext* ctx,ImGuiID id,const char* label,ImGuiItemStatusFlags) {
    if (id && label && ctx->LastItemData.ID==id)
        positions.emplace(label,ctx->LastItemData.Rect.GetCenter());
}
void ImGuiTestEngineHook_ItemAdd(ImGuiContext*,ImGuiID,const ImRect&,const ImGuiLastItemData*) {}
void ImGuiTestEngineHook_Log(ImGuiContext*,const char*,...) {}
const char* ImGuiTestEngine_FindItemDebugLabel(ImGuiContext*,ImGuiID) { return nullptr; }

namespace mgmp {
const Config& config() { static Config c; return c; }
NetRole net_role() { return f.role; }
NetState net_state() { return net_active()?NetState::Connecting:NetState::Idle; }
bool net_active() { return f.role!=NetRole::None; }
bool session_request_pending() { return f.busy; }
bool session_wants_own_cats() { return true; }
const char* session_last_action() { return ""; }
void session_request_join(const char* address,uint16_t port) { ++f.actions; f.address=address; f.port=port; }
void session_request_host(uint16_t port) { ++f.actions; f.port=port; }
void session_request_disconnect() { ++f.actions; }
void session_request_room(const char* code) { ++f.actions; f.submitted=code?code:""; }
void session_request_steam(bool,uint64_t id) { ++f.actions; f.id=id; }
void session_room_decide(uint64_t id,uint64_t epoch,bool approve) {
    ++f.actions; f.id=id; f.attempt=epoch; f.approved=approve;
}
namespace menu {
const char* tr(const char* en,const char*) { return en; }
const char* problem(const char* text) { return text; }
void navigate(Page p) { f.target=p; }
}
namespace steam {
bool active() { return in_room(); }
bool in_room() { return net_active(); }
bool ready() { return false; }
bool room_request_delivered() { return false; }
const char* room_code() { return f.code.c_str(); }
unsigned room_seconds_left() { return f.remaining; }
const std::vector<room::Request>& requests() { return f.requests; }
uint64_t peer_id() { return 0; }
const char* persona(uint64_t) {
    static std::string name(130,'W');
    return f.long_names?name.c_str():"Partner";
}
const char* friends(std::vector<Friend>& list) { list.clear(); return nullptr; }
uint64_t invited_by() { return f.invitation; }
void dismiss_invite() { f.invitation=0; }
bool invite() { ++f.actions; return true; }
unsigned friend_seconds_left() { return 20; }
}
}

namespace {
void frame() {
    positions.clear();
    ImGui::NewFrame();
    if (f.open) {
        const auto id="##paper"+std::to_string(int(f.lobby.page));
        skin::begin(id.c_str(),"Co-op");
        if (skin::close_button()) ++f.closes;
        draw_lobby(f.lobby);
        f.scroll=ImGui::GetScrollY();
        f.maximum=ImGui::GetScrollMaxY();
        skin::end();
    } else {
        if (skin::entry("Co-op",f.title,!f.title)) ++f.enters;
    }
    ImGui::Render();
    CHECK(ImGui::GetDrawData()->TotalVtxCount>0);
}

void show(Page p) {
    f.open=true;
    f.lobby.page=p;
    f.target=Page::Home;
    frame(); frame(); // settle clip rects, scrollbars and window order
}

void press(const char* name) {
    if (!positions.count(name)) std::fprintf(stderr,"missing control %s\n",name);
    CHECK(positions.count(name));
    ImVec2 p=positions.at(name);
    auto& io=ImGui::GetIO();
    io.AddMousePosEvent(p.x,p.y);
    frame();
    io.AddMouseButtonEvent(0,true);
    frame();
}
void release() { ImGui::GetIO().AddMouseButtonEvent(0,false); frame(); }
void click(const char* name) { press(name); release(); }

void run(float width,float height) {
    f={};
    auto& io=ImGui::GetIO();
    io.DisplaySize={width,height};
    io.AddMousePosEvent(0,0);
    for (bool title:{true,false}) {
        f.title=title;
        frame(); frame();
        const ImVec4 box=skin::entry_rect();
        CHECK(box.x>=0 && box.y>=0 && box.z<=width && box.w<=height);
        CHECK(box.x<box.z && box.y<box.w);
        CHECK(title ? box.z<width/2 : box.x>width/2);
        click("##open");
        CHECK(skin::over_entry());
    }
    CHECK(f.enters==2);

    show(Page::Home);
    f.busy=true;
    click("Create room");
    CHECK(f.target==Page::Home);
    f.busy=false;
    click("Create room");
    CHECK(f.target==Page::Create);
    click("Join room");
    CHECK(f.target==Page::Join && f.actions==0);

    show(Page::Join);
    f.clipboard="wrong";
    click("Paste from clipboard");
    click("Request to join");
    CHECK(f.actions==0);
    f.code=steam::room::encode({account,98765,uint16_t(std::time(nullptr)/60+10)});
    f.clipboard=f.code;
    click("Paste from clipboard");
    click("Request to join");
    CHECK(f.target==Page::Waiting && f.submitted==f.code && f.actions==1);

    f.role=NetRole::Host;
    f.clipboard.clear();
    f.requests.push_back({account+1,0x1222333344445555ULL,0});
    show(Page::Waiting);
    click("Copy room code");
    CHECK(f.clipboard==f.code);
    frame();
    f.busy=true;
    click("Approve");
    f.busy=false;
    f.remaining=0;
    click("Approve");
    f.remaining=300;
    CHECK(f.actions==1);
    // During recovery only the original partner can be approved. The host
    // can still decline an unrelated applicant to clear that pending row.
    f.lobby.partner=account;
    click("Approve");
    CHECK(f.actions==1);
    click("Decline");
    CHECK(f.actions==2 && !f.approved && f.id==account+1 && f.attempt==f.requests[0].epoch);
    f.lobby.partner=account+1;
    frame();
    // Even the same applicant with the same low 32 bits is a new request.
    press("Approve");
    f.requests.front().epoch+=1ULL<<32;
    release();
    CHECK(f.actions==2);
    click("Approve");
    CHECK(f.actions==3 && f.approved && f.id==account+1 && f.attempt==f.requests[0].epoch);

    f.lobby.partner=0;
    f.long_names=true;
    for (unsigned i=2;i<=steam::room::kMaxRequests;++i) f.requests.push_back({account+i,i,0});
    frame(); frame();
    CHECK(f.maximum>0 && f.scroll==0);
    io.AddMousePosEvent(width/2,height/2);
    frame();
    io.AddMouseWheelEvent(0,-2);
    frame(); frame();
    CHECK(f.scroll>0);
    click("##dismiss");
    CHECK(f.closes==1 && f.actions==3);
    f.role=NetRole::None;
    f.long_names=false;
    f.invitation=account;
    show(Page::Home);
    click("View Steam invitation");
    CHECK(f.target==Page::Friends && f.actions==3);
    show(Page::Friends);
    click("Accept and join");
    CHECK(f.actions==4 && f.target==Page::Waiting && f.id==account);

    f.invitation=0;
    f.lobby.port=65536;
    show(Page::Direct);
    click("Host");
    CHECK(f.actions==4);
    f.lobby.port=27601;
    frame();
    click("Join host");
    CHECK(f.actions==4); // no address
    click("Host");
    CHECK(f.actions==5 && f.port==27601 && f.target==Page::Waiting);
    strcpy_s(f.lobby.addr,"localhost");
    f.lobby.port=27602;
    show(Page::Direct);
    click("Join host");
    CHECK(f.actions==6 && f.address=="localhost" && f.port==27602 && f.target==Page::Waiting);
}
}

int main() {
    IMGUI_CHECKVERSION();
    auto* ctx=ImGui::CreateContext();
    ctx->TestEngineHookItems=true;
    auto& io=ImGui::GetIO();
    io.IniFilename=io.LogFilename=nullptr;
    io.BackendFlags|=ImGuiBackendFlags_RendererHasTextures;
    io.Fonts->AddFontDefault();
    auto& platform=ImGui::GetPlatformIO();
    platform.Platform_GetClipboardTextFn=[](ImGuiContext*) { return f.clipboard.c_str(); };
    platform.Platform_SetClipboardTextFn=[](ImGuiContext*,const char* s) { f.clipboard=s; };
    run(1280,720);
    run(2560,1080);
    run(1024,768);
    ImGui::DestroyContext(ctx);
}
