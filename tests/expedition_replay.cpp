// Optional offline regression for the two recorded alley runs. Fixture files
// are private. Inputs are read as bytes only, never opened through the game's
// slot API. Trip::apply sees only new files in an exclusive temporary folder.
#include "mgmp_journal.h"
#include "expedition_fixtures.h"
#include "mgmp_expedition_model.h"
#include "mgmp_partner_view.h"
#include <algorithm>
#include <fstream>
#include <set>

using namespace fixture;
using namespace mgmp;

namespace {
Bytes fixture_bytes(const Path& path) {
    std::ifstream f(path,std::ios::binary|std::ios::ate);
    CHECK(f && f.tellg()>=512 && f.tellg()<=kMaxSaveBytes);
    Bytes b(size_t(f.tellg()),0);
    CHECK(f.seekg(0) && f.read(reinterpret_cast<char*>(b.data()),b.size()));
    return b;
}

void open_copy(Trip& trip, const Path& file, bool guest, const Bytes& data,
               std::array<uint64_t,2> selected) {
    CHECK(!std::filesystem::exists(file));
    std::ofstream out(file,std::ios::binary);
    CHECK(out.write(reinterpret_cast<const char*>(data.data()),data.size()));
    out.close();
    trip.begin(guest,47);
    OK(trip.select_slot(file,int(guest)));
    const auto& cats=trip.home().cats;
    for (uint64_t key : selected) {
        auto it=std::find_if(cats.begin(),cats.end(),[&](const auto& c){ return c.cat.key==key; });
        CHECK(it!=cats.end() && trip.toggle(size_t(it-cats.begin())));
    }
    OK(trip.lock());
}

WornGear before_home(const Bytes& image,const Party& party) {
    DB db(image);
    Party snapshot=party;
    CHECK(verify_departure(image,snapshot));
    WornGear gear{};
    for (int i=0;i<4;++i) {
        Outfit outfit;
        Details details;
        CHECK(describe(db.record(party.keys[i]),details,&outfit));
        for (int j=0;j<5;++j) gear[i*5+j]=outfit[j].hint();
    }
    // After this last native autosave the host equipped the paper armor
    // onto the hunter. Reconstruct that single hint from the actual item.
    Items bag;
    CHECK(read_items(db.inventory("inventory_backpack"),bag));
    auto armor=std::find_if(bag.begin(),bag.end(),[](const Item& i){ return i.name=="PaperArmor"; });
    CHECK(armor!=bag.end() && !gear[7].name);
    gear[7]=armor->hint();
    return gear;
}

void verify_copy(Trip& trip,const Bytes& baseline,const std::multiset<std::string>& expected) {
    const bool guest=trip.guest();
    const auto image=fixture_bytes(trip.path());
    CHECK(image==trip.result().updated && fixture_bytes(trip.backup())==baseline);
    SettlementAudit audit;
    OK(audit_settlement(baseline,image,audit));
    CHECK(result_matches(audit,trip.selected(),guest,trip.result()));
    CHECK(audit.gold==20 && audit.food==21 && audit.changed.size()==2 && !audit.overflow);
    CHECK(audit.day==(guest?3:20) && audit.cats==(guest?8:36));
    CHECK(audit.stored==expected.size());
    for (const auto& c : audit.changed) {
        CHECK(c.after.retired() && c.after.level==((guest && c.key==6)?4:3));
        CHECK(c.before.birthday==c.after.birthday);
    }
    std::multiset<std::string> actual;
    for (const auto& a : audit.gains) actual.insert(a.name);
    CHECK(actual==expected);
    OK(trip.apply());
    CHECK(fixture_bytes(trip.path())==image && fixture_bytes(trip.backup())==baseline);
    std::printf("%s: day %lld, %zu/%zu cats updated, +%lld gold, +%lld food, gains:",
                guest?"Guest":"Host surrogate",audit.day,audit.changed.size(),audit.cats,
                audit.gold,audit.food);
    for (const auto& name : actual) std::printf(" %s",name.c_str());
    std::puts("");
}
}

