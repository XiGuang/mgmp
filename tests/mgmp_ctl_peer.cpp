// Test-only peer. Replace native scenes and Steam with the link test fixtures.
// The real session pump owns every transition and every network message.
#include <winsock2.h>
#include "mgmp_net.h"
#include "mgmp_config.h"
#include "mgmp_session.h"
#include "mgmp_expedition.h"
#include "mgmp_inspect_json.h"
#ifdef MGMP_OBSERVER_FIXTURE
#include "mgmp_inspect.h"
#include "mgmp_control.h"
#include "mgmp_addresses.h"
#endif
#include "mgmp_savefile.h"
#include "mgmp_continuity.h"
#include "mgmp_leave.h"
#include "cat_profile_fixture.h"
#include "../tools/mgmp_ctl.h"
#include <fstream>

namespace fixture {
extern Path root,directory,mirror;
extern bool in_classes;
void init_fixtures(const Path&);
void write_image(const Path&,const Bytes&);
Bytes read_image(const Path&);
void native_slot(int,bool);
void open_solo(int,bool);
uintptr_t setup_steam(bool,bool,uintptr_t);
uint64_t local_account();
void live_open();
void live_close();
void enter_menu();
void scene(const char*,bool,bool);
#ifdef MGMP_OBSERVER_FIXTURE
bool battle_scene(const std::string&);
bool prep_scene(const std::string&);
void tick_prep_fixture();
extern bool storage_clicked;
void poll_battle_fixture();
#ifdef MGMP_LAB_PAIR
void lab_callbacks();
#endif
void init_box_fixture(const std::string&);
void tick_box_fixture();
bool unwatched_box();
void mount_box_fixture();
void prompt_button(void*,const std::string&);
bool prompt_playing();
void show_scene(const char*,bool,bool,const char*,bool);
extern const char* expected_button;
void title_overlay(bool,bool);
#endif
}

namespace mgmp {
// After MapLoaded the live game would call the lockstep dispatcher. This
// driver ends at the joint map and does not invent any battle decisions.
void lockstep_pump() {
    NetMsg m{};
    while (net_poll(m)) {
        if (m.type==MSG_EXPEDITION) expedition::receive(m.from,m.expedition);
        else if (m.type==MSG_SAVEFILE) savefile_on_message(m.savefile);
        net_msg_release(m);
    }
}
void log_line(const char*,const char*,...) {}
}

