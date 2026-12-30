#pragma once
#include "mgmp_lab_rpc.h"
#include "mgmp_pair_wire.h"
namespace lab_rpc {
// The first poll is always local. Only a validated call may be handed to
// the shared ctl handler and returned to the bounded mailbox.
bool exchange(uint32_t pid,mgmp::pair::Envelope& request,mgmp::pair::Reply& out,uint64_t until);
bool start(uint32_t pid,const mgmp::pair::Access& access);
enum class State {Waiting,Paired,Interrupted,Stopped};
State service(uint32_t pid,Station& local);
}
