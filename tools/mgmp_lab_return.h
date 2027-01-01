#pragma once
// Bounded evidence for the most recent committed combat node. All material
// stays in the station. The paired diagnostic response contains only counts,
// checkpoint coordinates and a label keyed to this invitation.
#include "mgmp_lab_digest.h"
#include <charconv>
#include <string_view>
#include <vector>

namespace lab_trace {
class BattleWindow {
    using View=std::string_view;
    struct Reader {
        View s;
        bool take(View text) {
            if (s.substr(0,text.size())!=text) return false;
            s.remove_prefix(text.size());
            return true;
        }
        bool space() {
            if (!take(" ")) return false;
            while (take(" ")) {}
            return true;
        }
        template<class T> bool number(T& value) {
            if (s.empty()) return false;
            auto end=std::from_chars(s.data(),s.data()+s.size(),value);
            if (end.ec!=std::errc{}) return false;
            s.remove_prefix(end.ptr-s.data());
            return true;
        }
        bool word(uint64_t& value) {
            if (s.size()<16 || s.substr(0,16).find_first_not_of("0123456789abcdef")!=s.npos)
                return false;
            auto end=std::from_chars(s.data(),s.data()+16,value,16);
            s.remove_prefix(16);
            return end.ec==std::errc{} && value!=0;
        }
        bool coords(int32_t& x,int32_t& y) {
            return take("(") && number(x) && take(",") && number(y) && take(")");
        }
    };
    std::vector<uint64_t> material_;
    std::vector<uint8_t> agreements_;
    size_t before_return_=0;
    uint64_t gen_=0,point_=0,battle_=0,high_=0;
    uint32_t node_=0,type_=0,sent_=0,received_=0,matched_=0,applies_=0;
    bool armed_=false,host_=false,entered_=false,returned_=false,split_=false,barrier_=false;
    bool pending_=false,end_=false;
#ifdef MGMP_LOCAL_HOME_PROBE
    bool await_opening_=false;
#endif
    int32_t x_=0,y_=0;
    std::string battle_id_;
    const char* issue_=nullptr;
    void reject(const char* reason) { if (!issue_) issue_=reason; }
    void add(std::initializer_list<uint64_t> values) {
        // Bound memory even when a trace is corrupt or contains a runaway loop.
        if (material_.size()+values.size()>524288) return reject("evidence_limit");
        material_.insert(material_.end(),values);
    }
    void checkpoint(Reader r) {
        uint64_t gen=0,id=0;
        uint32_t target=0;
        if (!r.number(gen) || !gen || !r.take(" id=") || !r.word(id) ||
            !r.take(" target=") || !r.number(target) || target>1 || !r.s.empty() || gen<=high_)
            return reject("invalid_checkpoint");
        high_=gen;
        if (target==1) {
            const bool host=host_,armed=armed_;
            *this=BattleWindow{};
            armed_=armed;
            host_=host;
            high_=gen_=gen;
            point_=id;
            add({1,gen,id});
        } else if (gen_ && !returned_) {
            if (!entered_ || !battle_ || gen!=gen_+1 || id==point_ || pending_)
                return reject("unbound_return");
            returned_=true;
            before_return_=material_.size();
            add({2,gen,id});
        }
    }
    void entry(Reader r) {
        uint64_t gen=0,rng=0,attempt=0;
        if (entered_ || !r.number(gen) || gen_!=gen || !r.take(" type=") || !r.number(type_) ||
            !r.take(" node=") || !r.number(node_) || node_>=512 || type_<5 || type_>8 ||
            !r.take(" rng=") || !r.word(rng) || !r.take(" attempt=") ||
            !r.number(attempt) || !r.s.empty()) return reject("invalid_entry");
#ifdef MGMP_LOCAL_HOME_PROBE
        if (await_opening_ && attempt) return reject("unexpected_retry");
#endif
        entered_=true;
        add({3,type_,node_,rng,attempt});
    }
    void turn(Reader r) {
        uint32_t n=0;
        if (!r.number(n)) return reject("invalid_turn");
        if (r.take(" AGREES with peer ")) {
            uint32_t peer=0;
            if (!r.number(peer) || peer!=uint32_t(host_) || !r.take(" (rng+queue+state)") ||
                !r.s.empty() || n>=agreements_.size() || agreements_[n])
                return reject("invalid_agreement");
            agreements_[n]=1;
            ++matched_;
            return;
        }
        if (!r.take(" hash ")) {
            if (r.s.substr(0,5)==" hash" || r.s.substr(0,7)==" AGREES") reject("invalid_turn");
            return;
        }
        if (returned_ || !entered_ || n!=agreements_.size() || pending_ || n>=16384)
            return reject("nonconsecutive_turn");
        uint64_t rng=0,state=0,id=0;
        uint32_t queue=0,live=0,total=0,appeared=0,departed=0;
        if (!r.take("rng=") || !r.word(rng) || !r.take(" state=") || !r.word(state) ||
            !r.take(" queue=") || !r.number(queue) || !r.take(" chars=") || !r.number(live) ||
            !r.take("/") || !r.number(total) || !total || total>254 || !r.space())
            return reject("unmeasured_turn");
        if (r.take("ROSTER ") && (!r.take("+") || !r.number(appeared) || !r.take("/-") ||
                                 !r.number(departed) || !r.space())) return reject("invalid_roster");
        if (!r.take("battle=")) return reject("missing_battle");
        auto label=r.s.substr(0,16);
        if (!r.word(id) || (battle_ && battle_!=id) || r.s!=" membership_read=1")
            return reject("unverified_boundary");
        battle_=id;
        battle_id_=std::string(label);
        agreements_.push_back(0);
        add({4,n,id,rng,state,queue,live,total,appeared,departed});
    }
    void decision(Reader r,bool local) {
        uint32_t actor=0,slot=0,index=0;
        if (!battle_ || returned_ || pending_ || !r.number(actor)) return reject("invalid_decision");
        end_=r.take(" endturn ");
        if ((!end_ && !r.take(" ability ")) || !r.take("slot=") || !r.number(slot) ||
            !r.take(":") || !r.number(index) || slot>4 || end_!=(slot==0) ||
            index>=64 || (slot!=4 && index) || !r.take(" target=") || !r.coords(x_,y_) ||
            !r.take(" gon=")) return reject("invalid_decision");
        pending_=true;
        if (local) ++sent_; else ++received_;
        // Normalize sender across opposite directions. Omit arbitrary GON text.
        add({5,uint64_t(local==host_),actor,slot,index,uint32_t(x_),uint32_t(y_)});
    }
    void application(Reader r) {
        if (!battle_ || returned_) return;
        bool end=r.take("type=3(endturn) abil=");
        if (!end && !r.take("type=2(ability) abil=")) {
            if (r.take("type=2(") || r.take("type=3(") || r.take("ta=<")) reject("unknown_application");
            return;
        }
        int32_t x=0,y=0,dx=0,dy=0;
        uint64_t rng=0;
        auto pos=r.s.find(" target=");
        if (pos==r.s.npos) return reject("invalid_application");
        r.s.remove_prefix(pos);
        if (!r.take(" target=") || !r.coords(x,y) || !r.take(" dir=") || !r.coords(dx,dy) ||
            !r.take(" actor=")) return reject("invalid_application");
        pos=r.s.rfind(" rng=");
        if (pos==r.s.npos) return reject("invalid_application");
        r.s.remove_prefix(pos);
        if (!r.take(" rng=") || !r.word(rng) || !r.s.empty()) return reject("invalid_application");
        ++applies_;
        if (pending_ && end==end_ && (end || (x==x_ && y==y_))) pending_=false;
        // Manual end-turn facing has local presentation semantics only.
        add({6,uint64_t(end),uint32_t(x),uint32_t(y),end?0u:uint32_t(dx),end?0u:uint32_t(dy),rng});
    }
public:
    void record(View tag,View body) {
        Reader r{body};
        if (tag=="LOCKSTEP" && r.take("armed (")) {
            *this=BattleWindow{};
            host_=r.take("host)");
            armed_=host_ || r.take("client)");
            if (r.s.find("DISABLED")!=r.s.npos) armed_=false;
            return;
        }
        if (!armed_) return;
        if (tag=="RESUME" && r.take("checkpoint confirmed gen=")) return checkpoint(r);
#ifdef MGMP_LOCAL_HOME_PROBE
        // An interrupted node reuses the committed entry instead of writing
        // another target=1. Bind its independently verified opening before turn 0.
        if (tag=="RESUME" && r.take("both maps ready gen=")) {
            uint64_t gen=0;
            if (!r.number(gen) || r.s!=" attempt=0 auto_entry=1") return;
            if (!gen || high_) return reject("invalid_restart");
            high_=gen_=gen;
            await_opening_=true;
            return;
        }
        if (gen_ && !issue_ && tag=="RESUME" && r.take("opening verified gen=")) {
            uint64_t gen=0,opening=0;
            if (!await_opening_ || !entered_ || battle_ || !r.number(gen) || gen!=gen_ ||
                !r.take(" hash=") || !r.word(opening) || !r.s.empty()) return reject("invalid_opening");
            await_opening_=false;
            add({7,gen,opening});
            return;
        }
        if (await_opening_ && (tag=="APPLY" || (tag=="LOCKSTEP" && body.substr(0,5)=="turn ")))
            return reject("missing_opening");
#endif
        if (!gen_ || issue_) return;
        if (tag=="RESUME") {
            if (r.take("entry verified gen=")) entry(r);
            else if (r.take("joint retry ") || r.take("suspended stage=") || r.take("!!"))
                reject("interrupted");
        } else if (tag=="APPLY") application(r);
        else if (tag=="LOCKSTEP") {
            if (r.take("turn ")) turn(r);
            else if (r.take("-> cat ")) decision(r,true);
            else if (r.take("<- cat ")) decision(r,false);
            else if (r.take("join barrier OPEN")) barrier_=true;
            else if (r.take("control split agreed across 2 player(s)")) split_=true;
            else if (r.take("!!") || r.take("re-armed INSIDE") || r.take("<= catch-up:"))
                reject("lockstep_warning");
            else if (r.take("done:")) {
                uint32_t sent=0,applied=0,pending=0,desyncs=0;
                if (!returned_) reject("unfinished_battle");
                else if (!r.space() || !r.number(sent) || !r.take(" sent, ") || !r.number(applied) ||
                         !r.take(" applied, ") || !r.number(pending) || !r.take(" still pending, ") ||
                         !r.number(desyncs) || r.s!=" desync(s)" || pending || desyncs ||
                         sent<sent_ || applied<sent_+received_) reject("unconfirmed_summary");
            }
        }
    }
    // The paired upgrade gate needs the action trace BEFORE a return
    // checkpoint can exist. Never repurpose complete() for this earlier point.
    size_t action_words() const {
        if (!gen_ || !entered_ || !battle_ || !split_ || !barrier_ || issue_ ||
            pending_ || !matched_ || matched_!=agreements_.size()) return 0;
        return returned_?before_return_:material_.size();
    }
    bool complete() const {return returned_ && action_words()!=0;}
    lab_digest::Json json() const {
        if (!gen_) return nullptr;
        return {{"generation",gen_},{"node",node_},{"type",type_},{"host",host_},
                {"entered",entered_},{"returned",returned_},{"control_checked",split_},
                {"barrier_open",barrier_},{"turns",agreements_.size()},{"agreed",matched_},
                {"sent",sent_},{"received",received_},{"native_applies",applies_},{"pending",pending_},
                {"battle_id",battle_id_},{"complete",complete()},
                {"issue",issue_?lab_digest::Json(issue_):lab_digest::Json(nullptr)}};
    }
    const std::vector<uint64_t>& material() const { return material_; }
};
} // namespace lab_trace
