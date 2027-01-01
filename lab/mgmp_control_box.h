#pragma once
#include "mgmp_control_wire.h"

namespace mgmp::control {
// A plan lives only for one native HouseCatClickManager callback. Never put
// game object addresses on the wire or carry them as callable handles.
struct Placement {
    void *scene=nullptr,*actor=nullptr,*box=nullptr,*room=nullptr;
    void (*place)(void*,void*)=nullptr;
    uint64_t cat=0,other=0;
    bool adding=false;
};
const char* plan_placement(void* manager,Op op,uint64_t cat,Placement& out);
const char* perform_placement(const Placement& p);
bool observed_placement(Op op,uint64_t cat,uint64_t other);
bool prompt_yes_button(void* button);
#ifdef MGMP_LOCAL_HOME_PROBE
const char* home_prompt(void* button,const inspect::MapChoice& q);
#endif
const char* departure_prompt(void* button,uint64_t a,uint64_t b);
} // namespace mgmp::control
