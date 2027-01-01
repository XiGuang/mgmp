// Local, test-only adapter to the mod's native parsers. No path arguments,
// slots, file writes, networking, or game initialization. One invocation can
// label two images consistently without exporting cat names or identities.
#include "mgmp_expedition_store.h"
#include "mgmp_lab_jobs.h"
#include "mgmp_save_pair.h"
#include "mgmp_progress_view.h"
#include "json.hpp"
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#include <cstdio>
#include <algorithm>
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
            if (!running) r["cats"].back()["saved_outdoor"]=c.saved_outdoor;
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
        const auto npc=block(),unlocks=block();
        const auto view=progress::observe(npc,unlocks);
        r["journal"]=nullptr;
        r["unlocks"]=nullptr;
        if (view.read_journal)
            r["journal"]={{"visited",view.visited},{"normal_clears",view.normal_clears},
                          {"mixed_clears",view.mixed_clears},
                          {"pending_jobs",view.pending_jobs},{"npc_goals",view.npc_goals},
                          {"pending_intros",view.pending_intros},{"seen_intros",view.seen_intros}};
        if (view.read_unlocks)
            r["unlocks"]={{"classes",view.jobs},{"bosses",view.bosses}};
        return r;
    }
};
unsigned index_of(const Json& n,size_t maximum) {
    require(n.is_number_unsigned() && n>=1 && n<=maximum,"invalid_index");
    return n.get<unsigned>()-1;
}

void emit_block(const Bytes& v) {
    const auto n=uint32_t(v.size());
    require(std::fwrite(&n,1,sizeof n,stdout)==sizeof n && std::fwrite(v.data(),1,n,stdout)==n,
            "write_error");
}

Bytes encode(const Items& items) {
    Bytes b(4);
    require(append_items(b,items),"invalid_inventory");
    return b;
}

