// Native game boundary for test_expedition_link. Config, handshake, slot
// capture, save redirection, WAL publication and all expedition code are real.
#include "mgmp_addresses.h"
#include "mgmp_config.h"
#include "mgmp_resolve.h"
#include "mgmp_log.h"
#include "mgmp_savefile.h"
#include "mgmp_net.h"
#include "mgmp_session.h"
#include "mgmp_mem.h"
#include "mgmp_expedition.h"
#include "mgmp_leave.h"
#include "mgmp_continuity.h"
#include "expedition_fixtures.h"
#include <fstream>

namespace fixture {
Path root, directory, mirror;
bool halted = false, missing_redirect = false;
void (*place_in_fixture)(void*,void*)=nullptr;

// MSVC x64 release std::string. Keep this layout even in Debug tests.
struct NativeString {
    union { const char* ptr; char text[16]; };
    uint64_t size, capacity;
    void set(const char* name) {
        size = std::strlen(name);
        capacity = size > 15 ? size : 15;
        if (size > 15) ptr = name;
        else strcpy_s(text, name);
    }
};
static_assert(sizeof(NativeString) == 32);
struct SaveSelection {
    uint8_t padding[0x38]{};
    NativeString* begin = names;
    NativeString* end = names + 3;
    NativeString* cap_end = end;
    NativeString names[3]{};
} cards;
static_assert(offsetof(SaveSelection, begin) == 0x38);

using namespace mgmp;
alignas(8) uint8_t director[2048]{};
const void* director_ptr = director;

// Simulate only the native scene vector. Run the real two-poll detector
// on both sides, including a suspended menu and a gap during a reload.
void show_scene(const char* name,bool suspended,bool dying,const char* panel,bool closing) {
    static uint8_t storage[kScene_ControlsPrevented+1]{};
    static uint8_t items[kScene_ControlsPrevented+1]{};
    static const void* scenes[] = {storage,items};
    static const void* range[] = {scenes,scenes+1};
    range[1]=scenes+(panel?2:1);
    const void* scene_director = range;
    std::memcpy(director+kDir_SceneDirector,&scene_director,sizeof(scene_director));
    NativeString label{};
    label.set(name);
    std::memcpy(storage+kScene_Name,&label,sizeof(label));
    storage[kScene_Paused]=panel && !strcmp(panel,"PauseMenu");
    storage[kScene_ControlsPrevented]=0;
    storage[kScene_Suspended]=suspended;
    storage[kScene_Destroying]=dying;
    if (panel) {
        label.set(panel);
        std::memcpy(items+kScene_Name,&label,sizeof(label));
        items[kScene_Destroying]=closing;
    }
    if (session_native_box() && !strcmp(name,"Map") && trip().stage()==Stage::Adventure) {
        const void* registry=director;
        const auto* ids=trip().party().keys.data();
        const uint32_t count=4;
        std::memcpy(director+kDir_CatRegistry,&registry,sizeof registry);
        std::memcpy(director+kDir_CatIdData,&ids,sizeof ids);
        std::memcpy(director+kDir_CatIdCount,&count,sizeof count);
    } else if (!strcmp(name,kScene_MainMenu) || !strcmp(name,kScene_SaveSelect)) {
        std::memset(director+kDir_CatIdCount,0,sizeof(uint32_t));
    }
    for (int tick=0; tick<60; ++tick) leave_pump();
}

void scene(const char* name, bool suspended = false, bool dying = false) {
    show_scene(name,suspended,dying,nullptr,false);
}
// LAB-006. PauseMenu and Tutorial are attached even on an interactive map.
// Model their lifetime separately from the page's own input guards.
void adventure_layers(const char* page,const std::string& issue) {
    const bool level=issue=="level" || issue=="blocked-level";
    const char* extra=level?"LevelUp":issue=="event"?"Event":issue=="prompt"?"YesNoPrompt":issue=="inventory"?"Inventory":
                      issue=="cutscene"?"Cutscene":issue=="duplicate"?page:issue=="unknown"?"Other":nullptr;
    const char* names[]={"Shared","Base",page,"Tutorial","PauseMenu","ToolTip",
                         "Transition","PostProcess","DebugOverlay",extra};
    static uint8_t data[10][kScene_ControlsPrevented+1]{};
    static const void* scenes[10]{};
    static const void* range[]={scenes,nullptr};
    static_assert(std::size(names)<=std::size(scenes));
    for (size_t i=0;i<std::size(names);++i) {
        auto* p=data[i];
        scenes[i]=p;
        if (!names[i]) break;
        NativeString label{};
        label.set(names[i]);
        std::memcpy(p+kScene_Name,&label,sizeof label);
        p[kScene_Paused]=i==2 && issue=="paused";
        p[kScene_Suspended]=i==2 && issue=="event";
        p[kScene_ControlsPrevented]=(i==2 && (level || issue=="blocked")) ||
                                     (i==9 && issue=="blocked-level");
        p[kScene_Destroying]=i==4 && issue=="closing";
    }
    range[1]=scenes+std::size(names)-(extra?0:1);
    const void* scene_director=range;
    std::memcpy(director+kDir_SceneDirector,&scene_director,sizeof(scene_director));
}

void title_overlay(bool paused,bool blocked) {
    show_scene(kScene_MainMenu,false,false,"PauseMenu",false);
    const void* owner=nullptr;
    CHECK(leave_find_scene(kScene_MainMenu,&owner,nullptr));
    auto* page=static_cast<uint8_t*>(const_cast<void*>(owner));
    page[kScene_Paused]=paused;
    page[kScene_ControlsPrevented]=blocked;
}
void launch_bag(bool closing) {
    show_scene("Map",!closing,false,"Inventory",closing);
}
void launch_pause(bool paused,bool blocked,bool closing) {
    show_scene("Map",false,false,"PauseMenu",closing);
    const void* owner=nullptr;
    CHECK(leave_find_scene("Map",&owner,nullptr));
    auto* map=static_cast<uint8_t*>(const_cast<void*>(owner));
    map[kScene_Paused]=paused;
    map[kScene_ControlsPrevented]=blocked;
}

void quit_to_menu(bool guest) {
    if (guest) {
        CHECK(savefile_has_pending());
        // A late reload cannot open the Play button or re-enter a native card.
        uint8_t button[kBtn_Name+sizeof(NativeString)]{};
        NativeString label{};
        label.set(kBtnName_MainMenuPlay);
        std::memcpy(button+kBtn_Name,&label,sizeof(label));
        savefile_on_button_update(button);
        CHECK(savefile_autoselect(&cards)==-1 && !savefile_redirect_load());
    }
    scene(guest?kScene_SaveSelect:kScene_MainMenu);
    CHECK(trip().stage()==Stage::Aborted && !savefile_has_pending());
}

void write_image(const Path& file, const Bytes& data) {
    std::ofstream f(file,std::ios::binary|std::ios::trunc);
    CHECK(f.write(reinterpret_cast<const char*>(data.data()),data.size()));
}
Bytes read_image(const Path& file) {
    std::ifstream in(file,std::ios::binary);
    CHECK(in);
    return Bytes(std::istreambuf_iterator<char>(in),{});
}

uint64_t local_account();
void init_fixtures(const Path& existing) {
    root = !existing.empty()?existing:std::filesystem::temp_directory_path() /
        ("mgmp-link-"+std::to_string(GetCurrentProcessId())+"-"+std::to_string(GetTickCount64()));
    if (!std::filesystem::exists(root)) CHECK(std::filesystem::create_directory(root));
    else CHECK(!existing.empty());
    const auto account = local_account() ? std::to_wstring(local_account()) : L"fixture";
    directory = root / L"Glaiel Games" / L"Mewgenics" / account / L"saves";
    if (!std::filesystem::exists(directory)) CHECK(std::filesystem::create_directories(directory));
    if (local_account())
        std::filesystem::create_directories(directory.parent_path().parent_path()/L"other"/L"saves");
    cards.names[0].set("campaign01.sav");
    cards.names[1].set("steamcampaign02.sav");
    cards.names[2].set("steamcampaign03.sav");
    std::ofstream(root/"resources.gpak") << "test index";
    std::ofstream(root/"mgmp.json") << R"({"net":{"role":"off","own_cats":true,"native_box":false,"loopback_only":true}})";
}

void choose_slot(int index) {
    CHECK(!savefile_on_slot_click(&cards,index));
    CHECK(savefile_autoselect(&cards)==-1);
    CHECK(!savefile_redirect_load());
}

bool click_slot(int index) { return savefile_on_slot_click(&cards,index); }

sqlite3* live=nullptr;
void live_close() {
    if (live) CHECK(sqlite3_close(live)==SQLITE_OK);
    live=nullptr;
    std::memset(director+kDir_SaveFile_Db,0,sizeof(live));
}
void open_named(const char* selected) {
    CHECK(!live);
    mirror=directory/selected;
    CHECK(std::filesystem::is_regular_file(mirror));
    CHECK(!sqlite3_open16(mirror.c_str(),&live));
    std::memcpy(director+kDir_SaveFile_Db,&live,sizeof(live));
    static std::string native_filename;
    native_filename=selected;
    NativeString name{}; name.set(native_filename.c_str());
    std::memcpy(director+kDir_SaveFile_Filename,&name,sizeof(name));
}
void live_open() { open_named(savefile_coop_name()); }
int local_count=0;
bool at_home=true;
void open_solo(int index,bool lab) {
    CHECK(!net_active() && !session_own_cats() && click_slot(index));
    CHECK(savefile_local_selected() && savefile_autoselect(&cards)==-1);
    static char filename[64];
    const auto redirect=savefile_redirect_load();
    CHECK(bool(redirect)==lab && !savefile_redirect_load());
    CHECK(mem_read_std_string(redirect?redirect:&cards.names[index],filename,sizeof(filename)));
    CHECK(!lab || !strncmp(filename,"mx",2));
    open_named(filename);
    CHECK(savefile_local_ready()==at_home && !savefile_solo_issue());
}
void native_slot(int index,bool lab) {
    CHECK(!click_slot(index) && trip().stage()==Stage::Local);
    CHECK(savefile_autoselect(&cards)==index);
    CHECK(bool(savefile_redirect_load())==lab);
    CHECK(savefile_autoselect(&cards)==-1);
    live_open();
}
bool in_classes=false;
// Only Button::Click itself is simulated. The real name checks, order,
// suppression of repeated clicks and card redirection are exercised.
const char* expected_button=nullptr;
unsigned map_writes=0;
void map_backup_busy(bool busy) { director[kDir_SaveFile_Backup]=busy; }
void (*prep_click_in_fixture)(void*,bool)=nullptr;
void click_button(void* button,bool force) {
    if (!expected_button && prep_click_in_fixture) return prep_click_in_fixture(button,force);
    char name[64]{};
    CHECK(!force && expected_button && mem_read_std_string(
          static_cast<uint8_t*>(button)+kBtn_Name,name,sizeof name) && !strcmp(name,expected_button));
    expected_button=nullptr;
}
void button_frame(const char* name,bool expect) {
    uint8_t button[kBtn_Name+sizeof(NativeString)]{};
    NativeString label{};
    label.set(name);
    std::memcpy(button+kBtn_Name,&label,sizeof label);
    expected_button=expect?name:nullptr;
    for (int i=0;i<2;++i) {
        savefile_on_button_update(button);
        leave_on_button_update(button);
    }
    CHECK(!expected_button);
}
void flush_map(void* d) {
    CHECK(d==director && live && savefile_adventure_is_loaded() && savefile_stable_map() &&
          !trip().guest() && !strncmp(savefile_coop_name(),"mx",2));
    ++map_writes;
}
bool resume_card(int slot) {
    if (leave_scene_attached(kScene_MainMenu)) {
        button_frame(kBtnName_PauseQuitToMenu,false);
        button_frame(kBtnName_MainMenuPlay,true);
        scene(kScene_SaveSelect);
    }
    if (savefile_autoselect(&cards)!=slot) return false;
    char selected[64]{};
    CHECK(mem_read_std_string(savefile_redirect_load(),selected,sizeof selected));
    CHECK(!strncmp(selected,"mx",2) && !savefile_redirect_load() && savefile_autoselect(&cards)==-1);
    CHECK(directory/selected!=mirror);
    open_named(selected);
    CHECK(savefile_reopened());
    return true;
}
void enter_menu() {
    const bool retry=continuity::leaving() && continuity::awaiting_map();
    if (continuity::leaving()) {
        scene("PauseMenu");
        continuity::test_clock_ms+=200;
        CHECK(continuity::should_open_pause());
        button_frame(kBtnName_MainMenuPlay,false);
        button_frame(kBtnName_PauseQuitToMenu,true);
        CHECK(!continuity::should_open_pause() && !continuity::manual_exit());
        CHECK(savefile_autoselect(&cards)==-1);
    }
    live_close();
    scene(retry?kScene_MainMenu:kScene_SaveSelect);
    CHECK(!savefile_adventure_is_loaded());
}

void choose_from_panel(unsigned slot, const Bytes& original) {
    using namespace mgmp::expedition;
    CHECK(slot==0 || slot==2);
    const auto path = directory / (slot ? "steamcampaign03.sav" : "campaign01.sav");
    auto active = launch(original,{1,2,3,4});
    write_image(directory/"steamcampaign02.sav",active);
    CHECK(!savefile_slot_panel() && !savefile_request_slot(slot));
    CHECK(savefile_autoselect(&cards)==-1 && trip().slot()==-1);
    const auto* panel=savefile_slot_panel();
    CHECK(panel && panel->count==3);
    CHECK(!panel->slots[slot].issue && panel->slots[slot].eligible==2 &&
          panel->slots[slot].day==DB(original).value("current_day"));
    CHECK(panel->slots[1].issue && panel->slots[2-slot].issue);
    CHECK(!savefile_request_slot(1) && !savefile_request_slot(2-slot) &&
          !savefile_request_slot(3) && !savefile_request_slot(UINT32_MAX));
    CHECK(savefile_request_slot(slot));
    CHECK(trip().slot()==-1 && !savefile_redirect_load());
    // A native change between the click and the next screen update must
    // not silently use a different slot with the same menu index.
    cards.names[slot].set("steamcampaign02.sav");
    CHECK(savefile_autoselect(&cards)==-1 && trip().slot()==-1);
    cards.names[slot].set(slot ? "steamcampaign03.sav" : "campaign01.sav");
    savefile_refresh_slots();
    CHECK(savefile_autoselect(&cards)==-1 && savefile_request_slot(slot));
    // The file changed since preview. The picker must do a fresh read.
    write_image(path,active);
    CHECK(savefile_autoselect(&cards)==-1 && trip().slot()==-1 && status_is_error());
    CHECK(!savefile_request_slot(slot));
    write_image(path,original);
    savefile_refresh_slots();
    CHECK(savefile_autoselect(&cards)==-1 && savefile_request_slot(slot));
    // The renderer can outpace SaveSelection::update. Don't invalidate a
    // click because extra frames arrived between two native menu updates.
    for (int frame=0; frame<200; ++frame) savefile_pump();
    CHECK(savefile_slot_panel());
    Sleep(850); // no live screen update, expire the queued click
    savefile_pump();
    CHECK(!savefile_slot_panel() && !savefile_request_slot(slot));
    CHECK(savefile_autoselect(&cards)==-1 && trip().slot()==-1);
    CHECK(savefile_request_slot(slot) && savefile_autoselect(&cards)==-1);
    CHECK(trip().slot()==int(slot) && !status_is_error() && read_image(path)==original);
    CHECK(!savefile_redirect_load() && !savefile_has_pending());
}

void load_shared(int index, const Bytes& expected) {
    CHECK(savefile_has_pending() && savefile_autoselect(&cards)==index);
    CHECK(!savefile_slot_panel() && !savefile_request_slot(index));
    char redirected[64]{};
    CHECK(mem_read_std_string(savefile_redirect_load(),redirected,sizeof(redirected)));
    CHECK(!strncmp(redirected,"mg",2) && !strcmp(redirected,savefile_coop_name()));
    CHECK(!savefile_redirect_load() && savefile_autoselect(&cards)==-1);
    CHECK(!savefile_has_pending() && read_image(directory/redirected)==expected);
}

Bytes load_staged(int index, bool tamper) {
    mirror=directory/savefile_coop_name();
    CHECK(mirror.extension()==".sav" && mirror.filename().string().substr(0,2)=="mx");
    CHECK(!savefile_has_pending());
    if (tamper) {
        std::ofstream(mirror,std::ios::binary|std::ios::app).put('!');
        CHECK(savefile_autoselect(&cards)==-1 && !savefile_redirect_load());
        return {};
    }
    const auto phase = trip().stage();
    CHECK(phase==Stage::House || phase==Stage::Adventure);
    scene(kScene_SaveSelect);
    CHECK(trip().stage()==phase);
    CHECK(savefile_autoselect(&cards)==index);
    CHECK(!savefile_has_pending() && !savefile_write_pending_coop());
    char redirected[64]{};
    CHECK(mem_read_std_string(savefile_redirect_load(),redirected,sizeof(redirected)));
    CHECK(directory/redirected==mirror);
    CHECK(!savefile_redirect_load() && savefile_autoselect(&cards)==-1);
    scene(kScene_House);
    scene(kScene_MainMenu,true);
    scene(kScene_SaveSelect,false,true);
    scene("Transition");
    scene(kScene_House);
    CHECK(trip().stage()==phase);
    return read_image(mirror);
}

// Simulate a native House checkpoint in the mirror. Exercise the real
// filename, transaction, backup, SQLite checkpoint and publish guards.
void send_save(ExpeditionOp op, const Bytes& data) {
    write_image(mirror,data);
    sqlite3* sql=nullptr;
    CHECK(!sqlite3_open16(mirror.c_str(),&sql));
    std::memcpy(director+kDir_SaveFile_Db,&sql,sizeof(sql));
    NativeString name{};
    name.set("campaign01.sav");
    std::memcpy(director+kDir_SaveFile_Filename,&name,sizeof(name));
    CHECK(!savefile_publish_active(kNoPeer,true,false,op));
    name.set(savefile_coop_name());
    std::memcpy(director+kDir_SaveFile_Filename,&name,sizeof(name));
    director[kDir_SaveFile_Db+kSQLSF_TransactionStack]=1;
    CHECK(!savefile_publish_active(kNoPeer,true,false,op));
    director[kDir_SaveFile_Db+kSQLSF_TransactionStack]=0;
    director[kDir_SaveFile_Backup]=1;
    CHECK(!savefile_publish_active(kNoPeer,true,false,op));
    director[kDir_SaveFile_Backup]=0;
    CHECK(savefile_publish_active(kNoPeer,true,false,op));
    CHECK(!sqlite3_close(sql));
    std::memset(director+kDir_SaveFile_Db,0,sizeof(sql));
}

void check_reload(const Bytes& expected) {
    CHECK(savefile_has_pending());
    CHECK(savefile_write_pending_coop());
    CHECK(!savefile_has_pending() && read_image(mirror)==expected);
}
} // namespace fixture

