#pragma once
#include "mgmp_expedition_store.h"

namespace mgmp::expedition {

// Compare the selection shown to the two players, independent of the
// compression used in their last home save. Only for native, pre-prep cats.
bool same_box_cat(const Cat& before,const Cat& after);

// One writer per half. The wire has no owner field and no "take cat" opcode.
// A Ready refers to both revisions, including empty -> refill with the same IDs.
class Box {
public:
    struct Side {
        Pair cats{};
        std::array<Details,2> info{};
        uint64_t revision = 0;
        uint32_t day = 0;
        bool ready = false;
    };
    void begin(bool guest, uint64_t run);
    const Side& local() const { return sides_[guest_]; }
    const Side& remote() const { return sides_[!guest_]; }
    const Loadouts& kits() const { return kits_; }
    bool packed(bool remote) const { return !kits_[guest_!=remote].route.empty(); }
    bool together() const { return local().ready && remote().ready; }
    uint64_t fingerprint() const;
    bool change(const Pair& cats, uint32_t day, ExpeditionMsg& m, Bytes& storage);
    bool ready(ExpeditionMsg& m);
    bool prepare(const Loadout& kit, ExpeditionMsg& m, Bytes& storage);
    bool preview(const HousePrepMsg& state,ExpeditionMsg& m,Bytes& storage,const Pair& visuals={});
    const Cat& display_cat(bool remote,int i) const {
        const int side=guest_!=remote;
        if (packed(remote)) return kits_[side].cats[i];
        if (visuals_[side][i].key) return visuals_[side][i];
        return sides_[side].cats[i];
    }
    const HousePrepMsg& equipment(bool remote) const { return previews_[guest_!=remote]; }
    bool has_visual(bool remote,int i) const {
        return i>=0 && i<2 && !packed(remote) && visuals_[guest_!=remote][i].key!=0;
    }
    // The paper displays both sides. The detached native models are remote
    // only and must not be rebuilt on every local preview sample.
    uint64_t sheet_revision() const { return sheet_revision_; }
    uint64_t display_revision() const { return display_revision_; }
    bool receive(const ExpeditionMsg& m);
private:
    bool guest_ = false;
    uint64_t run_ = 0;
    Side sides_[2]{};
    Loadouts kits_{};
    HousePrepMsg previews_[2]{};
    Pair visuals_[2]{};
    uint64_t display_revision_=0;
    uint64_t sheet_revision_=0, last_preview_[2]{};
    bool update(const ExpeditionMsg& m, bool remote);
};
} // namespace mgmp::expedition
