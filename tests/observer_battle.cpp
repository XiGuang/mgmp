// Synthetic objects for the diagnostic callbacks. Nothing is mapped from a
// game, a profile or a save. The publisher and reader are the production code.
#include <cstddef>
#include <cstring>
#include <string>
#include "mgmp_addresses.h"
#include "mgmp_ability.h"
#include "mgmp_turnaction.h"
#include "mgmp_inspect_battle.h"
#include "mgmp_inspect_bar.h"
#include "mgmp_inspect_targets.h"
#include "mgmp_inspect.h"
#include "mgmp_control.h"
#include "mgmp_control_targets.h"
#include "mgmp_net.h"
#include "mgmp_follow.h"
#include "mgmp_leave.h"

namespace fixture {
using namespace mgmp;
using namespace mgmp::inspect;
void scene(const char*,bool,bool);
bool level_scene(const std::string&);
void poll_level_fixture();
#ifdef MGMP_LOCAL_HOME_PROBE
void event_scene(const std::string&);
void poll_event_fixture();
#endif
void adventure_layers(const char*,const std::string&);
void map_tag(void*,bool);
void skill_tag(void*,bool);
void brain_tag(void*,unsigned);
extern void (*prep_click_in_fixture)(void*,bool);
namespace {
template<size_t N>
struct Storage {
    uint64_t gen=1;
    uint8_t data[N]{};
    template<class T>
    void put(size_t off,T value) {
        if (off+sizeof(T)>N) std::abort();
        std::memcpy(data+off,&value,sizeof(T));
    }
};
struct Board {
    Storage<0x100> tc,component,sub,list,tile,definition;
    Storage<0x200> ability,sword,spell;
    Storage<kPBrain_SelectionPhase+sizeof(uint32_t)> brain;
    Storage<0x2000> holder,cat;
    Storage<0x500> actor,other;
    Storage<0x180> menu;
    Storage<0x400> button;
    Storage<0x100> bonus;
    Storage<0x400> buttons[4];
    Storage<0x20> handlers[4];
    unsigned update_count=0;
    std::string skill_mode;
    bool skill_clicked=false;
    void* bar[5]{};
    bool show_bar=false,outer=false;
    void* keys[2]{};
    void* spells[2]{};
    bool poll=false,remote=false,ignore_click=false,clicked=false;
    Link link{};
    Boundary boundary{};
    void configure_bar(const std::string& mode) {
        show_bar=true;
        update_count=0;
        outer=mode=="end-outer";
        remote=mode=="end-remote";
        poll=true;
        button={};
        menu={};
        menu.put(kCM_Subject,mode=="end-wrong"?other.data:actor.data);
        menu.put(kCM_SubjectGen,mode=="end-stale"?uint64_t(2):actor.gen);
        bar[0]=bar[1]=button.data;
        menu.put(kCM_ButtonsBegin,bar);
        menu.put(kCM_ButtonsEnd,bar+(mode=="end-ambiguous"?2:1));
        if (mode=="end-invalid") menu.put(kCM_ButtonsEnd,static_cast<void*>(nullptr));
        static const std::string label="Combat_EndTurnButton",different="Combat_ItemButton";
        const auto& text=mode=="end-unrelated"?different:label;
        std::memcpy(button.data+kBtn_Name,&text,sizeof(text));
        if (mode!="end-unbound") button.put(kBtn_ClickHandler,this);
        if (mode=="end-press") button.put(89,uint8_t(1));
        if (mode=="end-extra") button.put(0x130,this);
        if (mode=="end-blocked") button.put(90,uint8_t(1));
        if (mode=="end-mode") button.put(764,1);
        if (mode=="end-disabled") button.put(kBtn_State,kBtnState_Disabled);
        if (mode=="end-cooldown") button.put(96,1.0);
    }
    void configure_skills(const std::string& mode) {
        configure_bar(mode=="skills-remote"?"end-remote":mode=="skills-stale"?"end-stale":"end-active");
        skill_mode=mode;
        actor.put(kCharAbilBonus,bonus.data);
        bonus.put(kAbility_Character,actor.data);
        bonus.put(kAbilData,definition.data);
        void* which[]={spell.data,sword.data,ability.data,bonus.data};
        static const std::string names[]={"Combat_SpellButton","Combat_AttackButton","Combat_MoveButton"};
        for (unsigned i=0;i<4;++i) {
            auto& btn=buttons[i];
            auto& h=handlers[i];
            const auto& label=names[i==3?0:(i==1 && mode=="skills-name"?2:i)];
            bar[i+1]=btn.data;
            std::memcpy(btn.data+kBtn_Name,&label,sizeof(label));
            btn.put(kComp_Active,uint8_t(1));
            btn.put(kComp_Enabled,uint8_t(1));
            btn.put(kBtn_ClickHandler,h.data);
            skill_tag(h.data,i!=1 || mode!="skills-tag");
            h.put(8,brain.data);
            h.put(16,which[i]);
        }
        menu.put(kCM_ButtonsEnd,bar+5);
        update_count=mode=="skills-skip"?3:4;
        if (mode=="skills-press") buttons[1].put(89,uint8_t(1));
        if (mode=="skills-queued") brain.put(kPBrain_QueuedType,2u);
        if (mode=="skills-auto") brain.put(kPBrain_SelectionPhase,2u);
        if (mode=="skills-existing" || mode=="skills-switch") {
            brain.put(kPBrain_SelectionPhase,1u);
            brain.put(kPBrain_Ability,mode=="skills-existing"?sword.data:ability.data);
        }
        if (mode.rfind("skills-list-",0)==0) {
            brain.put(kPBrain_SelectionPhase,1u);
            brain.put(kPBrain_Ability,sword.data);
            sword.put(kAbility_TargetMode,mode=="skills-list-tiles"?0u:mode=="skills-list-diag"?2u:1u);
        }
        if (mode=="skills-commit-inverted") sword.put(kAbility_InvertDirection,uint8_t(1));
        if (mode=="skills-instant") sword.put(kAbility_TargetMode,3u);
        if (mode=="skills-caster") sword.put(kAbility_Character,other.data);
        if (mode=="skills-owner") handlers[0].put(8,other.data);
        if (mode=="skills-hidden") buttons[2].put(kComp_Active,uint8_t(0));
        if (mode=="skills-dead") buttons[3].put(kComp_Destroyed,uint8_t(1));
        if (mode=="skills-disabled") buttons[1].put(kBtn_State,kBtnState_Disabled);
        if (mode=="skills-cooldown") buttons[1].put(96,1.0);
        if (mode=="skills-mode") buttons[1].put(764,1);
        if (mode=="skills-trigger") buttons[1].put(0x130,this);
        if (mode=="skills-duplicate") handlers[3].put(16,spell.data);
        if (mode=="skills-double") bar[4]=bar[1];
        if (mode=="skills-alias") spells[0]=bonus.data;
        if (mode=="skills-unbound") buttons[3].put(kBtn_ClickHandler,static_cast<void*>(nullptr));
        if (mode=="skills-empty" || mode=="skills-empty-press" || mode=="skills-missing-attack") {
            auto& btn=buttons[mode=="skills-missing-attack"?1:3];
            btn.put(kBtn_ClickHandler,static_cast<void*>(nullptr));
            btn.put(kBtn_State,kBtnState_Disabled);
            if (mode=="skills-empty-press") btn.put(0x130,this);
        }
        if (mode=="skills-overflow") actor.put(kCharSpellCount,65u);
    }
    void init() {
        keys[0]=actor.data;
        keys[1]=other.data;
        tc.put(kTC_Scene,component.data);
        actor.put(kComp_Entity,component.data);
        tc.put(kTC_QueueCount,3u);
        component.put(kScene_Sub,sub.data);
        sub.put(kSub_Holder,holder.data);
        holder.put(kHolder_List,list.data);
        list.put(kList_Count,2u);
        list.put(kList_Data,keys);
        brain.put(kBrain_Character,actor.data);
        actor.put(kChar_Brain,brain.data);
        actor.put(kChar_TObj,tile.data);
        actor.put(kChar_HP,7);
        actor.put(kChar_MaxHP,10);
        actor.put(kChar_Shield,1);
        actor.put(kChar_DivineShield,2);
        actor.put(kChar_Facing,-1);
        actor.put(kChar_CatData,cat.data);
        cat.put(kCatData_Uid,int64_t(12));
        tile.put(kTObj_Owner,actor.data);
        tile.put(kTObj_Tile,3);
        tile.put(kTObj_Tile+4,4);
        actor.put(kCharAbilMove,ability.data);
        actor.put(kCharAbilAttack,sword.data);
        spells[1]=spell.data;
        actor.put(kCharSpellData,spells);
        actor.put(kCharSpellCount,2u);
        sword.put(kAbility_TargetMode,1u);
        spell.put(kAbility_TargetMode,2u);
        for (auto* a:{&ability,&sword,&spell}) {
            a->put(kAbilData,definition.data);
            a->put(kAbility_Character,actor.data);
        }
        std::memcpy(definition.data+kAbilDataName,"test",4);
        definition.put(kAbilDataName+16,uint64_t(4));
        definition.put(kAbilDataName+24,uint64_t(15));
        poll=true;
    }
};
Board board;
struct Route {
    Storage<0x180> screen,marker,nodes[5];
    Storage<0x400> button;
    Storage<0x20> handler,graphic;
    void* pointers[5]{};
    bool tick=false,bound=false,clicked=false;
    std::string mode;
    void start() {
        *this={};
#ifdef MGMP_LOCAL_HOME_PROBE
        constexpr unsigned count=5;
#else
        constexpr unsigned count=3;
#endif
        screen.put(kMap_NodeCount,count);
        screen.put(kMap_NodeData,pointers);
        screen.put(kMap_Marker,marker.data);
        for (unsigned i=0;i<count;++i) {
            pointers[i]=nodes[i].data;
            nodes[i].put(kNode_Type,i==0?2u:i==1?5u:12u);
            for (unsigned j=0;j<4;++j) nodes[i].put(kNode_Seed+j*8,uint64_t(11+i*4+j));
        }
        marker.put(kMarker_AtNode,pointers[0]);
#ifdef MGMP_LOCAL_HOME_PROBE
        nodes[2].put(kNode_Type,9u);
        nodes[3].put(kNode_Type,13u);
#endif
        marker.put(kMarker_Selected,pointers[1]);
        tick=true;
    }
    void other(unsigned source) {
        nodes[2].put(kNode_Map,screen.data);
        nodes[2].put(kNode_InData,pointers+source);
        nodes[2].put(kNode_InCount,1u);
    }
    void bind(const std::string& name) {
        start();
        bound=true;
        mode=name;
        marker.put(kMarker_Selected,static_cast<void*>(nullptr));
        nodes[0].put(kNode_Map,screen.data);
        nodes[0].put(kNode_Complete,uint8_t(name!="path-incomplete"));
        nodes[0].put(kNode_OutData,pointers+1);
        const bool branch=name=="path-paired" || name=="path-disabled" || name=="path-branch";
        nodes[0].put(kNode_OutCount,name=="path-overflow"?17u:branch?2u:1u);
        if (branch) other(0);
        if (name=="path-observe") nodes[1].put(kNode_Type,12u);
        nodes[1].put(kNode_Map,screen.data);
        nodes[1].put(kNode_InData,pointers+(name=="path-wrong"?2:0));
        nodes[1].put(kNode_InCount,1u);
        nodes[1].put(kNode_Complete,uint8_t(name=="path-complete"));
        nodes[1].put(kNode_Blocked,uint8_t(name=="path-locked"));
        bind_button(1,name);
        if (name=="path-move") marker.put(kMarker_NextNode,pointers[1]);
    }
    void bind_button(unsigned index,const std::string& name) {
        nodes[index].put(kNode_Button,button.data);
        nodes[index].put(kNode_Graphics,graphic.data);
        map_tag(handler.data,name!="path-tag");
        handler.put(8,pointers[name=="path-owner"?2:index]);
        button.put(kBtn_ClickHandler,handler.data);
        button.put(kBtn_Clip,name=="path-clip"?button.data:graphic.data);
        button.put(kComp_Enabled,uint8_t(1));
        button.put(kComp_Active,uint8_t(1));
        button.put(kComp_Destroyed,uint8_t(name=="path-dead"));
        button.put(kBtn_State,name=="path-disabled"?4:0);
        button.put(89,uint8_t(name=="path-press"));
    }
};
Route route;
// Fixture-only PlayerBrain output. There is no corresponding write on the
// station. Each side must pass through its own observer and apply callback.
void play_ability(const std::string& name) {
    auto& f=board;
    if (!f.poll || f.clicked || !f.link.active) std::abort();
    TurnAction a{};
    a.type=TA_Ability;
    a.actor=f.actor.data;
    a.ability=name=="played-move"?f.ability.data:name=="played-attack"?f.sword.data:f.spell.data;
    a.target_x=3;
    a.target_y=name=="played-move"?5:4;
    a.dir_x=-1;
    if (f.remote) ++f.link.applied;
    else {++f.link.sent;f.link.outstanding=true;}
    battle_poll(f.brain.data,&a,f.remote);
    if (!f.remote) ++f.link.applied;
    f.link.outstanding=false;
    battle_apply(f.tc.data,&a);
}

// Model the original order of the tile query, cursor, directions and
// confirmation edge. The fixture alone produces an action for the adapter.
void target_update(Board& f) {
    const auto& m=f.skill_mode;
    if (m.rfind("skills-commit",0)!=0 || !f.skill_clicked || f.clicked) return;
    void* ability=nullptr;
    std::memcpy(&ability,f.brain.data+kPBrain_Ability,sizeof ability);
    const unsigned mode=ability==f.sword.data?1:ability==f.spell.data?2:0;
    TargetPoint tiles[]={{3,5},{0,0}},directions[]={{1,0},{-1,0},{1,-1}};
    NativeTargets list{3,mode==2?3u:2u,mode?directions:tiles};
    begin_target_update(f.brain.data);
    if (!mode) battle_targets(ability,&list,0);
    TargetPoint cursor{2,4};
    const auto id=control::target_cursor(f.brain.data,mode,cursor);
    TargetPoint target=mode?TargetPoint{3,4}:cursor;
    TargetPoint dir=mode?TargetPoint{cursor.x-3,cursor.y-4}:TargetPoint{0,1};
    if (m=="skills-commit-inverted") dir={-dir.x,-dir.y};
    if (id && m=="skills-commit-aim") dir={0,-1};
    f.brain.put(kPBrain_Target,target);
    f.brain.put(kPBrain_Dir,dir);
    if (id && m=="skills-commit-range") list.count=0;
    if (mode) battle_targets(ability,&list,mode,{3,4});
    if (!id || !control::target_edge(f.brain.data,id,m=="skills-commit-input")) return;
    if (control::target_edge(f.brain.data,id,false)) std::abort();
    f.clicked=true;
    if (m=="skills-commit-ignore") return;
    TurnAction a{};
    a.type=TA_Ability;
    a.actor=f.actor.data;
    a.ability=m=="skills-commit-slot"?f.spell.data:ability;
    a.target_x=target.x;
    a.target_y=target.y;
    a.dir_x=m=="skills-commit-direction"?-dir.x:dir.x;
    a.dir_y=dir.y;
    if (m=="skills-commit-tile") ++a.target_y;
    if (f.link.active) {++f.link.sent;f.link.outstanding=true;}
    battle_poll(f.brain.data,&a,false);
    if (f.link.active) {++f.link.applied;f.link.outstanding=false;}
    battle_apply(f.tc.data,&a);
    f.brain.put(kPBrain_Ability,static_cast<void*>(nullptr));
    f.brain.put(kPBrain_SelectionPhase,0u);
}

// Only the owner passes through Button::Click. The other simulated game's
// receipt is explicitly driven by the test, not synthesized by the station.
void apply_end(bool remote) {
    auto& f=board;
    if (f.remote!=remote || !f.poll || f.clicked) std::abort();
    f.clicked=true;
    if (f.ignore_click) return;
    TurnAction a{};
    a.type=remote?TA_EndTurn:4;
#ifdef MGMP_LOCAL_HOME_PROBE
    a.actor=f.boundary.turn%2?f.other.data:f.actor.data;
#else
    a.actor=f.actor.data;
#endif
    if (remote) ++f.link.applied;
    else {++f.link.sent;f.link.outstanding=true;}
    battle_poll(f.brain.data,&a,remote);
    a.type=TA_EndTurn;
    if (!remote) ++f.link.applied;
    f.link.outstanding=false;
    battle_apply(f.tc.data,&a);
    ++f.link.next_turn;
    ++f.link.agreements;
    ++f.boundary.turn;
    f.configure_bar(remote?"end-active":"end-remote");
#ifdef MGMP_LOCAL_HOME_PROBE
    // A full local trace keeps the same two owners for the entire battle.
    auto* subject=f.boundary.turn%2?f.other.data:f.actor.data;
    f.brain.put(kBrain_Character,subject);
    f.tile.put(kTObj_Owner,subject);
    f.menu.put(kCM_Subject,subject);
#else
    auto& owner=f.boundary.actors[0].owner;
    owner=owner==Control::Host?Control::Guest:Control::Host;
#endif
    f.clicked=false;
    battle_boundary(f.tc.data,true);
}
} // namespace

void poll_battle_fixture() {
    poll_level_fixture();
#ifdef MGMP_LOCAL_HOME_PROBE
    poll_event_fixture();
#endif
    if (route.tick) {
#ifdef MGMP_LOCAL_HOME_PROBE
        if (leave_scene_attached("Map")) follow_map_update(route.screen.data);
#endif
        map_updated(route.screen.data);
        if (route.bound) {
            if (route.mode=="path-stale") route.button.put(kBtn_State,4);
            if (route.mode=="path-race") adventure_layers("Map","blocked");
            control::button_updated(route.button.data);
            control::button_updated(route.button.data);
            if (route.mode=="path-race") adventure_layers("Map","ready");
            route.button.put(kBtn_State,route.mode=="path-disabled"?4:0);
        }
    }
    if (!board.poll) return;
    const uint32_t none=TA_None;
    target_update(board);
    const auto& m=board.skill_mode;
    if (m.rfind("skills-list-",0)==0) {
        TargetPoint rows[]={{1,0},{0,1}};
        NativeTargets v{2,2,rows};
        if (m=="skills-list-tiles") {rows[0]={2,4};rows[1]={3,5};}
        if (m=="skills-list-diag") rows[0]={-1,1};
        if (m=="skills-list-overflow") v.capacity=v.count=target_limit+1;
        if (m=="skills-list-empty") v={};
        if (m=="skills-list-count") v.capacity=1;
        if (m=="skills-list-repeat") rows[1]=rows[0];
        if (m=="skills-list-zero") rows[0]={};
        if (m=="skills-list-invalid") rows[0]={2,0};
        if (m=="skills-list-null") v.data=nullptr;
        battle_targets(m=="skills-list-mismatch"?board.spell.data:board.sword.data,&v,
                       m=="skills-list-tiles"?0u:m=="skills-list-diag" || m=="skills-list-mode"?2u:1u,
                       m=="skills-list-origin"?TargetPoint{3,5}:TargetPoint{3,4});
        if (m=="skills-list-missing") battle_poll(board.brain.data,&none,board.remote);
    }
    battle_poll(board.brain.data,&none,board.remote);
    if (board.show_bar) {
        if (board.outer) {
            BarScope outer(board.menu.data);
            {BarScope nested(nullptr);battle_button_updated(board.button.data);}
        }
        BarScope scope(board.outer?nullptr:board.menu.data);
        for (unsigned i=0;i<board.update_count;++i) {
            auto* b=board.buttons[i].data;
            battle_button_updated(b);
            if (i==1 && board.skill_mode=="skills-rebound") board.handlers[i].put(8,board.other.data);
            if (i==1 && board.skill_mode=="skills-pending") board.brain.put(kPBrain_QueuedType,3u);
            control::button_updated(b);
            control::button_updated(b);
            if (i==1 && board.skill_mode=="skills-rebound") board.handlers[i].put(8,board.brain.data);
            if (i==1 && board.skill_mode=="skills-pending") board.brain.put(kPBrain_QueuedType,0u);
        }
        battle_button_updated(board.button.data);
        control::button_updated(board.button.data);
        control::button_updated(board.button.data);
    }
}

bool battle_scene(const std::string& name) {
    auto& f=board;
#ifdef MGMP_LOCAL_HOME_PROBE
    if (name.rfind("shop-",0)==0) {
        if (route.tick) map_updated(route.screen.data,route.pointers[4]);
        route.tick=false;
        event_scene(name);
        return true;
    }
    if (name=="after-shop") {
        event_scene("");
        route.start();
        route.marker.put(kMarker_AtNode,route.pointers[4]);
        route.marker.put(kMarker_Selected,static_cast<void*>(nullptr));
        route.nodes[4].put(kNode_Map,route.screen.data);
        route.nodes[4].put(kNode_Complete,uint8_t(1));
        scene("Map",false,false);
        return true;
    }
    if (name.rfind("treasure-",0)==0) {
        if (route.tick) map_updated(route.screen.data,route.pointers[3]);
        route.tick=false;
        event_scene(name);
        return true;
    }
    if (name=="after-treasure") {
        event_scene("");
        route.start();
        route.marker.put(kMarker_AtNode,route.pointers[3]);
        route.marker.put(kMarker_Selected,static_cast<void*>(nullptr));
        route.nodes[3].put(kNode_Map,route.screen.data);
        route.nodes[3].put(kNode_Complete,uint8_t(1));
        route.nodes[3].put(kNode_OutData,route.pointers+4);
        route.nodes[3].put(kNode_OutCount,1u);
        route.nodes[4].put(kNode_Map,route.screen.data);
        route.nodes[4].put(kNode_InData,route.pointers+3);
        route.nodes[4].put(kNode_InCount,1u);
        route.bound=true;
        route.bind_button(4,"shop");
        prep_click_in_fixture=[](void* b,bool press) {
            if (route.clicked || b!=route.button.data || press) std::abort();
            route.clicked=true;
            battle_scene("shop-ready");
        };
        scene("Map",false,false);
        return true;
    }
    if (name.rfind("event-",0)==0) {
        if (route.tick) map_updated(route.screen.data,route.pointers[2]);
        route.tick=false;
        event_scene(name.substr(6));
        return true;
    }
    if (name=="after-event") {
        event_scene("");
        route.start();
        route.marker.put(kMarker_AtNode,route.pointers[2]);
        route.marker.put(kMarker_Selected,static_cast<void*>(nullptr));
        route.nodes[2].put(kNode_Map,route.screen.data);
        route.nodes[2].put(kNode_Complete,uint8_t(1));
        route.nodes[2].put(kNode_OutData,route.pointers+3);
        route.nodes[2].put(kNode_OutCount,1u);
        route.nodes[3].put(kNode_Map,route.screen.data);
        route.nodes[3].put(kNode_InData,route.pointers+2);
        route.nodes[3].put(kNode_InCount,1u);
        route.bound=true;
        route.bind_button(3,"treasure");
        prep_click_in_fixture=[](void* b,bool press) {
            if (route.clicked || b!=route.button.data || press) std::abort();
            route.clicked=true;
            battle_scene("treasure-ready");
        };
        scene("Map",false,false);
        return true;
    }
#endif
    if (level_scene(name)) {f.poll=route.tick=false;return true;}
    if (name.rfind("layers-",0)==0) {
        adventure_layers(route.tick?"Map":"Battle",name.substr(7));
        return true;
    }
    if (name.rfind("path-",0)==0) {
        f.poll=false;
        route.bind(name);
        scene("Map",false,false);
        prep_click_in_fixture=[](void* b,bool press) {
            if (route.clicked || b!=route.button.data || press!=(route.mode=="path-press")) std::abort();
            route.clicked=true;
            if (route.mode=="path-ignore") return;
            route.tick=false;
            map_updated(route.screen.data,route.pointers[route.mode=="path-other"?2:1]);
            battle_scene(route.mode=="path-paired"?"owner-host":"solo-end");
        };
        return true;
    }
    if (name=="return-level" || name=="blocked-level") {
        f.poll=false;
        adventure_layers("Map",name=="return-level"?"level":"blocked-level");
        return true;
    }
    if (name=="return-map") {
        f.poll=false;
        route.start();
        route.marker.put(kMarker_AtNode,route.pointers[1]);
        route.marker.put(kMarker_Selected,static_cast<void*>(nullptr));
        route.nodes[1].put(kNode_Map,route.screen.data);
        route.nodes[1].put(kNode_Complete,uint8_t(1));
        route.nodes[1].put(kNode_OutData,route.pointers+2);
        route.nodes[1].put(kNode_OutCount,1u);
        route.other(1);
#ifdef MGMP_LOCAL_HOME_PROBE
        route.bound=true;
        route.bind_button(2,"event");
        prep_click_in_fixture=[](void* b,bool press) {
            if (route.clicked || b!=route.button.data || press) std::abort();
            route.clicked=true;
            battle_scene("event-guest");
        };
#endif
        scene("Map",false,false);
        return true;
    }
    if (name=="map" || name=="seed" || name=="wrongmarker" || name=="manynodes" ||
        name=="stationary" || name=="different") {
        f.poll=false;
        route.start();
        if (name=="stationary" || name=="different")
            route.marker.put(kMarker_Selected,static_cast<void*>(nullptr));
        if (name=="different") route.nodes[1].put(kNode_Seed+24,uint64_t(93));
        if (name=="seed") route.nodes[1].put(kNode_Seed+24,uint64_t(91));
        if (name=="wrongmarker") route.marker.put(kMarker_AtNode,route.marker.data);
        if (name=="manynodes") route.screen.put(kMap_NodeCount,10000u);
        scene("Map",false,false);
        return true;
    }
    route.tick=false;
    if (name=="mapstale") return true;
    if (name=="entry") {
        map_updated(route.screen.data,route.nodes[1].data);
        scene("Battle",false,false);
        return true;
    }
    if (name=="battle" || name=="network" || name=="invalid") {
        forget_battle();
        f={};
        f.init();
        scene("Battle",false,false);
        if (name=="invalid") f.list.put(kList_Count,roster_limit+1);
        if (name=="network") {
            f.remote=true;
            auto& l=f.link;
            l.active=l.snapped=l.controlled=l.barrier_open=true;
            l.id=11; l.next_turn=3; l.sent=4; l.applied=7; l.agreements=3; l.pending=1;
            auto& b=f.boundary;
            b.id=l.id; b.turn=2; b.rng=15; b.state=12; b.queue=2; b.queue_read=true;
            b.count=2; b.membership=true;
            auto& a=b.actors[0];
            a.key=f.actor.data; a.generation=1; a.owner=Control::Guest;
            a.readable=a.present=a.linked=a.passives_read=true;
            a.passive_count=2; a.passive_hash=123; a.hp=8; a.max_hp=10; a.x=2; a.y=1;
            b.actors[1].owner=Control::Host;
        }
        battle_boundary(f.tc.data,f.link.active);
    } else if (name.rfind("controller-",0)==0) {
        battle_scene("network");
        brain_tag(f.brain.data,unsigned(name.back()-'0'));
        if (name=="controller-stale1") ++f.actor.gen;
        battle_boundary(f.tc.data,true);
    } else if (name=="solo-end" || name=="solo-wrong") {
        battle_scene("battle");
        f.configure_bar("end-active");
        f.ignore_click=name=="solo-wrong";
        prep_click_in_fixture=[](void* button,bool press) {
            if (button!=board.button.data || press || board.clicked) std::abort();
            board.clicked=true;
            TurnAction a{};
            a.actor=board.actor.data;
            a.type=4;
            battle_poll(board.brain.data,&a,false);
            a.type=board.ignore_click?TA_Ability:TA_EndTurn;
            battle_apply(board.tc.data,&a);
            battle_boundary(board.tc.data,false);
            // Last native application belongs to AI, the player receipt must persist.
            a.actor=board.other.data;
            a.type=TA_Ability;
            battle_apply(board.tc.data,&a);
            battle_boundary(board.tc.data,false);
        };
    } else if (name=="owner-host" || name=="owner-guest" || name=="owner-ignored") {
        battle_scene("network");
        const bool host=name!="owner-guest";
        f.link.applied=f.link.sent=f.link.pending=0;
        f.link.agreements=f.link.next_turn=1;
        f.boundary.turn=0;
        f.boundary.actors[0].owner=host?Control::Host:Control::Guest;
#ifdef MGMP_LOCAL_HOME_PROBE
        f.other=f.actor;
        auto& guest=f.boundary.actors[1];
        guest=f.boundary.actors[0];
        guest.key=f.other.data;
        guest.owner=Control::Guest;
        guest.x=3;
#endif
        f.ignore_click=name=="owner-ignored";
        f.configure_bar((net_role()==NetRole::Host)==host?"end-active":"end-remote");
        prep_click_in_fixture=[](void* button,bool press) {
            if (button!=board.button.data || press) std::abort();
            apply_end(false);
        };
        battle_boundary(f.tc.data,true);
    } else if (name=="played-move" || name=="played-attack" || name=="played-spell") {
        play_ability(name);
    } else if (name=="receive-end") {
        apply_end(true);
    } else if (name=="reordered") {
        f.keys[0]=f.other.data;
        f.keys[1]=f.actor.data;
        f.actor.put(kChar_HP,5);
        battle_boundary(f.tc.data,false);
    } else if (name=="removed") {
        f.keys[0]=f.other.data;
        f.list.put(kList_Count,1u);
        battle_boundary(f.tc.data,false);
    } else if (name=="reused") {
        ++f.actor.gen;
    } else if (name=="halted") {
        f.link.halted=true;
        f.link.desyncs=1;
    } else if (name=="newnode") {
        ++f.link.id;
    } else if (name=="stale") {
        f.poll=false;
    } else if (name=="skills-expire") {
        f.show_bar=false;
    } else if (name=="skills-invalidate") {
        f.handlers[1].put(8,f.other.data);
    } else if (name.rfind("skills-",0)==0) {
        const bool host=name=="skills-host" || name=="skills-commit-host";
        const bool shared=host || name=="skills-guest" || name=="skills-commit-guest";
        battle_scene(shared?(host?"owner-host":"owner-guest"):"battle");
        const bool remote=f.remote;
        f.configure_skills(name);
        if (shared) f.remote=remote;
        prep_click_in_fixture=[](void* button,bool press) {
            auto& b=board;
            if (b.skill_clicked || press!=(b.skill_mode=="skills-press")) std::abort();
            b.skill_clicked=true;
            if (b.skill_mode=="skills-ignore") return;
            void* selected=nullptr;
            for (unsigned i=0;i<4;++i) if (button==b.buttons[i].data)
                std::memcpy(&selected,b.handlers[i].data+16,sizeof selected);
            if (!selected) std::abort();
            if (b.skill_mode=="skills-wrong") selected=b.bonus.data;
            b.brain.put(kPBrain_Ability,selected);
            b.brain.put(kPBrain_SelectionPhase,1u);
            if (b.skill_mode=="skills-advanced") battle_boundary(b.tc.data,b.link.active);
        };
    } else if (name.rfind("end-",0)==0) {
        f.configure_bar(name);
        battle_boundary(f.tc.data,true);
    } else if (name=="firstturn") {
        f.link.next_turn=1;
        f.link.agreements=1;
        f.link.pending=0;
        f.boundary.turn=0;
        battle_boundary(f.tc.data,true);
    } else if (name=="peerchoice" || name=="changedchoice" || name=="localend" ||
               name=="uncounted" || name=="replayedend") {
        const bool local=name=="localend" || name=="uncounted";
        f.remote=!local;
        f.link.pending=0;
        f.poll=false;
        const uint32_t none=TA_None;
        battle_poll(f.brain.data,&none,f.remote);
        TurnAction action{};
        action.actor=f.actor.data;
        if (local || name=="replayedend") action.type=4;
        else {
            action.type=TA_Ability;
            action.target_x=3;
            action.target_y=2;
            action.dir_x=-1;
            action.ability=f.ability.data;
        }
        if (local) {f.link.outstanding=true;++f.link.sent;}
        else ++f.link.applied;
        battle_poll(f.brain.data,&action,f.remote);
        if (action.type==4) action.type=TA_EndTurn;
        if (local && name!="uncounted") ++f.link.applied;
        if (name=="changedchoice") action.target_y=1;
        f.link.outstanding=false;
        battle_apply(f.tc.data,&action);
#ifdef MGMP_LOCAL_HOME_PROBE
    } else if (name=="late-ai" || name=="late-player" || name=="late-reuse" || name=="late-removed") {
        static Storage<0x100> brain,tile;
        brain_tag(brain.data,name=="late-player"?3:1);
        brain.put(kBrain_Character,f.other.data);
        f.other.put(kChar_Brain,brain.data);
        f.other.put(kChar_HP,4);
        f.other.put(kChar_MaxHP,5);
        f.other.put(kChar_TObj,tile.data);
        tile.put(kTObj_Owner,f.other.data);
        tile.put(kTObj_Tile,5);
        tile.put(kTObj_Tile+4,7);
        if (name=="late-removed") f.list.put(kList_Count,1u);
        ++f.boundary.turn;
        ++f.link.next_turn;
        battle_boundary(f.tc.data,true);
        if (name=="late-removed") return true;
        if (name=="late-reuse") ++f.other.gen;
        TurnAction a{};
        a.actor=f.other.data;
        a.type=TA_EndTurn;
        battle_apply(f.tc.data,&a);
#endif
    } else if (name=="reaction") {
        // A local effect can even run on the same human's character.
        TurnAction a{};
        a.actor=f.actor.data;
        a.type=TA_Ability;
        a.target_x=9;
        a.target_y=1;
        battle_apply(f.tc.data,&a);
    } else if (name.rfind("preview-",0)==0) {
        f.remote=name=="preview-remote";
        void* selected=f.sword.data;
        if (name=="preview-spell") selected=f.spell.data;
        if (name=="preview-move") selected=f.ability.data;
        if (name=="preview-clear") selected=nullptr;
        if (name=="preview-foreign") selected=f.other.data;
        f.sword.put(kAbility_Character,name=="preview-caster"?f.other.data:f.actor.data);
        f.actor.put(kChar_Brain,name=="preview-stale"?f.other.data:f.brain.data);
        f.brain.put(kPBrain_Ability,selected);
        f.brain.put(kPBrain_Target,3);
        f.brain.put(kPBrain_Target+4,name=="preview-move"?5:4);
        f.brain.put(kPBrain_Dir,-1);
        f.brain.put(kPBrain_Dir+4,0);
    } else if (name=="nextinput") {
        ++f.link.next_turn;
        ++f.boundary.turn;
        ++f.link.agreements;
        f.poll=true;
        battle_boundary(f.tc.data,true);
    } else if (name=="applied") {
        TurnAction a{};
        a.actor=f.actor.data;
        a.type=TA_Ability;
        a.target_x=2;
        a.target_y=5;
        a.dir_x=-1;
        f.poll=false;
        battle_apply(f.tc.data,&a);
    } else if (name=="frozen") {
        scene("Battle",true,false);
    } else if (name=="facing" || name=="hpchange") {
        if (name=="facing") f.boundary.actors[0].dx=-1;
        else f.boundary.actors[0].hp--;
        battle_boundary(f.tc.data,true);
    } else if (name=="crowd") {
        auto& b=f.boundary;
        b.count=roster_limit;
        b.membership=true;
        for (unsigned i=1;i<b.count;++i) {
            auto& a=b.actors[i];
            a=b.actors[0];
            a.key=nullptr;
            a.owner=Control::AI;
        }
        battle_boundary(f.tc.data,true);
    } else if (name=="unmeasured") {
        f.boundary.membership=false;
        battle_boundary(f.tc.data,true);
    } else {
        f.poll=false;
        return false;
    }
    return true;
}
} // namespace fixture

namespace mgmp::inspect {
Link read_lockstep(Boundary* out) noexcept {
    if (out) *out=fixture::board.boundary;
    return fixture::board.link;
}
}
