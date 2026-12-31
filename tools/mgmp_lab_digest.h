#pragma once
// Allowlist for saved station diagnostics and paired test telemetry. A failed
// frame often has connected=false. Do not drop it or clear the previous point.
#include "json.hpp"
#include <cstdint>
#include <initializer_list>
#include <string>

namespace lab_digest {
using Json=nlohmann::json;
inline Json label(const Json& s,const char* field,std::initializer_list<const char*> choices) {
    const auto p=s.find(field);
    if (p!=s.end()) for (auto choice:choices) if (*p==choice) return choice;
    return "unknown";
}
inline Json digest(const Json& s,const char* field) {
    const auto p=s.find(field);
    if (p==s.end() || !p->is_string()) return nullptr;
    const auto& v=p->get_ref<const std::string&>();
    if (v.size()!=16 || v.find_first_not_of("0123456789abcdef")!=v.npos) return nullptr;
    return v;
}
inline Json count(const Json& s,const char* field) {
    const auto p=s.find(field);
    if (p==s.end() || !p->is_number_unsigned() || *p>UINT32_MAX) return nullptr;
    return *p;
}
inline bool flag(const Json& s,const char* field) {
    const auto p=s.find(field);
    return p!=s.end() && *p==true;
}
inline Json gear_fault(const Json& g) {
    Json r={{"cause",label(g,"cause",{"missing","spent","variant","fields","condition"})},
            {"fresh",flag(g,"fresh")}};
    if (r["cause"]=="unknown" || !g.contains("fresh") || !g["fresh"].is_boolean()) return nullptr;
    for (auto k:{"dest","slot","sources","remaining","diff","also","grants","used"}) {
        r[k]=count(g,k);
        if (r[k].is_null()) return nullptr;
    }
    if (r["dest"]>2 || r["slot"]>(r["dest"]==2?31:4) || r["sources"]>15 ||
        r["diff"]>255 || r["also"]>255 || r["grants"]>56 || r["used"]>r["grants"])
        return nullptr;
    if (g.contains("wear_from") || g.contains("wear_to") || g.contains("same_slot")) {
        const auto before=count(g,"wear_from"),after=count(g,"wear_to");
        const auto mask=r["sources"].get<uint32_t>();
        if (r["cause"]!="condition" || r["remaining"]!=1 || !mask || (mask&(mask-1)) ||
            (r["diff"]!=128 && r["diff"]!=160) || r["also"]!=0 ||
            before.is_null() || after.is_null() || before>255 || after>255 || before==after ||
            !g.contains("same_slot") || !g["same_slot"].is_boolean() ||
            (flag(g,"same_slot") && (r["dest"]==2 || mask!=(4u<<r["dest"].get<unsigned>()))))
            return nullptr;
        r["wear_from"]=before;
        r["wear_to"]=after;
        r["same_slot"]=flag(g,"same_slot");
    }
    return r;
}
inline Json point(const Json& s) {
    Json p={{"scene",label(s,"scene",{"MainMenu","SaveSelectionScreen","House","YesNoPrompt",
        "ActSelection","ClassChooser","StorageItems","Map","Battle","Inventory","LevelUp","WorldEvent",
        "Shop","NPCOffice","Cutscene","Tutorial","PauseMenu"})},
        {"stage",label(s,"stage",{"off","picking","locked","staging","house","home","prep","route",
        "loading","adventure","prepared","confirming","review","applied","aborted"})},
        {"connected",flag(s,"connected")},{"controllable",flag(s,"scene_controllable")},
        {"switching",flag(s,"switching")},{"starts",count(s,"start_callbacks")}};
    if (s.contains("gear_rejection")) p["gear_rejection"]=gear_fault(s.at("gear_rejection"));
    if (s.contains("map") && flag(s["map"],"observed")) {
        const auto& m=s["map"];
        p["map"]={{"fingerprint",digest(m,"fingerprint")},{"count",count(m,"count")},{"at",count(m,"at")}};
    }
    if (s.contains("battle")) {
        const auto& b=s["battle"];
        if (flag(b,"observed")) {
            p["turn"]=count(b,"turn");
            p["queue_depth"]=count(b,"queue_depth");
            for (auto k:{"battle_id","rng_hash","state_hash"}) p[k]=digest(b,k);
        }
        if (b.contains("actions")) {
            const auto& a=b["actions"];
            p["actions"]={{"sent",count(a,"sent")},{"applied",count(a,"applied")},
                          {"pending",count(a,"pending")},{"outstanding",flag(a,"outstanding")}};
        }
    }
    return p;
}

struct History {
    Json last_connected,last_boundary,first_fault;
    bool aborted=false,halted=false,mismatch=false;
    bool failed() const {return aborted || halted || mismatch;}
    void add(const Json& s) {
        const auto& b=s.at("battle");
        const auto desyncs=count(b,"desyncs");
        aborted|=s.contains("stage") && s["stage"]=="aborted";
        halted|=flag(b,"halted");
        mismatch|=flag(b,"diverged") || (!desyncs.is_null() && desyncs>0);
        if (failed()) {
            if (first_fault.is_null()) {
                first_fault=point(s);
                first_fault["reason"]=halted?"halt":mismatch?"mismatch":"aborted";
            }
        } else if (flag(s,"connected")) {
            last_connected=point(s);
            if (last_connected.contains("turn") && !last_connected["turn"].is_null() &&
                !last_connected["battle_id"].is_null()) last_boundary=last_connected;
        }
    }
    Json json() const {
        return {{"aborted",aborted},{"halted",halted},{"mismatch",mismatch},{"first_fault",first_fault},
                {"last_connected",last_connected},{"last_boundary",last_boundary}};
    }
};
} // namespace lab_digest