namespace ctl {
namespace {
using namespace mgmp;
using namespace mgmp::expedition;
using namespace fixture;

using namespace mgmp::inspect;

uint16_t available_port() {
    SOCKET s=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
    CHECK(s!=INVALID_SOCKET);
    sockaddr_in a{};
    a.sin_family=AF_INET; a.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    int size=sizeof(a);
    CHECK(!bind(s,reinterpret_cast<sockaddr*>(&a),size));
    CHECK(!getsockname(s,reinterpret_cast<sockaddr*>(&a),&size));
    closesocket(s);
    return ntohs(a.sin_port);
}


struct Sim {
    bool guest;
    int base,day;
    Path slot;
    Bytes before;
    RouteView agreed;
    bool started=false;
    std::string actual;
#ifdef MGMP_OBSERVER_FIXTURE
    enum class UI { None, Menu, Picker, House, Prompt, Classes } page=UI::None;
    std::string popup,launch_mode;
    bool disabled_play=false,disabled_depart=false,map_sample=false;
    inline static unsigned plays=0,loads=0;
    void control_tick() {
        control::tick();
        if (page==UI::Menu) {
            uint8_t button[kBtn_State+sizeof(int)]{};
            std::string label=kBtnName_MainMenuPlay;
            static_assert(sizeof(label)==32);
            std::memcpy(button+kBtn_Name,&label,sizeof(label));
            if (disabled_play) std::memcpy(button+kBtn_State,&kBtnState_Disabled,sizeof(int));
            expected_button=kBtnName_MainMenuPlay;
            control::button_updated(button);
            control::button_updated(button);
            if (!expected_button) {
                ++plays;
                page=UI::Picker;
                scene("SaveSelectionScreen",false,false);
            }
            expected_button=nullptr;
        } else if (page==UI::Picker) {
            control::selector_updated(this,[](void* selector,int index,unsigned char sound) {
                CHECK(index==0 && !sound);
                ++loads;
                open_solo(index,true);
                static_cast<Sim*>(selector)->page=UI::House;
                scene("House",false,false);
                mount_box_fixture();
            });
        } else if (page==UI::House) {
            tick_box_fixture();
            uint64_t ids[4]{};
            size_t count=0;
            CHECK(inspect_solo_box(ids,count) || unwatched_box());
            if (session_ready() && trip().stage()==Stage::Local && !box().together() && count)
                CHECK(local_box(ids,count));
            uint8_t button[kBtn_State+sizeof(int)]{};
            const std::string label="Depart_Sign";
            std::memcpy(button+kBtn_Name,&label,sizeof(label));
            if (disabled_depart) std::memcpy(button+kBtn_State,&kBtnState_Disabled,sizeof(int));
            expected_button="Depart_Sign";
            control::button_updated(button);
            control::button_updated(button);
            if (!expected_button) {
                CHECK(count==2);
                if (session_ready()) {
                    HousePrepMsg pm{};
                    pm.count=2;
                    for (size_t i=0;i<count;++i) pm.cats[i].cat_id=ids[i];
                    CHECK(native_depart(pm));
                } else if (!popup.empty()) {
                    page=UI::Prompt;
                    show_scene("House",true,false,"YesNoPrompt",false);
                } else in_classes=true;
            }
            expected_button=nullptr;
            if (in_classes) {
                page=UI::Classes;
                CHECK(prep_scene("prep-control"));
            }
        } else if (page==UI::Prompt) {
            uint8_t button[768]{};
            prompt_button(button,popup);
            const std::string label=popup=="control-prompt-no"?"yes":"unnamed";
            std::memcpy(button+kBtn_Name,&label,sizeof(label));
            expected_button=label.c_str();
            control::button_updated(button);
            control::button_updated(button);
            CHECK(expected_button || !prompt_playing());
            if (!expected_button) {
                page=UI::Classes;
                CHECK(prep_scene("prep-control"));
            }
            expected_button=nullptr;
        } else if (page==UI::Classes) {
            tick_prep_fixture();
            if (!storage_clicked) return;
            page=UI::None;
            if (launch_mode=="control-launch-ignore") return;
            if (launch_mode=="control-launch-act") return scene("ActSelection",false,false);
            if (launch_mode=="control-launch-prompt") return scene("YesNoPrompt",false,false);
            if (session_ready()) {
                CHECK(agreed.run && agreed.act);
                launch(agreed.act);
            } else {
                inspect::start_edge(true);
                CHECK(battle_scene("stationary"));
                inspect::start_edge(false);
                if (launch_mode=="control-launch-repeat") {
                    inspect::start_edge(true);
                    inspect::start_edge(false);
                }
            }
        }
    }
#endif

