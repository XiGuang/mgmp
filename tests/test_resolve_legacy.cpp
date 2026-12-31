// Map the legacy PE as data. No game code or imports run in this test.
#include "mgmp_resolve.h"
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
    bool ok = ready && !resolve_is_pinned_build() && !failed &&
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
    FreeLibrary(image);
    return ok ? 0 : 1;
}
