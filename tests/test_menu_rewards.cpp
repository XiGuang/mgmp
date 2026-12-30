// Exercise the real return book in a headless ImGui frame. The skin supplies
// named button presses; the draft row itself receives real ImGui mouse events.
#include "mgmp_menu.h"
#include "mgmp_menu_skin.h"
#include "mgmp_item_text.h"
#include "mgmp_config.h"
#include "mgmp_continuity.h"
#include "mgmp_expedition.h"
#include "mgmp_net.h"
#include "mgmp_session.h"
#include "imgui_internal.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>

using namespace mgmp;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr,"rewards failure %d: %s\n",__LINE__,#x); std::exit(1); } } while (0)

namespace {
struct Fixture {
    expedition::Trip run;
    bool pending=false, restored=false, linked=true, inspected=false;
    int picks=0, approvals=0, writes=0, returns=0, exits=0;
    ImVec2 row{};
    ImVec2 tiles[5]{};
    uint32_t expected=0;
    ImVec2 cats[2]{};
    std::string click, page, text;
} f;

std::string frame(const char* click="",bool escape=false,float dt=.4f) {
    f.click=click;
    ImGui::GetIO().DeltaTime=dt;
    ImGui::NewFrame();
    ImGui::LogToBuffer();
    menu::draw_rewards(escape);
    f.text=ImGui::GetCurrentContext()->LogBuffer.c_str();
    ImGui::LogFinish();
    ImGui::EndFrame();
    return f.page;
}
}

