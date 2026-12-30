#include "expedition_fixtures.h"
#include "mgmp_recovery.h"
using namespace fixture;
static void extra(DB& d) {
    d.exec("CREATE TABLE furniture(key INTEGER PRIMARY KEY,data BLOB) STRICT;"
           "CREATE TABLE winning_teams(key INTEGER PRIMARY KEY,data BLOB) STRICT;");
    d.put("INSERT INTO furniture VALUES(1,?)",Bytes{5,7});
}
int main() {
    DB a(home(100,10)),b(home(200,90));extra(a);extra(b);
    b.set("BonusBirdsKilled",5);
    const auto host=a.bytes(),guest=b.bytes();
    Keys keys{};
    Bytes house;
    OK(assemble(host,picks(host),picks(guest),90,keys,house));
    auto start=launch(house,Keys{2,10,9,1});
    DB late(start),finish(house);
    late.set("BonusBirdsKilled",1);
    finish.set("BonusBirdsKilled",1);
    finish.set("house_gold",139);finish.set("house_food",134);
    finish.set("current_day",11);
    for (int i=0;i<4;++i) {
        auto key=keys[i], id=uint64_t(i<2?101:201)+i%2;
        late.put_cat(key,cat(id,i%2?8:6,3,0,i==1?"Helm":i==3?"Bow":""));
        finish.put_cat(key,cat(id,i%2?8:6,4,2));
    }
    finish.file("inventory_storage",bucket({gear("Helm"),gear("Bow")}));
    auto before=late.bytes(),after=finish.bytes();
    Recovery r;
    OK(recover_adventure(host,guest,start,before,after,39,29,r));
    CHECK(r.bird && r.overnight_food==4);
    for (int i=0;i<2;++i) {
        const auto& result=r.sides[i];
        CHECK(result.stored.size()==1 && result.stored.front().name==(i?"Bow":"Helm"));
        CHECK(result.gold==(i?19:20) && result.food==(i?15:14));
        CHECK(DB(result.updated).value("BonusBirdsKilled")==(i?6:1));
        SettlementAudit audit;
        bool bird=false;
        const auto& original=i?guest:host;
        OK(audit_recovery(original,result.updated,audit,bird));
        CHECK(audit.changed.size()==2 && audit.day==(i?90:10) && bird);
        DB bad(result.updated);
        bad.exec("DELETE FROM furniture");
        CHECK(audit_recovery(original,bad.bytes(),audit,bird));
        DB other(result.updated);
        other.set("BonusBirdsKilled",20);
        CHECK(audit_recovery(original,other.bytes(),audit,bird));
    }
    const auto recovered=r.sides[0].updated;
    CHECK(recover_adventure(recovered,guest,start,before,after,39,29,r));
    CHECK(r.sides[0].updated.empty() && r.sides[1].updated.empty());
    CHECK(recover_adventure(guest,host,start,before,after,39,29,r));
    CHECK(recover_adventure(host,host,start,before,after,39,29,r));
    CHECK(recover_adventure(host,guest,start,before,after,38,29,r));
    CHECK(recover_adventure(host,guest,start,before,after,39,30,r));
    CHECK(recover_adventure(host,guest,start,before,before,39,29,r));
    finish.file("inventory_storage",bucket({gear("Unclaimed")}));
    CHECK(recover_adventure(host,guest,start,before,finish.bytes(),39,29,r));
    late.put_cat(9,cat(1008,6,3));
    CHECK(recover_adventure(host,guest,start,late.bytes(),after,39,29,r));
    CHECK(a.bytes()==host && b.bytes()==guest);
    std::puts("Offline recovery: matching, separate homes, draft refusal, bounds, tamper and duplicate checks passed.");
}
