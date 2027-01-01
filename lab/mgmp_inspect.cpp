// Lab-only observer. No commands cross into the game. A reader receives
// one frame on an outbound-only, per-logon pipe and closes its handle.
#include "mgmp_inspect.h"
#include "mgmp_inspect_components.h"
#if defined(MGMP_LOCAL_HOME_PROBE) && defined(MGMP_LIVE_CONTROL)
#include "mgmp_control.h"
#include "mgmp_local_event.h"
#include "mgmp_local_resume.h"
#include "mgmp_continuity.h"
#endif
#ifdef MGMP_LOCAL_HOME_PROBE
#include "mgmp_resolve.h"
#endif
#ifdef MGMP_GEAR_EVIDENCE
#include "mgmp_inspect_gear.h"
#endif
#ifdef MGMP_LAB_PAIR
#include "mgmp_pair.h"
#include "mgmp_pair_link.h"
#endif
#include "mgmp_inspect_json.h"
#include "mgmp_inspect_wire.h"
#include "mgmp_config.h"
#include "mgmp_leave.h"
#include "mgmp_net.h"
#include "mgmp_session.h"
#include "mgmp_savefile.h"
#include "mgmp_log.h"
#include <windows.h>
#include <bcrypt.h>
#include "mgmp_lab_pipe.h"
#include <algorithm>
#include <map>

namespace mgmp::inspect {
namespace {
using namespace expedition;
bool enabled() {return config().test_copy && config().live_inspect && config().net_native_box;}
struct Edge {
    ULONGLONG tick=0;
    std::vector<Scene> observed;
};
Edge before_start,after_start;
unsigned starts=0;
Json visible(const std::vector<Scene>& observations) {
    auto result=Json::array();
    for (const auto& s:observations)
        result.push_back({{"name",s.name},{"suspended",s.suspended},{"controllable",s.controllable}});
    return result;
}

const char* stage_name(Stage s) {
    switch (s) {
        case Stage::Off: return "off";
        case Stage::Picking: return "picking";
        case Stage::Locked: return "locked";
        case Stage::Staging: return "staging";
        case Stage::House: return "house";
        case Stage::Local: return "home";
        case Stage::Prep: return route_view().active()?"route":"prep";
        case Stage::Loading: return "loading";
        case Stage::Adventure: return "adventure";
        case Stage::Prepared: return "prepared";
        case Stage::Confirming: return "confirming";
        case Stage::Review: return "review";
        case Stage::Applied: return "applied";
        case Stage::Aborted: return "aborted";
    }
    return "unknown";
}

const char* prep_name(PrepStage stage) {
    switch (stage) {
        case PrepStage::ActSelection: return "ActSelection";
        case PrepStage::StorageItems: return "StorageItems";
        case PrepStage::ClassChooser: return "ClassChooser";
        default: return "";
    }
}

// Before the first native placement the networking code has no watched
// ButchBox. Only report an empty box after actually reading four null seats.
// Never register a game object or refresh the game's cached list to do so.
bool untouched_empty_box() {
    using components::read;
    const void* scene=nullptr;
    bool suspended=true;
    std::vector<const void*> boxes;
    if (!leave_find_scene(kScene_House,&scene,&suspended) || !scene || suspended ||
        !components::active(scene,kCompId_ButchBox,boxes) || boxes.size()!=1) return false;
    const auto* box=boxes.front();
    uint32_t actors=0,seats=0;
    const void* data=nullptr;
    const void* slots[4]{};
    if (!read(box,kBox_ActorCount,actors) || actors!=4 || !read(box,kBox_SeatCount,seats) ||
        seats!=4 || !read(box,kBox_Actors,data) || !read(data,0,slots)) return false;
    for (auto slot:slots) if (slot) return false;
    return true;
}

// Private template validation only. Bind the roster and resources to the last
// committed in-memory lab image. Never open a slot, checkpoint a WAL or send
// a campaign fingerprint through the paired station.
void committed_home(Json& out,const Bytes& image,const Home& home) {
    if (config().pair_station || out["role"]!="solo" || out["connected"]!=false ||
        out["scene"]!="House" || out["scene_controllable"]!=true ||
        image.empty() || image.size()>kMaxSaveBytes) return;
    BYTE digest[32]{};
    if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE,nullptr,0,const_cast<PUCHAR>(image.data()),
                   ULONG(image.size()),digest,sizeof(digest))!=0) return;
    std::string hex;
    hex.reserve(64);
    for (auto byte:digest) {
        hex+="0123456789abcdef"[byte>>4];
        hex+="0123456789abcdef"[byte&15];
    }
    out["committed_home"]={{"sha256",hex},{"gold",home.gold},{"food",home.food}};
}

