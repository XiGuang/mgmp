// Optional input adapter. Return one typed cursor sample for the player's
// own targeting loop. Leave phase, validation, movement and TurnAction
// creation to PlayerBrain. Never modify game memory or the OS cursor.
#include "mgmp_control_targets.h"
#include "mgmp_inspect_battle.h"
#include "mgmp_lab_sigs.h"
#include "mgmp_resolve.h"
#include "mgmp_log.h"
#include "mgmp_config.h"
#include "MinHook.h"
#include <intrin.h>
#include <atomic>

namespace mgmp::control {
namespace {
using Point=inspect::TargetPoint;
using Update=void (__fastcall*)(void*);
using Cursor=Point* (__fastcall*)(void*,Point*,const void*);
using Edge=bool (__fastcall*)(void*);
Update original_update=nullptr;
Cursor original_cursor=nullptr;
Edge original_edge=nullptr;
std::atomic<bool> ready{};
uintptr_t callers[4]{};

struct Frame {
    const void* brain;
    uint64_t id=0;
    Point point{};
    bool queried=false;
};
thread_local Frame* current=nullptr;

void __fastcall update(void* brain) {
    Frame frame{brain};
    struct Scope {
        Frame* saved=current;
        ~Scope() {current=saved;}
    } scope;
    current=nullptr;
    if (!scope.saved && ready.load() && targeting()) {
        inspect::begin_target_update(brain);
        current=&frame;
    }
    original_update(brain);
}
Point* __fastcall cursor(void* board,Point* out,const void* offset) {
    const auto site=reinterpret_cast<uintptr_t>(_ReturnAddress());
    auto* native=original_cursor(board,out,offset);
    auto* f=current;
    if (!f || !native || native!=out) return native;
    for (unsigned mode=0;mode<3;++mode) {
        if (site!=callers[mode]) continue;
        if (f->queried) {f->id=0;return native;}
        f->queried=true;
        f->id=target_cursor(f->brain,mode,f->point);
        // All three verified call sites dereference the return value
        // immediately. The original temporary still belongs to the game.
        if (f->id) return &f->point;
        break;
    }
    return native;
}
bool __fastcall edge(void* button) {
    const auto site=reinterpret_cast<uintptr_t>(_ReturnAddress());
    const bool pressed=original_edge(button);
    auto* f=current;
    if (!f || !f->id || site!=callers[3]) return pressed;
    const auto id=f->id;
    f->id=0;
    const bool injected=target_edge(f->brain,id,pressed);
    return pressed || injected;
}
} // namespace

bool target_adapter_ready() noexcept {return ready.load();}

void install_target_adapter(uintptr_t base) noexcept {
    const auto& c=config();
    if (!c.test_copy || !c.live_inspect || !c.live_control || !c.control_key[0] || !c.net_native_box) return;
    SigRegion text{};
    if (!resolve_is_pinned_build() || !sigscan_text_section(base,&text)) return;
    using inspect::signatures::control_sites;
    static_assert(sizeof(control_sites)/sizeof(SigTargetDesc)==7);
    constexpr unsigned returns[]={17,20,20,19};
    void* entries[3]{};
    for (unsigned i=0;i<7;++i) {
        const auto r=sig_resolve(base,text,control_sites[i]);
        if (!r.ok || !r.from_hint || r.drift) {
            log_line("CONTROL","unverified input site: %s",control_sites[i].name);
            return;
        }
        if (i<3) entries[i]=reinterpret_cast<void*>(r.addr);
        else callers[i-3]=r.addr+returns[i-3];
    }
    void* hooks[]={reinterpret_cast<void*>(update),reinterpret_cast<void*>(cursor),reinterpret_cast<void*>(edge)};
    void** originals[]={reinterpret_cast<void**>(&original_update),reinterpret_cast<void**>(&original_cursor),
                        reinterpret_cast<void**>(&original_edge)};
    for (unsigned i=0;i<3;++i) {
        if (MH_CreateHook(entries[i],hooks[i],originals[i])!=MH_OK || MH_EnableHook(entries[i])!=MH_OK) {
            log_line("CONTROL","target input unavailable at %s",control_sites[i].name);
            return; // installed handlers are transparent while !ready
        }
    }
    ready.store(true);
    log_line("CONTROL","native target input ready");
}
} // namespace mgmp::control
