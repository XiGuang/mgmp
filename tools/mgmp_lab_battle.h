#pragma once
// Whitelist only values copied by the game's current battle observer.
// Starting slots describe the last logical turn boundary. The current
// input request and native receipt can already refer to a later action.
#include "mgmp_lab_digest.h"

namespace lab_rpc::battle {
using namespace lab_digest;
inline Json scalar(const Json& v) {
    if (!v.is_number_integer()) return nullptr;
    if (v.is_number_unsigned()) {
        if (v.get<uint64_t>()>INT32_MAX) return nullptr;
    } else if (v.get<int64_t>()<INT32_MIN || v.get<int64_t>()>INT32_MAX) return nullptr;
    return v;
}
inline Json vector(const Json& obj,const char* field) {
    auto v=obj.find(field);
    if (v==obj.end() || !v->is_array() || v->size()!=2) return nullptr;
    auto x=scalar(v->at(0)),y=scalar(v->at(1));
    if (x.is_null() || y.is_null()) return nullptr;
    return Json::array({x,y});
}
inline Json applied(const Json& b,const char* key="last_apply") {
    auto item=b.find(key);
    if (item==b.end()) return nullptr;
    const auto& a=*item;
    auto kind=label(a,"kind",{"ability","endturn"});
    auto turn=count(a,"turn"),actor=count(a,"actor");
    if (kind=="unknown" || turn.is_null() || (!actor.is_null() && actor>=254)) return nullptr;
    Json out={{"actor",actor},{"turn",turn},{"kind",kind}};
    if (kind=="ability") {
        auto target=vector(a,"target"),direction=vector(a,"direction");
        if (target.is_null() || direction.is_null()) return nullptr;
        out["target"]=target;
        out["direction"]=direction;
    }
    return out;
}
inline Json skill(const Json& entry) {
    auto kind=label(entry,"kind",{"move","attack","bonus","spell"});
    auto index=count(entry,"index");
    if (kind=="unknown" || index.is_null() || index>63 || (kind!="spell" && index!=0)) return nullptr;
    return {{"kind",kind},{"index",index}};
}
inline Json player(const Json& b) {
    auto result=applied(b,"last_player");
    if (result.is_null() || result["actor"].is_null()) return nullptr;
    const auto& r=b.at("last_player");
    auto owner=label(r,"owner",{"host","guest"});
    auto request=count(r,"request"),sequence=count(r,"applied");
    if (owner=="unknown" || request.is_null() || request==0 || sequence.is_null() || sequence==0 ||
        !b.contains("actions") || sequence!=count(b.at("actions"),"applied")) return nullptr;
    result["owner"]=owner;
    result["applied"]=sequence;
    result["request"]=request;
    if (result.at("kind")=="ability") {
        if (!r.contains("skill")) return nullptr;
        auto slot=skill(r.at("skill"));
        if (slot.is_null()) return nullptr;
        result["skill"]=slot;
    }
    return result;
}
inline Json previous(const Json& b) {
    if (flag(b,"observed") || !b.contains("previous")) return nullptr;
    const auto& v=b.at("previous");
    const auto id=digest(v,"battle_id"),turn=count(v,"turn"),total=count(v,"count"),
               base=count(v,"player_base"),native=count(v,"native_applies");
    if (id.is_null() || id=="0000000000000000" || turn.is_null() || total.is_null() ||
        total==0 || total>254 || base.is_null() || native.is_null() || !v.contains("actions")) return nullptr;
    const auto& a=v.at("actions");
    const auto sent=count(a,"sent"),current=count(a,"applied");
    if (sent.is_null() || current.is_null() || sent>current || base>current || count(a,"pending")!=0 ||
        !a.contains("outstanding") || a.at("outstanding")!=false) return nullptr;
    const auto decision=player(v),last=applied(v);
    if ((current==base)!=decision.is_null() || (native==0)!=last.is_null()) return nullptr;
    return {{"battle_id",id},{"turn",turn},{"count",total},{"player_base",base},
            {"native_applies",native},{"last_apply",last},{"last_player",decision},
            {"actions",{{"sent",sent},{"applied",current},{"pending",0},{"outstanding",false}}}};
}
inline Json rows(const Json& data,bool& complete) {
    auto list=data.find("actors");
    if (list==data.end() || !list->is_array() || list->empty() || list->size()>254) return nullptr;
    auto result=Json::array();
    for (const auto& a:*list) {
        auto slot=count(a,"slot"),owner=label(a,"owner",{"host","guest","ai","solo"});
        if (slot!=result.size()) return nullptr;
        if (owner=="unknown" || !a.contains("present") || !a.at("present").is_boolean()) complete=false;
        Json row={{"slot",slot},{"owner",owner},{"readable",flag(a,"readable")},
                  {"present",a.contains("present") && a.at("present").is_boolean()?a.at("present"):Json(nullptr)}};
        if (flag(a,"present") && !flag(a,"readable")) complete=false;
        if (flag(a,"present") && flag(a,"readable")) {
            row["controller"]=label(a,"controller",{"generic","pattern","inert","player"});
            for (auto key:{"hp","max_hp","shield","divine_shield"}) {
                row[key]=a.contains(key)?scalar(a.at(key)):Json(nullptr);
                if (row[key].is_null()) complete=false;
            }
            if (!a.contains("dead") || !a.at("dead").is_boolean()) complete=false;
            row["dead"]=flag(a,"dead");
            row["tile"]=vector(a,"tile");
            row["facing"]=vector(a,"facing");
            if (row["facing"].is_null() || !a.contains("tile") ||
                (!a.at("tile").is_null() && row["tile"].is_null())) complete=false;
            if (a.contains("passives")) {
                const auto& p=a.at("passives");
                row["passives"]={{"count",count(p,"count")},{"hash",digest(p,"hash")}};
            }
        }
        result.push_back(std::move(row));
    }
    return result;
}
#ifdef MGMP_LOCAL_HOME_PROBE
// Add post-action values only to the local actor page, never to the
// NextTurn material. A remote player poll has no current occupants.
inline bool occupants(Json& page,const Json& poll,size_t total,size_t offset) {
    const auto board=poll.find("occupants");
    if (board==poll.end()) return true;
    if (!board->is_array() || board->size()!=total) return false;
    for (size_t i=0;i<page.size();++i) {
        const auto& at=board->at(offset+i);
        page[i]["current"]=at.is_null()?Json(nullptr):Json{{"tile",vector(at,"tile")},{"hp",count(at,"hp")}};
    }
    return true;
}
#endif
inline std::string material(Json roster) {
    // Presentation writes facing during combat animations. Keep it on the
    // diagnostic page, never compare it across machines (see mgmp_lockstep).
    for (auto& actor:roster) actor.erase("facing");
    return roster.dump();
}
inline Json buttons(const Json& p,const Json& slots,Json& status) {
    auto empty=Json::array();
    if (!flag(p,"local_poll")) {status="not_local";return empty;}
    status=label(p,"button_status",{"observed","unobserved","wrong_subject","stale_subject",
                                    "invalid_bar","ambiguous_button","unverified_binding"});
    if (status=="unknown") status="unobserved"; // earlier observer
    if (status!="observed") return empty;
    status="unverified_binding";
    auto list=p.find("buttons");
    if (!flag(p,"slots_read") || list==p.end() || !list->is_array() ||
        list->empty() || list->size()>32) return empty;
    auto result=Json::array();
    for (const auto& v:*list) {
        if (!v.contains("skill") || !v.contains("ready") || !v.at("ready").is_boolean()) return empty;
        auto slot=skill(v.at("skill"));
        auto why=label(v,"reason",{"available","disabled","blocked","cooldown","unsupported_trigger",
                                   "unsupported_target_mode"});
        if (slot.is_null() || why=="unknown" || flag(v,"ready")!=(why=="available")) return empty;
        unsigned matches=0;
        for (const auto& entry:slots) if (entry==slot) ++matches;
        if (matches!=1) return empty;
        for (const auto& prev:result) if (prev.at("skill")==slot) return empty;
        result.push_back({{"skill",slot},{"ready",flag(v,"ready")},{"reason",why}});
    }
    status="observed";
    return result;
}
inline Json targets(const Json& p,const Json& preview,const Json& choices) {
    auto raw=p.find("legal_targets");
    if (raw==p.end() || !raw->is_object() || !raw->contains("skill") || preview.is_null() ||
        !flag(p,"can_select")) return nullptr;
    auto slot=skill(raw->at("skill")),mode=count(*raw,"mode"),origin=vector(*raw,"origin");
    if (slot.is_null() || slot!=preview.at("skill") || mode.is_null() || mode>2 || origin.is_null())
        return nullptr;
    for (const auto& n:origin) if (n<0 || n>=1024) return nullptr;
    bool bound=false;
    for (const auto& button:choices) if (button.at("skill")==slot) bound=true;
    if (!bound) return nullptr;
    auto list=raw->find("values");
    if (list==raw->end() || !list->is_array() || list->size()>256) return nullptr;
    auto values=Json::array();
    for (const auto& point:*list) {
        if (!point.is_array() || point.size()!=2) return nullptr;
        auto x=scalar(point.at(0)),y=scalar(point.at(1));
        if (x.is_null() || y.is_null() ||
            (mode==0 ? (x<0 || x>=1024 || y<0 || y>=1024) :
                       (x< -1 || x>1 || y< -1 || y>1 || (x==0 && y==0)))) return nullptr;
        for (const auto& prev:values) if (prev==point) return nullptr;
        values.push_back(point);
    }
    return {{"skill",slot},{"mode",mode},{"origin",origin},{"values",values}};
}
inline Json input(const Json& b) {
    if (!flag(b,"waiting_input") || !b.contains("input")) return nullptr;
    const auto& p=b.at("input");
    auto actor=count(p,"actor"),request=count(p,"request");
    if (actor.is_null() || actor>=254 || request.is_null() || request==0 ||
        !p.contains("local_poll") || !p.at("local_poll").is_boolean() ||
        !p.contains("slots") || !p.at("slots").is_array() || p.at("slots").size()>67) return nullptr;
    auto slots=Json::array();
    for (const auto& entry:p.at("slots")) {
        auto slot=skill(entry);
        if (slot.is_null()) return nullptr;
        slots.push_back(slot);
    }
    auto status=label(p,"preview_status",{"none","not_local","unreadable","unverified_slot","observed"});
    Json preview=nullptr;
    if (status=="observed") {
        status="unverified_slot";
        if (flag(p,"local_poll") && flag(p,"slots_read") && p.contains("preview") &&
            p["preview"].contains("skill")) {
            const auto& raw=p.at("preview");
            auto slot=skill(raw.at("skill")),target=vector(raw,"target"),direction=vector(raw,"direction");
            unsigned found=0;
            for (const auto& known:slots) if (known==slot) ++found;
            if (found==1 && !target.is_null() && !direction.is_null()) {
                status="observed";
                preview={{"skill",slot},{"target",target},{"direction",direction}};
            }
        }
    }
    Json observed;
    auto choices=buttons(p,slots,observed);
    const auto bar=p.find("end_turn");
    Json end=nullptr;
    if (bar!=p.end()) {
        auto why=label(*bar,"reason",{"available","not_local","unobserved","wrong_subject","stale_subject",
            "invalid_bar","ambiguous_button","unbound_button","unsupported_trigger","disabled","blocked","cooldown"});
        const bool ready=why=="available" && flag(*bar,"ready") && flag(p,"local_poll");
        end={{"ready",ready},{"reason",why}};
    }
    return {{"actor",actor},{"owner",label(p,"owner",{"host","guest","solo"})},{"end_turn",end},
            {"local_poll",flag(p,"local_poll")},{"request",request},{"slots_read",flag(p,"slots_read")},
            {"button_status",observed},{"buttons",choices},
            {"can_select",flag(p,"can_select") && observed=="observed" &&
                          (status=="observed" || (status=="none" && p.contains("preview") && p.at("preview").is_null()))},
            {"slots",slots},{"preview_status",status},{"preview",preview},
            {"legal_targets",targets(p,preview,choices)}};
}
// A paired click must refer to the owner's own, still-current player poll.
// The wire has no free-form battle identifier. Supply it from both reads
// here and check it a third time on the native callback thread.
inline Json authorization(const Json& s,bool select=false) {
    if (!s.contains("pair") || !s.contains("battle") || !s.contains("role") ||
        !s.contains("scene") || s.at("scene")!="Battle" || !s.contains("stage") ||
        s.at("stage")!="adventure" || !flag(s,"connected") || !flag(s,"scene_controllable") ||
        flag(s,"switching")) return nullptr;
    const auto& pair=s.at("pair");
    const auto& b=s.at("battle");
    if (!flag(pair,"ready") || !flag(pair,"matched") || flag(pair,"frozen") ||
        !flag(b,"observed") || !flag(b,"membership_read") || !flag(b,"lockstep") ||
        !flag(b,"control_checked") || !flag(b,"barrier_open") || flag(b,"halted") ||
        flag(b,"diverged") || count(b,"desyncs")!=0 || !b.contains("actions")) return nullptr;
    const auto& a=b.at("actions");
    const auto id=digest(b,"battle_id"),turn=count(b,"turn"),applied=count(a,"applied"),
               base=count(b,"player_base"),agreements=count(b,"agreements");
    if (id.is_null() || id=="0000000000000000" || turn.is_null() || applied.is_null() ||
        base.is_null() || base>applied || (applied!=base && player(b).is_null()) ||
        agreements.is_null() || agreements<=turn || count(a,"pending")!=0 ||
        !a.contains("outstanding") || a.at("outstanding")!=false) return nullptr;
    const auto p=input(b);
    if (p.is_null() || !flag(p,"local_poll") ||
        p.at("owner")!=s.at("role") || (s.at("role")!="host" && s.at("role")!="guest") ||
        flag(pair,"hosting")!=(s.at("role")=="host")) return nullptr;
    const auto& raw=b.at("input");
    if (!s.contains("tick_ms") || !s.at("tick_ms").is_number_unsigned() ||
        !raw.contains("poll_ms") || !raw.at("poll_ms").is_number_unsigned()) return nullptr;
    const auto now=s.at("tick_ms").get<uint64_t>(),tick=raw.at("poll_ms").get<uint64_t>();
    if (!tick || tick>now || now-tick>750) return nullptr;
    Json out={{"battle_id",id},{"turn",turn},{"actor",p.at("actor")},
              {"request",p.at("request")},{"applied",applied}};
    if (!select) return flag(p.at("end_turn"),"ready")?out:Json(nullptr);
    if (!flag(p,"can_select")) return nullptr;
    out["buttons"]=p.at("buttons");
    out["native"]=count(b,"native_applies");
    out["sent"]=count(a,"sent");
    if (out["native"].is_null() || out["sent"].is_null() || out["sent"]>applied) return nullptr;
    out["legal_targets"]=p.at("legal_targets");
    out["selected"]=p.at("preview_status")=="observed"?p.at("preview").at("skill"):Json(nullptr);
    return out;
}
} // namespace lab_rpc::battle
