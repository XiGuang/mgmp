// Native-only boundary. The other player's residents never enter this House
// or its click manager. Sample only the game's four adventure-box slots.
#include "mgmp_house_internal.h"
#include "mgmp_partner_view.h"
#include "mgmp_expedition.h"
#include "mgmp_session.h"
#include "mgmp_leave.h"
#include "mgmp_savefile.h"
#include "mgmp_mem.h"
#include "mgmp_log.h"
#include "mgmp_follow.h"
#include <algorithm>

namespace mgmp {
namespace {
using expedition::Stage;
struct Watched {
    void* area=nullptr;
    const void* scene=nullptr;
    uint64_t run=0;
} watched;
bool box_ids(void* area,uint64_t (&ids)[4],size_t& count) {
    count=0;
    // ButchBox::try_place_cat on 1.1.21239 reads four HouseCat* via +0x100.
    // Refuse missing slots or unfamiliar actors rather than guessing IDs.
    const void* data=nullptr;
    const uint8_t* slots[4]{};
    if (!area || !mem_read(static_cast<uint8_t*>(area)+kBox_Actors,&data,sizeof(data)) || !data ||
        !mem_read(data,slots,sizeof(slots))) return false;
    for (auto* cat:slots) if (cat) {
        uint64_t id=0;
        if (!mem_read(cat+kHCat_CatId,&id,sizeof(id)) || !id || id>INT64_MAX) return false;
        ids[count++]=id;
    }
    return true;
}
}
// Before an invitation there is no owner assignment or network traffic.
// Remember the real native slots so a player can put cats in first, then join.
#ifdef MGMP_LIVE_INSPECT
bool inspect_solo_box(uint64_t (&ids)[4],size_t& count) {
    const void* scene=nullptr;
    return watched.area && leave_find_scene(kScene_House,&scene,nullptr) &&
           scene==watched.scene && box_ids(watched.area,ids,count);
}
#endif
int house_local_count() {
    if (!watched.area) return 0;
    const void* scene=nullptr;
    if (!leave_find_scene(kScene_House,&scene,nullptr) || scene!=watched.scene) {
        watched={}; return 0;
    }
    uint64_t ids[4]{}; size_t count=0;
    return box_ids(watched.area,ids,count)?int(count):-1;
}
bool house_box_can_place(void* area) {
    if (!session_native_box()) return true;
    if (expedition::trip().stage()!=Stage::Local || expedition::box().together()) return false;
    uint64_t ids[4]{}; size_t count=0;
    return box_ids(area,ids,count) && count<2;
}
void house_box_placed(void* area) {
    if (!session_native_box() && !savefile_local_selected()) return;
    const void* scene=nullptr;
    if (leave_find_scene(kScene_House,&scene,nullptr))
        watched={area,scene,expedition::trip().id()};
}
void house_box_clear() {
    watched={};
    if (session_native_box() && expedition::trip().stage()==Stage::Local)
        expedition::local_box(nullptr,0);
}
void house_box_poll() {
    if (!watched.area) return;
    const void* scene=nullptr;
    bool suspended=false;
    if (!leave_find_scene(kScene_House,&scene,&suspended) || scene!=watched.scene) {
        house_box_clear(); return;
    }
    if (suspended || house_detail::has_active_transition()) return;
    if (watched.run!=expedition::trip().id()) {
        if (!savefile_local_selected() || expedition::trip().stage()!=Stage::Local) return;
        watched.run=expedition::trip().id();
    }
    uint64_t ids[4]{}; size_t n=0;
    if (!box_ids(watched.area,ids,n) || n>2) {
        expedition::interrupt("Cannot verify the local adventure box."); return;
    }
    expedition::local_box(ids,n);
    if (!n) watched={};
}
// Read the actual four seat offsets even before a local cat has touched
// the box. Never insert the partner into the registry or the slot table.
bool house_box_free_seats(float (&x)[2],float (&y)[2]) {
    using namespace house_detail;
    const void* scene=nullptr;
    if (!house_box_home() || !leave_find_scene(kScene_House,&scene,nullptr)) return false;
    void **houses=nullptr,**boxes=nullptr;
    uint32_t n=0;
    auto* owner=const_cast<void*>(scene);
    if (!get_cached_list(owner,kCompId_House,&houses,&n) || n!=1 || !houses || !houses[0]) return false;
    auto* house=houses[0];
    if (!get_cached_list(owner,kCompId_ButchBox,&boxes,&n) || n!=1 || !boxes || !boxes[0]) return false;
    const auto* area=static_cast<const uint8_t*>(boxes[0]);
    const uint8_t* tr=nullptr;
    const void *slots=nullptr,*offsets=nullptr,*actors[4]{};
    Vec3D pos{};
    Vec2D seats[4]{};
    int chosen[2]{};
    if (!mem_read(area+kBox_ActorCount,&n,sizeof(n)) || n!=4 ||
        !mem_read(area+kBox_SeatCount,&n,sizeof(n)) || n!=4 ||
        !mem_read(area+kBox_Actors,&slots,sizeof(slots)) || !slots ||
        !mem_read(slots,actors,sizeof(actors)) || !expedition::free_box_seats(actors,chosen) ||
        !mem_read(area+kBox_Seats,&offsets,sizeof(offsets)) || !offsets ||
        !mem_read(offsets,seats,sizeof(seats)) ||
        !mem_read(area+kBox_Transform,&tr,sizeof(tr)) || !tr ||
        !mem_read(tr+kTransform_Pos,&pos,sizeof(pos))) return false;
    for (int i=0;i<2;++i) {
        const auto& seat=seats[chosen[i]];
        if (!project_in_house(house,float(pos.x+seat.x),float(pos.y+seat.y-.1),&x[i],&y[i]) ||
            x[i]<0 || x[i]>1 || y[i]<0 || y[i]>1) return false;
    }
    if (x[0]>x[1]) {std::swap(x[0],x[1]);std::swap(y[0],y[1]);}
    return true;
}
bool house_box_click(void* map,void* collars,void* cats) {
    if (!session_native_box()) { watched={}; return false; }
    if (expedition::trip().stage()!=Stage::Local || !cats || !map || !collars) return true;
    HousePrepMsg pm{};
    const uint8_t* vec[2]{};
    const uint64_t* ptr=nullptr;
    uint32_t count=0;
    auto* ids=static_cast<const uint8_t*>(cats);
    if (!mem_read(ids+4,&count,4) || !mem_read(ids+8,&ptr,sizeof(ptr)) || !ptr || count!=2) {
        log_line("BOX","native departure needs two local cats, got %u",count);
        return true;
    }
    if (!mem_read_std_string(map,pm.map_name,sizeof(pm.map_name)) ||
        !mem_read(collars,vec,sizeof(vec)) || uintptr_t(vec[1])<uintptr_t(vec[0]) ||
        (uintptr_t(vec[1])-uintptr_t(vec[0]))%32 ||
        (uintptr_t(vec[1])-uintptr_t(vec[0]))/32>kMaxPrepCollars) {
        expedition::interrupt("Cannot read native route or collars."); return true;
    }
    pm.collar_count=uint8_t((uintptr_t(vec[1])-uintptr_t(vec[0]))/32);
    for (size_t i=0;i<pm.collar_count;++i)
        if (!mem_read_std_string(vec[0]+i*32,pm.collars[i],sizeof(pm.collars[i]))) {
            expedition::interrupt("Unknown collar."); return true;
        }
    pm.count=2;
    for (size_t i=0;i<2;++i)
        if (!mem_read(ptr+i,&pm.cats[i].cat_id,8)) return true;
    expedition::native_depart(pm);
    return true;
}
bool house_box_home() {
    bool suspended=true;
    return !house_detail::has_active_transition() &&
        leave_find_scene(kScene_House,nullptr,&suspended) && !suspended &&
        !leave_scene_attached("Shop") && !leave_scene_attached("NPCOffice");
}
bool house_box_map() {
    bool suspended=true;
    return !house_detail::has_active_transition() && leave_find_scene("Map",nullptr,&suspended) &&
           !suspended && follow_on_map() && follow_node_count() && savefile_adventure_is_loaded();
}
bool house_box_switch() {
    if (savefile_switching() || house_detail::g.reload_stage) {
        house_detail::reload_client_pump();
        return true;
    }
    return false;
}
bool house_box_start(const HousePrepMsg& request) {
    using namespace house_detail;
    void* md=nullptr;
    if (!house_box_home() || !g.director_slot || !mem_read(g.director_slot,&md,sizeof(md)) || !md ||
        !g.go_on_adv || !g.str_assign || !g.str_dtor || !g.vec_str_push || !g.podbuf_resize) return false;
    watched={};
    enter_classes(md,request);
    return true;
}
} // namespace mgmp
