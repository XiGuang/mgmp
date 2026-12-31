// Two independent Win32 processes, TCP or simulated Steam, production transport,
// expedition pump and SQLite settlement. Simulate only native scene changes,
// the SaveSelection card and adventure outcome. No Steam account or live saves.
#include <winsock2.h>
#include "mgmp_net.h"
#include "mgmp_expedition.h"
#include "mgmp_config.h"
#include "mgmp_session.h"
#include "mgmp_savefile.h"
#include "mgmp_leave.h"
#include "mgmp_continuity.h"
#include "mgmp_addresses.h"
#include "mgmp_follow.h"
#include <set>
#include "progress_fixtures.h"
#include <fstream>
#include <cstdarg>

using namespace mgmp;
using namespace mgmp::expedition;
using namespace fixture;

namespace mgmp::expedition { extern uint64_t test_selection_clock_ms; }
namespace mgmp { extern uint64_t test_battle_id; }

namespace fixture {
extern Path root, directory, mirror;
extern unsigned map_writes;
void map_backup_busy(bool busy);
extern bool halted, missing_redirect;
void init_fixtures(const Path& existing={});
bool resume_card(int slot);
void enter_menu();
void scene(const char*,bool suspended=false,bool dying=false);
void launch_pause(bool paused=true,bool blocked=false,bool closing=false);
void launch_bag(bool closing);
void native_slot(int,bool);
void open_solo(int,bool);
void open_named(const char*);
extern int local_count;
extern bool at_home;
void live_close();
void live_open();
Bytes read_image(const Path&);
extern bool in_classes;
uint64_t local_account();
void write_image(const Path&,const Bytes&);
void choose_slot(int);
void choose_from_panel(unsigned slot, const Bytes& original);
bool click_slot(int);
void load_shared(int,const Bytes&);
Bytes load_staged(int,bool);
void send_save(ExpeditionOp,const Bytes&);
void check_reload(const Bytes&);
void quit_to_menu(bool guest);
uintptr_t setup_steam(bool guest,bool room,uintptr_t inherited);
void start_steam_host();
void join_steam_host();
void steam_callbacks();
void finish_steam();
void selection_faults(const std::string&);
void battle_faults();
int offer_count();
}

