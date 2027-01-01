#pragma once
#include "mgmp_control_wire.h"
#include "json.hpp"
namespace mgmp::control {
bool event_page(uint64_t run);
nlohmann::json event_snapshot();
struct EventClick {
    const void *screen=nullptr,*option=nullptr;
    bool press=false;
};
const char* event_button(Op,const Arguments&,const void* button,EventClick&);
bool select_event(const EventClick&,void* button,uint64_t sequence,void (*native)(void*,bool));
} // namespace mgmp::control
