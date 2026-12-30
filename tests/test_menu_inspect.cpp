// Headless production paper and tooltips. Only the native hit, item strings
// and session globals are supplied here. Both Box instances process real wire data.
#include "mgmp_menu_inspect.h"
#include "mgmp_menu_skin.h"
#include "mgmp_menu.h"
#include "mgmp_partner_view.h"
#include "mgmp_expedition.h"
#include "expedition_fixtures.h"
#include "imgui_internal.h"

using namespace mgmp;
using namespace mgmp::menu;
using namespace fixture;

namespace {
Box host,peer;
Trip run;
PartnerTargets targets{};
bool native_tip=false;
bool zh=false;
enum class PageView { Hover, Party, Waiting };
ImVec2 first{};

Bytes pet(const char* item) {
    // Replace the padding before the five equipment slots in fixture::cat
    // with a v19 profile, keeping the same persistent identity and trailer.
    Bytes raw,result;
    CHECK(preview_raw(cat(201,10,1,0,item),201,raw));
    Bytes body(8+4+64+12+288+8+8,0); // tag, appearance, voice
    for (int i=0;i<21;++i) append(body,i<7 ? i+4 : i==10 ? 2 : i==17 ? -1 : 0);
    str(body,"none");
    append(body,17);
    body.resize(body.size()+10); // alive, no stat modifiers
    for (const auto* key:{"Move","Attack","Bolt","","","","","","",""}) str(body,key);
    for (const auto* key:{"Focus","None","None","None"}) {str(body,key);append(body,2);}
    raw.erase(raw.begin()+48,raw.begin()+735);
    raw.insert(raw.begin()+48,body.begin(),body.end());
    CHECK(preview_record(raw,result));
    return result;
}

std::string frame(PageView page=PageView::Hover,bool escape=false) {
    ImGui::NewFrame();
    ImGui::LogToBuffer(); // check the rendered strings without using the OS clipboard
    if (page==PageView::Hover) inspect_hover(escape);
    if (page==PageView::Waiting) draw_waiting_roster();
    if (page==PageView::Party) {
        skin::begin("##party","Party",934,656,false);
        first=ImGui::GetCursorScreenPos();
        first.x+=ImGui::GetContentRegionAvail().x/8;
        first.y+=ImGui::GetFontSize()+50;
        draw_roster();
        skin::end();
    }
    std::string text=ImGui::GetCurrentContext()->LogBuffer.c_str();
    ImGui::LogFinish();
    ImGui::EndFrame();
    return text;
}
}

namespace mgmp::expedition {
const Box& box(){return host;}
const Trip& trip(){return run;}
PartnerHit partner_hit(float x,float y,float w,float h){return partner_hit_at(targets,x,y,w,h);}
std::string partner_tip(int index,int slot){return native_tip && index==0 && slot==2?"Instance effect":"";}
}
namespace mgmp::menu {
const char* tr(const char* en,const char* cn){return zh?cn:en;}
bool chinese(){return zh;}
const ItemText& catalog(){
    static const auto db=[]{
        ItemText t;
        CHECK(t.csv("KEY,en,zh-cn\nABILITY_BOLT_NAME,Bolt,闪电\nABILITY_BOLT_DESC,Stun a target,击晕目标\n"
            "PASSIVE_FOCUS_NAME,Focus,专注\nPASSIVE_FOCUS_DESC,Old effect,原效果\n"
            "PASSIVE_FOCUS2_DESC,Promoted effect,升级效果\n"));
        t.definitions("Mage { stat_mods { int 2 } }",true);
        t.definitions("Scarf { int 1 }");
        return t;
    }();
    return db;
}
std::string loot_label(const Item& item){return item.name;}
std::string item_description(const std::string& name){return name+" effect";}
std::string party_note(){return "Waiting for both maps";}
}

