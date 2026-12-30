// The signed station defaults to read-only. Pairing is a separate build
// option and requires an explicit per-launch decision after verification.
#include "mgmp_ctl.h"
#include "mgmp_build.h"
#include "mgmp_station_key.h"
#include "mgmp_station_update.h"
#include "mgmp_lab_digest.h"
#ifdef MGMP_LAB_PAIR
#include "mgmp_pair_client.h"
#include "mgmp_lab_pipe.h"
#include <atomic>
#include <thread>
#include <string_view>
#include "mgmp_lab_trace.h"
#include "mgmp_room.h"
#endif
#include <regex>
#include <set>
namespace {
using ctl::Json;
constexpr wchar_t title[]=L"mgmp P57-R1 | Two-PC lab";
constexpr wchar_t game_sha[]=L"4127cd6a792ae528bca6f65a8873dd61789591937d87656c2b586a5e30eb77ea";
Json profile() {
    return {{"game","auto"},{"log","mgmp_trace.log"},
        {"net",{{"role","off"},{"addr","127.0.0.1"},{"port",27600},{"control","auto"},
                {"own_cats",true},{"native_box",true},{"loopback_only",true}}},
        {"ui",{{"enabled",true},{"visible",false},{"key","F1"}}},
        {"debug",{{"test_copy",true},{"live_inspect",true},{"follow",true},
                  {"follow_delay_ms",0},{"join_barrier",true},{"desync_halt",true}}}};
}
bool verified(const std::wstring& s) {
    return s.find(L"\nLAB     ")!=s.npos && s.find(L"\nVERIFIED   ")!=s.npos && s.find(L"STOP")==s.npos;
}
std::string now() {
    SYSTEMTIME t{};
    GetSystemTime(&t);
    char s[40]{};
    sprintf_s(s,"%04d-%02d-%02dT%02d:%02d:%02dZ",t.wYear,t.wMonth,t.wDay,t.wHour,t.wMinute,t.wSecond);
    return s;
}
Files campaigns() {
    Files v;
    const auto root=folder(FOLDERID_RoamingAppData)/L"Glaiel Games"/L"Mewgenics";
    static const std::wregex formal(L"(steam)?campaign[0-9]+\\.sav",std::regex::icase);
    for (const auto& item:scan(root))
        if (std::regex_match(item.first.filename().wstring(),formal)) v.insert(item);
    check(!v.empty(),L"No real campaign found.");
    return v;
}
struct Handle {
    HANDLE h=nullptr;
    ~Handle() { if (h && h!=INVALID_HANDLE_VALUE) CloseHandle(h); }
};
#include "mgmp_station_modules.inl"
struct Installation {
    fs::path here,game,slot;
    std::wstring dll,loader,lab;
    Json expected=profile();
    void inspect() const {
        for (auto key:{L"MGMP_DLL",L"MGMP_WAIT",L"MGMP_NOINJECT",L"MGMP_NOFOLLOW",L"MGMP_FOLLOW_TIMEOUT"})
            check(!GetEnvironmentVariableW(key,nullptr,0),L"Unexpected loader override.");
        check(!fs::exists(here/L"mgmp-update.enabled") && !fs::exists(game.parent_path()/L"steam_appid.txt") &&
              fs::is_regular_file(game.parent_path()/L"steam_api64.dll") && installed_game()==game &&
              sha(bytes(game))==game_sha,L"Expected registered Steam build 25143593, game 1.1.21239.");
        for (auto key:{L"mgmp.json",L"mgmp.dll",L"mgmp_loader.exe"}) plain(here/key);
        check(Json::parse(bytes(here/L"mgmp.json"))==expected,L"Unexpected test profile.");
        check(dll==sha(bytes(here/L"mgmp.dll")) && loader==sha(bytes(here/L"mgmp_loader.exe")),
              L"Mod deployment changed.");
        game_closed();
    }
    fs::path user_slot() const {
        DWORD user=0,n=sizeof(user);
        check(!RegGetValueW(HKEY_CURRENT_USER,L"Software\\Valve\\Steam\\ActiveProcess",L"ActiveUser",
                            RRF_RT_DWORD,nullptr,&user,&n) && user,L"Steam user unavailable.");
        return here/L"mgmp-lab"/std::to_wstring(76561197960265728ULL+user)/L"campaign01.sav";
    }
    void check_lab() const {
        plain(slot.parent_path().parent_path()); plain(slot.parent_path()); plain(slot);
        check(slot==user_slot() && fs::hard_link_count(slot)==1 && sha(bytes(slot))==lab,
              L"The lab copy or active account changed.");
    }
    DWORD launch(Handle& client,uint64_t& until,unsigned& retries) const {
        inspect(); check_lab();
        const auto path=here/L"mgmp_loader.exe";
        std::wstring command=L"\""+path.wstring()+L"\" --no-update";
        STARTUPINFOW startup{sizeof(startup)};
        PROCESS_INFORMATION pi{};
        check(CreateProcessW(path.c_str(),command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,
                             nullptr,here.c_str(),&startup,&pi),L"Loader could not start.");
        Handle process{pi.hProcess},thread{pi.hThread};
        DWORD code=1;
        check(WaitForSingleObject(process.h,240000)==WAIT_OBJECT_0 &&
              GetExitCodeProcess(process.h,&code) && !code,
              L"Loader did not confirm startup. Do not select a save in a late Steam window.");
        Handle list{CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0)};
        PROCESSENTRY32W p{sizeof(p)};
        DWORD pid=0;
        for (BOOL ok=Process32FirstW(list.h,&p);ok;ok=Process32NextW(list.h,&p)) {
            if (_wcsicmp(p.szExeFile,L"Mewgenics.exe")) continue;
            check(!pid,L"Ambiguous game process.");
            pid=p.th32ProcessID;
        }
        check(pid!=0,L"Game not found.");
        until=GetTickCount64()+45000;
        client.h=OpenProcess(SYNCHRONIZE|PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid);
        check(client.h && GetProcessId(client.h)==pid,L"Game exited before observation.");
        auto result=module_check::verify(
            [&] {return module_check::scan(pid,game,here/L"mgmp.dll");},
            [&](DWORD ms) {return WaitForSingleObject(client.h,ms)==WAIT_TIMEOUT;},retries);
        check(result==module_check::Result::Match,module_check::message(result));
        return pid;
    }
};
#ifdef MGMP_LAB_PAIR
#include "mgmp_station_pair.inl"
#include "mgmp_station_session.inl"
#endif
struct SummaryFailure {};
struct Summary {
    bool menu=false,home=false,connected=false,four=false,classes=false,storage=false,map=false;
    lab_digest::History history;
    std::string role;
    std::set<std::string> battles;
    std::set<std::pair<std::string,uint32_t>> turns;
    void add(const Json& frame) {
        const auto& s=frame.at("state");
        check(s.at("source")=="game" && s.at("build")==mgmp::kBuildLabel,L"Wrong observer.");
        history.add(s);
        const auto& scene=s.at("scene");
        if (scene=="MainMenu" && s.at("scene_controllable")==true) menu=true;
        if (scene=="House" && s.at("home_source")=="last_lab_save") home=true;
        if (s.at("connected")!=true) return;
        connected=true;
        if (s.at("role")=="host" || s.at("role")=="guest") role=s.at("role").get<std::string>();
        std::set<uint64_t> identities;
        int host=0,guest=0;
        for (const auto& row:frame.at("data").at("party")) {
            if (!row.contains("identity") || !row["identity"].is_number_unsigned()) continue;
            identities.insert(row["identity"].get<uint64_t>());
            if (row["owner"]=="host") ++host;
            if (row["owner"]=="guest") ++guest;
        }
        if (identities.size()==4 && !identities.count(0) && host==2 && guest==2) four=true;
        classes|=scene=="ClassChooser";
        storage|=scene=="StorageItems";
        map|=scene=="Map" && s.at("stage")=="adventure" && s.at("map").at("observed")==true;
        const auto& b=s.at("battle");
        if (b.value("observed",false) && b.contains("battle_id") && b["battle_id"].is_string()) {
            auto key=b.at("battle_id").get<std::string>();
            battles.insert(key);
            if (b.contains("turn") && b["turn"].is_number_unsigned())
                turns.emplace(key,b["turn"].get<uint32_t>());
        }
    }
    Json json() const {
        return {{"mod",mgmp::kBuildLabel},{"game_build","25143593"},{"scope","one_station"},
                {"role",role},{"menu",menu},{"lab_home",home},{"connected",connected},{"four",four},
                {"classes",classes},{"storage",storage},{"map",map},{"battles_observed",battles.size()},
                {"turns_observed",turns.size()},{"halted",history.halted},{"compared_turns",0},
                {"diagnostics",history.json()},{"status",history.failed()?"FAIL":"INCONCLUSIVE"}};
    }
};
bool self_test() {
    if (!module_check::self_test()) return false;
#ifdef MGMP_LAB_PAIR
    if (!invitation::self_test() || !attended::self_test() || profile()["debug"].contains("live_control")) return false;
#endif
    if (verified(L"\nVERIFIED   4") || verified(L"\nLAB     a\nSTOP\nVERIFIED   4") ||
        !verified(L"\nLAB     a\nVERIFIED   4") || profile()["debug"]["test_copy"]!=true) return false;
    Summary s;
    Json r={{"state",{{"source","game"},{"build",mgmp::kBuildLabel},{"scene","ClassChooser"},
                     {"role","guest"},{"connected",true},{"battle",{{"observed",false}}}}},
            {"data",{{"party",Json::array()}}}};
    for (unsigned i=1;i<=4;++i) r["data"]["party"].push_back(
        {{"owner",i<3?"host":"guest"},{"identity",i},{"name","private"}});
    s.add(r);
    if (!s.four || !s.connected || !s.classes || s.json().dump().find("private")!=std::string::npos) return false;
    r["data"]["party"][0]["identity"]=4u;
    s={};
    s.add(r);
    if (s.four || s.json()["status"]!="INCONCLUSIVE") return false;
    auto& state=r["state"];
    state["stage"]="prep";
    state["scene"]="Map";
    state["map"]={{"observed",true},{"fingerprint","1234567890abcdef"},{"count",22u},{"name","private"}};
    s.add(r);
    state["connected"]=false;
    state["stage"]="aborted";
    state["gear_rejection"]={{"cause","fields"},{"dest",2u},{"slot",8u},{"sources",3u},{"remaining",1u},
        {"diff",16u},{"also",32u},{"grants",0u},{"used",0u},{"fresh",false},{"extra","private"}};
    state["scene"]="private";
    state["map"]["fingerprint"]="private";
    s.add(r);
    auto d=s.json().at("diagnostics");
    if (s.json().at("status")!="FAIL" || d.at("first_fault").at("reason")!="aborted" ||
        d.at("last_connected").at("stage")!="prep" || d.at("last_connected").at("map").at("count")!=22 ||
        !d.at("first_fault").at("map").at("fingerprint").is_null() || d.dump().find("private")!=std::string::npos)
        return false;
    if (d.at("first_fault").at("gear_rejection").at("cause")!="fields") return false;
    state["gear_rejection"]["cause"]="private";
    if (!lab_digest::gear_fault(state.at("gear_rejection")).is_null()) return false;
    state.erase("gear_rejection");
    state["stage"]="off";
    state["battle"]["halted"]=true;
    s.add(r);
    if (!s.history.halted || s.history.first_fault!=d.at("first_fault")) return false;
    s={};
    state["connected"]=true;
    state["scene"]="Battle";
    state["battle"]={{"observed",true},{"battle_id","aaaa111122223333"},{"turn",0u},
        {"queue_depth",0u},{"rng_hash","1234567890abcdef"},{"state_hash","abcdef1234567890"},
        {"actions",{{"sent",2u},{"applied",1u},{"pending",0u},{"outstanding",false},{"name","private"}}}};
    s.add(r);
    state["battle"]["turn"]=1u;
    state["battle"]["desyncs"]=1u;
    s.add(r);
    if (!s.history.mismatch || s.history.last_boundary.at("turn")!=0 ||
        s.history.first_fault.at("turn")!=1 || s.history.last_boundary.at("actions").at("sent")!=2 ||
        s.json().dump().find("private")!=std::string::npos) return false;
    r["state"]["source"]="fixture";
    try {s.add(r);} catch (const wchar_t*) {return true;}
    return false;
}
void station(bool hosting=false,bool continuous=false,bool round=false) {
    wchar_t path[MAX_PATH]{};
    auto n=GetModuleFileNameW(nullptr,path,MAX_PATH);
    check(n && n<MAX_PATH,L"Unknown directory.");
    const auto here=fs::path(path).parent_path();
    plain(here);
    check(fs::exists(here/station_update::marker),L"Start mgmp_test.exe to verify the signed station first.");
    const auto receipt=station_update::local(here,kStationPublicPoint);
    check(station_update::verified(here,receipt),L"Station files changed. Run mgmp_test.exe.");
    Installation kit{here,installed_game()};
    kit.dll=sha(bytes(here/L"mgmp.dll"));
    kit.loader=sha(bytes(here/L"mgmp_loader.exe"));
    kit.inspect();
#ifdef MGMP_LAB_PAIR
    invitation::Run paired;
    const auto account=std::stoull(kit.user_slot().parent_path().filename().wstring());
    attended::Worker worker;
    if (round) {
        check(worker.connect(here,receipt.serial,account,paired),L"Missing verified session supervisor.");
        worker.cycle.kit_commit=receipt.commit;
    } else {
        if (!paired.choose(hosting,receipt.serial,account,continuous)) return;
        if (paired.continuous) return attended::supervise(here,receipt,paired,account);
    }
    paired.prepare(kit);
    check(kit.user_slot().parent_path().filename()==std::to_wstring(account),L"Active Steam user changed.");
#endif
    kit.slot=kit.user_slot();
    auto before=campaigns();
    std::wostringstream status;
    run(status,kit.here);
    check(verified(status.str()),L"Missing VERIFIED or LAB.");
    kit.lab=sha(bytes(kit.slot));
    kit.check_lab();
    auto message=L"VERIFIED  +  LAB\nSteam 25143593   /   P57-R1   #"+std::to_wstring(receipt.serial)+
                 L"\nDLL  "+kit.dll.substr(0,16)+
                 L"\nLoader  "+kit.loader.substr(0,16)+L"\n\nStart Steam game with the private slot 1 copy?";
#ifdef MGMP_LAB_PAIR
    message+=paired.prompt();
#endif
    bool prompt=true;
#ifdef MGMP_LAB_PAIR
    prompt=!worker.active || worker.cycle.generation==1;
    if (!worker.running()) return;
#endif
    if (prompt && MessageBoxW(nullptr,message.c_str(),title,MB_YESNO|MB_DEFBUTTON2|MB_SETFOREGROUND)!=IDYES) return;
#ifdef MGMP_LAB_PAIR
    if (!worker.running()) return;
    if (worker.active) check(attended::activity()==attended::Activity::Idle,
                            L"Steam is not idle. No new game was launched.");
#endif
    check(before==campaigns(),L"Campaign changed before launch.");
    const auto start=now();
    Handle client;
    uint64_t until=0;
    unsigned retries=0;
    const auto pid=kit.launch(client,until,retries);
    Summary summary;
#ifdef MGMP_LAB_PAIR
    // Hold the verified process open. Even an error after launch must
    // retire only this particular supervised game, never a later PID.
    struct Cleanup {
        bool active;
        DWORD pid;
        HANDLE client;
        ~Cleanup() {
            if (active && WaitForSingleObject(client,0)==WAIT_TIMEOUT &&
                attended::GameWindow{pid}.request(client)) WaitForSingleObject(client,15000);
        }
    } cleanup{worker.active,pid,client.h};
#endif
    while (WaitForSingleObject(client.h,250)==WAIT_TIMEOUT && GetTickCount64()<until && !summary.menu) {
#ifdef MGMP_LAB_PAIR
        if (!worker.running()) return;
#endif
        try {summary.add(ctl::observe(pid,"snapshot"));} catch (const std::exception&) {}
    }
    check(summary.menu,L"Read-only menu not confirmed. Do not select any save.");
#ifdef MGMP_LAB_PAIR
    lab_trace::Tail trace;
    lab_rpc::Station local(pid,paired.auth.ticket);
    bool paired_once=false,pair_failed=false,restart=false;
    if (paired.active) {
        trace.open(kit.here);
        local.follow(trace);
        if (worker.active) {
            check(attended::activity()==attended::Activity::Playing,
                  L"Steam did not confirm this game's active status. Stopping continuous mode.");
            local.attach(worker.cycle);
        }
        if (!worker.running()) return;
        paired.start(pid,worker.cycle.generation>1);
        if (worker.active) worker.ready(pid);
    }
    else
#endif
    MessageBoxW(nullptr,L"PID + DLL + read-only menu verified.\nSelect Play and slot 1. Use the Steam room in House.\n"
                L"Exit normally when done. No other game may start during this test.",title,MB_OK|MB_SETFOREGROUND);
    until=GetTickCount64()+90*60*1000;
    DWORD interval=650;
#ifdef MGMP_LAB_PAIR
    if (paired.active) interval=50;
    uint64_t next=0;
#endif
    while (WaitForSingleObject(client.h,interval)==WAIT_TIMEOUT && GetTickCount64()<until) {
#ifdef MGMP_LAB_PAIR
        if (paired.active) {
            const auto stamp=GetTickCount64();
            const auto& c=worker.cycle;
            bool decided=c.released && stamp-c.released>=1500;
            bool incomplete=c.prepared && !c.released && stamp-c.prepared>=30000;
            if (worker.active && (!worker.running() || decided || incomplete || pair_failed)) {
                restart=decided && c.target && !pair_failed && worker.running();
                local.stop();
                cleanup.active=false; // never retry a close of uncertain outcome
                check(attended::GameWindow{pid}.request(client.h) &&
                      WaitForSingleObject(client.h,15000)==WAIT_OBJECT_0,
                      L"Close the verified test game normally. The session has stopped.");
                break;
            }
            if (stamp>=next) local.collect();
            if (!pair_failed) {
                auto state=lab_rpc::service(pid,local);
                if (state==lab_rpc::State::Paired && !paired_once) {
                    paired_once=true;
                    paired.clear_clipboard();
                }
                interval=state==lab_rpc::State::Interrupted?650:50;
                if (state==lab_rpc::State::Stopped) {
                    local.stop();
                    pair_failed=true;
                    interval=650;
                }
            }
            if (GetTickCount64()<next) continue;
            next=GetTickCount64()+650;
        }
#endif
        try {
            auto frame=ctl::observe(pid,"snapshot");
            summary.add(frame);
#ifdef MGMP_LAB_PAIR
            if (paired.active) local.sample(frame);
#endif
        } catch (const std::exception&) {}
    }
    check(WaitForSingleObject(client.h,0)==WAIT_OBJECT_0,L"Observer ended. Close the lab game normally.");
    game_closed();
    auto result=summary.json();
#ifdef MGMP_LAB_PAIR
    if (paired.active) {
        local.collect();
        result["pair"]={{"connected",paired_once},{"link_stopped",pair_failed},{"host",paired.host},
                        {"diagnostics",local.diagnostics()}};
        if (!paired_once) result["status"]="BLOCKED";
        if (summary.history.failed() || trace.failed()) result["status"]="FAIL";
    }
    if (worker.active) {
        const auto& t=worker.cycle.transport;
        result["pair"]["transport"]={{"hello_restarts",t.hello_restarts},{"frame",t.frame},
            {"result",t.result},{"state",t.state},{"reason",t.reason}};
        result["generation"]=worker.cycle.generation;
        result["cycle_confirmed"]=bool(worker.cycle.released);
    }
#endif
    result["transient_module_snapshots"]=retries;
    result["station_serial"]=receipt.serial;
    result["kit_commit"]=receipt.commit;
    const auto finish=now();
    result["start_utc"]=start;
    result["end_utc"]=finish;
    bool same=before==campaigns();
    result["campaign_bytes_unchanged"]=same;
    DWORD exit=1;
    check(GetExitCodeProcess(client.h,&exit)!=FALSE,L"Unknown game exit.");
    result["clean_exit"]=exit==0;
    if (!same || exit) result["status"]="FAIL";
    auto report=here/("station-"+std::to_string(pid)+"-"+std::to_string(GetTickCount64())+".json");
    check(!fs::exists(report),L"Report path in use.");
    std::ofstream out(report);
    out<<result.dump(2);
    out.close();
    check(bool(out),L"Cannot save local summary.");
    check(same && !exit,L"Exit or campaign check failed. Preserve local files.");
#ifdef MGMP_LAB_PAIR
    if (worker.active) {
        worker.finished(restart);
        return;
    }
#endif
    std::wostringstream end;
    end<<L"Game closed. Campaign bytes unchanged.\nConnected: "<<summary.connected
       <<L"    Four cats: "<<summary.four<<L"    Map: "<<summary.map
       <<L"\nObserved battles: "<<summary.battles.size()<<L"    Turns: "<<summary.turns.size()
       <<L"\nAborted: "<<summary.history.aborted<<L"    Halted: "<<summary.history.halted
       <<L"    Mismatch: "<<summary.history.mismatch
       <<L"\nSingle-side report only. Compare both logs separately.";
    MessageBoxW(nullptr,end.str().c_str(),title,MB_OK|MB_SETFOREGROUND|(summary.history.failed()?MB_ICONWARNING:0));
    if (summary.history.failed()) throw SummaryFailure{};
}
}
int WINAPI wWinMain(HINSTANCE,HINSTANCE,wchar_t* args,int) {
    if (!wcscmp(args,L"--self-test")) {
        try {return self_test()?0:1;} catch (...) {return 1;}
    }
    if (!wcscmp(args,L"--check-profile")) {
        try {return Json::parse(bytes(L"mgmp.json"))==profile()?0:1;} catch (...) {return 1;}
    }
    try {
#ifdef MGMP_LAB_PAIR
        if (!wcscmp(args,L"--pair-host")) {station(true);return 0;}
        if (!wcscmp(args,L"--continuous-host")) {station(true,true);return 0;}
        if (!wcscmp(args,L"--station-round")) {station(false,false,true);return 0;}
#endif
        check(!*args,L"No arguments supported."); station();return 0;
    }
    catch (const SummaryFailure&) {return 1;}
    catch (const wchar_t* text) {MessageBoxW(nullptr,text,title,MB_ICONWARNING|MB_SETFOREGROUND);}
    catch (...) {MessageBoxW(nullptr,L"STOP. Cannot verify the private test kit or game.",title,MB_ICONWARNING);}
    return 1;
}
