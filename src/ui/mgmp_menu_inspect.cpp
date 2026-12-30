// Inspect data copied by Box, never a live CatData or inventory pointer.
#include "mgmp_menu_inspect.h"
#include "mgmp_menu.h"
#include "mgmp_menu_skin.h"
#include "mgmp_partner_view.h"
#include "mgmp_expedition.h"
#include "mgmp_route_label.h"
#include "imgui.h"
#include <algorithm>

namespace mgmp::menu {
namespace {
using namespace expedition;
constexpr ImU32 ink=IM_COL32(54,35,25,255), paper=IM_COL32(255,241,204,255);
constexpr ImU32 rust=IM_COL32(143,49,32,255), teal=IM_COL32(28,88,76,255);
constexpr ImU32 line=IM_COL32(155,116,74,210);

// Position within the current sheet, never a pointer into the preview.
// 0..6 are stats, 7..10 actives, 11..12 passives, 13..14 mutations,
// 15..16 basic actions and 17..20 inherited entries.
struct Hint {
    int held=-1,hover=-1,ignore=-1,frame=-1;
    ImVec4 bounds{};
    bool dismiss() {
        const bool had=held>=0;
        ignore=hover;held=-1;bounds={};
        return had;
    }
    void begin(const CatSheet& c) {
        if (!c.detailed || frame+1!=ImGui::GetFrameCount()) *this={};
        frame=ImGui::GetFrameCount();
        hover=-1;
        bounds={};
    }
    bool target(int i) {
        if (ImGui::IsItemHovered() && !ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
            hover=i;
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                if (held==i) dismiss();
                else {held=i;ignore=-1;}
            }
        }
        return held==i || (hover==i && i!=ignore);
    }
    int current() {
        if (hover!=ignore) ignore=-1;
        if (hover<0 && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) dismiss();
        return hover!=ignore?hover:held;
    }
};

struct View {
    uint64_t run=0, revision=0, pinned_id=0;
    CatSheet cats[4];
    int chosen=-1,slot=0,pin=-1,pin_slot=0;
    ImVec2 screen{};
    ImVec4 card{};
    Hint roster_hint,pin_hint;
    bool right=true;
    void update() {
        const auto& b=box();
        const auto current=trip().id();
        if (current==run && revision==b.sheet_revision()) return;
        if (current!=run) {*this={};run=current;}
        revision=b.sheet_revision();
        const auto last=chosen<0?0:cats[chosen].info.identity;
        for (int i=0;i<4;++i) cats[i].read(b,i>=2,i%2);
        if (pin>=0 && cats[pin].info.identity!=pinned_id) {pin=-1;pin_hint={};}
        if (chosen<0 || !last || cats[chosen].info.identity!=last) {
            roster_hint={};
            chosen=-1;
            for (int i:{2,3,0,1}) if (cats[i].info.identity) {
                chosen=i;slot=cats[i].initial_slot();break;
            }
        }
    }
} view;

std::string job(const CatSheet& c) {
    return catalog().term("CATCLASS",c.info.job,chinese());
}
const char* trait(int i) {
    const char* en[]={"STR","DEX","CON","INT","SPD","CHA","LCK"};
    const char* zh[]={"力量","敏捷","体质","智力","速度","魅力","幸运"};
    return tr(en[i],zh[i]);
}
const char* slot_name(int i) {
    const char* en[]={"Head","Face","Neck","Weapon","Charm"};
    const char* zh[]={"头部","脸部","颈部","武器","饰品"};
    return tr(en[i],zh[i]);
}
std::string life(const CatSheet& c) {
    if (!c.detailed) return {};
    if (c.profile.full_hp()) return tr("Full HP","满血");
    return std::string(tr("HP ","生命 "))+std::to_string(c.profile.hp);
}

// No ImGui ID or formatting directives are derived from a cat or item name.
void label(const std::string& text, ImVec2 p,float width,ImU32 color,bool centered=false) {
    auto* dl=ImGui::GetWindowDrawList();
    const float size=ImGui::GetFontSize();
    const float used=ImGui::CalcTextSize(text.c_str()).x;
    const ImVec4 clip(p.x,p.y,p.x+width,p.y+size+2);
    if (centered && used<width) p.x+=(width-used)*.5f;
    dl->AddText(ImGui::GetFont(),size,p,color,text.c_str(),nullptr,0,&clip);
}

std::string signed_value(int value) {
    return (value>0?"+":"")+std::to_string(value);
}

void attributes(const CatSheet& c,Hint& hint) {
    hint.begin(c);
    if (!c.detailed) {
        ImGui::TextWrapped("%s",c.stale?tr("Waiting for a full update.","等待最新猫咪记录…"):
            tr("Detailed stats unavailable.","暂无详细属性。"));
        return;
    }
    const auto extra=c.fixed_bonus(catalog());
    const float w=std::max(1.f,ImGui::GetContentRegionAvail().x/7.f);
    const float h=ImGui::GetFontSize()+2*skin::scale();
    auto* dl=ImGui::GetWindowDrawList();
    for (int i=0;i<7;++i) {
        if (i) ImGui::SameLine(0,0);
        ImGui::PushID(i);
        const auto p=ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton("##stat",{w,h*2.94f});
        if (hint.target(i))
            dl->AddRectFilled(p,{p.x+w,p.y+h*2.9f},IM_COL32(227,190,117,180),3*skin::scale());
        ImGui::PopID();
        const auto& profile=c.profile;
        const auto total=int64_t(profile.base[i])+profile.growth[i]+profile.injury[i];
        label(trait(i),p,w,ink,true);
        label(std::to_string(total),{p.x,p.y+h},w,ink,true);
        if (extra[i]) label(signed_value(extra[i]),
            {p.x,p.y+h*2},w,extra[i]>0?teal:rust,true);
        if (i) dl->AddLine({p.x,p.y},{p.x,p.y+h*2.7f},line);
    }
    ImGui::PushStyleColor(ImGuiCol_Text,ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("%s",tr("Class & gear below. Hover a stat or skill, click to pin.",
        "下排为职业和装备固定加成。悬停属性或技能查看详情，点击固定。"));
    ImGui::PopStyleColor();
}

void stat_hint(const CatSheet& c,int stat) {
    const auto& p=c.profile;
    const auto mods=c.modifiers(catalog());
    ImGui::SeparatorText(trait(stat));
    auto row=[](const std::string& title,int n,bool known=true,bool base=false) {
        const auto amount=known?(base?std::to_string(n):signed_value(n)):std::string("—");
        const auto tint=!known || base || !n ? ink : n>0?teal:rust;
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(tint),"%s",amount.c_str());
        ImGui::SameLine(4.1f*ImGui::GetFontSize());
        ImGui::TextWrapped("%s",title.c_str());
    };
    row(tr("Base","基础"),p.base[stat],true,true);
    row(tr("Growth","成长"),p.growth[stat]);
    row(tr("Injuries","伤病"),p.injury[stat]);
    ImGui::Separator();
    row(tr("Class · ","职业 · ")+job(c),mods.job[stat],mods.known_job);
    for (int i=0;i<5;++i) if (!c.gear[i].empty())
        row(std::string(slot_name(i))+" · "+catalog().lookup(c.gear[i].name,false,chinese()),
            mods.items[i][stat],mods.known_item[i]);
    ImGui::Separator();
    ImGui::TextWrapped("%s",tr("Fixed bonuses only. A dash means unknown.",
        "只列已知的固定加成。破折号表示数据未知。"));
}

ItemText::Skill ability(const CatSheet& c,int slot) {
    const auto& p=c.profile;
    if (slot<11) return catalog().skill("ABILITY",p.active[slot-7],0,chinese());
    if (slot<13) return catalog().skill("PASSIVE",p.passive[slot-11],p.passive_rank[slot-11],chinese());
    if (slot<15) return catalog().skill("MUTATION",p.mutation[slot-13],p.mutation_rank[slot-13],chinese());
    return catalog().skill("ABILITY",slot<17?p.basic[slot-15]:p.inherited[slot-17],0,chinese());
}

void show_hint(const CatSheet& c,Hint& hint) {
    const int id=hint.current();
    if (!c.detailed || id<0) return;
    const bool stat=id<7;
    const auto skill=stat?ItemText::Skill{}:ability(c,id);
    if (!stat && skill.name.empty()) {hint.dismiss();return;}
    // Keep the note off the source column so the next stat or ability
    // remains reachable. Both columns use the same paper as the cat card.
    const float s=skin::scale(),w=344*s;
    const auto vp=ImGui::GetMainViewport();
    const auto pos=ImGui::GetWindowPos();
    const float right=pos.x+ImGui::GetWindowWidth();
    const float x=right+w+12*s<vp->Pos.x+vp->Size.x?right+8*s:pos.x-w-8*s;
    ImGui::SetNextWindowPos({x,vp->GetCenter().y},ImGuiCond_Always,{0,.5f});
    ImGui::SetNextWindowSize({w,0});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,{12*s,11*s});
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,{6*s,5*s});
    ImGui::PushStyleColor(ImGuiCol_PopupBg,paper);
    ImGui::PushStyleColor(ImGuiCol_Border,rust);
    if (ImGui::BeginTooltip()) {
        const auto top=ImGui::GetWindowPos();
        hint.bounds={top.x,top.y,top.x+ImGui::GetWindowWidth(),top.y+ImGui::GetWindowHeight()};
        if (stat) stat_hint(c,id);
        else {
            const auto rank=skill.rank>0?"   Lv."+std::to_string(skill.rank):std::string{};
            ImGui::TextWrapped("%s%s",skill.name.c_str(),rank.c_str());
            ImGui::Separator();
            ImGui::TextWrapped("%s",skill.desc.empty()?tr("No local effect text for this skill and rank.",
                "本机暂无这个技能等级的效果说明。"):skill.desc.c_str());
        }
        ImGui::EndTooltip();
    }
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);
}

