// Only synthetic images under an exclusive temporary root. No installed
// game, Steam registry or native saves are read by this test.
#include "../tools/mgmp_recover.cpp"
#include "expedition_fixtures.h"
using namespace fixture;
namespace {
template<class F> bool stopped(F f) {
    try { f(); } catch (const std::exception&) { return true; }
    return false;
}
void extra_tables(DB& d) {
    d.exec("CREATE TABLE furniture(key INTEGER PRIMARY KEY,data BLOB) STRICT;"
           "CREATE TABLE winning_teams(key INTEGER PRIMARY KEY,data BLOB) STRICT;");
}
}
int main() {
    const auto root=fs::temp_directory_path()/("mgmp-check-install-"+
        std::to_string(GetCurrentProcessId())+"-"+std::to_string(GetTickCount64()));
    create(root);
    auto in=root/"inputs",out=root/"exported";
    create(in);
    DB h(home(100,10)),g(home(200,90));extra_tables(h);extra_tables(g);
    auto host=h.bytes(),guest=g.bytes();
    Bytes house;Keys keys;
    OK(assemble(host,picks(host),picks(guest),90,keys,house));
    auto start=launch(house,keys);
    DB late(start),finish(house);
    finish.set("house_gold",139);finish.set("house_food",138);
    for (int i=0;i<4;++i) {
        auto key=keys[i],id=uint64_t(i<2?101:201)+i%2;
        late.put_cat(key,cat(id,i%2?8:6,3,0));
        finish.put_cat(key,cat(id,i%2?8:6,4,2));
    }
    put(in/"host.sav",host);put(in/"guest.sav",guest);
    put(in/"departure.sav",start);put(in/"late.sav",late.bytes());
    put(in/"return.sav",finish.bytes());
    put_text(in/"host.log","INVSYNC -> inventory 5acd: 9/0/4 bytes (backpack/storage/trash), 39 coins 29 food 0 boxes\n"
        "FOLLOW -> node 7 (home) seed0=12\nHOUSE ReturnToHouseSuccess\n"
        "EXPEDITION Timed out waiting for the same checkpoint. Original preserved.\n");
    put_text(in/"guest.log","FOLLOW <- host entered node 7 (home) seed0=12\n"
        "INVSYNC <- inventory 5acd: 3/3 buckets applied, 39 coins 29 food 0 boxes\n"
        "EXPEDITION Partner cancelled. Original preserved.\n");
    recover(in,&out);
    CHECK(stopped([&]{recover(in,&out);}));
    auto world=root/"world",another=root/"other",backups=root/"backups";
    create(world);create(another);
    put(world/kBase,host);put(another/kBase,guest);
    auto b=check_package(world/kBase,out/"host");
    CHECK(stopped([&]{check_package(another/kBase,out/"host");}));
    CHECK(stopped([&]{check_package(world/kBase,out/"guest");}));
    const auto veto=[] {throw std::runtime_error("account changed");};
    const auto allow=[] {};
    CHECK(stopped([&]{install(b,world,backups,veto);}));
    CHECK(!fs::exists(world/kSlot) && !fs::exists(backups));
    CHECK(stopped([&]{install(b,another,backups,allow);}));
    put(world/L"steamcampaign02.sav-wal",Bytes{1});
    CHECK(stopped([&]{install(b,world,backups,allow);}));
    CHECK(!fs::exists(world/kSlot) && fs::remove(world/L"steamcampaign02.sav-wal"));
    install(b,world,backups,allow);
    CHECK(slot(world/kSlot)==b.restored && slot(world/kBase)==host);
    CHECK(stopped([&]{install(b,world,backups,allow);}));
    CHECK(slot(world/kSlot)==b.restored && slot(world/kBase)==host);
    auto remote=check_package(another/kBase,out/"guest");
    int step=0;
    CHECK(stopped([&]{install(remote,another,backups,[&] {
        if (++step==2) put(another/kSlot,guest);
    });}));
    CHECK(step==2 && slot(another/kSlot)==guest && slot(another/kBase)==guest);
    CHECK(fs::remove(another/kSlot));
    install(remote,another,backups,allow);
    CHECK(slot(another/kSlot)==remote.restored && slot(another/kBase)==guest);
    CHECK(fs::remove(in/"guest.log"));
    put_text(in/"guest.log","FOLLOW <- host entered node 7 (home) seed0=12\n"
        "INVSYNC <- inventory 5acd: 3/3 buckets applied, 39 coins 28 food 0 boxes\n"
        "EXPEDITION Partner cancelled. Original preserved.\n");
    CHECK(stopped([&]{recover(in,nullptr);}));
    CHECK(fs::equivalent(root.parent_path(),fs::temp_directory_path()) &&
          root.filename().string().rfind("mgmp-check-install-",0)==0);
    fs::remove_all(root);
    std::puts("New-slot install, changed account, busy slot, collision, log mismatch and repeated operation passed.");
}
