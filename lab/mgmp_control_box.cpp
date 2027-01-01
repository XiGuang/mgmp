// Local lab residents only. Use the same native place_cat as the drop
// handler. It asks the target to accept, removes from the original area on
// success and maintains both the area's roster and the actor's location.
#include "mgmp_control_box.h"
#include "mgmp_house_internal.h"
#include "mgmp_inspect.h"
#include "mgmp_inspect_components.h"
#include "mgmp_leave.h"
#include "mgmp_mem.h"
#include "mgmp_resolve.h"
#include "mgmp_rtti.h"
#include <algorithm>
#include <cstring>

namespace mgmp::control {
namespace {
template<class T>
bool read(const void* base,size_t off,T& value) {
    return base && mem_read(static_cast<const uint8_t*>(base)+off,&value,sizeof(value));
}
struct List {
    void** items=nullptr;
    uint32_t n=0;
    bool load(void* scene,int type) {
        // Native cache refresh belongs to the explicitly requested operation.
        // Never call this from an observer or while waiting for a result.
        return house_detail::get_cached_list(scene,type,&items,&n) && items && n && n<=4096;
    }
    void* at(uint32_t i) const {
        void* v=nullptr;
        return i<n && mem_read(items+i,&v,sizeof(v))?v:nullptr;
    }
};

// Only compare these identities with entries rediscovered in the live scene.
// Never dereference a saved pointer or choose an arbitrary alternative room.
struct Origin {
    uint64_t key=0;
    const void *scene=nullptr,*actor=nullptr,*room=nullptr;
} origins[2];

bool regular_room(void* scene,const void* expected,void*& out) {
    List areas;
    if (!expected || !areas.load(scene,kCompId_CatPlacementArea)) return false;
    for (uint32_t i=0;i<areas.n;++i) {
        void* area=areas.at(i);
        if (area!=expected) continue;
        const uintptr_t* vt=nullptr;
        uintptr_t slot=0;
        const auto pipe=addr_of(T_HousePipePlace),box=addr_of(T_ButchBoxPlace);
        if (!pipe || !box || !read(area,0,vt) ||
            !read(vt,kCPA_TryPlaceSlot*sizeof(uintptr_t),slot) || !slot ||
            slot==pipe || slot==box) return false;
        out=area;
        return true;
    }
    return false;
}
} // namespace

const char* plan_placement(void* manager,Op op,uint64_t cat,Placement& p) {
    p={};
    void* held=nullptr;
    if (!read(manager,kHCatClick_HeldCat,held) || held) return "drag_in_progress";
    const void* scene=nullptr;
    bool suspended=true;
    const auto* image=inspect_solo_home();
    expedition::Home home;
    if (!image || expedition::read_home(*image,home,true) ||
        !leave_find_scene(kScene_House,&scene,&suspended) || !scene || suspended)
        return "home_unavailable";
    const expedition::Candidate* resident=nullptr;
    for (const auto& c:home.cats) if (c.cat.key==cat) {
        if (resident) return "ineligible_cat";
        resident=&c;
    }
    if (!resident) return "ineligible_cat";
    p.scene=const_cast<void*>(scene);
    p.cat=cat;
    p.adding=op==Op::BoxAdd;
    p.place=reinterpret_cast<house_detail::FnPlaceCat>(addr_of_call(C_CatPlacementPlaceCat));
    List list;
    if (!p.place || !list.load(p.scene,kCompId_HouseCat)) return "placement_unavailable";
    for (uint32_t i=0;i<list.n;++i) {
        auto* actor=list.at(i);
        uint64_t id=0;
        if (!read(actor,kHCat_CatId,id)) return "unreadable_actor";
        if (id!=cat) continue;
        if (p.actor) return "ambiguous_actor";
        p.actor=actor;
    }
    uint8_t exists=0,departed=1;
    void* location=nullptr;
    if (!p.actor || !read(p.actor,kHCat_Exists,exists) || exists!=1 ||
        !read(p.actor,kHCat_Departed,departed) || departed ||
        !read(p.actor,kHCat_CurrentLocation,location) || !house_allows_special_placement(p.actor))
        return "actor_unavailable";
    if (!list.load(p.scene,kCompId_ButchBox) || list.n!=1 || !(p.box=list.at(0)))
        return "box_unavailable";
    uint32_t n=0;
    const void* data=nullptr;
    void* actors[4]{};
    if (!read(p.box,kBox_ActorCount,n) || n!=4 || !read(p.box,kBox_SeatCount,n) || n!=4 ||
        !read(p.box,kBox_Actors,data) || !read(data,0,actors)) return "unreadable_box";
    bool present=false;
    for (auto* actor:actors) if (actor) {
        uint64_t id=0;
        if (!read(actor,kHCat_CatId,id) || !id || id>INT64_MAX || (actor==p.actor)!=(cat==id))
            return "unreadable_box";
        if (id==cat) {
            if (present) return "unreadable_box";
            present=true;
        } else {
            if (p.other) return "box_limit";
            p.other=id;
        }
    }
    if (present!=(location==p.box)) return "inconsistent_location";
    if (p.adding) {
        if (present) return "already_boxed";
        if (!house_box_can_place(p.box)) return "box_limit";
        if (location) {
            if (!regular_room(p.scene,location,p.room)) return "room_unavailable";
        } else {
            // Adult strays have no return area. A missing location alone
            // is never enough. Recheck the current active scene component
            // against both the committed placement and the click-time actor.
            std::vector<const void*> active;
            if (!resident->saved_outdoor ||
                !inspect::components::active(scene,kCompId_HouseCat,active) ||
                std::count(active.begin(),active.end(),p.actor)!=1) return "room_unavailable";
        }
    } else {
        if (!present) return "not_boxed";
        for (const auto& o:origins)
            if (o.key==cat && o.scene==scene && o.actor==p.actor &&
                regular_room(p.scene,o.room,p.room)) return nullptr;
        return "unknown_origin";
    }
    return nullptr;
}

const char* perform_placement(const Placement& p) {
    auto* target=p.adding?p.box:p.room;
    p.place(target,p.actor);
    void* actual=nullptr;
    if (!read(p.actor,kHCat_CurrentLocation,actual) || actual!=target) return "native_placement_rejected";
    for (auto& o:origins)
        if (o.key==p.cat || o.scene!=p.scene || o.key!=p.other) o={};
    if (p.adding && p.room) {
        for (auto& o:origins) if (!o.key) {
            o={p.cat,p.scene,p.actor,p.room};
            break;
        }
    }
    return nullptr;
}

bool observed_placement(Op op,uint64_t cat,uint64_t other) {
    uint64_t ids[4]{};
    size_t count=0;
    if (!inspect_solo_box(ids,count) || count!=size_t(op==Op::BoxAdd)+size_t(other!=0))
        return false;
    return (op!=Op::BoxAdd || std::count(ids,ids+count,cat)==1) &&
           (!other || std::count(ids,ids+count,other)==1);
}

// The clip registered as "yes" need not set Button::name. The first
// YesNoPrompt::init callback belongs to that clip, the second to "no".
// Button::Click reads the std::function target at +240. Wait for the same
// enabled state / cooldown that the original non-forced click tests.
bool prompt_yes_button(void* button) {
    const void *handler=nullptr,*prompt=nullptr,*panel=nullptr,*renderer=nullptr,*clip=nullptr;
    char type[256]{};
    uint8_t blocked=1,flags=0;
    int mode=1;
    double wait=0,elapsed=0;
    constexpr char yes[]=".?AV?$_Func_impl_no_alloc@V<lambda_1>@?1??init@YesNoPrompt@glaiel@@";
    return read(button,240,handler) && handler &&
        !strncmp(rtti_class_name(handler,type,sizeof(type)),yes,sizeof(yes)-1) &&
        read(handler,8,prompt) && read(prompt,0x40,panel) && read(panel,kPanel_Renderer,renderer) &&
        read(renderer,kRenderer_Graphics,clip) && read(clip,9,flags) && !(flags&2) &&
        // The prompt discards input while its root MovieClip is playing.
        // Wait for the game to stop it. Do not send a speculative second click.
        read(button,90,blocked) && !blocked &&
        read(button,89,blocked) && !blocked && read(button,764,mode) && mode!=1 &&
        read(button,96,wait) && read(button,104,elapsed) && wait<=elapsed;
}

// 1.1.21239 YesNoPrompt.
// Validate the owner and the exact native closure before inspecting its captures.
static const char* prompt_callback(void* button,const char* expected,const void*& callback) {
    const void *scene=nullptr,*owner=nullptr,*handler=nullptr,*prompt=nullptr;
    bool suspended=true;
    if (!leave_find_scene("YesNoPrompt",&scene,&suspended) || !scene || suspended ||
        !read(button,kComp_Scene,owner) || owner!=scene) return "prompt_owner";
    if (!prompt_yes_button(button) || !read(button,240,handler) ||
        !read(handler,8,prompt) || !prompt) return "prompt_missing";
    char type[192]{};
    if (strcmp(rtti_class_name(prompt,type,sizeof(type)),"glaiel::YesNoPrompt") ||
        !read(prompt,kComp_Scene,owner) || owner!=scene ||
        !read(prompt,0x58+0x38,callback) || !callback ||
        strcmp(rtti_class_name(callback,type,sizeof(type)),expected)) return "unexpected_prompt";
    return nullptr;
}

#ifdef MGMP_LOCAL_HOME_PROBE
const char* home_prompt(void* button,const inspect::MapChoice& q) {
    const void *callback=nullptr,*node=nullptr;
    constexpr char name[]=".?AV?$_Func_impl_no_alloc@V<lambda_1>@?P@??Click@MapNode@glaiel@@QEAAXXZ@X$$V@std@@";
    if (auto why=prompt_callback(button,name,callback)) return why;
    if (!read(callback,8,node) || !inspect::home_exit(q,node)) return "wrong_exit";
    return nullptr;
}
#endif

const char* departure_prompt(void* button,uint64_t a,uint64_t b) {
    const void* callback=nullptr;
    constexpr char name[]=".?AV?$_Func_impl_no_alloc@V<lambda_1>@?1??depart@ButchBox@glaiel@@QEAA_NXZ@X$$V@std@@";
    if (auto why=prompt_callback(button,name,callback)) return why;
    const void* data=nullptr;
    uint64_t ids[2]{};
    uint32_t n=0;
    if (!read(callback,0x14,n) || n!=2 || !read(callback,0x18,data) || !read(data,0,ids) ||
        !((ids[0]==a && ids[1]==b) || (ids[0]==b && ids[1]==a))) return "prompt_roster";
    return nullptr;
}
} // namespace mgmp::control
