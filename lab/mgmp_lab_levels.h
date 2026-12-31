#pragma once
#include <cstdint>

namespace mgmp::lab {
// Zero-based option index and completed choices before this offer. Support
// one ordinary post-combat level choice per expedition member in this test.
constexpr unsigned max_level_options=8, max_level_picks=4;
inline bool level_fields(uint64_t index,uint64_t sequence,uint32_t request,uint32_t frame) {
    return index<max_level_options && sequence<max_level_picks &&
           request && request<=frame && frame<UINT32_MAX;
}
} // namespace mgmp::lab