void abilities(const CatSheet& c,Hint& hint) {
    if (!c.detailed) return;
    auto row=[&](int first,const char* heading,const auto& names) {
        bool started=false;
        const float end=ImGui::GetCursorScreenPos().x+ImGui::GetContentRegionAvail().x;
        for (int i=0;i<int(names.size());++i) {
            if (names[i].empty()) continue;
            const auto skill=ability(c,first+i);
            const auto term=skill.name+(skill.rank>1?" +"+std::to_string(skill.rank-1):std::string{});
            if (!started) {ImGui::TextDisabled("%s",heading);started=true;}
            if (ImGui::GetItemRectMax().x+ImGui::GetStyle().ItemSpacing.x+ImGui::CalcTextSize(term.c_str()).x<=end)
                ImGui::SameLine();
            ImGui::TextWrapped("%s",term.c_str());
            if (hint.target(first+i)) {
                const auto lo=ImGui::GetItemRectMin(),hi=ImGui::GetItemRectMax();
                ImGui::GetWindowDrawList()->AddLine({lo.x,hi.y},hi,rust,1.5f*skin::scale());
            }
        }
    };
    const auto& p=c.profile;
    row(7,tr("Active","主动"),p.active);
    row(11,tr("Passive","被动"),p.passive);
    row(13,tr("Mutation","变异被动"),p.mutation);
    row(15,tr("Basic","基础动作"),p.basic);
    row(17,tr("Inherited","继承记录"),p.inherited);
    show_hint(c,hint);
}

