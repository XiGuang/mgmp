#pragma once
// One local message type. No payload strings, filenames, addresses, script
// text, ports or button identifiers are accepted from the controlling process.
#include <cstdint>
#include <string>

namespace mgmp::control {
enum class Op : uint32_t { Play=1, LoadLab, Host, Join, Disconnect };
inline bool allowed(Op op) { return op>=Op::Play && op<=Op::Disconnect; }
inline std::wstring endpoint(uint32_t pid) {
    return LR"(\\.\pipe\mgmp-control-v1-)"+std::to_wstring(pid);
}
constexpr uint32_t version=1, max_reply=1024, max_wait_ms=20000;
struct Request {
    uint32_t schema=version,pid=0;
    uint64_t id=0,deadline=0;
    Op op{};
    uint32_t reserved=0;
    char key[32]{};
};
static_assert(sizeof(Request)==64);
} // namespace mgmp::control
