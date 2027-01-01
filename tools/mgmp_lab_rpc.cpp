// The station and mgmp_ctl deliberately share the observer, JSON-to-command
// conversion and PID-verified local pipe. There is no fallback to key presses.
#include "mgmp_ctl.h"
#include "mgmp_lab_rpc.h"
#include "mgmp_lab_trace.h"
#include "mgmp_lab_battle.h"
#include "mgmp_lab_point.h"
#include "mgmp_build.h"
#include "mgmp_inspect_json.h"
#include <bcrypt.h>
#include <set>
#include <algorithm>
#include <charconv>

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
    {Kind::Accept,"route accept"},{Kind::Prep,"prep inspect"},{Kind::PrepFocus,"prep focus"},
    {Kind::ClassSelect,"class select"},{Kind::ClassConfirm,"class confirm"},
    {Kind::Launch,"adventure launch"},{Kind::Map,"map inspect"},
    {Kind::StationStatus,"station status"},{Kind::StationPrepare,"station prepare"},
    {Kind::StationCommit,"station commit"},{Kind::BattleActors,"battle actors"},
    {Kind::BattleActions,"battle actions"},{Kind::EndTurn,"battle end-turn"},
    {Kind::MapSelect,"map select"},{Kind::SelectSkill,"battle select"},
    {Kind::ConfirmTarget,"battle confirm"},{Kind::LevelSelect,"level select"}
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
        "prompt_missing","unexpected_prompt","prompt_roster",
        "prep_unavailable","prep_party_changed","prep_assignment_invalid","not_local_cat",
        "already_focused","prep_index_limit","wrong_prep_page","unassigned_class","wrong_focus",
        "class_already_set","class_unavailable","ambiguous_class","ambiguous_prep_button",
        "prep_button_unavailable","prep_binding_changed","prep_changed","focus_observed",
        "class_observed","storage_observed","prep_detached","prep_focus_pending","prep_roster_pending",
        "prep_roster_invalid","prep_controller_unavailable","prep_entries_unavailable",
        "prep_tag_unreadable","prep_item_unreadable","prep_buttons_unavailable",
        "multiple_starts","chapter_page_observed","native_start_returned",
        "stale_level_choice","wrong_level_owner","level_choice_unavailable","level_choice_spent",
        "level_choice_changed","level_choice_observed",
        "stale_battle_input","wrong_battle_owner","end_button_unavailable","battle_input_spent",
        "battle_receipt_changed","end_turn_observed","node_entry_observed","map_choice_unavailable",
        "skill_unavailable","skill_already_selected","skill_binding_changed",
        "skill_preview_observed","skill_preview_changed","ability_applied","target_unavailable",
        "concurrent_input","target_adapter_unavailable",
        "map_choice_changed","map_choice_spent","map_entry_changed"});
}
// The guest may have disabled buttons. Keep topology and local readiness
// separate, and never forward engine strings or pointer values.
void exits(Json& point,const Json& m,const Json& nodes) {
    auto status=label(m,"direct_status",{"observed","unobserved","moving","wrong_source",
        "source_incomplete","bad_outgoing","ambiguous_node","unknown_node"});
    if (status!="observed") {point["direct_status"]=status;return;}
    point["direct_status"]="unobserved";
    const auto total=count(m,"direct_count");
    if (total.is_null() || total>16) return;
    Json edges=Json::object();
    std::set<uint32_t> unique;
    for (bool combat:{true,false}) {
        const char* field=combat?"direct_combat":"direct_other";
        if (!m.contains(field) || !m.at(field).is_array() || m.at(field).size()+unique.size()>16) return;
        auto& group=edges[field]=Json::array();
        for (const auto& row:m.at(field)) {
            const auto id=count(row,"index"), type=count(row,"type");
            const auto why=label(row,"reason",{"available","wrong_map","bad_incoming","not_adjacent",
                "closed_node","unbound_button","wrong_clip","inactive","unsupported_trigger","disabled",
                "blocked","cooldown"});
            if (id.is_null() || id>=nodes.size() || id==m["at"] || !unique.insert(id.get<uint32_t>()).second ||
                type.is_null() || (type>=5 && type<=8)!=combat || nodes.at(id.get<uint32_t>()).at("type")!=type ||
                why=="unknown" || !row.contains("ready") || !row["ready"].is_boolean() ||
                flag(row,"ready")!=(why=="available")) return;
            group.push_back({{"index",id},{"type",type},{"ready",flag(row,"ready")},{"reason",why}});
        }
    }
    if (unique.size()!=total) return;
    point.update(edges);
    point["direct_count"]=total;
    point["direct_status"]=status;
}
bool available(const Json& point,const Call& q) {
    if (point.at("direct_status")=="observed") for (const auto& e:point.at("direct_combat"))
        if (e.at("index")==q.cat && e.at("type")==q.act && flag(e,"ready")) return true;
    return false;
}
bool map_host(const Json& s) {
    if (s.at("role")!="host" || !s.contains("pair")) return false;
    const auto& p=s.at("pair");
    return flag(p,"ready") && flag(p,"matched") && flag(p,"hosting") && !flag(p,"frozen");
}
Json job(const Json& c,const char* field) {
    const auto it=c.find(field);
    if (it!=c.end() && it->is_string()) {
        const auto& value=it->get_ref<const std::string&>();
        if (value.empty() || value=="Colorless" || mgmp::lab::job_id(value)) return value;
    }
    return "unknown";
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
#ifdef MGMP_LOCAL_HOME_PROBE
        p["pair"]["local_levels"]=flag(s.at("pair"),"local_levels");
#endif
    }
    const auto& b=s.at("battle");
    if (p["scene"]=="LevelUp" && flag(p,"controllable") && !flag(p,"switching")) {
        auto previous=battle::previous(b);
        if (!previous.is_null()) p["previous"]=std::move(previous);
    }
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
Json label_bytes(const Group& key,const void* bytes,ULONG size) {
    if (!key[0] || !key[1]) return nullptr;
    BYTE digest[32]{};
    auto secret=reinterpret_cast<PUCHAR>(const_cast<uint64_t*>(key.data()));
    if (BCryptHash(BCRYPT_HMAC_SHA256_ALG_HANDLE,secret,sizeof key,static_cast<PUCHAR>(const_cast<void*>(bytes)),
                   size,digest,sizeof digest)!=0) return nullptr;
    std::string v;
    constexpr char digits[]="0123456789abcdef";
    for (int i=0;i<16;++i) {v+=digits[digest[i]>>4];v+=digits[digest[i]&15];}
    return v;
}
#ifdef MGMP_LOCAL_HOME_PROBE
bool recovered(const Json& s) {
    return s.contains("resume") && flag(s.at("resume"),"from_battle") && s.at("start_callbacks")==0 &&
           flag(s.at("pair"),"matched") && s.contains("launch_hash") && s.at("launch_hash")!="0";
}
Json recovery_label(const Json& s,const Json& m,const Group& group) {
    auto raw=Json::array({"resume-v1",s.at("run"),s.at("launch_hash"),s.at("resume").at("keys"),
                          m.at("fingerprint"),m.at("count")}).dump();
    return label_bytes(group,raw.data(),ULONG(raw.size()));
}
#endif
Json tag(const Json& row,const Group& key) {
    if (!row.contains("identity") || !row["identity"].is_number_unsigned() || row["identity"]==0)
        return nullptr;
    auto id=row["identity"].get<uint64_t>();
    return label_bytes(key,&id,sizeof id);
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
// Strip native resource strings and subject identities. Bind the ordered list
// to this invitation, its battle and the verified member of the launch party.
Json level_offer(const Json& v,const Json& members,const Group& group,const Json& battle_id,bool receipt) {
    const auto request=count(v,"request"),who=owner(v),subject=tag(v,group);
    if (request.is_null() || request==0 || (who!="host" && who!="guest") ||
        subject.is_null() || !flag(members,"four") || !v.contains("options")) return nullptr;
    unsigned matches=0;
    for (const auto& m:members.at("members"))
        if (m.at("owner")==who && m.at("tag")==subject && m.at("source")=="verified_launch") ++matches;
    const auto& options=v.at("options");
    if (matches!=1 || !options.is_array() || options.empty() || options.size()>mgmp::lab::max_level_options) return nullptr;
    auto material=Json::array({"level-v1",battle_id,who,subject});
    auto choices=Json::array();
    for (const auto& opt:options) {
        const auto type=count(opt,"type");
        if (type.is_null() || type>255 || !opt.contains("name") || !opt["name"].is_string() ||
            opt["name"].get_ref<const std::string&>().size()>=48) return nullptr;
        auto key=Json::array({type,opt["name"]});
        if (std::find(material.begin(),material.end(),key)!=material.end()) return nullptr;
        material.push_back(std::move(key));
        if (!receipt) {
            auto why=label(opt,"reason",{"available","unbound_button","unsupported_trigger","disabled",
                                          "blocked","cooldown"});
            if (why=="unknown" || !opt.contains("ready") || opt["ready"]!=(why=="available")) return nullptr;
            choices.push_back({{"type",type},{"ready",why=="available"},{"reason",why}});
        }
    }
    const auto text=material.dump();
    const auto key=label_bytes(group,text.data(),ULONG(text.size()));
    if (key.is_null()) return nullptr;
    Json result={{"request",request},{"owner",who},{"subject",subject},{"offer_tag",key}};
    if (receipt) {
        const auto n=count(v,"sequence"),i=count(v,"index");
        if (n.is_null() || n==0 || i.is_null() || i>=options.size()) return nullptr;
        result["sequence"]=n;
        result["index"]=i;
    } else result["choices"]=std::move(choices);
    return result;
}

Json level_status(const Json& s,const Json& data,const Group& group) {
    if (!s.contains("level") || (s.at("scene")!="LevelUp" && s.at("scene")!="Map") ||
        !flag(s,"scene_controllable") || flag(s,"switching") || !flag(s,"connected") ||
        s.at("stage")!="adventure" || !data.contains("party")) return nullptr;
    const auto previous=battle::previous(s.at("battle"));
    if (previous.is_null()) return nullptr;
    const auto& id=previous.at("battle_id");
    const auto& v=s.at("level");
    const auto members=party(data.at("party"),group);
    auto why=label(v,"reason",{"outside_level","waiting_for_update","inactive","missing_battle","wrong_layer",
        "already_chosen","unknown_owner","wrong_owner","unknown_subject","missing_options","invalid_option",
        "ambiguous_option","choice_unavailable","missing_buttons","invalid_handler","wrong_binding",
        "duplicate_button","missing_binding","level_limit","invalid_level","unknown_selection",
        "stale_update","observed"});
    Json result={{"observed",false},{"reason",why},{"battle_id",id},{"last",nullptr}};
    if (v.contains("last")) {
        auto last=level_offer(v.at("last"),members,group,id,true);
        if (last.is_null()) return nullptr;
        result["last"]=std::move(last);
    }
    if (flag(v,"observed")) {
        auto frame=count(v,"frame");
        if (s.at("scene")!="LevelUp" || frame.is_null() || frame==0 || why!="observed" ||
            !v.contains("offer")) return nullptr;
        auto offer=level_offer(v.at("offer"),members,group,id,false);
        if (offer.is_null()) return nullptr;
        result["observed"]=true;
        result["offer"]=std::move(offer);
        result["frame"]=frame;
    }
    return result;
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
    if (has_cat(q.kind) && !number("cat",q.cat)) return false;
    const bool confirm=q.kind==Kind::ConfirmTarget,skill=q.kind==Kind::SelectSkill || confirm;
    const bool battle=skill || q.kind==Kind::EndTurn;
    if (battle && (!number("actor",q.cat) || !number("turn",q.round) ||
                   !number("request",q.act) || !number("applied",q.level))) return false;
    if (skill) {
        uint32_t index=0;
        if (!number("index",index) || !r["skill"].is_string()) return false;
        q.cat=mgmp::lab::selection(q.cat,r["skill"].get_ref<const std::string&>(),index);
        if (confirm) q.cat=read_point(r,q.cat);
    }
    const bool upgrade=q.kind==Kind::LevelSelect;
    if (upgrade && (!number("index",q.cat) || !number("sequence",q.round) ||
                    !number("request",q.act) || !number("frame",q.level))) return false;
    const bool select=q.kind==Kind::MapSelect;
    if (select && (!number("node",q.cat) || !number("at",q.round) ||
                   !number("type",q.act) || !number("frame",q.level))) return false;
    const bool page=q.kind==Kind::BattleActors && r.contains("page");
    if (page && !number("page",q.act)) return false;
    if (q.kind==Kind::ClassSelect) {
        if (!r.contains("job") || !r["job"].is_string()) return false;
        q.act=mgmp::lab::job_id(r["job"].get_ref<const std::string&>());
    }
    if (lifecycle(q.kind) && (!number("generation",q.round) || !number("serial",q.act))) return false;
    if (route(q.kind)) {
        if (!number("round",q.round) || !r.contains("act") || !r.contains("preference")) return false;
        for (q.act=1;q.act<=3 && r["act"]!=mgmp::inspect::acts[q.act];++q.act) {}
        while (q.level<4 && r["preference"]!=mgmp::inspect::levels[q.level]) ++q.level;
    }
    if (r.size()!=2u+r.contains("timeout_ms")+has_cat(q.kind)+(q.kind==Kind::ClassSelect)+
        3u*route(q.kind)+2u*lifecycle(q.kind)+page+4u*battle+2u*skill+3u*confirm+4u*(select+upgrade) || !q.valid()) return false;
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
#ifdef MGMP_LOCAL_HOME_PROBE
    if (s.at("run")!=local_run_ || s.at("role")!=(guest_?"guest":"host") ||
        !flag(s,"connected") || !flag(s.at("pair"),"matched"))
        throw std::runtime_error("local pair changed");
#endif
    history_.add(s);
    latest_=status(s);
    if (s.contains("level")) {
        auto v=level_status(s,frame.at("data"),group_);
        if (!v.is_null()) latest_["level"]=std::move(v);
    }
    if (s.at("scene")!="Map" || !map_host(s)) observed_map_=nullptr;
    if (s.at("scene")!="LevelUp" || !latest_.contains("level")) level_poll_=nullptr;
    bool automatic=false;
#ifdef MGMP_LOCAL_HOME_PROBE
    automatic=recovered(s) && !map_.tick;
#endif
    if ((map_.tick || automatic) && (s.at("scene")=="Battle" || s.at("scene")=="LevelUp") && s.contains("map") &&
        s["map"].contains("last_entry_request") && s.at("tick_ms").is_number_unsigned()) {
        const auto& e=s["map"].at("last_entry_request");
        const auto id=count(e,"index"),type=count(e,"type"),size=count(e,"count"),hash=digest(e,"fingerprint");
        if (e.contains("sample_ms") && e["sample_ms"].is_number_unsigned() &&
            e.contains("entry_sequence") && e.at("entry_sequence").is_number_unsigned() &&
            (automatic ? e["entry_sequence"]==1 && e["sample_ms"]>0 && e["sample_ms"]<=s["tick_ms"]
                       : map_.follows(e["sample_ms"],e["entry_sequence"],s["tick_ms"])) &&
            !id.is_null() && !size.is_null() && id<size && size<=512 &&
            !type.is_null() && type>=5 && type<=8 && !hash.is_null() && hash!="0000000000000000")
            latest_["entry"]={{"index",id},{"type",type},{"count",size},{"fingerprint",hash}};
    }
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
    if (trace_) {
        auto& t=d["trace"]=trace_->json();
        const auto& window=trace_->window();
        auto& combat=t["combat"]=window.json();
        if (window.action_words() && !trace_->failed() && t["source"]=="open" && t["backlog"]==false &&
            t["partial"]==false && t["oversized"]==0) {
            const auto& data=window.material();
            if (window.complete() || (latest_.contains("previous") && latest_.at("scene")=="LevelUp" &&
                latest_.at("previous").at("battle_id")==combat.at("battle_id")))
                combat["action_receipt"]=label_bytes(group_,data.data(),ULONG(window.action_words()*sizeof(uint64_t)));
            if (window.complete())
                combat["receipt"]=label_bytes(group_,data.data(),ULONG(data.size()*sizeof(uint64_t)));
        }
    }
    d["latest"]=latest_;
    d["last_action"]=last_action_;
    d["frozen"]=frozen_;
    return d;
}
Json Station::roster(const Json& s,const Json& d) {
#ifdef MGMP_LOCAL_HOME_PROBE
    if (s.at("home_source")!="session_home" || !flag(s,"lab_mirror_live") ||
        !flag(s,"connected") || s.at("stage")!="home") return nullptr;
#else
    if (s.at("home_source")!="last_lab_save" || flag(s,"connected")) return nullptr;
#endif
    if (!d.contains("cats") || !d["cats"].is_array() || d["cats"].size()>128 ||
        flag(s,"cats_truncated") || !s.contains("local") || !s["local"].contains("ids") ||
        !s["local"]["ids"].is_array() || s.at("scene")!="House" || flag(s,"switching"))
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

// Only a pair of known local residents can acquire handles on the prep
// screen. Slot keys may collide across computers, so check owner AND identity.
Json Station::prep(const Json& s,const Json& d) const {
    const auto& p=s.at("prep");
    if (!flag(s,"connected") || flag(s,"switching") || !flag(s,"scene_controllable") ||
        s.at("stage")!="prep" || s.at("route").at("phase")!="agreed" ||
        !flag(p,"observed") || !flag(p,"focus_matches") || !d.contains("prep") ||
        p.at("page")!=s.at("scene") || p.at("count")!=2 || p.at("ids").size()!=2 ||
        s.at("local").at("ids").size()!=2 || d.at("party").size()!=4) return nullptr;
    const bool classes=s.at("scene")=="ClassChooser";
    if (!classes && s.at("scene")!="StorageItems") return nullptr;
    auto handle=[&](const Json& id) -> unsigned {
        if (!id.is_number_unsigned()) return 0;
        for (size_t i=0;i<cats_.size();++i) if (id==cats_[i].key) return unsigned(i+1);
        return 0;
    };
    std::set<unsigned> handles;
    for (const auto& id:p["ids"]) {
        const auto h=handle(id);
        if (!h || !handles.insert(h).second) return nullptr;
        unsigned boxed=0,resident=0;
        for (const auto& actual:s["local"]["ids"]) if (id==actual) ++boxed;
        for (const auto& c:d["party"]) if (c.at("owner")==s.at("role") &&
            c.at("id")==id && c.contains("identity") && c.at("identity")==cats_[h-1].identity) ++resident;
        if (boxed!=1 || resident!=1) return nullptr;
    }
    const auto focus=handle(p.at("cat"));
    if (!handles.count(focus)) return nullptr;
    const auto& entries=d.at("prep").at("entries");
    const auto& buttons=d.at("prep").at("buttons");
    if (!entries.is_array() || !buttons.is_array() || entries.size()>(classes?32u:512u)) return nullptr;
    Json result={{"observed",true},{"handles",handles},{"focus",focus},{"jobs",Json::array()},
                 {"items",classes?0u:entries.size()}};
    std::set<unsigned> assigned;
    if (classes) for (size_t i=0;i<entries.size();++i) {
        const auto& entry=entries.at(i);
        auto choice=job(entry,"job");
        Json target=nullptr;
        if (!entry.at("assigned_to").is_null()) {
            auto h=handle(entry.at("assigned_to"));
            if (!handles.count(h) || !assigned.insert(h).second) return nullptr;
            target=h;
        }
        unsigned found=0;
        bool ready=false;
        for (const auto& b:buttons) if (b.at("kind")=="class_tag" && b.at("entry")==i) {
            ++found;
            ready=flag(b,"ready") && b.at("trigger")=="press" && b.at("on_press")==false;
        }
        const bool known=mgmp::lab::job_id(choice.get_ref<const std::string&>())!=0;
        result["jobs"].push_back({{"job",choice},{"assigned_to",target},
            {"selectable",known && target.is_null() && found==1 && ready}});
    }
    return result;
}

// Same joint-map requirements as live_check.py. Keep the game clock,
// original run, launch hash and persistent identities on this machine.
Json Station::shared_map(const Json& s,const Json& d) {
    const auto& m=s.at("map");
    bool recovery=false;
#ifdef MGMP_LOCAL_HOME_PROBE
    recovery=recovered(s);
#endif
    if (s.at("scene")!="Map" || s.at("stage")!="adventure" || !flag(s,"connected") ||
        !flag(s,"scene_controllable") || flag(s,"switching") || !flag(m,"observed") ||
        !flag(m,"marker_read") || !m.at("selected").is_null() || !m.at("next").is_null() ||
        !m.at("at").is_number_unsigned() || !m.at("count").is_number_unsigned() ||
        m["count"]==0 || m["count"]>512 || m["at"]>=m["count"] ||
        !m.at("sample_ms").is_number_unsigned() || !s.at("tick_ms").is_number_unsigned() ||
        !m.contains("entry_sequence") || !m.at("entry_sequence").is_number_unsigned() ||
        !d.contains("nodes") || !d.at("nodes").is_array() || d["nodes"].size()!=m.at("count") ||
        (!recovery && (!s.contains("actual") || !s.contains("peer_chapter") || s["actual"]!=s["peer_chapter"] ||
        !s.contains("last_start") || s.at("start_callbacks")!=1 || !s["last_start"].contains("after_ms") ||
        s["last_start"].at("sequence")!=1))) return nullptr;
    const auto sample=m["sample_ms"].get<uint64_t>(), now=s["tick_ms"].get<uint64_t>();
    auto hash=digest(m,"fingerprint");
    auto sequence=m["entry_sequence"].get<uint64_t>();
    if (!sample || sample>now || now-sample>=250 || sample<map_.tick || sequence<map_.sequence ||
        hash.is_null() ||
        hash=="0000000000000000") return nullptr;
    auto r=vote(s.at("route"));
    auto a=r["act"].get<std::string>();
    if (!recovery && (r["phase"]!="agreed" || a.empty() || a=="unknown" || r["round"].is_null() ||
        r["preference"]=="unknown" || r["preference"]=="" ||
        !(s["actual"]==a || s["actual"]==a+".gon" || s["actual"]=="data/maps/"+a ||
          s["actual"]=="data/maps/"+a+".gon"))) return nullptr;
    Json material=Json::array({"map-v1",recovery?Json(nullptr):s.at("actual"),r["round"],a,r["preference"],hash,m["at"]});
    for (auto field:{"run","launch_hash"}) {
        if (!s.contains(field) || !s[field].is_string()) return nullptr;
        const auto& raw=s[field].get_ref<const std::string&>();
        if (raw.empty() || raw.size()>20 || raw[0]=='0') return nullptr;
        uint64_t value=0;
        auto n=std::from_chars(raw.data(),raw.data()+raw.size(),value);
        if (n.ec!=std::errc{} || n.ptr!=raw.data()+raw.size() || !value) return nullptr;
        material.push_back(raw);
    }
    auto group=party(d.at("party"),group_);
    if (group.is_null() || !flag(group,"four")) return nullptr;
    for (const auto& c:group["members"])
        if (c.at("source")!="verified_launch" || c.at("tag").is_null()) return nullptr;
    for (size_t i=0;i<d.at("nodes").size();++i) {
        const auto& node=d.at("nodes").at(i);
        const auto type=lab_digest::count(node,"type");
        if (lab_digest::count(node,"index")!=i || type.is_null() ||
            node.at("combat")!=(type>=5 && type<=8)) return nullptr;
        material.push_back(type);
    }
    auto encoded=material.dump();
    const auto receipt=label_bytes(group_,encoded.data(),ULONG(encoded.size()));
    // The current marker changes across a battle. Bind the run, launch and
    // ordered map to the invitation separately so a new run cannot stand in
    // for the original one, even if both peers agree on its current marker.
    material[0]="journey-v1";
    material[6]=nullptr;
    encoded=material.dump();
    const auto journey=label_bytes(group_,encoded.data(),ULONG(encoded.size()));
    if (receipt.is_null() || journey.is_null()) return nullptr;
    if (sample!=map_.tick || sequence!=map_.sequence) {map_={sample,sequence};++map_sequence_;}
    Json point={{"observed",true},{"frame",map_sequence_},{"receipt",receipt},{"journey",journey},{"party",group},
            {"act",a},{"round",r["round"]},{"preference",r["preference"]},
            {"count",m["count"]},{"at",m["at"]},{"fingerprint",hash}};
#ifdef MGMP_LOCAL_HOME_PROBE
    if (recovery) {
        point["journey"]=recovery_label(s,m,group_);
        point["checkpoint"]=s.at("resume").at("generation");
    }
#endif
    if (s.contains("battle")) {
        auto previous=battle::previous(s["battle"]);
        if (!previous.is_null()) point["previous"]=std::move(previous);
    }
    exits(point,m,d["nodes"]);
    return point;
}

Json Station::execute(const Call& q,uint64_t deadline) {
    collect();
    auto result=Json{{"id",q.id},{"ok",true},{"result","success"},{"reason","observed"},
                     {"dispatched",false},{"replayed",false}};
    if (q.kind==Kind::StationStatus || lifecycle(q.kind)) {
        auto now=GetTickCount64();
        if (!cycle_ || !cycle_->active(now) || !cycle_->peer)
            return failure(q.id,"continuous_mode_required");
        if (deadline && now>=deadline) return failure(q.id,"deadline","timeout");
        auto& c=*cycle_;
        if (lifecycle(q.kind)) {
            if (const char* reason=c.accept(q,now)) return failure(q.id,reason);
            stop(); // A cycle can never unfreeze the current deployment.
            result["reason"]=c.committed?"cycle_accepted":"cycle_prepared";
        }
        result["station"]={{"generation",c.generation},{"serial",c.serial},{"kit_commit",c.kit_commit},
            {"remaining_ms",Cycle::max_age-(now-c.started)},{"previous_clean",c.previous_clean},
            {"prepared",bool(c.prepared)},{"committed",bool(c.committed)},{"target",c.target}};
        result["station"]["transport"]={{"hello_restarts",c.transport.hello_restarts},
            {"frame",c.transport.frame},{"result",c.transport.result},
            {"state",c.transport.state},{"reason",c.transport.reason}};
        return result;
    }
    if (frozen_ && !read(q.kind)) return failure(q.id,"writes_frozen");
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
        if (q.kind==Kind::Status) {
            level_poll_=nullptr;
            if (!frozen_ && latest_.contains("level") && flag(latest_.at("level"),"observed") &&
                latest_.contains("previous") && latest_.contains("pair") && flag(latest_.at("pair"),"matched"))
                level_poll_=latest_;
        }
        if (q.kind==Kind::Battle) battle_poll_=skill_poll_=nullptr;
        if (q.kind==Kind::Battle || q.kind==Kind::BattleActors || q.kind==Kind::BattleActions) {
            const auto& b=s.at("battle");
            if (!flag(b,"observed")) return failure(q.id,"no_battle_boundary");
            bool complete=flag(b,"membership_read");
            auto rows=battle::rows(d,complete);
            if (rows.is_null()) return failure(q.id,"roster_unavailable");
            auto raw=battle::material(rows);
            auto& detail=result["state"]["battle"];
            detail={{"count",rows.size()},{"roster_read",complete},{"control_checked",flag(b,"control_checked")},
                    {"roster_tag",complete?label_bytes(group_,raw.data(),ULONG(raw.size())):Json(nullptr)},
                    {"native_applies",count(b,"native_applies")},{"last_apply",battle::applied(b)},
                    {"last_player",battle::player(b)},{"player_base",count(b,"player_base")},
                    {"agreements",count(b,"agreements")},{"desyncs",count(b,"desyncs")},
                    {"input",battle::input(b)}};
            // Do not count repeated CLI reads of the same native poll as
            // separate observations. The monotonic time stays local.
            auto& input=detail["input"];
            if (!input.is_null()) {
                const auto& p=b.at("input");
                if (!s.contains("tick_ms") || !s.at("tick_ms").is_number_unsigned() ||
                    !p.contains("poll_ms") || !p.at("poll_ms").is_number_unsigned()) input=nullptr;
                else {
                    const auto now=s.at("tick_ms").get<uint64_t>(), tick=p.at("poll_ms").get<uint64_t>();
                    if (!tick || tick>now || now-tick>750 || tick<poll_tick_) input=nullptr;
                    else {
                        if (tick!=poll_tick_) {poll_tick_=tick;++poll_sequence_;}
                        input["frame"]=poll_sequence_;
                    }
                }
            }
            if (q.kind==Kind::Battle && !frozen_ && complete && !input.is_null()) {
                battle_poll_=battle::authorization(s);
                skill_poll_=battle::authorization(s,true);
                skill_tick_=poll_tick_;
            }
            if (q.kind==Kind::BattleActions && input.is_null())
                return failure(q.id,"no_fresh_input");
            if (q.kind==Kind::BattleActors) {
                const size_t offset=q.act*24;
                if (offset>=rows.size()) return failure(q.id,"unknown_actor_page");
                auto& page=result["actors"]=Json::array();
                for (size_t i=offset;i<offset+24 && i<rows.size();++i) page.push_back(rows[i]);
#ifdef MGMP_LOCAL_HOME_PROBE
                if (!input.is_null() && !battle::occupants(page,b.at("input"),rows.size(),offset))
                    return failure(q.id,"invalid_occupants");
#endif
                detail["page"]=q.act;
                detail["more"]=offset+page.size()<rows.size();
            }
        }
        if (q.kind==Kind::Cats) {
            auto cats=roster(s,d);
            if (cats.is_null()) return failure(q.id,"roster_unavailable");
            result["cats"]=std::move(cats);
        }
        if (q.kind==Kind::Party) {
            result["party"]=party(d.at("party"),group_);
#ifdef MGMP_LOCAL_HOME_PROBE
            if (recovered(s) && latest_.contains("entry"))
                result["journey"]=recovery_label(s,latest_.at("entry"),group_);
#endif
        }
        if (q.kind==Kind::Map) {
            observed_map_=nullptr;
            const auto checkpoint=shared_map(s,d);
            if (!frozen_ && map_host(s)) observed_map_=checkpoint;
            result["map"]=checkpoint.is_null()?Json{{"observed",false}}:checkpoint;
        }
        if (q.kind==Kind::Prep) {
            auto current=prep(s,d);
            result["prep"]=current.is_null()?Json{{"observed",false}}:std::move(current);
        }
        if (q.kind==Kind::Route) {
            result["route"]=vote(s.at("route"));
            if (s.contains("run") && s["run"].is_string()) run_=s.at("run").get<std::string>();
        }
        return result;
    }
    if (frozen_) return failure(q.id,"writes_frozen");
    Json expected_origin=nullptr;
    Json local={{"id",q.id},{"command",name(q.kind)}};
    if (q.kind==Kind::LevelSelect) {
        auto observed=std::move(level_poll_);
        level_poll_=nullptr;
        if (observed.is_null() || !latest_.contains("level") || !latest_.contains("previous") ||
            !latest_.contains("pair") || !flag(latest_.at("pair"),"matched") ||
            observed.at("previous")!=latest_.at("previous") || observed.at("role")!=latest_.at("role"))
            return failure(q.id,"stale_level_choice");
        const auto& prior=observed.at("level");
        const auto& v=latest_.at("level");
        if (!flag(v,"observed") || prior.at("frame")!=q.level || v.at("frame")<=q.level ||
            prior.at("offer")!=v.at("offer") || prior.at("last")!=v.at("last") ||
            prior.at("battle_id")!=v.at("battle_id") || v.at("offer").at("request")!=q.act ||
            (v.at("last").is_null()?q.round!=0:v.at("last").at("sequence")!=q.round))
            return failure(q.id,"stale_level_choice");
        const auto& offer=v.at("offer");
        if (offer.at("owner")!=latest_.at("role")) return failure(q.id,"wrong_level_owner");
        if (q.cat>=offer.at("choices").size() || !flag(offer.at("choices").at(q.cat),"ready"))
            return failure(q.id,"level_choice_unavailable");
        local.update({{"battle_id",v.at("battle_id")},{"index",q.cat},{"sequence",q.round},
                      {"request",q.act},{"frame",q.level}});
    }
    if (q.kind==Kind::MapSelect) {
        auto observed=std::move(observed_map_);
        observed_map_=nullptr;
        if (!map_host(s)) return failure(q.id,"wrong_role");
        if (observed.is_null() || observed.at("frame")!=q.level || observed.at("at")!=q.round)
            return failure(q.id,"stale_map_choice");
        const auto sequence=map_.sequence;
        const auto current=shared_map(s,d);
        if (current.is_null() || current.at("frame")<q.level || sequence!=map_.sequence)
            return failure(q.id,"stale_map_choice");
        for (auto k:{"receipt","fingerprint","at","count","party","act","round","preference"})
            if (current.at(k)!=observed.at(k)) return failure(q.id,"stale_map_choice");
        if (!available(observed,q) || !available(current,q)) return failure(q.id,"map_choice_unavailable");
        local.update({{"fingerprint",current.at("fingerprint")},{"node",q.cat},{"at",q.round},{"type",q.act}});
    }
    if (q.kind==Kind::EndTurn || q.kind==Kind::SelectSkill || q.kind==Kind::ConfirmTarget) {
        const bool confirm=q.kind==Kind::ConfirmTarget,select=q.kind!=Kind::EndTurn;
        auto observed=select?std::move(skill_poll_):std::move(battle_poll_);
        // A write attempt consumes both grants, including on refusal.
        battle_poll_=skill_poll_=nullptr;
        if (observed.is_null() || observed!=battle::authorization(s,select) ||
            observed.at("actor")!=mgmp::lab::actor_of(q.cat) || observed.at("turn")!=q.round ||
            observed.at("request")!=q.act || observed.at("applied")!=q.level)
            return failure(q.id,"stale_battle_input");
        if (select) {
            if (s.at("battle").at("input").at("poll_ms")<=skill_tick_)
                return failure(q.id,"stale_battle_input");
            const auto slot=mgmp::lab::skill_of(mgmp::lab::selected(q.cat));
            Json desired={{"kind",mgmp::lab::skill_names[slot.kind]},{"index",slot.index}};
            bool found=false;
            for (const auto& item:observed.at("buttons"))
                if (item.at("skill")==desired && flag(item,"ready")) found=true;
            if (!found || (observed.at("selected")==desired)!=confirm) return failure(q.id,"skill_unavailable");
            if (confirm) {
                const auto goal=mgmp::lab::goal_of(q.cat);
                const auto& t=observed.at("legal_targets");
                if (t.is_null() || t.at("skill")!=desired || t.at("mode")!=goal.mode)
                    return failure(q.id,"target_unavailable");
                bool listed=false;
                for (const auto& v:t.at("values"))
                    if (v.at(0)==goal.x && v.at(1)==goal.y) listed=true;
                if (!listed) return failure(q.id,"target_unavailable");
                expected_origin=t.at("origin");
                local.update({{"mode",goal.mode},{"x",goal.x},{"y",goal.y}});
            }
            local["skill"]=desired.at("kind");
            local["index"]=slot.index;
        }
        for (auto field:{"battle_id","actor","turn","request","applied"}) local[field]=observed.at(field);
    }
    if (prep_op(q.kind)) {
        const auto current=prep(s,d);
        if (current.is_null()) return failure(q.id,"prep_unavailable");
        if (has_cat(q.kind)) {
            bool found=false;
            for (const auto& h:current.at("handles")) if (h==q.cat) found=true;
            if (!found) return failure(q.id,"not_local_cat");
        }
        if (q.kind==Kind::ClassSelect) local["job"]=mgmp::lab::jobs[q.act];
    }
    if (has_cat(q.kind)) {
        if (q.cat>cats_.size()) return failure(q.id,"unknown_cat_handle");
        if (box(q.kind) && roster(s,d).is_null()) return failure(q.id,"stale_roster");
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
    if (q.kind==Kind::ConfirmTarget && flag(answer,"ok")) {
        const auto target=battle::vector(answer,"target"),direction=battle::vector(answer,"direction");
        const auto goal=mgmp::lab::goal_of(q.cat);
        const auto point=Json::array({goal.x,goal.y});
        if (target.is_null() || direction.is_null() || (goal.mode?direction:target)!=point ||
            (goal.mode && target!=expected_origin) || !flag(answer,"dispatched") ||
            flag(answer,"confirmation_dispatched") ||
            result["reason"]!="ability_applied")
            return failure(q.id,"invalid_reply","failed");
        for (const auto& x:direction) if (x< -1 || x>1) return failure(q.id,"invalid_reply","failed");
        for (const auto& x:target) if (x<0 || x>=1024) return failure(q.id,"invalid_reply","failed");
        result["ability"]={{"kind","ability"},{"skill",{{"kind",local.at("skill")},{"index",local.at("index")}}},
                           {"target",target},{"direction",direction}};
    }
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
    if (!read(q.kind) && !lifecycle(q.kind) && receipt_["reason"]!="writes_frozen") {
        last_action_=receipt_;
        last_action_.erase("diagnostics");
    }
    return receipt_;
}
} // namespace lab_rpc
