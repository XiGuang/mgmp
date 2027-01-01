#include "../tools/mgmp_ctl.h"
#include "mgmp_inspect.h"
#include "mgmp_house_internal.h"
#include "mgmp_control.h"
#include "mgmp_resolve.h"
#include "mgmp_leave.h"
#include <cstring>
#ifdef MGMP_LOCAL_HOME_PROBE
#include "mgmp_local_event.h"
#endif
#ifdef MGMP_LAB_PAIR
#include <timeapi.h>
#endif
namespace fixture {
using namespace mgmp;
extern void (*place_in_fixture)(void*,void*);
namespace {
bool control_home=false, reject=false, mismatch=false;
bool watched=false;
std::string fresh_profile;
uint8_t actors[2][kHCat_CurrentLocation+sizeof(void*)]{};
uint8_t manager[kHCatClick_HeldCat+sizeof(void*)]{};
uint8_t box_data[kBox_Seats+sizeof(void*)]{};
uintptr_t room_vt[kCPA_TryPlaceSlot+1]{};
uintptr_t* room=room_vt;
void* boxes[]={box_data};
void* rooms[]={&room};
void* slots[4]{};
void* cats[]={actors[0],actors[1]};
uint8_t prompt[0x98]{},callback[0x20]{};
uint8_t handler[16]{};
uint8_t panel[kPanel_Renderer+8]{},renderer[kRenderer_Graphics+8]{},clip[10]{};
uint64_t selected[]={1,2};
// Construct just the MSVC x64 RTTI records consumed by rtti_class_name.
struct Tag {
    uint32_t pad=0,locator[6]={1,0,0,28,0,4};
    uint8_t prefix[16]{};
    char raw[256]{};
    const void* address=locator;
    const void* vt=nullptr;
    void attach(void* obj,const char* name) {
        strcpy_s(raw,name);
        const auto ptr=&vt;
        std::memcpy(obj,&ptr,sizeof(ptr));
    }
} prompt_tag,callback_tag,handler_tag;
template<class T>
void put(void* where,size_t offset,T value) {
    std::memcpy(static_cast<uint8_t*>(where)+offset,&value,sizeof(value));
}
void place(void* target,void* actor) {
    if (reject) return;
    put(actor,kHCat_CurrentLocation,target);
    if (mismatch) return;
    if (target==box_data) {
        watched=true;
        for (auto& slot:slots) if (!slot) {slot=actor;break;}
    } else if (target==&room) {
        for (auto& slot:slots) if (slot==actor) slot=nullptr;
    }
}
} // namespace
void brain_tag(void* brain,unsigned kind) {
    static Tag tag;
    tag.attach(brain,kind==0?".?AVNoBrain@glaiel@@":kind==1?".?AVGenericBrain@glaiel@@":
                     kind==2?".?AVPatternBrain@glaiel@@":kind==3?".?AVPlayerBrain@glaiel@@":
                     ".?AVPrivateBrain@glaiel@@");
}
void skill_tag(void* handler,bool valid) {
    static Tag yes,no;
    (valid?yes:no).attach(handler,valid?
        ".?AV?$_Func_impl_no_alloc@V<lambda_1>@?O@??RefreshButtons@PlayerBrain@glaiel@@QEAAX_N@Z@X$$V@std@@":
        ".?AV?$_Func_impl_no_alloc@V<lambda_2>@?O@??RefreshButtons@PlayerBrain@glaiel@@QEAAX_N@Z@X$$V@std@@");
}
void map_tag(void* handler,bool valid) {
    static Tag tag;
    tag.attach(handler,valid?".?AV?$_Func_impl_no_alloc@V<lambda_1>@?5??load_data@MapNode@glaiel@@":
                             ".?AV?$_Func_impl_no_alloc@V<lambda_1>@?P@??Click@MapNode@glaiel@@");
}
#ifdef MGMP_LOCAL_HOME_PROBE
void chest_tag(void* handler) {
    static struct ChestTag:Tag { const void* slots[2]{}; } tag;
    tag.slots[1]=reinterpret_cast<const void*>(&chest_tag);
    tag.attach(handler,mgmp::control::chest_handler);
}
void event_tag(void* handler,bool option,bool ending) {
    struct EventTag:Tag { const void* slots[2]{}; };
    static EventTag choice,title,end;
    if (ending) {
        end.slots[1]=reinterpret_cast<const void*>(&event_tag);
        end.attach(handler,".?AV?$_Func_impl_no_alloc@V<lambda_1>@?7??setup_end_button@WorldEvent@glaiel@@QEAAXXZ@X$$V@std@@");
        return;
    }
    choice.slots[1]=reinterpret_cast<const void*>(&event_tag);
    if (option) choice.attach(handler,".?AV?$_Func_impl_no_alloc@V<lambda_1>@?CO@??setupActionChoice@WorldEvent@glaiel@@QEAAXXZ@X$$V@std@@");
    else title.attach(handler,".?AV?$_Func_impl_no_alloc@V<lambda_1>@?1??setupTitle@WorldEvent@glaiel@@QEAAXXZ@X$$V@std@@");
}
#endif
void scene(const char*,bool,bool);
extern void (*prep_click_in_fixture)(void*,bool);
static void** prep_controls=nullptr;
bool storage_clicked=false;
void tick_prep_fixture() {
    if (prep_controls) for (size_t i=0;i<4;++i) {
        control::button_updated(prep_controls[i]);
        control::button_updated(prep_controls[i]);
    }
}
bool prep_scene(const std::string& mode) {
    if (mode.rfind("prep-",0)!=0) return false;
    const bool simulated=mode.rfind("prep-control",0)==0;
    const bool storage=mode=="prep-items" || mode=="prep-control-items";
    const char* name=storage?"StorageItems":"ClassChooser";
    scene(name,mode=="prep-suspended",false);
    const void* page=nullptr;
    leave_find_scene(name,&page,nullptr);
    if (!page) return true;
    struct Bucket {uint32_t capacity=0,count=0;void** data=nullptr;};
    static Bucket buckets[kCompId_InventoryScreen2+1];
    static uint8_t controller[320]{},selector[160]{},rows[4][192]{},buttons[4][800]{},handlers[4][32]{};
    static void* screens[]={controller},*entries[]={rows[0],rows[1],rows[2],rows[3],nullptr};
    static void* controls[]={buttons[0],buttons[1],buttons[2],buttons[3]};
    static Tag bindings[4]{};
    static bool ignore=false,warehouse=false;
    static int32_t cursor=-2;
    static int64_t selected_cat=1;
    cursor=-2;
    selected_cat=1;
    ignore=mode=="prep-control-ignore";
    warehouse=storage;
    prep_controls=controls;
    prep_click_in_fixture=[](void* b,bool press) {
        if (press!=(b==buttons[0] || b==buttons[1])) std::abort();
        if (ignore) return;
        if (press) {
            if (warehouse) std::abort();
            put(rows[b==buttons[1]],kClassTagBox_CatId,selected_cat);
        } else if (b==buttons[2]) {
            selected_cat=3-selected_cat;
            put(selector,kCatSelector_SelectedIndex,++cursor);
            put(selector,kCatSelector_CurrentCat,selected_cat);
            put(controller,warehouse?kInvScreen2_CurrentCat:kClassChooser_CurrentCat,selected_cat);
        } else if (b==buttons[3] && !warehouse) prep_scene("prep-control-items");
        else if (b==buttons[3] && !storage_clicked) storage_clicked=true;
        else std::abort();
    };
    std::memset(buckets,0,sizeof buckets);
    std::memset(rows,0,sizeof rows);
    std::memset(buttons,0,sizeof buttons);
    put(const_cast<void*>(page),kScene_ComponentBuckets,buckets);
    auto enable=[&](void* component) {
        put(component,kComp_Active,uint8_t(1));
        put(component,kComp_Enabled,uint8_t(1));
        put(component,kComp_Scene,page);
    };
    enable(controller);
    enable(selector);
    static int64_t ids[]={1,2};
    ids[1]=mode=="prep-roster"?1:mode=="prep-control-stranger"?3:2;
    void* director=*reinterpret_cast<void**>(addr_of_data(D_MewDirectorPtr));
    put(director,kDir_CatIdCount,uint32_t(2));
    put(director,kDir_CatIdData,ids);
    buckets[storage?kCompId_InventoryScreen2:kCompId_ClassChooser]={1,1,screens};
    auto& items=buckets[storage?kCompId_InventoryItemBox:kCompId_ClassTagBox];
    items={5,5,entries};
    buckets[kCompId_Button]={4,4,controls};
    put(controller,storage?kInvScreen2_Selector:kClassChooser_Selector,selector);
    put(controller,storage?kInvScreen2_CurrentCat:kClassChooser_CurrentCat,int64_t(1));
    put(selector,kCatSelector_CurrentCat,int64_t(mode=="prep-switching"?2:1));
    put(selector,kCatSelector_SelectedIndex,int32_t(-2));
    put(selector,kCatSelector_Begin,entries);
    put(selector,kCatSelector_End,entries+(mode=="prep-focus"?0:2));
    for (int i=0;i<4;++i) {
        enable(rows[i]);
        enable(buttons[i]);
        put(buttons[i],89,uint8_t(i<2));
        put(rows[i],0x48,buttons[i]);
        if (storage) put(rows[i],kInvItemBox_ItemUid,int64_t(i?0:9007199254740993LL));
        else {
            put(rows[i],kClassTagBox_Chooser,controller);
            const std::string job=i && mode!="prep-control-double"?(simulated?"Medic":"Cleric"):"Fighter";
            std::memcpy(rows[i]+kClassTagBox_Class,&job,sizeof(job)); // SSO
            put(rows[i],kClassTagBox_CatId,int64_t(i && !simulated?2:-1));
        }
        const char* target=storage?"InventoryItemBox":"ClassTagBox";
        if (i==2) target="CatSelector";
        if (i==3) target=storage?"InventoryScreen2":"ClassChooser";
        bindings[i].attach(handlers[i],(std::string(".?AV?$_Func_impl_no_alloc@V<lambda_")+
                                         (i==2 && simulated?"2":"1")+">@?1??init@"+
                                         target+"@glaiel@@XX").c_str());
        const void* owner=i<2?rows[i]:(i==2?selector:(storage?controller:director));
        const void* context=i==2?director:controller;
        put(handlers[i],8,owner);
        put(handlers[i],16,context);
        put(buttons[i],kBtn_ClickHandler,handlers[i]);
    }
    put(rows[2],kComp_Destroyed,uint8_t(1));
    put(rows[3],kComp_Enabled,uint8_t(0));
    if (!simulated) put(buttons[1],kBtn_State,kBtnState_Disabled);
    if (mode=="prep-control-reverse") put(rows[0],0x48,buttons[1]);
    if (mode=="prep-control-callback") put(buttons[0],0x130,handlers[1]);
    if (mode=="prep-control-block") put(buttons[0],90,uint8_t(1));
    if (mode=="prep-control-release") put(buttons[0],89,uint8_t(0));
    if (mode=="prep-control-wait") put(buttons[0],96,1.);
    if (mode=="prep-control-misfocus") put(selector,kCatSelector_CurrentCat,int64_t(2));
    if (mode=="prep-control-missing") put(handlers[0],8,controller);
    if (mode=="prep-delay") put(buttons[0],96,1.);
    if (mode=="prep-input-blocked") put(buttons[0],90,uint8_t(1));
    if (mode=="prep-trigger") put(buttons[0],89,uint8_t(2));
    if (mode=="prep-mode") put(buttons[0],764,1);
    if (mode=="prep-press") put(buttons[0],0x130,handlers[1]);
    entries[0]=rows[0];
    entries[1]=rows[1];
    if (mode=="prep-empty") items.count=0;
    if (mode=="prep-bad") entries[0]=reinterpret_cast<void*>(1);
    if (mode=="prep-duplicate") entries[1]=rows[0];
    if (mode=="prep-limit") items.count=4097;
    if (mode=="prep-owner") put(rows[0],kClassTagBox_Chooser,selector);
    if (mode=="prep-wrong-page") put(rows[0],kComp_Scene,controller);
    if (mode=="prep-wrong-binding") put(handlers[0],8,controller);
    return true;
}

void init_box_fixture(const std::string& profile) {
    control_home=true;
    if (profile.rfind("control-fresh",0)==0 || profile.rfind("control-pair",0)==0) fresh_profile=profile;
    place_in_fixture=place;
    reject=profile=="control-reject";
    mismatch=profile=="control-mismatch";
    room_vt[kCPA_TryPlaceSlot]=(profile=="control-pipe" || profile=="control-fresh-outdoor-pipe")?
        addr_of(T_HousePipePlace):1;
    put(box_data,kBox_ActorCount,4u);
    put(box_data,kBox_SeatCount,4u);
    put(box_data,kBox_Actors,slots);
    for (int i=0;i<2;++i) {
        put(cats[i],kHCat_CatId,uint64_t(i+1));
        put(cats[i],kHCat_Exists,uint8_t(1));
        put(cats[i],kHCat_CurrentLocation,rooms[0]);
    }
    if (profile=="control-fresh-outdoor" || profile=="control-fresh-missing-location" ||
        profile=="control-fresh-outdoor-inactive")
        put(cats[1],kHCat_CurrentLocation,static_cast<void*>(nullptr));
    if (profile=="control-drag") put(manager,kHCatClick_HeldCat,cats[0]);
    if (profile=="control-departed") put(cats[0],kHCat_Departed,uint8_t(1));
    if (profile=="control-boxed") place(box_data,cats[0]);
    if (profile=="control-duplicate") put(cats[1],kHCat_CatId,uint64_t(1));
}
bool unwatched_box() {return !fresh_profile.empty() && !watched;}
void mount_box_fixture() {
    if (!unwatched_box()) return;
    const void* scene=nullptr;
    if (!leave_find_scene(kScene_House,&scene,nullptr) || !scene) std::abort();
    struct Bucket {uint32_t capacity=0,count=0;void** data=nullptr;};
    static Bucket buckets[kCompId_HouseCat+1]{};
    static void* set[]={box_data,box_data};
    put(const_cast<void*>(scene),kScene_ComponentBuckets,buckets);
    buckets[kCompId_ButchBox]={2,1,set};
    buckets[kCompId_HouseCat]={2,2,cats};
    for (auto* actor:cats) {
        put(actor,kComp_Active,uint8_t(1));
        put(actor,kComp_Enabled,uint8_t(1));
        put(actor,kComp_Scene,scene);
    }
    if (fresh_profile=="control-fresh-outdoor-inactive") put(cats[1],kComp_Active,uint8_t(0));
    put(box_data,kComp_Active,uint8_t(1));
    put(box_data,kComp_Enabled,uint8_t(1));
    put(box_data,kComp_Scene,scene);
    if (fresh_profile=="control-fresh-missing") buckets[kCompId_ButchBox].count=0;
    if (fresh_profile=="control-fresh-ambiguous") buckets[kCompId_ButchBox].count=2;
    if (fresh_profile=="control-fresh-link") put(box_data,kComp_Scene,rooms[0]);
    if (fresh_profile=="control-fresh-capacity") put(box_data,kBox_SeatCount,3u);
    if (fresh_profile=="control-fresh-slots") put(box_data,kBox_Actors,uintptr_t(0));
    if (fresh_profile=="control-fresh-destroyed") put(box_data,kComp_Destroyed,uint8_t(1));
    if (fresh_profile=="control-fresh-occupied") slots[1]=cats[0];
}
void tick_box_fixture() {
    control::house_click_updated(manager);
    control::house_click_updated(manager);
}
bool prompt_playing() {return (clip[9]&2)!=0;}
void prompt_button(void* button,const std::string& profile) {
    const void* scene=nullptr;
    leave_find_scene("YesNoPrompt",&scene,nullptr);
    put(button,kComp_Scene,scene);
    handler_tag.attach(handler,profile=="control-prompt-no"?
        ".?AV?$_Func_impl_no_alloc@V<lambda_2>@?1??init@YesNoPrompt@glaiel@@XX":
        ".?AV?$_Func_impl_no_alloc@V<lambda_1>@?1??init@YesNoPrompt@glaiel@@XX");
    put(button,240,handler);
    put(handler,8,prompt);
    put(prompt,0x40,panel);
    put(panel,kPanel_Renderer,renderer);
    put(renderer,kRenderer_Graphics,clip);
    clip[9]=profile=="control-prompt-playing"?2:0;
    if (profile=="control-prompt-intro") {
        static unsigned frames=0;
        clip[9]=++frames<6?2:0;
    }
    if (profile=="control-prompt-delay") put(button,96,3.0);
    put(prompt,kComp_Scene,scene);
    prompt_tag.attach(prompt,".?AVYesNoPrompt@glaiel@@");
    callback_tag.attach(callback,profile=="control-prompt-wrong"?".?AVNotDeparture@glaiel@@":
        ".?AV?$_Func_impl_no_alloc@V<lambda_1>@?1??depart@ButchBox@glaiel@@QEAA_NXZ@X$$V@std@@");
    put(prompt,0x90,callback);
    put(callback,0x14,2u);
    if (profile=="control-prompt-roster") selected[1]=3;
    put(callback,0x18,selected);
}
} // namespace fixture
namespace mgmp {
uintptr_t addr_of(Target t) {return 1000+uintptr_t(t);}
bool house_allows_special_placement(void*) {return true;}
bool house_box_can_place(void*) {return true;}
bool house_detail::get_cached_list(void*,int type,void*** out,uint32_t* count) {
    using namespace fixture;
    *count=1;
    if (type==kCompId_HouseCat) {*out=cats;*count=2;}
    else if (type==kCompId_ButchBox) *out=boxes;
    else if (type==kCompId_CatPlacementArea) *out=rooms;
    else return false;
    return true;
}
// The solo fixture has one of two eligible residents in its observed box.
bool inspect_solo_box(uint64_t (&ids)[4],size_t& count) {
    if (fixture::unwatched_box()) return false;
    if (fixture::control_home) {
        count=0;
        for (auto* actor:fixture::slots) if (actor)
            ids[count++]=actor==fixture::cats[0]?1:2;
        return true;
    }
    count=1;
    ids[0]=1;
    return true;
}
}
int main(int argc,char** argv) {
    if (argc!=2 && argc!=3) return 2;
#ifdef MGMP_LAB_PAIR
    // The fixture advances a single pipe phase per frame. Keep the peer's
    // existing Sleep(2) close to 2 ms even on coarse-tick Windows systems.
    struct PairClock {
        bool active;
        ~PairClock() { if (active) timeEndPeriod(1); }
    } clock{std::strncmp(argv[1],"control-pair",12)==0 && timeBeginPeriod(1)==TIMERR_NOERROR};
#endif
    return ctl::peer(argc==3,argv[1],argc==3?unsigned(std::stoul(argv[2])):0);
}
