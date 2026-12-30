#pragma once
// Volatile, per-process lifecycle for an explicitly opted-in station.
// A new game starts only from the supervisor after an acknowledged commit,
// clean shutdown, campaign check and a fresh signed deployment.
#include "mgmp_pair_wire.h"
#include "mgmp_room.h"
#include <string>

namespace lab_rpc {
struct Cycle {
    static constexpr uint64_t max_age=90ull*60*1000;
    uint64_t started=0,peer=0;
    uint32_t generation=0,serial=0;
    bool previous_clean=false;
    uint64_t prepared=0,committed=0,released=0,commit_id=0;
    uint32_t target=0;
    std::string kit_commit;
    mgmp::pair::Transport transport{};

    bool active(uint64_t now) const {
        return started && started<=now && now-started<max_age && generation && serial;
    }
    bool bind(uint64_t user) {
        if (!mgmp::steam::room::individual(user) || (peer && peer!=user)) return false;
        peer=user;
        return true;
    }
    // Preparation is a one-way fence. A lost receipt never resumes gameplay.
    const char* accept(const mgmp::rpc::Call& call,uint64_t now) {
        using namespace mgmp::rpc;
        if (!active(now) || !peer) return "cycle_unavailable";
        if (!call.valid() || !lifecycle(call.kind) || call.round!=generation ||
            (call.act && call.act<serial)) return "cycle_mismatch";
        if (committed) return "cycle_committed";
        if (call.kind==Kind::StationPrepare) {
            if (prepared) return "cycle_already_prepared";
            prepared=now;
            target=call.act;
        } else {
            if (!prepared || target!=call.act || now<prepared || now-prepared>=30000)
                return "cycle_not_prepared";
            committed=now;
            commit_id=call.id;
        }
        return nullptr;
    }
};
} // namespace lab_rpc
