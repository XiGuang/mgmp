// Included from test_expedition_link.cpp to share the two-process fixture.
// No campaign path comes from the caller. The supervisor exclusively owns
// its generated temp tree. Every phase starts two NEW Windows processes.
int cycle_step=-1;
bool cycle_guest=false;
namespace co=mgmp::continuity;
using co::Action;
using co::Panel;
int cycle_supervisor(bool steam,bool lab) {
    auto group=std::filesystem::temp_directory_path()/("mgmp-cycle-"+std::to_string(GetCurrentProcessId())+
                 "-"+std::to_string(GetTickCount64()));
    CHECK(std::filesystem::create_directory(group));
    wchar_t self[MAX_PATH]{};
    CHECK(GetModuleFileNameW(nullptr,self,MAX_PATH));
    for (int i=0;i<6;++i) {
        wchar_t cmd[2*MAX_PATH]{};
        swprintf_s(cmd,L"\"%ls\" box_cycle%d%c",self,i,lab?L'l':steam?L's':L't');
        STARTUPINFOW si{};si.cb=sizeof si;si.dwFlags=STARTF_USESTDHANDLES;
        si.hStdOutput=GetStdHandle(STD_OUTPUT_HANDLE);si.hStdError=GetStdHandle(STD_ERROR_HANDLE);
        si.hStdInput=GetStdHandle(STD_INPUT_HANDLE);
        PROCESS_INFORMATION proc{};
        printf("cycle %d launching a fresh pair (%s)\n",i,steam?"STEAM MOCK":"TCP");
        fflush(stdout);
        CHECK(CreateProcessW(self,cmd,nullptr,nullptr,TRUE,CREATE_NO_WINDOW,nullptr,group.c_str(),&si,&proc));
        CloseHandle(proc.hThread);
        CHECK(WaitForSingleObject(proc.hProcess,35000)==WAIT_OBJECT_0);
        DWORD rc=1;
        CHECK(GetExitCodeProcess(proc.hProcess,&rc));
        CloseHandle(proc.hProcess);
        if (rc) {
            fprintf(stderr,"cycle %d failed, isolated fixtures retained in %ls\n",i,group.c_str());
            return 1;
        }
    }
    CHECK(std::filesystem::equivalent(group.parent_path(),std::filesystem::temp_directory_path()) &&
          group.filename().string().rfind("mgmp-cycle-",0)==0);
    std::filesystem::remove_all(group);
    puts("6 fresh host/client pairs, 5 retries, pre-event restore, pending return and single payment passed.");
    return 0;
}
int cycle_index(bool guest) {return guest && !config().test_copy?2:0;}
Path cycle_slot(bool guest) {
    if (config().test_copy) return root/"mgmp-lab"/std::to_wstring(local_account())/"campaign01.sav";
    return directory/(guest?"steamcampaign03.sav":"campaign01.sav");
}
// Process-only rendezvous. Never used to transfer a checkpoint or decision.
void rendezvous(bool drain=true) {
    if (!drain) net_steam_pump(); // flush the SDK send queue without dispatching incoming messages
    static int step=0;
    const auto name=std::to_string(cycle_step)+"-"+std::to_string(++step)+".sync";
    std::ofstream(root/name) << "ready";
    const auto other=root.parent_path()/(cycle_guest?"host":"guest")/name;
    if (drain) until([&]{return std::filesystem::exists(other);});
    else {
        const auto end=GetTickCount64()+8000;
        while (!std::filesystem::exists(other) && GetTickCount64()<end) Sleep(1);
        CHECK(std::filesystem::exists(other));
    }
}
void link_sync(bool reply_after_receipt=false) {
    static int expected=0;
    ++expected;
    if (!reply_after_receipt) CHECK(net_send(&ping,1));
    until([]{return pings>=expected;});
    if (reply_after_receipt) CHECK(net_send(&ping,1));
}
// Emulate only the game-owned pointer vector. Both peers run the real
// follow_on_enter_node, follow_map_update and full 32-byte seed check.
struct TestMap {
    uint8_t screen[0x200]{},nodes[3][0x200]{},marker[0x90]{};
    void* pointers[3]{nodes[0],nodes[1],nodes[2]};
    TestMap() {
        const auto data=pointers;
        const uint32_t count=3;
        std::memcpy(screen+kMap_NodeData,&data,8);
        std::memcpy(screen+kMap_NodeCount,&count,4);
        for (uint32_t i=0;i<3;++i) {
            const uint32_t type=i==0?5:i==1?8:9;
            const uint64_t seeds[]{0x1001u+i,0x1002u+i,0x1003u+i,0x1004u+i};
            std::memcpy(nodes[i]+kNode_Seed,seeds,32);
            std::memcpy(nodes[i]+kNode_Type,&type,4);
        }
    }
    void play(int index,bool automatic=false) {
        scene("Map");
        CHECK(trip().stage()==Stage::Adventure);
        if (!automatic) {
            CHECK(!follow_map_update(screen));
            if (!cycle_guest) {
                bool sent=false;
                CHECK(!follow_on_enter_node(screen,nodes[index],&sent) && !sent);
            }
        }
        until([&]{
            auto node=follow_map_update(screen);
            if (node) CHECK(node==nodes[index]);
            return node!=nullptr;
        });
        CHECK(test_battle_id==co::battle_identity(0x1001+index));
        CHECK(co::view().target.rest[2]==0x1004u+index);
        scene(index==2?"Event":"Battle");
        if (index!=2) {
            HashMsg h{};
            h.battle_id=test_battle_id;h.rng_hash=37+index;h.queue_depth=2;h.state_hash=778;
            CHECK(co::check_opening(h));
        }
        if (cycle_step>=0) rendezvous();
        else link_sync();
    }
};
void answer(bool retry,bool guest_initiator,bool decline=false,bool timeout=false) {
    rendezvous();
    const auto initial=co::view().generation;
    if (cycle_guest==guest_initiator) co::request(retry?Action::Retry:Action::Suspend);
    until([]{return co::view().panel==Panel::Vote;});
    CHECK(co::view().retry==retry && co::view().mine==(cycle_guest==guest_initiator));
    rendezvous();
    if (timeout) {
        if (!cycle_guest) co::test_clock_ms+=31000;
    } else if (cycle_guest!=guest_initiator) co::request(decline?Action::No:Action::Yes);
    if (decline || timeout) {
        until([]{return co::view().panel==Panel::None;});
        CHECK(trip().stage()==Stage::Adventure && co::view().generation==initial && co::can_retry());
        rendezvous();
        return;
    }
    until([]{return co::leaving();});
    enter_menu();
    until([]{return !co::leaving();});
    rendezvous();
}
void load_map(bool guest) {
    until([]{return trip().stage()==Stage::Loading && co::awaiting_map();});
    CHECK(resume_card(cycle_index(guest)));
    until([]{return trip().stage()==Stage::Adventure;});
    CHECK(!co::awaiting_map() && trip().party().carried.size()==4);
    CHECK(trip().party().keys==Keys({1,2,9,10}));
    CHECK(trip().party().identities==Keys({101,102,201,202}));
    CHECK(trip().baseline()==read_image(root/"before.bin"));
    uint8_t owner=9;
    CHECK(trip().owner(1,owner) && !owner && trip().owner(9,owner) && owner==1);
    CHECK(read_image(cycle_slot(guest))==trip().baseline());
}

