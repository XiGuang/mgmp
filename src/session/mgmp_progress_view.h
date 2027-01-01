#pragma once
// Compiled exclusively for mgmp_save_probe against a private byte image.
// Neither game code nor the networking and settlement paths depend on it.
#include "mgmp_expedition_progress.h"

namespace mgmp::expedition::progress {
struct View {
    bool read_unlocks=false,read_journal=false;
    std::vector<std::string> jobs,bosses,visited,pending_jobs,npc_goals;
    std::vector<std::string> pending_intros,seen_intros;
    std::map<std::string,uint32_t> normal_clears,mixed_clears;
};
View observe(const Bytes& npc,const Bytes& unlocks);
} // namespace mgmp::expedition::progress
