#pragma once
// Paired station messages are independent of the game wire and the local
// control pipe. No strings, Steam identities, save keys, paths or ports.
#include "mgmp_lab_jobs.h"
#include "mgmp_lab_levels.h"
#include "mgmp_lab_skills.h"
#include <cstdint>
namespace mgmp::rpc {
enum class Kind : uint32_t {
    Status=1, Cats, Party, Route, Diagnostic, Battle,
    Play, LoadLab, BoxAdd, BoxRemove, Ready, Propose, Accept,
    SteamHost, SteamJoin, SteamApprove,
    Prep, PrepFocus, ClassSelect, ClassConfirm, Launch, Map,
    StationStatus, StationPrepare, StationCommit, BattleActors, BattleActions, EndTurn, MapSelect,
    SelectSkill,ConfirmTarget,LevelSelect
};
inline bool read(Kind k) {
    return (k>=Kind::Status && k<=Kind::Battle) || k==Kind::Prep || k==Kind::Map ||
           k==Kind::StationStatus || k==Kind::BattleActors || k==Kind::BattleActions;
}
// These messages are handled by an opted-in station, never forwarded to
// the game controller. The two words are a generation and a signed serial.
// Serial zero requests normal shutdown with no successor.
inline bool lifecycle(Kind k) {return k==Kind::StationPrepare || k==Kind::StationCommit;}
inline bool box(Kind k) { return k==Kind::BoxAdd || k==Kind::BoxRemove; }
inline bool has_cat(Kind k) { return box(k) || k==Kind::PrepFocus || k==Kind::ClassSelect; }
inline bool prep_op(Kind k) { return k==Kind::PrepFocus || k==Kind::ClassSelect || k==Kind::ClassConfirm || k==Kind::Launch; }
inline bool route(Kind k) { return k==Kind::Propose || k==Kind::Accept; }
constexpr uint32_t max_response=16384;
constexpr uint64_t max_id=(1ULL<<53)-1;
struct Call {
    uint64_t id=0;
    Kind kind{};
    uint32_t timeout_ms=10000,cat=0,round=0,act=0,level=0;
    bool valid() const {
        if (!id || id>max_id || timeout_ms<250 || timeout_ms>20000) return false;
        if (lifecycle(kind)) return round && round<UINT32_MAX && act<=INT32_MAX && !cat && !level;
        // All battle commands bind actor, turn, poll request and applied count.
        // A confirm adds a single validated tile or direction to the selected slot.
        // The station supplies the battle id from its own previous observation.
        if (kind==Kind::EndTurn || kind==Kind::SelectSkill || kind==Kind::ConfirmTarget)
            return (kind==Kind::EndTurn?cat<254:kind==Kind::ConfirmTarget?
                    lab::valid_confirmation(cat):lab::valid_selection(cat)) &&
                   round<UINT32_MAX && act && act<UINT32_MAX && level<UINT32_MAX;
        if (kind==Kind::LevelSelect) return lab::level_fields(cat,round,act,level);
        // The caller names the host's observed map frame. The station
        // must still verify the expedition and current map fingerprint.
        if (kind==Kind::MapSelect) return cat<512 && round<512 && cat!=round && act>=5 && act<=8 && level;
        // 254 starting slots, up to 24 rows per read. The page is zero based.
        if (kind==Kind::BattleActors) return !cat && !round && !level && act<=10;
        if (route(kind)) return !cat && act>=1 && act<=3 && level<4 &&
            round<UINT32_MAX && (kind!=Kind::Accept || round);
        if (round || level) return false;
        if (has_cat(kind)) return cat>0 && cat<=128 && (kind==Kind::ClassSelect?lab::job_choice(act):!act);
        if (act) return false;
        return !cat && (read(kind) || kind==Kind::Play || kind==Kind::LoadLab || kind==Kind::Ready ||
            kind==Kind::SteamHost || kind==Kind::SteamJoin || kind==Kind::SteamApprove ||
            kind==Kind::ClassConfirm || kind==Kind::Launch);
    }
    bool operator==(const Call& q) const {
        return id==q.id && kind==q.kind && timeout_ms==q.timeout_ms && cat==q.cat &&
            round==q.round && act==q.act && level==q.level;
    }
};
static_assert(sizeof(Call)==32);
} // namespace mgmp::rpc
