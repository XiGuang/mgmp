// The station and mgmp_ctl deliberately share the observer, JSON-to-command
// conversion and PID-verified local pipe. There is no fallback to key presses.
#include "mgmp_ctl.h"
#include "mgmp_lab_rpc.h"
#include "mgmp_lab_trace.h"
#include "mgmp_build.h"
#include "mgmp_inspect_json.h"
#include <bcrypt.h>
#include <set>

namespace lab_rpc {
namespace {
using namespace lab_digest;
using namespace mgmp::rpc;
struct Label {Kind kind;const char* text;};
constexpr Label commands[]={
    {Kind::Status,"game status"},{Kind::Cats,"cats list"},{Kind::Party,"party inspect"},
    {Kind::Route,"route status"},{Kind::Diagnostic,"diagnostic summary"},{Kind::Battle,"battle status"},
    {Kind::SteamHost,"session steam-host"},{Kind::SteamJoin,"session steam-join"},
    {Kind::SteamApprove,"session steam-approve"},
    {Kind::Play,"game play"},{Kind::LoadLab,"game load-lab"},{Kind::BoxAdd,"box add"},
    {Kind::BoxRemove,"box remove"},{Kind::Ready,"box ready"},{Kind::Propose,"route propose"},
    {Kind::Accept,"route accept"}
};
Json clean_reason(const Json& r) {
    return label(r,"reason",{"precondition","safety_gate","missing_lab_key","invalid_request",
        "stale_or_conflicting_id","busy","deadline","pipe_busy","reply_timeout","reader_left",
        "reply_lost","control_unavailable","write_failed","invalid_reply","control_error",
        "room_created","request_delivered","paired_connected","room_unavailable_for_pair",
        "room_open_failed","paired_handshake_failed","paired_request_missing",
        "picker_observed","lab_home_observed","box_add_observed","box_remove_observed",
        "ready_observed","proposal_observed","route_agreed","button_unavailable",
        "roster_or_session_changed","scene_or_profile_changed","route_changed",
        "stale_route","wrong_role","route_not_editable","route_unavailable","already_proposed",
        "drag_in_progress","home_unavailable","ineligible_cat","placement_unavailable",
        "unreadable_actor","ambiguous_actor","actor_unavailable","box_unavailable","unreadable_box",
        "box_limit","inconsistent_location","already_boxed","room_unavailable","not_boxed",
        "unknown_origin","native_placement_rejected","box_mismatch","prompt_owner",
        "prompt_missing","unexpected_prompt","prompt_roster"});
}
Json job(const Json& c,const char* field) {
    return label(c,field,{"","Colorless","Fighter","Mage","Hunter","Cleric","Thief","Tank",
        "Necromancer","Druid","Tinkerer","Monk","Butcher","Jester","Psychic"});
}
Json owner(const Json& c) {return label(c,"owner",{"host","guest","solo","ai"});}
Json side_status(const Json& s,const char* key) {
    if (!s.contains(key) || !s.at(key).contains("ids") || !s.at(key).at("ids").is_array())
        return nullptr;
    const auto& side=s[key];
    return {{"count",side["ids"].size()},{"ready",flag(side,"ready")}};
}
Json status(const Json& s) {
    auto p=point(s);
    p["role"]=label(s,"role",{"host","guest","solo"});
    p["home"]=label(s,"home_source",{"last_lab_save","session_home","unavailable"});
    for (auto key:{"local","remote"}) p[key]=side_status(s,key);
    if (s.contains("pair")) {
        for (auto key:{"ready","hosting","offer","applicant","matched","frozen"})
            p["pair"][key]=flag(s.at("pair"),key);
    }
    const auto& b=s.at("battle");
    for (auto key:{"halted","diverged","waiting_input","lockstep","barrier_open"})
        p[key]=flag(b,key);
    if (flag(b,"waiting_input") && b.contains("input")) {
        const auto& a=b.at("input");
        p["actor"]=count(a,"actor");
        p["owner"]=owner(a);
        p["local_poll"]=flag(a,"local_poll");
    }
    return p;
}
// The same cat may have different save keys on opposite PCs. Compare
// per-invitation labels without exposing reusable identities or row keys.
Json tag(const Json& row,const Group& key) {
    if (!key[0] || !key[1] || !row.contains("identity") ||
        !row["identity"].is_number_unsigned() || row["identity"]==0) return nullptr;
    auto id=row["identity"].get<uint64_t>();
    BYTE digest[32]{};
    auto secret=reinterpret_cast<PUCHAR>(const_cast<uint64_t*>(key.data()));
    if (BCryptHash(BCRYPT_HMAC_SHA256_ALG_HANDLE,secret,sizeof key,reinterpret_cast<PUCHAR>(&id),
                   sizeof id,digest,sizeof digest)!=0) return nullptr;
    std::string v;
    constexpr char digits[]="0123456789abcdef";
    for (int i=0;i<16;++i) {v+=digits[digest[i]>>4];v+=digits[digest[i]&15];}
    return v;
}
Json party(const Json& rows,const Group& group) {
    if (!rows.is_array() || rows.size()>4) return nullptr;
    std::set<uint64_t> identities;
    auto members=Json::array();
    unsigned host=0,guest=0;
    for (const auto& c:rows) {
        auto who=owner(c);
        if (who=="host") ++host;
        if (who=="guest") ++guest;
        if (c.contains("identity") && c["identity"].is_number_unsigned() && c["identity"]!=0)
            identities.insert(c["identity"].get<uint64_t>());
        members.push_back({{"tag",tag(c,group)},{"owner",who},{"job",job(c,"job")},{"preview_job",job(c,"preview_job")},
            {"source",label(c,"source",{"last_lab_save","verified_launch","preview","boxed"})}});
    }
    return {{"four",identities.size()==4 && host==2 && guest==2},{"members",members}};
}
Json vote(const Json& r) {
    auto choices=Json::array();
    for (auto act:{"alley","desert","lab"}) if (r.contains("available"))
        for (const auto& a:r["available"]) if (a==act) {choices.push_back(act);break;}
    return {{"phase",label(r,"phase",{"off","waiting","editing","proposed","accepted","locking","agreed"})},
        {"round",count(r,"round")},{"act",label(r,"act",{"","alley","desert","lab"})},
        {"preference",label(r,"preference",{"","normal","hard","crazy","impossible"})},
        {"normal_only",flag(r,"normal_only")},{"available",choices}};
}
} // namespace

const char* name(Kind k) {
    for (auto& c:commands) if (c.kind==k) return c.text;
    return "invalid";
}
bool parse(const std::string& line,Call& out) {
    if (line.size()>512) return false;
    Call q;
    std::set<std::string> keys;
    bool invalid=false;
    auto r=Json::parse(line,[&](int depth,Json::parse_event_t e,Json& v) {
        if (depth>1 || e==Json::parse_event_t::array_start ||
            (e==Json::parse_event_t::key && !keys.insert(v.get<std::string>()).second)) invalid=true;
        return true;
    },false);
    if (invalid || !r.is_object() || !r["id"].is_number_unsigned() || !r["command"].is_string())
        return false;
    q.id=r["id"].get<uint64_t>();
    for (auto& c:commands) if (r["command"]==c.text) q.kind=c.kind;
    auto number=[&](const char* k,uint32_t& x) {
        if (!r.contains(k) || !r[k].is_number_unsigned() || r[k]>UINT32_MAX) return false;
        x=r[k].get<uint32_t>();
        return true;
    };
    if (r.contains("timeout_ms") && !number("timeout_ms",q.timeout_ms)) return false;
    if (box(q.kind) && !number("cat",q.cat)) return false;
    if (route(q.kind)) {
        if (!number("round",q.round) || !r.contains("act") || !r.contains("preference")) return false;
        for (q.act=1;q.act<=3 && r["act"]!=mgmp::inspect::acts[q.act];++q.act) {}
        while (q.level<4 && r["preference"]!=mgmp::inspect::levels[q.level]) ++q.level;
    }
    if (r.size()!=2u+r.contains("timeout_ms")+box(q.kind)+3u*route(q.kind) || !q.valid()) return false;
    out=q;
    return true;
}
Json failure(uint64_t id,const char* reason,const char* result) {
    return {{"id",id},{"ok",false},{"reason",reason},{"result",result},
            {"dispatched",false},{"replayed",false}};
}

void Station::sample(const Json& frame) {
    const auto& s=frame.at("state");
#ifdef MGMP_RPC_FIXTURE
    constexpr auto source="fixture";
#else
    constexpr auto source="game";
#endif
    if (!pid_ || s.at("pid")!=pid_ || s.at("source")!=source || s.at("build")!=mgmp::kBuildLabel)
        throw std::runtime_error("unexpected observer");
    history_.add(s);
    latest_=status(s);
    bool active=flag(s,"connected");
    if (history_.failed() || (connected_ && !active)) stop();
    connected_|=active;
}
void Station::collect() {
    if (!trace_) return;
    trace_->poll();
    if (trace_->failed()) stop();
}
Json Station::diagnostics() const {
    auto d=history_.json();
    if (trace_) d["trace"]=trace_->json();
    d["latest"]=latest_;
    d["last_action"]=last_action_;
    d["frozen"]=frozen_;
    return d;
}
Json Station::roster(const Json& s,const Json& d) {
    if (!d.contains("cats") || !d["cats"].is_array() || d["cats"].size()>128 ||
        flag(s,"cats_truncated") || !s.contains("local") || !s["local"].contains("ids") ||
        !s["local"]["ids"].is_array() || s.at("scene")!="House" ||
        s.at("home_source")!="last_lab_save" || flag(s,"switching") || flag(s,"connected"))
        return nullptr;
    auto rows=Json::array();
    std::vector<Cat> pending;
    std::set<uint64_t> keys,identities;
    for (const auto& c:d.at("cats")) {
        if (!c.contains("id") || !c.contains("identity") || !c["id"].is_number_unsigned() ||
            !c["identity"].is_number_unsigned()) return nullptr;
        Cat a{c["id"].get<uint64_t>(),c["identity"].get<uint64_t>()};
        if (!a.key || !a.identity || a.key>INT64_MAX || !keys.insert(a.key).second ||
            !identities.insert(a.identity).second) return nullptr;
        pending.push_back(a);
        bool boxed=false;
        for (auto& id:s["local"]["ids"]) if (id==a.key) boxed=true;
        rows.push_back({{"tag",tag(c,group_)},{"cat",pending.size()},{"job",job(c,"job")},
                        {"level",count(c,"level")},{"boxed",boxed}});
    }
    // Never silently rebind an existing handle to another cat.
    if (!cats_.empty()) {
        if (pending.size()!=cats_.size()) return nullptr;
        for (size_t i=0;i<cats_.size();++i)
            if (pending[i].key!=cats_[i].key || pending[i].identity!=cats_[i].identity) return nullptr;
    } else cats_=std::move(pending);
    return rows;
}

Json Station::execute(const Call& q,uint64_t deadline) {
    collect();
    if (frozen_ && !read(q.kind)) return failure(q.id,"writes_frozen");
    auto result=Json{{"id",q.id},{"ok",true},{"result","success"},{"reason","observed"},
                     {"dispatched",false},{"replayed",false}};
    Json frame;
    auto until=GetTickCount64()+q.timeout_ms;
    if (deadline && until>deadline) until=deadline;
    try {
        frame=ctl::observe(pid_,"snapshot");
        sample(frame);
    } catch (...) {
        stop();
        collect();
        auto lost=failure(q.id,"observer_unavailable","failed");
        lost["diagnostics"]=diagnostics();
        return lost;
    }
    collect();
    const auto& s=frame.at("state");
    const auto& d=frame.at("data");
    if (read(q.kind)) {
        result["state"]=latest_;
        if (q.kind==Kind::Diagnostic) result["diagnostics"]=diagnostics();
        if (q.kind==Kind::Battle && !flag(s.at("battle"),"observed"))
            return failure(q.id,"no_battle_boundary");
        if (q.kind==Kind::Cats) {
            auto cats=roster(s,d);
            if (cats.is_null()) return failure(q.id,"roster_unavailable");
            result["cats"]=std::move(cats);
        }
        if (q.kind==Kind::Party) result["party"]=party(d.at("party"),group_);
        if (q.kind==Kind::Route) {
            result["route"]=vote(s.at("route"));
            if (s.contains("run") && s["run"].is_string()) run_=s.at("run").get<std::string>();
        }
        return result;
    }
    if (frozen_) return failure(q.id,"writes_frozen");
    Json local={{"id",q.id},{"command",name(q.kind)}};
    if (box(q.kind)) {
        if (q.cat>cats_.size()) return failure(q.id,"unknown_cat_handle");
        if (roster(s,d).is_null()) return failure(q.id,"stale_roster");
        local["cat"]=cats_.at(q.cat-1).key;
    }
    if (route(q.kind)) {
        if (run_.empty() || !s.contains("run") || s.at("run")!=run_)
            return failure(q.id,"route_not_observed");
        local["run"]=run_;
        local["round"]=q.round;
        local["act"]=mgmp::inspect::acts[q.act];
        local["preference"]=mgmp::inspect::levels[q.level];
    }
    auto now=GetTickCount64();
    if (until<now+250) return failure(q.id,"deadline","timeout");
    local["timeout_ms"]=until-now;
    const auto answer=ctl::control_request(pid_,local.dump(),until);
    result["result"]=label(answer,"result",{"success","refused","failed","timeout"});
    result["reason"]=clean_reason(answer);
    for (const auto key:{"ok","dispatched","replayed","confirmation_dispatched"})
        result[key]=flag(answer,key);
    if (result["ok"]!=(result["result"]=="success") || result["reason"]=="unknown" ||
        result["result"]=="unknown") return failure(q.id,"invalid_reply","failed");
    return result;
}

Json Station::invoke(const Call& q,uint64_t deadline) {
    if (!q.valid()) return failure(q.id,"invalid_request");
    if (q==last_) {
        auto r=receipt_;
        r["replayed"]=true;
        return r;
    }
    if (q.id<=last_.id) return failure(q.id,"stale_or_conflicting_id");
    last_=q;
    try { receipt_=execute(q,deadline); }
    catch (...) {receipt_=failure(q.id,"station_error","failed");}
    if (receipt_["result"]=="failed" || receipt_["result"]=="timeout") stop();
    receipt_["frozen"]=frozen_;
    receipt_["command"]=name(q.kind);
    if (receipt_.dump().size()>max_response) receipt_=failure(q.id,"response_too_large");
    if (!read(q.kind) && receipt_["reason"]!="writes_frozen") {
        last_action_=receipt_;
        last_action_.erase("diagnostics");
    }
    return receipt_;
}
} // namespace lab_rpc
