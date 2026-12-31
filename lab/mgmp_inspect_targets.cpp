// Compiled only into explicitly requested observer DLLs. Copy the native
// decision loop's result after the original query returns, before the game
// releases its array. Do not issue an extra query, even to fill a missing list.
#include "mgmp_inspect_targets.h"
#include "mgmp_lab_sigs.h"
#include "mgmp_resolve.h"
#include "mgmp_log.h"
#include "mgmp_config.h"
#include "MinHook.h"
#include <intrin.h>

namespace mgmp::inspect {
namespace {
using Tiles=NativeTargets* (__fastcall*)(void*,NativeTargets*);
using Directions=NativeTargets* (__fastcall*)(void*,NativeTargets*,TargetPoint);
Tiles original_tiles=nullptr;
Directions original_directions=nullptr;
uintptr_t callers[3]{};

NativeTargets* __fastcall tiles(void* skill,NativeTargets* out) {
    const auto site=reinterpret_cast<uintptr_t>(_ReturnAddress());
    auto* result=original_tiles(skill,out);
    if (site==callers[0]) battle_targets(skill,result==out?out:nullptr,0);
    return result;
}
NativeTargets* __fastcall directions(void* skill,NativeTargets* out,TargetPoint origin) {
    const auto site=reinterpret_cast<uintptr_t>(_ReturnAddress());
    auto* result=original_directions(skill,out,origin);
    if (site==callers[1] || site==callers[2])
        battle_targets(skill,result==out?out:nullptr,site==callers[1]?1:2,origin);
    return result;
}

template<class T>
bool observe(uintptr_t address,T replacement,T& original) {
    auto* entry=reinterpret_cast<void*>(address);
    if (MH_CreateHook(entry,reinterpret_cast<void*>(replacement),
                      reinterpret_cast<void**>(&original))!=MH_OK) return false;
    if (MH_EnableHook(entry)==MH_OK) return true;
    MH_RemoveHook(entry);
    return false;
}
} // namespace

void install_target_observer(uintptr_t base) noexcept {
    const auto& c=config();
    if (!c.test_copy || !c.live_inspect || !c.net_native_box) return;
    SigRegion text{};
    if (!resolve_is_pinned_build() || !sigscan_text_section(base,&text)) {
        log_line("INSPECT","target lists unavailable on an unverified build");
        return;
    }
    uintptr_t addresses[5]{};
    static_assert(sizeof(signatures::target_sites)/sizeof(SigTargetDesc)==5);
    for (unsigned i=0;i<5;++i) {
        const auto& entry=signatures::target_sites[i];
        const auto result=sig_resolve(base,text,entry);
        SigPattern pattern{};
        char err[128]{};
        if (!result.ok || !result.from_hint || result.drift ||
            !sig_parse(entry.pattern,&pattern,err,sizeof err)) {
            log_line("INSPECT","unverified target list site: %s",entry.name);
            return;
        }
        if (i<2) addresses[i]=result.addr;
        else callers[i-2]=result.addr+pattern.len-1;
    }
    const bool a=observe(addresses[0],tiles,original_tiles);
    const bool b=observe(addresses[1],directions,original_directions);
    log_line("INSPECT","native target lists: tiles=%d directions=%d",int(a),int(b));
}
} // namespace mgmp::inspect