int main() {
    ImGui::CreateContext();
    auto& io=ImGui::GetIO();
    io.IniFilename=io.LogFilename=nullptr;
    io.DisplaySize={1280,720};
    io.BackendFlags|=ImGuiBackendFlags_RendererHasTextures;
    io.Fonts->AddFontDefault();
    run.begin(false,301);
    host.begin(false,301); peer.begin(true,301);
    ExpeditionMsg msg{};
    Bytes wire;
    Pair mine{Cat{1,cat(101,10,1,0,"Local")},Cat{2,cat(102,10)}};
    Pair theirs{Cat{1,pet("Bell")},Cat{2,cat(202,10)}};
    CHECK(host.change(mine,12,msg,wire) && peer.receive(msg));
    CHECK(peer.change(theirs,14,msg,wire) && host.receive(msg));
    CHECK(host.ready(msg) && peer.receive(msg) && peer.ready(msg) && host.receive(msg));
    HousePrepMsg pm{};
    pm.stage=uint8_t(PrepStage::ClassChooser);
    pm.count=2;pm.focused_cat_id=1;
    pm.cats[0].cat_id=1;pm.cats[1].cat_id=2;
    strcpy_s(pm.cats[0].cat_class,"Mage");
    CHECK(peer.preview(pm,msg,wire,theirs) && host.receive(msg));
    auto& target=targets[0];
    target.visible=true;
    target.seat=partner_seat(PartnerScene::Collar,0,true);
    io.AddMousePosEvent(float(target.seat.x),float(target.seat.y-10));
    frame();
    auto text=frame();
    CHECK(!inspection_pinned() && inspection_hit(io.MousePos.x,io.MousePos.y));
    CHECK(text.find("Mage")!=text.npos && text.find("Bolt")!=text.npos && text.find("Focus")!=text.npos);
    CHECK(text.find("Bell effect")!=text.npos);
    io.AddMouseButtonEvent(0,true);frame();
    io.AddMouseButtonEvent(0,false);frame();
    io.AddMousePosEvent(1,1);
    CHECK(frame().find("Bell effect")!=text.npos && inspection_pinned());

    pm.stage=uint8_t(PrepStage::StorageItems);
    theirs[0].record=pet("Scarf");
    CHECK(peer.preview(pm,msg,wire,theirs) && host.receive(msg));
    CatSheet sheet;
    CHECK(sheet.read(host,true,0) && sheet.detailed && sheet.focused);
    CHECK(sheet.profile.hp==17 && sheet.profile.base[3]==7 && sheet.fixed_bonus(catalog())[3]==3);
    CHECK(sheet.profile.growth[3]==2 && sheet.profile.injury[3]==-1);
    auto mods=sheet.modifiers(catalog());
    CHECK(mods.known_job && mods.job[3]==2 && mods.known_item[2] && mods.items[2][3]==1);
    for (auto& item:sheet.gear) item=sheet.gear[2];
    mods=sheet.modifiers(catalog());
    CHECK(mods.total[3]==7);
    for (int i=0;i<5;++i) CHECK(mods.known_item[i] && mods.items[i][3]==1);
    sheet.gear[0].name="Unknown";
    CHECK(!sheet.modifiers(catalog()).known_item[0] && sheet.fixed_bonus(catalog())[3]==6);
    CHECK(frame().find("Scarf effect")!=text.npos);
    native_tip=true;
    CHECK(frame().find("Instance effect")!=text.npos);

    // The stat note lists the contributing class and equipment from this
    // preview, stays visible away from the source on click, and closes first.
    const auto* pinned=ImGui::FindWindowByName("##partner-details");
    CHECK(pinned && pinned->Active);
    io.AddMousePosEvent(pinned->Pos.x+pinned->Size.x*.5f,pinned->Pos.y+86);
    frame();text=frame();
    CHECK(text.find("Growth")!=text.npos && text.find("Injuries")!=text.npos);
    CHECK(text.find("Class · Mage")!=text.npos && text.find("Neck · Scarf")!=text.npos);
    io.AddMouseButtonEvent(0,true);frame();
    io.AddMouseButtonEvent(0,false);frame();
    io.AddMousePosEvent(1,1);
    CHECK(frame().find("Growth")!=text.npos);
    CHECK(frame(PageView::Hover,true).find("Growth")==text.npos && inspection_pinned());

    // The passive is one line above the move and attack entries.
    CHECK(text.find("Move")!=text.npos && text.find("Attack")!=text.npos);
    io.AddMousePosEvent(pinned->Pos.x+113,pinned->Pos.y+pinned->Size.y-45);
    frame();text=frame();
    CHECK(text.find("Promoted effect")!=text.npos && text.find("Old effect")==text.npos);
    io.AddMouseButtonEvent(0,true);frame();
    io.AddMouseButtonEvent(0,false);frame();
    io.AddMousePosEvent(1,1);
    zh=true;
    CHECK(frame().find("升级效果")!=text.npos);
    zh=false;
    strcpy_s(pm.cats[0].eq_summary,"Unverified kit");
    CHECK(peer.preview(pm,msg,wire) && host.receive(msg));
    text=frame();
    CHECK(text.find("Unverified kit")!=text.npos && text.find("Instance effect")==text.npos);
    CHECK(text.find("Promoted effect")==text.npos && text.find("Focus")==text.npos);
    CHECK(sheet.read(host,true,0) && sheet.stale && !sheet.detailed && sheet.gear[2].empty());
    frame(PageView::Hover,true);
    CHECK(!inspection_pinned() && !inspection_hit(1,1));

    // The final loadout replaces the incomplete preview. Selecting the local
    // card must never resolve the peer's item with the same local cat ID.
    native_tip=false;
    CHECK(peer.prepare({theirs,14,"alley",{}},msg,wire) && host.receive(msg));
    for (int i=0;i<12;++i) frame(PageView::Party);
    CHECK(frame(PageView::Party).find("Scarf effect")!=text.npos);
    io.AddMousePosEvent(first.x,first.y+140);frame(PageView::Party);
    CHECK(frame(PageView::Party).find("Growth")!=text.npos);
    io.AddMouseButtonEvent(0,true);frame(PageView::Party);
    io.AddMouseButtonEvent(0,false);frame(PageView::Party);
    CHECK(dismiss_roster_hint());
    CHECK(!dismiss_roster_hint() && frame(PageView::Party).find("Growth")==text.npos);
    io.AddMousePosEvent(first.x,first.y);frame(PageView::Party);
    io.AddMouseButtonEvent(0,true);frame(PageView::Party);
    io.AddMouseButtonEvent(0,false);frame(PageView::Party);
    CHECK(frame(PageView::Party).find("Local effect")!=text.npos);
    CHECK(host.prepare({mine,12,"alley",{}},msg,wire) && peer.receive(msg));
    frame(PageView::Waiting);
    CHECK(frame(PageView::Waiting).find("Local effect")!=text.npos);
    CHECK(host.local().cats[0].record==mine[0].record && host.remote().cats[0].record==pet("Bell"));
    ImGui::DestroyContext();
}