void equipment(const CatSheet& c,int index,int& slot) {
    if (c.stale) {
        if (!c.summary.empty()) ImGui::TextWrapped("%s",c.summary.c_str());
        return;
    }
    const auto s=skin::scale();
    const float gap=ImGui::GetStyle().ItemSpacing.x;
    const float w=(ImGui::GetContentRegionAvail().x-gap*4)/5.f;
    int hover=-1;
    for (int i=0;i<5;++i) {
        if (i) ImGui::SameLine();
        ImGui::PushID(i);
        const auto p=ImGui::GetCursorScreenPos();
        const float h=ImGui::GetFontSize()*2.12f+12*s;
        const bool clicked=ImGui::InvisibleButton("##gear",{w,h});
        if (clicked) slot=i;
        if (ImGui::IsItemHovered()) hover=i;
        auto* dl=ImGui::GetWindowDrawList();
        const bool marked=slot==i;
        const ImVec2 hi{p.x+w,p.y+h};
        dl->AddRectFilled(p,hi,hover==i?IM_COL32(238,207,147,255):paper,4*s);
        dl->AddRect(p,hi,marked?rust:line,4*s,(marked?2.6f:1.f)*s);
        const float stamp=ImGui::GetFontSize()+2*s;
        const bool fits=ImGui::CalcTextSize(slot_name(i)).x+stamp+7*s<=w;
        if (fits) skin::item_stamp(p.x+4*s+stamp*.5f,p.y+5*s+stamp*.5f,stamp,i);
        const float indent=fits?stamp+3*s:0;
        label(slot_name(i),{p.x+indent,p.y+5*s},w-indent,marked?rust:ink,true);
        const auto& item=c.gear[i];
        const auto text=item.empty()?std::string("—"):catalog().lookup(item.name,false,chinese());
        label(text,{p.x+4*s,p.y+6*s+ImGui::GetFontSize()},w-8*s,item.empty()?line:ink,true);
        ImGui::PopID();
    }
    const int current=hover>=0?hover:slot;
    const auto& item=c.gear[current];
    if (item.empty()) {
        ImGui::TextDisabled("%s",tr("Empty slot","此处未穿戴物品"));
        return;
    }
    ImGui::PushStyleColor(ImGuiCol_Text,rust);
    ImGui::TextWrapped("%s",loot_label(item).c_str());
    ImGui::PopStyleColor();
    bool has_bonus=false;
    if (auto it=catalog().gear_stats.find(item.name);it!=catalog().gear_stats.end()) {
        std::string effects;
        for (int i=0;i<7;++i) if (int n=it->second[i]) {
            if (!effects.empty()) effects+="    ";
            effects+=trait(i);
            if (n>0) effects+="+";
            effects+=std::to_string(n);
        }
        has_bonus=!effects.empty();
        if (has_bonus) ImGui::TextWrapped("%s",effects.c_str());
    }
    auto desc=index>=2?partner_tip(index-2,current):std::string{};
    if (desc.empty()) desc=item_description(item.name);
    if (!desc.empty()) ImGui::TextWrapped("%s",desc.c_str());
    else if (!has_bonus)
        ImGui::TextDisabled("%s",tr("No local description.","本机没有此物品的说明。"));
}

