#pragma once
#include "mgmp_lab_rpc_wire.h"
#include "mgmp_station_cycle.h"
#include "mgmp_lab_digest.h"
#include <array>
#include <vector>

namespace lab_trace {class Tail;}
namespace lab_rpc {
using mgmp::rpc::Call;
using mgmp::rpc::Kind;
using lab_digest::Json;
using Group=std::array<uint64_t,2>;
const char* name(Kind);
bool parse(const std::string& line,Call& out);
Json failure(uint64_t id,const char* reason,const char* result="refused");

// Local to the paired station. Bind an observed node request to exactly the
// next native entry after the accepted map, even on a coarse Windows clock.
struct MapBoundary {
    uint64_t tick=0,sequence=0;
    constexpr bool follows(uint64_t at,uint64_t next,uint64_t now) const {
        return tick && tick<=at && at<=now && next && next==sequence+1;
    }
};

// One instance per verified process for the lifetime of the pairing.
// State lives in the station, outside the game and any player saves.
class Station {
public:
#ifdef MGMP_LOCAL_HOME_PROBE
    Station(uint32_t pid,Group group,uint64_t run,bool guest)
        :pid_(pid),group_(group),local_run_(std::to_string(run)),guest_(guest) {}
#else
    explicit Station(uint32_t pid,Group group={}):pid_(pid),group_(group) {}
#endif
    Json invoke(const Call&,uint64_t deadline=0);
    void sample(const Json& frame);
    void follow(lab_trace::Tail& tail) { trace_=&tail; }
    void collect();
    void stop() { frozen_=true; }
    bool frozen() const { return frozen_; }
    void attach(Cycle& session) {cycle_=&session;}
    Cycle* cycle() {return cycle_;}
    Json diagnostics() const;
private:
    Cycle* cycle_=nullptr;
    lab_trace::Tail* trace_=nullptr;
    uint32_t pid_;
    Group group_{};
#ifdef MGMP_LOCAL_HOME_PROBE
    std::string local_run_;
    bool guest_;
#endif
    bool frozen_=false,connected_=false;
    struct Cat {uint64_t key,identity;};
    std::vector<Cat> cats_;
    std::string run_;
    Json battle_poll_,skill_poll_,observed_map_,level_poll_;
    uint64_t skill_tick_=0;
    MapBoundary map_;
    uint64_t map_sequence_=0;
    uint64_t poll_tick_=0,poll_sequence_=0;
    lab_digest::History history_;
    Call last_{};
    Json receipt_,last_action_,latest_;
    Json execute(const Call&,uint64_t deadline);
    Json roster(const Json&,const Json&);
    Json prep(const Json&,const Json&) const;
    Json shared_map(const Json&,const Json&);
};
} // namespace lab_rpc
