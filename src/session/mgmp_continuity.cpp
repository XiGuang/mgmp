#include "mgmp_continuity_internal.h"
#include "mgmp_expedition.h"
#include "mgmp_session.h"
#include "mgmp_net.h"
#include "mgmp_savefile.h"
#include "mgmp_leave.h"
#include "mgmp_lockstep.h"
#include "mgmp_addresses.h"
#include "mgmp_log.h"
#include <windows.h>
#include <algorithm>

namespace mgmp::continuity {
#ifdef MGMP_SESSION_TEST
uint64_t test_clock_ms=0;
#endif
namespace detail {
Desk desk;
Runtime g;
uint64_t now() {
#ifdef MGMP_SESSION_TEST
    return GetTickCount64()+test_clock_ms;
#else
    return GetTickCount64();
#endif
}
void phase(Phase p,uint64_t timeout) {
    g.phase=p;
    g.deadline=timeout?now()+timeout:0;
}
bool fail(const char* why) {
    abort(why);
    expedition::interrupt(why);
    return false;
}
bool send(Packet p) {
    p.epoch=g.epoch;
    ExpeditionMsg m{};
    Bytes data;
    if (p.encode(g.session,!g.guest,m,data) && net_send_expedition(m)) return true;
    return fail("Could not send co-op checkpoint. Reconnect from save selection.");
}
bool send_image(const Bytes& image) {
    SaveFileMsg m{};
    m.hash=digest(image); m.data=const_cast<uint8_t*>(image.data());
    m.size=uint32_t(image.size());m.fresh=1;
    strcpy_s(m.name,"expedition.sav");
    return net_send_savefile_to(1,m) || fail("Checkpoint transfer interrupted.");
}

bool at_menu() {
    bool paused=true;
    return !savefile_adventure_is_loaded() &&
           ((leave_find_scene(kScene_MainMenu,nullptr,&paused) && !paused) ||
            (leave_find_scene(kScene_SaveSelect,nullptr,&paused) && !paused));
}
void arm_exit() {
    if (desk.exiting) return;
    desk.exiting=true;
    desk.since=now();
    desk.panel=Panel::Leaving;
    leave_request_local();
}
void release_slot() {
    if (g.book.active() && !g.book.finish(false))
        log_line("RESUME","!! both paid, journal could not be retired; verify on reopening");
}
}
using namespace detail;

View view() {
    View v;
    v.error=desk.error;
    const auto& j=g.book.active()?g.book:desk.selection;
    v.guest=j.guest; v.slot=j.slot; v.steam=j.partners.host!=0;
    v.partner=j.guest?j.partners.host:j.partners.guest;
    v.review=j.review.image!=0;
    v.paid=j.review.applied!=0 || j.writing();v.done=j.review.applied==3;
    if (!j.points.empty()) {
        v.generation=j.points.back().seq;
        v.target=j.points.back().target;
    }
    v.finish_screen=g.phase==Phase::WaitMap;
    v.peer_busy=g.phase==Phase::Storing && g.peer_busy;
    v.waiting_menu=desk.exiting && g.menu_local;
    v.panel=desk.panel;
    if (v.panel==Panel::None && g.phase!=Phase::Stopped) {
        // A guest's unnumbered proposal can still be waiting on a newer
        // map checkpoint. Display that ballot only after the host binds it.
        if (g.vote.active() && g.vote.ticket && g.phase==Phase::Live) {
            v.panel=Panel::Vote;
            v.retry=g.vote.retry;v.mine=g.vote.mine;v.approved=g.vote.local;
            const auto t=now();
            v.seconds=g.vote.until>t?uint32_t((g.vote.until-t+999)/1000):0;
        } else if (block_gameplay() || entry_pending()) v.panel=Panel::Sync;
    }
    return v;
}
void request(Action a) { if (desk.action==Action::None) desk.action=a; }
bool reconnecting() { return desk.panel==Panel::Lobby && desk.selection.active(); }
bool connect_as(bool host,bool steam) {
    if (reconnecting()) return host!=desk.selection.guest && steam==bool(desk.selection.partners.host);
    return desk.panel==Panel::None;
}
bool leaving() { return desk.exiting; }
// PauseMenu can be attached behind unrelated scenes. A live sidebar
// button is the evidence that the pause menu is actually open. Allow
// several game frames for an already-open sidebar to report its buttons.
bool should_open_pause() {
    return desk.exiting && !g.menu_local && now()-desk.since>=180 &&
        !leave_sidebar_seen() && !at_menu();
}
bool manual_exit() {
    return desk.exiting && !g.menu_local && now()-desk.since>=8000;
}
bool blocks_input() { return view().panel!=Panel::None; }
bool entry_pending() {return g.enter && g.phase==Phase::Live;}
bool block_gameplay() {
    return desk.exiting || desk.panel==Panel::Lost || g.vote.active() ||
           (g.phase!=Phase::Off && g.phase!=Phase::Live && g.phase!=Phase::WaitMap && g.phase!=Phase::Review &&
            (g.phase!=Phase::Loading || g.resuming));
}
bool accepting_game() {
    return g.phase!=Phase::Auth && g.phase!=Phase::List && g.phase!=Phase::NeedReturn &&
           g.phase!=Phase::Match && g.phase!=Phase::Install && g.phase!=Phase::Execute &&
           g.phase!=Phase::Stopped;
}
bool awaiting_map() { return g.phase==Phase::Loading && g.resuming; }
bool reviewing_from_menu() { return g.restored_review && g.phase==Phase::Review; }

bool inspect(const Path& path,int index) {
    if (desk.exiting || desk.panel!=Panel::None) return true;
    if (path.empty()) return false;
    Journal j;
    const auto state=j.open(path,index);
    if (state==Suspended::None) return false;
    desk={};
    desk.selection=std::move(j);
    desk.panel=state==Suspended::Damaged?Panel::Damaged:Panel::Slot;
    if (net_active() || session_own_cats()) session_request_disconnect();
    log_line("RESUME","intercepted slot=%d state=%u",index,unsigned(state));
    return true;
}

void offline_pump() {
    if (desk.exiting) {
        leave_pump();
        if (at_menu()) {
            // Steam Bye may discard an unread Execute. Keep pumping until
            // the peer is also at the menu, or the transport has gone away.
            // TCP hosts keep listening after the guest disconnects. Once
            // that link is gone its last AtMenu can no longer be awaited.
            if (g.phase==Phase::Closing && net_link_active(g.guest?kHostPeer:1) &&
                now()-desk.since<60000) {
                if (!g.menu_local) {
                    Packet p;p.kind=Kind::AtMenu;p.id=g.point();
                    g.menu_local=true;
                    send(p);
                }
                if (!g.menu_peer) return;
            }
            log_line("RESUME","returned to menu via native quit");
            leave_shutdown(true);
            desk.exiting=false;
            if (g.phase==Phase::Loading && g.resuming) {
                desk.panel=Panel::None;
            } else {
                if (g.phase==Phase::Closing) phase(Phase::Stopped);
                desk={};
                if (session_own_cats() || net_active()) session_request_disconnect();
            }
        }
        return;
    }
    if (desk.panel==Panel::None) return;
    const auto command=desk.action;
    desk.action=Action::None;
    if (desk.panel==Panel::Lost) {
        if (command==Action::Close) desk.close_on_disconnect=true;
        if (desk.close_on_disconnect) {
            // session_shutdown clears the native leave request. Arm that
            // button only after it has torn down the previous simulation.
            if (net_active() || session_own_cats()) {session_request_disconnect();return;}
            if (at_menu()) desk={};
            else arm_exit();
        }
        return;
    }
    if (command==Action::Back) {
        if (desk.panel==Panel::Abandon || desk.panel==Panel::Finished) desk.panel=Panel::Slot;
        else {
            if (net_active() || session_own_cats()) session_request_disconnect();
            desk={};
        }
        return;
    }
    auto& j=desk.selection;
    if (command==Action::Resume && desk.panel==Panel::Slot) {
        Trip check;
        if (auto e=j.restore(check)) {desk.error=e; return;}
        if (!j.review.image && j.available(check.party()).empty()) {
            desk.error="No verified map checkpoint remains.";return;
        }
        if (check.stage()==Stage::Applied && !(j.review.applied&j.side())) {
            auto update=j.review;update.applied|=j.side();
            if (auto e=j.record(update)) { desk.error=e;return; }
        }
        session_set_own_cats(true);
        desk.error=nullptr;
        desk.panel=Panel::Lobby;
        return;
    }
    if (command==Action::Abandon && desk.panel==Panel::Slot && !j.review.applied && !j.writing())
        desk.panel=Panel::Abandon;
    if (command==Action::ConfirmAbandon && desk.panel==Panel::Abandon) {
        if (j.finish(true)) desk={};
        else desk.error="Cannot abandon a changed or partially settled slot.";
    }
    if (command==Action::Close && desk.panel==Panel::Slot && j.review.applied==3)
        desk.panel=Panel::Finished;
    if (command==Action::ConfirmUnlock && desk.panel==Panel::Finished && j.review.applied==3) {
        Trip check;
        if (!j.restore(check) && check.stage()==Stage::Applied && j.finish(false)) desk={};
        else desk.error="Could not verify both settlement receipts.";
    }
}
void reset() { g={};desk.action=Action::None; }
void disconnect() {
    if (g.book.active() && !desk.exiting && desk.panel==Panel::None) {
        if (g.book.review.applied==3 && !awaiting_delivery()) release_slot();
        else abort("Partner disconnected. Reopen the same slot to resume.");
    }
}
void abort(const char* why) {
    if (g.phase==Phase::Stopped || (!g.book.active() && g.phase==Phase::Off)) return;
    const auto old=g.phase;
    g.vote={};
    phase(Phase::Stopped);
    desk.error=why;
    if (!desk.exiting && desk.panel!=Panel::Lobby) {
        if (g.resuming && (old==Phase::Auth || old==Phase::List || old==Phase::Match ||
                           old==Phase::NeedReturn || old==Phase::Install)) {
            desk.selection=g.book;
            desk.panel=Panel::Lobby;
        } else if (desk.panel==Panel::None) {
            desk.selection=g.book; // preserve the original card number after session teardown
            desk.panel=Panel::Lost;
        }
    }
    if (session_own_cats()) session_request_disconnect();
    log_line("RESUME","suspended stage=%u reason=%s",unsigned(old),why);
}
void init(uint64_t session) {
    g.session=session;
    g.guest=trip().guest();
    if (!reconnecting()) return;
    g.book=std::move(desk.selection);
    desk={};
    g.resuming=true;
    phase(Phase::Auth,30000);
    const auto partners=session_partners();
    Packet a;
    a.kind=Kind::Auth;
    a.id=g.book.signature();
    if (g.guest!=g.book.guest || !authenticate(g.book,partners,g.session,g.guest,a.proof)) {
        fail("Original Steam accounts, roles, game build and transport required.");return;
    }
    if (auto e=g.book.restore(g.prepared)) {fail(e);return;}
    send(a);
}
const char* start(const Loadouts& kits) {
    if (!g.session || !session_native_box()) return "No authenticated connection.";
    if (auto e=g.book.start(trip(),kits,session_partners())) return e;
    g.high=g.book.sequence;
    phase(Phase::Loading);
    log_line("RESUME","joint start secured slot=%d gen=1",g.book.slot);
    return nullptr;
}
void receive(const ExpeditionMsg& m) {
    if (!g.session || m.run!=g.session || g.phase==Phase::Stopped) return;
    Packet p;
    if (!p.decode(m,g.guest)) { fail("Invalid checkpoint message.");return; }
    if (p.kind==Kind::AtMenu && p.id==g.point() &&
        ((g.phase==Phase::Closing && p.epoch==g.epoch) ||
         (g.phase==Phase::Execute && p.epoch==g.vote.ticket && !g.vote.retry))) {
        g.menu_peer=true;return;
    }
    if (p.epoch!=g.epoch) {
        log_line("RESUME","ignored prior attempt frame op=%u",unsigned(p.kind));
        return;
    }
    if (p.kind<=Kind::Match) resume_packet(p);
    else if (g.book.active()) checkpoint_packet(p);
}
bool incoming(const SaveFileMsg& m) {
    if (g.phase==Phase::NeedReturn || g.phase==Phase::Receiving) {
        if (!g.guest || !m.fresh || !m.data || !m.size || m.size>kMaxSaveBytes ||
            savefile_hash(m.data,m.size)!=m.hash) {
            fail("Invalid checkpoint payload.");return true;
        }
        Bytes image(m.data,m.data+m.size);
        if (g.phase==Phase::NeedReturn) receive_return(image);
        else receive_map(image);
        return true;
    }
    return !accepting_game();
}

bool return_saved(const ExpeditionMsg& m,const expedition::Bytes& image) {
    if (!g.book.active()) return true;
    if (g.phase!=Phase::Live || !trip().review_hash() || m.run!=g.book.run)
        return fail("Return crossed an unfinished checkpoint.");
    Review r;
    r.image=m.hash; r.exhausted=m.exhausted; r.worn=m.worn;
    r.head=r.root=trip().review_hash();
    if (auto e=g.book.pin(r,image)) return fail(e);
    g.vote={};g.enter=false;
    phase(Phase::Review);
    log_line("RESUME","return pinned before review root=%016llx",r.root);
    return true;
}
bool decision(const ExpeditionMsg& m,bool pending) {
    if (!g.book.active()) return true;
    if (g.phase!=Phase::Review || !g.book.review.image) return fail("Missing durable review.");
    const auto& t=trip();
    auto r=g.book.review;
    if (m.op==Op::Pick) {
        if (pending) r.pending=m.pick;
        else {
            if (r.pending!=kMaxLoot && r.pending!=m.pick) return fail("Draft receipt conflict.");
            r.pending=kMaxLoot;r.picks.push_back(m.pick);
        }
    }
    if (r.picks.size()!=t.picked()) return fail("Draft length mismatch.");
    r.head=t.review_hash();
    if (t.approved()) r.approvals|=g.book.side();
    if (t.remote_approved()) r.approvals|=3-g.book.side();
    if (t.stage()==Stage::Applied) r.applied|=g.book.side();
    if (t.remote_applied()) r.applied|=3-g.book.side();
    if (auto e=g.book.record(r)) return fail(e);
    return true;
}
bool before_payment() {
    if (!g.book.active()) return true;
    if (g.phase!=Phase::Review || !trip().can_apply() || g.book.review.head!=trip().review_hash() ||
        !g.book.authorize()) return fail("Cannot verify the local adventure journal before payment.");
    return true;
}
bool completed() {
    if (g.book.active()) {
        if (!g.book.finish(false)) {
            fail("Could not close the verified settlement.");
            return true; // do not start a native home transition after failure
        }
        log_line("RESUME","both settlements verified, slot unlocked");
    }
    if (!g.restored_review) return false;
    // Reconnected reviews run on SaveSelection. Nothing was loaded or
    // attached to a house here, just release the cards now.
    desk={};
    phase(Phase::Stopped);
    session_request_disconnect();
    return true;
}
void failed() {
    if (!g.book.active() || g.book.review.image) return;
    Packet p;
    p.kind=Kind::Failed;p.id=g.point();
    if (!g.guest) send(p);
    if (g.book.finish(true)) {
        log_line("RESUME","adventure failed, no rewards and original verified");
        phase(Phase::Off);
    }
}

bool pump() {
    if (g.phase==Phase::Off) return false;
    if (g.phase==Phase::Stopped) return true;
    if (g.book.active() && g.phase!=Phase::Closing &&
        (net_peer_count()!=2 || !net_link_active(g.guest?kHostPeer:1))) {
        // A Steam Bye can displace HomeAgain in the same SDK pump.
        // A restored review is still at the slot picker. Both Applied
        // receipts and our last Delivered already prove completion.
        if (g.restored_review && g.phase==Phase::Review && trip().stage()==Stage::Applied &&
            g.book.review.applied==3 && !awaiting_delivery()) {
            completed();return true;
        }
        fail("Partner disconnected. Reopen the same slot to resume.");
        return true;
    }
    if (g.deadline && now()>g.deadline) {
        log_line("RESUME","!! deadline reached stage=%u gen=%llu entry=%u menu=%u",
                 unsigned(g.phase),g.book.points.empty()?0:g.book.points.back().seq,
                 unsigned(g.enter),unsigned(desk.exiting));
        fail("Checkpoint timed out. Reopen the same slot with your partner.");
        return true;
    }
    if (g.phase==Phase::Install) { install();return true; }
    if (g.phase==Phase::Execute) { commit_vote();return true; }
    if (g.phase==Phase::Loading) return g.resuming && !savefile_reopened();
    if (g.phase==Phase::Review) return false;
    if (g.phase==Phase::Live || g.phase==Phase::Capture || g.phase==Phase::WaitMap) tick_live();
    return g.phase!=Phase::Live;
}
uint64_t battle_identity(uint64_t seed) {
    if (!g.book.active()) return seed;
    const uint64_t inputs[]{g.session,g.epoch,g.point(),seed};
    // Transport identity only. Never change MapNode or the game's TLS RNG.
    return savefile_hash(inputs,sizeof inputs);
}
uint64_t map_receipt() {
    if (!g.book.active()) return trip().launch_hash();
    const uint64_t inputs[]{g.session,g.epoch,g.point(),g.book.signature()};
    return savefile_hash(inputs,sizeof inputs);
}
void loaded() {
    if (!g.book.active()) return;
    const auto& target=g.book.points.back().target;
    g.enter=g.resuming && target.battle();
    // An event, a shop or an upgrade restores the map BEFORE the choice.
    // Battles and bosses automatically re-enter the original target.
    g.inside=false;
    g.resuming=false;
    g.entered_at=g.map_since=0;
    desk={};
    phase(Phase::Live,g.enter?90000:0);
    log_line("RESUME","both maps ready gen=%llu attempt=%llu auto_entry=%u",
             g.book.points.back().seq,g.epoch,unsigned(g.enter));
}
} // namespace mgmp::continuity
