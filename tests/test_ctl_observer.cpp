#include "../tools/mgmp_ctl.h"
#include "mgmp_inspect.h"
#include "mgmp_house_internal.h"
#include "mgmp_control.h"
#include "mgmp_resolve.h"
#include "mgmp_leave.h"
#include <cstring>
namespace fixture {
using namespace mgmp;
extern void (*place_in_fixture)(void*,void*);
namespace {
bool control_home=false, reject=false, mismatch=false;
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
        for (auto& slot:slots) if (!slot) {slot=actor;break;}
    } else if (target==&room) {
        for (auto& slot:slots) if (slot==actor) slot=nullptr;
    }
}
} // namespace
void init_box_fixture(const std::string& profile) {
    control_home=true;
    place_in_fixture=place;
    reject=profile=="control-reject";
    mismatch=profile=="control-mismatch";
    room_vt[kCPA_TryPlaceSlot]=profile=="control-pipe"?addr_of(T_HousePipePlace):1;
    put(box_data,kBox_ActorCount,4u);
    put(box_data,kBox_SeatCount,4u);
    put(box_data,kBox_Actors,slots);
    for (int i=0;i<2;++i) {
        put(cats[i],kHCat_CatId,uint64_t(i+1));
        put(cats[i],kHCat_Exists,uint8_t(1));
        put(cats[i],kHCat_CurrentLocation,rooms[0]);
    }
    if (profile=="control-drag") put(manager,kHCatClick_HeldCat,cats[0]);
    if (profile=="control-departed") put(cats[0],kHCat_Departed,uint8_t(1));
    if (profile=="control-boxed") place(box_data,cats[0]);
    if (profile=="control-duplicate") put(cats[1],kHCat_CatId,uint64_t(1));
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
    return ctl::peer(argc==3,argv[1],argc==3?unsigned(std::stoul(argv[2])):0);
}