// A saved outdoor placement alone does not prove that the live actor
// currently has no area. Read the source bucket without refreshing it.
void placement_evidence(Json& cats,const Home& home) {
    using components::read;
    const void* scene=nullptr;
    bool suspended=true;
    std::vector<const void*> actors;
    std::map<uint64_t,const void*> current;
    if (leave_find_scene(kScene_House,&scene,&suspended) && scene && !suspended &&
        components::active(scene,kCompId_HouseCat,actors)) {
        for (const auto* actor:actors) {
            uint64_t id=0;
            if (!read(actor,kHCat_CatId,id)) {current.clear();break;}
            if (!current.emplace(id,actor).second) current[id]=nullptr;
        }
    }
    for (size_t i=0;i<cats.size();++i) {
        const auto& c=home.cats[i];
        auto& row=cats[i];
        row["saved_outdoor"]=c.saved_outdoor;
        row["live_location"]="unobserved";
        const auto it=current.find(c.cat.key);
        if (it==current.end() || !it->second) continue;
        const auto* actor=it->second;
        uint8_t exists=0,departed=1;
        const void* area=nullptr;
        if (read(actor,kHCat_Exists,exists) && exists==1 &&
            read(actor,kHCat_Departed,departed) && !departed &&
            read(actor,kHCat_CurrentLocation,area))
            row["live_location"]=area?"assigned":"unassigned";
    }
}

#ifdef MGMP_LOCAL_HOME_PROBE
// Read only the live fields the home probe is checking. Never call a
// database method or enable the newer build's renderer and input paths.
void legacy_layout(Json& out) {
    using components::read;
    const uint8_t *app=nullptr,*director=nullptr;
    const void* db=nullptr;
    uint8_t visible=2,backup=1;
    int32_t depth=-1;
    uint64_t capacity=0;
    char cursor[32]{};
    out["app_layout"]=read(reinterpret_cast<const void*>(addr_of_data(D_ApplicationBase)),0,app)
        && app && read(app,kApp_CursorShown,visible) && visible<=1
        && read(app,kApp_CursorState+24,capacity) && capacity>=15
        && mem_read_std_string(app+kApp_CursorState,cursor,sizeof(cursor)) && cursor[0]!=0;
    out["save_idle"]=read(reinterpret_cast<const void*>(addr_of_data(D_MewDirectorPtr)),0,director)
        && director && read(director,kDir_SaveFile_Db,db) && db
        && read(director,kDir_SaveFile_Db+kSQLSF_TransactionStack,depth) && depth==0
        && read(director,kDir_SaveFile_Backup,backup) && backup==0;
    // Same personal NPC slots as HousePipe. A missing read is not a locked NPC.
    const void* progress=nullptr;
    uint8_t frank=2,tracy=2;
    constexpr auto unlocked=kGProg_NpcProgress+kNpcProg_Unlocked;
    if (out.at("save_idle")==true && read(director,kDir_GlobalProg,progress)
        && read(progress,unlocked+3*kNpcProg_Stride,frank) && frank<=1
        && read(progress,unlocked+5*kNpcProg_Stride,tracy) && tracy<=1)
        out["npc_unlocked"]={{"frank",frank==1},{"tracy",tracy==1}};
}
#endif

