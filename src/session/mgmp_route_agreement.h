#pragma once
// Protocol-independent model for the P57 route choice before private prep.
// The one-shot start releases the original class chooser. Never retain or
// replay the game's final StartAdventure callback.
// Each instance is local. The transport must authenticate the other seat,
// deliver in order, and abort on disconnect, timeout or failed dispatch.
#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace mgmp::expedition::route {
struct Choice {
    std::string chapter;
    int difficulty=-1;
    bool operator==(const Choice& r) const {return chapter==r.chapter && difficulty==r.difficulty;}
};
struct Options {
    bool can_wait=false;
    std::vector<Choice> available;
    bool allows(const Choice& c) const {
        return can_wait && !c.chapter.empty() && c.difficulty>=0 &&
            std::find(available.begin(),available.end(),c)!=available.end();
    }
};
using Revisions=std::array<uint64_t,2>; // host, guest. Includes edits and withdrawals.
struct Proposal {
    uint64_t run=0,roster=0,round=0;
    Revisions revision{};
    Choice choice;
    bool operator==(const Proposal& p) const {
        return run==p.run && roster==p.roster && round==p.round &&
               revision==p.revision && choice==p.choice;
    }
};
enum class Phase { Advisory, Editing, Proposed, Accepted, Locking, Locked, Committed, Started, Stopped };
enum class Step { Accept, Lock, Acknowledge, Commit };

class Agreement {
    const bool guest_;
    const uint64_t run_,roster_;
    const Options local_,peer_;
    Revisions revisions_;
    Phase phase_=Phase::Advisory;
    Proposal proposal_{};
    bool current(const Proposal& p) const {
        return p.run==run_ && p.roster==roster_ && p.revision==revisions_ && p.round && allows(p.choice);
    }
public:
    Agreement(bool guest,uint64_t run,uint64_t roster,Revisions revisions,
              Options local,Options peer)
        : guest_(guest),run_(run),roster_(roster),local_(std::move(local)),
          peer_(std::move(peer)),revisions_(revisions) {
        if (!run || !roster || !revisions[0] || !revisions[1]) phase_=Phase::Stopped;
        else if (local_.can_wait && peer_.can_wait) phase_=Phase::Editing;
    }
    Phase phase() const {return phase_;}
    const Revisions& revisions() const {return revisions_;}
    bool allows(const Choice& c) const {return local_.allows(c) && peer_.allows(c);}
    const Proposal& proposal() const {return proposal_;}
    void stop() {phase_=Phase::Stopped;}

    // A new version cancels any open vote. A withdrawal can cross the
    // host's Lock in transit. Once the guest has frozen its side, changes
    // cannot silently reopen a committed round.
    bool revise(bool remote,uint64_t version) {
        auto& prev=revisions_[remote!=guest_];
        if (version<=prev || phase_==Phase::Stopped || phase_==Phase::Advisory) return false;
        if (phase_==Phase::Locked || phase_==Phase::Committed || phase_==Phase::Started ||
            (phase_==Phase::Locking && !remote)) {
            stop();
            return false;
        }
        prev=version;
        phase_=Phase::Editing;
        return true;
    }
    bool propose(const Choice& choice) {
        if (guest_ || (phase_!=Phase::Editing && phase_!=Phase::Proposed) ||
            !allows(choice) || proposal_.round==UINT64_MAX) return false;
        proposal_={run_,roster_,proposal_.round+1,revisions_,choice};
        phase_=Phase::Proposed;
        return true;
    }
    bool receive_proposal(const Proposal& p) {
        if (!guest_ || (phase_!=Phase::Editing && phase_!=Phase::Proposed && phase_!=Phase::Accepted) ||
            !current(p) || p.round<=proposal_.round) return false;
        proposal_=p;
        phase_=Phase::Proposed;
        return true;
    }
    // A different click is advisory only. Suggestions cannot become a
    // confirmation even if the host subsequently proposes that same route.
    bool accept(const Choice& choice) {
        if (!guest_ || phase_!=Phase::Proposed || !(choice==proposal_.choice)) return false;
        phase_=Phase::Accepted;
        return true;
    }
    // On a successful Accept, Lock or Acknowledge the caller sends the
    // next step with this exact proposal. Do not act inside a receive hook.
    bool receive(Step step,const Proposal& p) {
        if (!current(p) || !(proposal_==p)) return false;
        if (!guest_ && step==Step::Accept && phase_==Phase::Proposed) phase_=Phase::Locking;
        else if (guest_ && step==Step::Lock && phase_==Phase::Accepted) phase_=Phase::Locked;
        else if (!guest_ && step==Step::Acknowledge && phase_==Phase::Locking) phase_=Phase::Committed;
        else if (guest_ && step==Step::Commit && phase_==Phase::Locked) phase_=Phase::Committed;
        else return false;
        return true;
    }
    // Main thread only, after successful dispatch. Recheck the native
    // scene and vote revisions before opening independent prep.
    bool take_start(bool scene_alive,const Choice& live,Revisions versions) {
        if (phase_!=Phase::Committed) return false;
        if (!scene_alive || !(live==proposal_.choice) || versions!=revisions_) {
            stop();
            return false;
        }
        phase_=Phase::Started;
        return true;
    }
    bool matches_launch(const Choice& actual) const {
        return phase_==Phase::Started && actual==proposal_.choice;
    }
};
} // namespace mgmp::expedition::route
