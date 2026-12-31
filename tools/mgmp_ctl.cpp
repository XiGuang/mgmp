// One console, two independent processes, a real loopback connection.
// Test-only binary: no injected DLL, desktop input or Steam client.
#include "mgmp_ctl.h"
#include <iostream>
#include <memory>
#include <charconv>
#include <io.h>

namespace ctl {
namespace {
constexpr const char* usage=R"(mgmp_ctl [--json] [--batch] [--demo]
Type one command per line. The first command starts a simulated pair.
  status                         show both peers
  reset [default|mixed|direct|all]  new temporary homes and connection
  host cats list                 eligible local cats
  guest cat inspect 1            details by local ID
  both box add 1 2               fill both adventure boxes
  host box clear                 clear one side
  both ready                     enter route selection
  host unready                   withdraw before both are ready
  host route propose desert hard
  guest route suggest alley normal
  host route withdraw
  guest route accept [round]     reject stale proposal if round supplied
  guest route cancel             abort departure
  both party inspect             four-cat roster and gear
  both launch [alley|desert|lab] simulate native chapter, default as agreed
  both sync check                verify peer agreement and original saves
  guest disconnect               drop the simulated guest
  quit
Use host, guest or both. Difficulties: normal hard crazy impossible.
--json accepts text or {"id":1,"command":"status"} and emits one JSON line.
--batch stops on first failure. --demo runs a complete route example.)";

struct Handle {
    HANDLE h=nullptr;
    ~Handle() { close(); }
    void close() { if (h) CloseHandle(h); h=nullptr; }
    Handle()=default;
    Handle(const Handle&)=delete;
    Handle& operator=(const Handle&)=delete;
};

struct Child {
    Handle input,output,process;
    Reader reader;
    ~Child() {
        // EOF also stops a child if this console is interrupted.
        input.close();
        if (process.h) WaitForSingleObject(process.h,3000);
    }
    Json read() {
        auto until=GetTickCount64()+8000;
        std::string line;
        while (!reader.poll(output.h,line)) {
            if (GetTickCount64()>=until) throw std::runtime_error("peer did not answer within 8s");
            Sleep(1);
        }
        return Json::parse(line);
    }
    void send(const std::string& cmd,bool check=false) {
        if (!send_line(input.h,Json{{"cmd",cmd},{"check",check}}.dump()))
            throw std::runtime_error("peer write failed");
    }
    unsigned start(const std::string& role,const std::string& profile,unsigned port) {
        Handle child_in,child_out;
        SECURITY_ATTRIBUTES sa{sizeof(sa),nullptr,TRUE};
        if (!CreatePipe(&child_in.h,&input.h,&sa,0) || !CreatePipe(&output.h,&child_out.h,&sa,0) ||
            !SetHandleInformation(input.h,HANDLE_FLAG_INHERIT,0) ||
            !SetHandleInformation(output.h,HANDLE_FLAG_INHERIT,0))
            throw std::runtime_error("cannot create worker pipes");
        wchar_t self[32768];
        const auto len=GetModuleFileNameW(nullptr,self,DWORD(std::size(self)));
        if (!len || len==std::size(self)) throw std::runtime_error("cannot locate executable");
        const auto args=" --peer "+role+" "+profile+" "+std::to_string(port);
        auto command=std::wstring(L"\"")+self+L"\""+std::wstring(args.begin(),args.end());
        STARTUPINFOW info{};
        info.cb=sizeof(info);
        info.dwFlags=STARTF_USESTDHANDLES;
        info.hStdInput=child_in.h;
        info.hStdOutput=child_out.h;
        info.hStdError=GetStdHandle(STD_ERROR_HANDLE);
        PROCESS_INFORMATION p{};
        if (!CreateProcessW(self,command.data(),nullptr,nullptr,TRUE,CREATE_NO_WINDOW,
                            nullptr,nullptr,&info,&p))
            throw std::runtime_error("cannot launch simulation worker");
        CloseHandle(p.hThread);
        process.h=p.hProcess;
        child_in.close();
        child_out.close();
        return read().at("port").get<unsigned>();
    }
};

bool ended(const Json& s) {
    return s["stage"]=="aborted" || s["stage"]=="offline";
}
bool synchronized(const Json& h,const Json& g) {
    if (ended(h) || ended(g) || !h.at("connected") || !g.at("connected") ||
        h["run"]=="0" || h["run"]!=g["run"] || h["local"]!=g["remote"] || g["local"]!=h["remote"] ||
        h["fingerprint"]!=g["fingerprint"] || h["packed"]!=g["peer_packed"] ||
        g["packed"]!=h["peer_packed"] || h["route"]!=g["route"]) return false;
    if (h["stage"]=="adventure" || g["stage"]=="adventure")
        return h["stage"]==g["stage"] && h["identities"]==g["identities"] &&
               h["launch_hash"]!="0" && h["launch_hash"]==g["launch_hash"] &&
               h["map_hash"]==h["launch_hash"] && g["map_hash"]==g["launch_hash"] &&
               h["actual"]==g["actual"] && h["actual"]==h["route"]["act"];
    if (h["stage"]=="home" && h["local"]["ready"]==true && g["local"]["ready"]==true) return false;
    if (h["stage"]=="route" && h["route"]["phase"]!="editing" && h["route"]["phase"]!="proposed")
        return false;
    // One player may still be editing gear after their partner departed.
    if (h["stage"]=="launching" || g["stage"]=="launching") {
        const auto& early=h["stage"]=="launching"?h:g;
        const auto& other=h["stage"]=="launching"?g:h;
        return early["packed"]==true && other["stage"]=="prep";
    }
    return h["stage"]==g["stage"] && h["stage"]!="connecting";
}

struct Pair {
    Child host,guest;
    std::string setup;
    explicit Pair(const std::string& profile):setup(profile) {
        auto port=host.start("host",profile,0);
        guest.start("guest",profile,port);
    }
    Json command(const std::string& target,const std::string& cmd) {
        Json result={{"ok",true},{"profile",setup}};
        auto collect=[&](const char* side,Child& peer) {
            auto reply=peer.read();
            result[side]=reply.at("state");
            if (reply.contains("error")) {
                result["ok"]=false;
                result["errors"][side]=reply["error"];
            }
            for (auto k:{"cat","cats","party"}) if (reply.contains(k)) result["data"][side]=reply[k];
        };
        // A validation failure on one seat must not accidentally mutate the
        // other seat (e.g. adding two cats to a partially occupied pair).
        if (target=="both" && (cmd.rfind("box add ",0)==0 || cmd.rfind("launch",0)==0 || cmd=="ready")) {
            host.send(cmd,true);
            guest.send(cmd,true);
            collect("host",host);
            collect("guest",guest);
            if (!result["ok"]) {
                result["synced"]=synchronized(result.at("host"),result.at("guest"));
                return result;
            }
        }
        auto until=GetTickCount64()+5000;
        for (bool first=true;;first=false) {
            host.send(first && target!="guest"?cmd:"status");
            guest.send(first && target!="host"?cmd:"status");
            collect("host",host);
            collect("guest",guest);
            const auto& h=result.at("host");
            const auto& g=result.at("guest");
            bool same=synchronized(h,g);
            result["synced"]=same;
            if (!h.at("original_unchanged") || !g.at("original_unchanged")) {
                result["error"]="fixture home changed";
                result["ok"]=false;
                break;
            }
            if (!result["ok"] || same || (ended(h) && ended(g))) break;
            if (GetTickCount64()>=until) {
                result["ok"]=false;
                result["error"]="peer convergence timeout";
                break;
            }
            Sleep(5);
        }
        if (result["ok"]==true && result["synced"]==false &&
            cmd!="status" && cmd!="route cancel" && cmd!="disconnect") {
            result["ok"]=false;
            result["error"]="peers are not synchronized";
            for (auto side:{"host","guest"}) {
                const auto& state=result.at(side);
                if (state["actual"]!="" && state["actual"]!=state["route"]["act"])
                    result["error"]="chapter differs from agreement";
            }
        }
        return result;
    }
};

struct Console {
    std::unique_ptr<Pair> pair;
    Json run(const std::string& raw) {
        auto words=split(raw);
        if (words.empty()) throw std::invalid_argument("empty command");
        if (words==Words{"help"}) return {{"ok",true},{"help",usage}};
        if (words==Words{"quit"}) return {{"ok",true},{"quit",true}};
        bool reset=words[0]=="reset";
        if (reset) {
            if (words.size()>2 || (words.size()==2 && !profile(words[1])))
                throw std::invalid_argument("unknown profile");
            pair.reset();
        }
        if (!pair) {
            pair=std::make_unique<Pair>(reset && words.size()==2?words[1]:"default");
            auto initial=pair->command("both","status");
            if (initial["synced"]!=true || initial["host"]["stage"]!="home") {
                initial["ok"]=false;
                initial["error"]="failed to initialize both simulated homes";
                return initial;
            }
            if (reset) return initial;
        }
        std::string target="both";
        if (words[0]=="host" || words[0]=="guest" || words[0]=="both") {
            target=words.front();
            words.erase(words.begin());
        } else if (words!=Words{"status"} && words!=Words{"sync","check"})
            throw std::invalid_argument("expected host, guest or both");
        if (words.empty()) throw std::invalid_argument("missing action");
        if (target=="both" && (words[0]=="route" || words[0]=="disconnect"))
            throw std::invalid_argument("choose host or guest for this action");
        std::string cmd;
        for (auto& w:words) cmd+=(cmd.empty()?"":" ")+w;
        return pair->command(target,cmd);
    }
};

void show(const Json& r) {
    if (r.contains("help")) {std::cout<<r.at("help").get<std::string>()<<'\n';return;}
    if (r.contains("quit")) return;
    if (r.contains("state")) {
        std::cout<<r.dump(2,' ',true)<<'\n';
        return;
    }
    std::cout<<(r["ok"]==true?"OK":"ERROR")<<"  "<<r.value("command","");
    if (r.contains("synced")) std::cout<<(r["synced"]==true?"  [synced]":"  [not synced]");
    if (r.contains("error")) std::cout<<"  "<<r.at("error").get<std::string>();
    if (r.contains("errors")) std::cout<<"  "<<r["errors"].dump();
    std::cout<<'\n';
    for (auto side:{"host","guest"}) if (r.contains(side)) {
        const auto& s=r.at(side);
        const auto& v=s.at("route");
        std::cout<<"  "<<side<<"  "<<s.value("stage","")<<"  day "<<s["day"]
                 <<"  box "<<s["local"]["ids"]<<(s["local"]["ready"]==true?" ready":"")
                 <<"  peer "<<s["remote"]["ids"];
        if (v["phase"]!="off") {
            std::cout<<"  "<<v.value("phase","")<<" #"<<v["round"];
            if (v["act"]!="") std::cout<<" "<<v.value("act","")<<" "<<v.value("preference","");
            else std::cout<<" "<<v["available"]<<(v["normal_only"]==true?" normal only":"");
            if (v["suggestion"]!="") std::cout<<"  suggests "<<v.value("suggestion","")<<" "<<v.value("suggested_level","");
        }
        if (s["actual"]!="") std::cout<<"  entered "<<s.value("actual","");
        if (s.contains("launch_hash")) std::cout<<"  map "<<s.value("launch_hash","");
        if (ended(s)) std::cout<<"  "<<s.value("message","");
        std::cout<<'\n';
        if (r.contains("data") && r["data"].contains(side))
            std::cout<<r["data"][side].dump(2,' ',true)<<'\n';
    }
}
}
}