namespace mgmp {
const Config& config() { static Config c; return c; }
uint8_t net_peer_count() { return 2; }
bool net_link_active(uint8_t peer) { CHECK(peer==kHostPeer); return f.linked; }
bool session_request_pending() { return false; }
void session_request_disconnect() { ++f.exits; }
namespace continuity {
bool reviewing_from_menu() { return f.restored; }
}
namespace expedition {
const Trip& trip() { return f.run; }
void Trip::begin(bool guest,uint64_t run) {
    guest_=guest; run_=run; stage_=Stage::Prepared;
    for (int i=0;i<4;++i) {
        auto& a=party_.departed[i];
        a.info.identity=party_.identities[i]=uint64_t(100+i);
        a.info.job="Mage";
        a.info.name=i<2?"Host##cat":"Guest##cat";
        a.info.level=1;
        a.profile.base[2]=4;
        a.profile.passive[0]="Focus";
        a.profile.passive_rank[0]=1;
        a.profile.active={"Jump","Spin","",""};
        a.detailed=true;
        party_.cats[i]=a.info;
        if (i==1) continue;
        auto& b=result_.arrived[i];
        b=a;
        b.info.level=4;
        b.profile.growth[2]=i+1;
        b.profile.injury[2]=-1;
        b.profile.passive_rank[0]=2;
        std::swap(b.profile.active[0],b.profile.active[1]);
        b.detailed=i!=3;
    }
    result_.choices.push_back({Item{"Apple",{}},-1});
    if (run==43) {
        result_.choices.clear();
        for (uint8_t i=0;i<5;++i)
            result_.choices.push_back({Item{"Duplicate",{i}},i<2?int(1-i):-1});
        picked_=2;
    }
    result_.worn.push_back({Item{"Boots",{}},0,1});
    result_.debits.push_back({0,1,1,Item{"Soup",{1}},{}});
}
bool Trip::acknowledge(const ExpeditionMsg& m) {
    switch (m.op) {
    case Op::ReviewOpen: stage_=Stage::Review; break;
    case Op::Delivered: result_.choices[0].owner=1; ++picked_; ++final_hash_; break;
    case Op::Approve: remote_approved_=true; break;
    case Op::Applied: remote_applied_=true; break;
    default: return false;
    }
    f.pending=false;
    return true;
}
bool Trip::approve(ExpeditionMsg&) { return approved_=true; }
const char* Trip::apply() { stage_=Stage::Applied; return nullptr; }
bool status_is_error() { return false; }
const char* status() { return ""; }
bool awaiting_delivery() { return f.pending; }
bool ready_to_write() { return trip().can_apply() && !f.pending; }
void request_pick(uint32_t index) { CHECK(index==f.expected); ++f.picks; f.pending=true; }
void request_approval() { ++f.approvals; ExpeditionMsg m; f.run.approve(m); f.pending=true; }
void request_apply() { ++f.writes; f.run.apply(); f.pending=true; }
void back_home() { ++f.returns; }
}
namespace menu {
const char* tr(const char* en,const char*) {
    for (int col=0;col<2;++col) if (!std::strcmp(en,col?"Partner's cats":"My cats"))
        f.cats[col]=ImGui::GetCursorScreenPos();
    return en;
}
bool chinese(){return false;}
const ItemText& catalog() {
    static const auto t=[] {
        ItemText db;
        db.text["PASSIVEFOCUSNAME"]={"Concentration",""};
        return db;
    }();
    return t;
}
const char* problem(const char* s) { return s; }
std::string loot_label(const expedition::Item& item) {
    f.row=ImGui::GetCursorScreenPos();
    if (item.name=="Duplicate" && item.bytes[0]<5 && !f.tiles[item.bytes[0]].x)
        f.tiles[item.bytes[0]]=f.row;
    return item.name;
}
std::string item_description(const std::string& name) { f.inspected=true; return name; }
namespace skin {
float scale() { return 1; }
void item_stamp(float,float,float,int) {}
void begin(const char* id,const char* title,float w,float h,bool) {
    f.page=title;
    ImGui::SetNextWindowPos({40,40});
    ImGui::SetNextWindowSize({w,h});
    ImGui::Begin(id);
}
void end() { ImGui::End(); }
bool button(const char* label,Style,float,float) { ImGui::Dummy({80,20}); return f.click==label; }
bool close_button() { return f.click=="Close"; }
void center(const char*) {}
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
    auto ack=[](ExpeditionOp op) { ExpeditionMsg m; m.op=op; CHECK(f.run.acknowledge(m)); };
    f.run.begin(true,42);
    CHECK(frame()=="Return together");
    ack(ExpeditionOp::ReviewOpen);
    frame();frame();
    auto saw=[](const char* s){ return f.text.find(s)!=std::string::npos; };
    CHECK(saw("Guest##cat") && saw("Growth +3") && saw("Injury modifier -1"));
    CHECK(saw("Concentration +1") && !saw("Jump")); // slot movement alone is not growth
    auto choose=[&](int col,int row) {
        const auto p=f.cats[col];
        io.AddMousePosEvent(p.x+8,p.y+ImGui::GetTextLineHeightWithSpacing()+8+
                           row*(ImGui::GetTextLineHeightWithSpacing()+8));
        io.AddMouseButtonEvent(0,true); frame();
        io.AddMouseButtonEvent(0,false); frame();
        frame();
    };
    choose(1,0);
    CHECK(saw("Host##cat") && saw("Growth +1") && !saw("Growth +3"));
    choose(1,1);
    CHECK(saw("Original cat retained") && !saw("Growth +1"));
    choose(0,1);
    CHECK(saw("comparison unavailable") && !saw("Concentration"));
    CHECK(!f.picks && !f.approvals && !f.writes);
    CHECK(frame("Go to draft").find("Rewards")!=std::string::npos);
    CHECK(frame()=="Take turns picking");
    frame("Pick this item");
    CHECK(!f.picks && !f.inspected);
    io.AddMousePosEvent(f.row.x+8,f.row.y+4);
    io.AddMouseButtonEvent(0,true);
    frame();
    io.AddMouseButtonEvent(0,false);
    frame();
    CHECK(f.inspected && !f.picks);
    frame("Pick this item",false,.01f);
    CHECK(!f.picks);
    frame("Pick this item");
    frame("Pick this item");
    CHECK(f.picks==1 && f.pending);
    ack(ExpeditionOp::Delivered);
    CHECK(frame()=="Review the split");
    CHECK(saw("Draft results") && saw("Apple") && saw("Boots"));
    CHECK(saw("Changes to my carried items") && saw("Soup  ->  Not brought back"));
    frame("Approve split");
    frame("Approve split");
    frame("Back up and apply");
    CHECK(f.approvals==1 && !f.writes);
    ack(ExpeditionOp::Approve);
    const char* save="Save to my slot...";
    const char* apply="Back up and apply";
    frame(save);
    CHECK(frame(apply,false,.01f)=="Save my rewards" && !f.writes);
    CHECK(frame("",true)=="Review the split" && !f.writes);
    frame(save);
    frame();
    f.linked=false;
    frame(apply);
    CHECK(!f.writes);
    f.linked=true;
    frame(apply);
    CHECK(frame(apply)=="Saved locally" && f.writes==1);
    frame("Return to my home");
    CHECK(!f.returns);
    ack(ExpeditionOp::Applied);
    frame("Return to my home");
    frame("Return to my home");
    CHECK(f.returns==1);
    // An interrupted return reopens the same trip with both receipts.
    ImGui::NewFrame(); ImGui::EndFrame();
    f.restored=true;
    frame("Close");
    CHECK(frame("Disconnect")=="Leave co-op?" && !f.exits);
    CHECK(frame("",true)=="Saved locally");
    frame(apply);
    frame("Finish and unlock this slot");
    CHECK(f.returns==2 && f.writes==1 && !f.exits);
    // Two assigned items stay visible in the first row. All five have the
    // same label. Clicking the second column must still send index 3.
    f=Fixture{};
    f.run.begin(true,43);
    ack(ExpeditionOp::ReviewOpen);
    frame();frame();
    CHECK(f.tiles[1].x>f.tiles[0].x && f.tiles[3].y>f.tiles[0].y && f.tiles[4].y>f.tiles[3].y);
    auto select_tile=[&](int i) {
        io.AddMousePosEvent(f.tiles[i].x+12,f.tiles[i].y+12);
        io.AddMouseButtonEvent(0,true);frame();
        io.AddMouseButtonEvent(0,false);frame();
        frame("Pick this item");
    };
    select_tile(1);
    CHECK(!f.picks);
    f.expected=3;
    select_tile(3);
    CHECK(f.picks==1 && f.pending);
    ImGui::DestroyContext();
}
