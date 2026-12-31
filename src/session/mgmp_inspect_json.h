#pragma once
#include "mgmp_expedition.h"
#include "json.hpp"

namespace mgmp::inspect {
using Json=nlohmann::json;
Json battle_snapshot(bool in_battle,bool can_play,uint64_t now,bool show_previous);
namespace level { Json snapshot(bool visible); }
Json prep_snapshot(const std::string& page,bool can_play);
Json map_snapshot(bool on_map,bool in_node,uint64_t now);
inline constexpr const char* acts[]={"","alley","desert","lab"};
inline constexpr const char* levels[]={"normal","hard","crazy","impossible"};
inline constexpr const char* phases[]={"off","waiting","editing","proposed","accepted","locking","agreed"};

inline Json vote_json(const expedition::RouteView& v) {
    Json vote={{"phase",phases[int(v.phase)]},{"round",v.round},{"act",acts[v.act]},
               {"preference",v.act?levels[v.difficulty]:""},{"suggestion",acts[v.suggestion]},
               {"suggested_level",v.suggestion?levels[v.suggested_difficulty]:""}};
    vote["available"]=Json::array();
    for (unsigned i=1;i<=3;++i) if (v.local_mask&v.peer_mask&(1<<(i-1)))
        vote["available"].push_back(acts[i]);
    vote["normal_only"]=v.local_mask==1 || v.peer_mask==1;
    return vote;
}
inline Json side(const expedition::Box::Side& s) {
    auto ids=Json::array();
    for (auto& c:s.cats) if (c.key) ids.push_back(c.key);
    return {{"ids",ids},{"ready",s.ready},{"revision",s.revision}};
}
inline Json cat_details(const expedition::Cat& c) {
    using namespace expedition;
    Details d;
    Outfit gear;
    if (!describe(c.record,d,&gear)) return {{"id",c.key},{"unavailable",true}};
    Json result={{"id",c.key},{"identity",d.identity},{"name",d.name},{"job",d.job},{"level",d.level}};
    for (const auto& item:gear) result["gear"].push_back(item.name);
    CatProfile stats;
    if (cat_profile(c.record,stats)) {
        result["stats"]={{"base",stats.base},{"growth",stats.growth},{"injury",stats.injury}};
        result["hp"]=stats.full_hp()?Json("full"):Json(stats.hp);
        result["active"]=stats.active;
        result["passive"]=stats.passive;
    }
    return result;
}
}
