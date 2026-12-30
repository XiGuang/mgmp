#pragma once
#include <cstdint>
#include "mgmp_ability.h"

namespace mgmp::inspect {
constexpr unsigned max_bar_buttons=32;
// Valid only on the game thread inside this CombatMenu::update invocation.
struct BarScope {
    explicit BarScope(const void* menu) noexcept;
    ~BarScope();
    BarScope(const BarScope&)=delete;
    BarScope& operator=(const BarScope&)=delete;
    static void updated(const void* button) noexcept;
    static bool current(const void* button) noexcept;
    const void* menu;
    const void* seen[max_bar_buttons]{};
    unsigned count=0;
private:
    BarScope* previous;
};
struct EndButton {
    bool found=false,press=false;
    const void* subject=nullptr;
    uint64_t generation=0;
    const char* blocked=nullptr;
};
struct SkillBar {
    const void *subject=nullptr,*brain=nullptr;
    uint64_t generation=0;
    unsigned count=0;
    struct Item {
        AbilitySlot slot{};
        bool candidate=false,press=false;
        const void* ability=nullptr;
        const char* blocked=nullptr;
    } items[max_bar_buttons]{};
};
// No button, handler or menu address survives the callback.
EndButton inspect_end_button(const void* button) noexcept;
const char* inspect_skill_bar(SkillBar& out,const void* button=nullptr) noexcept;
enum class SkillMatch { Other, Invalid, Ready };
SkillMatch current_skill_button(const void* button,AbilitySlot desired,bool& press) noexcept;
void battle_button_updated(const void* button) noexcept;
void battle_bar_finished() noexcept;
} // namespace mgmp::inspect
