// Local, test-only adapter to the mod's native parsers. No path arguments,
// slots, file writes, networking, or game initialization. One invocation can
// label two images consistently without exporting cat names or identities.
#include "mgmp_expedition_store.h"
#include "mgmp_lab_jobs.h"
#include "json.hpp"
#include <fcntl.h>
#include <io.h>
#include <cstdio>
#include <set>
#include <string_view>

namespace {
using namespace mgmp::expedition;
using Json=nlohmann::json;
struct Error { const char* reason; };
void require(bool ok,const char* reason) { if (!ok) throw Error{reason}; }

Bytes block(uint32_t limit=mgmp::kMaxSaveBytes) {
    uint32_t n=0;
    require(std::fread(&n,1,sizeof n,stdin)==sizeof n && n<=limit,"bad_block");
    Bytes b(n);
    require(!n || std::fread(b.data(),1,n,stdin)==n,"short_block");
    return b;
}

struct Labels {
    std::map<uint64_t,unsigned> cats;
    std::map<Bytes,unsigned> items;
    Json item(const Item& it) {
        if (it.empty()) return nullptr;
        const auto id=items.emplace(it.bytes,unsigned(items.size()+1)).first->second;
        auto name=it.name;
        if (name.size()>96 || name.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_")!=name.npos)
            name="unknown";
        return {{"item",name},{"variant",id},{"bytes",it.bytes.size()},{"quest",it.quest()},
                {"condition",it.bytes.back()}};
    }
    Json resident(const Candidate& c,unsigned handle) {
        Details d;
        Outfit outfit;
        require(describe(c.cat.record,d,&outfit) && d.identity && d.identity==c.info.identity,"bad_resident");
        const auto ref=cats.emplace(d.identity,unsigned(cats.size()+1)).first->second;
        const auto job=d.job=="Colorless" || mgmp::lab::job_id(d.job)?d.job:"unknown";
        Json row={{"ref",ref},{"cat",handle},{"job",job},{"level",d.level},{"birthday",d.birthday},
                  {"worn",Json::array()},{"attributes",nullptr}};
        for (const auto& it:outfit) row["worn"].push_back(item(it));
        CatProfile p;
        if (cat_profile(c.cat.record,p))
            row["attributes"]={{"base",p.base},{"growth",p.growth},{"injury",p.injury},
                               {"full_hp",p.full_hp()},{"hp",p.full_hp()?Json(nullptr):Json(p.hp)}};
        return row;
    }
    Json project() {
        const auto image=block();
        Home h;
        uint8_t mask=0;
        require(!check_solo(image),"unsupported_campaign");
        const auto meta=block(256);
        const bool running=!meta.empty();
        if (running) {
            auto m=Json::parse(meta,nullptr,false);
            require(m.is_object() && m.size()==4,"invalid_adventure");
            for (auto key:{"day","gold","food","count"})
                require(m.contains(key) && m[key].is_number_unsigned() && m[key]<=1000000000,
                        "invalid_adventure");
            require(m["day"]<=1000000 && m["count"]>=1 && m["count"]<=4,"invalid_adventure");
            h.day=m["day"];h.gold=m["gold"];h.food=m["food"];
            for (unsigned i=0;i<m["count"].get<unsigned>();++i) {
                Candidate c;
                c.cat.record=block(uint32_t(kRecordLimit));
                require(describe(c.cat.record,c.info),"bad_resident");
                h.cats.push_back(std::move(c));
            }
        } else {
            require(!read_home(image,h,true),"home_required");
            require(!starting_routes(image,mask),"invalid_route_flags");
        }
        Json r={{"day",h.day},{"gold",h.gold},{"food",h.food},{"routes",Json::array()},
                {"cats",Json::array()},{"inventory",Json::object()}};
        r["phase"]=running?"adventure":"home";
        r["roster"]=running?"adventure_party":"eligible_residents";
        if (running) r["routes"]=nullptr;
        if (mask&1) r["routes"].push_back("alley");
        if (mask&2) r["routes"].push_back("desert");
        if (mask&4) r["routes"].push_back("lab");
        std::set<uint64_t> identities;
        for (const auto& c:h.cats) {
            require(identities.insert(c.info.identity).second,"duplicate_resident");
            r["cats"].push_back(resident(c,unsigned(identities.size())));
        }
        for (auto key:{"storage","backpack","trash"}) {
            const auto bytes=block();
            Items parsed;
            require(bytes.empty() || read_items(bytes,parsed),"invalid_inventory");
            auto& bucket=r["inventory"][key]=Json::array();
            for (const auto& it:parsed) bucket.push_back(item(it));
        }
        // Only the mod's existing progress allowlist can leave this adapter.
        const auto raw=block(65536);
        auto flags=Json::parse(raw,nullptr,false);
        require(flags.is_object() && flags.size()<=512,"invalid_flags");
        r["flags"]=Json::object();
        for (const auto& [key,v]:flags.items()) if (progress::known(key)) {
            require(v.is_number_unsigned() && v<=1000000000,"invalid_flag_value");
            r["flags"][key]=v;
        }
        return r;
    }
};
} // namespace

int main(int argc,char** argv) {
    _setmode(_fileno(stdin),_O_BINARY);
    try {
        require(argc==2,"invalid_mode");
        const std::string_view mode=argv[1];
        require(mode=="--inspect" || mode=="--compare","invalid_mode");
        Labels labels;
        Json images=Json::array();
        images.push_back(labels.project());
        if (mode=="--compare") images.push_back(labels.project());
        require(std::fgetc(stdin)==EOF && std::feof(stdin),"unexpected_data");
        const auto out=images.dump();
        require(out.size()<=16*1024*1024,"oversized_projection");
        return std::fputs(out.c_str(),stdout)==EOF?1:0;
    } catch (const Error& e) { std::fputs(e.reason,stderr); }
      catch (...) { std::fputs("probe_error",stderr); }
    return 1;
}
