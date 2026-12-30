#pragma once
#include "mgmp_expedition_cat.h"
#include <map>

namespace mgmp::expedition::progress {
using Flags = std::map<std::string,int64_t>;
struct State {
    Flags flags;
    Bytes npc, unlocks;
};
struct Delta {
    Flags flags;
    Bytes npc, unlocks; // exact replacement bytes only for changed collections
    std::vector<std::string> entries;
    std::vector<std::string> milestones; // observed in this run, independent of any local award
    bool partial=false;
};
bool known(const std::string& name);
Delta merge(const State& local,const State& departure,const State& finish,bool archive=false,
            bool allow_hard_path=true);
bool audit(const State& before,const State& after,Delta& changes,bool archive=false);
} // namespace mgmp::expedition::progress
