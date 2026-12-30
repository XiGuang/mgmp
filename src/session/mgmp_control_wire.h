#pragma once
// One local message type. No payload strings, filenames, addresses, script
// text, ports or button identifiers are accepted from the controlling process.
#include <cstdint>
#include <string>

namespace mgmp::control {
enum class Op : uint32_t { Play=1, LoadLab, Host, Join, Disconnect, BoxAdd, BoxRemove, Prepare, Ready };
inline bool box_op(Op op) { return op==Op::BoxAdd || op==Op::BoxRemove; }
inline bool depart_op(Op op) { return op==Op::Prepare || op==Op::Ready; }
inline bool allowed(Op op,uint64_t cat) {
    return op>=Op::Play && op<=Op::Ready && (box_op(op)?cat>0 && cat<=INT64_MAX:cat==0);
}
inline std::wstring endpoint(uint32_t pid) {
    return LR"(\\.\pipe\mgmp-control-v2-)"+std::to_wstring(pid);
}
constexpr uint32_t version=2, max_reply=1024, max_wait_ms=20000;
struct Request {
    uint32_t schema=version,pid=0;
    uint64_t id=0,deadline=0;
    Op op{};
    uint32_t reserved=0;
    uint64_t cat=0;
    char key[32]{};
};
static_assert(sizeof(Request)==72);
} // namespace mgmp::control
