#pragma once
#include "mgmp_expedition_store.h"

namespace mgmp::expedition {
// Offline only. No path or write APIs. Require two original homes and three
// native snapshots of a single successful four-cat adventure.
struct Recovery {
    std::array<Result,2> sides;
    std::array<Pair,2> selections;
    std::array<Home,2> homes;
    uint32_t overnight_food = 0;
    bool bird = false;
};
const char* recover_adventure(const Bytes& host,const Bytes& guest,const Bytes& departure,
    const Bytes& last_battle,const Bytes& returned,uint32_t coins,uint32_t food,Recovery& out);
const char* audit_recovery(const Bytes& original,const Bytes& proposed,
                           SettlementAudit& audit,bool& bird);
} // namespace mgmp::expedition
