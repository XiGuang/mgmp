// A native WorldEvent over the same private two-owner map.
#include "mgmp_addresses.h"
#include "mgmp_control.h"
#include "mgmp_expedition.h"
#include "mgmp_leave.h"
#include "mgmp_resolve.h"
#include <cstring>
#include <string>

namespace fixture {
using namespace mgmp;
void adventure_layers(const char*,const std::string&);
void event_tag(void*,bool,bool=false);
void chest_tag(void*);
bool battle_scene(const std::string&);
extern void (*prep_click_in_fixture)(void*,bool);

namespace {
template<class T> void put(void* p,unsigned offset,T value) {
    std::memcpy(static_cast<uint8_t*>(p)+offset,&value,sizeof value);
}
struct Event {
    bool visible=false,clicked=false,ignored=false,ending=false,treasure=false;
    struct Bucket {uint32_t capacity,count;void** data;} buckets[kCompId_Button+1]{};
    struct Handler {uintptr_t* vt;void* screen;void* option;uint8_t action[32];} handlers[2]{};
    uintptr_t vt[3]{};
    uint8_t screen[kEvt_EventName+32]{},cat[kCatData_Uid+8]{},options[2][kOptStride]{};
    uint8_t buttons[2][1024]{};
    void* controls[2]{};
    bool shop=false;
    void start(const std::string& mode) {
        visible=true;
        ignored=mode=="ignored";
        // The native WorldEvent component lives on Event above a paused Map.
        // PauseMenu is also attached and controllable throughout the event.
        shop=mode.rfind("shop-",0)==0;
        treasure=shop || mode.rfind("treasure-",0)==0;
        if (treasure) adventure_layers("Shop","ready");
        else adventure_layers("Map","event");
        const void* layer=nullptr;
        if (!leave_find_scene(treasure?"Shop":"Event",&layer,nullptr) || !layer) std::abort();
        put(const_cast<void*>(layer),kScene_ComponentBuckets,buckets);
        put(screen,kComp_Scene,layer);
        put(screen,kEvt_OptBegin,options+0);
        put(screen,kEvt_OptEnd,options+(mode=="direct"?1:2));
        auto* name=screen+kEvt_EventName;
        std::memcpy(name,"fixture",7);
        put(name,16,size_t(7));
        put(name,24,size_t(15));
        ending=mode=="direct" || mode=="end" || mode=="double-end" || mode=="bad-end";
        if (mode=="guest" || mode=="unknown" || ending) {
            put(cat,kCatData_Uid,mode=="unknown"?uint64_t(0):expedition::trip().party().keys[2]);
            put(screen,kEvt_CatChoice,cat);
        }
        vt[2]=addr_of(T_EventChoice);
        buckets[kCompId_Button]={2,2,controls};
        for (unsigned i=0;i<2;++i) {
            auto* s=options[i]+kEvtOpt_Stat;
            s[0]=uint8_t('a'+i);
            put(s,16,size_t(1));
            put(s,24,size_t(15));
            auto* b=buttons[i];
            controls[1-i]=b;
            put(b,kComp_Scene,layer);
            put(b,kComp_Active,uint8_t(1));
            put(b,kComp_Enabled,uint8_t(1));
            handlers[i]={vt,screen,options[i]};
            if (mode=="guest" || mode=="wrong-scene" || mode=="home") {
                event_tag(&handlers[i],true);
                auto* name=handlers[i].action;
                std::memcpy(name,mode=="home" && !i?"home":"pick",4);
                put(name,16,size_t(4));
                put(name,24,size_t(15));
            }
            put(b,kBtn_ClickHandler,&handlers[i]);
            put(b,89,uint8_t(1));
        }
        if (mode=="duplicate") handlers[0].option=options[1];
        if (mode=="short") put(screen,kEvt_OptEnd,options[1]+3);
        if (mode=="unbound") vt[2]=0;
        if (mode=="title") {
            buckets[kCompId_Button].count=1;
            event_tag(&handlers[1],false);
        }
        if (mode=="wrong-scene") put(screen,kComp_Scene,options[0]);
        if (ending) {
            put(screen,256,mode=="bad-end"?options[0]+1:options[0]);
            if (mode!="double-end") buckets[kCompId_Button].count=1;
            for (auto& handler:handlers) event_tag(&handler,false,true);
        }
        if (mode=="disabled") put(buttons[0],kBtn_State,kBtnState_Disabled);
        if (treasure) {
            vt[2]=addr_of(mode=="shop-wrong"?T_ShopBuyItem:T_ShopExit);
            if (!shop && mode!="treasure-wrong") for (auto& h:handlers) chest_tag(&h);
            buckets[kCompId_Button].count=mode=="treasure-double" || mode=="shop-double"?2:1;
            put(screen,kShop_IsTreasure,uint8_t(shop?mode=="shop-chest":mode!="treasure-shop"));
            put(screen,kShop_IsTreasure+1,uint8_t(mode=="treasure-opened"));
            put(screen,kShop_IsHouse,uint8_t(mode=="treasure-house" || mode=="shop-house"));
            put(screen,kShop_StealCount,int(mode=="treasure-stolen" || mode=="shop-stolen"));
        }
    }
};
Event current;
} // namespace

void event_scene(const std::string& mode) {
    current={};
    if (mode.empty()) return;
    current.start(mode);
    prep_click_in_fixture=[](void* button,bool press) {
        if (!press || current.clicked || !current.visible) std::abort();
        current.clicked=true;
        if (current.treasure) {
            if (button!=current.controls[0] || !battle_scene(current.shop?"after-shop":"after-treasure")) std::abort();
            return;
        }
        if (current.ending) {
            if (button!=current.controls[0] || !battle_scene("after-event")) std::abort();
            return;
        }
        for (unsigned i=0;i<2;++i) if (current.buttons[i]==button) {
            // The outer button creates a temporary inner lambda for the
            // native commit. Its address is not the original callback.
            auto inner=current.handlers[i];
            inner.vt=current.vt;
            if (!current.ignored) control::event_accepted(&inner);
            return;
        }
        std::abort();
    };
}
void poll_event_fixture() {
    if (current.visible) for (auto& button:current.buttons) control::button_updated(button);
}
} // namespace fixture
