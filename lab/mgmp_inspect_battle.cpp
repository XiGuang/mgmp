// Observer only. All native reads happen inside the existing simulation
// callbacks. Frame publication works from bounded copies, never saved objects.
#include "mgmp_inspect_battle.h"
#include "mgmp_inspect_bar.h"
#include "mgmp_inspect_targets.h"
#include "mgmp_lab_skills.h"
#include "mgmp_inspect_json.h"
#include "mgmp_config.h"
#include "mgmp_mem.h"
#include "mgmp_addresses.h"
#include "mgmp_ability.h"
#include "mgmp_rtti.h"
#include "mgmp_turnaction.h"
#include <windows.h>
#include <cstdio>
#include <cstring>

namespace mgmp::inspect {
namespace {
constexpr uint64_t max_poll_age=750;
constexpr unsigned spell_limit=64;
struct Skill {
    uint8_t kind=0,index=0;
    char name[96]{};
    const void* key=nullptr; // equality only
    const char* selection=nullptr;
};
struct Preview {
    const char* reason="unreadable";
    AbilitySlot slot{};
    int target[2]{},direction[2]{};
};
struct Candidate {
    const void* key=nullptr; // comparison only
    uint64_t tick=0;
    TargetList list{};
};
struct Poll {
    int slot=-1;
    bool waiting=false,intercepted=false,complete=false;
    uint64_t tick=0,request=0,sequence=0;
    bool can_select=false;
    int64_t uid=0;
    const void* brain=nullptr; // equality only
    uint64_t bar_tick=0,button_tick=0;
    const char* bar_issue=nullptr;
    const char* button_blocked=nullptr;
    uint32_t count=0;
    Skill skills[3+spell_limit]{};
    Preview preview{};
    Candidate captured{};
    TargetList targets{};
#ifdef MGMP_LOCAL_HOME_PROBE
    struct Occupant { TargetPoint tile{}; int hp=0; };
    Occupant occupants[roster_limit]{};
    bool board=false;
#endif
};
struct Apply {
    int slot=-1;
    uint32_t type=0,turn=0;
    int x=0,y=0,dx=0,dy=0;
};
struct Player {
    Apply decision{};
    Control owner=Control::Unknown;
    uint64_t request=0;
    uint32_t sequence=0;
    AbilitySlot skill{};
};
struct Battle {
    const void* list=nullptr; // comparison only
    bool online=false;
    uint64_t ordinal=0,tick=0,applies=0;
    Boundary boundary{};
    Poll poll{};
    Apply last{};
    Player pending{},player{};
    uint32_t player_base=0;
    bool saw_first_turn=false;
};
Battle sample;
// The scene can disappear before the station asks about its final action.
// Keep only values, never a pointer, a poll handle or an actionable button.
struct Terminal {
    uint64_t id=0,applies=0;
    uint32_t turn=0,count=0,base=0;
    Apply last{};
    Player player{};
    bool matches(const Link& l) const noexcept {
        return id && l.active && l.snapped && l.controlled && l.barrier_open &&
               l.id==id && l.next_turn==turn+1 && !l.halted && !l.diverged && !l.desyncs &&
               !l.outstanding && !l.pending && l.applied>=base &&
               (l.applied==base?!player.sequence:player.sequence==l.applied);
    }
};
Terminal terminal;
uint64_t ordinal=0,request=0;
SRWLOCK gate=SRWLOCK_INIT;
struct Access {
    Access() { AcquireSRWLockExclusive(&gate); }
    ~Access() { ReleaseSRWLockExclusive(&gate); }
};

bool enabled() noexcept {
    const auto& c=config();
    return c.test_copy && c.live_inspect && c.net_native_box;
}
template<class T>
bool read(const void* p,size_t off,T& v) noexcept {
    return p && mem_read(static_cast<const uint8_t*>(p)+off,&v,sizeof(v));
}
bool generation(const void* p,uint64_t& v) noexcept {
    return p && mem_read(static_cast<const uint8_t*>(p)-sizeof(v),&v,sizeof(v));
}
int match(const Boundary& b,const void* actor) noexcept {
    uint64_t gen=0;
    if (generation(actor,gen)) for (unsigned i=0;i<b.count;++i)
        if (b.actors[i].key==actor && b.actors[i].generation==gen) return int(i);
    return -1; // a new or unreadable actor cannot inherit a stale slot
}
const char* controller_name(const void* brain) noexcept {
    char label[96]{};
    rtti_class_name(brain,label,sizeof(label));
    if (!std::strcmp(label,"glaiel::GenericBrain")) return "generic";
    if (!std::strcmp(label,"glaiel::PatternBrain")) return "pattern";
    if (!std::strcmp(label,"glaiel::NoBrain")) return "inert";
    if (!std::strcmp(label,"glaiel::PlayerBrain")) return "player";
    return "unknown";
}

Actor read_actor(const void* key,uint64_t gen) noexcept {
    Actor a;
    a.key=key;
    a.generation=gen;
    a.present=true;
    const void *brain=nullptr,*object=nullptr,*owner=nullptr;
    if (read(key,kChar_Brain,brain) && brain) {
        char name[96]{};
        rtti_class_name(brain,name,sizeof(name));
        if (strstr(name,"PlayerBrain") || strstr(name,"MountBrain")) a.owner=Control::Solo;
        else if (*name && *name!='?') a.owner=Control::AI;
    }
    uint8_t dead=0;
    a.readable=read(key,kChar_HP,a.hp) && read(key,kChar_MaxHP,a.max_hp) &&
               read(key,kChar_Shield,a.shield) && read(key,kChar_DivineShield,a.divine) &&
               read(key,kChar_Dead,dead) && read(key,kChar_Facing,a.dx) && read(key,kChar_Facing+4,a.dy);
    a.dead=dead!=0;
    a.linked=read(key,kChar_TObj,object) && read(object,kTObj_Owner,owner) && owner==key &&
             read(object,kTObj_Tile,a.x) && read(object,kTObj_Tile+4,a.y);
    return a;
}

const void* character_list(const void* component) noexcept {
    static_assert(kComp_Entity==kTC_Scene);
    const void *entity=nullptr,*scene=nullptr,*holder=nullptr,*list=nullptr;
    return read(component,kComp_Entity,entity) && read(entity,kScene_Sub,scene) &&
        read(scene,kSub_Holder,holder) && read(holder,kHolder_List,list)?list:nullptr;
}

// Solo has no shared hash or authoritative split. Keep starting slots stable
// through a reorder, death or summon; never follow a missing actor's pointer.
bool solo_boundary(Battle& s,const void* tc) noexcept {
    const void *list=character_list(tc),*data=nullptr;
    uint32_t count=0;
    if (!read(list,kList_Count,count) || !count || count>roster_limit || !read(list,kList_Data,data))
        return false;
    const bool fresh=s.online || !s.ordinal || s.list!=list;
    if (fresh) {
        s={};
        s.ordinal=++ordinal;
        s.list=list;
        s.boundary.count=count;
    } else ++s.boundary.turn;
    auto& b=s.boundary;
    b.queue_read=read(tc,kTC_QueueCount,b.queue);
    for (unsigned i=0;i<b.count;++i) b.actors[i].present=false;
    for (unsigned i=0;i<count;++i) {
        const void* key=nullptr;
        uint64_t gen=0;
        if (!read(data,sizeof(void*)*i,key) || !generation(key,gen)) return false;
        const int index=fresh?int(i):match(b,key);
        if (index<0) continue;
        if (b.actors[index].present) return false;
        b.actors[index]=read_actor(key,gen);
    }
    b.membership=true;
    return true;
}
void skills(Poll& p,const void* actor) noexcept {
    const void* cat=nullptr;
    if (read(actor,kChar_CatData,cat)) read(cat,kCatData_Uid,p.uid);
    auto add=[&](uint8_t kind,uint8_t index,const void* base,size_t offset) {
        const void* ptr=nullptr;
        if (!read(base,offset,ptr)) return false;
        if (ptr) {
            auto& skill=p.skills[p.count++];
            skill.key=ptr;
            skill.kind=kind;
            skill.index=index;
            ability_gon_name(ptr,skill.name,sizeof(skill.name));
        }
        return true;
    };
    if (!add(SLOT_MOVE,0,actor,kCharAbilMove) || !add(SLOT_ATTACK,0,actor,kCharAbilAttack) ||
        !add(SLOT_BONUS,0,actor,kCharAbilBonus)) return;
    uint32_t spells=0;
    const void* data=nullptr;
    if (!read(actor,kCharSpellCount,spells) || spells>spell_limit) return;
    if (spells && !read(actor,kCharSpellData,data)) return;
    for (uint8_t i=0;i<spells;++i) if (!add(SLOT_SPELL,i,data,i*sizeof(void*))) return;
    p.complete=true;
}

Skill* bound_skill(Poll& p,AbilitySlot slot,const void* ability) noexcept {
    Skill* found=nullptr;
    for (unsigned i=0;i<p.count;++i) {
        auto& s=p.skills[i];
        if (s.key!=ability) continue;
        if (found || slot.kind!=s.kind || slot.index!=s.index) return nullptr;
        found=&s;
    }
    return found;
}

// A local preview is a cursor observation, not a legality check. Never
// call the game's range/AOE code here: it may apply statuses or draw RNG.
Preview preview(Poll& p,const void* brain,const void* actor) noexcept {
    if (p.intercepted) return {"not_local"};
    const void *subject=nullptr,*ability=nullptr,*caster=nullptr;
    if (!read(actor,kChar_Brain,subject) || subject!=brain ||
        !read(brain,kPBrain_Ability,ability)) return {};
    if (!ability) return {"none"};
    if (!p.complete || !read(ability,kAbility_Character,caster) || caster!=actor)
        return {"unverified_slot"};
    const auto slot=ability_slot_of(actor,ability);
    if (slot.kind<SLOT_MOVE || slot.kind>SLOT_SPELL || ability_from_slot(actor,slot)!=ability)
        return {"unverified_slot"};
    if (bound_skill(p,slot,ability)) {
        Preview result{"observed",slot};
        if (!read(brain,kPBrain_Target,result.target) || !read(brain,kPBrain_Dir,result.direction)) return {};
        return result;
    }
    return {"unverified_slot"};
}

bool selectable_preview(const void* brain,const Preview& cursor) noexcept {
    uint32_t queued=0,phase=0;
    // Native queue type zero yields TA_None (1) from OnRequestAction.
    if (!read(brain,kPBrain_QueuedType,queued) || queued ||
        !read(brain,kPBrain_SelectionPhase,phase)) return false;
    return cursor.slot.kind?phase==1:phase==0 && !std::strcmp(cursor.reason,"none");
}

bool origin_of(const void* actor,TargetPoint& tile) noexcept {
    const void *object=nullptr,*owner=nullptr;
    return read(actor,kChar_TObj,object) && read(object,kTObj_Owner,owner) && owner==actor &&
           read(object,kTObj_Tile,tile) && tile.x>=0 && tile.x<1024 && tile.y>=0 && tile.y<1024;
}

#ifdef MGMP_LOCAL_HOME_PROBE
// The lockstep hash deliberately retains its opening roster. A later AI
// can be the last native apply before the next player input. Append only
// diagnostic slots, in scene order, and compare them via the roster tag.
// Keep departed slots for receipts. Never follow a retained pointer.
bool include_late_ai(Boundary& b,const Boundary& previous,const void* list) noexcept {
    const unsigned opening=b.count;
    while (b.count<previous.count) {
        auto& row=b.actors[b.count];
        row=previous.actors[b.count];
        row.present=false;
        ++b.count;
    }
    if (!b.membership) return false;
    const void* data=nullptr;
    uint32_t n=0;
    if (!read(list,kList_Count,n) || !n || n>roster_limit || !read(list,kList_Data,data)) return false;
    for (unsigned i=0;i<n;++i) {
        const void *key=nullptr,*brain=nullptr,*subject=nullptr;
        uint64_t gen=0;
        if (!read(data,i*sizeof(void*),key) || !generation(key,gen)) return false;
        const int slot=match(b,key);
        if (slot>=0 && unsigned(slot)<opening) continue;
        if (!read(key,kChar_Brain,brain)) return false;
        if (!brain) continue;
        const auto* kind=controller_name(brain);
        if (std::strcmp(kind,"generic") && std::strcmp(kind,"pattern")) continue;
        if (!read(brain,kBrain_Character,subject) || subject!=key) return false;
        const unsigned index=slot<0?b.count:unsigned(slot);
        if (index==roster_limit || b.actors[index].present) return false;
        auto& row=b.actors[index];
        row=read_actor(key,gen);
        if (row.owner!=Control::AI || !row.readable) return false;
        if (slot<0) ++b.count;
    }
    return true;
}

// A second input within a turn can follow movement, a kill or knockback.
// Walk the requesting actor's current scene, never a stored object. Keep
// the hashed NextTurn rows unchanged even when a slot has disappeared.
bool occupants(Poll& p,const void* actor) noexcept {
    const void *list=character_list(actor),*data=nullptr;
    uint32_t count=0;
    if (!list || list!=sample.list || !read(list,kList_Count,count) || !count ||
        count>roster_limit || !read(list,kList_Data,data)) return false;
    bool seen[roster_limit]{};
    for (unsigned i=0;i<count;++i) {
        const void* key=nullptr;
        if (!read(data,sizeof(void*)*i,key) || !key) return false;
        const int slot=match(sample.boundary,key);
        if (slot<0) continue; // never assign a new slot inside a turn
        if (seen[slot]) return false;
        seen[slot]=true;
        uint8_t dead=0;
        int hp=0;
        if (!read(key,kChar_Dead,dead) || !read(key,kChar_HP,hp)) return false;
        auto& row=p.occupants[slot];
        if (!dead && hp>0 && origin_of(key,row.tile)) row.hp=hp;
    }
    return p.occupants[p.slot].hp>0;
}
#endif

Json hex64(uint64_t v) {
    if (!v) return nullptr;
    char buf[17]{};
    std::snprintf(buf,sizeof(buf),"%016llx",static_cast<unsigned long long>(v));
    return buf;
}
const char* owner(Control c) {
    switch (c) {
        case Control::AI: return "ai";
        case Control::Solo: return "solo";
        case Control::Host: return "host";
        case Control::Guest: return "guest";
        default: return "unknown";
    }
}
constexpr const char* labels[]={"","move","attack","bonus","spell"};
Json application(const Apply& a) {
    Json result={{"turn",a.turn},{"actor",a.slot<0?Json(nullptr):Json(a.slot)},
                 {"kind",a.type==TA_Ability?"ability":"endturn"}};
    if (a.type==TA_Ability) {
        // Melee can encode the attacker's own tile plus a direction.
        result["target"]={a.x,a.y};
        result["direction"]={a.dx,a.dy};
    }
    return result;
}
bool link_matches(const Link& link,const Boundary& b) noexcept {
    return link.active && link.snapped && link.controlled && link.barrier_open &&
           !link.halted && !link.diverged && !link.desyncs && link.id==b.id && link.next_turn==b.turn+1;
}
void copy_receipt(BattleInput& result,const Player& record) noexcept {
    result.player_sequence=record.sequence;
    result.player_request=record.request;
    result.player_actor=record.decision.slot;
    result.player_turn=record.decision.turn;
    result.player_owner=record.owner;
    result.player_ended=record.decision.type==TA_EndTurn;
    result.player_skill=record.skill;
    result.player_target={record.decision.x,record.decision.y};
    result.player_direction={record.decision.dx,record.decision.dy};
}
Json player_json(const Player& player,bool online) {
    auto r=application(player.decision);
    r["owner"]=owner(player.owner);
    r["request"]=player.request;
    r[online?"applied":"native_index"]=player.sequence;
    if (player.decision.type==TA_Ability)
        r["skill"]={{"kind",labels[player.skill.kind]},{"index",player.skill.index}};
    return r;
}
Json outside_battle(bool show_previous) {
    Json out={{"observed",false},{"reason","outside_battle"}};
    {Access lock;if (!sample.ordinal && !terminal.id) return out;}
    const auto link=read_lockstep();
    Terminal saved;
    {
        Access lock;
        if (sample.ordinal) {
            const auto& b=sample.boundary;
            terminal={};
            if (sample.online && sample.saw_first_turn && !sample.pending.sequence &&
                b.membership && b.queue_read && b.rng && b.state && link_matches(link,b))
                terminal={b.id,sample.applies,b.turn,b.count,sample.player_base,sample.last,sample.player};
            sample={};
        }
        if (!terminal.matches(link)) terminal={};
        saved=terminal;
    }
    if (show_previous && saved.id) {
        auto& v=out["previous"]={{"battle_id",hex64(saved.id)},{"turn",saved.turn},{"count",saved.count},
            {"player_base",saved.base},{"native_applies",saved.applies},
            {"actions",{{"sent",link.sent},{"applied",link.applied},{"pending",link.pending},
                        {"outstanding",link.outstanding}}}};
        if (saved.applies) v["last_apply"]=application(saved.last);
        if (saved.player.sequence) v["last_player"]=player_json(saved.player,true);
    }
    return out;
}
// Called only after PlayerBrain or the peer decision path has produced a
// decision. Never infer a player choice from the actor's owner alone.
Player decision(const Link& link,const void* actor,const TurnAction& a,bool remote) noexcept {
    const auto& b=sample.boundary;
    const auto& p=sample.poll;
    if (!sample.ordinal || !b.membership || !p.waiting || p.intercepted!=remote ||
        p.slot<0 || match(b,actor)!=p.slot || GetTickCount64()-p.tick>max_poll_age) return {};
    const auto& row=b.actors[p.slot];
    if (!row.present) return {};
    Player result;
    result.owner=row.owner;
    result.request=p.request;
    if (sample.online) {
        if (!link_matches(link,b) || link.outstanding==remote ||
            (remote?!link.applied:(!link.sent || link.applied==UINT32_MAX)) ||
            (row.owner!=Control::Host && row.owner!=Control::Guest)) return {};
        // The receiver counts at choice, the sender counts at native apply.
        result.sequence=link.applied+(remote?0:1);
    } else {
        if (remote || link.active || row.owner!=Control::Solo || sample.applies>=UINT32_MAX) return {};
        result.sequence=uint32_t(sample.applies)+1;
    }
    auto& d=result.decision;
    d.slot=p.slot;
    d.turn=b.turn;
    if (a.type==TA_EndTurn || (!remote && a.type==4)) d.type=TA_EndTurn;
    else if (a.type==TA_Ability) {
        d.type=TA_Ability;
        result.skill=ability_slot_of(actor,a.ability);
        if (result.skill.kind<SLOT_MOVE || result.skill.kind>SLOT_SPELL) return {};
        d.x=a.target_x; d.y=a.target_y; d.dx=a.dir_x; d.dy=a.dir_y;
    } else return {};
    return result;
}
Json actor_json(const Actor& a,unsigned slot,bool membership) {
    Json r={{"slot",slot},{"owner",owner(a.owner)},{"present",membership?Json(a.present):Json(nullptr)},
            {"readable",membership && a.present && a.readable}};
    if (!membership || !a.present || !a.readable) return r;
    r["controller"]=a.controller;
    r["hp"]=a.hp;
    r["max_hp"]=a.max_hp;
    r["shield"]=a.shield;
    r["divine_shield"]=a.divine;
    r["dead"]=a.dead;
    r["facing"]={a.dx,a.dy};
    if (a.linked) r["tile"]={a.x,a.y};
    else r["tile"]=nullptr;
    if (a.passives_read) {
        r["passives"]={{"count",a.passive_count},{"hash",hex64(a.passive_hash)}};
    }
    return r;
}
} // namespace

uint64_t previous_battle_id() noexcept {
    const auto link=read_lockstep();
    Access lock;
    return !sample.ordinal && terminal.matches(link)?terminal.id:0;
}

void forget_battle() noexcept {
    Access lock;
    terminal={};
    if (sample.ordinal) sample={};
}

void battle_boundary(const void* tc,bool online) noexcept {
    if (!enabled()) return;
    Boundary b{};
    Link link{};
    if (online) link=read_lockstep(&b);
    Access lock;
    terminal={};
    if (online) {
        if (!link.active || !b.count || !b.id || b.turn+1!=link.next_turn) {sample={};return;}
        if (!sample.online || b.id!=sample.boundary.id || !b.turn) {
            sample={};
            sample.ordinal=++ordinal;
            sample.saw_first_turn=b.turn==0;
            sample.player_base=link.applied;
        }
        sample.online=true;
#ifdef MGMP_LOCAL_HOME_PROBE
        sample.list=character_list(tc);
        b.membership=include_late_ai(b,sample.boundary,sample.list);
#endif
        sample.boundary=b;
    } else if (!solo_boundary(sample,tc)) {sample={};return;}
    // NextTurn only. Even scenery occupies AI slots. A controller type
    // is evidence of behaviour, never proof of faction or hostility.
    auto& boundary=sample.boundary;
    if (boundary.membership) for (unsigned i=0;i<boundary.count;++i) {
        auto& row=boundary.actors[i];
        uint64_t gen=0;
        const void* brain=nullptr;
        row.controller="unknown";
        if (row.present && row.readable && generation(row.key,gen) && gen==row.generation &&
            read(row.key,kChar_Brain,brain) && brain) row.controller=controller_name(brain);
    }
    sample.tick=GetTickCount64();
    sample.poll={};
    sample.pending={};
}

// This is called only on return to the player's native targeting loop. The
// output belongs to the game. Copy it before it is freed and require one
// more matching idle poll before publishing it. A missed query expires it.
void battle_targets(const void* ability,const NativeTargets* values,uint32_t mode,TargetPoint from) noexcept {
    if (!enabled()) return;
    Access lock;
    auto& p=sample.poll;
    p.captured={};
    const auto now=GetTickCount64();
    if (!p.waiting || p.intercepted || !p.complete || !values || p.slot<0 ||
        sample.pending.sequence || now-p.tick>max_poll_age || mode>2) return;
    const void *actor=nullptr,*brain=nullptr,*selected=nullptr;
    uint32_t actual=0;
    TargetPoint origin{};
    if (!read(ability,kAbility_Character,actor) || match(sample.boundary,actor)!=p.slot ||
        !read(actor,kChar_Brain,brain) || brain!=p.brain || !read(brain,kPBrain_Ability,selected) ||
        selected!=ability || !read(ability,kAbility_TargetMode,actual) || actual!=mode ||
        !origin_of(actor,origin) || (mode && !(from==origin))) return;
    const auto slot=ability_slot_of(actor,ability);
    if (!bound_skill(p,slot,ability) || ability_from_slot(actor,slot)!=ability) return;
    NativeTargets v{};
    auto& list=p.captured.list;
    if (!read(values,0,v) || v.count>target_limit || v.count>v.capacity || v.capacity>4096 ||
        (v.count && (!v.data || !mem_read(v.data,list.points,v.count*sizeof(TargetPoint))))) return;
    for (unsigned i=0;i<v.count;++i) {
        const auto [x,y]=list.points[i];
        if (mode ? (x< -1 || x>1 || y< -1 || y>1 || (!x && !y)) :
                   (x<0 || x>=1024 || y<0 || y>=1024)) return;
        for (unsigned j=0;j<i;++j) if (list.points[i]==list.points[j]) return;
    }
    list.observed=true;
    list.mode=mode;
    list.count=v.count;
    list.origin=origin;
    p.captured.key=ability;
    p.captured.tick=now;
}

void battle_poll(const void* brain,const void* result,bool intercepted) noexcept {
    if (!enabled()) return;
    const void* actor=nullptr;
    uint32_t type=0;
    const bool known=read(brain,kBrain_Character,actor) && read(result,0,type);
    TurnAction a{};
    const bool choice=known && (type==TA_Ability || type==TA_EndTurn || type==4) && read(result,0,a);
    const auto link=choice?read_lockstep():Link{};
    Access lock;
    auto& p=sample.poll;
    if (choice) sample.pending=decision(link,actor,a,intercepted);
    if (!sample.ordinal || !known || type!=TA_None) {p={};return;}
    const int slot=match(sample.boundary,actor);
    const auto now=GetTickCount64();
    if (slot<0 || !sample.boundary.membership || !sample.boundary.actors[slot].present) {p={};return;}
    const bool same=p.waiting && p.slot==slot && p.intercepted==intercepted &&
                    p.brain==brain && now-p.tick<=max_poll_age;
    if (!same) {
        p={};
        p.slot=slot;
        p.request=++request;
        p.brain=brain;
        p.waiting=true;
        p.intercepted=intercepted;
        skills(p,actor);
#ifdef MGMP_LOCAL_HOME_PROBE
        if (sample.online && !intercepted) p.board=occupants(p,actor);
#endif
    }
    // The selected ability or hovered tile can change without a new request.
    p.preview=preview(p,brain,actor);
    p.can_select=!intercepted && p.complete && selectable_preview(brain,p.preview);
    p.targets={};
    TargetPoint origin{};
    const auto& c=p.captured;
    if (p.can_select && c.key && now-c.tick<=max_poll_age &&
        bound_skill(p,p.preview.slot,c.key) && origin_of(actor,origin) && origin==c.list.origin)
        p.targets=c.list;
    p.captured={};
    ++p.sequence;
    p.tick=now;
    if (!sample.online) sample.boundary.actors[slot].owner=Control::Solo;
}

void battle_button_updated(const void* button) noexcept {
    BarScope::updated(button);
    const EndButton current=inspect_end_button(button);
    if (!current.found) return;
    Access lock;
    auto& p=sample.poll;
    if (!p.waiting || p.slot<0 || p.intercepted || !sample.ordinal) return;
    const auto& row=sample.boundary.actors[p.slot];
    p.button_tick=GetTickCount64();
    p.button_blocked=current.blocked;
    if (!current.blocked && (row.key!=current.subject || row.generation!=current.generation))
        p.button_blocked="wrong_subject";
}

void battle_bar_finished() noexcept {
    Access lock;
    auto& p=sample.poll;
    const auto now=GetTickCount64();
    if (!sample.ordinal || !p.waiting || p.slot<0 || p.intercepted || now-p.tick>max_poll_age) return;
    for (unsigned i=0;i<p.count;++i) p.skills[i].selection=nullptr;
    p.bar_tick=now;
    p.bar_issue="unverified_binding";
    if (!p.complete) return;
    SkillBar bar{};
    if (auto failure=inspect_skill_bar(bar)) {p.bar_issue=failure;return;}
    const auto& row=sample.boundary.actors[p.slot];
    if (row.key!=bar.subject || row.generation!=bar.generation || p.brain!=bar.brain) {
        p.bar_issue="wrong_subject";
        return;
    }
    for (unsigned i=0;i<bar.count;++i) {
        const auto& item=bar.items[i];
        auto* skill=bound_skill(p,item.slot,item.ability);
        if (!skill) return; // A single ambiguous slot invalidates the entire sample.
        skill->selection=item.blocked?item.blocked:"available";
    }
    p.bar_issue=nullptr;
}

SkillMatch current_skill_button(const void* button,AbilitySlot desired,bool& press) noexcept {
    if (!button || !BarScope::current(button)) return SkillMatch::Other;
    SkillBar bar{};
    if (inspect_skill_bar(bar,button)) return SkillMatch::Invalid;
    const SkillBar::Item* found=nullptr;
    for (unsigned i=0;i<bar.count;++i) if (bar.items[i].candidate) found=&bar.items[i];
    if (!found || !lab::same_slot(found->slot,desired)) return SkillMatch::Other;
    Access lock;
    auto& p=sample.poll;
    if (!p.waiting || p.intercepted || p.slot<0 || p.brain!=bar.brain || found->blocked ||
        !bound_skill(p,desired,found->ability)) return SkillMatch::Invalid;
    const auto& row=sample.boundary.actors[p.slot];
    if (row.key!=bar.subject || row.generation!=bar.generation) return SkillMatch::Invalid;
    const auto cursor=preview(p,bar.brain,bar.subject);
    if (!selectable_preview(bar.brain,cursor) || !lab::same_slot(p.preview.slot,cursor.slot))
        return SkillMatch::Invalid;
    press=found->press;
    return SkillMatch::Ready;
}

void battle_apply(const void* tc,const void* action) noexcept {
    if (!enabled()) return;
    TurnAction ta{};
    if (!read(action,0,ta) || (ta.type!=TA_Ability && ta.type!=TA_EndTurn)) return;
    const auto link=read_lockstep();
    Access lock;
    if (!sample.ordinal) return;
    const auto* actor=ta.actor?ta.actor:current_actor(tc);
    sample.poll={};
    ++sample.applies;
    sample.last={match(sample.boundary,actor),ta.type,sample.boundary.turn,
                 ta.type==TA_Ability?ta.target_x:0,ta.type==TA_Ability?ta.target_y:0,
                 ta.type==TA_Ability?ta.dir_x:0,ta.type==TA_Ability?ta.dir_y:0};
    const auto& pending=sample.pending;
    const auto& want=pending.decision;
    const auto& got=sample.last;
    const bool counted=sample.online?
        link_matches(link,sample.boundary) && !link.outstanding && link.applied==pending.sequence:
        !link.active && pending.owner==Control::Solo && pending.sequence==sample.applies;
    if (pending.sequence && counted && got.slot==want.slot && got.turn==want.turn &&
        got.type==want.type && got.x==want.x && got.y==want.y && got.dx==want.dx && got.dy==want.dy &&
        (got.type==TA_EndTurn || ability_from_slot(actor,pending.skill)==ta.ability))
        sample.player=pending;
    sample.pending={};
}

void begin_target_update(const void* brain) noexcept {
    Access lock;
    auto& p=sample.poll;
    if (p.waiting && !p.intercepted && p.brain==brain) p.captured={};
}

bool battle_aim(uint64_t request_id,AbilitySlot skill,uint32_t mode,TargetPoint point,
                Aim& out,const void* brain,bool edge) noexcept {
    if (!enabled() || mode>2 || !skill.kind || (edge && !brain)) return false;
    Access lock;
    auto& p=sample.poll;
    const auto now=GetTickCount64();
    if (!p.waiting || !p.can_select || p.intercepted || p.slot<0 || p.request!=request_id ||
        !lab::same_slot(skill,p.preview.slot) || sample.pending.sequence || now-p.tick>max_poll_age ||
        (brain && brain!=p.brain)) return false;
    const auto contains=[&](const TargetList& list) {
        if (list.observed && list.mode==mode && list.origin==p.targets.origin)
            for (unsigned i=0;i<list.count;++i) if (list.points[i]==point) return true;
        return false;
    };
    if (!contains(p.targets)) return false;
    out={};
    out.origin=p.targets.origin;
    if (!brain) return true; // command admission uses the published copy only
    const void *actor=nullptr,*ability=nullptr;
    uint32_t live_mode=0;
    TargetPoint origin{};
    if (!read(brain,kBrain_Character,actor) || match(sample.boundary,actor)!=p.slot ||
        !origin_of(actor,origin) || !(origin==out.origin) || !read(brain,kPBrain_Ability,ability) ||
        !bound_skill(p,skill,ability) || !read(ability,kAbility_TargetMode,live_mode) || live_mode!=mode ||
        !selectable_preview(brain,p.preview) || !lab::same_slot(preview(p,brain,actor).slot,skill)) return false;
    // Tile mode queries the list before querying the cursor. Both direction
    // modes ask for it between the cursor and the native confirmation edge.
    if ((edge || !mode) && (p.captured.key!=ability || now-p.captured.tick>max_poll_age ||
                            !contains(p.captured.list))) return false;
    out.cursor=point;
    out.target=mode?origin:point;
    if (mode) {
        uint8_t invert=0;
        if (!read(ability,kAbility_InvertDirection,invert) || invert>1) return false;
        const int sign=invert?-1:1;
        out.cursor={origin.x+sign*point.x,origin.y+sign*point.y};
    }
    if (!edge) return true;
    TargetPoint target{};
    if (!read(brain,kPBrain_Target,target) || !(target==out.target) ||
        !read(brain,kPBrain_Dir,out.direction)) return false;
    const auto [x,y]=out.direction;
    return mode?out.direction==point:(x>=-1 && x<=1 && y>=-1 && y<=1);
}

BattleInput battle_input(const EndButton* current,AbilitySlot desired) noexcept {
    BattleInput result;
    auto& l=result.link;
    l=read_lockstep();
    Access lock;
    if (!sample.ordinal && terminal.matches(l)) {
        // Receipt lookup only. valid and button_ready remain false.
        result.id=terminal.id;
        result.turn=terminal.turn;
        result.native_applies=terminal.applies;
        if (terminal.player.sequence) copy_receipt(result,terminal.player);
        return result;
    }
    const auto& b=sample.boundary;
    if (!sample.ordinal || sample.online!=l.active) return result;
    if (sample.online && (!sample.saw_first_turn || !link_matches(l,b) || !b.id)) return result;
    result.id=sample.online?b.id:sample.ordinal;
    result.turn=b.turn;
    result.native_applies=sample.applies;
    const auto& record=sample.player;
    if (record.sequence && (sample.online?l.applied==record.sequence:record.owner==Control::Solo))
        copy_receipt(result,record);
    const auto& p=sample.poll;
    const auto now=GetTickCount64();
    if (!b.membership || !b.queue_read || !p.waiting || !p.request || p.slot<0 || p.intercepted ||
        now-p.tick>max_poll_age || sample.pending.sequence) return result;
    const auto& row=b.actors[p.slot];
    if (!row.present || !row.readable || !row.linked || row.dead || row.hp<=0) return result;
    if (sample.online) {
        if (!b.rng || !b.state || l.agreements<=b.turn || l.pending || l.outstanding ||
            l.applied<sample.player_base || (l.applied!=sample.player_base && !result.player_sequence) ||
            (row.owner!=Control::Host && row.owner!=Control::Guest)) return result;
    } else if (row.owner!=Control::Solo || sample.applies>=UINT32_MAX) return result;
    if (current && (!current->found || current->blocked || current->subject!=row.key ||
                    current->generation!=row.generation)) return result;
    result.request=p.request;
    result.actor=p.slot;
    result.owner=row.owner;
    result.valid=true;
    result.poll_sequence=p.sequence;
    result.can_select=p.can_select;
    result.preview=p.preview.slot;
    if (desired.kind && p.can_select && !p.bar_issue && p.bar_tick && now-p.bar_tick<=max_poll_age) {
        for (unsigned i=0;i<p.count;++i) {
            const auto& k=p.skills[i];
            if (desired.kind==k.kind && desired.index==k.index && k.selection &&
                !std::strcmp(k.selection,"available")) result.skill_ready=true;
        }
    }
    result.button_ready=p.button_tick && now-p.button_tick<=max_poll_age && !p.button_blocked;
    return result;
}

Json battle_snapshot(bool in_battle,bool can_play,uint64_t now,bool show_previous) {
    if (!in_battle) return outside_battle(show_previous);
    Battle s;
    {Access lock;s=sample;}
    const auto link=read_lockstep();
    Json out={{"observed",false},{"lockstep",link.active},{"halted",link.halted},
              {"diverged",link.diverged},{"waiting_input",false}};
    if (link.active) {
        out["actions"]={{"sent",link.sent},{"applied",link.applied},{"pending",link.pending},
                        {"outstanding",link.outstanding}};
        out["desyncs"]=link.desyncs;
        out["agreements"]=link.agreements;
        out["control_checked"]=link.controlled;
        out["barrier_open"]=link.barrier_open;
    }
    const auto& b=s.boundary;
    if (!s.ordinal || s.online!=link.active ||
        (s.online && (!link.snapped || link.id!=b.id || link.next_turn!=b.turn+1))) {
        out["reason"]="no_current_boundary";
        return out;
    }
    out["observed"]=true;
    out["ordinal"]=s.ordinal;
    out["battle_id"]=hex64(b.id);
    out["turn"]=b.turn;
    out["boundary_ms"]=s.tick;
    out["membership_read"]=b.membership;
    out["rng_hash"]=hex64(b.rng);
    out["state_hash"]=hex64(b.state);
    out["queue_depth"]=b.queue_read?Json(b.queue):Json(nullptr);
    out["native_applies"]=s.applies;
    if (s.applies) out["last_apply"]=application(s.last);
    if (s.online && s.saw_first_turn) out["player_base"]=s.player_base;
    const auto& player=s.player;
    if (player.sequence && (s.online?(link.applied==player.sequence && link_matches(link,b)):
                            player.owner==Control::Solo)) {
        out["last_player"]=player_json(player,s.online);
    }
    auto& rows=out["actors"]=Json::array();
    for (unsigned i=0;i<b.count;++i) rows.push_back(actor_json(b.actors[i],i,b.membership));
    const auto& p=s.poll;
    out["input"]=nullptr;
    if (can_play && !link.halted && !link.diverged && p.waiting && now>=p.tick &&
        now-p.tick<=max_poll_age && (!s.online || (link.controlled && link.barrier_open))) {
        const auto& a=b.actors[p.slot];
        auto& input=out["input"];
        out["waiting_input"]=true;
        input={{"actor",p.slot},{"owner",owner(a.owner)},{"local_poll",!p.intercepted},
               {"request",p.request},{"poll_ms",p.tick},{"slots_read",p.complete},
               {"slots",Json::array()},{"legal_targets",nullptr}};
#ifdef MGMP_LOCAL_HOME_PROBE
        if (p.board) {
            auto& board=input["occupants"]=Json::array();
            for (unsigned i=0;i<b.count;++i) {
                const auto& row=p.occupants[i];
                if (row.hp>0) board.push_back({{"tile",{row.tile.x,row.tile.y}},{"hp",row.hp}});
                else board.push_back(nullptr);
            }
        }
#endif
        {
            const auto* reason=p.intercepted?"not_local":
                (!p.button_tick || now<p.button_tick || now-p.button_tick>max_poll_age)?"unobserved":
                p.button_blocked;
            input["end_turn"]={{"ready",!reason},{"reason",reason?reason:"available"}};
        }
        const auto* issue=p.intercepted?"not_local":
            (!p.bar_tick || now<p.bar_tick || now-p.bar_tick>max_poll_age)?"unobserved":p.bar_issue;
        input["button_status"]=issue?issue:"observed";
        input["can_select"]=p.can_select && !issue;
        auto& buttons=input["buttons"]=Json::array();
        const auto& cursor=p.preview;
        input["preview_status"]=cursor.reason;
        input["preview"]=nullptr;
        if (cursor.slot.kind>=SLOT_MOVE && cursor.slot.kind<=SLOT_SPELL) {
            input["preview"]={{"skill",{{"kind",labels[cursor.slot.kind]},{"index",cursor.slot.index}}},
                              {"target",{cursor.target[0],cursor.target[1]}},
                              {"direction",{cursor.direction[0],cursor.direction[1]}}};
            const auto& t=p.targets;
            if (!issue && p.can_select && t.observed) {
                auto values=Json::array();
                for (unsigned i=0;i<t.count;++i) values.push_back({t.points[i].x,t.points[i].y});
                input["legal_targets"]={{"skill",input["preview"]["skill"]},{"mode",t.mode},
                                        {"origin",{t.origin.x,t.origin.y}},{"values",std::move(values)}};
            }
        }
        if (p.uid>0) input["cat_id"]=std::to_string(p.uid);
        for (unsigned i=0;i<p.count;++i) {
            const auto& k=p.skills[i];
            input["slots"].push_back({{"kind",labels[k.kind]},{"index",k.index},{"name",k.name}});
            if (!issue && k.selection)
                buttons.push_back({{"skill",{{"kind",labels[k.kind]},{"index",k.index}}},
                                   {"ready",!std::strcmp(k.selection,"available")},{"reason",k.selection}});
        }
    }
    return out;
}
} // namespace mgmp::inspect