// The failed session has a departure backup and a NEXT-DAY temporary
// house only. No original guest image, return gear hints or real draft
// choices survive. Exercise the host calculation strictly in memory.
void replay_sewers(wchar_t** paths) {
    auto host=fixture_bytes(paths[0]),launch=fixture_bytes(paths[1]),next=fixture_bytes(paths[2]);
    DB h(host), start(launch);
    Pair selected{Cat{10,h.record(10)},Cat{13,h.record(13)}};
    start.set("on_adventure",0);
    start.file("house_state",room({10,13,16,17}));
    for (const auto& c:selected) start.put_cat(c.key,c.record);
    Party p;
    OK(inspect_party(start.bytes(),Keys{10,13,16,17},selected,false,7,p));
    CHECK(verify_departure(launch,p));
    Result r;
    OK(settle(host,selected,p,false,next,r));
    std::printf("Day-8 surrogate only. Host survivors %u/%u, simulated choices %zu. Progress %zu, partial=%u\n",
        r.survivor[0],r.survivor[1],r.choices.size(),r.permanent.entries.size(),r.permanent.partial);
    for (const auto& entry:r.permanent.entries) std::printf("  %s\n",entry.c_str());
    CHECK(!r.permanent.npc.empty() && !r.permanent.unlocks.empty());
    CHECK(r.permanent.flags.at("mapflag_CavesUnlocked")==1);
    CHECK(r.survivor[0] && r.survivor[1]);
    if (!r.choices.empty()) {
        for (size_t i=0;i<r.choices.size();++i) r.choices[i].owner=int(!(i%2));
        OK(complete_loot(false,r));
    }
    SettlementAudit a;
    OK(audit_settlement(host,r.updated,a));
    CHECK(result_matches(a,selected,false,r) && a.changed.size()==2 && a.day==7);
    DB after(r.updated);
    for (const auto* k:{"house_state","pedigree","house_unlocks","tutorial_tokens"})
        CHECK(after.inventory(k)==h.inventory(k));
    CHECK(after.value("current_day")==7);
    CHECK(host==fixture_bytes(paths[0]) && launch==fixture_bytes(paths[1]) && next==fixture_bytes(paths[2]));
    std::puts("Three inputs unchanged. No player save was produced.");
}

// Compare a copy of the successful first joint checkpoint to the temporary
// mirror from the failed P53-R1 entry. Never promote that mirror to a save.
void replay_marker(const wchar_t* slot,const wchar_t* moved) {
    Journal j;
    CHECK(j.open(slot,0)==Suspended::Adventure && j.points.back().seq==1);
    Trip run;
    OK(j.restore(run));
    const auto& party=run.party();
    Bytes start;
    CHECK(j.read(j.points.back(),party,start));
    auto late=fixture_bytes(moved);
    MapKit sample;
    OK(read_map_kit(late,party,sample));
    CHECK(sample.roster.size()==4);
    for (auto& cat:sample.roster) {
        Details info;
        Bytes raw;
        CHECK(describe(cat.record,info) && preview_raw(cat.record,info.identity,raw));
        CHECK(preview_record(raw,cat.record));
    }
    Bytes combined;
    OK(refresh_map_kit(start,party,sample,combined));
    DB source(start),wrong(late),next(combined);
    CHECK(source.inventory("chapter_map")!=wrong.inventory("chapter_map"));
    CHECK(source.inventory("chapter_map")==next.inventory("chapter_map"));
    CHECK(source.inventory("adventure_state")==next.inventory("adventure_state"));
    for (const auto& cat:sample.roster) CHECK(next.record(cat.key)==cat.record);
    CHECK(next.inventory("inventory_backpack")==sample.buckets[0]);
    CHECK(j.open(slot,0)==Suspended::Adventure && j.points.back().seq==1);
    std::puts("P53 journal restored. Pre-move chapter retained, live inventory and four native cats verified.");
}

