#pragma once
#include "expedition_fixtures.h"

namespace fixture {
inline mgmp::expedition::progress::State state(unsigned count,uint8_t personal,bool caves=false,const char* chapter="sewers",bool awarded=false,
                                               uint32_t normal=0,uint32_t hard=UINT32_MAX,bool tracy=false) {
    mgmp::expedition::progress::State s;
    auto& v=s.npc;
    append<uint32_t>(v,38);
    v.resize(50,personal);
    append<uint64_t>(v,caves+tracy);
    if (caves) { append<uint32_t>(v,3);str(v,"frank_caves_intro"); }
    if (tracy) { append<uint32_t>(v,5);str(v,"tracy_introduction"); }
    append<uint64_t>(v,1);append<uint32_t>(v,1);str(v,"class_unlock_medic");
    if (awarded) {
        append<uint64_t>(v,5+tracy);
        for (auto* id:{"boss_unlock_ratking","class_unlock_medic","class_unlock_thief","map_unlock_caves","map_unlock_hardpath"}) str(v,id);
    } else {
        append<uint64_t>(v,1+caves+tracy);str(v,"class_unlock_medic");
        if (caves) str(v,"map_unlock_caves");
    }
    if (tracy) str(v,"unlock_tracy");
    for (int i=0;i<3;++i) append<uint64_t>(v,0);
    append<uint64_t>(v,2);str(v,"tutorial");str(v,chapter);
    append<uint64_t>(v,0);append<uint64_t>(v,1);
    str(v,chapter);str(v,"any");
    for (uint32_t x: {normal,hard,count,0u,0u}) append(v,x);
    append<uint64_t>(v,7);
    for (auto* name: {"special_healthidol","special_stimulationidol","a","b","c","d","e"}) str(v,name);
    v.resize(v.size()+32,personal);
    auto& u=s.unlocks;
    append<uint32_t>(u,3);
    append<uint64_t>(u,awarded?3:2);str(u,"Colorless");str(u,"Medic");
    if (awarded) str(u,"Thief");
    for (int i=1;i<=6;++i) {
        append<uint64_t>(u,i==4 && awarded);
        if (i==4 && awarded) str(u,"ratking");
    }
    if (awarded) for (auto* id:{"mapflag_CavesUnlocked","mapflag_HardPathUnlocked","map_unlock_desert_chaptertrack_sewers",
                               "map_unlock_lab_chaptertrack_sewers","sfunlockcounter_boss_unlock_ratking"}) s.flags[id]=1;
    if (caves) s.flags["mapflag_CavesUnlocked"]=1;
    s.flags[std::string("sfunlockcounter_song_unlock_")+chapter]=count;
    return s;
}

inline void seed_journal(DB& db,unsigned count,uint8_t personal,int queen) {
    const auto s=state(count,personal,false,"alley");
    db.file("npc_progress",s.npc);
    db.file("unlocks",s.unlocks);
    db.set("sfunlockcounter_boss_unlock_queenhippo",queen);
    db.set("sfunlockcounter_song_unlock_alley",count);
    db.set("NPCRSTRACKER_personal",personal);
    db.file("private_furniture",Bytes{personal,44});
}
} // namespace fixture