namespace {
Bytes sandbox;
int pings, checkpoints;
std::string selection_test;
std::string delivery_test;
bool skipped = false;
int offers_received;
int battle_step, peer_hashes;
constexpr uint8_t ping = MSG_PING;

void drain_game_messages() {
    NetMsg m{};
    while (net_poll(m)) {
        switch (m.type) {
            case MSG_CONTROL:
                CHECK(m.from==0 && battle_step==0 && m.control.battle_id==24);
                ++battle_step; break;
            case MSG_ACTION:
                CHECK(m.from==0 && m.action.battle_id==24 && m.action.actor==30);
                CHECK(battle_step>=2 && battle_step<=4);
                CHECK(m.action.type==(battle_step==4?3:2));
                ++battle_step; break;
            case MSG_HASH:
                CHECK(m.hash.battle_id==24 && m.hash.turn==peer_hashes && peer_hashes<2);
                if (m.from==0) {
                    CHECK(battle_step==(peer_hashes?5:1));
                    ++battle_step;
                    CHECK(net_send_hash(m.hash));
                }
                ++peer_hashes; break;
            case MSG_EXPEDITION:
                if (delivery_test=="lost_final_acks" && trip().stage()==Stage::Applied &&
                    m.expedition.op==Op::Delivered) { skipped=true; break; }
                if (!skipped && !delivery_test.empty()) {
                    const auto op=m.expedition.op;
                    if (delivery_test=="bad_summary" && op==Op::Prepared) {
                        m.expedition.hash^=1;
                        skipped=true;
                    } else if ((delivery_test=="lost_return" && op==Op::Return) ||
                               (delivery_test=="lost_prepared" && op==Op::Prepared) ||
                               (delivery_test=="lost_confirm" && op==Op::Confirm) ||
                               (delivery_test=="lost_receipt" && op==Op::Receipt) ||
                               (delivery_test=="lost_review" && op==Op::ReviewOpen) ||
                               (delivery_test=="lost_pick" && op==Op::Pick && !trip().guest()) ||
                               (delivery_test=="lost_delivery" && op==Op::Delivered && trip().guest()) ||
                               (delivery_test=="lost_approval" && op==Op::Approve && !trip().guest()) ||
                               (delivery_test=="lost_applied" && op==Op::Applied && !trip().guest())) {
                        skipped=true;
                        break;
                    }
                }
                if (m.expedition.op==Op::Offer) ++offers_received;
                receive(m.from,m.expedition);
                break;
            case MSG_SAVEFILE:
                if (!skipped && delivery_test=="lost_snapshot" && trip().stage()==Stage::Adventure) {
                    skipped=true;
                    break;
                }
                ++checkpoints; savefile_on_message(m.savefile); break;
            case MSG_ENTERNODE: follow_on_message(m.enter_node);break;
            case MSG_PING: ++pings; break;
            case MSG_HELLO: session_on_hello(m.from,m.hello); break;
            case MSG_PEERS: break;
            case kNetPeerDisconnected:
                interrupt("closed",false);
                break;
            default: CHECK(false);
        }
        net_msg_release(m);
    }
}
template<class F> void until(F ready) {
    const auto end=GetTickCount64()+8000;
    do {
        steam_callbacks();
        session_update();
        if (ready()) return;
        Sleep(1);
    } while(GetTickCount64()<end);
    std::fprintf(stderr,"Timeout at stage %d, state %d, pings %d: %s / %s\n",
                 int(trip().stage()),int(net_state()),pings,status(),session_status());
    std::exit(1);
}

uint16_t port() {
    SOCKET s=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
    CHECK(s!=INVALID_SOCKET);
    sockaddr_in address{};
    address.sin_family=AF_INET; address.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    CHECK(!bind(s,reinterpret_cast<sockaddr*>(&address),sizeof(address)));
    int n=sizeof(address);
    CHECK(!getsockname(s,reinterpret_cast<sockaddr*>(&address),&n));
    closesocket(s);
    return ntohs(address.sin_port);
}
// Shared mode keeps a local guest mirror. A catch-up (including over a
// replacement TCP socket) must not replace a loaded run. A fresh pick must.
void shared_campaign(bool guest, uint16_t reconnect_port) {
    const auto first=home(100,10), second=home(500,32), local=home(200,90);
    const auto slot=directory/"campaign01.sav";
    if (guest) write_image(slot,local);
    until([] { return session_ready(); });
    CHECK(!session_own_cats() && !trip().id() && net_peer_count()==2);
    if (guest) {
        CHECK(!click_slot(0));
        until([] { return savefile_has_pending(); });
        load_shared(0,first);
        CHECK(net_send(&ping,1));
        until([] { return pings==1; });
        CHECK(checkpoints==2 && !savefile_has_pending());
        if (reconnect_port) {
            session_request_disconnect();
            session_update();
            CHECK(!session_ready() && !net_active() && !strcmp(config().net_role,"off"));
            session_request_join("127.0.0.1",reconnect_port);
            until([] { return session_ready() && checkpoints==3; });
            CHECK(!savefile_has_pending());
        }
        CHECK(net_send(&ping,1));
        until([] { return savefile_has_pending(); });
        load_shared(1,second);
        CHECK(net_send(&ping,1));
        until([] { return pings==2; });
    } else {
        until([] { return pings==1; });
        savefile_catchup(1);
        CHECK(net_send(&ping,1));
        until([] { return pings==2; });
        write_image(directory/"steamcampaign02.sav",second);
        CHECK(click_slot(1));
        until([] { return pings==3; });
        CHECK(net_send(&ping,1));
    }
    Bytes current;
    OK(read_slot(slot,current));
    CHECK(current==(guest?local:first));
}

#include "expedition_cycle.inl"

bool from_solo(const std::string& mode) { return mode.rfind("box_solo",0)==0; }

// Drive the same queued intents as the menu. Each response doubles as a
// barrier so an immediate withdrawal cannot hide the first proposal from a
// slower peer. No sleeps or injected expedition packets are needed.
void choose_route(bool guest,bool mixed,bool cancel,bool drop) {
    using Phase=RoutePhase;
    auto wait_for=[](auto ready) {
        until([&] {
            CHECK(!in_classes && !private_map_pending() && trip().stage()!=Stage::Aborted);
            return ready(route_view());
        });
    };
    wait_for([](RouteView v){return v.phase==Phase::Editing;});
    const auto initial=route_view();
    CHECK(initial.active() && initial.run==trip().id() && initial.guest==guest);
    if (mixed) {
        CHECK(initial.local_mask==(guest?1:3) && initial.peer_mask==(guest?3:1));
        // Only the host has a chapter/difficulty picker. Reject both types
        // of unavailable choice on both sides, including guest suggestions.
        auto rejected=[&](uint8_t act,uint8_t difficulty) {
            request_route(act,difficulty);
            pump();
            const auto view=route_view();
            CHECK(view.phase==Phase::Editing && !view.round && !view.act &&
                  view.suggestion==initial.suggestion && !view.suggested_difficulty && !in_classes);
        };
        rejected(2,0);
        rejected(1,1);
        if (!guest) wait_for([](RouteView v){return v.suggestion==1 && !v.suggested_difficulty;});
        request_route(1,0);
        wait_for([](RouteView v){return v.phase==Phase::Proposed && v.act==1 && !v.difficulty;});
        if (guest) request_route(1,0);
        return;
    }
    CHECK(initial.local_mask==(guest?3:7) && initial.peer_mask==(guest?7:3));
    CHECK((initial.local_mask & initial.peer_mask)==3); // Lab is host-only
    if (guest) request_route(2,1);
    else {
        wait_for([](RouteView v){return v.suggestion==2 && v.suggested_difficulty==1;});
        request_route(2,1);
    }
    wait_for([](RouteView v){return v.phase==Phase::Proposed && v.act==2 && v.difficulty==1;});
    const auto first=route_view().round;
    CHECK(first);
    if (cancel || drop) {
        if (guest && drop) session_shutdown();
        else {
            if (guest) cancel_route();
            until([]{return trip().stage()==Stage::Aborted;});
        }
        CHECK(!route_view().active() && !in_classes && !private_map_pending() && !trip().launch_hash());
        return;
    }
    if (guest) {
        // Matching the guest's earlier suggestion does not grant consent.
        request_route(1,0);
    } else {
        wait_for([](RouteView v){return v.suggestion==1 && !v.suggested_difficulty;});
        withdraw_route();
        wait_for([](RouteView v){return v.phase==Phase::Editing;});
        request_route(2,0);
    }
    wait_for([&](RouteView v) {
        return v.phase==Phase::Proposed && v.round>first && v.act==2 && !v.difficulty;
    });
    if (guest) request_route(2,0);
}

void run_box(bool guest,const std::string& mode,bool prepare=false) {
    if (prepare) CHECK(!net_active() && !session_ready() && !savefile_local_selected());
    else {
        until([]{return session_ready();});
        CHECK(session_native_box() && trip().stage()==(from_solo(mode)?Stage::Local:Stage::Picking));
    }
    const bool lab=config().test_copy;
    const auto slot=guest && !lab ? 2:0;
    auto path=directory/(slot?"steamcampaign03.sav":"campaign01.sav");
    auto sentinel=path;
    const auto real=home(900,10);
    if (lab) path=root/"mgmp-lab"/std::to_wstring(local_account())/"campaign01.sav";
    if (lab && (prepare || !from_solo(mode))) {
        write_image(sentinel,real);
        if (prepare) CHECK(!click_slot(1) && !click_slot(0) && !savefile_redirect_load());
        CHECK(std::filesystem::create_directories(path.parent_path()));
    }
    const auto base=guest?200:100,day=guest?90:10;
    DB original(home(base,day));
    const bool route_case=mode.rfind("box_route",0)==0;
    const bool mixed=mode=="box_route_mixed";
    if (route_case && (!mixed || !guest)) {
        original.set("mapflag_DesertUnlocked",1);
        if (!guest && !mixed) original.set("mapflag_LabUnlocked",1);
    }
    // Both peers bring a newly arrived stray through native prep and return.
    if (mode=="box" || mode=="box_steam")
        original.file("house_state",room({1,2,3,4,5},guest?2:1));
    original.put_cat(1,cat(base+1,day-4));
    original.file("inventory_storage",bucket({gear("Keep"),gear(guest?"Boots":"Hat"),gear(guest?"Potion":"WaterBottle_Full")}));
    if (from_solo(mode)) seed_journal(original,guest?1:8,guest?35:88,guest?0:2);
    if (prepare || !from_solo(mode)) write_image(path,original.bytes());
    if (prepare) {
        if (lab) {
            missing_redirect=true;
            CHECK(!click_slot(0) && !savefile_redirect_load());
            missing_redirect=false;
        }
        open_solo(slot,lab);
        CHECK(allow_new_day() && !native_waiting() && !savefile_has_pending());
        CHECK(!lab || (path!=mirror && read_image(sentinel)==real));
        // Native changes before the invitation must survive attaching.
        sqlite3* db=nullptr;
        CHECK(sqlite3_open16(mirror.c_str(),&db)==SQLITE_OK);
        CHECK(sqlite3_exec(db,"UPDATE properties SET data=data+1 WHERE key='house_gold'",nullptr,nullptr,nullptr)==SQLITE_OK);
        CHECK(sqlite3_close(db)==SQLITE_OK);
        savefile_solo_pump(true);
        CHECK(!savefile_solo_issue() && read_image(mirror)==read_image(path));
        CHECK(DB(read_image(path)).value("house_gold")==base+1);
        if (lab) {
            // Resume a solo adventure without opening a socket. Keep both
            // the temporary map and the real slot separate from co-op.
            const auto saved=read_image(path);
            live_close();
            auto run=fixture::launch(saved,Keys{1,2,3,4});
            OK(check_solo(run));
            write_image(mirror,run);
            at_home=false;
            open_named(mirror.filename().string().c_str());
            savefile_solo_pump(true);
            CHECK(read_image(path)==run && !savefile_local_ready());
            live_close();
            open_solo(0,true);
            CHECK(read_image(mirror)==run && !savefile_local_ready());
            live_close();
            write_image(mirror,saved);
            at_home=true;
            open_named(mirror.filename().string().c_str());
            home_saved();
            CHECK(read_image(path)==saved && read_image(sentinel)==real);
        }
        // More than two cats and being away from home only disable lobby entry.
        for (int i=0;i<2;++i) {
            at_home=(i!=0);local_count=i?3:0;
            CHECK(!savefile_local_ready());
            session_request_host(port());session_update();
            CHECK(!net_active() && !session_own_cats() && allow_new_day());
        }
        at_home=true;local_count=2;
        CHECK(savefile_local_ready());
        session_request_host(port());session_update();
        CHECK(net_active());
        session_request_disconnect();session_update();
        CHECK(!net_active() && savefile_local_ready() && !native_waiting());
        return;
    }
    if (from_solo(mode)) {
        CHECK(trip().baseline()==read_image(mirror) && trip().home().gold==base+1);
        CHECK(!savefile_redirect_load() && !savefile_has_pending());
    } else native_slot(slot,lab);
    CHECK(trip().path()==path && !trip().in_sandbox());
    uint64_t ids[]={1,2};
    CHECK(local_box(ids,1));
    CHECK(!native_depart({}));
    CHECK(local_box(nullptr,0));
    // A new day and resource change after slot selection must not be lost.
    live_close();
    original.set("house_gold",base+5); original.set("current_day",day+1);
    const auto before=original.bytes();
    write_image(mirror,before);
    live_open();
    if (lab) { home_saved(); until([&]{return trip().baseline()==before;}); CHECK(read_image(path)==before); }
    CHECK(local_box(ids,2));
    until([]{return box().remote().cats[1].key!=0;});
    CHECK(box().remote().info[0].identity==uint64_t(guest?101:201));
    CHECK(box().remote().day==uint32_t(guest?11:91));
    HousePrepMsg request{};request.count=2;request.cats[0].cat_id=1;
    request.cats[1].cat_id=3;CHECK(!native_depart(request));
    request.cats[1].cat_id=2;
    if (mode=="box" || mode=="box_steam") {
        // A native home save can change the cat without changing either
        // seat. Poll the same IDs as the game would (fixture poll is inert).
        const auto& side=guest?box().local():box().remote();
        const auto initial=side.cats[0].record;
        const auto revision=side.revision;
        for (int step=1;step<=2;++step) {
            if (guest) {
                until([]{return box().remote().ready;});
                home_saved();
                CHECK(local_box(ids,2) && side.revision==revision+step-1 && box().remote().ready);
                DB changed(before);
                changed.put_cat(1,cat(base+1,day-4,0,0,"Boots"));
                changed.file("inventory_storage",bucket({gear("Keep"),gear("Potion")}));
                live_close();
                write_image(mirror,step==1?changed.bytes():before);
                live_open();
                home_saved();
                CHECK(local_box(ids,2));
            } else {
                CHECK(native_depart(request) && box().local().ready);
                until([&]{return side.revision>revision+step-1;});
            }
            CHECK(side.revision==revision+step && side.cats[0].key==1 && side.cats[1].key==2);
            CHECK(side.info[0].identity==201 && !box().local().ready && !box().remote().ready);
            Outfit slots;
            Details info;
            CHECK(describe(box().display_cat(!guest,0).record,info,&slots));
            if (step==1) CHECK(slots[2].name=="Boots");
            else CHECK(slots[2].empty() && side.cats[0].record==initial);
        }
    }
    if (!guest) {
        CHECK(native_depart(request));
        cancel_ready();pump();
        CHECK(!box().local().ready);
    } else until([]{return box().remote().revision>=4;});
    CHECK(native_depart(request));
    if (route_case) {
        const bool cancel=mode=="box_route_cancel";
        const bool drop=mode=="box_route_drop";
        choose_route(guest,mixed,cancel,drop);
        if (cancel || drop) {
            CHECK(read_image(path)==before);
            live_close();
            return;
        }
    }
    until([]{return in_classes || trip().stage()==Stage::Aborted;});
    if (route_case) {
        const auto agreed=route_view();
        CHECK(in_classes && agreed.phase==RoutePhase::Agreed && !agreed.active() &&
              agreed.act==(mixed?1:2) && !agreed.difficulty && agreed.run==trip().id());
    }
    if (mode=="box_abort" && !guest) {
        if (trip().stage()!=Stage::Aborted) until([]{return trip().stage()==Stage::Aborted;});
        CHECK(read_image(path)==before);live_close();return;
    }
    CHECK(trip().stage()==Stage::Prep && trip().baseline()==before && native_waiting());
    CHECK(mirror!=path && mirror!=sentinel);
    CHECK(!savefile_local_selected());
    if (mode=="box_abort") {
        if (guest) interrupt("disconnect during prep");
        until([]{return trip().stage()==Stage::Aborted;});
        CHECK(read_image(path)==before);live_close();return;
    }
    until([]{return box().equipment(true).count==2;});
    CHECK(!strcmp(box().equipment(true).cats[0].eq_summary,guest?"Hat":"Boots"));
    CHECK(box().equipment(true).focused_cat_id==2);
    // The start observer must leave both a live chapter picker and a gear
    // screen alone. Only the post-callback notification guards the map.
    const bool chapter_picker=route_case?(!mixed || !guest):guest;
    scene(chapter_picker?"ActSelection":"StorageItems");
    native_starting();
    CHECK(trip().stage()==Stage::Prep && !private_map_pending() && !waiting_for_peer_map());
    live_close();
    DB launch(before);
    const bool desert=(route_case && !mixed && mode!="box_route_wrong") || (mode=="box_mismatch" && guest);
    private_scene(launch,guest,desert?"desert.gon":"alley.gon");
    // Native start purses can differ. Only the host's is present in the
    // joint image and it must not be paid out as a second reward.
    const bool funded=mode=="box" || mode=="box_steam";
    launch.set("adventure_coins",guest?21:(funded?5:0));
    launch.set("adventure_food",guest?12:(funded?3:0));
    launch.file("inventory_storage",bucket({gear("Keep")}));
    const bool bonus=mode=="box_bonus" || mode=="box_bonus_steam";
    const bool guest_bonus=mode=="box_bonus_steam";
    Items host_bag{gear("WaterBottle_Full")},guest_bag{gear("Potion")};
    auto first=cat(base+1,day-4,1,0,guest?"Boots":"Hat");
    if (bonus) {
        auto& gifts=guest_bonus?guest_bag:host_bag;
        gifts.insert(gifts.end(),3,grant());
        if (guest==guest_bonus) first=with_passive(first,"Smash",1);
    }
    launch.file("inventory_backpack",bucket(guest?guest_bag:host_bag));
    launch.put_cat(1,first);
    write_image(mirror,launch.bytes());
    live_open();
    scene("Map");
    CHECK(!private_map_blocks_input());
    if (mode=="box_idle_pause" || mode=="box_idle_pause_steam") {
        // LAB-006: the scene name is present both before and after pressing
        // Escape on 25143593. Only the state of the underlying Map changes.
        launch_pause(true);
        CHECK(!leave_map_inventory_safe());
        launch_pause(false,true);
        CHECK(!leave_map_inventory_safe());
        launch_pause(false,false,true);
        CHECK(!leave_map_inventory_safe());
        launch_pause(false);
        CHECK(leave_map_inventory_safe());
    }
    native_started();
    CHECK(private_map_pending() && native_waiting());
    CHECK(private_map_blocks_input());
    if (mode=="box_intro_steam" || mode=="box_intro_host") {
        const bool early=guest==(mode=="box_intro_steam");
        const auto original_map=mirror;
        if (!early) {
            // Still in the intro. Do not let this peer publish its loadout yet.
            scene("Map",true);
            until([]{return box().packed(true);});
            CHECK(!box().packed(false));
            scene("Map");
            if (!guest) {
                // Once the guest kit is here the host can finish locally.
                // Hold incoming receipts by pumping without polling the link.
                for (int i=0;i<16 && !waiting_for_peer_map();++i) pump();
                CHECK(waiting_for_peer_map() && private_map_blocks_input());
            }
        } else {
            until([]{return box().packed(false);});
            launch_pause();
            CHECK(!private_map_blocks_input() && !leave_map_inventory_safe());
            launch_bag(false);
            CHECK(leave_map_equipment_open() && !private_map_blocks_input());
            if (guest) until([]{return trip().stage()==Stage::Loading;});
            else until([]{return box().packed(true);});
            for (int i=0;i<80;++i) {
                steam_callbacks();session_update();Sleep(1);
                CHECK(mirror==original_map && !savefile_switching() && native_waiting() && !waiting_for_peer_map());
            }
            // The map can resume before its inventory scene disappears.
            launch_bag(true);
            CHECK(!leave_map_equipment_open() && !leave_map_inventory_safe());
            for (int i=0;i<5;++i) {session_update();CHECK(mirror==original_map && !savefile_switching());}
            scene("Map");
            session_update();
            CHECK(private_map_blocks_input() && mirror==original_map && !savefile_switching());
        }
    }
    if (mode=="box_mismatch" || mode=="box_route_wrong") {
        // Even two matching native maps cannot override a different agreement.
        until([]{return trip().stage()==Stage::Aborted;});
        CHECK(!trip().launch_hash() && read_image(path)==before);
        live_close();
        expedition::reset();
        CHECK(private_map_pending() && native_waiting());
        session_shutdown();
        CHECK(private_map_pending() && native_waiting());
        native_slot_opened();
        CHECK(!private_map_pending() && !native_waiting());
        return;
    }
    until([]{return trip().stage()==Stage::Adventure;});
    CHECK(!private_map_blocks_input() && !waiting_for_peer_map());
    if (mode=="box_steam") {
        HashMsg hash{}; hash.battle_id=24;
        if (!guest) {
            net_steam_pump();
            battle_faults();
            ControlMsg c{}; c.battle_id=24;
            CHECK(net_send_control(c)); net_steam_pump();
            CHECK(net_send_hash(hash));
        }
        until([] { return peer_hashes==1; });
        if (!guest) {
            ActionMsg action{}; action.battle_id=24; action.actor=30; action.type=2;
            action.tx=5; action.ty=2; action.turn=1;
            // Identical decisions are legal. A resend must not add a third.
            CHECK(net_send_action(action) && net_send_action(action)); net_steam_pump();
            action.type=3;
            CHECK(net_send_action(action)); net_steam_pump();
            hash.turn=1;
            CHECK(net_send_hash(hash));
        }
        until([] { return peer_hashes==2; });
        CHECK(!guest || battle_step==6);
    }
    CHECK(!native_waiting() && trip().party().carried.size()==(bonus?7u:4u));
    const auto id=trip().id();
    auto common=read_image(mirror);
    live_close();
    CHECK(savefile_hash(common.data(),uint32_t(common.size()))==trip().launch_hash());
    DB shared(common);
    if (route_case) {
        const auto agreed=mixed?"alley.gon":"desert.gon";
        CHECK(box().kits()[0].route==agreed && box().kits()[1].route==agreed);
        Bytes expected(32,98);
        str(expected,agreed);
        map_start(expected);
        CHECK(shared.inventory("chapter_map")==expected); // host seed survives the merge
    }
    CHECK(shared.value("adventure_coins")== (funded?5:0));
    CHECK(shared.value("adventure_food")== (funded?3:0));
    CHECK(shared.inventory()==bucket({}));
    host_bag.insert(host_bag.end(),guest_bag.begin(),guest_bag.end());
    CHECK(shared.inventory("inventory_backpack")==bucket(host_bag));
    uint8_t owner=99;
    CHECK(trip().owner(9,owner) && owner==1 && trip().owner(1,owner) && owner==0);
    if (cycle_step==0) {
        live_open();
        cycle_depart(guest,path,before,common);
        return;
    }
    if (mode.rfind("box_inventory_wait",0)==0 || mode.rfind("box_event_wait",0)==0 || mode=="box_busy" || mode=="box_busy_steam" ||
        mode=="box_pause_map" || mode=="box_pause_map_drop" || mode=="box_disconnect" || mode=="box_failed" ||
        mode=="box_rng" || mode=="box_timeout" || mode=="box_moved") {
        checkpoint_edges(mode,guest,path,before,common);
        return;
    }
    if (!guest) {
        // The original potion disappeared at a node boundary. A later
        // identical potion is a new drop and must participate in the draft.
        InventoryMsg inv{};
        Items remaining{gear("WaterBottle_Half")};
        if (bonus) remaining.push_back(gear("Stick",2));
        Bytes empty(4),bag=bucket(remaining);
        for (int i=0;i<3;++i) {
            auto& bytes=i?empty:bag;
            inv.data[i]=bytes.data();inv.size[i]=uint32_t(bytes.size());
        }
        WornGear worn{};
        worn[2]=gear("Hat").hint();worn[12]=gear("Boots").hint();
        observe_inventory(inv,worn);
        shared.set("on_adventure",0);
        shared.set("house_gold",144+(funded?5:0));shared.set("house_food",138+(funded?3:0));
        if (from_solo(mode)) seed_journal(shared,9,47,3); // foreign NPC and furniture changes

        shared.file("house_state",room({1,2,9,10}));
        shared.file("inventory_backpack",bucket({}));
        shared.file("inventory_storage",bucket({gear("Boots",-1,3),gear("WaterBottle_Half"),gear("Potion"),bonus?gear("Stick",2):gear("PrizeB")}));
        shared.put_cat(1,cat(101,6,4,2,"NewSword"));
        shared.put_cat(9,cat(201,6,4,2,"NewHelm"));
        shared.put_cat(2,cat(102,8,2,32));
        shared.put_cat(10,cat(202,8,2,32));
        returning(true);
        send_save(Op::Return,shared.bytes());
    }
    until([]{return trip().stage()==Stage::Review;});
    CHECK(trip().result().gold==39 && trip().result().food==23);
    CHECK(trip().result().choices.size()==2 && trip().result().worn.size()==2);
    if (guest) {
        request_pick(1);pump();
        CHECK(awaiting_delivery() && !trip().picked() && trip().result().choices[1].owner==-1);
        request_pick(0); // a second click cannot overtake the missing receipt
    }
    until([]{return trip().picked()>=1;});
    if (!guest) request_pick(0);
    until([]{return !trip().drafting() && !awaiting_delivery();});
    CHECK(trip().result().choices[0].owner==0 && trip().result().choices[1].owner==1);
    request_approval();
    until([]{return ready_to_write();});
    if (mode=="box_change") {
        write_image(path,real);
        request_apply();pump();
        CHECK(trip().stage()==Stage::Review && status_is_error() && read_image(path)==real);
        return;
    }
    request_apply();
    if (mode=="box_unlock") {
        // Both writes have committed but the final delivery ACKs never arrive.
        // Check the last-resort offline UI with no replay of the reward.
        until([]{return trip().stage()==Stage::Applied && trip().remote_applied() && skipped;});
        CHECK(awaiting_delivery() && !ready_to_write());
        const auto paid=read_image(path);
        CHECK(read_image(trip().backup())==before);
        link_sync();
        if (guest) session_request_disconnect();
        until([]{return co::view().panel==Panel::Lost && !session_own_cats();});
        CHECK(co::view().slot==slot);
        enter_menu();
        co::request(Action::Close);session_update();
        CHECK(!click_slot(slot) && co::view().panel==Panel::Slot && co::view().paid && co::view().done);
        co::request(Action::Abandon);session_update();
        CHECK(co::view().panel==Panel::Slot);
        co::request(Action::ConfirmUnlock);session_update();
        CHECK(co::view().panel==Panel::Slot);
        for (int n=0;n<2;++n) {
            co::request(Action::Close);session_update();
            CHECK(co::view().panel==Panel::Finished && read_image(path)==paid);
            co::request(n?Action::ConfirmUnlock:Action::Back);session_update();
        }
        Journal verify;
        CHECK(co::view().panel==Panel::None && verify.open(path,slot)==Suspended::None &&
              click_slot(slot) && read_image(path)==paid);
        return;
    }
    until([]{return trip().stage()==Stage::Applied && trip().remote_applied() && !awaiting_delivery();});
    auto paid=read_image(path);
    CHECK(read_image(trip().backup())==before);
    CHECK(std::distance(std::filesystem::directory_iterator(path.parent_path()/"mgmp_returns"),
                        std::filesystem::directory_iterator{})==4);
    if (mode=="box_lost_ack" && guest) CHECK(skipped);
    DB result(paid);
    CHECK(result.value("house_gold")==base+44 && result.value("current_day")==day+1);
    CHECK(result.value("house_food")==base+9+23);
    CHECK(result.inventory()==bucket({gear("Keep"),guest?gear("Boots",-1,3):gear("WaterBottle_Half"),
                                      (guest && bonus)?gear("Stick",2):gear(guest?"PrizeB":"Potion")}));
    CHECK(result.record(2)==original.record(2));
    if (from_solo(mode)) {
        const auto& progress=trip().result().permanent;
        CHECK(progress.milestones.size()==1 && progress.milestones.front()=="clear alley");
        CHECK(result.value("sfunlockcounter_boss_unlock_queenhippo")== (guest?1:3));
        CHECK(result.value("sfunlockcounter_song_unlock_alley")== (guest?2:9));
        CHECK(result.value("NPCRSTRACKER_personal")== (guest?35:88));
        CHECK(result.inventory("private_furniture")==original.inventory("private_furniture"));
        CHECK(progress.unlocks.empty()==guest);
        const auto journal=result.inventory("npc_progress");
        CHECK(journal.at(10)==(guest?35:88) && journal.back()==(guest?35:88));
    }
    CHECK(result.record(1)==cat(base+1,day-4,4,2,guest?"NewHelm":"NewSword"));
    back_home();
    until([&]{return trip().stage()==Stage::Local && trip().id()!=id;});
    if (route_case) CHECK(route_view().phase==RoutePhase::Off);
    CHECK(!box().local().ready && !box().remote().ready && read_image(mirror)==paid);
    CHECK(savefile_local_ready());
    if (from_solo(mode)) {
        // Complete the two-sided return barrier before intentionally
        // leaving. The same loaded save can then continue as single-player.
        for (int i=0;i<24;++i) { session_update();Sleep(2); }
        session_request_disconnect();session_update();
        CHECK(!net_active() && !native_waiting() && allow_new_day() && savefile_local_ready());
        CHECK(read_image(path)==paid && read_image(mirror)==paid);
    }
    live_close();
    if (lab) CHECK(read_image(sentinel)==real);
    Sleep(50);
}

void run(bool guest,const std::string& mode) {
    until([] { return session_ready(); });
    CHECK(net_peer_count()==2 && net_self()==(guest?1:0));
    CHECK(trip().id() && trip().stage()==Stage::Picking);
    const auto before=guest ? home(200,90) : home(100,10);
    const bool lab=config().test_copy;
    auto path=directory/(guest?"steamcampaign03.sav":"campaign01.sav");
    const int slot=guest && !lab ? 2 : 0;
    const auto sentinel=directory/"campaign01.sav";
    const auto real=home(900,28);
    if (lab) {
        write_image(sentinel,real);
        CHECK(!click_slot(1) && !click_slot(2));
        choose_slot(0);
        CHECK(trip().slot()==-1 && trip().path().empty());
        path=root/"mgmp-lab"/std::to_wstring(local_account())/"campaign01.sav";
        CHECK(std::filesystem::create_directories(path.parent_path()));
        savefile_refresh_slots();
    }
    write_image(path,before);
    CHECK(net_link_active(guest?kHostPeer:1));
    if (mode=="guest_drop") {
        if (guest) {
            until([] { return pings==1; });
            session_request_disconnect();
            session_update();
            CHECK(!net_active() && !session_ready());
        } else {
            CHECK(net_send(&ping,1));
            until([] { return trip().stage()==Stage::Aborted && net_peer_count()==1; });
            // A TCP host still has a listener, but no playable partner.
            CHECK(net_active() && !session_ready() && !net_link_active(1));
            CHECK(!click_slot(slot));
            request_apply(); pump();
        }
        Bytes actual;
        OK(read_slot(path,actual));
        CHECK(actual==before && !std::filesystem::exists(directory/"mgmp_backups"));
        return;
    }
    if (mode=="slot_panel") choose_from_panel(slot,before);
    else choose_slot(slot);
    CHECK(trip().path()==path);
    if (mode=="stage_fail" && guest) {
        // An unrelated file at the generated name is never overwritten.
        char name[16]{};
        CHECK(stage_mirror(path,trip().id(),before,name));
    }
    CHECK(trip().home().cats.size()==2);
    toggle(0);
    request_lock();
    pump();
    CHECK(trip().stage()==Stage::Picking);
    toggle(0); toggle(0); toggle(1);
    if (selection_test=="slow_selection") {
        // Both peers must be ready before simulating ten minutes of
        // waiting. Do not race Cancel against the guest's WELCOME.
        if (guest) {
            CHECK(net_send(&ping,1));
            until([] { return trip().stage()==Stage::Aborted; });
        } else {
            until([] { return pings==1; });
            pings=0;
        }
    }
    if (!guest && selection_test=="lost_selection_ack") {
        // Keep choosing after receiving the first offer. Only an identical
        // second offer can be acknowledged again, without assembly.
        until([] { return offers_received==2; });
        CHECK(trip().remote_locked() && trip().stage()==Stage::Picking);
    }
    request_lock();
    if (selection_test=="selection_timeout" || selection_test=="slow_selection") {
        if (guest && selection_test=="selection_timeout") {
            for (int i=1; i<=8; ++i) {
                until([=] { return offer_count()==i; });
                CHECK(trip().stage()==Stage::Locked && !trip().offer_acknowledged());
                test_selection_clock_ms+=4000;
            }
        }
        if (!guest && selection_test=="slow_selection") {
            pump();
            CHECK(trip().stage()==Stage::Locked);
            test_selection_clock_ms+=600000;
        }
        until([] { return trip().stage()==Stage::Aborted; });
        CHECK(!checkpoints && !savefile_has_pending() && !trip().can_apply());
        Bytes after;
        request_apply(); pump();
        OK(read_slot(path,after));
        CHECK(after==before && !std::filesystem::exists(directory/"mgmp_backups"));
        CHECK(net_send(&ping,1));
        until([] { return pings==1; });
        net_steam_pump();
        return;
    }
    const bool late = guest && (mode=="slow_guest" || mode=="early_return");
    if (mode!="stage_fail") {
        until([] { return trip().stage()==Stage::House; });
        if (late) {
            // Pause the native slot tick, but keep servicing the real
            // transport as if this client's menu were slower than the host.
            CHECK(net_send(&ping,1));
            until([] { return checkpoints==2; });
            CHECK(!savefile_has_pending() && !savefile_write_pending_coop());
            CHECK(net_send(&ping,1));
            until([] { return trip().stage()==Stage::Adventure; });
            if (mode=="early_return") CHECK(net_send(&ping,1));
        }
        if (mode=="early_return" && guest) {
            until([] { return trip().stage()==Stage::Aborted; });
            CHECK(!savefile_has_pending() && !savefile_redirect_load());
            request_apply(); pump();
            Bytes current;
            OK(read_slot(path,current));
            CHECK(current==before && !std::filesystem::exists(directory/"mgmp_backups"));
            CHECK(net_send(&ping,1));
            until([] { return pings==1; });
            return;
        }
        sandbox=load_staged(slot,guest && mode=="changed_mirror");
    }
    if (mode=="stage_fail" || mode=="changed_mirror") {
        until([] { return trip().stage()==Stage::Aborted; });
        CHECK(!savefile_has_pending() && !savefile_redirect_load());
        Bytes current;
        OK(read_slot(path,current));
        CHECK(current==before);
        if (guest) CHECK(net_send(&ping,1));
        else { until([] { return pings==1; }); CHECK(net_send(&ping,1)); }
        if (guest) until([] { return pings==1; });
        return;
    }
    CHECK(sandbox.size() && trip().party().identities[2]==201);
    uint8_t owner=kNoPeer;
    CHECK(trip().owner(2,owner) && owner==0 && trip().owner(10,owner) && owner==1);
    CHECK(!trip().owner(8,owner));
    DB prep(sandbox);
    CHECK(prep.value("keep_me")==110);
    prep.set("keep_me",111);
    if (late) {
        CHECK(checkpoints==3 && trip().stage()==Stage::Adventure);
        check_reload(launch(sandbox,{10,1,9,2}));
        CHECK(net_send(&ping,1));
    } else if (guest) {
        CHECK(net_send(&ping,1));
        until([] { return savefile_has_pending(); });
        CHECK(trip().stage()==Stage::House);
        check_reload(prep.bytes());
        CHECK(net_send(&ping,1));
        until([] { return trip().stage()==Stage::Adventure; });
        if (mode=="guest_quit") quit_to_menu(true);
        else check_reload(launch(sandbox,{10,1,9,2}));
        CHECK(net_send(&ping,1));
    } else {
        until([] { return pings==1; });
        send_save(Op::Sync,prep.bytes());
        until([] { return pings==2; });
        send_save(Op::Launch,launch(sandbox,{10,1,9,2}));
        until([] { return pings==3; });
    }
    Bytes current;
    request_apply(); // never valid mid-run
    pump();
    OK(read_slot(path,current));
    CHECK(current==before);
    if (mode=="early_return") {
        CHECK(!guest);
        returning(true);
        send_save(Op::Return,finish(sandbox));
        until([] { return trip().stage()==Stage::Aborted && pings==4; });
        OK(read_slot(path,current));
        CHECK(current==before && !std::filesystem::exists(directory/"mgmp_backups"));
        CHECK(net_send(&ping,1));
        return;
    }
    if (mode=="guest_quit") {
        until([] { return trip().stage()==Stage::Aborted; });
        CHECK(!session_ready() && !savefile_has_pending());
        if (!guest) CHECK(net_send(&ping,1));
        else until([] { return pings==1; });
        return;
    }
    const bool one_save=mode=="host_saved" || mode=="guest_saved";
    if (mode=="success" || mode=="drop_review" || mode=="slot_changed" ||
        mode=="drop_draft" || mode=="wrong_turn" || mode=="no_loot" ||
        mode=="slot_panel" || mode=="host_quit" || mode=="slow_guest" || one_save) {
        DB back(finish(sandbox));
        if (mode!="no_loot") {
            back.file("inventory_storage",bucket({gear("First"),gear("Second"),gear("Third")}));
            back.file("inventory_backpack",bucket({gear("AutoStored")}));
            // Native return moved this survivor's gear into a bucket.
            back.put_cat(9,cat(201,6,6,2));
        }
        const auto returned=back.bytes();
        if (!guest) {
            auto record=cat(201,6,6,0,"AutoStored");
            CatDataMsg raw{};
            memcpy(&raw.size,record.data(),4);
            raw.data=record.data()+record.size()-raw.size;
            remember_worn(2,raw);
            returning(true);
            send_save(Op::Return,returned);
        }
        if (delivery_test=="bad_summary") {
            until([] { return trip().stage()==Stage::Aborted; });
            CHECK(!ready_to_write() && !std::filesystem::exists(directory/"mgmp_backups"));
            OK(read_slot(path,current)); CHECK(current==before);
            // net_send only enqueues. The guest must see the host's reply
            // before it shuts down its sender thread.
            if (guest) {
                CHECK(net_send(&ping,1));
                until([] { return pings==1; });
            } else {
                CHECK(skipped);
                until([] { return pings==4; });
                CHECK(net_send(&ping,1));
            }
            return;
        }
        until([] { return trip().stage()==Stage::Review; });
        CHECK(!allow_new_day());
        if (guest) check_reload(returned);
        else CHECK(!can_publish());
        OK(read_slot(path,current));
        CHECK(current==before);
        request_apply(); pump();
        CHECK(!trip().can_apply() && !std::filesystem::exists(directory/"mgmp_backups"));
        if (mode!="no_loot") {
            CHECK(trip().drafting() && trip().result().choices.size()==3);
            CHECK(trip().result().worn.size()==2 && trip().result().updated.empty());
            request_approval(); pump();
            CHECK(!trip().approved());
            if (mode=="wrong_turn") {
                if (guest) CHECK(net_send(&ping,1));
                else {
                    // Both peers must have observed ReviewOpen before we
                    // inject an invalid pick into the ordered stream.
                    until([] { return pings==4; });
                    ExpeditionMsg bad{};
                    bad.run=trip().id(); bad.op=Op::Pick; bad.hash=1;
                    CHECK(net_send_expedition(bad));
                }
                until([] { return trip().stage()==Stage::Aborted; });
                OK(read_slot(path,current));
                CHECK(current==before && !std::filesystem::exists(directory/"mgmp_backups"));
                if (guest) until([] { return pings==1; });
                else CHECK(net_send(&ping,1));
                return;
            }
            if (guest) { request_pick(2); request_pick(0); pump(); }
            until([] { return trip().picked()>=1; });
            CHECK(trip().result().choices[2].owner==1);
            if (mode=="drop_draft") {
                if (!guest) session_request_disconnect();
                until([] { return net_role()==NetRole::None; });
                OK(read_slot(path,current));
                CHECK(current==before && !std::filesystem::exists(directory/"mgmp_backups"));
                return;
            }
            if (!guest) {
                CHECK(trip().my_turn());
                request_pick(2); pump(); // already claimed
                CHECK(trip().my_turn());
                request_pick(0); pump();
            }
            until([] { return trip().picked()>=2; });
            if (guest) { request_pick(1); pump(); }
            until([] { return !trip().drafting(); });
            CHECK(trip().picked()==3 && trip().result().choices[0].owner==0 &&
                  trip().result().choices[1].owner==1 && trip().result().choices[2].owner==1);
        }
        CHECK(!trip().result().updated.empty());
        if (guest) {
            request_approval(); pump();
            request_apply(); pump();
            CHECK(trip().stage()==Stage::Review && trip().approved());
        } else until([] { return trip().remote_approved(); });
        if (mode=="host_quit") {
            if (guest) CHECK(net_send(&ping,1));
            else {
                until([] { return pings==4; });
                quit_to_menu(false);
            }
            until([] { return trip().stage()==Stage::Aborted; });
            request_apply(); pump();
            OK(read_slot(path,current));
            CHECK(current==before && !std::filesystem::exists(directory/"mgmp_backups"));
            if (!guest) CHECK(net_send(&ping,1));
            else until([] { return pings==1; });
            return;
        }
        if (mode!="drop_review") {
            request_approval(); pump();
            until([] { return ready_to_write(); });
        }
        if (one_save) {
            if (guest == (mode=="guest_saved")) {
                request_apply(); pump();
                CHECK(trip().stage()==Stage::Applied && std::filesystem::exists(trip().backup()));
                const Bytes saved=trip().result().updated;
                CHECK(saved!=before);
                // The other end exits after observing the receipt. A local
                // write must survive, with no active invitation to reconnect.
                if (guest) {
                    until([] { return net_role()==NetRole::None; });
                    CHECK(strstr(session_status(),"after saving locally"));
                } else {
                    until([] { return net_peer_count()==1; });
                    CHECK(trip().stage()==Stage::Applied && !trip().remote_applied());
                }
                CHECK(!session_ready());
                request_apply(); pump();
                OK(read_slot(path,current));
                CHECK(current==saved);
            } else {
                until([] { return trip().remote_applied(); });
                CHECK(trip().stage()==Stage::Review);
                session_request_disconnect();
                session_update();
                CHECK(!net_active() && !session_ready());
                request_apply(); pump();
                OK(read_slot(path,current));
                CHECK(current==before && !std::filesystem::exists(directory/"mgmp_backups"));
            }
            return;
        }
        if (mode=="drop_review") {
            if (guest) CHECK(net_send(&ping,1));
            else {
                until([] { return pings==4; });
                session_request_disconnect();
            }
            until([] { return !session_request_pending() && net_role()==NetRole::None; });
            if (guest) CHECK(strstr(session_status(),"Original preserved"));
            request_apply(); pump();
            OK(read_slot(path,current));
            CHECK(current==before && !std::filesystem::exists(directory/"mgmp_backups"));
            return;
        }
        if (mode=="slot_changed") {
            const auto newer=home(222,35);
            write_image(path,newer);
            request_apply(); pump();
            CHECK(trip().stage()==Stage::Review && status_is_error());
            OK(read_slot(path,current));
            CHECK(current==newer);
            if (guest) { CHECK(net_send(&ping,1)); until([] { return pings==1; }); }
            else { until([] { return pings==4; }); CHECK(net_send(&ping,1)); }
            return;
        }
        request_apply(); pump();
        CHECK(trip().stage()==Stage::Applied);
        until([] { return trip().remote_applied() && !awaiting_delivery(); });
        if (!delivery_test.empty()) {
            bool guest_loss=delivery_test=="lost_return" || delivery_test=="lost_snapshot" ||
                delivery_test=="lost_confirm" || delivery_test=="lost_review" ||
                delivery_test=="lost_delivery";
            CHECK(skipped==(guest==guest_loss));
        }
        request_apply(); pump();
        OK(read_slot(path,current));
        DB db(current);
        CHECK(db.value("house_gold")== (guest?207:107));
        CHECK(db.value("house_food")== (guest?218:118));
        if (mode=="no_loot") {
            CHECK(db.record(1)==(guest?cat(201,86,6,2,"OtherItem"):cat(101,6,4,2,"RunItem")));
            CHECK(db.inventory()==bucket({gear("Original")}));
        } else {
            CHECK(db.record(1)==(guest?cat(201,86,6,2,"Original"):cat(101,6,4,2,"RunItem")));
            CHECK(db.inventory()==(guest?bucket({gear("AutoStored"),gear("Second"),gear("Third")})
                                       :bucket({gear("Original"),gear("First")})));
        }
        CHECK(db.record(2)==DB(before).record(2));
        CHECK(std::filesystem::exists(trip().backup()));
        if (lab) {
            CHECK(trip().backup().parent_path()==path.parent_path()/"mgmp_backups");
            OK(read_slot(sentinel,current));
            CHECK(current==real && !std::filesystem::exists(directory/"mgmp_backups"));
        }
        if (guest) CHECK(net_send(&ping,1));
        else until([] { return pings==4; });
    } else {
        if (!guest) {
            if (mode=="drop") session_request_disconnect();
            if (mode=="fail") returning(false);
            if (mode=="halt") halted=true;
        }
        if (mode=="drop") {
            until([] { return net_role()==NetRole::None && !session_request_pending(); });
            CHECK(!strcmp(config().net_role,"off") && !session_own_cats());
            CHECK(savefile_on_slot_click(nullptr,slot));
        } else until([] { return trip().stage()==Stage::Aborted; });
        CHECK(!session_ready());
        request_apply(); pump();
        OK(read_slot(path,current));
        CHECK(current==before && !std::filesystem::exists(trip().backup()));
        if (mode!="drop") {
            if (guest) CHECK(net_send(&ping,1));
            else until([] { return pings==4; });
        }
    }
    if (guest && mode!="drop") {
        // Let the real sender thread flush before process shutdown.
        until([] { return pings==1; });
    }
    if (!guest && mode!="drop") CHECK(net_send(&ping,1));
}
} // namespace

