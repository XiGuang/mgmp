#include "mgmp_expedition_progress.h"
#ifdef MGMP_OFFLINE_PROGRESS_VIEW
#include "mgmp_progress_view.h"
#endif
#include <algorithm>
#include <array>
#include <cstring>
#include <set>
#include <utility>

namespace mgmp::expedition::progress {
namespace {
using Text=std::string;
using Names=std::vector<Text>;
using Sequence=std::pair<uint32_t,Text>;
using Scenes=std::vector<Sequence>;
const Names chapters={"alley","sewers","caves","junkyard","boneyard","desert","bunker",
    "crater","core","moon","lab","iceage","jurassic","future","theend","dimensionx","endoftime","meatworld"};
const Names classes={"Fighter","Hunter","Mage","Tank","Medic","Thief","Necromancer","Psychic",
                     "Tinkerer","Druid","Butcher","Monk","Jester","Colorless"};
const Names areas={"HardPath","Sewers","Caves","Junkyard","Boneyard","Desert","Bunker",
                   "Crater","Core","Moon","Lab","IceAge","Jurassic","Future","TheEnd","DimensionX"};
template<class C,class V> bool has(const C& c,const V& v) {
    return std::find(c.begin(),c.end(),v)!=c.end();
}
Text lower(Text x) {
    for (char& c:x) if (c>='A' && c<='Z') c+=32;
    return x;
}
const std::set<Text>& allowed() {
    static const auto table=[]{
        std::set<Text> a={"sfunlockcounter_boss_unlock_ratking","sfunlockcounter_boss_unlock_queenhippo"};
        for (const auto* id:{"gambit","bumblefoot","infestedduo"}) a.insert(Text("sfunlockcounter_boss_unlock_")+id);
        for (const auto& area:areas) a.insert("mapflag_"+area+"Unlocked");
        for (const auto& ch:chapters)
            for (const auto* prefix:{"map_unlock_desert_chaptertrack_","map_unlock_lab_chaptertrack_",
                                     "unlock_beanies_chaptertrack_","sfunlockcounter_song_unlock_"})
                a.insert(prefix+ch);
        return a;
    }();
    return table;
}
struct Invalid {};
void check(bool ok) { if (!ok) throw Invalid{}; }
struct Reader {
    const Bytes& b;
    size_t p=0;
    template<class T> T take() {
        check(p<=b.size() && b.size()-p>=sizeof(T));
        T v;
        std::memcpy(&v,b.data()+p,sizeof(v));
        p+=sizeof(v);
        return v;
    }
    size_t count(size_t max=512) {
        auto n=take<uint64_t>();
        check(n<=max);
        return size_t(n);
    }
    Text text() {
        auto n=count(96);
        check(n && b.size()-p>=n);
        Text s(b.begin()+p,b.begin()+p+n);
        check(s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_")==Text::npos);
        p+=n;
        return s;
    }
    Names names() {
        Names v;
        std::set<Text> seen;
        for (size_t i=count();i;--i) {
            auto s=text();
            check(seen.insert(s).second);
            v.push_back(s);
        }
        return v;
    }
    Scenes scenes() {
        Scenes v;
        for (size_t i=count(128);i;--i) {
            auto actor=take<uint32_t>();
            check(actor>0 && actor<=64);
            v.emplace_back(actor,text());
        }
        return v;
    }
};
struct Writer {
    Bytes b;
    template<class T> void put(T x) {
        auto* p=reinterpret_cast<const uint8_t*>(&x);
        b.insert(b.end(),p,p+sizeof(x));
    }
    void text(const Text& s) {
        put(uint64_t(s.size()));
        b.insert(b.end(),s.begin(),s.end());
    }
    void names(const Names& v) {
        put(uint64_t(v.size()));
        for (const auto& s:v) text(s);
    }
    void scenes(const Scenes& v) {
        put(uint64_t(v.size()));
        for (const auto& s:v) { put(s.first);text(s.second); }
    }
};
using Groups=std::array<Names,7>;
Groups unpack(const Bytes& b) {
    Reader r{b};
    check(r.take<uint32_t>()==3);
    Groups g;
    for (auto& v:g) v=r.names();
    check(r.p==b.size() && has(g[0],"Colorless"));
    return g;
}
Bytes pack(const Groups& g) {
    Writer w;
    w.put(uint32_t(3));
    for (const auto& v:g) w.names(v);
    return w.b;
}

struct Win {
    Text chapter,job;
    std::array<uint32_t,5> fields{};
    bool operator==(const Win& rhs) const {
        return job==rhs.job && chapter==rhs.chapter && fields[0]==rhs.fields[0] && fields[1]==rhs.fields[1];
    }
};
struct Journal {
    size_t begin=0,end=0;
    Scenes pending,seen;
    Names goals,visited;
    std::vector<Win> wins;
    Bytes encode(const Bytes& local) const {
        Writer w;
        w.b.assign(local.begin(),local.begin()+begin);
        w.scenes(pending);w.scenes(seen);w.names(goals);
        for (int i=0;i<3;++i) w.put(uint64_t(0));
        w.names(visited);w.put(uint64_t(0));w.put(uint64_t(wins.size()));
        for (const auto& win:wins) {
            w.text(win.chapter);w.text(win.job);
            for (auto n:win.fields) w.put(n);
        }
        w.b.insert(w.b.end(),local.begin()+end,local.end());
        return w.b;
    }
};
// v38 contains variable-length personal shop/quest records before the
// journal. Require one uniquely framed section with both boundary anchors,
// all nested counts and a lossless round trip. No offset from a peer or
// opaque prefix/suffix is ever used to patch the local save.
Journal journal(const Bytes& b) {
    Reader head{b};
    check(head.take<uint32_t>()==38 && b.size()>=128 && b.size()<=65536);
    Journal out;
    size_t attempts=0;
    for (size_t pos=4;pos+88<b.size();++pos) {
        if (b[pos]>128 || b[pos+1] || b[pos+2] || b[pos+3] || b[pos+4] ||
            b[pos+5] || b[pos+6] || b[pos+7]) continue;
        if (b[pos] && (!b[pos+8] || b[pos+8]>64 || b[pos+9] || b[pos+10] || b[pos+11])) continue;
        check(++attempts<=8192);
        Journal j;
        j.begin=pos;
        try {
            Reader r{b,pos};
            j.pending=r.scenes();j.seen=r.scenes();j.goals=r.names();
            for (int i=0;i<3;++i) check(!r.count());
            j.visited=r.names();
            check(!j.visited.empty() && j.visited.front()=="tutorial" && !r.count());
            for (size_t i=r.count();i;--i) {
                Win win;
                win.chapter=r.text();win.job=r.text();
                for (auto& f:win.fields) f=r.take<uint32_t>();
                check(win.fields[2]>0 && win.fields[2]<=1000000 && !has(j.wins,win));
                j.wins.push_back(win);
            }
            j.end=r.p;
            auto idols=r.names();
            check(idols.size()==7 && has(idols,"special_stimulationidol") &&
                  has(idols,"special_healthidol") && r.p<b.size());
        } catch (const Invalid&) { continue; }
        check(!out.end);
        out=std::move(j);
    }
    check(out.end && out.encode(b)==b);
    return out;
}

int64_t value(const Flags& flags,const Text& key) {
    auto i=flags.find(key);
    return i==flags.end()?0:i->second;
}
uint32_t wins(const Journal& j,const Win& v) {
    const auto i=std::find(j.wins.begin(),j.wins.end(),v);
    return i==j.wins.end()?0:i->fields[2];
}
bool recorded(const Journal& j,const Sequence& scene) {
    return has(j.pending,scene) || has(j.seen,scene);
}
} // namespace

#ifdef MGMP_OFFLINE_PROGRESS_VIEW
// The offline target compiles this translation unit separately so it can
// reuse the exact private v3/v38 readers without exporting them from the DLL.
View observe(const Bytes& npc,const Bytes& unlocks) {
    View v;
    try {
        const auto groups=unpack(unlocks);
        check(pack(groups)==unlocks);
        for (const auto& name:classes) if (has(groups[0],name)) v.jobs.push_back(name);
        for (const auto* boss:{"queenhippo","ratking","gambit","bumblefoot","infestedduo","jestercat"})
            if (has(groups[4],boss)) v.bosses.emplace_back(boss);
        v.read_unlocks=true;
    } catch (const Invalid&) {}
    try {
        const auto j=journal(npc);
        for (const auto& name:chapters) if (has(j.visited,name)) v.visited.push_back(name);
        for (const auto& job:classes)
            if (has(j.pending,Sequence{1,"class_unlock_"+lower(job)})) v.pending_jobs.push_back(job);
        // Scene membership in v38 is distinct from a goal or tomorrow's availability.
        for (const auto& intro:{Sequence{3,"frank_caves_intro"},Sequence{5,"tracy_introduction"}}) {
            if (has(j.pending,intro)) v.pending_intros.push_back(intro.second);
            if (has(j.seen,intro)) v.seen_intros.push_back(intro.second);
        }
        for (const auto* npc_id:{"jack","tracy","beanies","steven"})
            if (has(j.goals,Text("unlock_")+npc_id)) v.npc_goals.emplace_back(npc_id);
        for (const auto& w:j.wins) {
            if (!has(chapters,w.chapter) || w.job!="any" || w.fields[0] || w.fields[3] || w.fields[4]) continue;
            // Both marks set: the total can advance without proving which route won.
            if (w.fields[1]==UINT32_MAX) v.normal_clears.emplace(w.chapter,w.fields[2]);
            else if (!w.fields[1]) v.mixed_clears.emplace(w.chapter,w.fields[2]);
        }
        v.read_journal=true;
    } catch (const Invalid&) {}
    return v;
}
#else
bool known(const std::string& name) { return allowed().count(name)!=0; }

static Delta merge_archive(const State& local,const State& departure,const State& finish) {
    Delta d;
    if (departure.npc.empty() && finish.npc.empty() && departure.unlocks.empty() &&
        finish.unlocks.empty() && departure.flags.empty() && finish.flags.empty()) return d;
    try {
        const auto prior=journal(local.npc);
        auto mine=prior;
        const auto first=journal(departure.npc),last=journal(finish.npc);
        auto own=unpack(local.unlocks);
        const auto initial=unpack(departure.unlocks),final=unpack(finish.unlocks);
        std::set<Text> cleared;
        for (const auto& w:last.wins) {
            if (wins(first,w)==w.fields[2]) continue;
            if (!has(chapters,w.chapter) || (w.job!="any" && !has(classes,w.job)) ||
                w.fields[0] || w.fields[1]!=UINT32_MAX || w.fields[3] || w.fields[4] ||
                w.fields[2]!=wins(first,w)+1) { d.partial=true;continue; }
            auto pos=std::find(mine.wins.begin(),mine.wins.end(),w);
            if (pos==mine.wins.end()) {
                mine.wins.push_back(w);
                mine.wins.back().fields[2]=1;
            } else ++pos->fields[2];
            if (w.job=="any") cleared.insert(w.chapter);
            d.entries.push_back(w.chapter+" / "+w.job+" +1");
        }
        for (const auto& ch:last.visited)
            if (has(chapters,ch) && (!has(first.visited,ch) || cleared.count(ch)) && !has(mine.visited,ch)) {
                mine.visited.push_back(ch);
                d.entries.push_back("visited "+ch);
            }
        auto set_flag=[&](const Text& key,int64_t target) {
            if (target<=value(local.flags,key) || target<=value(d.flags,key) || target>1000000) return;
            d.flags[key]=target;
            d.entries.push_back(key+" +1");
        };
        for (const auto& [key,n]:finish.flags) {
            if (!known(key)) continue;
            const auto start=value(departure.flags,key);
            const auto base=value(local.flags,key);
            if (n==start || n<1) continue;
            if (n!=start+1 || n>1000000) { d.partial=true;continue; }
            if (key.rfind("sfunlockcounter_",0)==0) set_flag(key,base+1);
            else if (n==1) set_flag(key,1);
        }
        auto goal=[&](const Text& name) {
            if (!has(mine.goals,name) && has(last.goals,name)) {
                mine.goals.push_back(name);
                d.entries.push_back(name);
            }
        };
        // Only documented chapter conditions may be re-earned on a repeat
        // clear. Do not inherit earlier chapters or the host's prior counts.
        for (const auto& area:areas) {
            const Text flag="mapflag_"+area+"Unlocked",id="map_unlock_"+lower(area);
            const bool repeat=(area=="Sewers" && cleared.count("alley")) ||
                    ((area=="Caves" || area=="HardPath") && cleared.count("sewers"));
            if (repeat && value(finish.flags,flag)==1) set_flag(flag,1);
            if (d.flags.count(flag) || (value(local.flags,flag) && !has(first.goals,id))) goal(id);
        }
        for (const auto& ch:cleared) {
            for (const auto* p:{"map_unlock_desert_chaptertrack_","map_unlock_lab_chaptertrack_",
                               "unlock_beanies_chaptertrack_"})
                if (value(finish.flags,p+ch)==1) set_flag(p+ch,1);
        }
        auto grant=[&](size_t index,const Text& key) {
            if (!has(own[index],key) && has(final[index],key)) {
                own[index].push_back(key);
                d.entries.push_back("unlock "+key);
            }
        };
        for (const auto& job:final[0]) {
            if (!has(classes,job)) continue;
            const Text id="class_unlock_"+lower(job);
            const bool repeat=(job=="Medic" && cleared.count("alley")) ||
                              (job=="Thief" && cleared.count("sewers"));
            if ((!repeat && has(initial[0],job)) || !has(last.goals,id)) continue;
            if (has(mine.pending,Sequence{1,id})) continue;
            grant(0,job);
            goal(id);
            const Sequence s{1,id};
            if (has(last.seen,s) && !recorded(mine,s)) mine.seen.push_back(s);
        }
        for (const auto& id:{"ratking","queenhippo"}) {
            const auto key=Text("sfunlockcounter_boss_unlock_")+id;
            const int threshold=key.find("ratking")!=Text::npos?1:3;
            if (value(d.flags,key)>=threshold && has(final[4],id)) {
                goal(Text("boss_unlock_")+id);
                grant(4,id);
            }
        }
        // Only enqueue known story sequences for the local game to play.
        // Never mark the host's purchases, dialogue history or NPC roster as ours.
        for (const auto& s:last.pending) {
            if (recorded(first,s) || recorded(mine,s)) continue;
            if (s==Sequence{3,"frank_caves_intro"} && d.flags.count("mapflag_CavesUnlocked")) {
                mine.pending.push_back(s);
                d.entries.push_back("NPC "+s.second);
            } else d.partial=true;
        }
        for (const auto& id:last.goals)
            if (!has(first.goals,id) && !has(mine.goals,id)) d.partial=true;
        if (std::is_sorted(prior.goals.begin(),prior.goals.end()))
            std::sort(mine.goals.begin(),mine.goals.end());
        auto npc=mine.encode(local.npc);
        auto unlocks=pack(own);
        if (npc!=local.npc) { journal(npc);d.npc=std::move(npc); }
        if (unlocks!=local.unlocks) { unpack(unlocks);d.unlocks=std::move(unlocks); }
    } catch (const Invalid&) {
        d={};d.partial=true;
    }
    return d;
}

// Old recovery manifests reproduce the original grant set. Live expeditions
// never import a peer's dialogue, personal quest list, purchases, or pending scenes.
// In v38 the first two fields can change on the first hard-path
// clear. Count by chapter and job, never by a mutable pair of route marks.
// Only accept the observed transitions, once, with a matching chapter clear.
static bool hard_increment(const Journal& first,const Journal& last,const Win& w) {
    if ((w.chapter!="alley" && w.chapter!="junkyard") || w.fields[1]!=0 ||
        w.fields[3] || w.fields[4]) return false;
    auto key=[&](const Win& x){return x.chapter==w.chapter && x.job==w.job;};
    if (std::count_if(last.wins.begin(),last.wins.end(),key)!=1 ||
        std::count_if(first.wins.begin(),first.wins.end(),key)>1) return false;
    auto prior=std::find_if(first.wins.begin(),first.wins.end(),key);
    if (prior==first.wins.end()) return w.fields[0]==UINT32_MAX && w.fields[2]==1;
    const auto& f=prior->fields;
    return !f[3] && !f[4] && f[0]==w.fields[0] && (f[0]==0 || f[0]==UINT32_MAX) &&
           (f[1]==UINT32_MAX || (f[1]==0 && f[0]==UINT32_MAX)) && w.fields[2]==f[2]+1;
}

Delta merge(const State& local,const State& departure,const State& finish,bool archive,
            bool allow_hard_path) {
    if (archive) return merge_archive(local,departure,finish);
    Delta d;
    if (departure.npc.empty() && finish.npc.empty() && departure.unlocks.empty() &&
        finish.unlocks.empty() && departure.flags.empty() && finish.flags.empty()) return d;
    try {
        const auto first=journal(departure.npc),last=journal(finish.npc);
        auto mine=journal(local.npc);
        const bool sorted=std::is_sorted(mine.goals.begin(),mine.goals.end());
        auto own=unpack(local.unlocks);
        // Inspect the format, but neither the host's unlock list nor the
        // difference in their goals is evidence that I met a condition.
        unpack(departure.unlocks); unpack(finish.unlocks);
        std::set<Text> cleared,visits,hard;
        if (allow_hard_path && value(local.flags,"mapflag_HardPathUnlocked")==1 &&
            value(departure.flags,"mapflag_HardPathUnlocked")==1) {
            for (const auto& w:last.wins)
                if (w.job=="any" && hard_increment(first,last,w)) hard.insert(w.chapter);
        }
        for (const auto& w:last.wins) {
            const auto before=wins(first,w);
            if (w.fields[2]==before) continue;
            const bool alternate=hard.count(w.chapter) && hard_increment(first,last,w);
            const bool normal=!w.fields[0] && w.fields[1]==UINT32_MAX && !w.fields[3] &&
                              !w.fields[4] && w.fields[2]==before+1;
            if (!has(chapters,w.chapter) || (w.job!="any" && !has(classes,w.job)) ||
                (!normal && !alternate)) { d.partial=true; continue; }
            auto key=[&](const Win& x){return x.chapter==w.chapter && x.job==w.job;};
            auto pos=std::find(mine.wins.begin(),mine.wins.end(),w);
            if (alternate) {
                if (std::count_if(mine.wins.begin(),mine.wins.end(),key)>1) {
                    d.partial=true; continue;
                }
                pos=std::find_if(mine.wins.begin(),mine.wins.end(),key);
            }
            if (pos==mine.wins.end()) {
                mine.wins.push_back(w);
                auto& record=mine.wins.back().fields;
                record[2]=1;
                if (alternate) record[0]=UINT32_MAX; // never inherit a host's normal clear
            } else {
                auto& f=pos->fields;
                if (alternate) {
                    if (f[3] || f[4] || !((f[0]==0 && f[1]==UINT32_MAX) ||
                        (f[0]==UINT32_MAX && f[1]==0))) { d.partial=true; continue; }
                    f[1]=0;
                }
                check(f[2]<1000000);
                ++f[2];
            }
            if (w.job=="any") {
                cleared.insert(w.chapter);
                d.milestones.push_back("clear "+w.chapter);
            }
            d.entries.push_back(w.chapter+" / "+w.job+" +1");
        }
        // A completed chapter counts as a visit even when the host visited
        // it long ago. Never copy unrelated chapters visited before launch.
        for (const auto& ch:last.visited)
            if (has(chapters,ch) && !has(first.visited,ch)) visits.insert(ch);
        visits.insert(cleared.begin(),cleared.end());
        for (const auto& ch:visits) {
            if (!cleared.count(ch)) d.milestones.push_back("visit "+ch);
            if (has(mine.visited,ch)) continue;
            mine.visited.push_back(ch);
            d.entries.push_back("visited "+ch);
        }
        auto set_flag=[&](const Text& key,int64_t target) {
            check(known(key) && target<=1000000);
            if (target<=value(local.flags,key) || target<=value(d.flags,key)) return;
            d.flags[key]=target;
            d.entries.push_back(key+" +1");
        };
        // Only derive completion markers for the chapter actually cleared.
        // Do not import unlock_beanies or any personal NPC quest tracker.
        for (const auto& ch:cleared)
            for (const auto* p:{"map_unlock_desert_chaptertrack_","map_unlock_lab_chaptertrack_"})
                set_flag(p+ch,1);
        auto goal=[&](const Text& key) {
            if (has(mine.goals,key)) return;
            mine.goals.push_back(key);
            d.entries.push_back(key);
        };
        auto grant=[&](size_t index,const Text& id) {
            if (has(own[index],id)) return;
            own[index].push_back(id);
            d.entries.push_back("unlock "+id);
        };
        auto area=[&](const Text& id) {
            const auto flag="mapflag_"+id+"Unlocked";
            if (value(local.flags,flag)) return;
            set_flag(flag,1);
            goal("map_unlock_"+lower(id));
        };
        // Rules from the local game's adventure progression table. Evaluate
        // multi-chapter requirements against this player's prior journal.
        for (const auto& [ch,id]:std::initializer_list<std::pair<Text,Text>>{
            {"alley","Sewers"},{"sewers","HardPath"},{"sewers","Caves"},
            {"junkyard","Boneyard"},{"desert","Bunker"},{"desert","Crater"},
            {"bunker","Core"},{"crater","Moon"},{"iceage","Jurassic"},
            {"jurassic","Future"},{"future","TheEnd"}})
            if (cleared.count(ch)) area(id);
        auto pair_unlock=[&](const Text& id,const Text& a,const Text& b) {
            const auto prefix="map_unlock_"+lower(id)+"_chaptertrack_";
            auto done=[&](const Text& ch) {
                return cleared.count(ch) || value(local.flags,prefix+ch)==1 ||
                    std::any_of(mine.wins.begin(),mine.wins.end(),[&](const Win& w){
                        return w.job=="any" && w.chapter==ch && !w.fields[0] &&
                               w.fields[1]==UINT32_MAX && !w.fields[3] && !w.fields[4];
                    });
            };
            if ((cleared.count(a)||cleared.count(b)) && done(a) && done(b)) area(id);
        };
        pair_unlock("Desert","caves","boneyard");
        pair_unlock("Lab","core","moon");
        if (cleared.count("alley") && value(local.flags,"mapflag_HardPathUnlocked")==1 &&
            !value(departure.flags,"mapflag_JunkyardUnlocked") &&
            value(finish.flags,"mapflag_JunkyardUnlocked")==1) area("Junkyard");
        for (const auto& [ch,job]:std::initializer_list<std::pair<Text,Text>>{
            {"alley","Medic"},{"sewers","Thief"},{"boneyard","Necromancer"},
            {"moon","Psychic"},{"bunker","Tinkerer"},{"crater","Druid"},
            {"core","Butcher"},{"lab","Monk"},{"dimensionx","Jester"}}) {
            if (!cleared.count(ch)) continue;
            const auto id="class_unlock_"+lower(job);
            if (has(mine.pending,Sequence{1,id})) { d.partial=true; continue; }
            if (!has(own[0],job)) { grant(0,job); goal(id); }
            if (job=="Jester") grant(4,"jestercat");
        }
        // Unlock counters stop moving on a veteran host. Derive one event
        // from the shared chapter win, once, even if a counter also moved.
        for (const auto& [ch,boss]:std::initializer_list<std::pair<Text,Text>>{
            {"alley","queenhippo"},{"sewers","ratking"},{"desert","gambit"},
            {"bunker","bumblefoot"},{"crater","infestedduo"}}) {
            if (!cleared.count(ch) || has(own[4],boss)) continue;
            const int cap=boss=="queenhippo"?3:1;
            const auto key="sfunlockcounter_boss_unlock_"+boss;
            const auto count=value(local.flags,key);
            if (count<cap) set_flag(key,count+1);
            if (count+1>=cap) { grant(4,boss); goal("boss_unlock_"+boss); }
        }
        for (const auto& ch:chapters) {
            const auto key="sfunlockcounter_song_unlock_"+ch;
            const auto start=value(departure.flags,key),end=value(finish.flags,key);
            if (start==end) continue;
            if (end==start+1 && cleared.count(ch)) set_flag(key,value(local.flags,key)+1);
            else d.partial=true;
        }
        for (const auto& id:last.goals)
            if (!has(first.goals,id) && !has(mine.goals,id)) d.partial=true;
        if (sorted)
            std::sort(mine.goals.begin(),mine.goals.end());
        auto npc=mine.encode(local.npc);
        auto unlocks=pack(own);
        if (npc!=local.npc) { journal(npc);d.npc=std::move(npc); }
        if (unlocks!=local.unlocks) { unpack(unlocks);d.unlocks=std::move(unlocks); }
    } catch (const Invalid&) {
        d={};d.partial=true;
    }
    return d;
}

bool audit(const State& before,const State& after,Delta& changes,bool archive) {
    if (before.flags==after.flags && before.npc==after.npc && before.unlocks==after.unlocks) {
        changes={};
        return true;
    }
    changes=merge(before,before,after,archive);
    auto flags=before.flags;
    for (const auto& [k,v]:changes.flags) flags[k]=v;
    return flags==after.flags && (changes.npc.empty()?before.npc:changes.npc)==after.npc &&
           (changes.unlocks.empty()?before.unlocks:changes.unlocks)==after.unlocks;
}
#endif // MGMP_OFFLINE_PROGRESS_VIEW
} // namespace mgmp::expedition::progress