void residence(Json& out,bool solo) {
    // Only committed in-memory snapshots. Never force a save, WAL flush,
    // native selector update or slot selection to answer a query.
    Home saved;
    const Home* home=&trip().home();
    if (solo) {
        const auto* bytes=inspect_solo_home();
        if (!bytes || read_home(*bytes,saved,true)) return;
        home=&saved;
        out["home_source"]="last_lab_save";
        committed_home(out,*bytes,*home);
    } else out["home_source"]="session_home";
    out["day"]=home->day;
    auto& cats=out["cats"]=Json::array();
    for (auto& c:home->cats) {
        if (cats.size()==128) {out["cats_truncated"]=true;break;}
        cats.push_back(cat_details(c.cat));
    }
#ifdef MGMP_LOCAL_HOME_PROBE
    if (!solo && trip().stage()==Stage::Local) {
        // live_named checks the director's actual filename after redirection.
        // Match the saved roster to the source component bucket independently.
        const auto* image=inspect_solo_home();
        out["lab_mirror_live"]=image && *image==trip().baseline();
        legacy_layout(out);
        placement_evidence(cats,*home);
        out["empty_box_verified"]=untouched_empty_box();
    }
#endif
    if (!solo) return;
    if (out.contains("committed_home")) placement_evidence(cats,*home);
    uint64_t ids[4]{};
    size_t count=0;
    if (!inspect_solo_box(ids,count)) {
        if (!untouched_empty_box()) return;
        count=0;
    }
    auto& local=out["local"]["ids"]=Json::array();
    for (size_t i=0;i<count;++i) {
        local.push_back(ids[i]);
        Json row={{"id",ids[i]},{"unavailable",true}};
        for (auto& c:home->cats) if (c.cat.key==ids[i]) row=cat_details(c.cat);
        row["owner"]="solo";
        row["source"]="last_lab_save";
        out["party"].push_back(std::move(row));
    }
}
void party(Json& out) {
    const auto& b=box();
    out["local"]=side(b.local());
    out["remote"]=side(b.remote());
    for (bool remote:{false,true}) {
        const bool guest=trip().guest()!=remote;
        const auto& preview=b.equipment(remote);
        for (int i=0;i<2;++i) {
            const auto& c=b.display_cat(remote,i);
            if (!c.key) continue;
            Json row=cat_details(c);
            row["owner"]=guest?"guest":"host";
            row["source"]=b.packed(remote)?"verified_launch":b.has_visual(remote,i)?"preview":"boxed";
            if (!b.packed(remote) && preview.count==2 && preview.cats[i].cat_id==int64_t(c.key)) {
                row["preview_stage"]=prep_name(PrepStage(preview.stage));
                row["preview_job"]=preview.cats[i].cat_class;
                row["preview_equipment"]=preview.cats[i].eq_summary;
            }
            out["party"].push_back(std::move(row));
        }
        if (b.packed(remote)) out[remote?"peer_chapter":"actual"]=b.kits()[guest].route;
    }
}
Json snapshot() {
    const auto& t=trip();
    const auto d=last_departure();
    Json out={{"schema",version},{"build",kBuildLabel},{"pid",GetCurrentProcessId()},
              {"stage",stage_name(t.stage())},
              {"role",net_role()==NetRole::Host?"host":net_role()==NetRole::Client?"guest":"solo"},
              {"connected",session_ready()},{"switching",savefile_switching()},
              {"scene","unknown"},{"scenes",Json::array()},{"party",Json::array()},
              {"home_source","unavailable"},{"route",vote_json(d.vote)},
              {"last_preview",prep_name(d.last)},{"start_callbacks",d.callbacks},
              {"act_seen",d.saw_act},{"act_active",false}};
#ifdef MGMP_LAB_PAIR
    if (config().pair_station) {
        const auto& p=pair::link();
        out["pair"]={{"ready",p.ready()},{"hosting",p.hosting()},{"frozen",p.frozen()},
                     {"offer",p.ready() && !p.hosting() && p.room().token!=0},
                     {"applicant",pair::applicant()!=0},{"matched",pair::room_matches()}};
    }
#elif defined(MGMP_LOCAL_HOME_PROBE) && defined(MGMP_LIVE_CONTROL)
    // Local pairing is the established two-owner loopback session. The CLI
    // binds each PID to the identical run already verified by the launcher.
    if (config().live_control) {
        const bool linked=control::local_pair();
        if (control::bound_resume()) {
            const auto& r=t.result();
            auto& s=out["resume"];
            s={{"generation",continuity::view().generation},{"keys",t.party().keys},
               {"review",t.review_hash()},{"picked",t.picked()},{"turn",t.my_turn()},
               {"approved",t.approved()},{"peer_approved",t.remote_approved()},
               {"peer_applied",t.remote_applied()},{"pending",awaiting_delivery()},
               {"ready",ready_to_write()},{"gold",r.gold},{"food",r.food},
               {"stored",r.stored.size()},{"worn",r.worn.size()},{"overflow",r.overflow.size()},
               {"choices",Json::array()}};
            for (const auto& c:r.choices) s["choices"].push_back({{"item",c.item.name},{"owner",c.owner}});
            if (t.stage()==Stage::Review || t.stage()==Stage::Applied) {
                s["residents"]=Json::array();
                for (const auto& c:t.home().cats) s["residents"].push_back(c.cat.key);
                for (int i=0;i<2;++i)
                    s["returnees"].push_back({{"id",t.selected()[i].key},{"survived",r.survivor[i]},
                                               {"retired",r.returned[i].retired()}});
            }
        }
        out["pair"]={{"ready",linked},{"hosting",net_role()==NetRole::Host},
                     {"matched",linked},{"frozen",!linked},{"local_levels",control::local_levels()},
                     {"local_events",control::local_events()},
                     {"open_pause",linked && continuity::should_open_pause() && !continuity::manual_exit()}};
    }
#endif
#ifdef MGMP_SESSION_TEST
    out["source"]="fixture";
#else
    out["source"]="game";
#endif
    if (before_start.tick) {
        out["last_start"]={{"sequence",starts},{"before_ms",before_start.tick},
                           {"before",visible(before_start.observed)}};
        if (after_start.tick) {
            out["last_start"]["after_ms"]=after_start.tick;
            out["last_start"]["after"]=visible(after_start.observed);
        }
    }
    const auto attached=scenes();
    out["scenes"]=visible(attached);
    bool house=false,battle=false;
    for (const auto& a:attached) if (a.name=="Battle") battle=true;
    for (const char* name:{"YesNoPrompt","Inventory","ActSelection","StorageItems","ClassChooser","LevelUp","WorldEvent",
                           "Event","Shop","NPCOffice","Battle","Map","House","SaveSelectionScreen","MainMenu"}) {
        if (std::any_of(attached.begin(),attached.end(),[=](const Scene& s){
            return s.controllable && s.name==name;
        })) {out["scene"]=name;break;}
    }
    out["scene_controllable"]=out["scene"]!="unknown";
    for (const char* name:{"YesNoPrompt","PauseMenu","Inventory","ActSelection","StorageItems","ClassChooser",
                           "LevelUp","WorldEvent","Event","Shop","NPCOffice","Battle","Map","House","Cutscene","Tutorial",
                           "SaveSelectionScreen","MainMenu"}) {
        if (std::none_of(attached.begin(),attached.end(),[=](const Scene& s){
            return !s.suspended && s.name==name;
        })) continue;
        if (out["scene"]=="unknown") out["scene"]=name;
        if (!strcmp(name,"ActSelection")) out["act_active"]=true;
        if (!strcmp(name,"House")) house=true;
    }
    if (house && !savefile_switching() && (t.stage()==Stage::Off || t.stage()==Stage::Local))
        residence(out,t.stage()==Stage::Off);
#if defined(MGMP_LOCAL_HOME_PROBE) && defined(MGMP_LIVE_CONTROL)
    if (control::resumed_battle(out["scene"]=="Map") && control::local_pair()) {
        out["resume"]["from_battle"]=true;
        const auto& p=t.party();
        for (size_t i=0;i<4;++i)
            out["party"].push_back({{"owner",i<2?"host":"guest"},{"source","verified_launch"},
                                    {"identity",p.identities[i]},{"job",p.cats[i].job}});
    } else
#endif
    if (t.stage()!=Stage::Off && session_native_box()) party(out);
    const bool accepts=out["scene_controllable"]==true && !savefile_switching();
    out["prep"]=prep_snapshot(out["scene"].get_ref<const std::string&>(),accepts);
    out["battle"]=battle_snapshot(battle,out["scene"]=="Battle" && accepts,GetTickCount64(),
                                  (out["scene"]=="Map" || out["scene"]=="LevelUp") && accepts);
    if (out["battle"].contains("previous")) {
        auto upgrade=level::snapshot(out["scene"]=="LevelUp");
        if (!upgrade.is_null()) out["level"]=std::move(upgrade);
    }
    out["map"]=map_snapshot(out["scene"]=="Map" && accepts,
                            battle || out["scene"]=="WorldEvent" || out["scene"]=="Event" || out["scene"]=="Shop" ||
                            out["scene"]=="LevelUp",GetTickCount64());
#if defined(MGMP_LOCAL_HOME_PROBE) && defined(MGMP_LIVE_CONTROL)
    if (out["scene"]=="Event" && config().live_control)
        out["event"]=control::event_snapshot();
    if (out["scene"]=="Shop" && config().live_control) {
        const auto& map=out["map"];
        const bool exit=map.contains("last_entry_request") && map["last_entry_request"].value("type",0)==12;
        out[exit?"shop_exit":"treasure"]=control::shop_snapshot(!exit);
    }
#endif
#ifdef MGMP_GEAR_EVIDENCE
    if (t.stage()==Stage::Aborted && gear::last.cause!=gear::Cause::None) {
        const auto& g=gear::last;
        out["gear_rejection"]={{"cause",gear::name(g.cause)},{"dest",g.destination},{"slot",g.slot},
            {"sources",g.sources},{"remaining",g.remaining},{"diff",g.differences},{"also",g.also},
            {"grants",g.grants},{"used",g.used},{"fresh",g.fresh}};
        if (g.transition) {
            auto& evidence=out["gear_rejection"];
            evidence["wear_from"]=g.wear_from;
            evidence["wear_to"]=g.wear_to;
            evidence["same_slot"]=g.same_slot;
        }
    }
#endif
    if (t.id()) out["run"]=std::to_string(t.id());
    if (t.launch_hash()) out["launch_hash"]=std::to_string(t.launch_hash());
    out["tick_ms"]=GetTickCount64();
    return out;
}

