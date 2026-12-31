#pragma once
namespace mgmp::control {
#ifdef MGMP_LOCAL_HOME_PROBE
bool local_pair() noexcept;
bool local_levels() noexcept;
#endif
void tick() noexcept;
void level_updated(void* screen) noexcept;
void button_updated(void* button);
void house_click_updated(void* manager);
using Click=void(*)(void*,int,unsigned char);
void selector_updated(void* selector,Click click);
} // namespace mgmp::control
