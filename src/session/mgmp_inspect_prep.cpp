// Diagnostic only. Do not call get_cached_list here: UpdateCachedList
// resets the dirty flag and can allocate and release game-owned buffers.
// Walk the source buckets with the active/enabled filter from 1.1.21239.
#include "mgmp_inspect_prep.h"
#include "mgmp_inspect_json.h"
#include "mgmp_addresses.h"
#include "mgmp_leave.h"
#include "mgmp_mem.h"
#include "mgmp_rtti.h"
#include "mgmp_resolve.h"
#include <algorithm>
#include <cstring>
#include <string_view>

namespace mgmp::inspect {
namespace prep {
namespace {
template<class T>
bool read(const void* base,size_t off,T& value) {
    return base && mem_read(static_cast<const uint8_t*>(base)+off,&value,sizeof(value));
}

bool active(const void* scene,int type,std::vector<const void*>& result) {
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

std::string_view native_lambda(const void* handler,char (&raw)[256]) {
    std::string_view type=rtti_class_name(handler,raw,sizeof(raw));
    constexpr std::string_view prefix=".?AV?$_Func_impl_no_alloc@V<lambda_";
    return type.substr(0,prefix.size())==prefix?type.substr(prefix.size()):std::string_view{};
}

const char* binding(const View& view,const void* handler,int& index) {
    char raw[256]{};
    const auto type=native_lambda(handler,raw);
    if (type.empty()) return nullptr;
    const void* owner=nullptr;
    if (!read(handler,sizeof(void*),owner) || !owner) return nullptr;
    const void* context=nullptr;
    if (view.classes && owner==view.director && type.find("1>@?1??init@ClassChooser@glaiel@@")==0 &&
        read(handler,16,context) && context==view.screen) return "chooser_1";
    if (owner==view.selector && read(handler,16,context) && context==view.director) {
        if (type.find("1>@?1??init@CatSelector@glaiel@@")==0) return "selector_1";
        if (type.find("2>@?1??init@CatSelector@glaiel@@")==0) return "selector_2";
        if (type.find("3>@?7??init@CatSelector@glaiel@@")==0) return "selector_3";
    }
    if (owner==view.screen) {
        if (!view.classes && type.size()>1 && type.substr(1).find(">@?1??init@InventoryScreen2@glaiel@@")==0) {
            constexpr const char* names[]={"storage_1","storage_2","storage_3","storage_4","storage_5"};
            if ('1'<=type[0] && type[0]<='5') return names[type[0]-'1'];
        }
    }
    const char* expected=view.classes?"1>@?1??init@ClassTagBox@glaiel@@":"1>@?1??init@InventoryItemBox@glaiel@@";
    if (type.find(expected)==0) {
        for (size_t i=0;i<view.entries.size();++i) if (view.entries[i].box==owner) {
            index=int(i);
            return view.classes?"class_tag":"item_box";
        }
    }
    return nullptr;
}

// 1.1.21239 initializes the class and inventory buttons with +89 set.
// On pointer-down the native handler checks availability, calls its optional
// press callback, then clicks a +89 button. The release path skips it.
// Keep the real +90 input blocker distinct from this choice of trigger.
const char* blocked_by(const void* b,Button& result) {
    int state=0,mode=0;
    uint8_t blocked=0,press=0;
    const void* callback=nullptr;
    double wait=0,elapsed=0;
    if (!read(b,89,press) || press>1 || !read(b,0x130,callback)) return "unknown_trigger";
    result.trigger=press?"press":"release";
    result.on_press=callback!=nullptr;
    if (!read(b,kBtn_State,state) || state<0 || state>5) return "unknown_state";
    if (state==kBtnState_Disabled) return "disabled";
    if (!read(b,90,blocked) || blocked) return "blocked";
    if (!read(b,764,mode) || mode==1) return "mode";
    if (!read(b,96,wait) || !read(b,104,elapsed) || !(wait<=elapsed)) return "cooldown";
    return nullptr;
}
} // namespace

bool candidate(const void* button,const char* kind) {
    // Cheap filter for unrelated Button::update callbacks. The full ownership
    // chain, screen, state and entry are checked again before dispatch.
    const void* handler=nullptr;
    if (!read(button,kBtn_ClickHandler,handler) || !handler) return false;
    char raw[256]{};
    const auto name=native_lambda(handler,raw);
    if (!strcmp(kind,"selector_2")) return name.find("2>@?1??init@CatSelector@glaiel@@")==0;
    if (!strcmp(kind,"chooser_1")) return name.find("1>@?1??init@ClassChooser@glaiel@@")==0;
    return !strcmp(kind,"class_tag") && name.find("1>@?1??init@ClassTagBox@glaiel@@")==0;
}

const char* sample(bool classes,View& v) {
    v={};
    v.classes=classes;
    bool suspended=true;
    if (!leave_find_scene(classes?"ClassChooser":"StorageItems",&v.scene,&suspended) ||
        !v.scene || suspended) return "prep_detached";
    std::vector<const void*> controllers,entries,buttons;
    if (!active(v.scene,classes?kCompId_ClassChooser:kCompId_InventoryScreen2,controllers) ||
        controllers.size()!=1) return "prep_controller_unavailable";
    v.screen=controllers.front();
    uintptr_t begin=0,end=0;
    if (!read(v.screen,classes?kClassChooser_CurrentCat:kInvScreen2_CurrentCat,v.cat) || v.cat<=0 ||
        !read(v.screen,classes?kClassChooser_Selector:kInvScreen2_Selector,v.selector) ||
        !read(v.selector,kCatSelector_CurrentCat,v.selected) || v.selected<=0 ||
        !read(v.selector,kCatSelector_SelectedIndex,v.index) ||
        !read(v.selector,kCatSelector_Begin,begin) || !read(v.selector,kCatSelector_End,end) ||
        !begin || end<=begin || (end-begin)%sizeof(void*) || end-begin>4*sizeof(void*))
        return "prep_focus_pending";
    v.count=unsigned((end-begin)/sizeof(void*));
    // The selector's arrow callbacks index this exact vector. The
    // carousel index itself may be negative, and it is not a cat ID.
    uint32_t count=0;
    const void* ids=nullptr;
    const auto slot=reinterpret_cast<const void*>(addr_of_data(D_MewDirectorPtr));
    if (!read(slot,0,v.director) || !read(v.director,kDir_CatIdCount,count) || count!=v.count ||
        !read(v.director,kDir_CatIdData,ids)) return "prep_roster_pending";
    for (unsigned i=0;i<count;++i) {
        int64_t id=0;
        if (!read(ids,i*sizeof(id),id) || id<=0 ||
            std::find(v.roster.begin(),v.roster.end(),id)!=v.roster.end()) return "prep_roster_invalid";
        v.roster.push_back(id);
    }
    if (!active(v.scene,classes?kCompId_ClassTagBox:kCompId_InventoryItemBox,entries) ||
        entries.size()>512) return "prep_entries_unavailable";
    for (const void* box:entries) {
        Entry row{};
        row.box=box;
        if (classes) {
            const void* owner=nullptr;
            char job[64]{};
            if (!read(box,kClassTagBox_Chooser,owner) || owner!=v.screen ||
                !read(box,kClassTagBox_CatId,row.cat) || row.cat < -1 ||
                !mem_read_std_string(static_cast<const uint8_t*>(box)+kClassTagBox_Class,job,sizeof(job)) ||
                !job[0]) return "prep_tag_unreadable";
            row.job=job;
        } else {
            if (!read(box,kInvItemBox_ItemUid,row.item)) return "prep_item_unreadable";
            if (!row.item || row.item==-1) continue;
        }
        v.entries.push_back(row);
    }
    if (!active(v.scene,kCompId_Button,buttons) || buttons.size()>768) return "prep_buttons_unavailable";
    for (const void* b:buttons) {
        const void* handler=nullptr;
        if (!read(b,kBtn_ClickHandler,handler) || !handler) continue;
        Button binding_info{};
        binding_info.kind=binding(v,handler,binding_info.entry);
        if (!binding_info.kind) continue;
        binding_info.button=b;
        binding_info.blocked=blocked_by(b,binding_info);
        v.buttons.push_back(binding_info);
    }
    return nullptr;
}
} // namespace prep

Json prep_snapshot(const std::string& page,bool can_play) {
    const bool classes=page=="ClassChooser";
    if (!classes && page!="StorageItems") return {{"observed",false},{"reason","outside_prep"}};
    if (!can_play) return {{"observed",false},{"reason","prep_blocked"}};
    prep::View v;
    if (auto why=prep::sample(classes,v)) return {{"observed",false},{"reason",why}};
    const int i=(v.index%int(v.count)+int(v.count))%int(v.count);
    Json out={{"observed",true},{"page",page},{"ids",v.roster},{"cat",v.cat},{"selector_cat",v.selected},
              {"selector_index",v.index},{"count",v.count},{"focus_matches",v.cat==v.selected && v.cat==v.roster[i]},
              {"entries",Json::array()},{"buttons",Json::array()}};
    for (const auto& row:v.entries) {
        if (classes) out["entries"].push_back({{"job",row.job},{"assigned_to",row.cat==-1?Json(nullptr):Json(row.cat)}});
        else out["entries"].push_back({{"item",std::to_string(row.item)}});
    }
    for (const auto& b:v.buttons) {
        Json row={{"kind",b.kind},{"ready",!b.blocked},{"trigger",b.trigger},{"on_press",b.on_press}};
        if (b.blocked) row["blocked"]=b.blocked;
        if (b.entry>=0) row["entry"]=b.entry;
        out["buttons"].push_back(row);
    }
    return out;
}
} // namespace mgmp::inspect
