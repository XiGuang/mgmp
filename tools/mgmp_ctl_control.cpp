// Local command client. The observer remains an entirely separate protocol.
#include "mgmp_ctl.h"
#include "mgmp_control_wire.h"
#include "mgmp_lab_point.h"
#include "mgmp_inspect_json.h"
#include <charconv>
#include <iostream>
#include <cstring>
#include <set>

namespace ctl {
namespace {
using namespace mgmp::control;
constexpr const char* help=
    "mgmp_ctl --control --pid N --json [--batch]\n"
    "One JSON object per line: positive increasing id, command, optional timeout_ms (250..20000).\n"
    "game play | game load-lab | session host | session join | session disconnect\n"
    "box add | box remove   (requires a positive integer cat from the local lab home)\n"
    "adventure prepare (solo) | box ready (connected)\n"
    "prep focus (cat) | class select (cat, job) | class confirm | adventure launch\n"
    "map select (fingerprint, at, node, type)\n"
#ifdef MGMP_LOCAL_HOME_PROBE
    "settlement pick (review,picked,index) | settlement approve | settlement apply | settlement reopen (review,picked) [local resume only]\n"
    "session resume-battle [local only, present the reserved slot for UI confirmation]\n"
    "session suspend (run) [local encounter only, host proposes then guest accepts]\n"
    "event select (offer, sequence, node, count, index) [local WorldEvent owner only]\n"
    "event finish (offer, sequence, node, count, index) [local resolved event only]\n"
    "shop exit (fingerprint, sequence, node) [local host only]\n"
    "treasure open (fingerprint, sequence, node) [local chest only]\n"
#endif
    "level select (battle_id, index, sequence, request, frame)\n"
    "battle select (skill, index and the same input fields as end-turn)\n"
    "battle confirm (mode, x, y plus the same fields as battle select)\n"
    "battle end-turn (turn, actor, request and either battle_id + applied or ordinal + native_applies)\n"
    "route propose | route accept   (requires run, round, act and preference)\n"
    "Requires an explicitly enabled local control build and MGMP_LAB_KEY from this lab run.\n";

struct Pipe {
    HANDLE h=INVALID_HANDLE_VALUE;
    ~Pipe() {if (h!=INVALID_HANDLE_VALUE) CloseHandle(h);}
};

Json error(const char* why,const char* result="refused") {
    return {{"ok",false},{"result",result},{"reason",why}};
}
Op parse(const std::string& name) {
#ifdef MGMP_LOCAL_HOME_PROBE
    if (name=="settlement pick") return Op::Pick;
    if (name=="settlement approve") return Op::Approve;
    if (name=="settlement apply") return Op::Apply;
    if (name=="settlement reopen") return Op::Reopen;
    if (name=="session resume-battle") return Op::ResumeBattle;
    if (name=="session suspend") return Op::Suspend;
    if (name=="event select") return Op::EventSelect;
    if (name=="event finish") return Op::EventFinish;
    if (name=="shop exit") return Op::ShopExit;
    if (name=="treasure open") return Op::TreasureOpen;
#endif
    if (name=="level select") return Op::LevelSelect;
    if (name=="map select") return Op::MapSelect;
    if (name=="battle select") return Op::SelectSkill;
    if (name=="battle confirm") return Op::ConfirmTarget;
    if (name=="battle end-turn") return Op::EndTurn;
    if (name=="game play") return Op::Play;
    if (name=="game load-lab") return Op::LoadLab;
    if (name=="session steam-host") return Op::SteamHost;
    if (name=="session steam-join") return Op::SteamJoin;
    if (name=="session steam-approve") return Op::SteamApprove;
    if (name=="session host") return Op::Host;
    if (name=="session join") return Op::Join;
    if (name=="session disconnect") return Op::Disconnect;
    if (name=="box add") return Op::BoxAdd;
    if (name=="box remove") return Op::BoxRemove;
    if (name=="prep focus") return Op::PrepFocus;
    if (name=="class select") return Op::ClassSelect;
    if (name=="class confirm") return Op::ClassConfirm;
    if (name=="adventure launch") return Op::Launch;
    if (name=="adventure prepare") return Op::Prepare;
    if (name=="box ready") return Op::Ready;
    if (name=="route propose") return Op::Propose;
    if (name=="route accept") return Op::Accept;
    return {};
}

Json send(unsigned pid,uint64_t id,Op op,uint32_t wait,const Arguments& args,uint64_t deadline) {
    Request q;
    q.op=op;
    q.pid=pid;
    q.id=id;
    q.args=args;
    q.deadline=GetTickCount64()+wait;
    if (deadline && deadline<q.deadline) q.deadline=deadline;
    Pipe pipe;
    const auto name=endpoint(pid);
    for (;;) {
        pipe.h=CreateFileW(name.c_str(),GENERIC_READ|FILE_WRITE_DATA,0,nullptr,OPEN_EXISTING,
                           SECURITY_SQOS_PRESENT|SECURITY_ANONYMOUS,nullptr);
        if (pipe.h!=INVALID_HANDLE_VALUE) break;
        if (GetLastError()!=ERROR_PIPE_BUSY) return error("control_unavailable");
        if (GetTickCount64()>=q.deadline) return error("pipe_busy","timeout");
        Sleep(10);
    }
    ULONG owner=0;
    if (!GetNamedPipeServerProcessId(pipe.h,&owner) || owner!=pid) return error("pid_mismatch");
    char key[33]{};
    if (GetEnvironmentVariableA("MGMP_LAB_KEY",key,sizeof(key))!=32 ||
        strspn(key,"0123456789abcdef")!=32) return error("missing_lab_key");
    memcpy(q.key,key,32);
    SecureZeroMemory(key,sizeof(key));
    DWORD count=0;
    const BOOL sent=WriteFile(pipe.h,&q,sizeof(q),&count,nullptr);
    SecureZeroMemory(q.key,sizeof(q.key));
    if (!sent || count!=sizeof(q)) return error("write_failed","failed");
    // A transport timeout after the write is ambiguous. Retry only the same
    // identifier, never manufacture a second request to "make sure".
    for (;;) {
        DWORD bytes=0;
        if (!PeekNamedPipe(pipe.h,nullptr,0,nullptr,&bytes,nullptr)) return error("reply_lost","failed");
        if (bytes) {
            char buffer[max_reply]{};
            if (bytes>max_reply || !ReadFile(pipe.h,buffer,bytes,&count,nullptr) || count!=bytes)
                return error("invalid_reply","failed");
            auto r=Json::parse(buffer,buffer+bytes,nullptr,false);
            if (!r.is_object() || r["id"]!=id || !r["result"].is_string() || !r["ok"].is_boolean() ||
                !r["reason"].is_string() || !r["replayed"].is_boolean() || !r["dispatched"].is_boolean())
                return error("invalid_reply","failed");
            return r;
        }
        if (GetTickCount64()>q.deadline+500) return error("reply_timeout","timeout");
        Sleep(10);
    }
}
} // namespace

Json control_request(unsigned pid,const std::string& line,uint64_t deadline) {
    if (line.size()>512) return error("request_too_long");
    std::set<std::string> fields;
    bool invalid=false;
    auto r=Json::parse(line,[&](int depth,Json::parse_event_t e,Json& v) {
        if (depth>1 || e==Json::parse_event_t::array_start ||
            (e==Json::parse_event_t::key && !fields.insert(v.get<std::string>()).second)) invalid=true;
        return true;
    },false);
    if (invalid || !r.is_object() || !r["id"].is_number_unsigned() || r["id"]==0 || !r["command"].is_string())
        return error("invalid_request");
    auto op=parse(r["command"].get<std::string>());
    if (op==Op{}) return error("unknown_command");
    if (op==Op::EndTurn && r.contains("ordinal")) op=Op::SoloEndTurn;
    if (op==Op::SelectSkill && r.contains("ordinal")) op=Op::SoloSelectSkill;
    if (op==Op::ConfirmTarget && r.contains("ordinal")) op=Op::SoloConfirmTarget;
    for (const auto& item:r.items()) {
#ifdef MGMP_LOCAL_HOME_PROBE
        if (settlement_op(op) && (item.key()=="review" || item.key()=="picked" ||
            (op==Op::Pick && item.key()=="index"))) continue;
        if (op==Op::Suspend && item.key()=="run") continue;
        if (shop_op(op) && (item.key()=="fingerprint" || item.key()=="sequence" || item.key()=="node")) continue;
        if (!shop_op(op) && event_op(op) && (item.key()=="offer" || item.key()=="index" ||
            item.key()=="node" || item.key()=="sequence" || item.key()=="count")) continue;
#endif
        if (confirm_op(op) && (item.key()=="mode" || item.key()=="x" || item.key()=="y")) continue;
        if ((select_op(op) || confirm_op(op)) && (item.key()=="skill" || item.key()=="index")) continue;
        if (op==Op::LevelSelect && (item.key()=="battle_id" || item.key()=="index" ||
            item.key()=="sequence" || item.key()=="request" || item.key()=="frame")) continue;
        if (op==Op::MapSelect && (item.key()=="fingerprint" || item.key()=="at" || item.key()=="node" ||
                                 item.key()=="type")) continue;
        if (battle_op(op) && (item.key()=="turn" || item.key()=="actor" || item.key()=="request")) continue;
        if (battle_op(op) && !solo_battle_op(op) && (item.key()=="battle_id" || item.key()=="applied")) continue;
        if (solo_battle_op(op) && (item.key()=="ordinal" || item.key()=="native_applies")) continue;
        if (has_cat(op) && item.key()=="cat") continue;
        if (op==Op::ClassSelect && item.key()=="job") continue;
        if (route_op(op) && (item.key()=="run" || item.key()=="round" ||
                             item.key()=="act" || item.key()=="preference")) continue;
        if (item.key()!="id" && item.key()!="command" && item.key()!="timeout_ms")
            return error("unexpected_field");
    }
    Arguments args;
    auto parse_hex=[&](const char* key) {
        if (!r[key].is_string()) return false;
        const auto& v=r[key].get_ref<const std::string&>();
        return v.size()==16 && v.find_first_not_of("0123456789abcdef")==v.npos &&
            std::from_chars(v.data(),v.data()+16,args.run,16).ec==std::errc{};
    };
#ifdef MGMP_LOCAL_HOME_PROBE
    if (settlement_op(op)) {
        if (!parse_hex("review") || !r["picked"].is_number_unsigned() ||
            (op==Op::Pick && !r["index"].is_number_unsigned())) return error("invalid_review");
        args.round=r["picked"].get<uint64_t>();
        if (op==Op::Pick) args.cat=r["index"].get<uint64_t>();
        if (!allowed(op,args)) return error("invalid_review");
    }
    if (op==Op::Suspend && (!parse_hex("run") || !allowed(op,args))) return error("invalid_run");
    if (shop_op(op)) {
        if (!parse_hex("fingerprint") || !r["sequence"].is_number_unsigned() || r["sequence"]>=UINT32_MAX ||
            !r["node"].is_number_unsigned() || r["node"]>=512) return error("invalid_treasure_entry");
        args.round=r["sequence"].get<uint32_t>();
        args.act=r["node"].get<uint32_t>();
        if (!allowed(op,args)) return error("invalid_treasure_entry");
    } else if (event_op(op)) {
        if (!parse_hex("offer")) return error("invalid_event_choice");
        for (auto key:{"index","sequence","node","count"})
            if (!r[key].is_number_unsigned() || r[key]>=UINT32_MAX) return error("invalid_event_choice");
        args.cat=r["index"].get<uint32_t>();
        args.round=r["sequence"].get<uint32_t>();
        args.act=r["node"].get<uint32_t>();
        args.level=r["count"].get<uint32_t>();
        if (!allowed(op,args)) return error("invalid_event_choice");
    }
#endif
    if (op==Op::LevelSelect) {
        if (!parse_hex("battle_id")) return error("invalid_level_choice");
        for (auto key:{"index","sequence","request","frame"})
            if (!r[key].is_number_unsigned() || r[key]>=UINT32_MAX) return error("invalid_level_choice");
        args.cat=r["index"].get<uint32_t>();
        args.round=r["sequence"].get<uint32_t>();
        args.act=r["request"].get<uint32_t>();
        args.level=r["frame"].get<uint32_t>();
        if (!allowed(op,args)) return error("invalid_level_choice");
    }
    if (op==Op::MapSelect) {
        if (!parse_hex("fingerprint")) return error("invalid_map_choice");
        for (auto key:{"at","node","type"})
            if (!r[key].is_number_unsigned() || r[key]>=512) return error("invalid_map_choice");
        args.cat=r["node"].get<uint64_t>();
        args.round=r["at"].get<uint64_t>();
        args.act=r["type"].get<uint32_t>();
        if (!allowed(op,args)) return error("invalid_map_choice");
    }
    if (battle_op(op)) {
        const char* counter=solo_battle_op(op)?"native_applies":"applied";
        for (auto key:{"actor","turn","request",counter})
            if (!r[key].is_number_unsigned() || r[key].get<uint64_t>()>=UINT32_MAX)
                return error("invalid_battle_input");
        if (!solo_battle_op(op)) {
            if (!parse_hex("battle_id")) return error("invalid_battle_input");
        } else {
            if (!r["ordinal"].is_number_unsigned()) return error("invalid_battle_input");
            args.run=r["ordinal"].get<uint64_t>();
        }
        args.cat=r["actor"].get<uint32_t>();
        if (select_op(op) || confirm_op(op)) {
            if (!r["skill"].is_string() || !r["index"].is_number_unsigned() ||
                !(args.cat=mgmp::lab::selection(args.cat,r["skill"].get_ref<const std::string&>(),
                                               r["index"].get<uint64_t>()))) return error("invalid_skill");
        }
        if (confirm_op(op) && !(args.cat=lab_rpc::read_point(r,args.cat))) return error("invalid_target");
        args.round=r["turn"].get<uint32_t>();
        args.act=r["request"].get<uint32_t>();
        args.level=r[counter].get<uint32_t>();
        if (!allowed(op,args)) return error("invalid_battle_input");
    }
    if (op==Op::ClassSelect) {
        if (!r["job"].is_string() || !(args.act=mgmp::lab::job_id(r["job"].get_ref<const std::string&>())))
            return error("invalid_job");
    }
    if (has_cat(op)) {
        if (!r["cat"].is_number_unsigned()) return error("invalid_cat");
        args.cat=r["cat"].get<uint64_t>();
    }
    if (route_op(op)) {
        if (!r["run"].is_string() || !r["round"].is_number_unsigned() ||
            !r["act"].is_string() || !r["preference"].is_string()) return error("invalid_route");
        const auto run=r["run"].get<std::string>();
        const auto end=run.data()+run.size();
        const auto parsed=std::from_chars(run.data(),end,args.run);
        if (parsed.ec!=std::errc{} || parsed.ptr!=end || std::to_string(args.run)!=run)
            return error("invalid_run");
        args.round=r["round"].get<uint64_t>();
        for (args.act=1;args.act<=3 && r["act"]!=mgmp::inspect::acts[args.act];++args.act) {}
        while (args.level<4 && r["preference"]!=mgmp::inspect::levels[args.level]) ++args.level;
    }
    if (!allowed(op,args)) return error(route_op(op)?"invalid_route":"invalid_cat");
    uint32_t wait=10000;
    if (r.contains("timeout_ms")) {
        const auto& value=r.at("timeout_ms");
        if (!value.is_number_unsigned() || value<250 || value>max_wait_ms)
            return error("invalid_timeout");
        wait=value.get<uint32_t>();
    }
    const auto id=r["id"].get<uint64_t>();
    auto result=send(pid,id,op,wait,args,deadline);
    result["id"]=id;
    result["command"]=r.at("command");
    return result;
}

int control_cli(int argc,char** argv) {
    unsigned pid=0;
    bool json=false,batch=false;
    for (int i=2;i<argc;++i) {
        const std::string arg=argv[i];
        if (arg=="--help") {std::cout<<help;return 0;}
        if (arg=="--json") json=true;
        else if (arg=="--batch") batch=true;
        else if (arg=="--pid" && !pid && i+1<argc) {
            const std::string value=argv[++i];
            const auto end=value.data()+value.size();
            const auto p=std::from_chars(value.data(),end,pid);
            if (p.ec!=std::errc{} || p.ptr!=end || !pid) return 2;
        } else {std::cerr<<help;return 2;}
    }
    if (!pid || !json) {std::cerr<<help;return 2;}
    bool any=false,ok=true;
    for (std::string line;std::getline(std::cin,line);) {
        if (line.empty()) continue;
        any=true;
        Json r;
        try { r=control_request(pid,line); }
        catch (...) { r=error("client_error","failed"); }
        r["mode"]="control";
        std::cout<<r.dump()<<'\n'<<std::flush;
        if (r["ok"]!=true) {
            ok=false;
            if (batch) break;
        }
    }
    return !any?2:ok?0:1;
}
} // namespace ctl
