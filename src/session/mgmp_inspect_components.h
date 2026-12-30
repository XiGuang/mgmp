#pragma once
// Inspect the source component buckets, without refreshing the game's
// cached list, mutating dirty flags or retaining objects across frames.
#include "mgmp_addresses.h"
#include "mgmp_mem.h"
#include <algorithm>
#include <cmath>
#include <vector>

namespace mgmp::inspect::components {
template<class T>
bool read(const void* base,size_t off,T& value) {
    return base && mem_read(static_cast<const uint8_t*>(base)+off,&value,sizeof(value));
}

// The caller still has to prove which native control owns the button.
// Reuse the normal press/release selector and leave final acceptance to Click.
inline const char* click_blocker(const void* button,bool& press) noexcept {
    const void *handler=nullptr,*press_handler=nullptr;
    if (!read(button,kBtn_ClickHandler,handler) || !handler) return "unbound_button";
    uint8_t trigger=0,blocked=0;
    if (!read(button,89,trigger) || trigger>1 || !read(button,0x130,press_handler) || press_handler)
        return "unsupported_trigger";
    press=trigger!=0;
    int state=0,mode=0;
    if (!read(button,kBtn_State,state) || (state!=0 && state!=1)) return "disabled";
    if (!read(button,90,blocked) || blocked || !read(button,764,mode) || mode==1) return "blocked";
    double wait=0,elapsed=0;
    if (!read(button,96,wait) || !read(button,104,elapsed) ||
        !std::isfinite(wait) || !std::isfinite(elapsed) || wait>elapsed) return "cooldown";
    return nullptr;
}

inline bool active(const void* scene,int type,std::vector<const void*>& result) {
    struct Bucket {uint32_t capacity,count;const void* data;};
    static_assert(sizeof(Bucket)==16);
    const void* buckets=nullptr;
    Bucket b{};
    if (!read(scene,kScene_ComponentBuckets,buckets) || !read(buckets,sizeof(b)*type,b) ||
        b.count>4096 || b.count>b.capacity || (b.count && !b.data)) return false;
    for (uint32_t i=0;i<b.count;++i) {
        const void *p=nullptr,*parent=nullptr;
        uint8_t enabled=0,destroyed=0,live=0;
        if (!read(b.data,i*sizeof(p),p)) return false;
        if (!p) continue;
        if (!read(p,kComp_Active,live) || !read(p,kComp_Destroyed,destroyed) ||
            !read(p,kComp_Enabled,enabled)) return false;
        if (!live || destroyed || !enabled) continue;
        if (!read(p,kComp_Scene,parent) || parent!=scene ||
            std::find(result.begin(),result.end(),p)!=result.end()) return false;
        result.push_back(p);
    }
    return true;
}

} // namespace mgmp::inspect::components
