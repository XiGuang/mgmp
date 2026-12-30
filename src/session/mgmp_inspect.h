#pragma once
#include "mgmp_expedition.h"

namespace mgmp {
const expedition::Bytes* inspect_solo_home();
bool inspect_solo_box(uint64_t (&ids)[4],size_t& count);
namespace inspect {
struct Scene { std::string name; bool suspended; bool controllable=false; };
std::vector<Scene> scenes();
void start_edge(bool before) noexcept;
struct StartProgress {unsigned count;bool returned;};
StartProgress start_progress() noexcept;
void map_updated(const void* map,const void* entering=nullptr) noexcept;
struct Departure {
    expedition::RouteView vote{};
    bool saw_act=false;
    unsigned callbacks=0;
    PrepStage last=PrepStage::None;
};
void tick() noexcept;
} // namespace inspect
namespace expedition { inspect::Departure last_departure(); }
} // namespace mgmp
