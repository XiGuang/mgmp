#include "../tools/mgmp_ctl.h"
#include "mgmp_inspect.h"
#include "mgmp_house_internal.h"
#include "mgmp_control.h"
#include "mgmp_resolve.h"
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