std::string status_for(bool remote) {
    const auto& b=box();
    const auto& side=remote?b.remote():b.local();
    if (b.packed(remote)) return std::string(tr("Locked · ","已锁定 · "))+route_label(b.kits()[remote!=trip().guest()].route);
    switch (PrepStage(b.equipment(remote).stage)) {
    case PrepStage::ClassChooser: return tr("Choosing a class","正在选职业");
    case PrepStage::StorageItems: return tr("Equipping","正在配装");
    case PrepStage::ActSelection: return tr("Choosing a route","正在选路线");
    default: return side.ready?tr("Ready","已准备"):tr("Picking cats","正在选猫");
    }
}

bool over_card(float x,float y) {
    const auto& r=view.card;
    const auto& h=view.pin_hint.bounds;
    return view.pin>=0 && ((x>=r.x && x<r.z && y>=r.y && y<r.w) ||
        (x>=h.x && x<h.z && y>=h.y && y<h.w));
}
} // namespace

bool dismiss_roster_hint() {return view.roster_hint.dismiss();}

void draw_roster() {
    view.update();
    const float s=skin::scale(),gap=ImGui::GetStyle().ItemSpacing.x;
    const float width=ImGui::GetContentRegionAvail().x;
    const float w=(width-3*gap)*.25f;
    const float h=std::max(77*s,ImGui::GetFontSize()*3.5f);
    auto p=ImGui::GetCursorScreenPos();
    for (int a=0;a<2;++a) {
        const auto title=std::string(a?tr("Partner · view only","队友 · 只读"):tr("Your pair","我方"))+
                         "    "+status_for(a==1);
        label(title,{p.x+a*(width+gap)*.5f,p.y},(width-gap)*.5f,a?teal:rust);
    }
    ImGui::Dummy({0,ImGui::GetFontSize()});
    for (int i=0;i<4;++i) {
        if (i) ImGui::SameLine();
        ImGui::PushID(i);
        const auto& c=view.cats[i];
        p=ImGui::GetCursorScreenPos();
        if (ImGui::InvisibleButton("##cat",{w,h}) && c.info.identity) {
            view.chosen=i;view.slot=c.initial_slot();view.roster_hint={};
        }
        auto* dl=ImGui::GetWindowDrawList();
        const auto accent=i<2?rust:teal;
        const bool selected=view.chosen==i;
        const ImVec2 hi{p.x+w,p.y+h};
        dl->AddRectFilled(p,hi,c.info.identity && ImGui::IsItemHovered()?IM_COL32(236,202,138,255):paper,6*s);
        dl->AddRect(p,hi,selected?accent:line,6*s,(selected?3.f:1.f)*s);
        if (c.info.identity) {
            skin::portrait(p.x+36*s,p.y+h*.51f,56*s,i%2==0);
            label(c.info.name,{p.x+71*s,p.y+10*s},w-79*s,ink);
            label(job(c)+" Lv."+std::to_string(c.info.level),{p.x+71*s,p.y+h*.54f},w-79*s,accent);
            if (c.focused) dl->AddCircleFilled({hi.x-12*s,p.y+12*s},5*s,accent);
        } else label(tr("Empty","空位"),{p.x,p.y+(h-ImGui::GetFontSize())*.5f},w,ink,true);
        ImGui::PopID();
    }
    if (view.chosen<0) return;
    const int index=view.chosen;
    const auto& c=view.cats[index];
    ImGui::PushID(index);
    ImGui::Spacing();
    const float detail_height=std::max(266*s,ImGui::GetFontSize()*13.5f);
    if (ImGui::BeginChild("##facts",{width*.46f,detail_height})) {
        ImGui::SeparatorText(tr("Attributes","猫咪属性"));
        ImGui::TextWrapped("%s    %s    %s",c.info.name.c_str(),job(c).c_str(),life(c).c_str());
        attributes(c,view.roster_hint);
        abilities(c,view.roster_hint);
    }
    ImGui::EndChild();
    ImGui::SameLine();
    if (ImGui::BeginChild("##kit",{0,detail_height})) {
        ImGui::SeparatorText(index>=2?tr("Partner gear · view only","队友装备 · 只读"):
            tr("Your gear · change in the game","我方装备 · 请在原版界面配装"));
        equipment(c,index,view.slot);
    }
    ImGui::EndChild();
    ImGui::PopID();
}

