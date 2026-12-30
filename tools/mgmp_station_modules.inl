// Take a complete module census for a single, already-open game process.
// Windows can return ERROR_BAD_LENGTH while its loader list is changing.
// Retry only that failed snapshot, never retry evidence of a wrong image.
namespace module_check {
enum class Result { Match,Busy,Unavailable,Missing,Wrong,Exited };
struct Census {
    bool game=false,dll=false;
    Result add(bool mod,bool match) {
        bool& member=mod?dll:game;
        if (member || !match) return Result::Wrong;
        member=true;
        return Result::Match;
    }
    Result finish(DWORD error) const {
        if (error!=ERROR_NO_MORE_FILES) return Result::Unavailable;
        return game && dll?Result::Match:Result::Missing;
    }
};

Result scan(DWORD pid,const fs::path& game,const fs::path& dll) {
    Handle mods{CreateToolhelp32Snapshot(TH32CS_SNAPMODULE,pid)};
    if (mods.h==INVALID_HANDLE_VALUE)
        return GetLastError()==ERROR_BAD_LENGTH?Result::Busy:Result::Unavailable;
    Census found;
    MODULEENTRY32W m{sizeof(m)};
    if (!Module32FirstW(mods.h,&m)) return Result::Unavailable;
    do {
        bool mod=!_wcsicmp(m.szModule,L"mgmp.dll");
        if (!mod && _wcsicmp(m.szModule,L"Mewgenics.exe")) continue;
        std::error_code error;
        bool match=m.th32ProcessID==pid && fs::equivalent(m.szExePath,mod?dll:game,error) && !error;
        if (found.add(mod,match)!=Result::Match) return Result::Wrong;
    } while (Module32NextW(mods.h,&m));
    return found.finish(GetLastError());
}

template<class Scan,class Alive>
Result verify(Scan scan_once,Alive alive,unsigned& retries) {
    retries=0;
    for (;;) {
        if (!alive(0)) return Result::Exited;
        auto r=scan_once();
        if (r!=Result::Busy || retries==8) return alive(0)?r:Result::Exited;
        ++retries;
        if (!alive(10)) return Result::Exited;
    }
}

const wchar_t* message(Result r) {
    switch (r) {
        case Result::Busy:return L"Module list kept changing (Win32 24). Do not select a save.";
        case Result::Unavailable:return L"Module snapshot unavailable. Do not select a save.";
        case Result::Missing:return L"Game or lab DLL absent from the module list. Do not select a save.";
        case Result::Wrong:return L"Unexpected or duplicate game or DLL. Do not select a save.";
        case Result::Exited:return L"Game exited during module verification.";
        default:return L"Cannot verify the lab process.";
    }
}
bool self_test() {
    unsigned n=0;
    auto alive=[](DWORD){return true;};
    auto r=verify([&]{return n<3?Result::Busy:Result::Match;},alive,n);
    if (r!=Result::Match || n!=3) return false;
    if (verify([]{return Result::Busy;},alive,n)!=Result::Busy || n!=8) return false;
    if (verify([]{return Result::Busy;},[](DWORD ms){return !ms;},n)!=Result::Exited || n!=1) return false;
    for (auto failure:{Result::Wrong,Result::Missing,Result::Unavailable})
        if (verify([&]{return failure;},alive,n)!=failure || n) return false;
    Census items;
    if (items.add(false,false)!=Result::Wrong || items.game) return false;
    if (items.add(true,true)!=Result::Match || items.finish(ERROR_NO_MORE_FILES)!=Result::Missing) return false;
    if (items.add(false,true)!=Result::Match || items.finish(ERROR_NO_MORE_FILES)!=Result::Match) return false;
    if (items.finish(ERROR_PARTIAL_COPY)!=Result::Unavailable ||
        items.add(true,true)!=Result::Wrong || items.add(false,true)!=Result::Wrong) return false;
    return true;
}
} // namespace module_check
