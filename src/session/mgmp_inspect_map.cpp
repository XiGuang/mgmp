// Copy only from the current MapScreen::update or EnterNode argument.
// Never query a remembered MapScreen*, snap the marker or ask for a jump.
#include "mgmp_inspect.h"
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
struct MapCopy {
    uint64_t tick=0,digest=0;
    int at=-1,next=-1,selected=-1,entered=-1;
    uint32_t count=0,types[limit]{};
    bool marker=false;
};
MapCopy current,entry;
SRWLOCK guard=SRWLOCK_INIT;

template<class T>
bool read(const void* p,size_t off,T& v) noexcept {
    return p && mem_read(static_cast<const uint8_t*>(p)+off,&v,sizeof(v));
}

bool copy(MapCopy& m,const void* map,const void* entering) noexcept {
    const void *data=nullptr,*marker=nullptr,*at=nullptr,*next=nullptr,*chosen=nullptr;
    if (!read(map,kMap_NodeCount,m.count) || !m.count || m.count>limit ||
        !read(map,kMap_NodeData,data) || !data) return false;
    m.marker=read(map,kMap_Marker,marker) && read(marker,kMarker_AtNode,at) &&
             read(marker,kMarker_NextNode,next) && read(marker,kMarker_Selected,chosen);
    // Fingerprint includes all four seed words, type and vector order.
    // No raw seeds or native addresses survive the update.
    uint64_t words[limit][5]{};
    for (uint32_t i=0;i<m.count;++i) {
        const void* node=nullptr;
        if (!read(data,sizeof(node)*i,node) || !read(node,kNode_Type,m.types[i]) ||
            !mem_read(static_cast<const uint8_t*>(node)+kNode_Seed,words[i],4*sizeof(uint64_t)))
            return false;
        words[i][4]=m.types[i];
        if (node==at) m.at=int(i);
        if (node==next) m.next=int(i);
        if (node==chosen) m.selected=int(i);
        if (node==entering) m.entered=int(i);
    }
    if ((at && m.at<0) || (next && m.next<0) || (chosen && m.selected<0)) m.marker=false;
    if (entering && m.entered<0) return false;
    m.digest=savefile_hash(words,uint32_t(sizeof(words[0])*m.count));
    m.tick=GetTickCount64();
    return true;
}

Json position(int index) { return index<0?Json(nullptr):Json(index); }
Json summary(const MapCopy& m) {
    char buf[17]{};
    std::snprintf(buf,sizeof(buf),"%016llx",static_cast<unsigned long long>(m.digest));
    return {{"sample_ms",m.tick},{"fingerprint",buf},{"count",m.count}};
}
} // namespace

void map_updated(const void* map,const void* entering) noexcept {
    const auto& c=config();
    if (!c.test_copy || !c.live_inspect || !c.net_native_box) return;
    MapCopy m;
    if (!copy(m,map,entering)) m={};
    AcquireSRWLockExclusive(&guard);
    if (entering) {
        entry=m;
        current={};
    } else current=m;
    ReleaseSRWLockExclusive(&guard);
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
    auto& nodes=out["nodes"]=Json::array();
    for (uint32_t i=0;i<m.count;++i) {
        const auto type=m.types[i];
        nodes.push_back({{"index",i},{"type",type},{"combat",type>=5 && type<=8}});
    }
    return out;
}
} // namespace mgmp::inspect
