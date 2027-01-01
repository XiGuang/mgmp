#include "mgmp_item_text.h"
#include <cstdio>
#include <cstdlib>
#include <io.h>
#include <fcntl.h>

#define CHECK(expr) do { if (!(expr)) {std::fprintf(stderr,"line %d: %s\n",__LINE__,#expr);return 1;} } while(0)
int main(int argc,char** argv) {
    mgmp::ItemText data;
    if (argc==2 && std::string(argv[1])=="--local") {
        // Optional offline check. Read length-prefixed resources from stdin
        // without copying anything from the installation into the project.
        _setmode(_fileno(stdin),_O_BINARY);
        data.load([](const std::string&) {
            unsigned size=0;
            if (std::fread(&size,4,1,stdin)!=1 || !size || size>64*1024*1024) std::exit(1);
            std::string raw(size,' ');
            if (std::fread(raw.data(),1,size,stdin)!=size) std::exit(1);
            return raw;
        });
        CHECK(std::fgetc(stdin)==EOF);
        size_t names=0,descs=0;
        for (const auto& row:data.keys) {
            if (data.lookup(row.first,false,true)!=row.first) ++names;
            if (!data.lookup(row.first,true,true).empty()) ++descs;
        }
        std::printf("keys %zu, items %zu, translated %zu, effects %zu\n",data.text.size(),data.keys.size(),names,descs);
        CHECK(descs>500 && names>500);
        CHECK(data.active_keys.size()>500 && data.passive_keys.size()>200);
        for (bool zh:{false,true}) {
            auto basic=data.skill("ABILITY","Bolt",0,zh);
            auto upgraded=data.skill("ABILITY","Bolt2",0,zh);
            CHECK(!basic.name.empty() && (!zh || basic.name!="Bolt") && !basic.desc.empty());
            CHECK(upgraded.name==basic.name && upgraded.rank==2 && !upgraded.desc.empty());
            auto passive=data.skill("PASSIVE","Micronaps",1,zh);
            auto promoted=data.skill("MUTATION","Micronaps",2,zh);
            CHECK(passive.name!="Micronaps" && !passive.desc.empty());
            CHECK(promoted.name==passive.name && !promoted.desc.empty() && promoted.desc!=passive.desc);
        }
        for (auto name:{"AngelWing","SoulJar","D6","LeatherArmor","FoodMedium","FishHook","Chainsaw","Glue","CardboardMask"}) {
            auto desc=data.lookup(name,true,true);
            CHECK(!desc.empty() && desc.find("[img:")==std::string::npos);
            std::printf("%s %s\n",name,data.lookup(name,false,true).c_str());
        }
        return 0;
    }
    data.load([](const std::string& path)->std::string {
        if (path=="data/text/combined.csv")
            return "KEY,en,zh-cn\nITEM_WING_NAME,Wing,羽翼\nITEM_WING_DESC,Fly,飞行\n";
        if (path=="data/items/trinkets.gon")
            return "LuckyFeather { name \"ITEM_WING_NAME\" desc \"ITEM_WING_DESC\" }";
        return {};
    });
    CHECK(data.lookup("LuckyFeather",false,true)=="羽翼");
    CHECK(data.lookup("LuckyFeather",true,true)=="飞行");
    mgmp::ItemText legacy;
    CHECK(legacy.csv("KEY,en,notes,zh\r\nITEM_WING_NAME,Wing,,\r\nITEM_WING_DESC,Fly,,\r\n"));
    legacy.definitions("LuckyFeather { name \"ITEM_WING_NAME\" desc \"ITEM_WING_DESC\" }");
    CHECK(legacy.lookup("LuckyFeather",false,true)=="Wing");
    CHECK(legacy.lookup("LuckyFeather",true,true)=="Fly");
    CHECK(!data.csv("KEY,xx\n"));
    CHECK(data.csv("KEY,zh-cn,en\r\nARMOR_SAMPLE_NAME,样例,Sample\r\n"
        "ARMOR_SAMPLE_DESC,\"第一行\r\n[s:.7]第​二,行[/s] [img:str]+2\",Effect\n"
        "ITEM_OTHER_NAME,,\"Other \"\"item\"\"\"\nITEM_OTHER_DESC,次数{aux},Charges\n"));
    data.definitions("Hat_A {\n name \"ARMOR_SAMPLE_NAME\"\n passive { name \"other\" }\n desc \"ARMOR_SAMPLE_DESC\"\n}\n");
    CHECK(data.lookup("Hat_A",false,true)=="样例");
    CHECK(data.lookup("Hat_A",true,true)=="第一行 第二,行 力量+2");
    CHECK(data.lookup("Sample",true,false)=="Effect");
    CHECK(data.lookup("Other",false,true)=="Other \"item\"");
    CHECK(data.lookup("Other",true,true)=="次数（依实例而定）");
    CHECK(data.lookup("Unknown",false,true)=="Unknown" && data.lookup("Unknown",true,true).empty());
    CHECK(data.csv("KEY,en,zh-cn\nCAT_CLASS_SAMPLE_NAME,Sample,职业\nABILITY_TEST_NAME,Test,技能\n"
        "AREA_NAME_ALLEY,The Alley,小巷\nABILITY_TEST_DESC,Strike,攻击\n"
        "ABILITY_TEST2_DESC,Strike twice,攻击两次\nPASSIVE_BIRD_NAME,Bird,小鸟\n"
        "PASSIVE_BIRD_DESC,Watch,观察\nPASSIVE_BIRD2_DESC,Observe twice,观察两次\n"
        "PASSIVE_ONLY_DESCRIPTION,Default language,\nMUTATION_TAIL_1_DESC,Tail,尾巴\n"));
    CHECK(data.translated("AREANAMEALLEY",true)=="小巷");
    CHECK(data.plain("{he} go",false)=="They go" && data.plain("{he}走",true)=="它走");
    data.definitions("Blade { kind weapon on_hit { kind head } } Charm { kind trinket } Unknown { kind special }");
    CHECK(data.item_slot("Blade")==3 && data.item_slot("Charm")==4);
    CHECK(data.item_slot("Unknown")==-1 && data.item_slot("Missing")==-1);
    data.skill_definitions("Hit { meta { name \"ABILITY_TEST_NAME\" desc \"ABILITY_TEST_DESC\" } }"
        " Hit2 { variant_of Hit meta { desc \"ABILITY_TEST2_DESC\" }"
        " fx { desc \"ABILITY_TEST_DESC\" } }",false);
    data.skill_definitions("Gaze { name \"PASSIVE_BIRD_NAME\" desc \"PASSIVE_BIRD_DESC\""
        " 1 { effect { desc \"ignore\" } } 2 { desc \"PASSIVE_BIRD2_DESC\" } }",true);
    auto hit=data.skill("ABILITY","Hit2",0,true);
    CHECK(hit.name=="技能" && hit.rank==2 && hit.desc=="攻击两次");
    CHECK(data.skill("ABILITY","Hit",0,false).desc=="Strike");
    CHECK(data.skill("PASSIVE","Gaze",1,true).desc=="观察");
    CHECK(data.skill("MUTATION","Gaze",2,false).desc=="Observe twice");
    CHECK(data.skill("MUTATION","Tail_1",1,true).desc=="尾巴");
    CHECK(data.skill("PASSIVE","Only",1,true).desc=="Default language");
    CHECK(data.skill("PASSIVE","Only",2,true).desc.empty());
    CHECK(data.skill("ABILITY","Unknown",0,false).desc.empty());
    CHECK(data.term("CATCLASS","Sample",true)=="职业");
    CHECK(data.term("ABILITY","Test",true)=="技能");
    CHECK(data.term("PASSIVE","NoSuchAbility",false)=="NoSuchAbility");
    data.definitions("Cap { con -2 int 1 passives { Hit { str 2 } } // dex 3\n spd 4 lck 1.2 }");
    data.definitions("Job { stat_mods { str 2 cha -1 } talk { str 99 } } Other { str 6 }",true);
    CHECK(data.gear_stats.at("Cap")==mgmp::ItemText::Stats({0,0,-2,1,4,0,0}));
    CHECK(data.collar_stats.at("Job")==mgmp::ItemText::Stats({2,0,0,0,0,-1,0}));
    CHECK(data.collar_stats.at("Other")[0]==0);
    return 0;
}