namespace mgmp {
const wchar_t* test_session_root() { return fixture::root.c_str(); }
bool lockstep_halted() { return fixture::halted; }
bool hooks_is_live(int target) {
    // A synthetic bar must not authorize a command when the real DLL
    // would never have installed the enclosing combat menu callback.
    if (target==T_CombatMenuUpdate || target==T_ButtonUpdate) return config().hook[target];
    return target!=T_MewDirectorInit || !fixture::missing_redirect;
}
int hooks_install_late() { return 1; }
uint64_t* rng_global_stream() { return nullptr; }
void house_on_map_ready() {}
bool house_clients_map_ready() { return true; }
void house_on_first_node() {}
bool draft_needs_selection() { return false; }
bool draft_is_active() { return false; }
bool draft_begin_host(uint32_t) { return false; }
bool draft_take_ready_node(uint32_t*) { return false; }
void draft_reset() {}
void choice_on_node_entered(uint64_t) {}
void choice_on_node_skipped(uint64_t) {}
void nodehash_on_node(uint64_t,uint32_t,const void*) {}
void invsync_publish_node(bool) {}
bool invsync_checkpoint(expedition::MapKit& kit) {
    // Stand in for game-owned components. The durable map, kit parser,
    // checkpoint writer and networking are all production code.
    return !kit.roster.empty() && !kit.buckets[0].empty();
}
void invsync_apply_pending(const char*) {}
void invsync_preview_tick(uint64_t,bool) {}
void catsync_apply_pending(const char*) {}
void runhist_apply_pending(const char*) {}
uint64_t test_battle_id=0;
void lockstep_enter_battle(uint64_t id) { test_battle_id=id; }
bool house_catchup(uint8_t) { return false; }
void house_box_poll() {}
bool house_box_map() { return true; }
bool house_box_preview(HousePrepMsg& pm,expedition::Cat* visuals) {
    pm.count=2;pm.stage=2;pm.focused_cat_id=2;
    for (int i=0;i<2;++i) {
        pm.cats[i].cat_id=expedition::trip().selected()[i].key;
        strcpy_s(pm.cats[i].cat_class,"Fighter");
        strcpy_s(pm.cats[i].eq_summary,expedition::trip().guest()?"Boots":"Hat");
        visuals[i]=expedition::trip().selected()[i];
    }
    return true;
}
bool house_box_home() { return fixture::at_home; }
int house_local_count() { return fixture::local_count; }
bool house_box_start(const HousePrepMsg& pm) { CHECK(pm.count==2);fixture::in_classes=true;return true; }
bool house_box_switch() {
    if (!savefile_switching()) return false;
    fixture::live_close();
    CHECK(savefile_write_pending_coop());
    fixture::live_open();
    return true;
}
bool lockstep_in_battle() { return test_battle_id && leave_scene_attached("Battle"); }
void lockstep_leave_run() {}
void draft_tick() {}
void draft_catchup(uint8_t) {}

void lockstep_catchup(uint8_t) {}

#define STUB_MODULE(name) void name##_init() {} void name##_shutdown() {}
STUB_MODULE(lockstep)

STUB_MODULE(draft)
STUB_MODULE(catsync)
STUB_MODULE(invsync)
STUB_MODULE(runhist)
STUB_MODULE(nodehash)
STUB_MODULE(aim)
STUB_MODULE(choice)
STUB_MODULE(cursor)
STUB_MODULE(overlay)
STUB_MODULE(house)
#undef STUB_MODULE
void catsync_forget() {}
void invsync_forget() {}
void runhist_forget() {}
bool catsync_publish(const char*) {return false;}
void invsync_publish(const char*) {}
void runhist_publish(const char*) {}
void unexpected_native_call() { CHECK(false); }
int wal_checkpoint(void* db, const char* name,int mode,int* total,int* copied) {
    return sqlite3_wal_checkpoint_v2(static_cast<sqlite3*>(db),name,mode,total,copied);
}
uintptr_t addr_of_call(Call c) {
    if (c==C_CatPlacementPlaceCat && fixture::place_in_fixture) return uintptr_t(fixture::place_in_fixture);
    if (c==C_SQLiteWalCheckpoint) return uintptr_t(&wal_checkpoint);
    if (c==C_ButtonClick) return uintptr_t(&fixture::click_button);
    if (c==C_SaveAdventure) return uintptr_t(&fixture::flush_map);
    return uintptr_t(&unexpected_native_call);
}
uintptr_t addr_of_data(DataSym d) {
    if (d==D_ApplicationBase) {
        static uint8_t app[kApp_CursorShown+1]{};
        static auto* ptr=app;
        fixture::NativeString state{};
        state.set("default");
        std::memcpy(app+kApp_CursorState,&state,sizeof state);
        return uintptr_t(&ptr);
    }
    CHECK(d==D_MewDirectorPtr);
    return uintptr_t(&fixture::director_ptr);
}
void log_line_lvl(LogLevel,const char*,const char*,...) {}
} // namespace mgmp