// Plans only redistribute existing v5 records. There is deliberately no
// way to supply an item payload, a new identity, arbitrary SQL or a path.
void derive() {
    require(GetFileType(GetStdHandle(STD_OUTPUT_HANDLE))==FILE_TYPE_PIPE,"private_pipe_required");
    const auto image=block();
    Home h;
    require(!check_solo(image) && !read_home(image,h),"home_required");
    Items storage,bag;
    require(read_items(block(),storage) && read_items(block(),bag),"invalid_inventory");
    const auto raw=block(4096);
    require(std::fgetc(stdin)==EOF && std::feof(stdin),"unexpected_data");
    auto plan=Json::parse(raw,nullptr,false);
    require(plan.is_object() && plan.size()==5,"invalid_plan");
    for (auto field:{"pair","pack","unpack","swap_worn","unequip"})
        require(plan.contains(field) && plan[field].is_array(),"invalid_plan");
    const auto& ids=plan.at("pair");
    require(ids.size()==2 && ids[0]!=ids[1],"invalid_pair");
    Pair source;
    Outfit worn[2],prior[2];
    std::set<uint64_t> identities;
    for (const auto& c:h.cats) require(c.info.identity && identities.insert(c.info.identity).second,
                                     "duplicate_resident");
    for (unsigned i=0;i<2;++i) {
        source[i]=h.cats[index_of(ids[i],h.cats.size())].cat;
        Details d;
        require(describe(source[i].record,d,&worn[i]),"bad_resident");
        prior[i]=worn[i];
    }
    using Stock=std::multiset<Bytes>;
    auto stock=[&] {
        Stock all;
        for (const auto& cat:worn) for (const auto& item:cat)
            if (!item.empty()) all.insert(item.bytes);
        for (const auto* bucket:{&storage,&bag}) for (const auto& item:*bucket) all.insert(item.bytes);
        return all;
    };
    auto original=stock();
    auto take=[](Items& list,const Json& indices) {
        std::set<unsigned> used;
        Items moved,kept;
        for (const auto& n:indices) {
            unsigned i=index_of(n,list.size());
            require(used.insert(i).second,"duplicate_item");
            require(!list[i].quest(),"quest_item");
            moved.push_back(list[i]);
        }
        for (unsigned i=0;i<list.size();++i) if (!used.count(i)) kept.push_back(list[i]);
        list.swap(kept);
        return moved;
    };
    // Both sets of indices refer to the original buckets.
    const auto into_bag=take(storage,plan["pack"]),into_storage=take(bag,plan["unpack"]);
    bag.insert(bag.end(),into_bag.begin(),into_bag.end());
    storage.insert(storage.end(),into_storage.begin(),into_storage.end());
    require(bag.size()<=32,"backpack_limit");
    std::set<std::pair<unsigned,unsigned>> used;
    auto reserve=[&](unsigned cat,const Json& n) {
        require(n.is_number_unsigned() && n<5,"bad_slot");
        const unsigned slot=n.get<unsigned>();
        require(used.emplace(cat,slot).second,"duplicate_slot");
        require(!worn[cat][slot].quest(),"quest_item");
        return slot;
    };
    for (const auto& n:plan["swap_worn"]) {
        const unsigned slot=reserve(0,n);
        reserve(1,n);
        require(!worn[0][slot].empty() && !worn[1][slot].empty(),"empty_slot");
        std::swap(worn[0][slot],worn[1][slot]);
    }
    for (const auto& entry:plan["unequip"]) {
        require(entry.is_object() && entry.size()==2 && entry.contains("cat") &&
                entry.at("cat").is_number_unsigned() && entry.contains("slot"),"invalid_plan");
        const auto& cat=entry.at("cat");
        require(cat==ids[0] || cat==ids[1],"not_selected");
        const auto i=unsigned(cat==ids[1]);
        auto& item=worn[i][reserve(i,entry.at("slot"))];
        require(!item.empty(),"empty_slot");
        storage.push_back(item);
        item=Item{"",Bytes{5,0,0,0,0}};
    }
    require(original==stock(),"inventory_changed");
    Loadout kit;
    kit.day=uint32_t(h.day);
    kit.cats=source;
    kit.bag=bag;
    for (unsigned i=0;i<2;++i) {
        bool changed=false;
        for (unsigned j=0;j<5;++j) changed|=prior[i][j].bytes!=worn[i][j].bytes;
        if (!changed) continue;
        const auto& before=source[i].record;
        auto& after=kit.cats[i].record;
        Bytes restored,raw_before,raw_restored;
        Details d;
        require(describe(before,d) && return_cat(before,before,worn[i],after) &&
                return_cat(before,after,prior[i],restored) &&
                preview_raw(before,d.identity,raw_before) && preview_raw(restored,d.identity,raw_restored) &&
                raw_before==raw_restored,"outfit_roundtrip");
    }
    require(!verify_private_loadout(image,source,kit),"loadout_rejected");
    // Only return the two selected records and buckets to the local parent
    // process. It must match each original row and independently check the DB.
    const auto stash=encode(storage),packed=encode(bag);
    _setmode(_fileno(stdout),_O_BINARY);
    emit_block(stash);
    emit_block(packed);
    for (unsigned i=0;i<2;++i) {
        emit_block(source[i].record);
        emit_block(kit.cats[i].record);
    }
}
Json rehearse(bool single) {
    auto raw=block(1024);
    const auto request=Json::parse(raw,nullptr,false);
    require(request.is_object(),"invalid_plan");
    auto selection=[&](const char* side) {
        require(request.contains(side) && request[side].is_array() && request[side].size()==2,
                "invalid_pair");
        return std::array<unsigned,2>{index_of(request[side][0],4096),index_of(request[side][1],4096)};
    };
    save_pair::Peer host,guest;
    host.begin(block(),selection("host"),false);
    const auto first=block();
    Json report;
    if (single) {
        const bool carry=request.contains("carry") && request.at("carry")==true;
        require(request.size()==(carry?2u:1u) && !first.empty(),"invalid_plan");
        host.departure(first);
        report={{"verified_cats",2},{"bag",host.kit.bag.size()}};
        if (carry) {
            // The source bag comes from the re-derived home, not from the
            // live client. Native sorting can change. Reserve each copy once.
            Items planned,remaining=host.kit.bag;
            const auto raw=block();
            require(read_items(raw,planned) && planned.size()<=32,"invalid_inventory");
            for (const auto& item:planned) {
                auto found=std::find_if(remaining.begin(),remaining.end(),
                    [&](const Item& it){return item.same_departure_copy(it);});
                require(found!=remaining.end(),"planned_item_missing");
                remaining.erase(found);
            }
            report["carried"]=planned.size();
        }
    } else {
        require(request.size()==4 && request.contains("act") && request.contains("difficulty") &&
                request["difficulty"].is_number_unsigned() && request["difficulty"]<=3,"invalid_plan");
        const auto act=uint8_t(index_of(request["act"],3)+1);
        guest.begin(block(),selection("guest"),true);
        const auto second=block();
        require(first.empty()==second.empty(),"incomplete_starts");
        save_pair::agree(host,guest,act,request["difficulty"].get<uint8_t>());
        report={{"verified_cats",4},{"owners",{2,2}},{"common_mask",host.mask & guest.mask},
                {"day_mismatch",host.trip.home().day!=guest.trip.home().day},
                {"normal_only",host.mask==1 || guest.mask==1},{"round",host.vote.view().round},
                {"joint_launch",!first.empty()}};
        if (!first.empty()) report["shared_bag"]=save_pair::replay(host,guest,first,second);
    }
    require(std::fgetc(stdin)==EOF && std::feof(stdin),"unexpected_data");
    return report;
}
} // namespace

int main(int argc,char** argv) {
    _setmode(_fileno(stdin),_O_BINARY);
    try {
        require(argc==2,"invalid_mode");
        const std::string_view mode=argv[1];
        if (mode=="--pair" || mode=="--launch") {
            const auto out=rehearse(mode=="--launch").dump();
            return std::fputs(out.c_str(),stdout)==EOF?1:0;
        }
        if (mode=="--derive") {derive();return 0;}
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
      catch (const save_pair::Error& e) { std::fputs(e.reason,stderr); }
      catch (...) { std::fputs("probe_error",stderr); }
    return 1;
}
