// Synthetic in-memory v19 homes for the offline tools. No actual slots.
#include "progress_fixtures.h"
#include <io.h>
#include <fcntl.h>

int main(int argc,char** argv) {
    using namespace fixture;
    if (argc!=2) return 1;
    const std::string mode=argv[1];
    DB db(home(100,10));
    auto second=cat(102,8,1,0,"Helmet");
    db.put_cat(2,second);
    db.set("house_storage_upgrades",1);
    db.set("mapflag_DesertUnlocked",1);
    db.file("inventory_storage",bucket({gear("Stick",4),gear("Stick",3),gear("Tome")}));
    db.file("inventory_backpack",bucket({gear("Boots")}));
    if (mode=="changed") {
        db.set("house_gold",94);
        db.set("mapflag_LabUnlocked",1);
        db.put_cat(2,cat(102,8,2,0,"Boots"));
        db.file("house_state",room({2,8,3,1}));
        db.file("inventory_backpack",bucket({gear("Helmet")}));
        db.file("inventory_storage",bucket({gear("Stick",4),gear("Stick",2),gear("Tome")}));
    } else if (mode=="intro") {
        const auto s=state(3,42,true,"sewers",true,0,UINT32_MAX,true);
        db.file("npc_progress",s.npc);
        db.file("unlocks",s.unlocks);
    } else if (mode=="journal" || mode=="hard-journal") {
        const auto s=state(3,42,false,"sewers",true,0,mode=="journal"?UINT32_MAX:0);
        db.file("npc_progress",s.npc);
        db.file("unlocks",s.unlocks);
        for (const auto& [k,n]:s.flags) db.set(k,n);
    } else if (mode=="outdoor") {
        db.file("house_state",room({1,2,3,4,5},2));
    } else if (mode=="twin") {
        db.put_cat(2,cat(101,8));
    } else if (mode=="quest") {
        auto item=gear("Quest");
        item.bytes[item.bytes.size()-2]=1;
        db.file("inventory_storage",bucket({item}));
    } else if (mode=="guest" || mode=="guest-start" || mode=="guest-other" || mode=="guest-journal") {
        db.set("current_day",90);
        db.put_cat(1,cat(301,87,1,0,"Shield"));
        db.put_cat(2,cat(302,87));
        db.set("mapflag_DesertUnlocked",0);
        if (mode=="guest-journal") seed_journal(db,1,97,1);
        else if (mode!="guest") private_scene(db,true,mode=="guest-start"?"alley":"desert");
    } else if (mode=="adventure" || mode=="extra-item") {
        private_scene(db,false,"alley");
        if (mode=="extra-item") db.file("inventory_backpack",bucket({gear("Unowned")}));
    } else if (mode!="home") return 1;
    _setmode(_fileno(stdout),_O_BINARY);
    const auto image=db.bytes();
    return std::fwrite(image.data(),1,image.size(),stdout)==image.size()?0:1;
}