// On one TCP resume, force the guest's Auth into the host queue before the
// HELLO handler returns. Its first two entries were HELLO and the local roster.
static thread_local bool wait_for_resume_auth = false;
namespace mgmp {
void lockstep_pump() { drain_game_messages(); }
void log_line(const char*,const char* fmt,...) {
    if (wait_for_resume_auth && !strcmp(fmt,"handshake complete -- %s")) {
        wait_for_resume_auth = false;
        const auto deadline = GetTickCount64()+3000;
        while (net_stats().received < 3 && GetTickCount64() < deadline) Sleep(1);
        CHECK(net_stats().received >= 3);
    }
    va_list args; va_start(args,fmt); std::vprintf(fmt,args); va_end(args);
    std::puts("");
}
} // namespace mgmp

static void remove_fixture_root() {
    CHECK(std::filesystem::equivalent(root.parent_path(),std::filesystem::temp_directory_path()) &&
          root.filename().string().rfind("mgmp-link-",0)==0);
    std::filesystem::remove_all(root);
}

int main(int argc, char** argv) {
    WSADATA wsa{};
    CHECK(!WSAStartup(MAKEWORD(2,2),&wsa));
    const bool guest=argc==3;
    CHECK(guest || argc==2);
    std::string mode=argv[1];
    if (mode=="configured_tcp") {
        // Receive the same startup config as the menu probe. The game boundary
        // (including its resource index) stays in the temporary fixture.
        init_fixtures();
        config_load(std::filesystem::current_path().c_str());
        const auto& cfg=config();
        CHECK(cfg.test_copy && cfg.net_loopback_only && cfg.net_native_box && cfg.net_own_cats);
        CHECK(!strcmp(cfg.net_addr,"127.0.0.1") && !strcmp(cfg.net_role,guest?"client":"host"));
        savefile_set_base(0);
        leave_set_base(0);
        CHECK(session_start());
        bool connect_peer=guest;
        if (!guest) {
            until([] { return net_state()==NetState::Listening; });
            std::puts("HOST_LISTENING");
            std::fflush(stdout);
            // The supervisor must verify our listener before launching the guest.
            // Start the handshake deadline only after that independent OS query.
            const int signal=std::getchar();
            CHECK(signal=='g' || signal=='q');
            connect_peer=signal=='g';
        }
        if (connect_peer) {
            until([&] { return session_ready() && net_peer_count()==2 && net_link_active(guest?0:1); });
            CHECK(session_native_box() && trip().stage()==Stage::Picking && trip().id());
            CHECK(net_self()==(guest?1:0) && net_role()==(guest?NetRole::Client:NetRole::Host));
            std::printf("TCP_READY %s %llu\n",cfg.net_role,(unsigned long long)trip().id());
            std::fflush(stdout);
            // Keep both connections alive until the supervisor compares the IDs.
            CHECK(std::getchar()=='q');
        }
        session_shutdown();
        CHECK(!session_ready() && !net_active());
        remove_fixture_root();
        WSACleanup();
        return 0;
    }
    if (mode=="cycle_tcp" || mode=="cycle_steam" || mode=="cycle_lab")
        return cycle_supervisor(mode!="cycle_tcp",mode=="cycle_lab");
    const bool cycle=mode.rfind("box_cycle",0)==0;
    if (cycle) {
        CHECK(mode.size()==11 && mode[9]>='0' && mode[9]<='5');
        cycle_step=mode[9]-'0';
        cycle_guest=guest;
    }
    const bool cycle_lab=cycle && mode.back()=='l';
    const bool cycle_steam=cycle_lab || (cycle && mode.back()=='s');
    wait_for_resume_auth = cycle_step==2 && !cycle_steam && !guest;
    const bool shared=mode.rfind("shared_",0)==0;
    const bool selection=mode=="lost_selection" || mode=="lost_selection_ack" ||
                         mode=="selection_timeout" || mode=="slow_selection";
    if (selection) { selection_test=mode; selection_faults(mode); }
    const bool steam_loss=mode.rfind("steam_lost_",0)==0;
    if (steam_loss) delivery_test=mode.substr(6);
    if (mode=="box_lost_ack") delivery_test="lost_delivery";
    if (mode=="box_unlock") delivery_test="lost_final_acks";
    const bool room=(cycle_steam && cycle_step%2==0) || mode=="steam_code" || mode=="shared_code" || mode=="box_solo_code" || selection || steam_loss;
    const bool lab_solo=cycle_lab || mode=="box_solo_lab" || mode=="box_solo_code";
    const bool native=mode.rfind("box",0)==0;
    const bool steam_mode=cycle_steam || room || lab_solo || mode=="box_idle_pause_steam" ||
        mode=="box_route_steam" || mode=="box_intro_steam" || mode=="box_bonus_steam" || mode=="box_lab" || mode=="box_steam" || mode=="box_busy_steam" || mode=="box_inventory_wait_steam" || mode=="box_event_wait_steam" || mode=="steam_invite" || mode=="shared_invite" || mode=="lab_copy";
    if (!steam_mode && (mode.rfind("lost_",0)==0 || mode=="bad_summary")) delivery_test=mode;
    const auto mapping=steam_mode ? setup_steam(guest,room,
                                       guest?std::strtoull(argv[2],nullptr,10):0) : 0;
    if (cycle) {
        const auto cwd=std::filesystem::current_path();
        CHECK(std::filesystem::equivalent(cwd.parent_path(),std::filesystem::temp_directory_path()) &&
              cwd.filename().string().rfind("mgmp-cycle-",0)==0);
        init_fixtures(cwd/(guest?"guest":"host"));
    } else init_fixtures();
    if (mode=="lab_copy")
        std::ofstream(root/"mgmp.json") << R"({"net":{"native_box":false,"loopback_only":true},"debug":{"test_copy":true}})";
    if (native)
        std::ofstream(root/"mgmp.json") << R"({"net":{"own_cats":true,"loopback_only":true},"debug":{"test_copy":)"
            << ((lab_solo || mode=="box_lab")?"true":"false") << "}}";
    config_load(root.c_str());
    CHECK(config().test_copy==(lab_solo || mode=="lab_copy" || mode=="box_lab"));
    savefile_set_base(0);
    leave_set_base(0);
    CHECK(config().net_loopback_only && !session_start() && session_wants_own_cats());
    if (shared) session_set_own_cats(false);
    if (cycle_step>0) choose_resume(guest,steam_mode);
    if (from_solo(mode)) run_box(guest,mode,true);
    PROCESS_INFORMATION proc{};
    if (!guest && mode=="missing_redirect") {
        missing_redirect=true;
        session_request_host(port());
        session_update();
        CHECK(!net_active() && !session_own_cats() && !strcmp(config().net_role,"off"));
        CHECK(strstr(session_status(),"Required save hooks") && savefile_on_slot_click(nullptr,0));
        missing_redirect=false;
    }
    if (guest && steam_mode) {
        join_steam_host();
        if (room) {
            until([] { return !session_request_pending() && net_role()==NetRole::None; });
            CHECK(strstr(session_status(),"declined") && !strcmp(config().net_role,"off"));
            CHECK(!session_ready() && trip().stage()==Stage::Off);
            join_steam_host();
        }
    } else if (guest) {
        const auto p=uint16_t(std::atoi(argv[2]));
        if (mode=="mismatch") {
            session_set_own_cats(false);
            session_request_join("127.0.0.1",p);
            until([] { return net_role()==NetRole::None && !session_request_pending(); });
            CHECK(strstr(session_status(),"Own cats") && !strcmp(config().net_role,"off"));
            CHECK(savefile_on_slot_click(nullptr,2));
            session_set_own_cats(true);
        }
        session_request_join("127.0.0.1",p);
    } else {
        auto p=steam_mode?0:port();
        if (steam_mode) start_steam_host();
        else { session_request_host(p); session_update(); }
        CHECK(net_active() && session_own_cats()!=shared);
        if (shared) {
            // Slot picked before anyone connects must survive go_ready.
            write_image(directory/"campaign01.sav",home(100,10));
            CHECK(click_slot(0));
        }
        wchar_t self[MAX_PATH]{}, cmd[2*MAX_PATH]{};
        CHECK(GetModuleFileNameW(nullptr,self,MAX_PATH));
        swprintf_s(cmd,L"\"%ls\" %hs %llu",self,argv[1],uint64_t(steam_mode?mapping:p));
        STARTUPINFOW si{}; si.cb=sizeof(si);
        si.dwFlags=STARTF_USESTDHANDLES;
        si.hStdOutput=GetStdHandle(STD_OUTPUT_HANDLE);
        si.hStdError=GetStdHandle(STD_ERROR_HANDLE);
        si.hStdInput=GetStdHandle(STD_INPUT_HANDLE);
        CHECK(CreateProcessW(self,cmd,nullptr,nullptr,TRUE,CREATE_NO_WINDOW,nullptr,nullptr,&si,&proc));
        CloseHandle(proc.hThread);
    }
    if (cycle_step>0) cycle_resume(guest,steam_mode);
    else if (native) run_box(guest,mode);
    else if (shared) shared_campaign(guest,guest && !steam_mode?uint16_t(std::atoi(argv[2])):0);
    else run(guest,(mode=="mismatch" || mode=="missing_redirect" || steam_mode || !delivery_test.empty())?"success":mode);
    CHECK(!wait_for_resume_auth);
    if (steam_mode) net_steam_pump();
    if (!guest) {
        CHECK(WaitForSingleObject(proc.hProcess,12000)==WAIT_OBJECT_0);
        DWORD exitcode=1;
        CHECK(GetExitCodeProcess(proc.hProcess,&exitcode) && exitcode==0);
        CloseHandle(proc.hProcess);
    }
    if (cycle_lab) CHECK(read_image(directory/"campaign01.sav")==home(900,10));
    if (cycle && cycle_step>0 && cycle_step<5) {
        finish_steam();
        std::fflush(nullptr);
        std::_Exit(0); // deliberately no orderly session or journal teardown
    }
    if (steam_mode) {
        session_request_disconnect();
        session_update();
    }
    session_shutdown();
    finish_steam();
    CHECK(!strcmp(config().net_role,"off") && !session_own_cats());
    if (!cycle) remove_fixture_root();
    WSACleanup();
    std::printf("Two-process expedition %s passed\n",mode.c_str());
}
