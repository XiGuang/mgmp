#pragma once
// Fixed native class labels for both local and paired diagnostic commands.
// Zero is reserved. Colorless is observable but cannot be selected as a job.
#include <cstdint>
#include <iterator>
#include <string_view>

namespace mgmp::lab {
inline constexpr const char* jobs[]={"","Fighter","Hunter","Mage","Tank","Medic","Thief",
    "Necromancer","Psychic","Tinkerer","Druid","Butcher","Monk","Jester"};
inline uint32_t job_id(std::string_view s) {
    for (uint32_t i=1;i<std::size(jobs);++i) if (s==jobs[i]) return i;
    return 0;
}
inline bool job_choice(uint32_t n) {return n && n<std::size(jobs);}
} // namespace mgmp::lab
