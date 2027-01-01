// A local two-owner game accepts only the currently offered native choice.
// Never remember a screen or button beyond its own update.
#include "mgmp_local_event.h"
#include "mgmp_inspect_components.h"
#include "mgmp_inspect_json.h"
#include "mgmp_control.h"
#include "mgmp_control_battle.h"
#include "mgmp_hooks.h"
#include "mgmp_leave.h"
#include "mgmp_proto.h"
#include "mgmp_resolve.h"
#include "mgmp_rtti.h"
#include <array>
#include <cstdio>
#include <cstring>
#include <windows.h>

namespace mgmp::control {
namespace {
using inspect::components::read;
using inspect::Json;
constexpr unsigned limit=64;

struct Button {
    const void* self=nullptr;
    EventClick binding{};
    const char* blocked=nullptr;
};
struct Event {
    uint64_t offer=0,sequence=0;
    unsigned node=0,count=0;
    bool ending=false;
    uint8_t owner=0;
    std::array<Button,limit> buttons{};
};

template<size_t N>
bool text(const void* src, unsigned offset, char (&value)[N]) {
    size_t n=0;
    return read(src,offset+16,n) && n<N &&
        mem_read_std_string(static_cast<const uint8_t*>(src)+offset,value,N) &&
        std::strlen(value)==n;
}

// Identify a dialogue before/after the actual offer. Never export its
// text, callbacks or addresses, and never treat a label as authorization.
const char* dialogue(const char* value) {
    if (std::strstr(value,"??setupTitle@WorldEvent@")) return "event_title";
    if (std::strstr(value,"??setupCatChoice@WorldEvent@")) return "event_subject";
    if (std::strstr(value,"??setupActionChoice@WorldEvent@")) return "event_option_wrapper";
    if (std::strstr(value,"??setupNonWheelRoll@WorldEvent@")) return "event_roll";
    if (std::strstr(value,"??setupResult@WorldEvent@")) return "event_result";
    if (std::strstr(value,"??setup_end_button@WorldEvent@")) return "event_end";
    return nullptr;
}

const char* capture(Event& e) {
    const auto& trip=expedition::trip();
    if (!event_page(trip.id())) return "inactive_event";
    const void* scene=nullptr;
    std::vector<const void*> components;
    if (!leave_find_scene("Event",&scene,nullptr) ||
        !inspect::components::active(scene,kCompId_Button,components) || components.size()>128)
        return "missing_buttons";
    const auto entry=inspect::map_snapshot(false,true,GetTickCount64());
    if (!entry.contains("last_entry_request")) return "unknown_event_entry";
    const auto& node=entry.at("last_entry_request");
    if (node.at("type")!=9) return "wrong_event_node";
    e.sequence=node.at("entry_sequence");
    e.node=node.at("index");

    const auto expected=addr_of(T_EventChoice);
    if (!expected) return "missing_event_commit";
    struct Offer {
        uint64_t identity;
        char name[128],stats[limit][64],actions[limit][64];
    } data{};
    const void* event=nullptr;
    const char* waiting=nullptr;
    uintptr_t begin=0,end=0;
    unsigned found=0;
    for (const void* button:components) {
        const void *cb=nullptr,*vt=nullptr,*screen=nullptr;
        uintptr_t callback=0,option=0;
        if (!read(button,kBtn_ClickHandler,cb)) return "bad_event_button";
        if (!cb) continue;
        if (!read(cb,0,vt) || !read(vt,16,callback)) return "bad_event_handler";
        // Legacy setupActionChoice wraps the real commit in a second
        // lambda. Both carry the same WorldEvent* and option entry*.
        char name[256]{};
        const auto value=rtti_class_name(cb,name,sizeof name);
        const bool wrapper=!std::strcmp(value,".?AV?$_Func_impl_no_alloc@V<lambda_1>@?CO@"
                                             "??setupActionChoice@WorldEvent@glaiel@@QEAAXXZ@X$$V@std@@");
        if (wrapper && !callback) return "bad_event_handler";
        const bool ending=!std::strcmp(value,".?AV?$_Func_impl_no_alloc@V<lambda_1>@?7??setup_end_button@WorldEvent@glaiel@@QEAAXXZ@X$$V@std@@") ||
                          !std::strcmp(value,".?AV?$_Func_impl_no_alloc@V<lambda_2>@?BC@??setup_end_button@WorldEvent@glaiel@@QEAAXXZ@X$$V@std@@");
        if (!wrapper && !ending && callback!=expected) {
            if (auto why=dialogue(value)) {
                bool press=false;
                if (!inspect::components::click_blocker(button,press))
                    waiting=waiting?"multiple_event_buttons":why;
            }
            continue;
        }
        // On the result page the lambda captures only WorldEvent*. Its
        // committed option is the one written by T_EventChoice (see addresses).
        if (!callback || !read(cb,8,screen) || !screen ||
            !(ending?read(screen,256,option):read(cb,16,option))) return "bad_event_capture";
        if (found && (e.ending || ending)) return "multiple_event_buttons";
        e.ending=ending;
        if (!event) {
            event=screen;
            const void* parent=nullptr;
            if (!read(event,kComp_Scene,parent) || parent!=scene) return "wrong_event_scene";
            if (!read(event,kEvt_OptBegin,begin) || !read(event,kEvt_OptEnd,end) || !begin ||
                end<=begin || (end-begin)%kOptStride || (end-begin)/kOptStride>limit)
                return "bad_event_options";
            e.count=unsigned((end-begin)/kOptStride);
        }
        if (event!=screen || option<begin || option>=end || (option-begin)%kOptStride)
            return "wrong_event_binding";
        const unsigned index=unsigned((option-begin)/kOptStride);
        auto& b=e.buttons[index];
        if (b.self) return "duplicate_event_button";
        b.self=button;
        b.binding={screen,ending?nullptr:reinterpret_cast<const void*>(option)};
        b.blocked=inspect::components::click_blocker(button,b.binding.press);
        if (wrapper) {
            if (!text(cb,24,data.actions[index])) return "unreadable_event_action";
            if (!std::strcmp(data.actions[index],"home")) b.blocked="early_return";
        }
        ++found;
    }
    if (!event && waiting) return waiting;
    if (components.empty()) return "no_active_event_buttons";
    if (!event || found!=(e.ending?1:e.count)) return "incomplete_event_bindings";
    // The mod uses the subject's owner, or the host for a party event.
    // An unreadable or unrecognized subject is never a party event.
    const void* cat=nullptr;
    uint64_t key=0,identity=0;
    if (!read(event,kEvt_CatChoice,cat)) return "unreadable_event_subject";
    if (cat) {
        if (!read(cat,kCatData_Uid,key) || !key || !trip.owner(key,e.owner) || e.owner>1)
            return "unknown_event_subject";
        const auto& party=trip.party();
        for (unsigned i=0;i<party.keys.size();++i) if (party.keys[i]==key) {
            if (identity || e.owner!=i/2) return "ambiguous_event_subject";
            identity=party.identities[i];
        }
        if (!identity) return "missing_event_subject";
    }
    data.identity=identity;
    if (!text(event,kEvt_EventName,data.name) || !data.name[0]) return "missing_event_name";
    for (unsigned i=0;i<e.count;++i)
        if (!text(reinterpret_cast<const void*>(begin+i*kOptStride),kEvtOpt_Stat,data.stats[i]))
            return "unreadable_event_option";
    e.offer=savefile_hash(&data,sizeof(data));
    return nullptr;
}
const EventClick* in_flight=nullptr;
unsigned commits=0;
bool accepted=false;
uint64_t spent=0,finished=0;

// Treasure uses Shop but is deliberately outside normal purchase replication.
// Legacy Shop::init binds "chest" before initShop. The native animation
// collects the rewards and returns to Map. Never accept an item callback.
// A regular shop has a different callback. Only the host can dispatch it.
const char* shop_button(Button& found,const Arguments* request,bool chest) {
    if (!chest && request && expedition::trip().guest()) return "not_shop_host";
    if (!chest && !hooks_is_live(T_ShopExit)) return "shop_exit_unavailable";
    if (!event_page(expedition::trip().id(),true)) return chest?"inactive_treasure":"inactive_shop";
    const auto map=inspect::map_snapshot(false,true,GetTickCount64());
    if (!map.contains("last_entry_request")) return chest?"missing_treasure_entry":"missing_shop_entry";
    const auto& entry=map.at("last_entry_request");
    if (entry.at("type")!=(chest?13:12)) return chest?"wrong_treasure_node":"wrong_shop_node";
    if (entry.at("entry_sequence")==finished) return chest?"treasure_spent":"shop_exit_spent";
    if (request) {
        char fingerprint[17]{};
        std::snprintf(fingerprint,sizeof fingerprint,"%016llx",static_cast<unsigned long long>(request->run));
        if (entry.at("fingerprint")!=fingerprint || entry.at("index")!=request->act ||
            entry.at("entry_sequence")!=request->round) return chest?"treasure_entry_changed":"shop_entry_changed";
    }
    const void* scene=nullptr;
    std::vector<const void*> buttons;
    if (!leave_find_scene("Shop",&scene,nullptr) ||
        !inspect::components::active(scene,kCompId_Button,buttons) || buttons.size()>128)
        return chest?"missing_treasure_buttons":"missing_shop_exit";
    for (const auto* button:buttons) {
        const void *handler=nullptr,*vt=nullptr,*shop=nullptr,*parent=nullptr;
        uintptr_t callback=0;
        if (!read(button,kBtn_ClickHandler,handler)) return chest?"bad_treasure_button":"wrong_shop_binding";
        if (!handler) continue;
        if (!read(handler,0,vt) || !read(vt,16,callback)) return chest?"bad_treasure_handler":"wrong_shop_binding";
        char name[256]{};
        if (chest) {
            if (std::strcmp(rtti_class_name(handler,name,sizeof name),chest_handler)) continue;
        } else if (!callback || callback!=addr_of(T_ShopExit)) continue;
        uint8_t treasure=0,house=0,opened=0;
        int stolen=0;
        if (!callback || !read(handler,8,shop) || !read(shop,kComp_Scene,parent) || parent!=scene ||
            !read(shop,kShop_IsTreasure,treasure) || treasure!=uint8_t(chest) ||
            (chest && (!read(shop,kShop_IsTreasure+1,opened) || opened)) ||
            !read(shop,kShop_IsHouse,house) || house ||
            !read(shop,kShop_StealCount,stolen) || stolen) return chest?"wrong_treasure_binding":"wrong_shop_binding";
        if (found.self) return chest?"multiple_treasure_buttons":"multiple_shop_exits";
        found.self=button;
        found.binding.screen=shop;
        found.blocked=inspect::components::click_blocker(button,found.binding.press);
    }
    return found.self?found.blocked:(chest?"missing_chest_button":"missing_shop_exit");
}
} // namespace

Json shop_snapshot(bool chest) {
    Button found;
    if (auto why=shop_button(found,nullptr,chest)) return {{"ready",false},{"reason",why}};
    return {{"ready",true}};
}

Json event_snapshot() {
    Event e;
    if (auto why=capture(e)) return {{"observed",false},{"reason",why}};
    char token[17]{};
    std::snprintf(token,sizeof(token),"%016llx",static_cast<unsigned long long>(e.offer));
    auto available=Json::array();
    for (unsigned i=0;i<e.count;++i)
        if (e.buttons[i].self && !e.buttons[i].blocked && e.sequence!=(e.ending?finished:spent))
            available.push_back(i);
    return {{"observed",true},{"ending",e.ending},{"offer",token},{"owner",e.owner?"guest":"host"},
            {"node",e.node},{"sequence",e.sequence},{"count",e.count},{"available",std::move(available)}};
}

const char* event_button(Op op,const Arguments& a,const void* button,EventClick& click) {
    if (shop_op(op)) {
        Button found;
        if (auto why=shop_button(found,&a,op==Op::TreasureOpen)) return why;
        if (found.self==button) click=found.binding;
        return nullptr;
    }
    Event e;
    if (auto why=capture(e)) return why;
    if (e.ending!=(op==Op::EventFinish)) return "event_offer_changed";
    if (!e.ending && e.owner!=unsigned(expedition::trip().guest())) return "not_event_owner";
    if (a.run!=e.offer || a.round!=e.sequence || a.act!=e.node || a.level!=e.count || a.cat>=e.count)
        return "event_offer_changed";
    if ((e.ending?finished:spent)==e.sequence) return "event_spent";
    const auto& b=e.buttons[a.cat];
    if (!b.self) return "event_offer_changed";
    if (b.blocked) return b.blocked;
    if (b.self==button) click=b.binding;
    return nullptr;
}

void event_accepted(const void* handler) noexcept {
    if (!in_flight) return;
    const void *screen=nullptr,*option=nullptr;
    ++commits;
    accepted=read(handler,8,screen) && read(handler,16,option) &&
        screen==in_flight->screen && option==in_flight->option;
}

bool select_event(const EventClick& click,void* button,uint64_t sequence,void (*native)(void*,bool)) {
    if (!click.option) {
        finished=sequence;
        native(button,click.press);
        return true; // only the subsequent return to Map confirms this request
    }
    spent=sequence;
    accepted=false;
    commits=0;
    in_flight=&click;
    native(button,click.press);
    in_flight=nullptr;
    return accepted && commits==1;
}
} // namespace mgmp::control
