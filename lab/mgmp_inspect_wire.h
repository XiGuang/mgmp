#pragma once
#include <string>
#include <cstdint>

namespace mgmp::inspect {
constexpr unsigned version=1;
constexpr unsigned max_bytes=256*1024;
constexpr wchar_t prefix[]=LR"(\\.\pipe\mgmp-inspect-v1-)";
inline std::wstring pipe_name(uint32_t pid) { return prefix+std::to_wstring(pid); }
}
