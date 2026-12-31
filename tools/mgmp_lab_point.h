#pragma once
#include "../src/session/mgmp_lab_skills.h"
#include "json.hpp"
namespace lab_rpc {
// The two CLIs share the exact same integer grammar. Never narrow an
// untrusted JSON number before checking its full signed/unsigned range.
inline uint32_t read_point(const nlohmann::json& obj,uint64_t slot) {
    const auto mode=obj.find("mode");
    if (mode==obj.end() || !mode->is_number_unsigned() || mode->get<uint64_t>()>2) return 0;
    for (auto key:{"x","y"}) {
        const auto v=obj.find(key);
        if (v==obj.end() || !v->is_number_integer() || (v->is_number_unsigned()? v->get<uint64_t>()>255 :
            (v->get<int64_t>()< -1 || v->get<int64_t>()>255))) return 0;
    }
    return mgmp::lab::confirmation(slot,mode->get<unsigned>(),obj.at("x").get<int>(),obj.at("y").get<int>());
}
} // namespace lab_rpc
