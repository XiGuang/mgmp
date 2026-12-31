// Passive observer of the existing LevelUpScreen callbacks, Steam 25143593.
// The native choice sync resolves an option by (type, name). An ambiguous or
// incomplete offer cannot authorize a choice, even if a button is clickable.
#include "mgmp_inspect_level.h"
#include "mgmp_inspect_components.h"
#include "mgmp_inspect_json.h"
#include "mgmp_inspect_battle.h"
#include "mgmp_inspect.h"
#include "mgmp_config.h"
#include "mgmp_hooks.h"
#include "mgmp_leave.h"
#include "mgmp_resolve.h"
#include "mgmp_savefile.h"
#include "mgmp_session.h"
#include "mgmp_net.h"
#include <windows.h>
#include <array>
#include <cstring>

namespace mgmp::inspect::level {
namespace {
using components::read;

struct Option {
    uint32_t type=0;
    char name[48]{};
    bool operator==(const Option& b) const {
        return type==b.type && std::strcmp(name,b.name)==0;
    }
};
struct Offer {
    uint64_t run=0,battle=0,identity=0;
    uint32_t count=0;
    uint8_t owner=0;
    std::array<Option,limit> options{};
    bool operator==(const Offer& b) const {
        return run==b.run && battle==b.battle && identity==b.identity && count==b.count &&
               owner==b.owner && options==b.options;
    }
};
struct Button {const void* address=nullptr;const char* blocked="missing_button";bool press=false;};
struct OfferFrame {
    Offer offer;
    uint32_t request=0;
    uint64_t tick=0;
    const char* blocked[limit]{};
};
struct Receipt { Offer offer;Selection choice;uint32_t sequence=0; };
// FrameBegin and both level hooks run on the game thread. No pending command
// or observer request is needed to notice a selection by the other peer.
OfferFrame current;
Receipt last;
uint32_t serial=0,frame=0;
const char* reason="waiting_for_update";
constexpr uint64_t max_age=250;

bool enabled() {
    const auto& cfg=config();
    return cfg.test_copy && cfg.live_inspect && cfg.net_native_box && session_native_box() &&
           session_ready() && !savefile_switching() && net_peer_count()==2 &&
           expedition::trip().stage()==expedition::Stage::Adventure && expedition::trip().id();
}

bool option_at(const void* native,Option& out) {
    size_t n=0;
    return native && read(native,kLvlOpt_Type,out.type) && out.type<=255 &&
        read(native,kLvlOpt_Name+16,n) && n<sizeof(out.name) &&
        mem_read_std_string(static_cast<const uint8_t*>(native)+kLvlOpt_Name,out.name,sizeof(out.name)) &&
        n==std::strlen(out.name) &&
        std::all_of(out.name,out.name+n,[](unsigned char c) {return c>=32 && c<=126;});
}

const char* capture(const void* screen,Offer& out,const void*& scene) {
    const void *cat=nullptr,*parent=nullptr;
    uint8_t committed=0;
    uint64_t key=0;
    const auto& trip=expedition::trip();
    out.run=trip.id();
    out.battle=previous_battle_id();
    if (!out.battle) return "missing_battle";
    if (!read(screen,kComp_Scene,parent) || !parent || !leave_find_scene("LevelUp",&scene,nullptr) ||
        parent!=scene) return "wrong_layer";
    if (!read(screen,kLvl_Committed,committed) || committed) return "already_chosen";
    if (!read(screen,kLvl_Cat,cat) || !read(cat,kCatData_Uid,key) || !key ||
        !trip.owner(key,out.owner) || out.owner>1) return "unknown_owner";
    const auto& party=trip.party();
    unsigned matches=0;
    for (unsigned i=0;i<party.keys.size();++i) if (party.keys[i]==key) {
        if (out.owner!=i/2) return "wrong_owner";
        out.identity=party.identities[i];
        ++matches;
    }
    if (matches!=1 || !out.identity ||
        std::count(party.identities.begin(),party.identities.end(),out.identity)!=1)
        return "unknown_subject";
    uintptr_t begin=0,end=0;
    if (!read(screen,kLvl_OptBegin,begin) || !read(screen,kLvl_OptEnd,end) || !begin ||
        end<=begin || (end-begin)%kOptStride || (end-begin)/kOptStride>limit)
        return "missing_options";
    out.count=uint32_t((end-begin)/kOptStride);
    for (unsigned i=0;i<out.count;++i) {
        auto& opt=out.options[i];
        if (!option_at(reinterpret_cast<const void*>(begin+i*kOptStride),opt)) return "invalid_option";
        for (unsigned j=0;j<i;++j) if (out.options[j]==opt) return "ambiguous_option";
    }
    return nullptr;
}

// The existing peer choice path calls C_LevelUpClick with the original
// {vtable, screen, index} capture. Resolve only live Button components whose
// std::function::_Do_call is that exact callback, with this screen and index.
// Do not infer an option from its display order, translated text or geometry.
const char* buttons(const void* screen,const void* scene,unsigned n,Button (&out)[limit]) {
    const auto expected=addr_of_call(C_LevelUpClick);
    std::vector<const void*> active;
    if (!expected || !hooks_is_live(T_LevelSelect) || !hooks_is_live(T_LevelUpdate))
        return "choice_unavailable";
    if (!components::active(scene,kCompId_Button,active) || active.empty() || active.size()>128)
        return "missing_buttons";
    unsigned found=0;
    for (const auto* button:active) {
        const void *handler=nullptr,*vt=nullptr,*owner=nullptr;
        uintptr_t callback=0;
        if (!read(button,kBtn_ClickHandler,handler)) return "invalid_handler";
        if (!handler) continue;
        if (!read(handler,0,vt) || !read(vt,16,callback)) return "invalid_handler";
        if (callback!=expected) continue;
        uint32_t index=0;
        if (!read(handler,8,owner) || owner!=screen || !read(handler,16,index) || index>=n)
            return "wrong_binding";
        auto& item=out[index];
        if (item.address) return "duplicate_button";
        item.address=button;
        item.blocked=components::click_blocker(button,item.press);
        ++found;
    }
    return found==n?nullptr:"missing_binding";
}

void invalidate(const char* why) {
    current={};
    reason=why;
}

Json describe(const Offer& offer,uint32_t request) {
    auto list=Json::array();
    for (unsigned i=0;i<offer.count;++i) {
        const auto& opt=offer.options[i];
        list.push_back({{"type",opt.type},{"name",opt.name}});
    }
    return {{"request",request},{"identity",offer.identity},{"owner",offer.owner?"guest":"host"},
            {"options",std::move(list)}};
}
} // namespace

void updated(const void* screen) noexcept {
    try {
        if (!enabled()) return invalidate("inactive");
        Offer offer;
        const void* scene=nullptr;
        if (auto why=capture(screen,offer,scene)) return invalidate(why);
        if (last.offer.battle!=offer.battle || last.offer.run!=offer.run) last={};
        if (last.offer==offer) return invalidate("already_chosen");
        Button live[limit]{};
        if (auto why=buttons(screen,scene,offer.count,live)) return invalidate(why);
        if (serial==UINT32_MAX || frame==UINT32_MAX) return invalidate("level_limit");
        if (!(current.offer==offer)) current.request=++serial;
        current.offer=offer;
        current.tick=GetTickCount64();
        for (unsigned i=0;i<offer.count;++i) current.blocked[i]=live[i].blocked;
        ++frame;
        reason="observed";
    } catch (...) {invalidate("invalid_level");}
}

Selection selecting(const void* screen,const void* option) noexcept {
    try {
        if (!current.request || !enabled() || GetTickCount64()-current.tick>=max_age) return {};
        Offer offer;
        Option value;
        const void* scene=nullptr;
        if (capture(screen,offer,scene) || !(offer==current.offer) || !option_at(option,value)) return {};
        for (unsigned i=0;i<offer.count;++i) if (offer.options[i]==value)
            return {current.request,i};
    } catch (...) {}
    return {};
}

void selected(Selection observed) noexcept {
    if (observed.request && observed.request==current.request && last.sequence!=UINT32_MAX)
        last={current.offer,observed,last.sequence+1};
    invalidate(observed.request?"already_chosen":"unknown_selection");
}

const char* available(const Choice& q) noexcept {
    const auto& v=current.offer;
    if (!enabled() || !lab::level_fields(q.index,q.sequence,q.request,q.frame) ||
        current.request!=q.request || frame<=q.frame || GetTickCount64()-current.tick>=max_age ||
        v.run!=expedition::trip().id() || !q.battle || v.battle!=q.battle ||
        previous_battle_id()!=q.battle || q.sequence!=last.sequence) return "stale_level_choice";
    if (v.owner!=net_self()) return "wrong_level_owner";
    if (q.index>=v.count || current.blocked[q.index]) return "level_choice_unavailable";
    return nullptr;
}

Binding resolve(void* screen,const Choice& q) {
    if (available(q)) return {};
    Offer offer;
    const void* scene=nullptr;
    Button live[limit]{};
    if (capture(screen,offer,scene) || !(offer==current.offer) ||
        buttons(screen,scene,offer.count,live) || live[q.index].blocked) return {};
    const auto& now=live[q.index];
    return {const_cast<void*>(now.address),now.press};
}

bool confirmed(const Choice& q) noexcept {
    return last.offer.run==expedition::trip().id() && last.offer.battle==q.battle &&
        last.offer.owner==net_self() && last.choice.request==q.request &&
        last.choice.index==q.index && last.sequence==q.sequence+1 && previous_battle_id()==q.battle;
}

Json snapshot(bool visible) {
    if (!enabled()) return nullptr;
    const auto id=previous_battle_id(),run=expedition::trip().id();
    if (!id) return nullptr;
    const bool fresh=current.request && current.offer.battle==id && current.offer.run==run &&
                     GetTickCount64()-current.tick<max_age;
    Json result={{"observed",false},{"reason",visible?(current.request?"stale_update":reason):"outside_level"}};
    if (visible && fresh) {
        result["observed"]=true;
        result["reason"]="observed";
        result["frame"]=frame;
        auto& offer=result["offer"]=describe(current.offer,current.request);
        for (unsigned i=0;i<current.offer.count;++i) {
            const auto why=current.blocked[i];
            offer["options"][i]["ready"]=why==nullptr;
            offer["options"][i]["reason"]=why?why:"available";
        }
    }
    if (last.sequence && last.offer.run==run && last.offer.battle==id) {
        auto& v=result["last"]=describe(last.offer,last.choice.request);
        v["sequence"]=last.sequence;
        v["index"]=last.choice.index;
    }
    return result;
}
} // namespace mgmp::inspect::level
