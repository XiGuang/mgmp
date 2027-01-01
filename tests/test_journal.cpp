#include "mgmp_journal.h"
#ifdef MGMP_GEAR_EVIDENCE
#include "mgmp_inspect_gear.h"
#endif
#include "mgmp_resume_wire.h"
#include "expedition_fixtures.h"
#include <fstream>
#include <algorithm>

using namespace mgmp;
using namespace fixture;
namespace {
void write(const Path& file,const Bytes& data) {
    std::ofstream f(file,std::ios::binary);
    CHECK(f && f.write(reinterpret_cast<const char*>(data.data()),data.size()));
}
Bytes get(const Path& file) {
    std::ifstream f(file,std::ios::binary);
    CHECK(f);
    return Bytes(std::istreambuf_iterator<char>(f),{});
}
struct Scratch {
    Path dir,slot;
    Scratch() {
        static int serial=0;
        dir=std::filesystem::temp_directory_path()/("mgmp-p51-"+std::to_string(GetCurrentProcessId())+
              "-"+std::to_string(GetTickCount64())+"-"+std::to_string(++serial));
        CHECK(std::filesystem::create_directory(dir));
        slot=dir/L"steamcampaign01.sav";
    }
    ~Scratch() { std::filesystem::remove_all(dir); }
};
Bytes growing_cat(uint64_t identity,int64_t birthday,int growth) {
    // Give the second cat in each home a v19 stat and skill prefix. The
    // shortened record on the first cat remains a valid no-details case.
    Bytes raw,result;
    CHECK(preview_raw(cat(identity,birthday,growth+1),identity,raw));
    Bytes body(8+4+64+12+288+8+8,0);
    for (int i=0;i<21;++i) append(body,i<7?5:i==7?growth:i==15?-growth:0);
    str(body,"none");
    append(body,17);
    body.resize(body.size()+10);
    for (auto key:{"Move","Attack",growth?"Bolt":"Jump","","","","","","",""}) str(body,key);
    for (auto key:{"Focus","None","None","None"}) {str(body,key);append(body,growth?2:1);}
    raw.erase(raw.begin()+48,raw.begin()+735);
    raw.insert(raw.begin()+48,body.begin(),body.end());
    CHECK(preview_record(raw,result));
    return result;
}
struct Setup : Scratch {
    Bytes original[2]{home(100,10),home(200,90)},merged;
    Partners peers{21,42,111,222,{33}};
    Loadouts kits{};
    Trip t;
    Journal log;
    Setup(bool guest,bool bonus=false,bool growth=false) {
        write(slot,original[guest]);
        Bytes starts[2]{};
        for (int i=0;i<2;++i) {
            DB db(original[i]);
            db.set("on_adventure",1);
            Bytes chapter(32,42); str(chapter,"alley.gon");
            map_start(chapter);
            Bytes state;append<uint32_t>(state,5);
            for (int j=0;j<2;++j) {
                append<uint64_t>(state,2);append<uint64_t>(state,2);append<uint64_t>(state,1);
                if (!j) state.resize(112);
            }
            db.file("chapter_map",chapter);
            db.file("adventure_state",state);
            if (growth) db.put_cat(2,growing_cat(i?202:102,i?88:8,0));
            if (bonus && i==0) {
                db.put_cat(1,with_passive(db.record(1),"Smash",1));
                db.file("inventory_backpack",bucket({grant(),grant(),grant()}));
            }
            starts[i]=db.bytes();
            OK(private_launch(starts[i],picks(original[i]),kits[i]));
            OK(verify_private_loadout(original[i],picks(original[i]),kits[i]));
            db.set("adventure_started",1);
            Loadout trial;
            OK(private_launch(db.bytes(),picks(original[i]),trial));
            db.set("adventure_coins",21);
            db.set("adventure_food",12);
            OK(private_launch(db.bytes(),picks(original[i]),trial));
            db.set("savescumlocation",1);
            CHECK(private_launch(db.bytes(),picks(original[i]),trial));
            db.set("savescumlocation",0);
            db.set("adventure_coins",0);
            chapter.resize(49);
            db.file("chapter_map",chapter);
            CHECK(private_launch(db.bytes(),picks(original[i]),trial));
            map_start(chapter,"battle");
            db.file("chapter_map",chapter);
            CHECK(private_launch(db.bytes(),picks(original[i]),trial));
        }
        Keys keys;
        OK(merge_launch(starts[0],kits,keys,merged));
        t.begin(guest,1024);
        OK(t.enter_home(slot,0));
        OK(t.depart(picks(original[guest]),original[guest]));
        ExpeditionMsg m{}; m.run=t.id();m.op=Op::Joint;m.hash=digest(merged);
        std::copy(keys.begin(),keys.end(),m.keys);
        OK(t.joint(kits,m,merged));
        CHECK(log.open(slot,0)==Suspended::None);
        OK(log.start(t,kits,peers));
        Journal other;
        CHECK(other.start(t,kits,peers)); // no concurrent expedition in this slot
        CHECK(t.loaded(t.launch_hash()));
    }
};

void private_gear() {
    DB db(home(100,10));
    auto quest=gear("Quest");
    quest.bytes[quest.bytes.size()-2]=1;
    db.put_cat(8,cat(108,6,1,0,"OtherCat"));
    db.file("inventory_storage",bucket({gear("Hat"),gear("Tea",3,1),gear("Tea",3,4),quest}));
    db.file("inventory_backpack",bucket({gear("Bread",2)}));
    db.file("inventory_trash",bucket({gear("Trash")}));
    const auto image=db.bytes();
    const auto mine=picks(image);
    Loadout kit{mine,10,"alley.gon",{gear("Bread",2),gear("Tea",3,4),gear("Tea",3,1)}};
    // One new wearer draws from storage and the other from the first cat.
    // A changed sort index is harmless. The order of equally named items
    // in the original storage must not decide their conditions.
    kit.cats[0].record=cat(101,6,1,0,"Hat");
    kit.cats[1].record=cat(102,8,1,0,"Original");
    kit.bag[0].bytes[kit.bag[0].bytes.size()-6]=0;
    OK(verify_private_loadout(image,mine,kit));
    for (const auto& extra:{gear("Hat"),gear("Original"),gear("Bread",2),gear("Trash"),
                            gear("OtherCat"),gear("Foreign"),quest,grant()}) {
        auto bad=kit;
        bad.bag.push_back(extra);
        CHECK(verify_private_loadout(image,mine,bad));
    }
    for (int i=0;i<8;++i) {
        auto bad=kit;
        if (i==0) bad.bag[1]=bad.bag[2];            // wrong number of copies at this wear level
        if (i==1) bad.bag[0]=gear("Bread",3);      // same name, more charges
        if (i==2) bad.bag[1]=gear("Tea",3,0);      // same name and charges, better condition
        if (i==3) bad.cats[1].record=cat(102,8,1,0,"Hat");
        if (i==4) bad.cats[1].record=cat(202,8,1,0,"Original");
        if (i==5) bad.cats[0].key=8;
        if (i==6) ++bad.day;
        if (i==7) bad.bag[0].bytes.clear();
        CHECK(verify_private_loadout(image,mine,bad));
    }
    auto forged=mine;
    forged[0].record=cat(101,6,0,0,"Forged");
    CHECK(verify_private_loadout(image,forged,kit));
    // Unequipping both cats and carrying neither item is valid.
    kit.cats[0].record=cat(101,6,1);
    kit.cats[1].record=cat(102,8,1);
    OK(verify_private_loadout(image,mine,kit));
    CHECK(db.bytes()==image);
}

#ifdef MGMP_GEAR_EVIDENCE
void diagnostics() {
    using namespace mgmp::inspect::gear;
    DB db(home(100,10));
    db.file("inventory_storage",bucket({gear("Hat"),gear("Tea",3,2),gear("WaterBottle_Full")}));
    db.file("inventory_backpack",bucket({gear("Bread",2)}));
    const auto image=db.bytes();
    const auto mine=picks(image);
    Loadout kit{mine,10,"alley.gon",{}};
    auto reject=[&](const Loadout& other,Cause cause,unsigned destination,unsigned slot) {
        const auto* error=verify_private_loadout(image,mine,other);
        CHECK(error && !std::strcmp(error,"Cannot verify departure gear against your home inventory. Original preserved."));
        CHECK(last.cause==cause && last.destination==destination && last.slot==slot);
        CHECK(db.bytes()==image);
    };
    kit.bag={gear("Missing")};
    reject(kit,Cause::Missing,2,0);
    CHECK(!last.sources && !last.remaining && !last.fresh);
    kit.bag={gear("Hat"),gear("Hat")};
    reject(kit,Cause::Spent,2,1);
    CHECK(last.sources==1 && !last.remaining);
    kit.bag={gear("Original")};
    reject(kit,Cause::Spent,2,0);
    CHECK(last.sources==4);
    kit.bag={gear("WaterBottle_Half")};
    reject(kit,Cause::Variant,2,0);
    CHECK(last.sources==1 && last.differences==Variant);
    kit.bag={gear("Bread",3)};
    reject(kit,Cause::Fields,2,0);
    CHECK(last.sources==2 && last.differences==Charges);
    kit.bag={gear("Tea",3,1)};
    reject(kit,Cause::Condition,2,0);
    CHECK(last.sources==1 && last.differences==Wear);
    CHECK(last.transition && !last.same_slot && last.wear_from==2 && last.wear_to==1);
    {
        auto wearable=kit;
        wearable.bag.clear();
        auto& record=wearable.cats[0].record;
        Outfit slots;
        Details info;
        Bytes changed;
        CHECK(describe(record,info,&slots));
        slots[2].bytes.back()=7;
        CHECK(return_cat(record,record,slots,changed));
        record=changed;
        reject(wearable,Cause::Condition,0,2);
        CHECK(last.transition && last.same_slot && last.sources==4 &&
              last.wear_from==0 && last.wear_to==7 && last.differences==Wear);
        std::swap(slots[2],slots[0]);
        CHECK(return_cat(record,record,slots,changed));
        record=changed;
        reject(wearable,Cause::Condition,0,0);
        CHECK(last.transition && !last.same_slot && last.sources==4);

        DB ambiguous(image);
        ambiguous.file("inventory_storage",bucket({gear("Tea",3,2),gear("Tea",3,4)}));
        CHECK(verify_private_loadout(ambiguous.bytes(),mine,kit));
        CHECK(last.cause==Cause::Condition && last.remaining==2 && !last.transition &&
              !last.wear_from && !last.wear_to && !last.same_slot);
    }
    kit.bag={gear("Tea",3,2)};
    auto& bytes=kit.bag.front().bytes;
    bytes[bytes.size()-6]=1;
    OK(verify_private_loadout(image,mine,kit));
    CHECK(last.cause==Cause::None);
    bytes[bytes.size()-10]=6;
    reject(kit,Cause::Fields,2,0);
    CHECK(last.differences==(Origin|Sort));
    bytes[bytes.size()-14]=1;
    reject(kit,Cause::Fields,2,0);
    CHECK(last.differences==(Meta|Origin|Sort));
    kit.bag={grant()};
    reject(kit,Cause::Missing,2,0);
    CHECK(last.fresh && last.grants==0);
    kit.cats[0].record=with_passive(mine[0].record,"Smash",1);
    kit.bag={grant(),grant(),grant(),grant()};
    reject(kit,Cause::Missing,2,3);
    CHECK(last.fresh && last.grants==3 && last.used==3);
    kit.bag.pop_back();
    OK(verify_private_loadout(image,mine,kit));
    CHECK(last.cause==Cause::None);
    kit.cats[1].record=cat(102,8,1,0,"Original");
    reject(kit,Cause::Spent,1,2);
    kit.cats[1].record=cat(102,8,1,0,"Different");
    reject(kit,Cause::Missing,1,2);
    ++kit.day;
    CHECK(verify_private_loadout(image,mine,kit) && last.cause==Cause::None);
}
#endif

// LAB-007, game 1.1.21239. After ordinary class confirmation and launch
// with no gear edits the lone same-slot v5 item goes from 0 to 1.
// Exercise the real private loadout verifier, keeping box equality strict.
void native_first_use() {
    auto wearing=[](const Item& item,int slot=0) {
        auto base=cat(101,6);
        Details info;
        Outfit slots;
        Bytes result;
        CHECK(describe(base,info,&slots));
        slots[slot]=item;
        CHECK(return_cat(base,base,slots,result));
        return result;
    };
    DB db(home(100,10));
    const auto original=gear("Hat",-1,0),used=gear("Hat",-1,1);
    db.put_cat(1,wearing(original));
    const auto raw=db.bytes();
    const auto mine=picks(raw);
    Loadout kit{mine,10,"alley.gon",{}};
    kit.cats[0].record=wearing(used);
    CHECK(!original.same_departure_copy(used));
    OK(verify_private_loadout(raw,mine,kit));
    CHECK(db.bytes()==raw);
    auto reject=[&](const Item& atypical,int slot=0) {
        auto other=kit;
        other.cats[0].record=wearing(atypical,slot);
        CHECK(verify_private_loadout(raw,mine,other));
    };
    reject(used,1);
    reject(gear("Hat",-1,2));
    reject(gear("Hat",-1,255));
    reject(gear("Hat",3,1));
    reject(gear("Foreign",-1,1));
    for (auto diff:{2,6,10,14}) {
        auto changed=used;
        changed.bytes[changed.bytes.size()-diff]^=1;
        reject(changed);
    }
    auto twice=kit;
    twice.bag.push_back(used);
    CHECK(verify_private_loadout(raw,mine,twice));
    DB dup(raw);
    dup.file("inventory_storage",bucket({original}));
    CHECK(verify_private_loadout(dup.bytes(),mine,kit));
    DB repair(raw);
    repair.put_cat(1,wearing(used));
    const auto worn=repair.bytes();
    auto selected=picks(worn);
    auto repaired=kit;
    repaired.cats[0].record=wearing(original);
    CHECK(verify_private_loadout(worn,selected,repaired));
}

// Both players picked two classless cats and left the storage page intact.
// A single item already in the private backpack took the same 0 -> 1 step.
void native_bag_first_use() {
    DB db(home(100,10));
    const auto original=gear("Bread",2),used=gear("Bread",2,1);
    db.file("inventory_backpack",bucket({original}));
    const auto image=db.bytes();
    const auto mine=picks(image);
    Loadout kit{mine,10,"alley.gon",{used}};
    OK(verify_private_loadout(image,mine,kit));
    CHECK(db.bytes()==image && kit.bag.front().bytes.back()==1);
    auto bad=kit;
    bad.bag.push_back(used);
    CHECK(verify_private_loadout(image,mine,bad));
    bad.bag={gear("Bread",3,1)};
    CHECK(verify_private_loadout(image,mine,bad));
    bad.bag={gear("Bread",2,2)};
    CHECK(verify_private_loadout(image,mine,bad));
    bad.bag={original,used};
    CHECK(verify_private_loadout(image,mine,bad));
    DB storage(image);
    storage.file("inventory_backpack",bucket({}));
    storage.file("inventory_storage",bucket({original}));
    CHECK(verify_private_loadout(storage.bytes(),mine,kit));
    DB duplicate(image);
    duplicate.file("inventory_backpack",bucket({original,original}));
    CHECK(verify_private_loadout(duplicate.bytes(),mine,kit));
    CHECK(db.bytes()==image);
}

void replace_worn_copy() {
    const auto equipped=gear("Hat",-1,1),stored=gear("Hat",-1,4);
    auto wearing=[](const Item& item) {
        const auto base=cat(101,6);
        Details info;
        Outfit slots;
        Bytes result;
        CHECK(describe(base,info,&slots));
        slots[0]=item;
        CHECK(return_cat(base,base,slots,result));
        return result;
    };
    DB db(home(100,10));
    db.put_cat(1,wearing(equipped));
    db.file("inventory_storage",bucket({stored}));
    const auto image=db.bytes();
    const auto mine=picks(image);
    Loadout kit{mine,10,"alley.gon",{}};
    kit.cats[0].record=wearing(stored);
    OK(verify_private_loadout(image,mine,kit));
    kit.cats[0].record=wearing(gear("Hat",-1,2));
    CHECK(verify_private_loadout(image,mine,kit));

    // Losing the item on this trip should remove the storage copy only.
    Party p;
    p.day=10; p.gold=100; p.food=109; p.separate=true;
    p.keys={1,2,9,10}; p.identities={101,102,201,202};
    p.carried.push_back({stored,0,0,0});
    DB finish(home(100,10));
    finish.put_cat(1,cat(101,6,1));
    Result r;
    OK(settle(image,mine,p,false,finish.bytes(),r));
    CHECK(r.debits.size()==1 && r.debits[0].bucket==0 && r.debits[0].index==0 &&
          r.debits[0].before.bytes==stored.bytes && r.debits[0].after.empty());
    DB after(r.updated);
    Details info;
    Outfit slots;
    CHECK(after.inventory()==bucket({}) && describe(after.record(1),info,&slots));
    CHECK(slots[0].bytes==equipped.bytes);

    // An older journal can already contain the unverified condition rejected
    // above. With no exact source, historical settlement keeps its slot rule.
    p.carried[0].item=gear("Hat",-1,2);
    OK(settle(image,mine,p,false,finish.bytes(),r));
    CHECK(r.debits.size()==1 && r.debits[0].bucket==2 && r.debits[0].index==0 &&
          r.debits[0].before.bytes==equipped.bytes);
}

void wire() {
    using namespace mgmp::continuity;
    Setup s(false);
    auto now=s.peers;
    now.key[1]=99;
    Secret proof{},other{};
    CHECK(authenticate(s.log,now,300,false,proof));
    CHECK(authenticate(s.log,now,300,false,other) && same_proof(proof,other));
    CHECK(authenticate(s.log,now,300,true,other) && !same_proof(proof,other));
    CHECK(authenticate(s.log,now,301,false,other) && !same_proof(proof,other));
    CHECK(!authenticate(s.log,s.peers,300,false,other));
    for (int i=0;i<5;++i) {
        auto bad=now;
        switch(i) {
        case 0: ++bad.guest;break;
        case 1: std::swap(bad.guest,bad.host);break;
        case 2: bad.guest=bad.host=0;break;
        case 3: ++bad.build;break;
        case 4: ++bad.resources;break;
        }
        CHECK(!authenticate(s.log,bad,300,false,other));
    }
    auto copied=s.log;
    copied.partners.key[12]^=2;
    CHECK(authenticate(copied,now,300,false,other) && !same_proof(proof,other));
    copied=s.log; ++copied.run;
    CHECK(authenticate(copied,now,300,false,other) && !same_proof(proof,other));
    for (int i=int(Kind::Auth);i<=int(Kind::Suggest);++i) {
        Packet p{};
        p.kind=Kind(i);p.proof=proof;p.id=100;p.ticket=3;
        p.point={2,28,1,{{2,7,5,4},{55,77,99}}};
        p.available={123,456};p.retry=p.yes=true;
        if (p.kind>Kind::Match) p.epoch=15;
        const bool host=p.valid(true);
        Bytes bytes;
        ExpeditionMsg m{};
        CHECK(p.encode(300,host,m,bytes));
        Packet got;
        CHECK(got.decode(m,host) && got.kind==p.kind && got.id==p.id && p.epoch==got.epoch);
        if (p.kind==Kind::Stage || p.kind==Kind::Suggest) CHECK(got.point.target==p.point.target);
        if (p.kind==Kind::Inventory) CHECK(got.available==p.available);
        if (p.kind>Kind::Match && p.kind!=Kind::AtMenu) CHECK(!got.decode(m,!host));
        for (uint32_t n=0;n<bytes.size();++n) {
            m.size[0]=n;
            m.hash=savefile_hash(m.data,n);
            CHECK(!got.decode(m,host));
        }
        bytes.push_back(4);m.data=bytes.data();m.size[0]=uint32_t(bytes.size());m.hash=digest(bytes);
        CHECK(!got.decode(m,host));
    }
    Packet p;
    p.kind=Kind::Inventory;p.ticket=3;p.id=35;p.available={3,3};
    CHECK(!p.valid(true));
    p.available.clear();
    auto& r=p.review;
    r.image=22;r.root=17;r.head=29;
    for (uint32_t i=0;i<kMaxLoot;++i) r.picks.push_back(i);
    Bytes bytes;
    ExpeditionMsg m{};
    CHECK(p.encode(300,true,m,bytes));
    Packet got;
    CHECK(got.decode(m,true) && got.review.picks==r.picks);
    p.review.applied=1;CHECK(!p.valid(true));
    p.review.approvals=3;CHECK(p.valid(true));
    p.review.picks.push_back(4200);CHECK(!p.valid(true));
}

void marker() {
    Setup s(false);
    const auto& party=s.t.party();
    MapKit kit;
    OK(read_map_kit(s.merged,party,kit));
    CHECK(kit.roster.size()==4);
    const auto bag=bucket({gear("WaterBottle_Half")});
    kit.buckets[0]=bag;
    kit.balances={14,22,1};
    Details id;
    CHECK(describe(kit.roster[0].record,id));
    kit.roster[0].record=cat(id.identity,6,1,0,"Hat");
    Bytes image;
    OK(refresh_map_kit(s.merged,party,kit,image));
    DB before(s.merged),after(image);
    CHECK(after.inventory("chapter_map")==before.inventory("chapter_map"));
    CHECK(after.inventory("inventory_backpack")==bag && after.value("adventure_coins")==14 &&
          after.value("adventure_food")==22 && after.value("adventure_furniture_boxes")==1);
    CHECK(after.record(kit.roster[0].key)==kit.roster[0].record);
    for (int i=0;i<5;++i) {
        auto bad=kit;
        if (!i) bad.roster.pop_back();
        if (i==1) bad.roster[1].record=bad.roster[0].record;
        if (i==2) bad.buckets[2]={1,2};
        if (i==3) bad.balances[1]=-1;
        if (i==4) std::swap(bad.roster[0],bad.roster[1]);
        Bytes stale;
        CHECK(refresh_map_kit(s.merged,party,bad,stale) && stale.empty());
    }
    CHECK(get(s.slot)==s.original[0]);
}
void points() {
    Setup s(false);
    Journal other;
    CHECK(other.open(s.slot,0)==Suspended::Adventure);
    CHECK(other.partners.matches(s.peers) && other.partners.key==s.peers.key);
    ++s.peers.guest;
    CHECK(!other.partners.matches(s.peers));
    CHECK(other.open(s.slot,1)==Suspended::Damaged && !other.active());
    CHECK(other.open(s.slot,0)==Suspended::Adventure);
    std::vector<uint64_t> ids;
    Trip re;
    OK(other.restore(re));
    CHECK(re.stage()==Stage::Loading && re.party().keys==s.t.party().keys &&
          re.id()==s.t.id() && re.party().identities==s.t.party().identities);
    Bytes last;
    for (int i=2;i<8;++i) {
        DB change(s.merged);
        change.set("adventure_started",1);
        change.set("adventure_coins",i);
        auto image=change.bytes();
        Point p{uint64_t(i),digest(image),uint64_t(i>2),{{3,14,8,86},{1,2,3}}};
        CHECK(p.target.battle());
        auto bad=p; bad.exhausted=16;
        CHECK(other.stage(bad,image,re.party()));
        bad=p; bad.target.node.index=14;
        CHECK(other.stage(bad,image,re.party()));
        bad=p; bad.image=digest(s.original[0]);
        CHECK(other.stage(bad,s.original[0],re.party()));
        auto stale=other;
        OK(other.stage(p,image,re.party()));
        OK(other.commit(p,re.party()));
        CHECK(stale.commit(p,re.party()));
        CHECK(other.open(s.slot,0)==Suspended::Adventure);
        ids=other.available(re.party());
        CHECK(ids.size()==size_t((std::min)(i,3)) && ids[0]==p.id(re.id()));
        CHECK(other.stage(p,image,re.party()));
        CHECK(other.read(p,re.party(),last) && image==last);
        const auto point=p.id(re.id()),opening=point^73;
        CHECK(!other.remember_opening(point,0) && !other.remember_opening(point+1,opening));
        CHECK(other.remember_opening(point,opening));
        CHECK(other.open(s.slot,0)==Suspended::Adventure && other.points.back().opening==opening);
        CHECK(other.remember_opening(point,opening) && !other.remember_opening(point,opening+1));
        CHECK(other.points.back().id(re.id())==point);
    }
    wchar_t filename[80]{};
    swprintf_s(filename,L"%016llx.%016llx.point",re.id(),ids[0]);
    last.back()^=1;
    write(s.dir/L"mgmp_runs"/filename,last);
    CHECK(other.open(s.slot,0)==Suspended::Adventure);
    auto available=other.available(re.party());
    CHECK(available.size()==2 && available[0]==ids[1]);
    CHECK(other.select(ids.front(),re.party(),last));
    OK(other.select(ids[1],re.party(),last));
    CHECK(DB(last).value("adventure_coins")==6 && other.sequence==7);
    auto manifest=s.dir/L"mgmp_runs"/L"steamcampaign01.sav.p51";
    auto bytes=get(manifest),bad=bytes;
    bad[60]^=1;
    write(manifest,bad);
    Journal probe;
    CHECK(probe.open(s.slot,0)==Suspended::Damaged && !probe.active());
    CHECK(!other.finish(true));
    write(manifest,bytes);
    write(s.slot,s.original[1]);
    CHECK(other.restore(re) && !other.finish(true));
    write(s.slot,s.original[0]);
    CHECK(other.finish(true) && get(s.slot)==s.original[0]);
    CHECK(other.open(s.slot,0)==Suspended::None);
}
void draft(Trip host,Trip guest,const std::vector<uint32_t>& order) {
    ExpeditionMsg m{};
    CHECK(host.review_hash()==guest.review_hash());
    for (int i=0;i<2;++i) {
        CHECK(guest.receipt(m) && host.acknowledge(m));
        CHECK(host.receipt(m) && guest.acknowledge(m));
    }
    for (auto index:order) {
        CHECK(host.my_turn()!=guest.my_turn() && host.drafting() && guest.drafting());
        auto& who=host.my_turn()?host:guest;
        auto& peer=host.my_turn()?guest:host;
        CHECK(!who.approve(m));
        OK(who.pick(index,m));
        OK(peer.accept_decision(m));
        CHECK(host.review_hash()==guest.review_hash());
    }
    for (const auto* side:{&host,&guest}) {
        const auto& r=side->result();
        CHECK(!side->drafting() && !side->can_apply());
        SettlementAudit audit;
        OK(audit_settlement(side->baseline(),r.updated,audit,r.debits,side->selected()));
        CHECK(result_matches(audit,side->selected(),side->guest(),r));
    }
    CHECK(host.approve(m));
    OK(guest.accept_decision(m));
    CHECK(!host.can_apply() && !guest.can_apply() && guest.approve(m));
    OK(host.accept_decision(m));
    CHECK(host.can_apply() && guest.can_apply());
}
void backpack_pair() {
    auto item=[](int condition,uint32_t pos) {
        auto it=gear("Tea",1,uint8_t(condition));
        std::memcpy(it.bytes.data()+it.bytes.size()-6,&pos,sizeof pos);
        return it;
    };
    const auto original=item(1,50);
    DB db(home(100,10));
    db.file("inventory_storage",bucket({original}));
    const auto image=db.bytes();
    const auto mine=picks(image);
    Party p;
    p.day=10; p.gold=100; p.food=109; p.separate=true;
    p.keys={1,2,9,10}; p.identities={101,102,201,202};
    p.carried.push_back({original,0,0,4});
    DB back(home(100,10));
    back.put_cat(1,cat(101,6,1));
    MapKit kit;
    kit.roster.assign(mine.begin(),mine.end());
    kit.buckets={bucket({item(0,50),item(1,53)}),bucket({}),bucket({})};
    Result r;
    for (bool reverse:{false,true}) {
        Items items={item(3,203),item(1,200)};
        if (reverse) std::reverse(items.begin(),items.end());
        back.file("inventory_storage",bucket(items));
        const auto final=back.bytes();
        CHECK(settle(image,mine,p,false,final,r));
        OK(settle(image,mine,p,false,final,r,{},&kit));
        CHECK(r.debits.size()==1 && r.debits[0].after.bytes==item(3,50).bytes);
        CHECK(r.choices.size()==1 && r.choices[0].item.bytes==item(1,200).bytes);
    }
    auto reject=[&](const MapKit& bad) {
        CHECK(settle(image,mine,p,false,back.bytes(),r,{},&bad));
        CHECK(r.pending.empty() && r.updated.empty());
    };
    for (auto invalid:{bucket({item(1,53)}),bucket({item(1,50),item(1,53)}),
                       bucket({item(0,53),item(1,50)}),bucket({item(0,50),item(1,54)}),
                       bucket({gear("Tea",2,0),item(1,53)}),Bytes{1,2}}) {
        auto bad=kit;
        bad.buckets[0]=invalid;
        reject(bad);
    }
    auto extra=kit;
    extra.buckets[2]=bucket({original});
    reject(extra);
    extra=kit;
    extra.roster.front().record=cat(101,6,1,0,"Tea");
    reject(extra);
    p.carried.push_back({original,1,2,4});
    reject(kit);
    p.carried.pop_back();
    back.file("inventory_storage",bucket({item(3,203),item(1,200),item(1,201)}));
    reject(kit);
    back.file("inventory_storage",bucket({item(3,203)}));
    back.file("inventory_trash",bucket({item(1,200)}));
    reject(kit);
}

void bonus_return() {
    Setup h(false,true),g(true,true);
    const auto& party=h.t.party();
    CHECK(party.carried.size()==5 && !party.carried[0].bonus && !party.carried[1].bonus);
    for (size_t i=2;i<5;++i) CHECK(party.carried[i].bonus && party.carried[i].owner==0);
    const auto& record=h.kits[0].cats[0].record;
    auto names=[&](const char* name,int rank) {
        return launch_bonus_names(with_passive(record,name,rank));
    };
    CHECK(names("Smash",2)==std::vector<std::string>(3,"Stick"));
    CHECK(names("Smash",0).empty() && names("Smash",3).empty() && names("Other",1).empty());
    CHECK(names("WeaponMaster",1)==std::vector<std::string>{"Pipe"});
    CHECK(names("Host",2)==std::vector<std::string>{"SpiderWebber"});
    CHECK(names("Survivalist",2)==std::vector<std::string>(4,"FoodBig"));
    auto food=std::vector<std::string>(6,"FoodMedium");
    food.push_back("WaterBottle_Full");
    CHECK(names("Survivalist",1)==food);
    auto oversized=h.kits[0];
    oversized.bag.push_back(grant());
    CHECK(verify_private_loadout(h.original[0],h.t.selected(),oversized));
    auto stale=h.kits[0];
    stale.bag[0].bytes.back()=1;
    CHECK(verify_private_loadout(h.original[0],h.t.selected(),stale));
    auto foreign=h.kits[1];
    foreign.bag.push_back(grant());
    CHECK(verify_private_loadout(h.original[1],picks(h.original[1]),foreign));
    // Extra, pre-sorted, previously owned and other-player copies must
    // never inherit an allowance. Preserve the old serial numbering.
    auto kits=h.kits;
    auto sorted=grant(),used=grant();
    sorted.bytes[sorted.bytes.size()-6]=0;
    used.bytes.back()=1;
    kits[0].bag={sorted,used,gear("Stick",4),grant(),grant(),grant(),grant()};
    kits[1].bag={grant()};
    Items bag=kits[0].bag;
    bag.push_back(grant());
    DB db(h.merged);
    db.file("inventory_backpack",bucket(bag));
    Party mixed;
    OK(inspect_launch(db.bytes(),kits,party.keys,mixed));
    CHECK(mixed.carried.size()==10);
    for (size_t i=0;i<10;++i) CHECK(mixed.carried[i].bonus==(i>=5 && i<8));

    db.set("on_adventure",0);db.set("house_gold",125);db.set("house_food",127);
    db.file("house_state",room({1,2,9,10}));
    db.file("inventory_backpack",bucket({}));
    db.file("inventory_storage",bucket({gear("A")}));
    db.file("inventory_trash",bucket({gear("Stick",3),gear("Stick",3)}));
    const auto image=db.bytes();
    ExpeditionMsg m{};
    m.op=Op::Return;m.run=h.t.id();m.hash=digest(image);
    m.exhausted=uint64_t(1)<<4; // a pre-fix journal may mark an absent gift
    Trip resumed;
    OK(h.log.restore(resumed));
    CHECK(resumed.loaded(h.log.launch));
    OK(resumed.checkpoint(m,image));
    OK(g.t.checkpoint(m,image));
    for (const auto* t:{&resumed,&g.t}) {
        const auto& r=t->result();
        CHECK(r.gold==25 && r.food==14 && r.debits.size()==1 && r.choices.size()==3);
        CHECK(r.debits.front().serial==size_t(t->guest()));
        CHECK(std::count_if(r.choices.begin(),r.choices.end(),
            [](const Choice& c){return c.item.name=="Stick";})==2);
    }
    draft(resumed,g.t,{2,1,0});
    Result bad;
    // Reproduce R1's missing-original refusal. Genuine unknown stock
    // still aborts settlement, including when its serial was exhausted.
    auto legacy=party;
    legacy.carried[4].bonus=false;
    legacy.exhausted=m.exhausted;
    CHECK(settle(h.original[0],h.t.selected(),legacy,false,image,bad));
    CHECK(bad.updated.empty() && bad.pending.empty());
    CHECK(get(h.slot)==h.original[0] && get(g.slot)==g.original[1]);
}
// Prior returns can be pinned before delivery, or interrupted between the
// two writes. Build both old receipts independently of the live code.
void prior_review(bool guest,bool food80=false) {
    Setup s(guest);
    DB db(s.merged);
    db.set("on_adventure",0);db.set("house_gold",139);db.set("house_food",138);
    db.file("house_state",room({1,2,9,10}));
    const auto image=db.bytes();
    Review old{};
    old.split_food=!food80;
    old.image=digest(image);
    std::vector<uint64_t> ids{s.log.launch,s.log.launch,old.image,0,
        savefile_hash(old.worn.data(),sizeof(old.worn)),0,0};
    if (food80) {ids.push_back(39);ids.push_back(23);}
    old.root=old.head=savefile_hash(ids.data(),uint32_t(ids.size()*sizeof(uint64_t)));
    uint8_t bytes[512]{};
    Writer w(bytes,sizeof(bytes));
    old.encode(w);
    CHECK(w.ok && w.len>=16 && (std::all_of(bytes+8,bytes+16,[](uint8_t b){return !b;})==!food80));
    OK(s.log.pin(old,image));
    CHECK(s.log.open(s.slot,0)==Suspended::Settlement && s.log.review.split_food==!food80);
    Trip loaded;
    OK(s.log.restore(loaded));
    CHECK(!loaded.drafting() && !loaded.can_apply() && loaded.result().gold==39);
    const auto award=uint32_t(food80?23:(guest?15:14));
    CHECK(loaded.party().legacy_progress && loaded.result().food==award);
    Review wrong=old,unused;
    wrong.split_food=food80;
    CHECK(s.log.record(wrong) && !reconcile_review(old,wrong,guest,unused));
    auto invalid=s.log;
    invalid.review=wrong;
    Trip refused;
    CHECK(invalid.restore(refused) && get(s.slot)==s.original[guest]);
    old.approvals=3;
    OK(s.log.record(old));
    OK(s.log.restore(loaded));
    CHECK(s.log.authorize());
    OK(loaded.apply());
    CHECK(DB(get(s.slot)).value("house_food")== (guest?209:109)+award);
    CHECK(s.log.open(s.slot,0)==Suspended::Settlement);
    OK(s.log.restore(loaded));
    CHECK(loaded.stage()==Stage::Applied && !loaded.can_apply());
}
void awards(bool guest) {
    Setup s(guest,false,true);
    DB db(s.merged);
    db.set("on_adventure",0);db.set("house_gold",139);db.set("house_food",138);
    db.put_cat(2,growing_cat(102,8,1));
    db.put_cat(10,growing_cat(202,8,3));
    db.file("house_state",room({1,2,9}));
    Result absent;
    OK(settle(s.original[guest],s.t.selected(),s.t.party(),guest,db.bytes(),absent));
    CHECK(!absent.arrived[3].info.identity && !absent.arrived[3].detailed);
    db.file("house_state",room({1,2,9,10}));
    db.file("inventory_storage",bucket({gear("A"),gear("B")}));
    const auto final=db.bytes();
    ExpeditionMsg m{};
    m.op=Op::Return;m.run=s.t.id();m.hash=digest(final);
    OK(s.t.checkpoint(m,final));
    auto verify_growth=[](const Trip& trip) {
        for (int i=0;i<4;++i) {
            const auto& a=trip.party().departed[i];
            const auto& b=trip.result().arrived[i];
            CHECK(a.info.identity==trip.party().identities[i] && b.info.identity==a.info.identity);
            if (!(i%2)) {CHECK(!a.detailed && !b.detailed);continue;}
            CHECK(a.detailed && b.detailed && a.info.level==1 && b.info.level==i+1);
            CHECK(!a.profile.growth[0] && b.profile.growth[0]==i && b.profile.injury[1]==-i);
            CHECK(a.profile.active[0]=="Jump" && b.profile.active[0]=="Bolt");
            CHECK(a.profile.passive_rank[0]==1 && b.profile.passive_rank[0]==2);
        }
    };
    verify_growth(s.t);
    Review state{};
    state.image=m.hash;
    state.root=state.head=s.t.review_hash();
    CHECK(s.log.record(state) && s.log.pin(state,s.merged));
    OK(s.log.pin(state,final));
    auto archive=s.dir/L"mgmp_returns"/L"0000000000000400.return.savbackup";
    CHECK(std::filesystem::remove(archive)); // interrupted archive after journal commit
    CHECK(s.log.open(s.slot,0)==Suspended::Settlement && s.log.available(s.t.party()).empty());
    Trip loaded;
    OK(s.log.restore(loaded));
    verify_growth(loaded);
    CHECK(get(archive)==final);
    CHECK(loaded.drafting() && loaded.result().choices.size()==2 && loaded.result().gold==39 &&
          loaded.result().food==23);
    CHECK(loaded.apply());
    for (int i=0;i<2;++i) {
        Review shorter=state;
        shorter.pending=uint32_t(1-i);
        if (loaded.my_turn()) {
            OK(s.log.record(shorter));
            OK(loaded.pick(shorter.pending,m));
        } else {
            m.op=Op::Pick;m.hash=loaded.review_hash();m.pick=shorter.pending;
            OK(loaded.accept_decision(m));
        }
        state.picks.push_back(shorter.pending);
        state.head=loaded.review_hash();
        Review merge;
        CHECK(reconcile_review(shorter,state,!i,merge) && merge.fingerprint()==state.fingerprint());
        CHECK(reconcile_review(state,shorter,i!=0,merge));
        CHECK(!reconcile_review(shorter,state,i!=0,merge));
        shorter.pending=kMaxLoot;
        CHECK(!reconcile_review(shorter,state,!i,merge));
        OK(s.log.record(state));
        OK(s.log.restore(loaded));
        CHECK(loaded.picked()==i+1u);
    }
    CHECK(!loaded.can_apply() && !s.log.authorize());
    state.approvals=3;
    OK(s.log.record(state));
    OK(s.log.restore(loaded));
    CHECK(loaded.can_apply());
    Journal stale=s.log;
    CHECK(s.log.authorize() && !stale.finish(true) && !s.log.finish(true));
    CHECK(s.log.open(s.slot,0)==Suspended::Settlement && s.log.writing());
    OK(s.log.restore(loaded));
    CHECK(loaded.can_apply() && get(s.slot)==s.original[guest]); // intent alone never pays
    OK(loaded.apply());
    const auto updated=get(s.slot);
    // Simulate crash after rename, before recording a receipt.
    CHECK(s.log.open(s.slot,0)==Suspended::Settlement);
    OK(s.log.restore(loaded));
    CHECK(loaded.stage()==Stage::Applied && !loaded.can_apply() && get(s.slot)==updated);
    verify_growth(loaded);
    CHECK(!s.log.finish(true));
    OK(loaded.apply());
    CHECK(get(s.slot)==updated && get(loaded.backup())==s.original[guest]);
    state.applied=s.log.side();
    OK(s.log.record(state));
    CHECK(!s.log.finish(true) && !s.log.finish(false));
    write(s.slot,s.original[guest]);
    CHECK(s.log.restore(loaded)); // cannot replay a paid reward onto a rolled back save
    write(s.slot,updated);
    state.applied=3;
    OK(s.log.record(state));
    OK(s.log.restore(loaded));
    CHECK(loaded.remote_applied() && loaded.stage()==Stage::Applied);
    CHECK(s.log.finish(false) && get(s.slot)==updated);
}
}
int wmain(int argc,wchar_t** argv) {
    if ((argc==3 || argc==4) && !wcscmp(argv[1],L"--check-copy")) {
        const wchar_t* number=argc==4?argv[3]:L"1";
        CHECK(number[0]>=L'1' && number[0]<=L'9' && !number[1]);
        const int slot=number[0]-L'1';
        Journal book;
        Trip trip;
        const Path path=argv[2];
        const auto before=get(path);
        CHECK(book.open(path,slot)==Suspended::Adventure);
        OK(book.restore(trip));
        Bytes map;
        CHECK(book.read(book.points.back(),trip.party(),map));
        CHECK(before==get(path));
        printf("Resume %s %016llx %016llx %llu %u %u\n", book.guest?"guest":"host", book.run,
               book.points.back().image, book.points.back().seq, unsigned(book.points.back().target.node.node_count),
               unsigned(bool(book.partners.host || book.partners.guest)));
        const auto& point=book.points.back();
        if (point.target.battle())
            printf("Battle node %u type %u opening %016llx\n",point.target.node.index,point.target.node.type,point.opening);
        if (point.target.node.type==9)
            printf("Event node %u type 9\n",point.target.node.index);
        printf("Verified slot %d, generation %llu, target %u, party %zu, map %zu bytes\n",
               slot+1,book.sequence,book.points.back().target.node.type,trip.party().keys.size(),map.size());
        for (int i=0;i<2;++i) {
            printf("side %d: day %u, backpack %zu",i,book.kits[i].day,book.kits[i].bag.size());
            for (const auto& gear:book.kits[i].bag) printf(" %s",gear.name.c_str());
            puts("");
        }
        return 0;
    }
    if ((argc==5 || argc==6) && !wcscmp(argv[1],L"--replay-return")) {
        const wchar_t* number=argc==6?argv[5]:L"1";
        CHECK(number[0]>=L'1' && number[0]<=L'9' && !number[1]);
        // Use a copied host slot and journal, a native return and the other
        // player's private home. The guest's launch archives go to scratch.
        // The supplied files are read-only. All guest writes stay in scratch.
        Journal book;
        Trip host,guest;
        const Path path=argv[2];
        const auto before=get(path),image=get(argv[3]),other=get(argv[4]);
        CHECK(book.open(path,number[0]-L'1')==Suspended::Adventure && !book.guest);
        OK(book.restore(host));
        CHECK(host.loaded(book.launch));
        Scratch scratch;
        Bytes launch;
        CHECK(read_archive(path,book.run,Archive::Launch,launch));
        write(scratch.slot,other);
        guest.begin(true,book.run);
        OK(guest.enter_home(scratch.slot,0,&other));
        OK(guest.depart(book.kits[1].cats,other));
        ExpeditionMsg m{};
        m.run=book.run;m.op=Op::Joint;m.hash=book.launch;
        std::copy(book.keys.begin(),book.keys.end(),m.keys);
        OK(guest.joint(book.kits,m,launch));
        Journal guest_book;
        OK(guest_book.start(guest,book.kits,book.partners));
        CHECK(guest.loaded(book.launch));
        const auto& p=book.points.back();
        const auto& party=host.party();
        Bytes map;
        CHECK(p.target.node.type==4 && book.read(p,party,map));
        OK(guest_book.stage(p,map,guest.party()));
        OK(guest_book.commit(p,guest.party()));
        MapKit kit;
        OK(read_map_kit(map,party,kit));
        m={};m.run=book.run;m.op=Op::Return;m.hash=digest(image);m.exhausted=p.exhausted;
        for (const auto& c:kit.roster) {
            const auto pos=std::find(party.keys.begin(),party.keys.end(),c.key);
            CHECK(pos!=party.keys.end());
            const auto n=pos-party.keys.begin();
            Bytes raw;
            CHECK(preview_raw(c.record,party.identities[n],raw));
            CHECK(worn_hints(raw,party.identities[n],m.worn.data()+5*n));
        }
        printf("Generation %llu, exhausted %llx\n",p.seq,p.exhausted);
        for (auto& x:party.carried)
            printf("side=%d %s %s\n",x.owner,x.bonus?"bonus":"original",x.item.name.c_str());
        for (auto* side:{&host,&guest}) {
            OK(side->checkpoint(m,image));
            const auto& r=side->result();
            printf("side=%d gold=%u food=%u changes=%zu worn=%zu draft=%zu\n",
                   int(side->guest()),r.gold,r.food,r.debits.size(),r.worn.size(),r.choices.size());
            printf("progress entries=%zu partial=%d\n",r.permanent.entries.size(),int(r.permanent.partial));
            for (const auto& entry:r.permanent.entries) printf("progress %s\n",entry.c_str());
            for (const auto& name:r.permanent.milestones) printf("milestone %s\n",name.c_str());
            for (const auto& d:r.debits)
                printf("return %s condition=%d\n",d.before.name.c_str(),
                       d.after.empty()?-1:int(d.after.bytes.back()));
        }
        std::vector<uint32_t> order;
        for (const auto& x:host.result().choices) {
            order.push_back(uint32_t(order.size()));
            printf("pick %s condition=%d\n",x.item.name.c_str(),int(x.item.bytes.back()));
        }
        // Exercise a restart mid-settlement on the disposable guest copy only.
        Review review{};
        review.image=m.hash;review.worn=m.worn;review.exhausted=m.exhausted;
        review.root=review.head=guest.review_hash();
        OK(guest_book.pin(review,image));
        CHECK(guest_book.open(scratch.slot,0)==Suspended::Settlement);
        Trip restored;
        OK(guest_book.restore(restored));
        CHECK(restored.stage()==Stage::Review && restored.review_hash()==guest.review_hash());
        int runs=0;
        do {
            draft(host,guest,order);
            ++runs;
        } while (order.size()<=6 && std::next_permutation(order.begin(),order.end()));
        CHECK(get(path)==before && get(argv[3])==image && get(argv[4])==other);
        printf("Paired settlement replays and audits passed: %d\n",runs);
        return 0;
    }
    if (argc==2 && !wcscmp(argv[1],L"--prior-review")) {
        prior_review(false);
        prior_review(true);
        prior_review(false,true);
        prior_review(true,true);
        return 0;
    }
    if (argc==2 && !wcscmp(argv[1],L"--native-bag-use")) {
        native_bag_first_use();
        return 0;
    }
    if (argc==2 && !wcscmp(argv[1],L"--native-first-use")) {
        native_first_use();
        return 0;
    }
    if (argc==2 && !wcscmp(argv[1],L"--bonus")) {
        bonus_return();
        puts("Native launch grants, mixed inventory and paired return passed.");
        return 0;
    }
#ifdef MGMP_GEAR_EVIDENCE
    if (argc==2 && !wcscmp(argv[1],L"--gear-diagnostics")) {
        diagnostics();
        return 0;
    }
#endif
    CHECK(argc==1);
    backpack_pair();
    private_gear();replace_worn_copy();wire();marker();points();awards(false);awards(true);
    puts("P51 local journals, damaged-generation fallback, choice ACKs and post-rename recovery passed.");
}
