#include "mgmp_route_label.h"
#include "mgmp_gpak.h"
#include <windows.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <filesystem>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr,"line %d: %s\n",__LINE__,#x); std::exit(1); } } while(0)

namespace mgmp {
void log_line(const char*,const char*,...) {}
namespace menu {
ItemText db;
bool zh=true;
const ItemText& catalog() { return db; }
bool chinese() { return zh; }
}
}
using namespace mgmp;
using namespace mgmp::menu;

// Use the actual reader for both the fixture and optional installation test.
int wmain(int argc,wchar_t** argv) {
    if (argc==2) {
        const auto start=std::chrono::steady_clock::now();
        GpakReader reader(argv[1]);
        auto read=[&](const std::string& f){return reader.text(f);};
        db.load(read);
        index_route_names(db,read);
        CHECK(db.item_slot("Antenna")==0 && db.item_slot("LionMane")==2);
        CHECK(db.item_slot("GlassShard")==3 && db.item_slot("RatTail")==4);
        CHECK(db.skill("ABILITY","BasicMelee",0,true).name=="近身攻击");
        CHECK(db.skill("ABILITY","DefaultMove",0,true).name=="移动");
        CHECK(!db.skill("ABILITY","Bolt2",0,true).desc.empty());
        CHECK(!db.skill("PASSIVE","Micronaps",2,true).desc.empty());
        CHECK(route_label("alley.gon")=="小巷");
        CHECK(route_label("desert.gon")=="沙漠");
        CHECK(route_label("lab.gon")=="实验室");
        zh=false;
        CHECK(route_label("alley.gon")=="The Alley");
        std::printf("%zu catalog keys, %zu starting maps in %.1f ms\n",db.text.size(),db.route_areas.size(),
            std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count());
        return 0;
    }
    wchar_t dir[MAX_PATH]{},tmp[MAX_PATH]{};
    CHECK(GetTempPathW(MAX_PATH,dir) && GetTempFileNameW(dir,L"mgt",0,tmp));
    const std::pair<std::string,std::string> files[]={
        {"textures/test","padding"},
        {"data/maps/alley.gon","  area_name\tAREA_NAME_LABEL\r\nchapter 1\r\n"},
        {"data/maps/desert.gon","levels {\n area_name AREA_NAME_LABEL\n}"},
        {"data/maps/lab.gon","area_name AREA_NAME_LAB\n"},
        {"data/text/combined.csv","key,en,zh-cn\nAREA_NAME_LABEL,Alley,小巷\nAREA_NAME_LAB,Lab,\n"}
    };
    {
        std::ofstream f(std::filesystem::path(tmp),std::ios::binary);
        auto put=[&](auto value){f.write(reinterpret_cast<const char*>(&value),sizeof(value));};
        put(uint32_t(std::size(files)));
        for (const auto& [name,data]:files) {
            put(uint16_t(name.size())); f<<name; put(uint32_t(data.size()));
        }
        for (const auto& file:files) f<<file.second;
        CHECK(f.good());
    }
    {
        GpakReader reader(tmp);
        auto read=[&](const std::string& name){return reader.text(name);};
        CHECK(db.csv(read("data/text/combined.csv")));
        index_route_names(db,read);
        CHECK(db.route_areas.size()==2);
        CHECK(route_label("alley.gon")=="小巷" && route_label("data/maps/alley.gon")=="小巷");
        CHECK(route_label("desert.gon")=="desert.gon" && route_label("lab.gon")=="Lab");
        CHECK(route_label("../alley.gon")=="../alley.gon" && route_label("unknown")=="unknown");
        CHECK(route_conflict("alley.gon","").empty() && route_conflict("alley.gon","alley.gon").empty());
        CHECK(route_conflict("alley.gon","lab.gon").find("我方 小巷，队友 Lab")!=std::string::npos);
        CHECK(route_conflict("alley.gon","data/maps/alley.gon").find("data/maps/alley.gon")!=std::string::npos);
        zh=false;
        CHECK(route_label("alley")=="Alley");
        CHECK(read("data/maps/missing.gon").empty());
        CHECK(read("data/maps/alley.gon")==files[1].second);
        GpakReader icon(tmp,"textures/test");
        CHECK(icon.text("textures/test")=="padding");
    }
    std::filesystem::resize_file(tmp,std::filesystem::file_size(tmp)-1);
    CHECK(GpakReader(tmp).text("data/maps/alley.gon").empty());
    CHECK(DeleteFileW(tmp));
    return 0;
}
