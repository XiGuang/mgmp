#include "expedition_fixtures.h"
#include "mgmp_expedition_model.h"
#include <fstream>

using namespace fixture;
using namespace mgmp;

namespace {
const Bytes host = home(100,10), guest = home(200,90);
const Pair mine = picks(host), theirs = picks(guest);

void inventory_format() {
    const auto sample = bucket({gear("Example",3),gear("Example",1,1)});
    Items items;
    for (size_t n=0; n<sample.size(); ++n)
        CHECK(!read_items(Bytes(sample.begin(),sample.begin()+n),items));
    auto invalid = sample;
    invalid[4] = 6;
    CHECK(!read_items(invalid,items));
    invalid = sample; invalid[8]=2;
    CHECK(!read_items(invalid,items));
    invalid = sample; invalid[16]=0xff;
    CHECK(!read_items(invalid,items));
    invalid = sample; invalid.push_back(0);
    CHECK(!read_items(invalid,items));
    invalid = sample; invalid[0]=1;
    CHECK(!read_items(invalid,items));
    CHECK(read_items(sample,items) && items.size()==2);
    CHECK(items[0].name==items[1].name && items[0].bytes!=items[1].bytes);
    CHECK(items[0].hint().fields!=items[1].hint().fields);
    auto copy = bucket({});
    CHECK(append_items(copy,items) && copy==sample);
    items[0].bytes.pop_back();
    CHECK(!append_items(copy,items) && copy==sample);
}

void conservation() {
    DB db(host);
    db.file("inventory_storage",bucket({gear("Borrowed"),gear("Old",4),gear("Double",1)}));
    db.file("inventory_trash",bucket({gear("Discard")}));
    auto original=db.bytes();
    Keys keys;
    Bytes stage;
    OK(assemble(original,mine,theirs,90,keys,stage));
    Party party;
    OK(inspect_party(stage,keys,mine,false,10,party));
    DB leaving(launch(stage,keys));
    leaving.file("inventory_backpack",bucket({gear("FromPrep")}));
    CHECK(verify_departure(leaving.bytes(),party));
    DB back(finish(stage));
    back.put_cat(1,cat(101,6,4,2,"Double"));
    back.put_cat(9,cat(201,6,6,2,"Borrowed"));
    back.put_cat(2,cat(102,8,2,0x20,"DeadGear"));
    Item quest=gear("Quest"); quest.bytes[quest.bytes.size()-2]=1;
    back.file("inventory_storage",bucket({gear("Old",2,1),gear("FromPrep"),gear("Double",1),
        gear("Discard"),gear("Original"),gear("Original"),gear("Auto",1),gear("Auto",3),
        gear("Same",2),gear("Same",2),quest}));
    back.file("inventory_backpack",bucket({gear("Recovered")}));
    back.file("inventory_trash",bucket({gear("NotLoot"),gear("Old",4),gear("Borrowed")}));
    WornGear hints{};
    hints[0]=gear("Vanished").hint();
    hints[6]=gear("Recovered").hint(); // dead cat, no claim
    hints[10]=gear("Auto",3).hint();
    hints[12]=gear("Borrowed").hint();
    Result a,b;
    OK(settle(original,mine,party,false,back.bytes(),a,hints));
    OK(settle(guest,theirs,party,true,back.bytes(),b,hints));
    for (auto* r : {&a,&b}) {
        CHECK(r->worn.size()==2 && r->worn[0].item.bytes==gear("Auto",3).bytes &&
              r->worn[0].cat==2 && r->worn[1].cat==0 && r->worn[1].item.name=="Double");
        CHECK(r->updated.empty() && r->choices.size()==4);
        CHECK(r->choices[0].item.bytes==gear("Auto",1).bytes);
        CHECK(r->choices[1].item.bytes==r->choices[2].item.bytes);
        CHECK(r->choices[3].item.name=="Recovered");
        CHECK(complete_loot(r==&b,*r) && r->updated.empty());
        for (int i=0;i<4;++i) r->choices[i].owner=i%2;
        OK(complete_loot(r==&b,*r));
        SettlementAudit audit;
        OK(audit_settlement(r==&b?guest:original,r->updated,audit));
        CHECK(result_matches(audit,r==&b?theirs:mine,r==&b,*r));
        ++audit.gold;
        CHECK(!result_matches(audit,r==&b?theirs:mine,r==&b,*r));
        --audit.gold;
        audit.gains.push_back(audit.gains.front());
        CHECK(!result_matches(audit,r==&b?theirs:mine,r==&b,*r));
        const auto image=r->updated;
        CHECK(complete_loot(r==&b,*r) && r->updated==image);
    }
    DB h(a.updated),g(b.updated);
    CHECK(h.record(1)==cat(101,6,4,2,"Double") && h.record(2)==mine[1].record);
    CHECK(g.record(1)==cat(201,86,6,2,"Original") && g.record(2)==theirs[1].record);
    CHECK(h.inventory()==bucket({gear("Borrowed"),gear("Old",4),gear("Double",1),
                                 gear("Original"),gear("Auto",1),gear("Same",2)}));
    CHECK(g.inventory()==bucket({gear("Auto",3),gear("Same",2),gear("Recovered")}));
    CHECK(h.inventory("inventory_trash")==db.inventory("inventory_trash"));
    CHECK(g.inventory("inventory_backpack")==bucket({}));
    SettlementAudit audit;
    DB tamper(a.updated);
    tamper.file("inventory_storage",bucket({}));
    CHECK(audit_settlement(original,tamper.bytes(),audit));
    DB misplaced(a.updated);
    misplaced.file("inventory_storage",db.inventory());
    misplaced.file("inventory_trash",bucket({gear("Discard"),gear("Original")}));
    CHECK(audit_settlement(original,misplaced.bytes(),audit));
    DB wrong_cat(a.updated);
    wrong_cat.put_cat(1,cat(808,6,5,2,"Double"));
    CHECK(audit_settlement(original,wrong_cat.bytes(),audit));
    DB house_changed(a.updated);
    house_changed.set("keep_me",0);
    CHECK(audit_settlement(original,house_changed.bytes(),audit));
    back.file("inventory_storage",Bytes{0,0,0,0,5});
    CHECK(settle(guest,theirs,party,true,back.bytes(),b,hints) && b.updated.empty());
    leaving.file("inventory_backpack",Bytes{1,0,0,0});
    CHECK(!verify_departure(leaving.bytes(),party));
}

void identical_gear() {
    DB db(host);
    db.put_cat(1,cat(101,6,0,0,"ThirdEye"));
    const auto original=db.bytes();
    const auto local=picks(original);
    Keys keys;
    Bytes stage;
    OK(assemble(original,local,theirs,90,keys,stage));
    Party party;
    OK(inspect_party(stage,keys,theirs,true,90,party));
    DB depart(launch(stage,keys));
    depart.put_cat(2,cat(102,8,0,0,"PaperArmor"));
    CHECK(verify_departure(depart.bytes(),party));
    DB back(stage);
    back.put_cat(1,cat(101,6,2,2));
    back.put_cat(2,cat(102,8,2,2));
    back.put_cat(10,cat(202,8,2,2));
    const auto eye=gear("ThirdEye"), armor=gear("PaperArmor");
    back.file("inventory_storage",bucket({eye,armor,eye,armor}));
    WornGear hints{};
    hints[2]=hints[17]=eye.hint();
    hints[7]=hints[18]=armor.hint();
    Result h,g;
    OK(settle(original,local,party,false,back.bytes(),h,hints));
    OK(settle(guest,theirs,party,true,back.bytes(),g,hints));
    for (auto* r : {&h,&g}) {
        CHECK(r->worn.size()==2 && r->choices.empty());
        CHECK(r->worn[0].cat==3 && r->worn[1].cat==3);
    }
    CHECK(DB(h.updated).inventory()==bucket({}));
    CHECK(DB(h.updated).record(1)==cat(101,6,2,2,"ThirdEye"));
    CHECK(DB(g.updated).inventory()==bucket({eye,armor}));
    // If only the original wearer had an eye, the second is loose loot.
    hints[17]={};
    OK(settle(original,local,party,false,back.bytes(),h,hints));
    CHECK(h.worn.size()==1 && h.choices.size()==1 && h.choices[0].item.name==eye.name);
    // Directly retained slots take priority over indistinguishable storage.
    back.put_cat(1,cat(101,6,2,2,"ThirdEye"));
    back.file("inventory_storage",bucket({eye}));
    OK(settle(original,local,party,false,back.bytes(),h,{}));
    CHECK(h.worn.empty() && h.choices.size()==1 && h.choices[0].item.name==eye.name);
    // Two new wearers and one surviving auto-stored item have no unique owner.
    hints={};
    hints[0]=hints[10]=gear("Ambiguous").hint();
    back.file("inventory_storage",bucket({gear("Ambiguous")}));
    OK(settle(original,local,party,false,back.bytes(),h,hints));
    CHECK(h.worn.empty() && h.choices.size()==1 && h.choices[0].item.name=="Ambiguous");
}

void changing_charges() {
    DB db(host);
    const auto full=gear("WaterBottle_Full",2), half=gear("WaterBottle_Half",1);
    db.file("inventory_storage",bucket({full,gear("EstusFlask_Full",3),gear("MoneyBag_Huge",75)}));
    const auto original=db.bytes();
    Keys keys;
    Bytes stage;
    OK(assemble(original,mine,theirs,90,keys,stage));
    Party party;
    OK(inspect_party(stage,keys,mine,false,10,party));
    DB back(stage);
    back.file("inventory_storage",bucket({half,gear("EstusFlask_Empty",0),gear("MoneyBag_Small",7)}));
    Result r;
    OK(settle(original,mine,party,false,back.bytes(),r));
    CHECK(r.choices.empty() && r.worn.empty() && DB(r.updated).inventory()==db.inventory());
    // One bottle brought, two returned. The new half bottle keeps its uses.
    back.file("inventory_storage",bucket({half,full}));
    WornGear hints{};
    hints[11]=half.hint();
    OK(settle(guest,theirs,party,true,back.bytes(),r,hints));
    CHECK(r.worn.size()==1 && r.worn[0].cat==2 && r.worn[0].item.bytes==half.bytes);
    CHECK(r.choices.empty() && DB(r.updated).inventory()==bucket({half}));

    // Real alley run: one at home, two at departure, then one full and
    // one half (worn by the hunter). Neither is a new reward.
    DB depart(launch(stage,keys));
    depart.file("inventory_backpack",bucket({full}));
    CHECK(verify_departure(depart.bytes(),party));
    CHECK(party.brought.at(full.stock_name()).count==2);
    for (bool visitor : {false,true}) {
        const auto& src=visitor ? guest : original;
        OK(settle(src,visitor ? theirs : mine,party,visitor,back.bytes(),r,hints));
        CHECK(r.worn.empty() && r.choices.empty() && DB(r.updated).inventory()==DB(src).inventory());
    }
    // Still recognize a genuine third bottle, without fabricating charges.
    back.file("inventory_storage",bucket({full,half,full}));
    OK(settle(guest,theirs,party,true,back.bytes(),r,hints));
    CHECK(r.worn.size()==1 && r.worn[0].item.bytes==half.bytes && r.choices.empty());
}

void full_storage() {
    Keys keys;
    Bytes stage;
    OK(assemble(host,mine,theirs,90,keys,stage));
    Party party;
    OK(inspect_party(stage,keys,theirs,true,90,party));
    DB local(guest);
    const auto full = bucket(Items(9,gear("Local")));
    local.file("inventory_storage",full);
    local.file("inventory_trash",bucket({gear("Prior")}));
    Result r;
    OK(settle(local.bytes(),theirs,party,true,finish(stage),r));
    CHECK(r.overflow.size()==1 && r.overflow.front().name=="OtherItem");
    SettlementAudit audit;
    OK(audit_settlement(local.bytes(),r.updated,audit));
    CHECK(result_matches(audit,theirs,true,r) && audit.overflow==1);
    DB copy(r.updated);
    CHECK(copy.inventory()==full && copy.record(1)==cat(201,86,6,2,"Original"));
    CHECK(copy.inventory("inventory_trash")==bucket({gear("Prior"),gear("OtherItem")}));
    local.set("house_storage_upgrades",1);
    OK(settle(local.bytes(),theirs,party,true,finish(stage),r));
    CHECK(r.overflow.empty() && r.stored.size()==1 && r.stored[0].name=="Original");
    CHECK(DB(r.updated).record(1)==cat(201,86,6,2,"OtherItem"));
}

void transcript() {
    const auto dir=std::filesystem::temp_directory_path() /
        ("mgmp-draft-"+std::to_string(GetCurrentProcessId())+"-"+std::to_string(GetTickCount64()));
    CHECK(std::filesystem::create_directory(dir));
    Trip h,g;
    for (Trip* t : {&h,&g}) {
        t->begin(t==&g,33);
        const auto& data=t->guest()?guest:host;
        const auto path=dir/(t->guest()?"campaign02.sav":"campaign01.sav");
        std::ofstream stream(path,std::ios::binary);
        CHECK(stream.write(reinterpret_cast<const char*>(data.data()),data.size()));
        stream.close();
        OK(t->select_slot(path,int(t->guest())));
        CHECK(t->toggle(0) && t->toggle(1));
        OK(t->lock());
    }
    ExpeditionMsg m;
    Bytes buf,stage;
    CHECK(g.offer(m,buf));
    OK(h.accept_offer(m));
    const auto locked=m;
    OK(h.accept_offer(locked));
    auto changed=locked;
    ++changed.keys[1];
    CHECK(h.accept_offer(changed));
    changed=locked;
    ++changed.day;
    CHECK(h.accept_offer(changed));
    buf.back()^=1;
    CHECK(h.accept_offer(locked));
    buf.back()^=1;
    ExpeditionMsg ack{};
    CHECK(h.receipt(ack) && ack.op==Op::OfferAck && !g.offer_acknowledged());
    ++ack.hash;
    CHECK(!g.acknowledge(ack));
    --ack.hash;
    ++ack.run;
    CHECK(!g.acknowledge(ack));
    --ack.run;
    CHECK(g.acknowledge(ack) && g.acknowledge(ack) && g.offer_acknowledged());
    OK(h.create_party(m,stage));
    OK(h.accept_offer(locked));
    CHECK(!h.can_assemble() && h.stage()==Stage::Staging);
    OK(g.checkpoint(m,stage));
    CHECK(g.receipt(m) && h.acknowledge(m) && h.receipt(m) && g.acknowledge(m));
    auto checkpoint=[&](Op op,const Bytes& image) {
        m={}; m.run=33; m.op=op; m.hash=savefile_hash(image.data(),uint32_t(image.size()));
        OK(h.checkpoint(m,image)); OK(g.checkpoint(m,image));
    };
    checkpoint(Op::Launch,launch(stage,h.party().keys));
    DB back(finish(stage));
    back.file("inventory_storage",bucket({gear("One"),gear("Two")}));
    checkpoint(Op::Return,back.bytes());
    CHECK(g.receipt(m) && h.acknowledge(m) && h.receipt(m) && g.acknowledge(m));
    CHECK(g.receipt(m) && h.acknowledge(m));
    CHECK(!g.my_turn() && !g.approve(m) && h.receipt(m) && m.op==Op::ReviewOpen);
    auto wrong=m;
    ++wrong.hash;
    CHECK(!g.acknowledge(wrong) && !g.my_turn() && g.acknowledge(m));
    CHECK(!h.my_turn() && g.my_turn() && !h.approve(m) && h.apply());
    CHECK(h.pick(1,m));
    OK(g.pick(1,m));
    CHECK(g.accept_decision(m)); // wrong sender or stale transcript
    auto stale=m;
    m.pick=99;
    CHECK(h.accept_decision(m) && !h.picked());
    m=stale; m.op=Op::Approve;
    CHECK(h.accept_decision(m) && !h.remote_approved());
    OK(h.accept_decision(stale));
    CHECK(h.accept_decision(stale) && h.picked()==1);
    CHECK(h.pick(1,m)); // already taken
    OK(h.pick(0,m));
    OK(g.accept_decision(m));
    CHECK(h.approve(m) && h.apply());
    stale=m; stale.hash^=3;
    CHECK(g.accept_decision(stale) && !g.remote_approved());
    OK(g.accept_decision(m));
    CHECK(g.apply() && !g.can_apply());
    CHECK(g.approve(m)); OK(h.accept_decision(m));
    CHECK(g.can_apply() && h.can_apply() && !std::filesystem::exists(dir/"mgmp_backups"));
    g.abort(); h.abort();
    CHECK(h.apply() && g.apply());
    for (auto* t : {&h,&g}) {
        Bytes b;
        OK(read_slot(t->path(),b));
        CHECK(b==(t->guest()?guest:host));
        CHECK(std::filesystem::remove(t->path()));
    }
    CHECK(std::filesystem::remove(dir));
}
}

int main() {
    inventory_format();
    conservation();
    identical_gear();
    changing_charges();
    full_storage();
    transcript();
    std::puts("Equipment accounting, native buckets, ownership and mutual approvals passed");
}
