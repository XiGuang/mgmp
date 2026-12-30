// Game-thread only. Two detached CatData instances back native CatParts.
// No HouseCat, registry insertion, drag target, save write or pixel transfer.
#include "mgmp_ui.h"
#include "mgmp_partner_view.h"
#include "mgmp_expedition.h"
#include "mgmp_gameui.h"
#include "mgmp_item_text.h"
#include "mgmp_catsync.h"
#include "mgmp_house_internal.h"
#include "mgmp_session.h"
#include "mgmp_leave.h"
#include "mgmp_savefile.h"
#include "mgmp_rng.h"
#include "mgmp_log.h"
#include <windows.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

namespace mgmp {
namespace {
using namespace expedition;
struct Display {
    struct alignas(16) Resident {
        uint8_t data[kCatData_Size]{};
        bool created=false;
    };
    using Residents=std::array<Resident,2>;
    std::unique_ptr<Residents> cats;
    struct Retired {GameUiOverlay scene;std::unique_ptr<Residents> cats;};
    std::vector<Retired> retired;
    GameUiOverlay active{};
    unsigned serial=0;
    float seat_x[2]{},seat_y[2]{};
    GameUiCat art[2]{};
    GameUiLabel labels[2]{};
    GameUiClip collars[2]{},gear[2][5]{};
    PartnerTargets targets{};
    std::string tips[2][5]{};
    PartnerScene layout=PartnerScene::Home;
    uint64_t run=0,revision=0,refresh=0;
    bool shown=true;
} panel;

// Component construction and idle selection must not advance the sim stream.
struct RngScope {
    uint64_t* live=rng_global_stream();
    uint64_t state[4]{};
    RngScope(){if (live) std::memcpy(state,live,sizeof(state));}
    ~RngScope(){if (live) std::memcpy(live,state,sizeof(state));}
};
bool lifetime(house_detail::FnVoidPtr fn,void* cat) {
    if (!fn) return false;
    __try {fn(cat);return true;} __except(EXCEPTION_EXECUTE_HANDLER){return false;}
}
void close_cards() {
    if (!panel.active.open) return;
    panel.targets={};
    for (auto& row:panel.tips) for (auto& text:row) text.clear();
    panel.retired.push_back({panel.active,std::move(panel.cats)});
    if (gameui_is_alive(panel.active)) gameui_close(panel.active);
    panel.active={};
    panel.revision=0;
}
void collect_cards() {
    // CatParts holds a raw reference. Each generation owns its own pair
    // until its exact native scene is gone, including across a house reload.
    for (auto it=panel.retired.begin();it!=panel.retired.end();) {
        if (gameui_attached(it->scene)) {++it;continue;}
        RngScope rng;
        for (auto& cat:*it->cats) if (cat.created) lifetime(house_detail::g.cat_dtor,cat.data);
        it=panel.retired.erase(it);
    }
}
void place() {
    for (int i=0;i<2;++i) {
        if (!panel.art[i].transform) continue;
        const auto p=partner_seat(panel.layout,i,box().remote().cats[1].key!=0,
                                  panel.seat_x[i]*1280.,panel.seat_y[i]*720.);
        auto& target=panel.targets[i];
        target.seat=p;
        target.visible=true;
        gameui_set_pos(panel.art[i].transform,p.x,p.y,0);
        // HouseNametag.catname is centred about 60 units above its origin.
        if (panel.labels[i].transform)
            gameui_set_pos(panel.labels[i].transform,p.x,p.y-95.*p.scale-7.+60.*.78,0);
        target.collar=panel.collars[i].transform!=nullptr;
        if (target.collar)
            gameui_set_pos(panel.collars[i].transform,p.collar_x(i),p.collar_y(),0);
        const int n=target.count;
        for (int j=0;j<n;++j)
            gameui_set_pos(panel.gear[i][j].transform,p.icon_x(j,n),p.icon_y(),0);
    }
}
std::string equipment_tip(void* data,int slot) {
    wchar_t text[1024]{};
    if (!gameui_equipped_tip(data,slot,text,1024)) return {};
    // The native language follows the game, independent of the mod language.
    // Never display truncated UTF-16, unresolved placeholders or markup.
    bool zh=false;
    for (auto* p=text;*p;++p) {
        if ((*p<32 && *p!='\r' && *p!='\n' && *p!='\t') || *p==0xfffd || *p=='{' || *p=='}')
            return {};
        if (*p>=0x3400 && *p<=0x9fff) zh=true;
    }
    char utf8[3072]{};
    if (!WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,text,-1,utf8,sizeof(utf8),nullptr,nullptr))
        return {};
    auto plain=ItemText::plain(utf8,zh);
    if (plain.find_first_of("[]")!=std::string::npos || plain.find_first_not_of(" \t")==std::string::npos)
        return {};
    return plain;
}
bool show(int i,PartnerCard& card) {
    auto& cat=(*panel.cats)[i];
    if (!house_detail::g.cat_dtor || !lifetime(house_detail::g.cat_ctor,cat.data)) return false;
    cat.created=true;
    if (!catsync_unpack_display(cat.data,card.raw.data(),uint32_t(card.raw.size()))) return false;
    auto& overlay=panel.active;
    auto& icon=panel.art[i];
    const bool home=panel.layout==PartnerScene::Home;
    const auto seat=partner_seat(panel.layout,i,true,640,360);
    if (!gameui_add_cat(overlay,cat.data,0,0,seat.scale,22,icon) || !icon.transform) return false;
    const bool has_job=!card.job.empty() && card.job.size()<40 &&
        card.job.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_")==std::string::npos;
    if (home) {
        if (!gameui_goto_label(icon.renderer,nullptr,"sitAndSmileF"))
            gameui_goto_label(icon.renderer,nullptr,"idleF");
    } else if (has_job) {
        const auto anim=std::string(card.job=="Medic"?"Healer":card.job)+"IdleF";
        if (!gameui_goto_label(icon.renderer,nullptr,anim.c_str()))
            gameui_goto_label(icon.renderer,nullptr,"idleF");
    }
    wchar_t name[132]{};
    // A focus marker remains readable even when both name colours look alike.
    if (card.focused) {name[0]=L'>';name[1]=L' ';}
    const int offset=card.focused?2:0;
    MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,card.name.c_str(),-1,name+offset,132-offset);
    const auto colour=card.focused?GameUiColor{1,.77f,.25f,1}:GameUiColor{.5f,.93f,1,1};
    gameui_add_label(overlay,name,0,0,.78,25,colour,panel.labels[i]);
    for (int slot=0;slot<5;++slot)
        if (card.slots[slot]) panel.tips[i][slot]=equipment_tip(cat.data,slot);
    if (!home) {
        auto& collar=panel.collars[i];
        if (gameui_add_clip(overlay,"ClassCollar",0,0,.2,.2,26,1.,collar) &&
            !gameui_goto_label(collar.renderer,nullptr,has_job?card.job.c_str():"Colorless") &&
            !gameui_goto_label(collar.renderer,nullptr,"Unknown"))
            gameui_goto_frame(collar.renderer,nullptr,0);
        // Same order as the equipment rack, with no empty placeholder buttons.
        for (int slot:{3,0,1,2,4}) {
            if (!card.slots[slot]) continue;
            auto& target=panel.targets[i];
            auto& item=panel.gear[i][target.count];
            if (gameui_add_equipped_icon(overlay,cat.data,slot,.16,item) && item.transform)
                target.slots[target.count++]=slot;
            else log_line("BOX","partner item icon missing cat=%d slot=%d",i,slot);
        }
    }
    return true;
}
// Input and ImGui only read our projection. Creation, transition detection,
// engine calls and all access to detached residents stay in ui_partner_tick.
bool current_cards() {
    if (!panel.shown || !panel.active.open || !session_native_box() || savefile_switching() ||
        panel.run!=trip().id() || panel.revision!=box().display_revision()) return false;
    return panel.layout==PartnerScene::Home
        ? trip().stage()==Stage::Local && !box().together()
        : trip().stage()==Stage::Prep && !(box().packed(false) && box().packed(true));
}
}

