// Exercise the production preview path with synthetic character data. Keep the
// fake DrawAbilityAOE ABI (including the TU-local iVec2D type) exact.
#include "../src/session/mgmp_aim.cpp"

namespace mgmp {
namespace {
Config cfg;
bool live = false, resolve_highlight = true, resolve_draw = true;
bool inside_fence = false, guard_violation = false;
int calls = 0, draws = 0, fences = 0;
uint64_t battle = 11;
uint64_t stream[4] = { 1, 2, 3, 4 };
void __fastcall draw(void*, void*, iVec2D, iVec2D, int) {
    guard_violation |= aim_highlight_suppressed() || inside_fence;
    ++draws;
}
void __fastcall highlight(void*, void*, int) {
    guard_violation |= !live || !inside_fence || !aim_highlight_suppressed();
    ++calls;
    ++stream[3]; // The production fence must restore the stub's stream.
}
} // namespace

const Config& config() { return cfg; }
bool hooks_is_live(int t) { return live && t == T_HighlightRefresh; }
uintptr_t addr_of_call(Call c) {
    if (c == C_DrawAbilityAOE && resolve_draw) return (uintptr_t)&draw;
    if (c == C_AbilityHighlight && resolve_highlight) return (uintptr_t)&highlight;
    return 0;
}
void log_line(const char*, const char*, ...) {}
void log_line_lvl(LogLevel, const char*, const char*, ...) {}
bool lockstep_aim_subject(const void*, uint32_t& cat, bool& peer_owns) {
    cat = 2;
    peer_owns = true;
    return true;
}
uint64_t lockstep_battle_id() { return battle; }
bool lockstep_in_battle() { return true; }
bool net_send_aim(const AimMsg&) { return false; }
uint64_t* rng_global_stream() { return stream; }
void lockstep_state_fence_begin() {
    guard_violation |= inside_fence || aim_highlight_suppressed();
    inside_fence = true;
}
uint32_t lockstep_state_fence_end(const char*) {
    guard_violation |= !inside_fence || aim_highlight_suppressed() || stream[3] != 4;
    inside_fence = false;
    ++fences;
    return 0;
}
uint32_t lockstep_state_fence_hits() { return 0; }
} // namespace mgmp

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "line %d failed: %s\n", __LINE__, #expr); return 1; } } while (0)
int main() {
    using namespace mgmp;
    uint8_t brain[kBrain_Character + sizeof(void*)]{}, actor[kCharAbilAttack + sizeof(void*)]{};
    uint8_t ability{};
    void* self = actor;
    void* attack = &ability;
    memcpy(brain + kBrain_Character, &self, sizeof(self));
    memcpy(actor + kCharAbilAttack, &attack, sizeof(attack));
    AimMsg msg{};
    msg.active = 1;
    msg.cat = 2;
    msg.battle_id = battle;
    msg.slot_kind = SLOT_ATTACK;

    // Start offline, install a partial set, then join from the panel.
    aim_set_base(1);
    aim_on_hooks_installed();
    aim_init();
    strcpy_s(cfg.net_role, "host");
    live = true;
    aim_on_hooks_installed();
    aim_init();
    aim_on_message(1, msg);
    aim_on_update_decision(brain);
    CHECK(draws == 1);
    CHECK(calls == 1 && fences == 1);
    CHECK(!guard_violation && !aim_highlight_suppressed() && !inside_fence);

    live = false;
    aim_on_hooks_installed();
    aim_on_update_decision(brain);
    CHECK(draws == 2 && calls == 1);
    live = true;
    aim_on_hooks_installed();
    aim_on_hooks_installed();
    ++battle;
    aim_on_update_decision(brain);
    CHECK(draws == 2 && calls == 1);
    --battle;
    aim_on_update_decision(brain);
    CHECK(draws == 3 && calls == 2);

    // Direct host startup and new resolutions must not reuse stale addresses.
    aim_set_base(1);
    aim_on_hooks_installed();
    aim_init();
    aim_on_message(1, msg);
    aim_on_update_decision(brain);
    CHECK(draws == 4 && calls == 3 && fences == 3);
    resolve_highlight = false;
    aim_set_base(1);
    aim_on_hooks_installed();
    aim_init();
    aim_on_message(1, msg);
    aim_on_update_decision(brain);
    CHECK(draws == 5 && calls == 3);
    resolve_draw = false;
    aim_set_base(1);
    aim_on_hooks_installed();
    aim_init();
    aim_on_update_decision(brain);
    CHECK(draws == 5 && calls == 3);
    CHECK(!guard_violation && !inside_fence && !aim_highlight_suppressed() && stream[3] == 4);
    return 0;
}
