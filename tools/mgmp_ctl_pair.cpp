// A dev-side client for an already activated, local host. It cannot activate
// a pairing, copy a ticket or accept packet addresses from the command line.
#include "mgmp_ctl.h"
#include "mgmp_pair_client.h"
#ifdef MGMP_LOCAL_HOME_PROBE
#include "mgmp_lab_trace.h"
#endif
#include <charconv>
#include <iostream>

namespace ctl {
namespace {
using namespace mgmp::pair;
using lab_rpc::failure;
constexpr auto help=
#ifdef MGMP_LOCAL_HOME_PROBE
    "mgmp_ctl --local-pair --pid N --json --side host|guest --batch (local encounter only)\n"
#endif
    "mgmp_ctl --pair --pid N --json [--status | --side host|guest [--batch]]\n"
    "Uses the local host game PID and this session's MGMP_LAB_KEY. One JSON request per line.\n";
Json message(Result result,uint64_t id) {
    switch (result) {
        case Result::Busy:return failure(id,"busy");
        case Result::Conflict:return failure(id,"stale_or_conflicting_id");
        case Result::Frozen:return failure(id,"writes_frozen");
        case Result::Offline:return failure(id,"not_paired");
        case Result::Stopped:return failure(id,"link_stopped","failed");
        case Result::TimedOut:return failure(id,"deadline","timeout");
        case Result::Invalid:return failure(id,"invalid_request");
        default:return failure(id,"invalid_reply","failed");
    }
}
Json fetch(const Reply& r,const Call& q,bool cached) {
    if (!r.size || !(r.call==q)) return failure(q.id,"invalid_reply","failed");
    // Only parsed objects can reach stdout. Never print a remote byte buffer or
    // a parser exception. An echoed id without a typed result is no receipt.
    auto j=Json::parse(r.text,r.text+r.size,[](int depth,Json::parse_event_t,Json&) {
        if (depth>10) throw std::runtime_error("nesting");
        return true;
    },false);
    if (!j.is_object() || j["id"]!=q.id || j["command"]!=lab_rpc::name(q.kind) ||
        !j["dispatched"].is_boolean() || !j["replayed"].is_boolean() || !j["ok"].is_boolean() ||
        !j["reason"].is_string() || j["ok"]!=(j["result"]=="success") ||
        lab_digest::label(j,"result",{"success","failed","timeout","refused"})=="unknown" ||
        ((mgmp::rpc::read(q.kind) || mgmp::rpc::lifecycle(q.kind)) && j["dispatched"]==true))
        return failure(q.id,"invalid_reply","failed");
    if (cached) j["replayed"]=true;
    j["frozen"]=bool(r.frozen) || lab_digest::flag(j,"frozen");
    return j;
}
Json run(uint32_t pid,Action action,const std::string& line) {
    Envelope e;
    e.action=action;
    e.issued=GetTickCount64();
    if (action!=Action::Status && !lab_rpc::parse(line,e.call)) return failure(0,"invalid_request");
    const auto until=e.issued+(action==Action::Status?3000:e.call.timeout_ms+500);
    bool first=true;
    do {
        Reply r;
        if (!lab_rpc::exchange(pid,e,r,until))
            return GetTickCount64()>=until?failure(e.call.id,"reply_timeout","timeout"):
                failure(e.call.id,"link_unavailable","failed");
        if (action==Action::Status && (r.result==Result::Available || r.result==Result::Waiting))
            return {{"ok",true},{"paired",r.result==Result::Available},{"frozen",bool(r.frozen)}};
        if (r.result==Result::Completed) return fetch(r,e.call,first);
        if (r.result!=Result::Pending) return message(r.result,e.call.id);
        first=false;
        Sleep(35);
    } while (GetTickCount64()<until);
    return failure(e.call.id,"reply_timeout","timeout");
}
}
int pair_cli(int argc,char** argv) {
    uint32_t pid=0;
    bool json=false,batch=false;
    Action action{};
    for (int i=2;i<argc;++i) {
        std::string a=argv[i];
        if (a=="--help") {std::cout<<help;return 0;}
        if (a=="--json") json=true;
        else if (a=="--batch") batch=true;
        else if (a=="--status" && action==Action{}) action=Action::Status;
        else if (a=="--pid" && !pid && i+1<argc) {
            const std::string value=argv[++i];
            const auto end=value.data()+value.size();
            const auto p=std::from_chars(value.data(),end,pid);
            if (p.ec!=std::errc{} || p.ptr!=end || !pid) return 2;
        } else if (a=="--side" && action==Action{} && i+1<argc) {
            std::string side=argv[++i];
            if (side=="host") action=Action::Local;
            else if (side=="guest") action=Action::Remote;
            else return 2;
        } else {std::cerr<<help;return 2;}
    }
    if (!pid || !json || action==Action{} || (batch && action==Action::Status)) {
        std::cerr<<help;
        return 2;
    }
#ifdef MGMP_LOCAL_HOME_PROBE
    if (std::string(argv[1])=="--local-pair") {
        // The local runner owns stdin and the two independent PID-bound keys.
        // Only the run and a fresh, shared anonymization salt cross stdin.
        lab_rpc::Group salt{};
        uint64_t run_id=0;
        if (!batch || !(std::cin>>run_id>>salt[0]>>salt[1]) || !run_id || !salt[0] || !salt[1]) return 2;
        lab_trace::Tail tail;
        tail.open(std::filesystem::current_path());
        lab_rpc::Station station(pid,salt,run_id,action==Action::Remote);
        station.follow(tail);
        for (std::string line;std::getline(std::cin,line);) {
            if (line.empty()) continue;
            lab_rpc::Call q;
            Json r=lab_rpc::parse(line,q)?station.invoke(q):failure(0,"invalid_request");
            r["mode"]="local_pair";
            r["side"]=action==Action::Local?"host":"guest";
            std::cout<<r.dump()<<'\n'<<std::flush;
        }
        return 0;
    }
#endif
    bool any=false,ok=true;
    for (std::string line;action==Action::Status || std::getline(std::cin,line);) {
        if (action!=Action::Status && line.empty()) continue;
        any=true;
        Json r;
        try { r=run(pid,action,line); }
        catch (...) {r=failure(0,"invalid_reply","failed");}
        r["mode"]="pair";
        if (action!=Action::Status) r["side"]=action==Action::Local?"host":"guest";
        std::cout<<r.dump()<<'\n'<<std::flush;
        if (r["ok"]!=true) {
            ok=false;
            if (batch) break;
        }
        if (action==Action::Status) break;
    }
    return !any?2:ok?0:1;
}
} // namespace ctl