struct Publisher {
    HANDLE pipe=INVALID_HANDLE_VALUE;
    ULONGLONG next=0,sent=0;
    ~Publisher() { if (pipe!=INVALID_HANDLE_VALUE) CloseHandle(pipe); }
    void poll() {
        const auto now=GetTickCount64();
        if (now<next) return;
        next=now+15;
        if (pipe==INVALID_HANDLE_VALUE) {
            pipe=lab::local_pipe(pipe_name(GetCurrentProcessId()),max_bytes);
            if (pipe==INVALID_HANDLE_VALUE) {
                log_line("INSPECT","local read-only pipe unavailable, code=%lu",GetLastError());
                next=now+10000;
                return;
            }
            log_line("INSPECT","read-only lab observer pid=%lu",GetCurrentProcessId());
        }
        // In NOWAIT mode the first successful call starts listening. A
        // connected reader is reported as ERROR_PIPE_CONNECTED on polls.
        if (ConnectNamedPipe(pipe,nullptr)) return;
        const auto err=GetLastError();
        if (err==ERROR_PIPE_LISTENING) return;
        if (err==ERROR_NO_DATA || (sent && now-sent>2000)) {
            DisconnectNamedPipe(pipe);
            sent=0;
            return;
        }
        if (err!=ERROR_PIPE_CONNECTED || sent) return;
        auto data=snapshot().dump(-1,' ',false,Json::error_handler_t::replace);
        if (data.size()>max_bytes) data=R"({"error":"snapshot exceeds size limit"})";
        DWORD written=0;
        if (!WriteFile(pipe,data.data(),DWORD(data.size()),&written,nullptr) || written!=data.size()) {
            DisconnectNamedPipe(pipe);
            return;
        }
        sent=now;
        next=now+100;
    }
};
}
// Retain only copied names and flags. This also works in solo lab play,
// where the cooperative departure trace deliberately stays inactive.
StartProgress start_progress() noexcept {
    return {starts,before_start.tick!=0 && after_start.tick>=before_start.tick};
}
void start_edge(bool before) noexcept {
    if (!enabled()) return;
    if (before) { ++starts; before_start={}; after_start={}; }
    try {
        Edge current{GetTickCount64(),scenes()};
        (before?before_start:after_start)=std::move(current);
    } catch (...) {} // diagnostic failure must never alter the native callback
}
void tick() noexcept {
    if (!enabled()) return;
    static Publisher publisher;
    try { publisher.poll(); }
    catch (...) {
        publisher.next=GetTickCount64()+10000;
        if (publisher.pipe!=INVALID_HANDLE_VALUE) DisconnectNamedPipe(publisher.pipe);
        publisher.sent=0;
    }
}
} // namespace mgmp::inspect