expedition::PartnerHit expedition::partner_hit(float x,float y,float w,float h) {
    return current_cards()?partner_hit_at(panel.targets,x,y,w,h):PartnerHit{};
}
std::string expedition::partner_tip(int index,int slot) {
    if (index<0 || index>=2 || slot<0 || slot>=5 || !current_cards() ||
        !panel.targets[index].visible) return {};
    return panel.tips[index][slot];
}

bool ui_partner_visible() {return current_cards();}
bool& ui_show_partner() { return panel.shown; }
void ui_partner_tick() {
    collect_cards();
    const auto& t=trip();
    const bool home=t.stage()==Stage::Local;
    if (!session_native_box() || !t.id() || !box().remote().cats[0].key) {close_cards();return;}
    // The faster player can still see the other player's equipment changes
    // while waiting on a private start. Close before any joint reload.
    // Storage and class scenes can remain attached under a newer scene. Never
    // leave a hit target in a suspended selector or a dying scene's position.
    PartnerScene layout=home?PartnerScene::Home:PartnerScene::Waiting;
    bool preparing=false;
    if (t.stage()==Stage::Prep) {
        bool suspended=false;
        if (box().packed(false)) preparing=!box().packed(true) && house_box_map();
        else if (leave_find_scene("ActSelection",nullptr,&suspended)) preparing=!suspended;
        else if (leave_find_scene("StorageItems",nullptr,&suspended)) {
            preparing=!suspended;
            layout=PartnerScene::Equipment;
        } else if (leave_find_scene("ClassChooser",nullptr,&suspended)) {
            preparing=!suspended;
            layout=PartnerScene::Collar;
        }
    }
    const bool switching=savefile_switching();
    const bool moving=house_detail::has_active_transition();
    if (!panel.shown || switching || moving ||
        !(home ? !box().together() && house_box_home() : preparing)) {
        // A missing model can be a local scene gate even when packets arrived.
        // Record long waits without logging the identity of either player.
        static uint64_t next_log=0;
        const auto now=GetTickCount64();
        if (t.stage()==Stage::Prep && !box().packed(false) && now>=next_log) {
            log_line("BOX","partner prep waiting shown=%d switching=%d transition=%d chooser=%d retired=%zu",
                     panel.shown,switching,moving,preparing,panel.retired.size());
            next_log=now+5000;
        }
        close_cards();return;
    }
    if (home && !house_box_free_seats(panel.seat_x,panel.seat_y)) {
        static uint64_t warned=0;
        if (warned!=t.id()) {
            log_line("BOX","waiting for two native empty seats, retaining roster");
            warned=t.id();
        }
        close_cards();return;
    }
    const auto revision=box().display_revision();
    if (panel.active.open) {
        if (panel.layout!=layout || panel.run!=t.id() || panel.revision!=revision || !gameui_is_alive(panel.active)) {
            close_cards(); return;
        }
        if (home) place();
        return;
    }
    auto now=GetTickCount64();
    if (now<panel.refresh || !gameui_available()) return;
    panel.refresh=now+180;
    RngScope rng;
    if (panel.retired.size()>=4) {
        log_line("BOX","waiting for deferred partner scene destruction");
        panel.refresh=now+3000;return;
    }
    char scene[32]{};
    sprintf_s(scene,"MGMP_Pair_%u",++panel.serial);
    if (!gameui_open(panel.active,scene,999970.,false)) {panel.refresh=now+3000;return;}
    panel.cats=std::make_unique<Display::Residents>();
    panel.run=t.id();panel.revision=revision;panel.layout=layout;
    for (int i=0;i<2;++i) {
        panel.art[i]={};panel.collars[i]={};panel.labels[i]={};
        for (auto& item:panel.gear[i]) item={};
        if (!box().remote().cats[i].key) continue;
        PartnerCard card;
        if (!partner_card(box(),i,card) || !show(i,card)) {
            log_line("BOX","native partner visual unavailable, retaining roster");
            panel.refresh=now+3000;close_cards();return;
        }
    }
    place();
    log_line("BOX","native partner visuals stage=%u layout=%u revision=%llu cats=%d icons=%d/%d",
             unsigned(t.stage()),unsigned(layout),revision,box().remote().cats[1].key?2:1,
             panel.targets[0].count,panel.targets[1].count);
}
} // namespace mgmp
