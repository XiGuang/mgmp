#pragma once
// Pure, bounded two-party state machine. Only a host can originate calls.
// Steam supplies the authenticated sender separately from the packet bytes.
#include "mgmp_pair_wire.h"
#include "mgmp_room.h"
#include <algorithm>

namespace mgmp::pair {
constexpr uint64_t max_age=90*60*1000,invite_age=5*60*1000;
constexpr uint64_t heartbeat=250,stale=15000;
enum class Type : uint32_t {Hello=1,Welcome,Pulse,Request,Answer};
struct Header {
    uint32_t magic=0x31544c50;
    Type type{};
    Secret ticket{},guest{};
    uint64_t stamp=0,echo=0;
    uint32_t freeze=0,size=0;
    Call call{};
    uint64_t room=0;
    uint32_t expires=0,budget_ms=0;
};
static_assert(sizeof(Header)==112);

struct Slot {
    Call call{};
    uint64_t deadline=0;
    Result result=Result::Invalid;
    std::string response;
    bool forwarded=false,claimed=false;
    bool pending() const {return result==Result::Pending;}
    void start(const Call& q,uint64_t until) {
        call=q;
        deadline=until;
        response.clear();
        result=Result::Pending;
        forwarded=claimed=false;
    }
    void finish(Result r) {result=r;forwarded=false;}
    void complete(const char* p,uint32_t size) {
        response.assign(p,size);
        finish(Result::Completed);
    }
    void report(Reply& out) const {
        out.result=result;
        out.call=call;
        out.deadline=deadline;
        if (result==Result::Completed) {
            out.size=uint32_t(response.size());
            std::memcpy(out.text,response.data(),out.size);
        }
    }
};

class Link {
    Access auth_{};
    uint64_t me_=0,peer_=0,started_=0,last_=0,sent_=0,seen_stamp_=0;
    bool host_=false,ready_=false,frozen_=false,stopped_=false,welcome_=false;
    Slot local_,remote_;
    Transport transport_{};
    bool accepted_=false,offered_=false;
    uint64_t acknowledged_=0;
    // The host must first collect completion receipts on BOTH sides.
    // A guest never acts on an isolated prepare/commit or a delayed pulse.
    bool offer_cycle() const {
        const auto& a=local_.call;
        const auto& b=remote_.call;
        return auth_.expires && host_ && accepted_ && local_.claimed && remote_.claimed &&
            a.kind==rpc::Kind::StationCommit && b.kind==a.kind && b.round==a.round && b.act==a.act;
    }
    steam::room::Code room_{};

