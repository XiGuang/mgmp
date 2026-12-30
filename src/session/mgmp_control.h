#pragma once
namespace mgmp::control {
void tick() noexcept;
void button_updated(void* button);
using Click=void(*)(void*,int,unsigned char);
void selector_updated(void* selector,Click click);
} // namespace mgmp::control