int main(int argc,char** argv) {
    using namespace ctl;
    if (argc>1 && std::string(argv[1])=="--pair") return pair_cli(argc,argv);
#ifdef MGMP_LOCAL_HOME_PROBE
    if (argc>1 && std::string(argv[1])=="--local-pair") return pair_cli(argc,argv);
#endif
    if (argc>1 && std::string(argv[1])=="--control") return control_cli(argc,argv);
    if (argc==5 && std::string(argv[1])=="--peer") {
        unsigned port=0;
        std::string role=argv[2],number=argv[4];
        auto end=number.data()+number.size();
        auto result=std::from_chars(number.data(),end,port);
        if (!profile(argv[3]) || result.ec!=std::errc{} || result.ptr!=end || port>65535 ||
            role!=(port?"guest":"host")) return 2;
        return peer(port!=0,argv[3],port);
    }
    bool json=false,batch=false,demo=false,live=false,help=false;
    unsigned pid=0,watch=0;
    std::string query;
    for (int i=1;i<argc;++i) {
        std::string opt=argv[i];
        if (opt=="--json") json=true;
        else if (opt=="--batch") batch=true;
        else if (opt=="--demo") demo=true;
        else if (opt=="--help") help=true;
        else if (opt=="--live") live=true;
        else if ((opt=="--pid" || opt=="--watch") && i+1<argc) {
            auto& number=opt=="--pid"?pid:watch;
            std::string value=argv[++i];
            const auto end=value.data()+value.size();
            const auto parsed=std::from_chars(value.data(),end,number);
            if (parsed.ec!=std::errc{} || parsed.ptr!=end || !number || watch>2400) return 2;
        }
        else if (live && !opt.empty() && opt[0]!='-') {
            if (opt.find_first_of("\r\n")!=opt.npos) return 2;
            if (!query.empty()) query+=' ';
            query+=opt;
        }
        else {std::cerr<<usage<<'\n';return 2;}
    }
    if (help) {if (!live) std::cout<<usage<<"\n\n";std::cout<<live_help<<'\n';return 0;}
    if (((pid || watch) && !live) || (live && demo)) {std::cerr<<live_help<<'\n';return 2;}
    if (watch && query.empty()) query="status";
    if (query.size()>256) return 2;
    if (!query.empty()) batch=true;
    const bool interactive=!json && !batch && !demo && _isatty(_fileno(stdin));
    if (interactive) std::cout<<(live?live_help:"MGMP simulation / loopback TCP / temporary saves only. Type help.")<<'\n';
    std::istringstream example("status\nboth box add 1 2\nboth ready\nhost route propose desert hard\n"
        "guest route suggest alley normal\nhost route withdraw\nhost route propose alley normal\n"
        "guest route accept 2\nboth launch\nboth sync check\n");
    if (!query.empty()) {
        std::string commands;
        for (unsigned i=0;i<(watch?watch:1);++i) commands+=query+"\n";
        example.str(commands);
    }
    auto& input=demo || !query.empty()?static_cast<std::istream&>(example):std::cin;
    Console console;
    int seq=0;
    for (std::string line;;) {
        if (interactive) std::cout<<"mgmp> "<<std::flush;
        if (!std::getline(input,line)) break;
        if (line.compare(0,3,"\xef\xbb\xbf")==0) line.erase(0,3);
        auto pos=line.find_first_not_of(" \t\r");
        if (pos==line.npos || line[pos]=='#') continue;
        Json r,id=++seq;
        try {
            if (line.size()>4096) throw std::invalid_argument("request too long");
            if (line[pos]=='{') {
                auto req=Json::parse(line);
                if (req.contains("id")) {
                    if (!req["id"].is_string() && !req["id"].is_number_integer())
                        throw std::invalid_argument("id must be a string or integer");
                    id=req["id"];
                }
                line=req.at("command").get<std::string>();
            }
            if (line.size()>256 || line.find_first_of("\r\n\0",0,3)!=line.npos)
                throw std::invalid_argument("expected one short command");
            if (watch && seq>1) Sleep(250);
            r=live?observe(pid,line):console.run(line);
            if (live && !pid && r.contains("state")) pid=r.at("state").at("pid").get<unsigned>();
            r["command"]=line;
        } catch (const Json::exception&) {
            r={{"ok",false},{"error","invalid JSON request or peer response"}};
        } catch (const std::exception& e) {
            r={{"ok",false},{"error",e.what()}};
        }
        r["id"]=id;
        r["mode"]=live?"live":"simulation";
        if (json) std::cout<<r.dump(-1,' ',true,Json::error_handler_t::replace)<<'\n';
        else show(r);
        std::cout.flush();
        if (r.contains("quit")) break;
        if ((batch || demo) && r["ok"]!=true) return 1;
    }
    return 0;
}