    bool while_frozen(rpc::Kind k) const {
        return rpc::read(k) || (auth_.expires && rpc::lifecycle(k));
    }
    void expire(uint64_t now,Slot& slot) {
        if (slot.pending() && now>=slot.deadline) {
            slot.finish(Result::TimedOut);
            freeze();
        }
    }
public:
    bool active() const {return started_ && !stopped_;}
    bool ready() const {return active() && ready_;}
    bool hosting() const {return host_;}
    uint64_t peer() const {return peer_;}
    uint64_t owner() const {return me_;}
    uint64_t expected_peer() const {return auth_.expected_peer;}
    bool resuming() const {
        return active() && !ready_ && !host_ && !frozen_ &&
               auth_.expires && peer_ && peer_==auth_.expected_peer;
    }
    void failed_send(Type type,int rc,int state,int reason,bool retry) {
        transport_={transport_.hello_restarts+uint32_t(retry),uint32_t(type),rc,state,reason};
    }
    uint64_t local_deadline() const {
        return auth_.expires?(std::min)(auth_.expires,local_.deadline):local_.deadline;
    }
    bool frozen() const {return frozen_;}
    const steam::room::Code& room() const {return room_;}
    void freeze() {
        frozen_=true;
        for (auto p:{&local_,&remote_}) if (p->pending() && !while_frozen(p->call.kind) && !p->forwarded)
            p->finish(Result::Frozen);
    }
    void stop() {
        stopped_=true;
        freeze();
        auth_={};
        room_={};
        for (auto p:{&local_,&remote_}) if (p->pending()) p->finish(Result::Stopped);
    }
    bool start(const Access& a,uint64_t self,uint64_t now) {
        if (!now || started_ || stopped_ || !steam::room::individual(self) ||
            !steam::room::individual(a.host) || !a.ticket[0] || !a.ticket[1] ||
            (self==a.host)!=a.hosting() || (!a.hosting() && (!a.guest[0] || !a.guest[1]))) return false;
        if (a.expires && (a.expires<=now || a.expires-now>max_age)) return false;
        if (a.expected_peer && (!a.expires || !steam::room::individual(a.expected_peer) ||
            a.expected_peer==self || (!a.hosting() && a.expected_peer!=a.host))) return false;
        auth_=a;
        host_=a.hosting();
        me_=self;
        peer_=host_?0:a.host;
        started_=now;
        return true;
    }
    void advance(uint64_t now) {
        if (!active()) return;
        if (now<started_ || now-started_>=max_age || (auth_.expires && now>=auth_.expires) || (!ready_ && now-started_>=invite_age) ||
            (ready_ && (now<last_ || now-last_>=stale))) return stop();
        expire(now,local_);
        expire(now,remote_);
    }
    void receive(uint64_t from,const void* data,size_t length,uint64_t now) {
        advance(now);
        if (!active() || !data || length<sizeof(Header) || !steam::room::individual(from) ||
            from==me_ || (peer_ && peer_!=from) || (auth_.expected_peer && from!=auth_.expected_peer)) return;
        Header h;
        std::memcpy(&h,data,sizeof h);
        if (h.magic!=Header{}.magic || h.ticket!=auth_.ticket || !h.guest[0] || !h.guest[1] ||
            (peer_ && h.guest!=auth_.guest) || (h.type!=Type::Request && h.budget_ms) || h.freeze>1 || !h.stamp ||
            h.stamp<seen_stamp_ || h.size>rpc::max_response || length!=sizeof h+h.size ||
            (h.type==Type::Answer)!=(h.size!=0) || h.expires>UINT16_MAX) return;
        if (h.type==Type::Hello) {
            if (!host_ || ready_) return;
            peer_=from;
            auth_.guest=h.guest;
            welcome_=true;
        } else if (!peer_) return;
        else if (h.type==Type::Welcome) {
            if (host_ || ready_ || h.echo<started_ || h.echo>now || now-h.echo>=invite_age) return;
            ready_=true;
            sent_=0;
        } else if (h.type==Type::Pulse) {
            if (!ready_ && (!host_ || !sent_ || h.echo<started_ || h.echo>now)) return;
            ready_=true;
            if (!host_) room_={peer_,h.room,uint16_t(h.expires)};
            if (auth_.expires && accepted_ && h.call.kind==rpc::Kind::StationCommit) {
                if (host_ && offer_cycle() && h.call==remote_.call) acknowledged_=local_.call.id;
                if (!host_ && local_.forwarded && h.call==local_.call) offered_=true;
            }
        } else if (!ready_ || !h.call.valid()) return;
        else if (h.type==Type::Request) {
            // The host echoes our last local monotonic stamp. No wall-clock
            // synchronization or rearming the deadline after a game stall.
            if (host_ || accepted_ || h.call.id<=local_.call.id || local_.pending() || !h.echo ||
                h.echo>now || h.echo<started_ || !h.budget_ms || h.budget_ms>h.call.timeout_ms) return;
            local_.start(h.call,h.echo+h.budget_ms);
            expire(now,local_);
            if (frozen_ && local_.pending() && !while_frozen(h.call.kind)) local_.finish(Result::Frozen);
        } else if (h.type==Type::Answer) {
            if (!host_ || !remote_.pending() || !remote_.forwarded || !(h.call==remote_.call)) return;
            remote_.complete(static_cast<const char*>(data)+sizeof h,h.size);
        } else return;
        if (h.freeze) freeze();
        last_=now;
        seen_stamp_=h.stamp;
    }
    // The game's frame loop owns all sends. Do not resend an action after
    // an ambiguous transport result or treat a successful send as its receipt.
    template<class Send>
    void flush(uint64_t now,const steam::room::Code& room,Send send) {
        advance(now);
        if (!active() || !peer_) return;
        Header h;
        h.ticket=auth_.ticket;
        h.guest=auth_.guest;
        h.stamp=now;
        h.echo=seen_stamp_;
        h.freeze=frozen_;
        const char* data=nullptr;
        if (host_ && welcome_) {
            welcome_=false;
            h.type=Type::Welcome;
        } else if (host_ && ready_ && remote_.pending() && !remote_.forwarded) {
            h.type=Type::Request;
            h.call=remote_.call;
            h.budget_ms=uint32_t(remote_.deadline-now);
            remote_.forwarded=true;
        } else if (!host_ && ready_ && local_.result==Result::Completed && !local_.forwarded) {
            h.type=Type::Answer;
            h.call=local_.call;
            data=local_.response.data();
            h.size=uint32_t(local_.response.size());
            local_.forwarded=true;
        } else {
            // A resumed guest can reach the menu well before the host.
            // Bound the startup traffic separately from live heartbeats.
            const uint64_t interval=resuming()?1000:heartbeat;
            if ((sent_ && now-sent_<interval) || (host_ && !ready_)) return;
            h.type=ready_?Type::Pulse:Type::Hello;
            if (host_ && room.host==me_) {h.room=room.token;h.expires=room.expires;}
            if (h.type==Type::Pulse && offer_cycle()) h.call=remote_.call;
            if (h.type==Type::Pulse && !host_ && offered_) h.call=local_.call;
        }
        if (!send(peer_,h,data)) return stop();
        if (h.type==Type::Pulse && !host_ && offered_) acknowledged_=local_.call.id;
        sent_=now;
    }
    void handle(const Envelope& e,Reply& out,uint64_t now,bool station) {
        advance(now);
        out.frozen=frozen_;
        if (station && e.action==Action::Poll && transport_.frame) {
            out.size=sizeof(transport_);
            std::memcpy(out.text,&transport_,out.size);
        }
        if (!active()) {out.result=Result::Stopped;return;}
        if (e.action==Action::Status) {
            out.result=ready_?Result::Available:Result::Waiting;
            return;
        }
        if (e.action==Action::Complete || e.action==Action::Poll) {
            if (!station) return;
            if (ready_ && auth_.expires && e.action==Action::Poll) {
                out.peer=peer_;
                out.cycle_ack=acknowledged_;
            }
            if (e.action==Action::Complete) {
                // The worker may return after the game clock expired this
                // action. Retain the timeout and drain only its late receipt.
                if (frozen_ && e.call.valid() && (e.call.id<local_.call.id ||
                    (local_.result==Result::TimedOut && e.call==local_.call))) {
                    out.result=Result::Available;
                    return;
                }
                if (!local_.pending() || !local_.forwarded || !(e.call==local_.call) ||
                    !e.size || e.size>rpc::max_response) return;
                if (e.accept_cycle) {
                    if (!auth_.expires || e.call.kind!=rpc::Kind::StationCommit || !e.freeze) return;
                    accepted_=true;
                }
                local_.complete(e.text,e.size);
            }
            if (e.freeze) freeze();
            out.frozen=frozen_;
            out.result=ready_?Result::Available:Result::Waiting;
            if (e.action==Action::Poll && ready_ && local_.pending()) {
                local_.forwarded=true;
                local_.report(out);
                out.deadline=local_deadline();
            }
            return;
        }
        if (!host_ || (e.action!=Action::Local && e.action!=Action::Remote) || !e.call.valid()) return;
        if (!ready_) {out.result=Result::Offline;return;}
        auto& slot=e.action==Action::Local?local_:remote_;
        if (e.call==slot.call) {
            if (slot.result==Result::Completed) slot.claimed=true;
            return slot.report(out);
        }
        if (accepted_) {
            out.result=Result::Frozen;
            return;
        }
        if (e.call.id<=slot.call.id) {out.result=Result::Conflict;return;}
        if (slot.pending()) {out.result=Result::Busy;return;}
        if (frozen_ && !while_frozen(e.call.kind)) {out.result=Result::Frozen;return;}
        if (e.issued<started_ || e.issued>now || now-e.issued>=e.call.timeout_ms) {
            out.result=Result::TimedOut;
            return;
        }
        slot.start(e.call,e.issued+e.call.timeout_ms);
        slot.report(out);
    }
    bool matches_map(uint64_t node,uint64_t at,uint32_t type) const {
        const auto& q=local_.call;
        return hosting() && q.kind==rpc::Kind::MapSelect && q.cat==node && q.round==at && q.act==type;
    }
    bool matches_level(uint64_t index,uint64_t sequence,uint32_t request,uint32_t frame) const {
        const auto& q=local_.call;
        return q.kind==rpc::Kind::LevelSelect && q.cat==index && q.round==sequence &&
               q.act==request && q.level==frame;
    }
    bool matches_battle(rpc::Kind kind,uint64_t actor,uint64_t turn,uint32_t request,uint32_t applied) const {
        const auto& q=local_.call;
        return (kind==rpc::Kind::EndTurn || kind==rpc::Kind::SelectSkill ||
                kind==rpc::Kind::ConfirmTarget) && q.kind==kind &&
               q.cat==actor && q.round==turn && q.act==request && q.level==applied;
    }
    bool allows(uint64_t id,rpc::Kind kind,uint64_t now) const {
        return ready() && !frozen_ && !rpc::lifecycle(kind) && (!auth_.expires || now<auth_.expires) &&
            local_.pending() && local_.forwarded &&
            local_.call.id==id && local_.call.kind==kind && now<local_.deadline;
    }
};
} // namespace mgmp::pair