    explicit Sim(bool g):guest(g),base(g?200:100),day(g?90:10) {}
    Bytes resident(int key,bool prepared=false) const {
        const auto name=guest?(key==1?"Bean":"Fig"):(key==1?"Mochi":"Plum");
        ProfileSample sample(base+key,day-(key==1?4:2),name,prepared?"Fighter":"Colorless",
                             prepared?1:0,prepared && key==1?(guest?"Boots":"Hat"):"");
        Bytes encoded;
        CHECK(preview_record(sample.raw,encoded));
        return encoded;
    }
    unsigned connect(const std::string& profile,unsigned port) {
#ifdef MGMP_OBSERVER_FIXTURE
#ifdef MGMP_LAB_PAIR
        const bool paired=profile.rfind("control-pair",0)==0;
        if (paired) {
            char mapping[32]{};
            CHECK(GetEnvironmentVariableA("MGMP_FIXTURE_MAPPING",mapping,sizeof mapping)>0);
            setup_steam(guest,true,std::stoull(mapping));
        } else
#endif
        setup_steam(false,false,0); // synthetic account for lab slot resolution only
#endif
        init_fixtures({});
#ifdef MGMP_OBSERVER_FIXTURE
        Json cfg={{"net",{{"own_cats",true},{"native_box",true},{"loopback_only",true}}},
                  {"debug",{{"live_inspect",profile!="disabled"},{"test_copy",profile!="ordinary"}}}};
        if (profile.rfind("control",0)==0) {
            if (profile=="control-resources") std::ofstream(root/"resources.gpak")<<"different test index";
            init_box_fixture(profile);
            launch_mode=profile;
#ifndef MGMP_LOCAL_HOME_PROBE
            page=UI::Menu;
#endif
            port=port?port:available_port();
            cfg["net"]["port"]=port;
            char key[64]{};
            GetEnvironmentVariableA("MGMP_FIXTURE_KEY",key,sizeof(key));
            auto& debug=cfg["debug"];
            debug["live_control"]=profile!="control-off";
            debug["control_key"]=key;
            debug["desync_halt"]=profile!="control-nohalt";
            disabled_play=profile=="control-disabled";
#ifdef MGMP_LAB_PAIR
            if (paired) {
                char pid[32]{};
                CHECK(GetEnvironmentVariableA("MGMP_FIXTURE_STATION",pid,sizeof pid)>0);
                debug["pair_station"]=std::stoul(pid);
                disabled_play=profile=="control-pair-disabled";
            }
#endif
            disabled_depart=profile=="control-no-depart";
            if (profile.rfind("control-prompt",0)==0) popup=profile;
        }
        std::ofstream(root/"mgmp.json")<<cfg.dump();
#else
        std::ofstream(root/"mgmp.json")<<R"({"net":{"own_cats":true,"native_box":true,"loopback_only":true}})";
#endif
        config_load(root.c_str());
        savefile_set_base(0);
        leave_set_base(0);
        CHECK(config().net_loopback_only && config().net_native_box && !session_start());
        DB db(home(base,day));
        if (profile!="direct" && profile!="control-direct" && (!guest || profile!="mixed"))
            db.set("mapflag_DesertUnlocked",1);
        if (profile=="all" || (!guest && profile=="default")) db.set("mapflag_LabUnlocked",1);
        for (int key:{1,2}) db.put_cat(key,resident(key));
#ifdef MGMP_OBSERVER_FIXTURE
        if (profile=="control-fresh-outdoor" || profile=="control-fresh-outdoor-pipe" ||
            profile=="control-fresh-outdoor-inactive")
            db.file("house_state",room({1,2,3,4,5},2));
#endif
        db.file("inventory_storage",bucket({gear("Keep"),gear(guest?"Boots":"Hat"),
                                              gear(guest?"Potion":"WaterBottle_Full")}));
        before=db.bytes();
        slot=directory/"campaign01.sav";
        if (config().test_copy) {
            write_image(slot,home(900,10));
            slot=root/"mgmp-lab"/std::to_wstring(local_account())/"campaign01.sav";
            CHECK(std::filesystem::create_directories(slot.parent_path()));
        }
        write_image(slot,before);
#ifdef MGMP_OBSERVER_FIXTURE
        if (page==UI::Menu) {
            scene("MainMenu",false,false);
            title_overlay(profile=="control-paused",profile=="control-blocked");
            tick();
            return port;
        }
        if (profile=="solo" || profile=="disabled" || profile=="ordinary") {
            open_solo(0,config().test_copy);
            scene("House",false,false);
            tick();
            return 0;
        }
#endif
        if (guest) session_request_join("127.0.0.1",uint16_t(port));
        else {
            if (!port) port=available_port();
#ifdef MGMP_LOCAL_HOME_PROBE
            CHECK(config().net_port==port);
#endif
            session_request_host(uint16_t(port));
        }
        tick();
        return port;
    }
    void tick() {
        session_update();
        if (session_ready() && trip().stage()==Stage::Picking) {
            native_slot(0,config().test_copy);
            scene("House",false,false);
#if defined(MGMP_LOCAL_HOME_PROBE) && defined(MGMP_OBSERVER_FIXTURE)
            page=UI::House;
            mount_box_fixture();
#endif
        }
        if (in_classes && route_view().phase==RoutePhase::Agreed) agreed=route_view();
#ifdef MGMP_OBSERVER_FIXTURE
#ifdef MGMP_LAB_PAIR
        if (config().pair_station) lab_callbacks();
#endif
#if defined(MGMP_LAB_PAIR) || defined(MGMP_LOCAL_HOME_PROBE)
        if (storage_clicked && started && trip().stage()==Stage::Adventure && !map_sample) {
            CHECK(battle_scene("stationary"));
            map_sample=true;
        }
#endif
#ifdef MGMP_LOCAL_HOME_PROBE
        // Local clients have no foreground UI pump. Do not synthesize a pause
        // button until a complete targeted Escape arrives at this peer.
        static HWND window=CreateWindowW(L"STATIC",L"Mewgenics!",WS_POPUP,0,0,1,1,
                                         nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
        CHECK(window);
        static bool checked_partner=false;
        if (!checked_partner && trip().stage()==Stage::Local && session_ready()) {
            CHECK(!control::local_pause_partner(config().net_port,!guest,false));
            CHECK(!control::local_pause_partner(0,guest,false));
            HWND duplicate=CreateWindowW(L"STATIC",L"Mewgenics!",WS_POPUP,0,0,1,1,
                                         nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
            CHECK(duplicate && !control::local_pause_partner(config().net_port,guest,false));
            CHECK(DestroyWindow(duplicate));
            checked_partner=true;
        }
        static bool held=false,film=false;
        MSG msg{};
        while (PeekMessageW(&msg,window,WM_KEYDOWN,WM_KEYUP,PM_REMOVE)) {
            CHECK(msg.wParam==(film?VK_F7:VK_ESCAPE) && held==(msg.message==WM_KEYUP));
            if (!film) CHECK(continuity::should_open_pause() && !continuity::manual_exit());
            held=!held;
            if (film && held) enter_menu();
            if (!film && !held) {
                // The legacy Quit To Menu callback plays the title film again.
                film=true;
                show_scene("PauseMenu",false,false,"Cutscene",false);
            }
        }
#endif
        poll_battle_fixture();
        inspect::tick();
        control_tick();
#endif
    }
    const char* stage() const {
        switch (trip().stage()) {
        case Stage::Local: return "home";
        case Stage::Prep:
            if (started) return "launching";
            return in_classes?"prep":"route";
        case Stage::Loading: return "launching";
        case Stage::Adventure: return "adventure";
        case Stage::Aborted: return "aborted";
        default: return net_active() || session_request_pending()?"connecting":"offline";
        }
    }
    Json state() const {
        const auto v=agreed.run?agreed:route_view();
        auto vote=vote_json(v);
        Json s={{"stage",stage()},{"connected",session_ready() && net_link_active(guest?0:1)},
                {"pid",GetCurrentProcessId()},{"day",day},{"run",std::to_string(trip().id())},
                {"local",side(box().local())},{"remote",side(box().remote())},{"route",vote},
                {"fingerprint",std::to_string(box().fingerprint())},{"actual",actual},
                {"packed",box().packed(false)},{"peer_packed",box().packed(true)},
                {"original_unchanged",read_image(slot)==before},
                {"message",*status()?status():session_status()}};
#ifdef MGMP_OBSERVER_FIXTURE
        s["plays"]=plays;
        s["loads"]=loads;
#endif
        if (trip().stage()==Stage::Adventure) {
            s["launch_hash"]=std::to_string(trip().launch_hash());
            const auto image=read_image(mirror);
            s["map_hash"]=std::to_string(savefile_hash(image.data(),uint32_t(image.size())));
            s["identities"]=trip().party().identities;
        }
        return s;
    }
    // Produce a private native fixture, never a fabricated joint save or a
    // forced success. A wrong chapter must fail inside the real launch guard.
    void launch(uint8_t act) {
        scene(agreed.local_mask==1?"StorageItems":"ActSelection",false,false);
#ifdef MGMP_OBSERVER_FIXTURE
        inspect::start_edge(true);
#endif
        native_starting();
        live_close();
        DB db(before);
        actual=acts[act];
        private_scene(db,guest,actual+".gon");
        db.set("adventure_coins",guest?21:0);
        db.set("adventure_food",guest?12:0);
        db.file("inventory_storage",bucket({gear("Keep")}));
        db.file("inventory_backpack",bucket({gear(guest?"Potion":"WaterBottle_Full")}));
        for (int key:{1,2}) db.put_cat(key,resident(key,true));
        CHECK(mirror!=slot && mirror.parent_path()==directory);
        write_image(mirror,db.bytes());
        live_open();
        scene("Map",false,false);
        started=true;
        native_started();
#ifdef MGMP_OBSERVER_FIXTURE
        inspect::start_edge(false);
#endif
    }
    const char* vote(const Words& w) {
        auto v=route_view();
        if (!v.active()) return "not selecting a route";
        if (w==Words{"route","cancel"}) {cancel_route();return nullptr;}
        if (w==Words{"route","withdraw"}) {
            if (v.phase!=RoutePhase::Proposed && v.phase!=RoutePhase::Accepted &&
                !(v.phase==RoutePhase::Editing && v.suggestion)) return "nothing to withdraw";
            withdraw_route();
            return nullptr;
        }
        if (v.phase!=RoutePhase::Editing && v.phase!=RoutePhase::Proposed) return "vote is locked or waiting";
        if (guest && (w.size()==2 || w.size()==3) && w[1]=="accept") {
            if (v.phase!=RoutePhase::Proposed) return "no proposal";
            if (w.size()==3 && w[2]!=std::to_string(v.round)) return "stale proposal";
            request_route(v.act,v.difficulty);
            return nullptr;
        }
        if (w.size()!=4 || w[1]!=(guest?"suggest":"propose")) return "invalid route action for this role";
        uint8_t act=1,level=0;
        while (act<=3 && w[2]!=acts[act]) ++act;
        while (level<4 && w[3]!=levels[level]) ++level;
        if (act>3 || level==4) return "unknown chapter or difficulty";
        if (!(v.local_mask&v.peer_mask&(1<<(act-1))) || (level && (v.local_mask==1 || v.peer_mask==1)))
            return "choice unavailable to one or both players";
        if (guest && act==v.act && level==v.difficulty) return "use route accept to agree";
        request_route(act,level);
        return nullptr;
    }

    const char* execute(const Words& w,Json& out,bool check_only) {
#ifdef MGMP_OBSERVER_FIXTURE
        if (w.size()==2 && w[0]=="scene" && (prep_scene(w[1]) || battle_scene(w[1]))) return nullptr;
        if (w==Words{"scene","act"}) {scene("ActSelection",false,false);return nullptr;}
        if (w==Words{"scene","suspended"}) {scene("ActSelection",true,false);return nullptr;}
        if (w==Words{"scene","start"}) {
            inspect::start_edge(true);
            scene("Map",false,false);
            inspect::start_edge(false);
            return nullptr;
        }
#endif
        if (w==Words{"status"} || w==Words{"sync","check"}) return nullptr;
        if (w==Words{"disconnect"}) { session_request_disconnect();return nullptr; }
        if (w==Words{"party","inspect"}) {
            out["party"]=Json::array();
            for (bool remote:{false,true}) for (int i=0;i<2;++i) {
                const auto& c=box().display_cat(remote,i);
                if (!c.key) continue;
                auto row=cat_details(c);
                row["owner"]=guest!=remote?"guest":"host";
                out["party"].push_back(row);
            }
            return nullptr;
        }
        if (!w.empty() && w[0]=="route") return vote(w);
        if (!w.empty() && w[0]=="launch" && w.size()<=2) {
            if (!in_classes || !agreed.run || started || trip().stage()!=Stage::Prep) return "not in prep";
            uint8_t act=agreed.act;
            if (w.size()==2) {
                act=1;
                while (act<=3 && w[1]!=acts[act]) ++act;
                if (act>3) return "unknown chapter";
            }
            if (!check_only) launch(act);
            return nullptr;
        }
        if (trip().stage()!=Stage::Local || box().together()) return "not in an editable home";
        if (w==Words{"cats","list"}) {
            out["cats"]=Json::array();
            for (auto& c:trip().home().cats) out["cats"].push_back(cat_details(c.cat));
            return nullptr;
        }
        if (w.size()==3 && w[0]=="cat" && w[1]=="inspect") {
            for (const auto& c:trip().home().cats) if (w[2]==std::to_string(c.cat.key)) {
                out["cat"]=cat_details(c.cat);
                return nullptr;
            }
            return "no eligible cat with that local id";
        }
        if (w==Words{"box","clear"}) return local_box(nullptr,0)?nullptr:"cannot clear box";
        if (w.size()>=3 && w[0]=="box" && w[1]=="add") {
            uint64_t ids[2]{};
            size_t count=0;
            for (auto& c:box().local().cats) if (c.key) ids[count++]=c.key;
            for (size_t i=2;i<w.size();++i) {
                if (count==2) return "box is full";
                uint64_t key=0;
                for (auto& c:trip().home().cats) if (w[i]==std::to_string(c.cat.key)) key=c.cat.key;
                if (!key || (count && ids[0]==key)) return "duplicate or ineligible cat";
                ids[count++]=key;
            }
            return check_only || local_box(ids,count)?nullptr:"box change rejected";
        }
        if (w==Words{"ready"}) {
            if (!box().fingerprint()) return "need four cats";
            if (check_only || box().local().ready) return nullptr;
            HousePrepMsg pm{};
            pm.count=2;
            for (int i=0;i<2;++i) pm.cats[i].cat_id=box().local().cats[i].key;
            return native_depart(pm)?nullptr:"departure rejected";
        }
        if (w==Words{"unready"}) {
            if (box().local().ready) cancel_ready();
            return nullptr;
        }
        return "unknown command or invalid arguments";
    }

    Json handle(const std::string& line) {
        Json out;
        const auto request=Json::parse(line);
        if (const char* error=execute(split(request.at("cmd")),out,request.at("check"))) out["error"]=error;
        tick();
        out["state"]=state();
        return out;
    }
};
}

int peer(bool guest,const std::string& profile,unsigned port) {
    using namespace fixture;
    WSADATA wsa{};
    CHECK(!WSAStartup(MAKEWORD(2,2),&wsa));
    Sim sim(guest);
    const auto in=GetStdHandle(STD_INPUT_HANDLE),out=GetStdHandle(STD_OUTPUT_HANDLE);
    const auto listening=sim.connect(profile,port);
    Reader reader;
    bool clean=true;
    try {
        if (!send_line(out,Json{{"port",listening}}.dump())) throw std::runtime_error("startup pipe");
        for (;;) {
            sim.tick();
            std::string line;
            if (reader.poll(in,line)) {
                if (!send_line(out,sim.handle(line).dump(-1,' ',false,Json::error_handler_t::replace))) break;
            }
            Sleep(2);
        }
    } catch (const std::exception& e) {
        if (std::string(e.what())!="peer pipe closed") {
            std::fprintf(stderr,"%s\n",e.what());
            clean=false;
        }
    }
    live_close();
    session_shutdown();
#ifdef MGMP_OBSERVER_FIXTURE
    // The synthetic ordinary slot is a canary for any lab redirection leak.
    if (mgmp::config().test_copy)
        CHECK(read_image(directory/"campaign01.sav")==home(900,10));
#endif
    WSACleanup();
    // init_fixtures({}) exclusively creates a new directory. No user path
    // or live account directory can be passed to this executable.
    CHECK(std::filesystem::equivalent(root.parent_path(),std::filesystem::temp_directory_path()) &&
          root.filename().string().rfind("mgmp-link-",0)==0);
    std::filesystem::remove_all(root);
    return clean?0:1;
}
}
