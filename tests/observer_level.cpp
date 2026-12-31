// Native callback boundary for an upgrade over the idle map. The fixture
// builds only the source button bucket, option records and handler captures.
#include "mgmp_addresses.h"
#include "mgmp_control.h"
#include "mgmp_inspect.h"
#include "mgmp_inspect_level.h"
#include "mgmp_leave.h"
#include "mgmp_resolve.h"
#include <cstring>
#include <string>

namespace fixture {
using namespace mgmp;
void adventure_layers(const char*,const std::string&);
extern void (*prep_click_in_fixture)(void*,bool);

namespace {
template<class T> void put(void* p,unsigned offset,T value) {
    std::memcpy(static_cast<uint8_t*>(p)+offset,&value,sizeof value);
}
struct Level {
    bool visible=false,clicked=false,ignored=false;
    struct Bucket {uint32_t capacity,count;void** data;} buckets[kCompId_Button+1]{};
    struct Handler {uintptr_t* vt;void* screen;uint32_t index;} handlers[4]{};
    uintptr_t vt[3]{};
    uint8_t screen[kLvl_OptEnd+8]{}, cat[kCatData_Uid+8]{},options[4][kOptStride]{};
    uint8_t buttons[4][1024]{};
    void* controls[4]{};
    void start(const std::string& mode) {
        visible=true;
        ignored=mode=="ignored";
        adventure_layers("Map","level");
        const void* layer=nullptr;
        if (!leave_find_scene("LevelUp",&layer,nullptr) || !layer) std::abort();
        put(const_cast<void*>(layer),kScene_ComponentBuckets,buckets);
        put(screen,kComp_Scene,layer);
        put(screen,kLvl_Cat,cat);
        put(screen,kLvl_OptBegin,options+0);
        put(screen,kLvl_OptEnd,options+4);
        if (mode=="short") put(screen,kLvl_OptEnd,options[3]+7);
        if (mode=="committed") put(screen,kLvl_Committed,uint8_t(1));
        auto uid=expedition::trip().party().keys[mode=="guest"?2:0];
        put(cat,kCatData_Uid,mode=="unknown"?uint64_t(0):uid);
        vt[2]=addr_of_call(C_LevelUpClick);
        buckets[kCompId_Button]={4,mode=="absent"?3u:4u,controls};
        for (unsigned i=0;i<4;++i) {
            put(options[i],kLvlOpt_Type,1u);
            auto* str=options[i]+kLvlOpt_Name;
            std::memcpy(str,"private_option",14);
            str[14]=uint8_t(mode=="other" && !i?'x':'0'+(mode=="duplicate"?0:mode=="reordered"?3-i:i));
            put(str,16,size_t(15));
            put(str,24,size_t(15));
            auto* b=buttons[i];
            controls[3-i]=b;
            put(b,kComp_Scene,layer);
            put(b,kComp_Active,uint8_t(1));
            put(b,kComp_Enabled,uint8_t(1));
            handlers[i]={vt,screen,i};
            put(b,kBtn_ClickHandler,&handlers[i]);
            put(b,89,uint8_t(1));
        }
        if (mode=="wrong") handlers[0].screen=buttons[0];
        if (mode=="repeat") handlers[1].index=0;
        if (mode=="unbound") vt[2]=0;
        if (mode=="disabled") put(buttons[1],kBtn_State,kBtnState_Disabled);
        if (mode=="pending") put(buttons[2],96,2.0);
    }
    void confirm(unsigned i) {
        if (!visible || i>=4) std::abort();
        auto receipt=inspect::level::selecting(screen,options[i]);
        put(screen,kLvl_Committed,uint8_t(1));
        inspect::level::selected(receipt);
    }
};
Level upgrade;
} // namespace

bool level_scene(const std::string& name) {
    if (name=="level-applied") {upgrade.confirm(1);return true;}
    if (name=="level-first") {upgrade.confirm(0);return true;}
    upgrade={};
    if (name.rfind("level-",0)!=0) return false;
    upgrade.start(name.substr(6));
    prep_click_in_fixture=[](void* button,bool press) {
        if (!press || upgrade.clicked || !upgrade.visible) std::abort();
        upgrade.clicked=true;
        for (unsigned i=0;i<4;++i) if (button==upgrade.buttons[i]) {
            if (!upgrade.ignored) upgrade.confirm(i);
            return;
        }
        std::abort();
    };
    return true;
}
void poll_level_fixture() {
    if (upgrade.visible) {
        inspect::level::updated(upgrade.screen);
        control::level_updated(upgrade.screen);
        control::level_updated(upgrade.screen); // never dispatch twice
    }
}
} // namespace fixture
