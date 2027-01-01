#include "progress_fixtures.h"
#include <algorithm>
#include <set>
using namespace fixture;
namespace p=mgmp::expedition::progress;


int main() {
    const auto me=state(1,42),start=state(6,77);
    auto finish=state(7,89,true);
    const auto expected=state(2,42,false,"sewers",true);
    // Prior repair manifests can still be verified, but their inherited NPC
    // queue is never accepted by a live settlement.
    auto legacy=p::merge(me,start,finish,true);
    CHECK(legacy.npc==state(2,42,true).npc);
    CHECK(!p::audit(me,state(2,42,true),legacy));
    auto d=p::merge(me,start,finish);
    CHECK(!d.partial && d.npc==expected.npc && d.unlocks==expected.unlocks);
    CHECK(d.milestones.size()==1 && d.milestones[0]=="clear sewers");
    CHECK(d.flags==expected.flags && std::set<std::string>(d.entries.begin(),d.entries.end()).size()==d.entries.size());
    CHECK(p::audit(me,expected,d));
    CHECK(!p::audit(me,finish,d)); // foreign shops, NPC prefix and counts
    CHECK(!p::audit(expected,me,d));
    CHECK(p::merge(me,start,start).entries.empty());
    CHECK(p::merge(expected,finish,finish).entries.empty());
    CHECK(!p::known("NPCRSTRACKER_purchase_item_b") && !p::known("mapflag_Invented"));
    CHECK(!p::known("house_pipe_unlocked") && !p::known("current_day"));
    auto forged=expected;
    forged.npc.back()^=1;
    CHECK(!p::audit(me,forged,d));
    forged=expected;
    forged.flags["sfunlockcounter_song_unlock_sewers"]=9999;
    CHECK(!p::audit(me,forged,d));
    for (auto* blob:{&finish.npc,&finish.unlocks}) {
        const auto bytes=*blob;
        for (size_t n:{size_t(0),size_t(1),size_t(8),bytes.size()/2}) {
            blob->resize(n);
            auto bad=p::merge(me,start,finish);
            CHECK(bad.partial && bad.npc.empty() && bad.flags.empty() && bad.unlocks.empty());
            *blob=bytes;
        }
        (*blob)[0]++;
        CHECK(p::merge(me,start,finish).partial);
        *blob=bytes;
    }
    // A host's existing Tracy goal produces no new delta. A freshly queued
    // introduction is partial evidence only. Neither transfers to the guest.
    auto prior=state(6,77,false,"sewers",true,0,UINT32_MAX,true);
    auto earned=state(7,89,false,"sewers",true,0,UINT32_MAX,true);
    auto existing=p::merge(me,prior,earned),fresh=p::merge(me,start,earned);
    CHECK(!existing.partial && fresh.partial);
    for (const auto* result:{&existing,&fresh}) {
        CHECK(result->npc==expected.npc && result->unlocks==expected.unlocks);
        CHECK(result->flags==expected.flags && result->milestones==std::vector<std::string>{"clear sewers"});
    }
    auto advanced=state(12,31,true);
    auto delta=p::merge(advanced,start,finish);
    CHECK(delta.npc==state(13,31,true,"sewers",true).npc && !delta.flags.count("mapflag_CavesUnlocked"));
    // An advanced player's unlock counter needn't move for a joint win.
    auto old=state(8,11,false,"alley"),next=state(9,11,false,"alley");
    const std::string queen="sfunlockcounter_boss_unlock_queenhippo";
    old.flags[queen]=next.flags[queen]=3;
    auto beginner=state(1,9,false,"alley"),veteran=beginner;
    // An Alley-only guest's first Sewers clear. The host had all four
    // unlocks before departure, so a diff of host unlocks alone is empty.
    auto first=p::merge(beginner,prior,earned);
    CHECK(!first.partial && first.unlocks==expected.unlocks && first.flags.at("mapflag_CavesUnlocked")==1);
    CHECK(first.flags.at("mapflag_HardPathUnlocked")==1 && first.flags.at("sfunlockcounter_boss_unlock_ratking")==1);
    auto credited=beginner;
    credited.npc=first.npc;
    credited.unlocks=first.unlocks;
    for (const auto& [k,n]:first.flags) credited.flags[k]=n;
    CHECK(p::audit(beginner,credited,delta) && !delta.partial);
    CHECK(delta.milestones==std::vector<std::string>{"clear sewers"});
    CHECK(p::merge(credited,earned,earned).entries.empty());
    veteran.flags[queen]=2;
    auto a=p::merge(veteran,old,next),b=p::merge(beginner,old,next);
    CHECK(a.flags.at(queen)==3 && b.flags.at(queen)==1 && !a.unlocks.empty() && b.unlocks.empty());
    CHECK(a.milestones==b.milestones);
    auto saved=veteran;
    saved.npc=a.npc;saved.unlocks=a.unlocks;
    for (const auto& [k,n]:a.flags) saved.flags[k]=n;
    CHECK(p::audit(veteran,saved,delta));
    auto again=p::merge(saved,old,next);
    CHECK(!again.flags.count(queen) && again.unlocks.empty());
    // One shared clear cannot inherit a host's complementary chapter.
    auto caves=state(2,7,false,"caves"),won=state(3,7,false,"caves");
    won.flags["mapflag_DesertUnlocked"]=1;
    CHECK(!p::merge(me,caves,won).flags.count("mapflag_DesertUnlocked"));
    auto other=me;
    other.flags["map_unlock_desert_chaptertrack_boneyard"]=1;
    CHECK(p::merge(other,caves,won).flags.at("mapflag_DesertUnlocked")==1);
    auto personal=start;
    personal.npc=state(6,29,true).npc;
    personal.flags["mapflag_CavesUnlocked"]=1;
    personal.flags["unlock_beanies_chaptertrack_caves"]=1;
    CHECK(p::merge(me,start,personal).entries.empty());
    auto skip=p::merge(me,start,state(8,12));
    CHECK(skip.partial && skip.entries.empty());
    // The same Alley increment on a host with both marks already set
    // cannot identify the route or transfer a hard clear to the beginner.
    auto both=state(5,77,false,"alley",false,0,0),repeat=state(6,77,false,"alley",false,0,0);
    for (auto* x:{&both,&repeat}) {
        x->flags["mapflag_HardPathUnlocked"]=1;
        x->flags[queen]=3;
    }
    beginner.flags[queen]=1;
    auto mixed=p::merge(beginner,both,repeat);
    CHECK(!mixed.flags.count("mapflag_HardPathUnlocked") && mixed.unlocks.empty());
    CHECK(mixed.partial && mixed.milestones.empty() && mixed.npc.empty() && !mixed.flags.count(queen));
    both.npc=state(5,77,false,"alley").npc;
    repeat.npc=state(6,77,false,"alley").npc;
    auto normal=p::merge(beginner,both,repeat);
    CHECK(!normal.partial && normal.milestones.size()==1 && normal.flags.at(queen)==2);
    // A first hard clear changes the second mark even with a normal win
    // already recorded. Credit one local increment, never the host's total.
    auto hard_start=state(4,77,false,"alley"),hard_end=state(5,77,false,"alley",false,0,0);
    auto local=state(6,31,false,"alley");
    for (auto* x:{&hard_start,&hard_end,&local}) x->flags["mapflag_HardPathUnlocked"]=1;
    hard_end.flags["mapflag_JunkyardUnlocked"]=1;
    auto hard=p::merge(local,hard_start,hard_end);
    CHECK(!hard.partial && hard.flags.at("mapflag_JunkyardUnlocked")==1);
    CHECK(hard.milestones.size()==1 && hard.milestones.front()=="clear alley");
    auto updated=local;
    updated.npc=hard.npc;
    for (const auto& [k,n]:hard.flags) updated.flags[k]=n;
    CHECK(p::audit(local,updated,delta));
    CHECK(p::merge(local,hard_start,hard_end,false,false).milestones.empty());
    CHECK(p::merge(beginner,hard_start,hard_end).milestones.empty());
    auto forged_count=state(8,77,false,"alley",false,0,0);
    CHECK(p::merge(local,hard_start,forged_count).milestones.empty());
    auto unknown=state(5,77,false,"alley",false,0,2);
    CHECK(p::merge(local,hard_start,unknown).milestones.empty());
    auto yard=state(1,77,false,"junkyard",false,UINT32_MAX,0);
    auto visit=p::merge(local,hard_start,yard);
    CHECK(visit.flags.at("mapflag_BoneyardUnlocked")==1 &&
          visit.milestones.size()==1 && visit.milestones.front()=="clear junkyard");
    // Audit the actual SQLite rows too. Unknown properties and the remainder
    // of the NPC file must be identical, even with an otherwise valid grant.
    auto image=[](const p::State& value,int personal) {
        DB db(home(100,10));
        db.file("npc_progress",value.npc);
        db.file("unlocks",value.unlocks);
        for (const auto& [k,n]:value.flags) db.set(k,n);
        db.set("NPCRSTRACKER_personal",personal);
        return db.bytes();
    };
    const auto slot=image(me,1);
    SettlementAudit audit;
    OK(audit_settlement(slot,image(expected,1),audit));
    CHECK(audit.permanent.flags==expected.flags);
    CHECK(audit_settlement(slot,image(expected,2),audit));
    CHECK(audit_settlement(slot,image(finish,1),audit));
    std::puts("Local journal increments, duplicate prevention, foreign data and malformed v38/v3 checks passed.");
}