// Besides the six-session round trip, exercise interruptions which must
// never fall through to a local single-player campaign or a new reward.
void checkpoint_edges(const std::string& mode,bool guest,const Path& path,
                      const Bytes& before,const Bytes& common) {
    cycle_guest=guest;
    const auto slot=cycle_index(guest);
    TestMap map;
    Journal j;
    DB safe(common);
    safe.set("adventure_started",1); safe.set("adventure_coins",33);
    if (!guest) write_image(mirror,safe.bytes());
    live_open();
    scene("Map");
    CHECK(!follow_map_update(map.screen) && savefile_stable_map());
    link_sync();
    const bool pausing=mode=="box_pause_map" || mode=="box_pause_map_drop";
    if (pausing) {
        CHECK(!co::can_retry() && co::can_suspend());
        // The first ping and the guest vote can arrive in one session_update.
        // Both peers must finish checking the pre-vote state first.
        link_sync();
        if (guest) co::request(Action::Suspend);
        until([&]{
            CHECK(!follow_map_update(map.screen));
            return co::view().panel==Panel::Vote;
        });
        CHECK(co::view().generation==2 && !co::view().target.node.node_count &&
              co::view().approved==guest && !co::view().retry);
        if (!guest) co::request(Action::Yes);
        until([]{return co::leaving();});
        enter_menu();
        // Both have committed to suspension. Drop the guest link before
        // its AtMenu packet. The host listener is still active at EOF.
        if (mode=="box_pause_map_drop" && guest) net_shutdown();
        until([]{return !co::leaving() && !session_own_cats();});
        CHECK(co::view().panel==Panel::None);
    } else if (mode=="box_rng" || mode=="box_timeout") {
        if (guest && mode=="box_rng") map.nodes[1][kNode_Seed+31]^=1; // first 248 bits match
        if (!guest) CHECK(!follow_on_enter_node(map.screen,map.nodes[1],nullptr));
        until([&]{
            if (!co::entry_pending()) CHECK(!follow_map_update(map.screen));
            return co::entry_pending();
        });
        CHECK(native_waiting() && !co::can_retry() && co::view().panel==Panel::Sync);
        link_sync();
        if (mode=="box_timeout") co::test_clock_ms+=91000;
        else {
            if (guest) {
                until([&] {
                    CHECK(!follow_map_update(map.screen));
                    return co::view().panel==Panel::Lost;
                });
                CHECK(!test_battle_id);
            } else CHECK(follow_map_update(map.screen)==map.nodes[1]);
        }
    } else {
        const bool wait=mode.rfind("box_inventory_wait",0)==0 || mode.rfind("box_event_wait",0)==0;
        const bool busy=mode=="box_busy" || mode=="box_busy_steam" || wait;
        if (wait) {
            if (guest) {
                if (mode.rfind("box_event_wait",0)==0) {
                    CHECK(!follow_on_enter_node(map.screen,map.nodes[2],nullptr));
                } else {
                    // Normal native selection, before a walk reaches EnterNode.
                    void* marker=map.marker;
                    std::memcpy(map.screen+kMap_Marker,&marker,8);
                    std::memcpy(map.marker+kMarker_AtNode,map.pointers+1,8);
                    std::memcpy(map.marker+kMarker_Selected,map.pointers+2,8);
                    CHECK(!follow_map_update(map.screen));
                    uint32_t current=0;
                    CHECK(follow_marker_node(current) && current==1 && !follow_selected_node(current));
                }
            }
            until([&]{
                RouteHint hint{};
                CHECK(!follow_map_update(map.screen));
                return follow_route_hint(hint) && hint.index==2 && hint.type==9;
            });
            if (guest) scene(mode.rfind("box_event_wait",0)==0?"WorldEvent":"Inventory");
            link_sync();
            // Host chooses a different node. Busy guest can use Next/Close.
            if (!guest) CHECK(!follow_on_enter_node(map.screen,map.nodes[0],nullptr));
            until([&]{return guest?co::view().finish_screen:co::view().peer_busy;});
            for (int i=0;i<5;++i) {
                co::test_clock_ms+=24000;
                session_update();
                CHECK(!follow_map_update(map.screen));
                CHECK(!co::entry_pending() && !test_battle_id && co::view().generation==1);
                CHECK(co::blocks_input()!=guest && co::block_gameplay()!=guest);
                link_sync();
            }
            if (guest) scene("Map");
        } else if (busy) {
            // Both native markers walked. The guest's click must never start
            // a second checkpoint. The host's async backup clears later.
            if (!guest) map_backup_busy(true);
            bool sent=false;
            CHECK(!follow_on_enter_node(map.screen,map.nodes[0],&sent) && !sent);
            link_sync();
            if (!guest) {
                for (int i=0;i<5;++i) {
                    co::test_clock_ms+=120;
                    session_update();
                    CHECK(!follow_map_update(map.screen) && map_writes==0 &&
                          co::view().generation==1 && !test_battle_id);
                }
                map_backup_busy(false);
                co::test_clock_ms+=150;
            }
        }
        map.play(0,busy);
        CHECK(!map_writes);
        CHECK(co::can_retry());
        // Before an immediate guest disconnect, the host must receive the
        // guest's last ping before replying. Otherwise EOF can race delivery.
        link_sync(!guest && (busy || mode=="box_disconnect"));
        if (mode=="box_failed") {
            if (!guest) returning(false);
            until([]{return trip().stage()==Stage::Aborted;});
            CHECK(j.open(path,slot)==Suspended::None && read_image(path)==before);
            link_sync();
            live_close();
            return;
        } else if (mode=="box_moved") {
            if (guest) co::request(Action::Retry);
            until([]{return co::view().panel==Panel::Vote;});
            link_sync(); // both voters are looking at the proposal before the fault
            if (!guest) {
                write_image(path,home(990,88)); // simulate an external slot change
                co::request(Action::Yes);
            }
        } else {
            CHECK(mode=="box_disconnect" || busy);
            if (guest) session_request_disconnect();
        }
    }
    if (!pausing) {
        until([]{return co::view().panel==Panel::Lost && !session_own_cats();});
        CHECK(!co::can_retry() && co::block_gameplay() && native_waiting());
        co::request(Action::Close);
        until([]{return co::leaving();});
        enter_menu();
        until([]{return co::view().panel==Panel::None;});
    }
    CHECK(j.open(path,slot)==Suspended::Adventure && j.sequence==2);
    CHECK(!click_slot(slot) && co::view().panel==Panel::Slot);
    Trip rebuilt;
    if (mode=="box_moved" && !guest) {
        CHECK(j.restore(rebuilt) && !j.finish(true));
        co::request(Action::Resume);session_update();
        CHECK(co::view().panel==Panel::Slot && co::view().error && read_image(path)==home(990,88));
        return;
    }
    OK(j.restore(rebuilt));
    Bytes image;
    CHECK(j.read(j.points.back(),rebuilt.party(),image) && DB(image).value("adventure_coins")==33);
    CHECK(j.points.back().target.battle()==!pausing);
    CHECK(read_image(path)==before && !savefile_redirect_load());
    co::request(Action::Abandon);session_update();
    CHECK(co::view().panel==Panel::Abandon);
    co::request(Action::ConfirmAbandon);session_update();
    CHECK(co::view().panel==Panel::None && j.open(path,slot)==Suspended::None && read_image(path)==before);
    CHECK(click_slot(slot));
}