// Read actual two-cat starts from bytes. An optional second pair of files
// replaces the stand-in partner. No native or lab slot is opened for writing.
void replay_private(wchar_t** paths,bool both) {
    Loadouts kits;
    Pair selected[2]{};
    Bytes images[2];
    for (int side=0;side<(both?2:1);++side) {
        Home h;
        OK(read_home(fixture_bytes(paths[side*2]),h));
        images[side]=fixture_bytes(paths[side*2+1]);
        DB db(images[side]);
        const auto state=db.inventory("adventure_state");
        CHECK(state.size()>=52);
        auto& cats=selected[side];
        for (size_t i=0;i<2;++i) {
            uint64_t id=0;
            std::memcpy(&id,state.data()+12+i*8,8);
            for (const auto& c:h.cats) if (id==c.cat.key) cats[i]=c.cat;
            CHECK(cats[i].key);
        }
        OK(private_launch(images[side],cats,kits[side]));
        CHECK(kits[side].day==h.day);
        std::printf("Native start %d: two matching cats, route %s, bag %zu\n",
                    side,kits[side].route.c_str(),kits[side].bag.size());
    }
    if (!both) {
        kits[1].cats=picks(fixture::home(9000,90));
        selected[1]=kits[1].cats;
        kits[1].day=90;
        kits[1].route=kits[0].route;
    }
    // Exercise the same display records as the two in-game roster views.
    // Packing the raw v19 bytes also simulates the live chooser's writer.
    Box boxes[2];
    boxes[0].begin(false,91);boxes[1].begin(true,91);
    ExpeditionMsg msg{};
    Bytes data;
    for (int s=0;s<2;++s)
        CHECK(boxes[s].change(selected[s],kits[s].day,msg,data) && boxes[!s].receive(msg));
    for (int s=0;s<2;++s)
        CHECK(boxes[s].ready(msg) && boxes[!s].receive(msg));
    for (int s=0;s<2;++s) {
        auto& peer=boxes[!s];
        HousePrepMsg preview{};
        preview.count=2;preview.stage=uint8_t(PrepStage::StorageItems);
        Pair live=kits[s].cats;
        for (int i=0;i<2;++i) {
            PartnerCard card;
            CHECK(partner_card(peer,i,card));
            Bytes raw;
            CHECK(preview_raw(live[i].record,peer.remote().info[i].identity,raw));
            CHECK(preview_record(raw,live[i].record));
            preview.cats[i].cat_id=int64_t(live[i].key);
        }
        CHECK(boxes[s].preview(preview,msg,data,live) && peer.receive(msg));
        PartnerCard displayed[2];
        for (int i=0;i<2;++i) CHECK(partner_card(peer,i,displayed[i]));
        CHECK(boxes[s].prepare(kits[s],msg,data) && peer.receive(msg));
        for (int i=0;i<2;++i) {
            PartnerCard final;
            CHECK(partner_card(peer,i,final) && displayed[i].raw==final.raw);
        }
    }
    std::puts("Box, live equipment preview and final display records verified.");
    Keys keys{};
    Bytes merged;
    Party party;
    OK(merge_launch(images[0],kits,keys,merged));
    OK(inspect_launch(merged,kits,keys,party));
    CHECK(valid_map(merged,party));
    DB source(images[0]),joint(merged);
    CHECK(source.inventory("chapter_map")==joint.inventory("chapter_map"));
    CHECK(party.gold==source.value("house_gold")+source.value("adventure_coins"));
    CHECK(party.food==source.value("house_food")+source.value("adventure_food"));
    for (auto field:{"adventure_coins","adventure_food"}) CHECK(joint.value(field)==source.value(field));
    std::printf("Four-cat start verified (%s partner).\n",both?"native":"fixture");
}

