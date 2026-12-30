#pragma once
#include "mgmp_proto.h"
#include "mgmp_box.h"

namespace mgmp::expedition {

// One Trip per run. The network never calls apply(). A prepared
// result is only a private memory image until both peers have verified the
// final checkpoint, approved the same division and locally chosen to save.
enum class Stage {
    Off, Picking, Locked, Staging, House, Adventure, Prepared, Confirming, Review, Applied, Aborted, Local, Prep, Loading
};
using Op = ExpeditionOp;

class Trip {
public:
    void begin(bool guest, uint64_t run);
    void abort();
    Stage stage() const { return stage_; }
    bool guest() const { return guest_; }
    uint64_t id() const { return run_; }
    uint64_t review_hash() const { return final_hash_; }
    const Home& home() const { return home_; }
    const Pair& selected() const { return mine_; }
    const Party& party() const { return party_; }
    const Result& result() const { return result_; }
    const Path& path() const { return path_; }
    const Path& backup() const { return backup_; }
    int slot() const { return slot_; }
    bool remote_locked() const { return !visitors_[0].record.empty(); }
    bool offer_acknowledged() const { return offer_acknowledged_; }
    bool remote_applied() const { return remote_applied_; }
    bool approved() const { return approved_; }
    bool remote_approved() const { return remote_approved_; }
    size_t picked() const { return picked_; }
    bool drafting() const { return stage_ == Stage::Review && picked_ < result_.choices.size(); }
    bool my_turn() const { return drafting() && guest_ == (picked_%2 == 0); }
    bool can_apply() const { return stage_ == Stage::Review && approved_ && remote_approved_; }
    bool can_assemble() const { return !guest_ && stage_ == Stage::Locked && remote_locked(); }
    bool in_sandbox() const;
    bool owner(uint64_t uid, uint8_t& peer) const;

    const char* select_slot(const Path& slot, int index);
    const char* enter_home(const Path& path,int slot,const Bytes* verified=nullptr);
    const char* save_lab_home(const Bytes& snapshot,uint64_t backup_id);
    const char* depart(const Pair& selected,const Bytes& snapshot);
    const char* joint(const Loadouts& kits,const ExpeditionMsg& marker,const Bytes& image);
    bool loaded(uint64_t hash);
    const Bytes& baseline() const { return original_; }
    uint64_t launch_hash() const { return launch_hash_; }
    bool toggle(size_t index);
    const char* lock();
    bool offer(ExpeditionMsg& m, Bytes& buffer) const;
    const char* accept_offer(const ExpeditionMsg& m);
    const char* create_party(ExpeditionMsg& m, Bytes& sandbox);
    const char* checkpoint(const ExpeditionMsg& marker, const Bytes& image);
    // Party -> Staged (guest) -> Enter (host) guards the first native load.
    // Prepared -> Confirm -> Receipt -> ReviewOpen. The guest cannot pick
    // until it knows that the host actually received its last receipt.
    // Applied in either direction is informative only, never a write request.
    bool receipt(ExpeditionMsg& out) const;
    bool acknowledge(const ExpeditionMsg& m);
    // Every pick refers to an index in the original, immutable reward list.
    // The next message must match the checkpoint and all preceding picks.
    const char* pick(uint32_t index, ExpeditionMsg& out);
    bool approve(ExpeditionMsg& out);
    const char* accept_decision(const ExpeditionMsg& m);
    const char* apply();
    // Rebuild approval state from the verified local journal. This has no
    // write path, even for the crash window after the native atomic rename.
    const char* replay_review(const struct Review& review,const Bytes& image);
    bool recognize_applied();

private:
    Stage stage_ = Stage::Off;
    bool guest_ = false, remote_applied_ = false;
    bool offer_acknowledged_ = false;
    uint64_t offer_hash_ = 0;
    const char* assign(uint32_t index, bool guest);
    bool approved_ = false, remote_approved_ = false;
    size_t picked_ = 0;
    uint64_t run_ = 0, party_hash_ = 0, launch_hash_ = 0, final_hash_ = 0;
    int slot_ = -1;
    Path path_, backup_;
    Bytes original_;
    Home home_;
    Pair mine_{}, visitors_{};
    int64_t guest_day_ = 0;
    Party party_;
    Result result_;
};

} // namespace mgmp::expedition