void draw_waiting_roster() {
    skin::begin("##assembling",tr("Forming the party","正在合队"),934,540,false);
    skin::center(party_note().c_str());
    draw_roster();
    skin::end();
}

void close_inspection() { view.pin=-1;view.screen={};view.card={};view.pin_hint={}; }
bool inspection_pinned() { return view.pin>=0; }
bool inspection_hit(float x,float y) {
    return over_card(x,y) || (view.screen.x>0 &&
        partner_hit(x,y,view.screen.x,view.screen.y).index>=0);
}

void inspect_hover(bool escape) {
    const auto& io=ImGui::GetIO();
    view.update();
    view.screen=io.DisplaySize;
    const auto mouse=io.MousePos;
    const auto target=partner_hit(mouse.x,mouse.y,view.screen.x,view.screen.y);
    const bool click=ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    if (escape && view.pin>=0 && view.pin_hint.dismiss()) escape=false;
    if (escape || (click && target.index<0 && !over_card(mouse.x,mouse.y))) {
        view.pin=-1;view.card={};view.pin_hint={};return;
    }
    int idx=view.pin;
    int hovered_slot=0;
    if (target.index>=0 && !over_card(mouse.x,mouse.y) && !ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
        const int id=2+target.index;
        const auto& card=view.cats[id];
        if (!card.info.identity) return;
        hovered_slot=target.slot<0?card.initial_slot():target.slot;
        if (click) {
            view.pin_hint={};
            if (view.pin==id && target.slot<0) {view.pin=-1;view.card={};return;}
            view.pin=id;
            view.pinned_id=card.info.identity;
            view.pin_slot=hovered_slot;
        }
        if (view.pin<0 || click) view.right=mouse.x<view.screen.x*.5f;
        idx=view.pin>=0?view.pin:id;
    }
    if (idx<0) return;
    const auto& c=view.cats[idx];
    const bool fixed=view.pin>=0;
    const float s=skin::scale();
    const ImVec2 size{454*s,0};
    const ImVec2 pos{view.screen.x*.5f+(view.right?64.f:-518.f)*s,view.screen.y*.5f-243*s};
    ImGui::SetNextWindowPos(pos);
    ImGui::SetNextWindowSize(size);
    ImGui::SetNextWindowSizeConstraints({size.x,130*s},{size.x,517*s});
    ImGui::PushStyleColor(ImGuiCol_WindowBg,paper);
    ImGui::PushStyleColor(ImGuiCol_Text,ink);
    ImGui::PushStyleColor(ImGuiCol_TextDisabled,teal);
    ImGui::PushStyleColor(ImGuiCol_Border,ink);
    ImGui::PushStyleColor(ImGuiCol_Separator,line);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,{16*s,12*s});
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,{6*s,6*s});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize,2*s);
    ImGui::PushFont(nullptr,std::max(10.f,18*s));
    const auto flags=ImGuiWindowFlags_NoTitleBar|ImGuiWindowFlags_NoMove|ImGuiWindowFlags_AlwaysAutoResize|
        ImGuiWindowFlags_NoSavedSettings|ImGuiWindowFlags_NoNav|ImGuiWindowFlags_NoFocusOnAppearing;
    if (ImGui::Begin("##partner-details",nullptr,flags|(fixed?0:ImGuiWindowFlags_NoInputs))) {
        view.card={pos.x,pos.y,pos.x+size.x,pos.y+ImGui::GetWindowHeight()};
        if (!fixed || (click && target.index>=0)) ImGui::SetScrollY(0);
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(teal),"%s",fixed?
            tr("Partner · pinned · Esc to close","队友 · 已固定 · Esc 收起"):
            tr("Partner · click cat to pin","队友 · 点击猫咪固定详情"));
        ImGui::TextWrapped("%s    %s Lv.%u    %s",c.info.name.c_str(),job(c).c_str(),c.info.level,life(c).c_str());
        attributes(c,view.pin_hint);
        ImGui::Separator();
        equipment(c,idx,fixed?view.pin_slot:hovered_slot);
        ImGui::Separator();
        abilities(c,view.pin_hint);
    }
    ImGui::End();
    ImGui::PopFont();
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(5);
}
} // namespace mgmp::menu