void replay_box(wchar_t** paths,const wchar_t* midway) {
    std::array<Bytes,4> inputs;
    for (int i=0;i<4;++i) inputs[i]=fixture_bytes(paths[i]);
    DB archive(inputs[2]);
    auto adventure=archive.inventory("adventure_state");
    CHECK(adventure.size()>84);
    const Keys old{10,13,16,17};
    Pair selected[2];
    Bytes starts[2];
    Loadouts kits;
    for (int side=0;side<2;++side) {
        Home h;
        OK(read_home(inputs[side],h));
        DB local(inputs[side]);
        Bytes team;
        append<uint64_t>(team,2);
        for (int j=0;j<2;++j) {
            auto data=archive.record(old[side*2+j]);
            Details traveler;
            CHECK(describe(data,traveler));
            auto it=std::find_if(h.cats.begin(),h.cats.end(),[&](const Candidate& c){
                return c.info.identity==traveler.identity;
            });
            CHECK(it!=h.cats.end());
            selected[side][j]=it->cat;
            append<uint64_t>(team,it->cat.key);
            Bytes translated;
            CHECK(travel_cat(data,7,h.day,translated));
            local.put_cat(it->cat.key,translated);
        }
        Bytes state(adventure.begin(),adventure.begin()+4);
        state.insert(state.end(),team.begin(),team.end());
        state.insert(state.end(),adventure.begin()+44,adventure.end()-40);
        state.insert(state.end(),team.begin(),team.end());
        local.file("adventure_state",state);
        local.file("chapter_map",archive.inventory("chapter_map"));
        local.set("on_adventure",1);
        starts[side]=local.bytes();
        OK(private_launch(starts[side],selected[side],kits[side]));
    }
    Bytes merged;Keys ids;
    OK(merge_launch(starts[0],kits,ids,merged));
    CHECK(old==ids);
    Party party;
    OK(inspect_launch(merged,kits,ids,party));
    CHECK(party.day==7 && party.identities[0]!=party.identities[2]);
    CHECK(valid_map(merged,party) && valid_map(inputs[2],party) && !valid_map(inputs[3],party));
    if (midway) {
        const Bytes map=fixture_bytes(midway);
        CHECK(valid_map(map,party));
        DB late(map);
        CHECK(late.value("adventure_started")==1 && late.value("adventure_coins")==29 &&
              late.value("adventure_food")==23 && late.inventory("chapter_map")!=archive.inventory("chapter_map"));
        const auto folder=std::filesystem::temp_directory_path()/("mgmp-resume-archive-"+
                        std::to_string(GetCurrentProcessId())+"-"+std::to_string(GetTickCount64()));
        CHECK(std::filesystem::create_directory(folder));
        uint64_t agreed=0;
        for (int i=0;i<2;++i) {
            auto dir=folder/(i?"guest":"host");
            CHECK(std::filesystem::create_directory(dir));
            const auto slot=dir/"steamcampaign01.sav";
            {
                std::ofstream copy(slot,std::ios::binary);
                CHECK(copy.write(reinterpret_cast<const char*>(inputs[i].data()),inputs[i].size()));
            }
            {
                Trip t;
                t.begin(i!=0,51);
                OK(t.enter_home(slot,0));
                OK(t.depart(selected[i],inputs[i]));
                ExpeditionMsg joint{};
                joint.op=Op::Joint;joint.run=t.id();joint.hash=digest(merged);
                std::copy(ids.begin(),ids.end(),joint.keys);
                OK(t.joint(kits,joint,merged));
                Journal j;
                OK(j.start(t,kits,Partners{1,2,0,0,{1}}));
                Point later{2,digest(map)};
                OK(j.stage(later,map,t.party()));
                OK(j.commit(later,t.party()));
                CHECK(!agreed || agreed==later.id(t.id()));
                agreed=later.id(t.id());
            }
            Journal reopened;
            CHECK(reopened.open(slot,0)==Suspended::Adventure);
            Trip restored;
            OK(reopened.restore(restored));
            CHECK(restored.launch_hash()==digest(merged) && restored.party().identities==party.identities &&
                  restored.party().gold==party.gold && restored.party().food==party.food);
            auto available=reopened.available(restored.party());
            CHECK(available.size()==2 && available.front()==agreed);
            Bytes image;
            OK(reopened.select(agreed,restored.party(),image));
            CHECK(image==map);
            DB recovered(image);
            for (auto k:{"adventure_state","chapter_map","trollengine_state","inventory_backpack"})
                CHECK(recovered.inventory(k)==late.inventory(k));
            for (auto uid:ids) CHECK(recovered.record(uid)==late.record(uid));
            CHECK(reopened.finish(true) && fixture_bytes(slot)==inputs[i]);
        }
        CHECK(fixture_bytes(midway)==map);
        std::filesystem::remove_all(folder);
        std::puts("Restored the archived mid-sewers map on both sides, including all cats, chapter, history and inventory. No slot changed.");
    }
    DB verify(merged);
    CHECK(verify.inventory("chapter_map")==archive.inventory("chapter_map"));
    auto restored=verify.inventory("adventure_state");
    CHECK(restored.size()==adventure.size() &&
        std::equal(restored.begin()+44,restored.end()-40,adventure.begin()+44));
    // P47 allowed the host to access unselected storage. Test the new gold
    // calculation separately with the old inventory baseline on this return.
    DB house(inputs[2]);
    house.set("on_adventure",0);
    house.file("house_state",room({10,13,16,17}));
    for (const auto& c:selected[0]) house.put_cat(c.key,c.record);
    Party archived;
    OK(inspect_party(house.bytes(),old,selected[0],false,7,archived));
    CHECK(verify_departure(inputs[2],archived));
    for (int side=0;side<2;++side) {
        Result r;
        OK(settle(inputs[side],selected[side],archived,bool(side),inputs[3],r));
        CHECK(r.gold==39 && r.survivor[0] && r.survivor[1]);
        CHECK(r.permanent.milestones.size()==2);
        CHECK(r.permanent.milestones[0]=="clear alley" && r.permanent.milestones[1]=="clear sewers");
        const auto& flags=r.permanent.flags;
        if (side) {
            CHECK(!flags.count("mapflag_CavesUnlocked") && !flags.count("sfunlockcounter_boss_unlock_queenhippo"));
            CHECK(r.permanent.unlocks.empty());
        } else CHECK(flags.at("sfunlockcounter_boss_unlock_queenhippo")==2 && flags.at("mapflag_CavesUnlocked")==1);
        for (const auto& entry:r.permanent.entries) CHECK(entry.find("NPC ")==std::string::npos);
        if (r.updated.empty()) {
            for (size_t j=0;j<r.choices.size();++j) r.choices[j].owner=int(!(j%2));
            OK(complete_loot(side!=0,r));
        }
        SettlementAudit audit;
        OK(audit_settlement(inputs[side],r.updated,audit));
        CHECK(audit.gold==39 && audit.changed.size()==2 && result_matches(audit,selected[side],bool(side),r));
    }
    for (int i=0;i<4;++i) CHECK(inputs[i]==fixture_bytes(paths[i]));
    std::puts("Box reassembly: four native identities, chapter and v5 fields retained. Archived return +39/+39 gold. All inputs unchanged.");
}

