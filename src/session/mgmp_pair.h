#pragma once
#include "mgmp_control_wire.h"
namespace mgmp::pair {
class Link;
void tick() noexcept;
bool room_matches() noexcept;
uint64_t applicant() noexcept;
bool writes_allowed() noexcept;
bool authorized(uint32_t caller,const control::Request& request) noexcept;
const Link& link();
}
namespace mgmp::steam {
bool lab_open(pair::Link& bridge);
void lab_pump(pair::Link& bridge,uint64_t now);
void lab_close(pair::Link& bridge);
}
