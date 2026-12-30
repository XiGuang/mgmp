#pragma once
// Diagnostic-only copies. No hooks installed here. Native addresses are
// opaque equality keys inside the process, never part of a JSON response.
#include <cstdint>
#include "mgmp_ability.h"

namespace mgmp::inspect {
constexpr unsigned roster_limit=254;
enum class Control { Unknown, AI, Solo, Host, Guest };
struct Actor {
    const void* key=nullptr;
    uint64_t generation=0;
    Control owner=Control::Unknown;
    bool present=false,readable=false,linked=false,dead=false,passives_read=false;
    int hp=0,max_hp=0,shield=0,divine=0,x=0,y=0,dx=0,dy=0;
    unsigned passive_count=0;
    uint64_t passive_hash=0;
};
struct Boundary {
    uint64_t id=0,rng=0,state=0;
    uint32_t turn=0,queue=0,count=0;
    bool membership=false,queue_read=false;
    Actor actors[roster_limit]{};
};
struct Link {
    uint64_t id=0;
    uint32_t next_turn=0,sent=0,applied=0,pending=0,desyncs=0,agreements=0;
    bool active=false,snapped=false,halted=false,diverged=false,controlled=false;
    bool barrier_open=false,outstanding=false;
};
// Only the NextTurn callback requests the large copy. Frame queries
// request counters only and never dereference a stored actor key.
Link read_lockstep(Boundary* out=nullptr) noexcept;
void battle_boundary(const void* turn_control,bool online) noexcept;
void battle_poll(const void* brain,const void* result,bool intercepted) noexcept;
void battle_apply(const void* turn_control,const void* action) noexcept;
void forget_battle() noexcept;

struct EndButton;
// The local pipe needs the whole battle identity. Over the smaller station
// wire the prior battle read binds the opaque id to the same monotone request.
// actor is zero based. Neither request nor application index can wrap.
struct BattleInput {
    // Solo uses the local encounter ordinal and native index. Its lockstep
    // id and all network counts remain absent from snapshots.
    uint64_t id=0,request=0,native_applies=0;
    uint32_t turn=0,actor=0;
    Control owner=Control::Unknown;
    bool valid=false,button_ready=false;
    // The poll sequence advances inside a request. A pre-click frame can
    // never acknowledge a selection, even on the same millisecond tick.
    uint64_t poll_sequence=0;
    AbilitySlot preview{};
    bool can_select=false,skill_ready=false;
    uint32_t player_sequence=0,player_turn=0,player_actor=0;
    uint64_t player_request=0;
    bool player_ended=false;
    Control player_owner=Control::Unknown;
    Link link{};
};
BattleInput battle_input(const EndButton* current=nullptr,AbilitySlot desired={}) noexcept;
} // namespace mgmp::inspect