void replay_alley(wchar_t** paths) {
    std::array<Bytes,7> input{};
    for (size_t i=0;i<input.size();++i) input[i]=fixture_bytes(paths[i]);
    const auto& [initial,departure,first_win,pre_home,returned,guest,archived_guest]=input;
    // Only the temporary house crossed the network. Preserve the host's 36
    // registry rows, inventory and resources, omitting guest rows and using
    // a test layout. This is deliberately NOT a copy of the host's home.
    DB source(initial);
    source.exec("DELETE FROM cats WHERE key IN (47,48)");
    source.file("house_state",room({31,37}));
    const auto host=source.bytes();
    const auto dir=std::filesystem::temp_directory_path() /
        ("mgmp-replay-"+std::to_string(GetCurrentProcessId())+"-"+std::to_string(GetTickCount64()));
    CHECK(std::filesystem::create_directory(dir));
    Trip h,g;
    open_copy(h,dir/"campaign01.sav",false,host,{31,37});
    open_copy(g,dir/"campaign02.sav",true,guest,{6,4});
    ExpeditionMsg m{};
    Bytes buf,assembled;
    CHECK(g.offer(m,buf));
    OK(h.accept_offer(m));
    CHECK(h.receipt(m) && g.acknowledge(m));
    OK(h.create_party(m,assembled));
    OK(g.checkpoint(m,assembled));
    CHECK((h.party().keys==Keys{31,37,47,48}) && h.party().identities==g.party().identities);
    CHECK(verify_house_sync(initial,h.party()));
    CHECK(g.receipt(m) && h.acknowledge(m) && h.receipt(m) && g.acknowledge(m));
    auto marker=[&](Op op,const Bytes& bytes) {
        m={}; m.op=op; m.run=h.id();
        m.hash=savefile_hash(bytes.data(),uint32_t(bytes.size()));
    };
    marker(Op::Launch,departure);
    OK(h.checkpoint(m,departure)); OK(g.checkpoint(m,departure));
    CHECK(h.party().brought.at("WaterBottle_Full").count==2);
    CHECK(h.party().brought.at("ThirdEye").count==1);
    // Reject a first-battle victory as a return and test disconnect in a
    // separate copy of each state machine. No temporary home may be changed.
    marker(Op::Return,first_win);
    for (Trip t : {h,g}) {
        CHECK(t.checkpoint(m,first_win) && t.result().updated.empty());
        t.abort();
        CHECK(t.apply() && fixture_bytes(t.path())==(t.guest()?guest:host));
    }
    CHECK(!std::filesystem::exists(dir/"mgmp_backups"));
    marker(Op::Return,returned);
    m.worn=before_home(pre_home,h.party());
    OK(h.checkpoint(m,returned)); OK(g.checkpoint(m,returned));
    CHECK(g.receipt(m) && h.acknowledge(m) && h.receipt(m) && g.acknowledge(m));
    CHECK(g.receipt(m) && h.acknowledge(m));
    CHECK(!g.my_turn() && h.receipt(m) && g.acknowledge(m));
    const char* choices[]={"DiscoBiscuit","Callus","SpeedBall","WishBone","Percs",
                           "ModelingClay","RatBomb","Percs","FoodBig"};
    for (const Trip* t : {&h,&g}) {
        const auto& r=t->result();
        CHECK(r.survivor[0] && r.survivor[1] && r.updated.empty());
        CHECK(r.worn.size()==2 && r.choices.size()==std::size(choices));
        for (const auto& a : r.worn)
            CHECK(a.slot==-1 && ((a.cat==1 && a.item.name=="PaperArmor") ||
                                 (a.cat==3 && a.item.name=="ThirdEye")));
        for (size_t i=0;i<std::size(choices);++i) CHECK(r.choices[i].item.name==choices[i]);
    }
    for (uint32_t number : {7,6,2,4,9,5,8,3,1}) {
        Trip& picker=g.my_turn()?g:h;
        Trip& peer=g.my_turn()?h:g;
        CHECK(picker.my_turn() && !peer.my_turn() && !peer.approve(m));
        OK(picker.pick(number-1,m));
        OK(peer.accept_decision(m));
        CHECK(peer.accept_decision(m)); // same choice cannot be awarded twice
    }
    CHECK(h.approve(m)); OK(g.accept_decision(m));
    CHECK(h.apply() && g.apply() && !std::filesystem::exists(dir/"mgmp_backups"));
    CHECK(g.approve(m)); OK(h.accept_decision(m));
    CHECK(h.can_apply() && g.can_apply());
    OK(h.apply());
    CHECK(h.receipt(m) && g.acknowledge(m) && g.remote_applied());
    CHECK(fixture_bytes(g.path())==guest);
    OK(g.apply());
    CHECK(g.receipt(m) && h.acknowledge(m) && h.remote_applied());
    verify_copy(h,host,{"PaperArmor","SpeedBall","WishBone","Percs","ModelingClay"});
    verify_copy(g,guest,{"ThirdEye","DiscoBiscuit","Callus","RatBomb","Percs","FoodBig"});
    SettlementAudit diff;
    OK(audit_settlement(archived_guest,fixture_bytes(g.path()),diff));
    CHECK(diff.gold==10 && !diff.food && diff.changed.empty() && !diff.stored && !diff.overflow &&
          diff.gains.empty() && !diff.permanent.npc.empty());
    for (size_t i=0;i<input.size();++i) CHECK(fixture_bytes(paths[i])==input[i]);
    for (const Trip* t : {&h,&g}) {
        CHECK(std::filesystem::remove(t->path()));
        CHECK(std::filesystem::remove(t->backup()));
    }
    CHECK(std::filesystem::remove(dir/"mgmp_backups") && std::filesystem::remove(dir));
    std::printf("Full gold (+10 vs archived guest) and permanent progress differ (%zu entries). Seven inputs unchanged.\n",diff.permanent.entries.size());
}