void cycle_depart(bool guest,const Path& path,const Bytes& before,const Bytes& common) {
    write_image(root/"before.bin",before);
    CHECK(co::view().generation==1);
    if (!guest) {
        InventoryMsg inv{};
        Bytes empty(4),bag=bucket({gear("WaterBottle_Half")});
        for (int i=0;i<3;++i) {
            auto& bytes=i?empty:bag;
            inv.data[i]=bytes.data();inv.size[i]=uint32_t(bytes.size());
        }
        WornGear worn{};
        worn[2]=gear("Hat").hint();worn[12]=gear("Boots").hint();
        observe_inventory(inv,worn);
        CHECK(exhausted_items());
        DB map(common);
        map.set("adventure_started",1);map.set("adventure_coins",17);
        map.file("inventory_backpack",bag);
        live_close();write_image(mirror,map.bytes());live_open();
    }
    TestMap map;
    map.play(0);
    Journal j;
    Bytes first;
    CHECK(j.open(path,cycle_index(guest))==Suspended::Adventure &&
          j.read(j.points.back(),trip().party(),first));
    write_image(root/"first.bin",first);
    CHECK(j.points.back().seq==2 && j.points.back().exhausted && j.points.back().opening);
    // A recent map heartbeat is insufficient to flush an unresolved node.
    co::test_clock_ms+=1200;
    CHECK(!savefile_stable_map()); // Battle
    scene("Inventory");CHECK(!savefile_stable_map());
    scene("Map",true);CHECK(!savefile_stable_map());
    scene("Map",false,true);CHECK(!savefile_stable_map());
    scene("Map");
    CHECK(!follow_map_update(map.screen) && savefile_stable_map());
    co::test_clock_ms+=450;
    CHECK(!follow_map_update(map.screen));
    until([&]{
        CHECK(!follow_map_update(map.screen));
        return co::view().generation==3 && co::can_suspend();
    });
    CHECK(!co::can_retry() && !co::view().target.node.node_count);
    rendezvous();
    map.play(1);
    CHECK(co::can_retry());
    answer(false,true);
    CHECK(read_image(path)==before);
    CHECK(co::view().panel==Panel::None);
    CHECK(j.open(path,cycle_index(guest))==Suspended::Adventure);
    CHECK(j.points.back().seq==4 && j.points.back().opening);
    CHECK(map_writes==0); // EnterNode has already moved the native marker.
    // Only the guest loses the last two generations. Even in that case
    // both peers must be able to go back to their oldest common point.
    if (guest) for (const auto& p:j.points) {
        if (p.seq<3) continue;
        wchar_t name[64]{};
        swprintf_s(name,L"%016llx.%016llx.point",j.run,p.id(j.run));
        const Path point=path.parent_path()/"mgmp_runs"/name;
        CHECK(std::filesystem::is_regular_file(point));
        write_image(point,Bytes(518,9));
    }
}
void choose_resume(bool guest,bool steam) {
    const int slot=cycle_index(guest);
    enter_menu();
    CHECK(!click_slot(slot) && co::view().panel==Panel::Slot);
    CHECK(!savefile_redirect_load() && !savefile_local_selected());
    CHECK(co::view().guest==guest && co::view().steam==steam);
    if (cycle_step==1) {
        co::request(Action::Abandon);session_update();
        CHECK(co::view().panel==Panel::Abandon);
        co::request(Action::Back);session_update();
        CHECK(co::view().panel==Panel::Slot);
        co::request(Action::Back);session_update();
        CHECK(co::view().panel==Panel::None);
        write_image(directory/"steamcampaign02.sav",home(300,14));
        CHECK(click_slot(1)!=config().test_copy); // lab only allows the first card
        CHECK(!click_slot(slot));
    }
    co::request(Action::Resume);
    session_update();
    CHECK(co::reconnecting() && co::connect_as(!guest,steam) &&
          !co::connect_as(guest,steam) && !co::connect_as(!guest,!steam));
}
void cycle_resume(bool guest,bool) {
    const auto path=cycle_slot(guest);
    const auto before=read_image(root/"before.bin");
    until([]{return session_ready();});
    if (cycle_step==1) {
        load_map(guest);
        TestMap map;
        CHECK(co::view().generation==2);
        const auto first=read_image(root/"first.bin");
        CHECK(read_image(mirror)==first && DB(first).value("adventure_coins")==17 && exhausted_items());
        map.play(0,true);
        answer(true,false,true); // guest declines
        answer(true,true,false,true); // timeout
        std::set<uint64_t> attempts{test_battle_id};
        for (int i=0;i<5;++i) {
            CHECK(co::can_retry());
            live_close();
            DB failed(first);
            failed.set("adventure_coins",i+1000);
            failed.put_cat(1,cat(101,6,4,32));
            failed.file("inventory_backpack",bucket({}));
            write_image(mirror,failed.bytes());
            live_open();
            answer(true,(i%2)!=0);
            load_map(guest);
            CHECK(read_image(mirror)==first);
            map.play(0,true);
            CHECK(attempts.insert(test_battle_id).second);
            CHECK(trip().stage()==Stage::Adventure && co::view().generation==2 && exhausted_items());
        }
        CHECK(map_writes==0); // never flush an unresolved battle during SL
        map.play(2);
        CHECK(map_writes==0);
        CHECK(!co::can_retry() && co::view().generation==5);
        CHECK(read_image(path)==before);
        rendezvous(false);
        return;
    }
    if (cycle_step==2) {
        load_map(guest);
        TestMap map;
        CHECK(co::view().generation==5 && !follow_map_update(map.screen));
        CHECK(!co::can_retry() && co::can_suspend() && exhausted_items());
        live_close();
        rendezvous();
        if (!guest) {
            DB shared(read_image(mirror));
            shared.set("on_adventure",0);
            shared.set("house_gold",144);shared.set("house_food",138);
            shared.file("house_state",room({1,2,9,10}));
            shared.file("inventory_backpack",bucket({}));
            shared.file("inventory_storage",bucket({gear("Boots",-1,3),gear("WaterBottle_Half"),gear("Potion"),gear("PrizeB")}));
            shared.put_cat(1,cat(101,6,4,2,"NewSword"));
            shared.put_cat(9,cat(201,6,4,2,"NewHelm"));
            shared.put_cat(2,cat(102,8,2,32));
            shared.put_cat(10,cat(202,8,2,32));
            returning(true);
            auto result=shared.bytes();
            SaveFileMsg save{};
            save.fresh=1;save.size=uint32_t(result.size());save.hash=digest(result);save.data=result.data();
            CHECK(publish_marker(Op::Return,save)); // crash BEFORE sending frozen image
        }
        rendezvous(false);
        CHECK(read_image(path)==before);
        return;
    }

    until([]{return trip().stage()==Stage::Review || trip().stage()==Stage::Applied;});
    CHECK(trip().result().gold==39 && trip().result().food==23);
    CHECK(trip().result().choices.size()==2 && trip().result().worn.size()==2);
    CHECK(!savefile_redirect_load() && !savefile_local_selected());
    rendezvous();
    if (cycle_step==3) {
        CHECK(!trip().picked());
        rendezvous(false); // both inspected the empty draft before dispatching Pick
        if (guest) {
            request_pick(1);pump();
            CHECK(awaiting_delivery() && trip().picked()==0);
        } else until([]{return trip().picked()==1;});
        rendezvous(false); // ACK is on the wire, picker has not consumed it
        CHECK(read_image(path)==before);
        return;
    }
    if (cycle_step==4) {
        CHECK(trip().picked()==1 && trip().result().choices[1].owner==1 && !awaiting_delivery());
        rendezvous(false); // both have inspected the pre-pick state
        if (!guest) request_pick(0);
        until([]{return !trip().drafting() && !awaiting_delivery();});
        request_approval();
        until([]{return ready_to_write();});
        if (!guest) {
            request_apply();
            until([]{return trip().stage()==Stage::Applied && !awaiting_delivery();});
            write_image(root/"paid.bin",read_image(path));
        } else {
            until([]{return trip().remote_applied();});
            CHECK(read_image(path)==before);
        }
        rendezvous(false);
        return;
    }
    CHECK(cycle_step==5 && trip().picked()==2 && !trip().drafting());
    if (!guest) {
        CHECK(trip().stage()==Stage::Applied && !ready_to_write() && !trip().remote_applied());
        CHECK(read_image(path)==read_image(root/"paid.bin"));
    } else CHECK(ready_to_write() && trip().remote_applied() && read_image(path)==before);
    rendezvous(false); // inspect previous payment before the missing side writes
    request_apply();
    until([]{return trip().stage()==Stage::Applied && trip().remote_applied() && !awaiting_delivery();});
    auto paid=read_image(path);
    CHECK(read_image(trip().backup())==before);
    DB result(paid);
    CHECK(result.value("house_gold")==int(guest?244:144));
    CHECK(result.value("house_food")==(guest?232:132));
    CHECK(result.inventory()==bucket({gear("Keep"),guest?gear("Boots",-1,3):gear("WaterBottle_Half"),
                                      gear(guest?"PrizeB":"Potion")}));
    CHECK(result.record(2)==DB(before).record(2));
    if (!guest) CHECK(paid==read_image(root/"paid.bin"));
    request_apply();pump();
    CHECK(read_image(path)==paid);
    rendezvous();
    back_home();
    until([]{return !session_own_cats() && !net_active();});
    Journal done;
    CHECK(done.open(path,cycle_index(guest))==Suspended::None && read_image(path)==paid);
    CHECK(click_slot(cycle_index(guest))); // unlocked, redirect only in the lab
    CHECK(bool(savefile_redirect_load())==config().test_copy);
    if (config().test_copy) CHECK(read_image(directory/"campaign01.sav")==home(900,10));
}
