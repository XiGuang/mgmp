// Map the legacy PE as data. No game code or imports run in this test.
#include "mgmp_resolve.h"
#include "mgmp_lab_sigs.h"
#include "mgmp_tuning.h"
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace mgmp {
void log_raw(const char*, ...) {}
}

int wmain(int argc, wchar_t** argv) {
    using namespace mgmp;
    const auto path = argc > 1 ? argv[1] : _wgetenv(L"MGMP_LEGACY_EXE");
    if (!path || !*path) return 77;
    HMODULE image = LoadLibraryExW(path, nullptr, LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    if (!image) return 1;
    const auto base = reinterpret_cast<uintptr_t>(image) & ~uintptr_t(3);
    const bool ready = resolve_init(base);
    int resolved=0, moved=0, failed=0;
    resolve_counts(&resolved,&moved,&failed);
    std::printf("legacy: %d resolved, %d moved, %d failed\n",resolved,moved,failed);
    const bool sdl = ready && kRva_SdlSwapSlot==0x12de650 && kRva_SdlGetWindowSizeSlot==0x12df170 &&
        kRva_SdlGetWindowSizePxSlot==0x12df178;
    std::printf("legacy SDL: %s\n",sdl?"verified":"unavailable");
    bool ok = sdl && !resolve_is_pinned_build() && !failed &&
        resolved == int(T_COUNT)+int(C_COUNT)+int(D_COUNT) &&
        addr_of(T_FrameBegin)==base+0x9a9d80 && addr_of(T_ReturnHouseSuccess)==base+0x3b4560 &&
        addr_of(T_SaveSelUpdate)==base+0x1bad60 && addr_of(T_SaveSlotClick)==base+0x1bce90 &&
        addr_of(T_MewDirectorInit)==base+0x3a5fc0 && addr_of(T_HouseCatUpdate)==base+0x1fa250 &&
        addr_of_call(C_ButtonClick)==base+0x9764b0 && addr_of_data(D_MewDirectorPtr)==base+0x13d1970 &&
        addr_of_data(D_ApplicationBase)==base+0x13bb790 &&
        addr_of_call(C_CreateActSelection)==base+0x3c3910;
    // The similar component factory in this build uses a different vtable.
    if (ok) {
        const auto lea = addr_of_call(C_CreateActSelection)+0xbc;
        int32_t displacement=0;
        std::memcpy(&displacement,reinterpret_cast<const void*>(lea+3),4);
        ok = !std::memcmp(reinterpret_cast<const void*>(lea),"\x48\x8d\x05",3)
             && lea+7+displacement == base+0xf0df20;
    }
    using namespace inspect::signatures;
#ifdef MGMP_LIVE_CONTROL
    ok = ok && supported(base);
#else
    ok = ok && !supported(base);
#endif
    SigRegion text{};
    if (!sigscan_text_section(base,&text)) return 1;
    int sites=0;
    auto unique = [&](const SigTargetDesc& entry) {
        SigPattern pattern{};
        char err[128]{};
        const uint8_t* hit=nullptr;
        auto address=sig_resolve(base,text,entry);
        if (address.ok && address.from_hint && !address.drift &&
            sig_parse(entry.pattern,&pattern,err,sizeof err) &&
            sig_find_all(text,pattern,&hit)==1 && uintptr_t(hit)==address.addr) ++sites;
        else std::printf("unverified: %s\n",entry.name);
    };
    for (const auto& site:legacy_targets) unique(site);
    for (const auto& site:legacy_control) unique(site);
    std::printf("legacy battle: %d unique sites\n",sites);
    ok = ok && sites==12;
    // Check the three real cursor queries and the confirm poll all reach
    // the expected original function, not just a similar call window.
    constexpr unsigned offsets[]={17,20,20,19};
    for (unsigned i=0;ok && i<4;++i) {
        const auto next=base+legacy_control[3+i].rva_hint+offsets[i];
        int32_t relative=0;
        std::memcpy(&relative,reinterpret_cast<const void*>(next-4),4);
        ok = *reinterpret_cast<const uint8_t*>(next-5)==0xe8 &&
             next+relative==base+legacy_control[i==3?2:1].rva_hint;
    }
#ifdef MGMP_LIVE_CONTROL
    const bool levels=tune::kChoice && addr_of(T_LevelSelect) && addr_of(T_LevelUpdate) &&
                      addr_of(T_ButtonUpdate) && addr_of_call(C_ButtonClick);
    std::printf("legacy upgrades: %s\n",levels?"available":"missing");
    ok = ok && levels;
    const bool events=tune::kChoice && addr_of(T_EventUpdate) && addr_of(T_EventChoice) && addr_of(T_ShopUpdate) && addr_of(T_ShopExit) &&
                      addr_of(T_MapUpdate) && addr_of(T_EnterNode) && addr_of(T_ButtonUpdate) && addr_of_call(C_ButtonClick);
    std::printf("legacy events: %s\n",events?"available":"missing");
    ok = ok && events;
#endif
    FreeLibrary(image);
    return ok ? 0 : 1;
}
