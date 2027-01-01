#pragma once
#include <cstdint>

namespace mgmp::inspect {
inline bool selectable_node(uint32_t type) {
#ifdef MGMP_LOCAL_HOME_PROBE
    if (type==4 || type==9 || type==12 || type==13) return true; // Home, WorldEvent, shop or treasure, private two-owner control only
#endif
    return type>=5 && type<=8;
}
// No native pointers in the published plan. The only borrowed object a
// controller can act on is its current Button::update argument.
struct MapChoice {
    uint64_t fingerprint=0,entry=0;
    uint32_t at=0,node=0,type=0;
    bool press=false;
};
enum class MapMatch { Other, Changed, Ready };
enum class MapResult { Waiting, Entered, Changed };
bool map_choice(MapChoice& choice) noexcept;
MapMatch map_button(const MapChoice&,const void* button) noexcept;
#ifdef MGMP_LOCAL_HOME_PROBE
bool home_exit(const MapChoice&,const void* node) noexcept;
#endif
MapResult map_result(const MapChoice&) noexcept;
} // namespace mgmp::inspect
