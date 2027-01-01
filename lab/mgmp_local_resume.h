#pragma once
#include "mgmp_control_wire.h"

namespace mgmp::control {
bool select_resume(bool guest,bool battle=false);
bool resumed_battle(bool map=false);
bool bound_resume();
bool connect_resume(bool guest);
bool settlement_ready(Op op,const Arguments& a);
void settle(Op op,const Arguments& a);
bool settled(Op op,const Arguments& a);
}
