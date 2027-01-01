// Copy only from the current MapScreen::update or EnterNode argument.
// Never query a remembered MapScreen*, snap the marker or ask for a jump.
#include "mgmp_inspect.h"
#include "mgmp_inspect_map.h"
#include "mgmp_inspect_components.h"
#include "mgmp_rtti.h"
#include <cstring>
#include "mgmp_inspect_json.h"
#include "mgmp_addresses.h"
#include "mgmp_config.h"
#include "mgmp_mem.h"
#include "mgmp_proto.h"
#include <windows.h>
#include <cstdio>

namespace mgmp::inspect {
namespace {
constexpr unsigned limit=512;
constexpr unsigned branch_limit=16;
constexpr bool combat(uint32_t type) {return type>=5 && type<=8;}
struct Exit {uint32_t index=0;const char* blocked=nullptr;bool press=false;};
struct MapCopy {
    uint64_t tick=0,digest=0,entry_sequence=0;
    int at=-1,next=-1,selected=-1,entered=-1;
    uint32_t count=0,types[limit]{};
    bool marker=false;
    const char* path="unobserved";
    unsigned exits=0;
    Exit edges[branch_limit]{};
};
MapCopy current,entry;
uint64_t serial=0;
SRWLOCK guard=SRWLOCK_INIT;

template<class T>
bool read(const void* p,size_t off,T& v) noexcept {
    return p && mem_read(static_cast<const uint8_t*>(p)+off,&v,sizeof(v));
}

// 25143593. Binding of the real map button, not the nested confirmation
// lambda used by the exit. Only the first type captures the current node.
const void* owner(const void* button) noexcept {
    const void *handler=nullptr,*node=nullptr;
    if (!read(button,kBtn_ClickHandler,handler) || !handler || !read(handler,8,node) || !node) return nullptr;
    char raw[256]{};
    constexpr char type[]=".?AV?$_Func_impl_no_alloc@V<lambda_1>@?5??load_data@MapNode@glaiel@@";
    return !std::strncmp(rtti_class_name(handler,raw,sizeof raw),type,sizeof(type)-1)?node:nullptr;
}

const char* available(const void* map,const void* source,const void* node,bool& press) noexcept {
    const void *parent=nullptr,*incoming=nullptr,*button=nullptr,*clip=nullptr,*graphic=nullptr;
    uint32_t n=0;
    uint8_t complete=0,locked=0,enabled=0,active=0,destroyed=0;
    if (!read(node,kNode_Map,parent) || parent!=map) return "wrong_map";
    if (!read(node,kNode_InCount,n) || !n || n>limit || !read(node,kNode_InData,incoming) || !incoming)
        return "bad_incoming";
    unsigned matches=0;
    for (unsigned i=0;i<n;++i) {
        const void* p=nullptr;
        if (!read(incoming,sizeof(void*)*i,p) || !p) return "bad_incoming";
        if (p==source) ++matches;
    }
    if (matches!=1) return "not_adjacent";
    if (!read(node,kNode_Complete,complete) || complete || !read(node,kNode_Blocked,locked) || locked)
        return "closed_node";
    if (!read(node,kNode_Button,button) || !button || owner(button)!=node) return "unbound_button";
    if (!read(node,kNode_Graphics,graphic) || !graphic || !read(button,kBtn_Clip,clip) || clip!=graphic)
        return "wrong_clip";
    if (!read(button,kComp_Enabled,enabled) || !enabled || !read(button,kComp_Active,active) || !active ||
        !read(button,kComp_Destroyed,destroyed) || destroyed) return "inactive";
    return components::click_blocker(button,press);
}

// Deliberately a subset of the map graph. Don't call CanReachNode, allocate
// native paths, or treat distant nodes as legal one-step destinations.
const char* exits(MapCopy& m,const void* map,const void* const* nodes) noexcept {
    if (!m.marker || m.at<0 || m.next>=0 || m.selected>=0) return "moving";
    const auto* source=nodes[m.at];
    const void *parent=nullptr,*outgoing=nullptr;
    uint32_t count=0;
    uint8_t complete=0;
    if (!read(source,kNode_Map,parent) || parent!=map) return "wrong_source";
    if (!read(source,kNode_Complete,complete) || !complete) return "source_incomplete";
    if (!read(source,kNode_OutCount,count) || count>branch_limit ||
        (count && (!read(source,kNode_OutData,outgoing) || !outgoing))) return "bad_outgoing";
    const void* seen[branch_limit]{};
    for (unsigned i=0;i<count;++i) {
        const void* target=nullptr;
        if (!read(outgoing,i*sizeof(void*),target) || !target || target==source) return "bad_outgoing";
        for (unsigned j=0;j<i;++j) if (seen[j]==target) return "bad_outgoing";
        seen[i]=target;
        unsigned index=m.count;
        for (unsigned j=0;j<m.count;++j) if (nodes[j]==target) {
            if (index!=m.count) return "ambiguous_node";
            index=j;
        }
        if (index==m.count) return "unknown_node";
        auto& e=m.edges[m.exits++];
        e.index=index;
        e.blocked=available(map,source,target,e.press);
    }
    return nullptr;
}

bool copy(MapCopy& m,const void* map,const void* entering) noexcept {
    const void *data=nullptr,*marker=nullptr,*at=nullptr,*next=nullptr,*chosen=nullptr;
    if (!read(map,kMap_NodeCount,m.count) || !m.count || m.count>limit ||
        !read(map,kMap_NodeData,data) || !data) return false;
    m.marker=read(map,kMap_Marker,marker) && read(marker,kMarker_AtNode,at) &&
             read(marker,kMarker_NextNode,next) && read(marker,kMarker_Selected,chosen);
    // Fingerprint includes all four seed words, type and vector order.
    // No raw seeds or native addresses survive the update.
    const void* nodes[limit]{};
    uint64_t words[limit][5]{};
    for (uint32_t i=0;i<m.count;++i) {
        const void* node=nullptr;
        if (!read(data,sizeof(node)*i,node) || !read(node,kNode_Type,m.types[i]) ||
            !mem_read(static_cast<const uint8_t*>(node)+kNode_Seed,words[i],4*sizeof(uint64_t)))
            return false;
        words[i][4]=m.types[i];
        nodes[i]=node;
        if (node==at) {
            if (m.at>=0) return false;
            m.at=int(i);
        }
        if (node==next) m.next=int(i);
        if (node==chosen) m.selected=int(i);
        if (node==entering) m.entered=int(i);
    }
    if ((at && m.at<0) || (next && m.next<0) || (chosen && m.selected<0)) m.marker=false;
    if (entering && m.entered<0) return false;
    m.digest=savefile_hash(words,uint32_t(sizeof(words[0])*m.count));
    if (!entering) m.path=exits(m,map,nodes);
    m.tick=GetTickCount64();
    return true;
}

const Exit* choice(const MapCopy& m,const MapChoice& q) noexcept {
    // Ready buttons outside this build's allowlist remain observations.
    if (!selectable_node(q.type) || m.path || m.at<0 || m.digest!=q.fingerprint || unsigned(m.at)!=q.at || q.node>=m.count ||
        m.types[q.node]!=q.type) return nullptr;
    for (unsigned i=0;i<m.exits;++i)
        if (m.edges[i].index==q.node && !m.edges[i].blocked) return &m.edges[i];
    return nullptr;
}

Json position(int index) { return index<0?Json(nullptr):Json(index); }
Json summary(const MapCopy& m) {
    char buf[17]{};
    std::snprintf(buf,sizeof(buf),"%016llx",static_cast<unsigned long long>(m.digest));
    return {{"sample_ms",m.tick},{"entry_sequence",m.entry_sequence},{"fingerprint",buf},{"count",m.count}};
}
} // namespace

void map_updated(const void* map,const void* entering) noexcept {
    const auto& c=config();
    if (!c.test_copy || !c.live_inspect || !c.net_native_box) return;
    MapCopy m;
    if (!copy(m,map,entering)) m={};
    AcquireSRWLockExclusive(&guard);
    // Use the same sequence as the native selection receipt. Two updates
    // can land within a single GetTickCount64 tick.
    if (entering) ++serial;
    m.entry_sequence=serial;
    if (entering) {
        entry=m;
        current={};
    } else current=m;
    ReleaseSRWLockExclusive(&guard);
}

bool map_choice(MapChoice& q) noexcept {
    AcquireSRWLockShared(&guard);
    const auto* e=choice(current,q);
    const bool valid=e && current.tick && GetTickCount64()-current.tick<250;
    if (valid) {q.press=e->press;q.entry=serial;}
    ReleaseSRWLockShared(&guard);
    return valid;
}

MapMatch map_button(const MapChoice& q,const void* button) noexcept {
    const auto* node=owner(button);
    if (!node) return MapMatch::Other;
    const void *map=nullptr,*data=nullptr,*target=nullptr,*back=nullptr;
    uint32_t count=0;
    if (!read(node,kNode_Map,map) || !read(map,kMap_NodeCount,count) || count>limit ||
        q.node>=count || !read(map,kMap_NodeData,data) || !read(data,sizeof(void*)*q.node,target) ||
        target!=node) return MapMatch::Other;
    MapCopy live;
    if (!read(node,kNode_Button,back) || back!=button || !copy(live,map,nullptr)) return MapMatch::Changed;
    const auto* e=choice(live,q);
    MapChoice latest=q;
    if (!e || e->press!=q.press || !map_choice(latest) || latest.press!=q.press || latest.entry!=q.entry)
        return MapMatch::Changed;
    return MapMatch::Ready;
}

#ifdef MGMP_LOCAL_HOME_PROBE
bool home_exit(const MapChoice& q,const void* node) noexcept {
    const void* map=nullptr;
    MapCopy m;
    return q.type==4 && map_result(q)==MapResult::Waiting &&
        read(node,kNode_Map,map) && copy(m,map,node) && m.marker &&
        m.at==int(q.at) && m.next<0 && m.selected<0 && m.digest==q.fingerprint &&
        m.entered==int(q.node) && q.node<m.count && m.types[q.node]==q.type;
}
#endif

MapResult map_result(const MapChoice& q) noexcept {
    AcquireSRWLockShared(&guard);
    const auto result=serial==q.entry?MapResult::Waiting:
        (serial==q.entry+1 && entry.digest==q.fingerprint && entry.entered==int(q.node) &&
         q.node<entry.count && entry.types[q.node]==q.type?MapResult::Entered:MapResult::Changed);
    ReleaseSRWLockShared(&guard);
    return result;
}

Json map_snapshot(bool on_map,bool in_node,uint64_t now) {
    MapCopy m;
    AcquireSRWLockShared(&guard);
    m=on_map?current:entry;
    ReleaseSRWLockShared(&guard);
    if (!on_map) {
        Json out={{"observed",false},{"reason","outside_map"}};
        if (in_node && m.tick && m.entered>=0) {
            auto& node=out["last_entry_request"]=summary(m);
            node["index"]=m.entered;
            node["type"]=m.types[m.entered];
        }
        return out;
    }
    if (!m.tick || now<m.tick || now-m.tick>=250)
        return {{"observed",false},{"reason","no_fresh_map_tick"}};
    auto out=summary(m);
    out["observed"]=true;
    out["marker_read"]=m.marker;
    out["at"]=position(m.marker?m.at:-1);
    out["selected"]=position(m.marker?m.selected:-1);
    out["next"]=position(m.marker?m.next:-1);
    out["reachable"]=nullptr;
    out["direct_status"]=m.path?m.path:"observed";
    out["direct_combat"]=Json::array();
    out["direct_other"]=Json::array();
    out["direct_count"]=m.path?Json(nullptr):Json(m.exits);
    if (!m.path) for (unsigned i=0;i<m.exits;++i) {
        const auto& e=m.edges[i];
        auto& adjacent=out[combat(m.types[e.index])?"direct_combat":"direct_other"];
        adjacent.push_back({{"index",e.index},{"type",m.types[e.index]},
                            {"ready",!e.blocked},{"reason",e.blocked?e.blocked:"available"}});
    }
    auto& nodes=out["nodes"]=Json::array();
    for (uint32_t i=0;i<m.count;++i) {
        const auto type=m.types[i];
        nodes.push_back({{"index",i},{"type",type},{"combat",combat(type)}});
    }
    return out;
}
} // namespace mgmp::inspect
