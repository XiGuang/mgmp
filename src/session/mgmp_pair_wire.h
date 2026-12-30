#pragma once
#include "mgmp_lab_rpc_wire.h"
#include <array>
#include <string>
#include <cstring>

// IPC between the verified station, mgmp_ctl and their local game process.
// The only part of a submission which can cross PCs is a validated rpc::Call.
namespace mgmp::pair {
using Secret=std::array<uint64_t,2>;
using rpc::Call;
constexpr uint32_t version=2;
enum class Action : uint32_t {Start=1,Poll,Complete,Status,Local,Remote};
enum class Result : uint32_t {Invalid,Waiting,Available,Pending,Completed,Refused,Conflict,Busy,
                              TimedOut,Offline,Frozen,Stopped};
struct Access {
    uint64_t host=0;
    Secret ticket{},guest{};
    // Local monotonic clock only. Zero denotes an ordinary single launch.
    uint64_t expires=0,expected_peer=0;
    bool hosting() const {return guest==Secret{};}
};
struct Envelope {
    uint32_t schema=version,pid=0;
    Action action{};
    uint32_t size=0;
    char key[32]{};
    uint64_t issued=0;
    Access access{};
    Call call{};
    uint32_t freeze=0,accept_cycle=0;
    char text[rpc::max_response]{};
};
// Optional local Poll payload. Contains no peer ID, error description or
// packet data. Station status can expose these five numeric fields only.
struct Transport {
    uint32_t hello_restarts=0,frame=0;
    int32_t result=0,state=0,reason=0;
};
static_assert(sizeof(Transport)==20);
struct Reply {
    uint32_t schema=version;
    Result result{};
    uint32_t size=0,frozen=0;
    Call call{};
    uint64_t deadline=0;
    uint64_t cycle_ack=0;
    uint64_t peer=0; // Only for polls by the verified local station. Never copied into JSON.
    char text[rpc::max_response]{};
};
static_assert(offsetof(Envelope,text)==152 && offsetof(Reply,text)==72);
inline std::wstring endpoint(uint32_t pid) {
    return LR"(\\.\pipe\mgmp-pair-v2-)"+std::to_wstring(pid);
}
} // namespace mgmp::pair
