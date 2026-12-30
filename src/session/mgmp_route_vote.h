#pragma once
// The common choice precedes private class/gear edits. It commits to a
// chapter, not to a loadout. Both private loadouts are still validated
// independently before the four-cat map can be created.
#include "mgmp_expedition.h"
#include "mgmp_route_agreement.h"
#include <memory>
#include <string_view>

namespace mgmp::expedition::route {
inline const char* chapter(uint8_t act) {
    static constexpr const char* names[]={"","alley.gon","desert.gon","lab.gon"};
    return act<=3?names[act]:"";
}

class Vote {
    uint64_t run_=0,roster_=0;
    bool guest_=false;
    uint8_t mine_=0,other_=0;
    std::unique_ptr<Agreement> agreement_;
    uint8_t suggestion_=0,suggested_level_=0;
    bool only_alley() const {return mine_==1 && other_==1;}
    Options options(uint8_t mask) const {
        Options available{true,{}};
        // A direct chapter-one start has no difficulty chooser. Otherwise
        // difficulty is a preference for both players to follow manually.
        const int count=mine_==1 || other_==1?1:4;
        for (uint8_t i=1;i<=3;++i) if (mask&(1u<<(i-1)))
            for (int d=0;d<count;++d) available.available.push_back({chapter(i),d});
        return available;
    }
    RouteFrame frame(RouteOp op,uint8_t act,uint8_t difficulty) const {
        const auto& rev=agreement_->revisions();
        return {op,roster_,agreement_->proposal().round,{rev[0],rev[1]},0,act,difficulty};
    }
public:
    bool begun() const {return run_!=0;}
    bool agreed() const {
        return agreement_ && (agreement_->phase()==Phase::Committed || agreement_->phase()==Phase::Started);
    }
    RouteFrame begin(bool guest,uint64_t run,uint64_t roster,uint8_t mask) {
        *this={};
        guest_=guest; run_=run; roster_=roster; mine_=mask;
        RouteFrame f{RouteOp::Options,roster};
        f.mask=mine_;
        return f;
    }
    RouteView view() const {
        RouteView v{};
        if (!begun()) return v;
        v.run=run_; v.guest=guest_; v.local_mask=mine_; v.peer_mask=other_;
        if (!agreement_) {v.phase=RoutePhase::Waiting;return v;}
        const auto& p=agreement_->proposal();
        v.round=p.round;
        v.suggestion=suggestion_; v.suggested_difficulty=suggested_level_;
        switch (agreement_->phase()) {
            case Phase::Editing: v.phase=RoutePhase::Editing;return v;
            case Phase::Proposed: v.phase=RoutePhase::Proposed;break;
            case Phase::Accepted: v.phase=RoutePhase::Accepted;break;
            case Phase::Locking: case Phase::Locked: v.phase=RoutePhase::Locking;break;
            case Phase::Committed: case Phase::Started: v.phase=RoutePhase::Agreed;break;
            default: return {};
        }
        for (uint8_t a=1;a<=3;++a) if (p.choice.chapter==chapter(a)) v.act=a;
        v.difficulty=uint8_t(p.choice.difficulty);
        return v;
    }
    // Each action produces at most one outbound frame. The caller must
    // abort on send failure, including failure of the final Commit.
    bool select(uint8_t act,uint8_t difficulty,RouteFrame& out) {
        const Choice choice{chapter(act),difficulty};
        if (!agreement_ || !agreement_->allows(choice)) return false;
        auto& a=*agreement_;
        if (a.phase()!=Phase::Editing && a.phase()!=Phase::Proposed) return false;
        if (!guest_) {
            if (!a.propose(choice)) return false;
            suggestion_=suggested_level_=0;
            out=frame(RouteOp::Propose,act,difficulty);
        } else if (a.accept(choice)) {
            suggestion_=suggested_level_=0;
            out=frame(RouteOp::Accept,act,difficulty);
        } else {
            suggestion_=act; suggested_level_=difficulty;
            out=frame(RouteOp::Suggest,act,difficulty);
        }
        return true;
    }
    bool withdraw(RouteFrame& out) {
        if (!agreement_ || only_alley()) return false;
        auto& a=*agreement_;
        if (a.phase()!=Phase::Proposed && a.phase()!=Phase::Accepted &&
            !(a.phase()==Phase::Editing && suggestion_)) return false;
        const auto next=a.revisions()[guest_]+1;
        if (!next || !a.revise(false,next)) return false;
        suggestion_=suggested_level_=0;
        out={RouteOp::Revise,roster_};
        out.revision[guest_]=next;
        return true;
    }
    bool receive(const RouteFrame& f,RouteFrame& reply) {
        reply={};
        if (!begun() || !route_valid(f,guest_) || f.roster!=roster_) return false;
        if (f.op==RouteOp::Options) {
            if (other_) return other_==f.mask;
            other_=f.mask;
            agreement_=std::make_unique<Agreement>(guest_,run_,roster_,Revisions{1,1},
                                                   options(mine_),options(other_));
            // No extra click for two saves with only the direct entry.
            return guest_ || !only_alley() || select(1,0,reply);
        }
        if (!agreement_) return false;
        auto& a=*agreement_;
        const auto& rev=a.revisions();
        if (f.op==RouteOp::Revise) {
            const auto next=f.revision[!guest_],prev=rev[!guest_];
            if (next<=prev) return true;
            if (next!=prev+1 || only_alley() || !a.revise(true,next)) return false;
            suggestion_=suggested_level_=0;
            return true;
        }
        const Proposal p{run_,roster_,f.round,{f.revision[0],f.revision[1]},
                         {chapter(f.act),f.difficulty}};
        if (p.revision[0]<rev[0] || p.revision[1]<rev[1]) return true;
        // A withdrawal can cross a replacement proposal. The guest then
        // knows the new revision but hasn't seen the host's discarded round.
        if (p.round<a.proposal().round &&
            !(f.op==RouteOp::Suggest && a.phase()==Phase::Editing)) return true;
        if (p.revision!=rev || !a.allows(p.choice)) return false;
        if (f.op==RouteOp::Propose) {
            if (p.round==a.proposal().round) return p==a.proposal();
            if (!a.receive_proposal(p)) return false;
            suggestion_=suggested_level_=0;
            return !only_alley() || select(f.act,f.difficulty,reply);
        }
        if (p.round>a.proposal().round) return false;
        if (f.op==RouteOp::Suggest) {
            if (only_alley()) return false;
            if (a.phase()==Phase::Editing || a.phase()==Phase::Proposed) {
                suggestion_=f.act; suggested_level_=f.difficulty;
            }
            return true;
        }
        if (!(p==a.proposal())) return false;
        // The transport is ordered and reliable. Duplicates for an already
        // processed step must never advance a second time or start a new vote.
        if (agreed()) return true;
        switch (f.op) {
        case RouteOp::Accept:
            if (a.phase()==Phase::Locking) return true;
            if (!a.receive(Step::Accept,p)) return false;
            reply=frame(RouteOp::Lock,f.act,f.difficulty);
            break;
        case RouteOp::Lock:
            if (a.phase()==Phase::Locked) return true;
            if (!a.receive(Step::Lock,p)) return false;
            reply=frame(RouteOp::Ack,f.act,f.difficulty);
            break;
        case RouteOp::Ack:
            if (!a.receive(Step::Acknowledge,p)) return false;
            reply=frame(RouteOp::Commit,f.act,f.difficulty);
            break;
        case RouteOp::Commit:
            return a.receive(Step::Commit,p);
        default: return false;
        }
        return true;
    }
    bool take_prep(bool home,uint64_t roster) {
        return agreement_ && agreement_->take_start(home && roster_==roster,
            agreement_->proposal().choice,agreement_->revisions());
    }
    bool matches(std::string_view actual) const {
        // The native map parser verifies the filename but has no verified
        // difficulty field. Do not treat a UI preference as live evidence.
        // A peer can finish packing while this side is still opening prep.
        // Recognize only the same paths as the route label. The merge still
        // requires the raw filenames from both saves to be identical.
        if (!agreed()) return false;
        constexpr std::string_view prefix="data/maps/";
        if (actual.substr(0,prefix.size())==prefix) actual.remove_prefix(prefix.size());
        const std::string_view expected=agreement_->proposal().choice.chapter;
        return actual==expected || actual==expected.substr(0,expected.size()-4);
    }
};
} // namespace mgmp::expedition::route
