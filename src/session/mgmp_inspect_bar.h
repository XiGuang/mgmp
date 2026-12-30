#pragma once
#include <cstdint>

namespace mgmp::inspect {
// Valid only on the game thread inside this CombatMenu::update invocation.
struct BarScope {
    explicit BarScope(const void* menu) noexcept;
    ~BarScope();
    BarScope(const BarScope&)=delete;
    BarScope& operator=(const BarScope&)=delete;
private:
    const void* previous;
};
struct EndButton {
    bool found=false,press=false;
    const void* subject=nullptr;
    uint64_t generation=0;
    const char* blocked=nullptr;
};
// No member of this result is retained after the button callback.
EndButton inspect_end_button(const void* button) noexcept;
void battle_button_updated(const void* button) noexcept;
} // namespace mgmp::inspect
