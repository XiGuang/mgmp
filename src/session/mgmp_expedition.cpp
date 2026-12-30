#include "mgmp_expedition.h"
#ifdef MGMP_GEAR_EVIDENCE
#include "mgmp_inspect_gear.h"
#include <cstdio>
#endif
#if defined(MGMP_LIVE_INSPECT) || defined(MGMP_SESSION_TEST)
#include "mgmp_inspect.h"
#endif
#include "mgmp_route_vote.h"
#include "mgmp_continuity.h"
#include "mgmp_config.h"
#include "mgmp_log.h"
#include "mgmp_net.h"
#include "mgmp_savefile.h"
#include "mgmp_lockstep.h"
#include "mgmp_session.h"
#include "mgmp_house.h"
#include "mgmp_leave.h"
#include <algorithm>
#include <chrono>
#include <deque>
#include <set>

namespace mgmp::expedition {
#ifdef MGMP_SESSION_TEST
uint64_t test_selection_clock_ms = 0;
#endif
namespace {
Trip current;
ExpeditionMsg marker{};
WornGear worn{};
uint32_t pick_requested = kMaxLoot;
bool approval_requested = false;
bool lock_requested = false, apply_requested = false;
bool successful_return = false;
using Clock = std::chrono::steady_clock;
Clock::time_point transfer_started{};
// Local observations only. Preview samples can miss an entire short scene,
// so absence of ActSelection must never imply a direct chapter-one start.
struct LaunchTrace {
    unsigned tick=0, sample_tick=0, callbacks=0;
    PrepStage last=PrepStage::None;
    bool saw_act=false;
};
struct Native {
    Box box;
    route::Vote vote;
    std::deque<RouteFrame> route_inbox;
    enum class Intent { None, Choose, Withdraw, Cancel } intent=Intent::None;
    uint8_t act=0, difficulty=0;
    Clock::time_point locking_since{};
    HousePrepMsg request{};
    LaunchTrace trace;
    Bytes launch;
    bool joint_pending=false,clean_frame=false,waiting_for_panel=false;
    bool cancel=false,classes=false,started=false,loaded=false,peer_loaded=false;
    bool refresh_box=false;
    bool leave=false,notified=false,peer_leave=false,returning=false;
    bool home_loaded=false,peer_home=false;
    Clock::time_point save_after{};
    uint64_t lab_revision=0;
    uint64_t rejected_cat=0;
    Clock::time_point since{},last_preview{},entered{};
    uint64_t preview_hash=0,exhausted=0;
} native;
// Closing the network session does not unload the native two-cat map. This
// guard outlives clear_trip() until the game actually leaves that map.
bool isolated_start=false;
// Retain only the immutable return, never re-read a live house on retries.
// The host and guest both wait for explicit confirmation before review.
struct Delivery {
    ExpeditionMsg returned{};
    Bytes image;
    uint64_t review_hash = 0;
    Clock::time_point last_transfer{}, last_decision{}, first_decision{};
    unsigned resends = 0;
    std::deque<ExpeditionMsg> decisions;
    std::set<uint64_t> received;
} delivery;
Clock::time_point selection_locked{}, last_offer{};
unsigned offer_attempts = 0;
Clock::time_point selection_time() {
#ifdef MGMP_SESSION_TEST
    return Clock::now() + std::chrono::milliseconds(test_selection_clock_ms);
#else
    return Clock::now();
#endif
}
const char* note = "";
bool note_is_error = false;
constexpr auto kTransferError = "Expedition transfer failed. No local result applied.";

const char* prep_name(PrepStage stage) {
    switch (stage) {
        case PrepStage::ClassChooser: return "ClassChooser";
        case PrepStage::StorageItems: return "StorageItems";
        case PrepStage::ActSelection: return "ActSelection";
        default: return "unobserved";
    }
}
void trace_preview(PrepStage stage) {
    auto& t=native.trace;
    t.sample_tick=t.tick;
    if (stage==t.last) return;
    t.last=stage;
    if (stage==PrepStage::ActSelection) t.saw_act=true;
    log_line("ROUTE","preview run=%016llx side=%s tick=%u stage=%s",
             current.id(),current.guest()?"guest":"host",t.tick,prep_name(stage));
}
void trace_start(const char* edge,unsigned callback) {
    // Read scenes at the edges of the existing callback only. Never keep a
    // Scene* across the original, consume input or drive the native selector.
    auto& t=native.trace;
    bool suspended=false;
    const bool act=leave_find_scene("ActSelection",nullptr,&suspended);
    if (act) t.saw_act=true;
    log_line("ROUTE","%s run=%016llx side=%s tick=%u callback=%u preview=%s@%u act=%s map=%s",
             edge,current.id(),current.guest()?"guest":"host",t.tick,callback,
             prep_name(t.last),t.sample_tick,
             !act?"unobserved":suspended?"suspended":"attached",
             leave_find_scene("Map")?"attached":"unobserved");
}

const char* action(Op op) {
    switch (op) {
        case Op::Box: return "Box";
        case Op::Preview: return "Preview";
        case Op::Ready: return "Ready";
        case Op::Route: return "Route";
        case Op::Joint: return "Joint";
        case Op::MapLoaded: return "MapLoaded";
        case Op::HomeAgain: return "HomeAgain";
        case Op::HomeLoaded: return "HomeLoaded";
        case Op::Loadout: return "Loadout";
        case Op::Return: return "Return";
        case Op::Prepared: return "Prepared";
        case Op::Confirm: return "Confirm";
        case Op::Receipt: return "Receipt";
        case Op::ReviewOpen: return "ReviewOpen";
        case Op::Pick: return "Pick";
        case Op::Approve: return "Approve";
        case Op::Applied: return "Applied";
        case Op::Delivered: return "Delivered";
        default: return "other";
    }
}

void trace(const char* direction, const ExpeditionMsg& m) {
    if (m.op==Op::Return || (m.op>=Op::Prepared && m.op!=Op::OfferAck && m.op!=Op::Cancel))
        log_line("EXPEDITION","%s %s hash=%016llx pick=%u step=%zu stage=%u",
                 direction,action(m.op),m.hash,m.pick,current.picked(),unsigned(current.stage()));
}

void report(const char* line, bool error = false) {
    note = line;
    note_is_error = error;
    log_line("EXPEDITION", "%s", line);
}

bool send(const ExpeditionMsg& m) {
    trace("->",m);
    if (net_send_expedition(m)) return true;
    interrupt(kTransferError, false);
    return false;
}

uint64_t decision_id(const ExpeditionMsg& m) {
    const uint64_t fields[]{m.run,uint64_t(m.op),m.hash,m.pick};
    return savefile_hash(fields,sizeof(fields));
}

bool send_front() {
    delivery.last_decision=Clock::now();
    return send(delivery.decisions.front());
}

bool queue_decision(const ExpeditionMsg& m) {
    // The outbox contains only immutable notifications. Never repeat a
    // Trip::pick, approve or apply on a timer or in response to a packet.
    delivery.decisions.push_back(m);
    if (delivery.decisions.size()>1) return true;
    delivery.first_decision=Clock::now();
    return send_front();
}

bool retry_delivery() {
    using namespace std::chrono;
    const auto now=Clock::now();
    const auto stage=current.stage();
    if (!delivery.decisions.empty()) {
        if (now-delivery.first_decision>seconds(120)) {
            if (stage==Stage::Applied) {
                delivery.decisions.clear();
                report("Saved locally, but notification timed out. Check both backups.",true);
            } else interrupt("Decision delivery timed out. Original preserved.");
            return false;
        }
        if (now-delivery.last_decision>=seconds(2) && !send_front()) return false;
    }
    if (stage!=Stage::Prepared && stage!=Stage::Confirming) return true;
    if (!current.guest() && stage==Stage::Prepared) {
        if (now-delivery.last_transfer<seconds(6) || delivery.resends>=3) return true;
        ++delivery.resends;
        delivery.last_transfer=now;
        SaveFileMsg save{};
        save.slot=current.slot();
        save.hash=delivery.returned.hash;
        save.fresh=1;
        save.size=uint32_t(delivery.image.size());
        save.data=delivery.image.data();
        strcpy_s(save.name,"expedition.sav");
        log_line("EXPEDITION","retrying frozen return attempt=%u bytes=%u",delivery.resends,save.size);
        if (save.size && send(delivery.returned) && net_send_savefile_to(1,save)) return true;
        interrupt(kTransferError);
        return false;
    }
    if (now-delivery.last_transfer>=seconds(2)) {
        delivery.last_transfer=now;
        ExpeditionMsg m{};
        if (current.receipt(m)) return send(m);
    }
    return true;
}

bool send_selection(Clock::time_point now) {
    Bytes buffer;
    ExpeditionMsg m{};
    if (!current.offer(m,buffer) || !send(m)) {
        interrupt(kTransferError);
        return false;
    }
    last_offer = now;
    log_line("EXPEDITION","selection queued attempt=%u records=%u+%u bytes",
             ++offer_attempts,m.size[0],m.size[1]);
    return true;
}

void trace_launch_grants() {
    const auto& carried=current.party().carried;
    for (size_t i=0;i<carried.size();++i) {
        const auto& c=carried[i];
        if (c.bonus)
            log_line("BOX","native launch bonus serial=%zu owner=%d item=%s",i,c.owner,c.item.name.c_str());
    }
}

void report_stage() {
    switch (current.stage()) {
        case Stage::Staging:
            report("Temporary copy checked. Waiting for both players before entering.");
            break;
        case Stage::House:
            report("Temporary house ready. Send these four cats together on one adventure.");
            break;
        case Stage::Adventure:
            report("Party verified. Return home together to review the result.");
            break;
        case Stage::Prepared:
            for (const auto& entry:current.result().permanent.milestones)
                log_line("PROGRESS","shared %s",entry.c_str());
            for (const auto& entry:current.result().permanent.entries)
                log_line("PROGRESS","local %s",entry.c_str());
            log_line("EXPEDITION","local reward gold=%u food=%u survivors=%d/%d worn=%zu choices=%zu progress=%zu partial=%u",
                current.result().gold,current.result().food,current.result().survivor[0],current.result().survivor[1],
                current.result().worn.size(),current.result().choices.size(),current.result().permanent.entries.size(),
                unsigned(current.result().permanent.partial));
            [[fallthrough]];
        case Stage::Confirming:
            report("Checking the final checkpoint with the other player.");
            break;
        case Stage::Review:
            report("Return verified. Review equipment and rewards. Your save is still unchanged.");
            log_line("EXPEDITION","review gold=%u food=%u survivors=%u worn=%zu draft=%zu",
                     current.result().gold,current.result().food,
                     unsigned(current.result().survivor[0])+unsigned(current.result().survivor[1]),
                     current.result().worn.size(),current.result().choices.size());
            break;
        default: break;
    }
}

void assemble_party() {
    Bytes b;
    ExpeditionMsg manifest{};
    if (auto e = current.create_party(manifest,b)) { interrupt(e); return; }
    SaveFileMsg m{};
    m.size = uint32_t(b.size());
    m.data = b.data();
    m.hash = manifest.hash;
    m.fresh = 1;
    m.slot = current.slot();
    strcpy_s(m.name, "expedition.sav");
    // Ready -> both wrote their choices -> validate exact sandbox on BOTH
    // sides before either is allowed to auto-continue a native save card.
    if (!savefile_stage_expedition(m) || !send(manifest) || !net_send_savefile_to(1, m)) {
        interrupt(kTransferError);
        return;
    }
    transfer_started = Clock::now();
    report_stage();
}
} // namespace

const Trip& trip() { return current; }
const char* status() { return note; }
bool status_is_error() { return note_is_error; }

static void clear_trip() {
#ifdef MGMP_GEAR_EVIDENCE
    inspect::gear::last={};
#endif
    native={};
    delivery = {};
    current = {};
    marker = {};
    worn = {};
    pick_requested = kMaxLoot;
    approval_requested = false;
    lock_requested = apply_requested = successful_return = false;
    transfer_started = {};
    selection_locked = last_offer = {};
    offer_attempts = 0;
    note = "";
    note_is_error = false;
}

void reset() {
    clear_trip();
    continuity::reset();
}
void install_resume(Trip&& restored,uint64_t exhausted) {
    clear_trip();
    current=std::move(restored);
    trace_launch_grants();
    native.exhausted=exhausted;
    native.since=Clock::now();
    native.box.begin(current.guest(),current.id());
    if (current.stage()==Stage::Review || current.stage()==Stage::Applied) {
        successful_return=true;
        delivery.review_hash=current.review_hash();
        report("Verified previous picks and local receipts. No automatic write.");
    } else report("Loading the last shared map checkpoint.");
}
uint64_t exhausted_items() {return native.exhausted;}
bool returning_home() {return successful_return;}

void init(bool guest, uint64_t id) {
    reset();
    current.begin(guest, id);
    if (session_native_box()) {
        const bool resume=continuity::reconnecting();
        continuity::init(id);
        if (resume) return;
        native.box.begin(guest,id);
        if (savefile_local_selected()) {
            if (auto e=savefile_local_attach(current)) { interrupt(e); return; }
            report("Play at home independently. Only the adventure box is shared.");
            return;
        }
        report("Open your own home. Put two cats in the adventure box.");return;
    }
    report("Click Play and choose your own home save, then select two cats here.");
}

void interrupt(const char* reason, bool tell_peer) {
    if (current.stage() == Stage::Off || current.stage() == Stage::Aborted ||
        current.stage() == Stage::Applied) return;
    if (tell_peer && net_active()) {
        ExpeditionMsg m{};
        m.run = current.id();
        m.op = Op::Cancel;
        net_send_expedition(m);
    }
    continuity::abort(reason);
    current.abort();
    delivery = {};
    marker = {};
    pick_requested = kMaxLoot;
    approval_requested = false;
    lock_requested = apply_requested = false;
    report(reason, true);
}

void pick_slot(const Path& path, int index) {
    if (current.stage() != Stage::Picking) return;
    if (session_native_box()) {
        if (auto e=current.enter_home(path,index)) report(e,true);
        else report("Play at home independently. Only the adventure box is shared.");
        return;
    }
    if (auto e = current.select_slot(path,index)) report(e,true);
    else report("Choose two cats, then lock your selection.");
}

const Box& box() { return native.box; }
bool private_map_pending() {return isolated_start;}
bool waiting_for_peer_map() {
    return current.stage()==Stage::Loading && native.loaded && !native.peer_loaded;
}
bool private_map_blocks_input() {
    // Do not trap the player inside an already open inventory or a pause menu.
    return isolated_start && native.started && session_native_box() &&
        (current.stage()==Stage::Prep || current.stage()==Stage::Loading) &&
        leave_map_inventory_safe();
}
void native_slot_opened() {
    if (!session_native_box() || current.stage()==Stage::Local) isolated_start=false;
}
bool native_waiting() {
    if (isolated_start) return true;
    if (continuity::block_gameplay() || continuity::entry_pending()) return true;
    if (!session_native_box()) return false;
    return current.stage()!=Stage::Adventure || successful_return;
}
bool native_review() {
    if (!session_native_box()) return false;
    const auto s=current.stage();
    return (successful_return && s==Stage::Adventure) || s==Stage::Prepared || s==Stage::Confirming ||
           s==Stage::Review || s==Stage::Applied;
}
bool local_box(const uint64_t* ids,size_t count) {
    if (current.stage()!=Stage::Local || count>2 || (count && !ids) || native.box.together()) return false;
    const auto& local=native.box.local();
    const bool unchanged=!native.cancel && !native.rejected_cat && local.cats[0].key==(count?ids[0]:0) &&
                         local.cats[1].key==(count>1?ids[1]:0);
    if (unchanged && (!native.refresh_box || !count)) return true;
    Pair cats;
    Home home;
    if (count) {
        Bytes snapshot;
        if (!savefile_live_copy(snapshot)) return false;
        if (auto e=read_home(snapshot,home,true)) {report(e,true);return false;}
        for (size_t i=0;i<count;++i) {
            for (const auto& c:home.cats) if (c.cat.key==ids[i]) cats[i]=c.cat;
            if (!cats[i].key) {
                // Polling runs every frame. Recheck the snapshot, but report once per rejection.
                if (native.rejected_cat!=ids[i]) {
                    native.rejected_cat=ids[i];
                    log_line("BOX","rejected cat=%llu day=%lld candidates=%zu",ids[i],home.day,home.cats.size());
                    report("Cat is not eligible. Pick an active adult (age 2+), including a stray, from this home.",true);
                }
                return false;
            }
        }
    }
    native.refresh_box=false;
    if (unchanged && local.day==home.day && same_box_cat(local.cats[0],cats[0]) &&
        same_box_cat(local.cats[1],cats[1])) return true;
    ExpeditionMsg m{}; Bytes bytes;
    if (!native.box.change(cats,uint32_t(home.day),m,bytes)) return false;
    native.rejected_cat=0;
    native.cancel=false;
    native.request={};
    log_line("BOX","local revision=%llu count=%zu day=%u",local.revision,count,unsigned(home.day));
    report("Box updated. Both players must click the game's adventure button.");
    return send(m);
}
void cancel_ready() { if (!native.box.together()) native.cancel=true; }
RouteView route_view() {
    if (current.stage()!=Stage::Prep || !session_native_box()) return {};
    return native.vote.view();
}
#if defined(MGMP_LIVE_INSPECT) || defined(MGMP_SESSION_TEST)
inspect::Departure last_departure() {
    return {native.vote.view(),native.trace.saw_act,native.trace.callbacks,native.trace.last};
}
#endif
void request_route(uint8_t act,uint8_t difficulty) {
    if (!route_view().active() || native.intent!=Native::Intent::None) return;
    native.act=act; native.difficulty=difficulty;
    native.intent=Native::Intent::Choose;
}
void withdraw_route() {
    if (route_view().active() && native.intent!=Native::Intent::Cancel)
        native.intent=Native::Intent::Withdraw;
}
void cancel_route() {
    if (route_view().active()) native.intent=Native::Intent::Cancel;
}
bool native_depart(const HousePrepMsg& request) {
    if (current.stage()!=Stage::Local || native.box.together() || request.count!=2) return false;
    const auto& side=native.box.local();
    if (native.refresh_box && side.cats[1].key) {
        const uint64_t ids[]={side.cats[0].key,side.cats[1].key};
        if (!local_box(ids,2)) return false;
    }
    const auto a=request.cats[0].cat_id, b=request.cats[1].cat_id;
    if (!native.box.fingerprint() || a<=0 || b<=0 || a==b ||
        !((side.cats[0].key==a && side.cats[1].key==b) || (side.cats[0].key==b && side.cats[1].key==a))) {
        report("Wait for two cats from each home, then click adventure again.",true);
        return false;
    }
    ExpeditionMsg m{};
    if (!native.box.ready(m)) return false;
    native.request=request;
    report("Ready. Waiting for the other player's adventure button.");
    log_line("BOX","ready fingerprint=%016llx",m.hash);
    return send(m);
}
void home_saved() {
    if (current.stage()==Stage::Local && session_native_box()) native.refresh_box=true;
    if (current.stage()==Stage::Off && config().test_copy) savefile_solo_pump(true);
    if (current.stage()==Stage::Local && config().test_copy && session_native_box())
        native.save_after=Clock::now()+std::chrono::milliseconds(450);
}

void native_starting() {
    if (session_native_box() && current.stage()==Stage::Prep && native.classes)
        trace_start("before-start",native.trace.callbacks+1);
}
void native_started() {
    if (session_native_box() && current.stage()==Stage::Prep && native.classes) {
        isolated_start=true;
        native.started=true; native.since=Clock::now();
        trace_start("after-start",++native.trace.callbacks);
        log_line("BOX","local native start, waiting for stable map");
    }
}
void back_home() {
    if (current.stage()==Stage::Applied && current.remote_applied() && !awaiting_delivery())
        native.leave=true;
}

namespace {
void switch_joint(const ExpeditionMsg& m,const Bytes& image) {
    if (auto e=current.joint(native.box.kits(),m,image)) {interrupt(e);return;}
    trace_launch_grants();
    if (auto e=continuity::start(native.box.kits())) {interrupt(e);return;}
    // The other peer can finish its intro while this map is suspended by
    // inventory. Retain the validated joint image until the frame pump sees
    // a clean map. A peer MapLoaded received meanwhile remains valid.
    native.launch=image;
    native.joint_pending=true;
    native.clean_frame=false;
    native.since=Clock::now();
    log_line("BOX","joint launch checked hash=%016llx",m.hash);
}
void joint_host() {
    Bytes image;
    Keys keys{};
    if (auto e=merge_launch(native.launch,native.box.kits(),keys,image)) { interrupt(e); return; }
    ExpeditionMsg m{}; m.op=Op::Joint; m.run=current.id();
    m.hash=savefile_hash(image.data(),uint32_t(image.size()));
    std::copy(keys.begin(),keys.end(),m.keys);
    switch_joint(m,image);
    if (current.stage()!=Stage::Loading) return;
    SaveFileMsg file{};
    file.hash=m.hash;file.data=image.data();file.size=uint32_t(image.size());file.fresh=1;
    strcpy_s(file.name,"expedition.sav");
    if (!send(m) || !net_send_savefile_to(1,file)) interrupt(kTransferError);
}
bool flush_lab(const Bytes& snapshot) {
    if (config().test_copy && snapshot!=current.baseline()) {
        const auto backup_id=current.id()^(0x8000000000000000ULL+ ++native.lab_revision);
        if (auto e=current.save_lab_home(snapshot,backup_id)) {interrupt(e);return false;}
        savefile_local_saved();
        log_line("BOX","private lab home backed up and saved at day=%lld",current.home().day);
    }
    native.save_after={};
    return true;
}

bool clean_launch_map() {
    const bool clear=leave_map_inventory_safe();
    const bool panel=!clear && leave_map_equipment_open();
    if (panel!=native.waiting_for_panel) {
        native.waiting_for_panel=panel;
        if (!panel) native.since=Clock::now();
        log_line("BOX","launch inventory %s stage=%u",panel?"open, holding":"closing",unsigned(current.stage()));
    }
    // Suspended and even dying item scenes can still own Equipment pointers.
    // Require a second frame after removal before touching the director.
    const bool ready=clear && house_box_map();
    const bool stable=ready && native.clean_frame;
    native.clean_frame=ready;
    return stable;
}

constexpr auto kVoteError="Invalid route agreement. Originals preserved.";
constexpr auto kWrongRoute="Chosen chapter differs from the agreed route. Originals preserved.";
bool send_route(const RouteFrame& frame) {
    uint8_t data[kRouteBytes]{};
    if (!encode_route(frame,!current.guest(),data)) {interrupt(kVoteError);return false;}
    ExpeditionMsg msg{};
    msg.op=Op::Route; msg.run=current.id(); msg.data=data; msg.size[0]=kRouteBytes;
    msg.hash=savefile_hash(data,kRouteBytes);
    log_line("ROUTE","send op=%u round=%llu act=%u preference=%u mask=%u",
        unsigned(frame.op),frame.round,unsigned(frame.act),unsigned(frame.difficulty),unsigned(frame.mask));
    return send(msg);
}

// The private mirror has finished loading. Hold the existing transition
// into ClassChooser, never an engine-owned callback or live screen pointer.
bool pump_route() {
    auto& vote=native.vote;
    if (!vote.begun()) {
        if (!house_box_home()) return false;
        uint8_t mask=0;
        if (auto e=starting_routes(current.baseline(),mask)) {interrupt(e);return false;}
        if (!send_route(vote.begin(current.guest(),current.id(),native.box.fingerprint(),mask))) return false;
        native.since=Clock::now();
    }
    // Apply input against the exact proposal displayed last frame. A
    // crossed re-proposal or withdrawal invalidates any old acceptance.
    const auto intent=native.intent;
    native.intent=Native::Intent::None;
    RouteFrame action{};
    if (intent==Native::Intent::Cancel) {
        interrupt("Route selection cancelled. Originals preserved.");
        return false;
    }
    if ((intent==Native::Intent::Choose && vote.select(native.act,native.difficulty,action)) ||
        (intent==Native::Intent::Withdraw && vote.withdraw(action))) {
        if (!send_route(action)) return false;
    }
    while (!native.route_inbox.empty()) {
        RouteFrame reply{};
        const auto f=native.route_inbox.front();
        native.route_inbox.pop_front();
        if (!vote.receive(f,reply)) {interrupt(kVoteError);return false;}
        if (reply.op!=RouteOp{} && !send_route(reply)) return false;
    }
    const auto phase=vote.view().phase;
    if (phase==RoutePhase::Locking || phase==RoutePhase::Accepted || phase==RoutePhase::Agreed) {
        if (native.locking_since==Clock::time_point{}) native.locking_since=Clock::now();
        if (Clock::now()-native.locking_since>std::chrono::seconds(30)) {
            interrupt("Route agreement timed out. Originals preserved.");
            return false;
        }
    } else native.locking_since={};
    return vote.agreed();
}

void pump_private() {
    using namespace std::chrono;
    const auto stage=current.stage();
    if (stage==Stage::Prep) ++native.trace.tick;
    if (stage==Stage::Local) {
        if (!native.box.together()) {
            if (native.save_after!=Clock::time_point{} && Clock::now()>=native.save_after &&
                house_box_home()) {
                Bytes snapshot;
                if (savefile_live_copy(snapshot) && !flush_lab(snapshot)) return;
            }
            house_box_poll();
            if (native.cancel) {
                const auto& cats=native.box.local().cats;
                uint64_t ids[]={cats[0].key,cats[1].key};
                local_box(ids,ids[1]?2:ids[0]?1:0);
            }
            return;
        }
        if (native.since==Clock::time_point{}) native.since=Clock::now();
        if (Clock::now()-native.since>seconds(30)) { interrupt("Local checkpoint timed out."); return; }
        if (!house_box_home()) return;
        Bytes snapshot;
        if (!savefile_live_copy(snapshot)) return;
        // The lab home is itself a unique mirror. Preserve any independent
        // days played there before leaving; never touch a Steam slot in lab.
        if (!flush_lab(snapshot)) return;
        if (auto e=current.depart(native.box.local().cats,snapshot)) { interrupt(e);return; }
        // Both Ready messages may have arrived before the next home poll.
        // The journal restore path also calls Trip::depart with *post*-prep
        // cats, so this check belongs exclusively to the first native start.
        for (int i=0;i<2;++i) if (!same_box_cat(native.box.local().cats[i],current.selected()[i])) {
            interrupt("Box changed before departure. Original preserved.");return;
        }
        if (current.home().day!=native.box.local().day || !savefile_queue_switch(snapshot)) {
            interrupt("House changed before private prep.");return;
        }
        native.since=Clock::now();
        report("Preparing from your own inventory.");
        return;
    }
    const bool waiting_for_player =
        (stage==Stage::Loading && native.started && (native.joint_pending || native.loaded || native.waiting_for_panel)) ||
        (stage==Stage::Prep && ((native.classes && (!native.started || native.box.packed(false) || native.waiting_for_panel)) ||
                               (!native.classes && native.vote.begun() && native.vote.view().peer_mask)));
    if (Clock::now()-native.since>(waiting_for_player?minutes(30):minutes(2))) {
        interrupt("Private launch timed out.");return;
    }
    if (house_box_switch()) return;
    if (stage==Stage::Prep) {
        if (!native.classes) {
            if (!pump_route() || !house_box_home()) return;
            Bytes check;
            if (read_slot(current.path(),check)) return;
            if (check!=current.baseline()) {interrupt("Local slot changed while closing the house.");return;}
            if (!native.vote.take_prep(house_box_home(),native.box.fingerprint())) {
                interrupt(kVoteError);return;
            }
            const auto selected=native.vote.view();
            log_line("ROUTE","agreed run=%016llx side=%s tick=%u round=%llu act=%u preference=%u",
                     current.id(),current.guest()?"guest":"host",native.trace.tick,selected.round,
                     unsigned(selected.act),unsigned(selected.difficulty));
            native.classes=house_box_start(native.request);
            if (!native.classes) {interrupt("Cannot open private prep. Originals preserved.");return;}
            native.since=Clock::now();
            return;
        }
        if (!native.started) {
            if (Clock::now()-native.last_preview<milliseconds(180)) return;
            native.last_preview=Clock::now();
            HousePrepMsg preview{};
            Pair visuals{};
            if (house_box_preview(preview,visuals.data())) {
                trace_preview(PrepStage(preview.stage));
                // The original selector indexes the captured native request,
                // which may be ordered differently from the two box seats.
                if (preview.stage==uint8_t(PrepStage::ClassChooser) &&
                    preview.focused_index>=0 && preview.focused_index<native.request.count)
                    preview.focused_cat_id=native.request.cats[preview.focused_index].cat_id;
                native.entered=Clock::now();
                ExpeditionMsg msg{};Bytes bytes;
                if (native.box.preview(preview,msg,bytes,visuals) && msg.hash!=native.preview_hash) {
                    native.preview_hash=msg.hash;
                    send(msg);
                }
            } else if ((native.entered!=Clock::time_point{} && Clock::now()-native.entered>seconds(2) &&
                        house_box_home()) || (native.entered==Clock::time_point{} && Clock::now()-native.since>seconds(45)))
                interrupt("Preparation cancelled. Original preserved.");
            return;
        }
        if (!clean_launch_map()) return;
        if (!native.box.packed(false)) {
            if (!savefile_live_copy(native.launch)) return;
            Loadout kit;
            if (auto e=private_launch(native.launch,current.selected(),kit)) {
                log_line("BOX","private start rejected bytes=%zu reason=%s",native.launch.size(),e);
                interrupt(e);return;
            }
            if (!native.vote.matches(kit.route)) {
                log_line("ROUTE","actual chapter rejected act=%u actual=%s",
                         unsigned(native.vote.view().act),kit.route.c_str());
                interrupt(kWrongRoute);return;
            }
            if (auto e=verify_private_loadout(current.baseline(),current.selected(),kit)) {
#ifdef MGMP_GEAR_EVIDENCE
                const auto& fault=inspect::gear::last;
                if (config().test_copy && config().live_inspect && fault.cause!=inspect::gear::Cause::None) {
                    char change[64]{};
                    if (fault.transition)
                        std::snprintf(change,sizeof change," wear_from=%u wear_to=%u same_slot=%u",
                                      fault.wear_from,fault.wear_to,unsigned(fault.same_slot));
                    log_line("BOX","gear reject cause=%s dest=%u slot=%u sources=%u remaining=%u "
                             "diff=%u also=%u grants=%u used=%u fresh=%u%s",inspect::gear::name(fault.cause),
                             fault.destination,fault.slot,fault.sources,fault.remaining,fault.differences,
                             fault.also,fault.grants,fault.used,unsigned(fault.fresh),change);
                }
#endif
                log_line("BOX","local gear check failed before publication: %s",e);
                interrupt(e);return;
            }
            ExpeditionMsg m{};Bytes storage;
            if (!native.box.prepare(kit,m,storage)) {interrupt("Invalid private loadout.");return;}
            const auto& t=native.trace;
            log_line("ROUTE","verified run=%016llx side=%s tick=%u callbacks=%u last=%s act_seen=%s route=%s",
                     current.id(),current.guest()?"guest":"host",t.tick,t.callbacks,
                     prep_name(t.last),t.saw_act?"observed":"unobserved",kit.route.c_str());
            if (!send(m)) return;
            log_line("BOX","prepared route=%s bag=%zu",kit.route.c_str(),kit.bag.size());
            report("Waiting for the same route and both loadouts.");
            native.since=Clock::now();
        }
        if (!current.guest() && native.box.packed(true)) joint_host();
        return;
    }
    if (stage!=Stage::Loading) return;
    if (native.started) {
        if (!clean_launch_map()) return;
        if (native.joint_pending) {
            if (!savefile_queue_switch(native.launch)) {interrupt("Cannot stage joint adventure.");return;}
            native.joint_pending=false;
            native.clean_frame=false;
            native.since=Clock::now();
            log_line("BOX","joint reload queued on clear map");
            // Start stage zero in the same frame as the final clean sample.
            house_box_switch();
            return;
        }
    } else if (!house_box_map()) return; // checkpoint resume via save selection
    if (!native.loaded) {
        ExpeditionMsg ack{}; ack.op=Op::MapLoaded; ack.run=current.id(); ack.hash=continuity::map_receipt();
        if (!send(ack)) return;
        native.loaded=true;
    }
    if (native.peer_loaded && current.loaded(current.launch_hash())) {
        isolated_start=false;
        session_gameplay(true);
        continuity::loaded();
        native.launch.clear();
        report_stage();
        log_line("BOX","both maps loaded; shared simulation enabled");
    }
}

void pump_home() {
    if (!native.leave || !current.remote_applied() || awaiting_delivery()) return;
    if (!native.notified) {
        ExpeditionMsg m{};m.op=Op::HomeAgain;m.run=current.id();m.hash=current.review_hash();
        if (!send(m)) return;
        native.notified=true;
    }
    if (!native.peer_leave) return;
    if (!native.returning) {
        if (continuity::completed()) return;
        if (!savefile_queue_switch(current.result().updated,true)) {
            report("Cannot reopen home. Return to menu to load the saved result.",true);native.leave=false;return;
        }
        session_gameplay(false);
        native.returning=true;
        return;
    }
    if (house_box_switch() || !house_box_home()) return;
    if (!native.home_loaded) {
        ExpeditionMsg m{};m.op=Op::HomeLoaded;m.run=current.id();m.hash=current.review_hash();
        if (!send(m)) return;
        native.home_loaded=true;
    }
    if (!native.peer_home) return;
    auto path=current.path();int slot=current.slot();
    const bool guest=current.guest();
    const uint64_t next=current.id()+0x9e3779b97f4a7c15ULL;
    // Home is live again; retain the verified bytes instead of opening a busy slot.
    auto snapshot=current.result().updated;
    reset();
    current.begin(guest,next);native.box.begin(guest,next);
    continuity::init(next);
    if (auto e=current.enter_home(path,slot,&snapshot)) {interrupt(e);return;}
    report("Own house ready. Put two cats in the adventure box.");
}
}

void toggle(size_t index) { current.toggle(index); }
void request_lock() { if (current.stage() == Stage::Picking) lock_requested = true; }
void request_pick(uint32_t index) {
    if (session_native_box() && awaiting_delivery()) return;
    if (current.my_turn() && index < current.result().choices.size() &&
        current.result().choices[index].owner == -1 && pick_requested == kMaxLoot)
        pick_requested = index;
}
void request_approval() {
    if (current.stage() == Stage::Review && !current.drafting()) approval_requested = true;
}
bool awaiting_delivery() { return !delivery.decisions.empty(); }
bool ready_to_write() { return current.can_apply() && !awaiting_delivery(); }
void request_apply() { if (ready_to_write()) apply_requested = true; }
bool allow_new_day() {
    if (session_native_box()) return current.stage()==Stage::Local && !native.box.together();
    if (!current.id() || (!successful_return && current.stage()!=Stage::Prepared &&
        current.stage()!=Stage::Confirming && current.stage()!=Stage::Review &&
        current.stage()!=Stage::Applied)) return true;
    log_line("EXPEDITION","blocked new day or adventure in returned temporary house");
    return false;
}

void pump() {
    const auto stage = current.stage();
    if (stage == Stage::Off || stage == Stage::Aborted) return;
    if (session_native_box() && !(stage==Stage::Applied && native.home_loaded && native.peer_home) &&
        continuity::pump()) return;
    if (stage == Stage::Applied) {
        // Steam may deliver the final HomeLoaded and Bye in the same pump.
        // Both writes and both reloads are already done. Complete only the
        // local transition, with no more sends or writes, before teardown.
        if (session_native_box() && native.home_loaded && native.peer_home) {
            pump_home(); return;
        }
        if (net_peer_count()==2 && net_link_active(current.guest()?kHostPeer:1)) {
            retry_delivery();
            if (session_native_box()) pump_home();
        }
        return;
    }
    if (net_peer_count() != 2 || !net_link_active(current.guest() ? kHostPeer : 1) ||
        lockstep_halted()) {
        interrupt("Disconnected or out of sync. Originals preserved.");
        return;
    }
    if ((stage == Stage::Staging || stage == Stage::Prepared || stage == Stage::Confirming ||
         marker.run) && Clock::now() - transfer_started > std::chrono::seconds(120)) {
        log_line("EXPEDITION","checkpoint timeout stage=%u marker=%u retries=%u",
                 unsigned(stage),unsigned(marker.op),delivery.resends);
        interrupt("Timed out waiting for the same checkpoint. Original preserved.");
        return;
    }
    if (session_native_box() && stage==Stage::Adventure && successful_return &&
        Clock::now()-native.since>std::chrono::minutes(2)) {
        interrupt("Timed out waiting for a safe return. Original preserved.");return;
    }
    if (!retry_delivery()) return;
    if (session_native_box() && (stage==Stage::Local || stage==Stage::Prep || stage==Stage::Loading)) {
        pump_private();return;
    }
    if (lock_requested) {
        lock_requested = false;
        if (auto e = current.lock()) { report(e,true); return; }
        selection_locked = selection_time();
        if (current.guest() && !send_selection(selection_locked)) return;
        report(current.guest() ? "Selection sent. Waiting for the host to acknowledge delivery."
                               : "Selection locked. Waiting for the other player.");
    }
    if (current.stage() == Stage::Locked && !current.can_assemble() && !marker.run) {
        // During selection only the immutable unacknowledged offer can
        // be retried. Never recreate a Party or repeat a local action.
        const auto now = selection_time();
        const bool pending = current.guest() && !current.offer_acknowledged();
        if (pending && now - selection_locked >= std::chrono::seconds(32)) {
            interrupt("Selection delivery timed out. Reconnect from the menu. Original preserved.");
            return;
        }
        if (now - selection_locked >= std::chrono::minutes(10)) {
            interrupt("Selection timed out. Reconnect from the menu. Original preserved.");
            return;
        }
        if (pending && now - last_offer >= std::chrono::seconds(4) && !send_selection(now)) return;
    }
    if (current.can_assemble()) assemble_party();
    if (pick_requested != kMaxLoot) {
        const auto index = pick_requested;
        pick_requested = kMaxLoot;
        ExpeditionMsg m{};
        if (session_native_box()) {
            // A click stays pending until the peer validated it against the
            // same draft. No local item disappears on an unconfirmed click.
            if (!current.my_turn() || awaiting_delivery() || index>=current.result().choices.size() ||
                current.result().choices[index].owner!=-1) return;
            m.op=Op::Pick; m.run=current.id(); m.hash=current.review_hash(); m.pick=index;
            if (!continuity::decision(m,true)) return;
        } else if (auto e = current.pick(index,m)) { interrupt(e); return; }
        if (!queue_decision(m)) return;
    }
    if (approval_requested) {
        approval_requested = false;
        ExpeditionMsg m{};
        if (current.approve(m) && (!continuity::decision(m) || !queue_decision(m))) return;
    }
    if (apply_requested) {
        apply_requested = false;
        if (!continuity::before_payment()) return;
        if (auto e = current.apply()) report(e,true);
        else {
            ExpeditionMsg m{};
            if (!current.receipt(m) || !continuity::decision(m) || !queue_decision(m))
                report("Saved locally, but could not notify the other player. See mgmp_backups beside your save.",true);
            else
                report(config().test_copy ? "Test copy saved once. Backup in mgmp-lab/<account>/mgmp_backups."
                                          : "Saved once. Backup in saves/mgmp_backups.");
        }
    }
}

void receive(uint8_t from, const ExpeditionMsg& m) {
    if (session_native_box()) {
        if (from!=(current.guest()?kHostPeer:1)) return;
        if (m.op==Op::Continuity) {continuity::receive(m);return;}
        if (!continuity::accepting_game()) return;
    }
    if (!current.id() || m.run != current.id() || current.stage() == Stage::Aborted ||
        from != (current.guest() ? kHostPeer : 1) ||
        !expedition_allowed(m.op, current.guest())) return;
    trace("<-",m);
    if (session_native_box()) {
        const auto s=current.stage();
        if (m.op==Op::Route) {
            // A faster peer may finish reloading before our private house
            // is ready. Copy values before net_msg_release frees m.data.
            RouteFrame frame{};
            if (!expedition_valid(m) || !m.data || savefile_hash(m.data,m.size[0])!=m.hash ||
                !decode_route(m.data,m.size[0],current.guest(),frame) ||
                !native.box.together() || frame.roster!=native.box.fingerprint()) {
                interrupt(kVoteError);return;
            }
            if (native.classes && native.vote.agreed()) return; // delayed duplicate
            if ((s!=Stage::Prep && !(s==Stage::Local && frame.op==RouteOp::Options)) ||
                native.route_inbox.size()>=32) {interrupt(kVoteError);return;}
            native.route_inbox.push_back(frame);
            return;
        }
        if (expedition_payload(m.op) || m.op==Op::Ready) {
            if ((m.op==Op::Preview || m.op==Op::Loadout) && !native.vote.agreed()) {
                interrupt(kVoteError);return;
            }
            if ((s!=Stage::Local && s!=Stage::Picking && s!=Stage::Prep) || !native.box.receive(m)) {
                interrupt("Invalid box or loadout. Original preserved.");return;
            }
            if (m.op==Op::Loadout && !native.vote.matches(native.box.kits()[!current.guest()].route)) {
                interrupt(kWrongRoute);return;
            }
            log_line("BOX","peer op=%u revision=%llu ready=%u packed=%u",unsigned(m.op),
                     native.box.remote().revision,unsigned(native.box.remote().ready),unsigned(native.box.packed(true)));
            return;
        }
        if (m.op==Op::Joint) {
            if (s!=Stage::Prep || marker.run || !native.box.packed(false) || !native.box.packed(true))
                interrupt("Unexpected joint launch.");
            else { marker=m;transfer_started=Clock::now(); }
            return;
        }
        if (m.op==Op::MapLoaded) {
            if (s==Stage::Loading && m.hash==continuity::map_receipt()) native.peer_loaded=true;
            else if (s!=Stage::Adventure || m.hash!=continuity::map_receipt()) interrupt("Map receipt mismatch.");
            return;
        }
        if (m.op==Op::HomeLoaded) {
            if (s==Stage::Applied && m.hash==current.review_hash() && native.peer_leave) native.peer_home=true;
            return;
        }
        if (m.op==Op::HomeAgain) {
            if (s==Stage::Applied && m.hash==current.review_hash()) native.peer_leave=true;
            return;
        }
        if (m.op==Op::Offer || m.op==Op::Party || m.op==Op::Launch || m.op==Op::Enter ||
            m.op==Op::Staged || m.op==Op::OfferAck) {interrupt("Unexpected legacy selection.");return;}
    } else if (m.op>Op::Cancel) return;
    if (m.op==Op::Delivered) {
        if (awaiting_delivery() && decision_id(delivery.decisions.front())==m.hash) {
            const auto& pending=delivery.decisions.front();
            if (session_native_box() && pending.op==Op::Pick) {
                ExpeditionMsg accepted{};
                if (pending.hash!=current.review_hash() || current.pick(pending.pick,accepted)) {
                    interrupt("Equipment draft mismatch. No slot changed.");return;
                }
                if (!continuity::decision(accepted)) return;
            }
            delivery.decisions.pop_front();
            delivery.first_decision=Clock::now();
            if (awaiting_delivery()) send_front();
        }
        return;
    }
    if (m.op==Op::Pick || m.op==Op::Approve || m.op==Op::Applied) {
        const auto id=decision_id(m);
        if (!delivery.received.count(id)) {
            // A later choice can overtake a lost ACK. The peer will retry
            // this immutable decision after we have committed our own.
            if (session_native_box() && awaiting_delivery() && delivery.decisions.front().op==Op::Pick) return;
            // An approval for an empty draft can cross a lost ReviewOpen.
            // Its sender keeps the decision pending until this peer is ready.
            if (current.guest() && current.stage()==Stage::Confirming && m.op==Op::Approve) return;
            if (m.op==Op::Applied) {
                if (!current.acknowledge(m)) return;
            } else if (auto e=current.accept_decision(m)) { interrupt(e); return; }
            if (!continuity::decision(m)) return;
            delivery.received.insert(id);
        }
        ExpeditionMsg ack{};
        ack.run=m.run; ack.op=Op::Delivered; ack.hash=id;
        send(ack);
        return;
    }
    if (current.stage() == Stage::Applied) return;
    if (m.op == Op::Cancel) { interrupt("Partner cancelled. Original preserved.", false); return; }
    if (m.op == Op::Offer) {
        const bool retry = current.remote_locked();
        if (auto e = current.accept_offer(m)) { interrupt(e); return; }
        log_line("EXPEDITION","selection %s records=%u+%u bytes",
                 retry ? "duplicate" : "received",m.size[0],m.size[1]);
        if (current.stage() == Stage::Picking || current.stage() == Stage::Locked) {
            ExpeditionMsg ack{};
            if (!current.receipt(ack) || !send(ack)) interrupt(kTransferError);
        }
        return;
    }
    if (m.op == Op::OfferAck) {
        if (current.stage() != Stage::Locked || current.offer_acknowledged()) return;
        if (!current.acknowledge(m)) { interrupt("Selection acknowledgement mismatch. Original preserved."); return; }
        report("Host received your cats. Waiting for party assembly.");
        return;
    }
    if (m.op == Op::Party || m.op == Op::Launch || m.op == Op::Return) {
        if (m.op==Op::Return && delivery.returned.run) {
            const auto& old=delivery.returned;
            if (old.hash!=m.hash || old.exhausted!=m.exhausted || std::memcmp(old.worn.data(),m.worn.data(),sizeof(m.worn)))
                interrupt("Conflicting return checkpoint. Original preserved.");
            // Same bytes already held or applied. A following unmarked
            // SAVEFILE is ignored outside House, never reload the scene.
            return;
        }
        if (marker.run) { interrupt("Missing expedition checkpoint."); return; }
        marker = m;
        if (m.op==Op::Return) delivery.returned=m;
        transfer_started = Clock::now();
        return;
    }
    if (m.op==Op::Prepared || m.op==Op::Confirm || m.op==Op::Receipt || m.op==Op::ReviewOpen) {
        if (!delivery.review_hash) return;
        if (delivery.review_hash!=m.hash) {
            log_line("EXPEDITION","!! review mismatch local=%016llx peer=%016llx",
                     delivery.review_hash,m.hash);
            interrupt("Return summary mismatch. Original preserved.");
            return;
        }
        if (current.stage()==Stage::Review) {
            if (!current.guest() && m.op==Op::Receipt) {
                ExpeditionMsg reply=m;
                reply.op=Op::ReviewOpen;
                send(reply);
            }
            return;
        }
    }
    if (current.acknowledge(m)) {
        if (current.stage()==Stage::Confirming || current.stage()==Stage::Review) {
            delivery.image.clear();
            delivery.last_transfer=Clock::now();
            transfer_started=delivery.last_transfer;
        }
        ExpeditionMsg reply{};
        if (current.receipt(reply) && !send(reply)) return;
        report_stage();
    }
}

void observe_inventory(const InventoryMsg& inventory,const WornGear& equipped) {
    if (!session_native_box() || current.guest() || current.stage()!=Stage::Adventure) return;
    std::set<uint64_t> present;
    for (const auto& slot:equipped) if (slot.name) present.insert(slot.name);
    for (unsigned i=0;i<kInvBuckets;++i) {
        const auto* data=inventory.data[i];
        Items items;
        if (!data || inventory.size[i]>kMaxInvBytes ||
            !read_items(Bytes(data,data+inventory.size[i]),items)) return;
        for (const auto& item:items) present.insert(item.hint().name);
    }
    // No partial snapshot may destroy an item. Only mark a family once every
    // copy has gone from all three buckets and all twenty equipped slots.
    const auto& carried=current.party().carried;
    for (size_t i=0;i<carried.size() && i<52;++i) {
        const auto bit=uint64_t(1)<<i;
        if (!carried[i].bonus && !(native.exhausted&bit) && !present.count(carried[i].item.hint().name)) {
            native.exhausted|=bit;
            log_line("BOX","carried serial=%zu owner=%d absent at node boundary",i,carried[i].owner);
        }
    }
}

void remember_worn(size_t party_index, const CatDataMsg& raw) {
    if (current.guest() || current.stage() != Stage::Adventure || party_index >= 4 ||
        !raw.data || !raw.size || raw.size > kRecordLimit) return;
    if (!worn_hints({raw.data,raw.data+raw.size},current.party().identities[party_index],
                    worn.data()+party_index*5))
        log_line("EXPEDITION","No pre-return outfit for party member %zu",party_index);
}

void returning(bool success) {
    if (!current.id() || current.guest() || current.stage() != Stage::Adventure) return;
    if (!success) { continuity::failed(); interrupt("Adventure failed. Both original homes preserved."); return; }
    successful_return = true;
    native.since=Clock::now();
}

bool can_publish() {
    if (!session_own_cats()) return true;
    // A verified return freezes this run, including while the player decides
    // whether to apply. Later House ticks may not begin another expedition.
    return (current.stage() == Stage::House || current.stage() == Stage::Adventure) &&
           !current.guest() && net_peer_count() == 2;
}

bool publish_marker(Op op, const SaveFileMsg& checkpoint) {
    if (!session_own_cats()) return true;
    if (!can_publish()) return false;
    if (op != Op::Launch && op != Op::Return) {
        // Late House autosaves must not overtake the explicit return event.
        if (current.stage()!=Stage::House) return false;
        if (verify_house_sync({checkpoint.data,checkpoint.data+checkpoint.size},current.party())) return true;
        interrupt("Unverified house checkpoint. Original preserved.");
        return false;
    }
    if (op == Op::Return && !successful_return) return false;
    ExpeditionMsg m{};
    m.op = op;
    m.run = current.id();
    m.hash = checkpoint.hash;
    if (op == Op::Return) { m.worn = worn; m.exhausted=native.exhausted; }
    const Bytes image(checkpoint.data,checkpoint.data+checkpoint.size);
    if (auto e = current.checkpoint(m,image)) { interrupt(e); return false; }
    transfer_started = Clock::now();
    if (op==Op::Return) {
        if (!continuity::return_saved(m,image)) return false;
        delivery.returned=m;
        delivery.image=image;
        delivery.last_transfer=transfer_started;
        delivery.review_hash=current.review_hash();
        log_line("EXPEDITION","host review hash=%016llx",delivery.review_hash);
    }
    report_stage();
    return send(m);
}

bool accept_checkpoint(const SaveFileMsg& checkpoint) {
    if (!session_own_cats()) return true;
    if (!current.guest() || current.stage() == Stage::Aborted) return false;
    if (!marker.run) {
        if (current.stage()!=Stage::House) {
            log_line("EXPEDITION","unmarked checkpoint ignored hash=%016llx bytes=%u stage=%u",
                     checkpoint.hash,checkpoint.size,unsigned(current.stage()));
            return false;
        }
        if (verify_house_sync({checkpoint.data,checkpoint.data+checkpoint.size},current.party())) return true;
        interrupt("Unverified house checkpoint. Original preserved.");
        return false;
    }
    const auto m = marker;
    marker = {};
    if (m.op==Op::Return)
        log_line("EXPEDITION","guest received return bytes=%u hash=%016llx marker=%016llx",
                 checkpoint.size,checkpoint.hash,m.hash);
    const Bytes image(checkpoint.data,checkpoint.data+checkpoint.size);
    if (session_native_box() && m.op==Op::Joint) {
        switch_joint(m,image);return current.stage()==Stage::Loading;
    }
    if (auto e = current.checkpoint(m,image)) { interrupt(e); return false; }
    if (m.op==Op::Return) {
        if (!continuity::return_saved(m,image)) return false;
        delivery.review_hash=current.review_hash();
        delivery.last_transfer=Clock::now();
        log_line("EXPEDITION","guest review hash=%016llx",delivery.review_hash);
    }
    if (current.stage() == Stage::Staging && !savefile_stage_expedition(checkpoint)) {
        interrupt("Could not stage the temporary home. Original preserved.");
        return false;
    }
    transfer_started = Clock::now();
    report_stage();
    if (current.stage() == Stage::Staging || current.stage() == Stage::Prepared) {
        ExpeditionMsg response{};
        if (!current.receipt(response) || !send(response)) return false;
    }
    return true;
}

} // namespace mgmp::expedition
