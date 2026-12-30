#include "mgmp_continuity_internal.h"
#include "mgmp_expedition.h"
#include "mgmp_session.h"
#include "mgmp_savefile.h"
#include "mgmp_leave.h"
#include "mgmp_lockstep.h"
#include "mgmp_log.h"
#include <algorithm>

namespace mgmp::continuity {
using namespace detail;
namespace {
constexpr uint64_t kVoteMs=30000;
constexpr uint64_t kDiskMs=90000;

bool battle_live() {
    if (!g.inside || g.book.points.empty() || !g.book.points.back().target.battle()) return false;
    return leave_find_scene("Battle",nullptr,nullptr) && lockstep_in_battle();
}
bool playing() {
    return g.live() && !g.enter && !returning_home() && trip().stage()==Stage::Adventure &&
           !lockstep_halted() && !desk.exiting;
}

void capture(const Target& target,bool for_vote=false,bool from_guest=false) {
    g.peer_busy=false;
    g.requested=target;
    g.next_capture=0;g.capture_wait=nullptr;
    g.after_vote=for_vote;g.vote_from_guest=from_guest;
    phase(Phase::Capture,15000);
    log_line("RESUME","waiting for clean map gen=%llu target=%u suspend=%u",g.high+1,
             unsigned(target.node.node_count!=0),unsigned(for_vote));
}
bool stage_map() {
    if (now()<g.next_capture) return false;
    Bytes image;
    const char* reason=nullptr;
    if (!savefile_capture_map(image,reason)) {
        g.next_capture=now()+100;
        if (reason!=g.capture_wait) {
            g.capture_wait=reason;
            log_line("RESUME","capture deferred gen=%llu reason=%s",g.high+1,reason);
        }
        return false;
    }
    log_line("RESUME","captured committed map + live kit gen=%llu",g.high+1);
    auto& a=g.pending;
    a={};
    a.target=g.requested;
    a.seq=g.high+1;
    a.image=digest(image);
    a.exhausted=exhausted_items();
    if (auto e=g.book.stage(a,image,trip().party())) return fail(e);
    Packet p;
    p.kind=Kind::Stage;p.point=a;p.id=a.id(g.book.run);
    phase(Phase::Storing,kDiskMs);
    log_line("RESUME","staged gen=%llu node=%u count=%u type=%u image=%016llx exhausted=%llx",
             a.seq,a.target.node.index,a.target.node.node_count,a.target.node.type,a.image,a.exhausted);
    return send(p) && send_image(image);
}
bool vote_message(Kind k,bool yes=false) {
    Packet p;
    p.kind=k;p.id=g.vote.id;p.ticket=g.vote.ticket;
    p.retry=g.vote.retry;p.yes=yes;
    return send(p);
}
void cancel_vote(const char* why) {
    log_line("RESUME","vote cancelled ticket=%llu reason=%s",g.vote.ticket,why);
    if (!g.guest && g.vote.ticket) vote_message(Kind::Cancel);
    g.vote={};
    desk.action=Action::None;
}
void open_vote(bool retry,bool from_guest) {
    auto& v=g.vote;
    v={};v.id=g.point();v.retry=retry;
    v.until=now()+kVoteMs;
    v.mine=!from_guest;v.local=v.mine;v.remote=from_guest;
    v.ticket=++g.last_ticket;
    log_line("RESUME","poll ticket=%llu guest_requested=%u retry=%u",v.ticket,unsigned(from_guest),unsigned(retry));
    vote_message(Kind::Poll,from_guest);
}

void propose(bool retry,bool from_guest) {
    if (!playing() || g.vote.active() || (retry && !battle_live())) return;
    if (g.guest) {
        auto& v=g.vote;
        v.id=g.point();v.until=now()+kVoteMs;
        v.retry=retry;v.mine=true;v.local=true;
        vote_message(Kind::Propose);
    } else if (!retry && savefile_stable_map() && !battle_live()) {
        capture({},true,from_guest);
    } else open_vote(retry,from_guest);
}

bool verify_vote() {
    if (!playing() || (g.vote.retry && !battle_live()) || g.point()!=g.vote.id ||
        g.book.review.image) return false;
    Journal disk;
    Trip check;
    if (disk.open(g.book.path,g.book.slot)!=Suspended::Adventure ||
        disk.signature()!=g.book.signature() || disk.guest!=g.guest ||
        disk.partners.key!=g.book.partners.key || disk.points.back().id(disk.run)!=g.vote.id ||
        disk.restore(check) || !disk.read(disk.points.back(),check.party(),g.image)) return false;
    g.prepared=std::move(check);
    return true;
}

void vote_tick(Action a) {
    auto& v=g.vote;
    if (v.preparing) {
        if (now()>=v.until) fail("No commit for a prepared restart. Reconnect at the last checkpoint.");
        return;
    }
    if (v.until<=now() || !playing() || (v.retry && !battle_live()) || a==Action::No) {
        if (g.guest && v.ticket) vote_message(Kind::Answer,false);
        cancel_vote(a==Action::No?"declined":v.until<=now()?"expired":"no longer in this battle");
        return;
    }
    if (a==Action::Yes && !v.local && v.ticket) {
        v.local=true;
        if (g.guest) vote_message(Kind::Answer,true);
    }
    if (!g.guest && v.local && v.remote) {
        if (!verify_vote()) {fail("Checkpoint changed before the vote committed.");return;}
        v.preparing=true;
        v.until=now()+kVoteMs;
        vote_message(Kind::Prepare);
    }
}

void vote_packet(const Packet& p) {
    auto& v=g.vote;
    if (p.kind==Kind::Propose) {
        if (p.id==g.point()) propose(p.retry,true);
        return;
    }
    if (p.kind==Kind::Poll) {
        if (p.ticket<=g.last_ticket || v.ticket || p.id!=g.point()) return;
        g.last_ticket=p.ticket;
        const bool requested=v.active() && v.mine && !v.ticket && v.retry==p.retry;
        v={}; v.ticket=p.ticket;v.id=p.id;v.retry=p.retry;
        v.until=now()+kVoteMs;
        v.mine=p.yes && requested;v.local=v.mine;v.remote=!p.yes;
        if (!playing() || (p.yes && !requested) || (p.retry && !battle_live())) {
            vote_message(Kind::Answer,false);
            cancel_vote("stale request");return;
        }
        return;
    }
    if (!v.active() || v.ticket!=p.ticket || v.id!=p.id || v.retry!=p.retry) return;
    if (p.kind==Kind::Cancel) {cancel_vote("peer declined");return;}
    if (p.kind==Kind::Answer) {
        if (!p.yes || now()>=v.until) {cancel_vote("peer declined or expired");return;}
        v.remote=true;
    } else if (p.kind==Kind::Prepare && !v.preparing) {
        if (!v.local || now()>=v.until || !verify_vote()) {
            vote_message(Kind::Answer,false);
            cancel_vote("not approved");
            return;
        }
        v.remote=v.preparing=true;
        v.until=now()+kVoteMs;
        vote_message(Kind::Prepared);
    } else if ((p.kind==Kind::Prepared || p.kind==Kind::Execute) && v.preparing &&
               v.local && v.remote && now()<v.until) {
        if (!playing() || (v.retry && !battle_live())) {fail("Battle changed during vote.");return;}
        if (!g.guest && !vote_message(Kind::Execute)) return;
        phase(Phase::Execute);
    }
}

void committed() {
    const auto& a=g.book.points.back();
    g.high=a.seq;
    g.inside=false;g.map_since=0;
    g.enter=a.target.node.node_count!=0;
    g.pending={};g.requested={};g.peer_busy=false;
    if (g.enter) g.suggest_until=0;
    phase(Phase::Live,g.enter?kDiskMs:0);
    log_line("RESUME","checkpoint confirmed gen=%llu id=%016llx target=%u",g.high,g.point(),unsigned(g.enter));
    if (!g.guest && g.after_vote) {
        g.after_vote=false;
        open_vote(false,g.vote_from_guest);
    }
}
}

bool can_suspend() { return playing() && !g.vote.active(); }
bool can_retry() { return can_suspend() && battle_live(); }
bool before_node(const Target& target) {
    if (!g.book.active()) return true;
    if (!target.valid() || !target.node.node_count) return fail("Invalid map node.");
    if (!g.live() || g.vote.active()) {
        // The user may have clicked just as the automatic post-node
        // checkpoint started. Retain only a value, never the game pointer.
        if (!g.guest && (g.phase==Phase::Capture || g.phase==Phase::Storing) &&
            !g.after_vote && !g.requested.node.node_count && !g.deferred.node.node_count)
            g.deferred=target;
        return false;
    }
    if (g.enter) {
        if (!(target==g.book.points.back().target)) return fail("Map node or full RNG seed changed.");
        return true;
    }
    if (g.guest) return fail("Node entry arrived without a common checkpoint.");
    capture(target);
    return false;
}
bool next_entry(Target& target) {
    if (!g.live() || g.guest || g.vote.active()) return false;
    if (g.enter) { target=g.book.points.back().target;return true; }
    if (!g.deferred.node.node_count) return false;
    target=g.deferred; g.deferred={};
    return true;
}
void entered(const Target& target) {
    if (!g.book.active()) return;
    if (!g.enter || !(target==g.book.points.back().target)) { fail("Stale node.");return; }
    g.deadline=0;
    g.enter=false;g.entered_at=now();g.inside=true;g.map_since=0;
    g.checked_opening=false;g.pending_opening=0;
    const uint64_t seed[]{target.node.seed0,target.rest[0],target.rest[1],target.rest[2]};
    log_line("RESUME","entry verified gen=%llu type=%u node=%u rng=%016llx attempt=%llu",
             g.book.points.back().seq,target.node.type,target.node.index,
             savefile_hash(seed,sizeof seed),g.epoch);
}
bool check_opening(const HashMsg& h) {
    if (!g.inside || g.checked_opening || !g.book.active() || !g.book.points.back().target.battle()) return true;
    const auto& a=g.book.points.back();
    const uint64_t fields[]{h.rng_hash,h.state_hash,h.queue_depth,h.queue_sig};
    const auto value=savefile_hash(fields,sizeof fields);
    if (!h.rng_hash || !value || h.battle_id!=battle_identity(a.target.node.seed0) ||
        (a.opening && a.opening!=value)) {
        log_line("RESUME","!! opening mismatch gen=%llu expected=%016llx observed=%016llx",
                 a.seq,a.opening,value);
        return false;
    }
    if (!a.opening) g.pending_opening=value;
    g.checked_opening=true;
    log_line("RESUME","opening %s gen=%llu hash=%016llx",a.opening?"verified":"observed",a.seq,value);
    return true;
}
void suggest(const Target& target) {
    if (!g.guest || !playing() || g.vote.active() || !target.node.node_count || !target.valid()) return;
    if (g.suggest_until>now()+11000 && target==g.suggestion) return;
    Packet p;
    p.kind=Kind::Suggest;p.id=g.point();p.point.target=target;
    if (send(p)) {
        g.suggestion=target;g.suggest_until=now()+12000;
        log_line("FOLLOW","suggested node %u type=%u",target.node.index,target.node.type);
    }
}
bool suggestion(Target& target) {
    if (!g.live() || g.enter || g.vote.active() || now()>=g.suggest_until) return false;
    target=g.suggestion;
    return true;
}
void map_tick() {
    // Only a *new* native MapScreen tick can acknowledge readiness. A
    // recent frame stamp may still belong to the screen behind a dialog.
    if (g.guest && g.phase==Phase::WaitMap) {
        if (!savefile_stable_map()) return;
        if (auto e=g.book.commit(g.pending,trip().party())) {fail(e);return;}
        Packet p;
        p.kind=Kind::Stored;p.id=g.point();
        phase(Phase::Committing,kDiskMs);
        log_line("RESUME","guest map ready gen=%llu",g.pending.seq);
        send(p);
        return;
    }
    if (g.guest || !playing() || g.vote.active() || !g.inside ||
        now()<g.entered_at+800 || !savefile_stable_map()) return;
    if (!g.map_since) g.map_since=now();
    if (now()-g.map_since>=350) capture({});
}
namespace detail {
void tick_live() {
    // The turn hook only samples. Disk IO runs here, after the game has
    // returned and released its actor/roster guards.
    if (g.pending_opening) {
        if (!g.book.remember_opening(g.point(),g.pending_opening)) {
            fail("Cannot verify the local adventure journal at battle start.");return;
        }
        g.pending_opening=0;
    }
    if (g.phase==Phase::WaitMap) {
        if (now()>=g.heartbeat) {
            Packet p;
            p.kind=Kind::MapBusy;p.id=g.pending.id(g.book.run);
            g.heartbeat=now()+5000;
            send(p);
        }
        return;
    }
    if (g.phase==Phase::Capture) {stage_map();return;}
    const auto a=desk.action;
    desk.action=Action::None;
    if (g.vote.active()) vote_tick(a);
    else if (a==Action::Retry || a==Action::Suspend) propose(a==Action::Retry,false);
}
void checkpoint_packet(const Packet& p) {
    if (p.kind==Kind::Suggest) {
        if (p.id==g.point() && playing() && !g.vote.active()) {
            g.suggestion=p.point.target;g.suggest_until=now()+12000;
            log_line("FOLLOW","peer recommends node %u type=%u",g.suggestion.node.index,g.suggestion.node.type);
        }
        return;
    }
    if (p.kind==Kind::MapBusy && g.phase==Phase::Storing && p.id==g.pending.id(g.book.run)) {
        if (!g.peer_busy) log_line("RESUME","waiting for guest to finish screen gen=%llu",g.pending.seq);
        g.peer_busy=true;
        g.deadline=now()+kDiskMs;
        return;
    }
    if (p.kind==Kind::Failed && p.id==g.point() && !g.book.review.image) {
        failed();
        interrupt("Adventure failed. Both original homes preserved.",false);
        return;
    }
    if (p.kind>=Kind::Propose && p.kind<=Kind::Cancel) {
        if (g.phase==Phase::Live) vote_packet(p);
        return;
    }
    if (p.kind==Kind::Stage && g.phase==Phase::Live && !g.enter &&
        (!g.vote.active() || !g.vote.ticket) && !returning_home() &&
        p.point.seq==g.high+1 && p.id==p.point.id(g.book.run)) {
        g.pending=p.point;
        phase(Phase::Receiving,kDiskMs);
        return;
    }
    if (p.kind==Kind::Stored && g.phase==Phase::Storing && p.id==g.pending.id(g.book.run)) {
        if (auto e=g.book.commit(g.pending,trip().party())) {fail(e);return;}
        Packet done;
        done.kind=Kind::Commit;done.id=p.id;
        if (send(done)) committed();
        return;
    }
    if (p.kind==Kind::Commit && g.phase==Phase::Committing && p.id==g.point()) {
        committed();return;
    }
    if (p.id==g.point() && (p.kind==Kind::Stored || p.kind==Kind::Commit)) return;
    fail("Checkpoint sequence did not match. Resume from the last common map.");
}
bool receive_map(const Bytes& image) {
    const auto& a=g.pending;
    if (auto e=g.book.stage(a,image,trip().party())) return fail(e);
    // Durable staging is not permission to enter. Keep the previous
    // checkpoint active and the guest's native Next/Close controls usable.
    phase(Phase::WaitMap);
    g.heartbeat=0;
    log_line("RESUME","staged gen=%llu, awaiting guest map tick",a.seq);
    return true;
}
void commit_vote() {
    const auto v=g.vote;
    if (!v.preparing || !v.local || !v.remote || v.id!=g.point() || g.image.empty() ||
        g.prepared.stage()!=Stage::Loading) {
        fail("Restart lacks joint confirmation.");return;
    }
    log_line("RESUME","joint %s ticket=%llu gen=%llu",v.retry?"retry":"suspend",v.ticket,g.book.points.back().seq);
    // This function runs only from the frame pump. Drop the old simulation
    // and all queued actions before allowing the native quit button to fire.
    session_gameplay(false);
    g.vote={};g.epoch=v.ticket;g.enter=g.inside=false;g.deferred={};
    if (!v.retry) {
        phase(Phase::Closing);
        arm_exit();
        return;
    }
    install_resume(std::move(g.prepared),g.book.points.back().exhausted);
    g.resuming=true;
    phase(Phase::Loading,120000);
    if (!savefile_resume_map(g.image)) {fail("Cannot stage the pre-battle map.");return;}
    g.image.clear();
    arm_exit();
}
} // namespace detail
} // namespace mgmp::continuity
