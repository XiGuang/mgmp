// Included by the opt-in station only. The interactive supervisor owns
// the lifetime of each signed worker, never a general command processor.
namespace attended {
using namespace mgmp::pair;
using lab_rpc::Cycle;
constexpr uint32_t protocol=0x3152414c;
struct Boot {
    uint32_t magic=protocol,generation=0,serial=0,previous_clean=0;
    uint64_t started=0,self=0;
    Access access{};
    char local[32]{};
    bool valid(uint64_t now,uint64_t account,uint32_t version) const {
        return magic==protocol && generation && generation<UINT32_MAX && serial && serial==version &&
            started && now>=started && now-started<Cycle::max_age &&
            access.expires==started+Cycle::max_age && account==self && mgmp::steam::room::individual(self) &&
            mgmp::steam::room::individual(access.host) && ((self==access.host)==access.hosting()) &&
            access.ticket[0] && access.ticket[1] &&
            (access.hosting() || (access.guest[0] && access.guest[1])) &&
            std::string_view(local,32).find_first_not_of("0123456789abcdef")==std::string_view::npos &&
            std::string_view(local,32).find_first_not_of('0')!=std::string_view::npos &&
            (generation==1
                ? !access.expected_peer && !previous_clean
                : previous_clean==1 && mgmp::steam::room::individual(access.expected_peer) &&
                access.expected_peer!=self && (access.hosting() || access.expected_peer==access.host));
    }
};
enum class Note:uint32_t {Ready=1,Finished,Stop};
struct Notice {
    Note kind{};
    uint32_t value=0;
    uint64_t peer=0;
};
static_assert(sizeof(Boot)==120 && sizeof(Notice)==16);

std::string ascii(const std::wstring& text) {
    std::string s;
    for (auto c:text) {
        check(c<128,L"Unexpected key encoding.");
        s.push_back(static_cast<char>(c));
    }
    return s;
}
std::string derive(const std::string& root,const char* purpose,uint32_t generation,uint32_t serial) {
    std::string data="mgmp-p57/"+std::string(purpose)+"/"+std::to_string(generation)+"/"+std::to_string(serial);
    BYTE digest[32]{};
    check(root.size()==32 && !BCryptHash(BCRYPT_HMAC_SHA256_ALG_HANDLE,
        reinterpret_cast<PUCHAR>(const_cast<char*>(root.data())),ULONG(root.size()),
        reinterpret_cast<PUCHAR>(data.data()),ULONG(data.size()),digest,sizeof digest),L"Cannot rotate pairing.");
    const char digits[]="0123456789abcdef";
    std::string result;
    for (unsigned i=0;i<16;++i) {result+=digits[digest[i]>>4]; result+=digits[digest[i]&15];}
    SecureZeroMemory(digest,sizeof digest);
    return result;
}
void rotate(Boot& boot,const invitation::Run& initial,const std::string& commit) {
    auto key=derive(initial.key,"driver",boot.generation,boot.serial);
    std::memcpy(boot.local,key.data(),32);
    SecureZeroMemory(key.data(),key.size());
    if (boot.generation==1) return;
    auto seed=ascii(invitation::hex(initial.auth.ticket));
    auto tag=derive(seed,("pair/"+commit).c_str(),boot.generation,boot.serial);
    boot.access.ticket={std::stoull(tag.substr(0,16),nullptr,16),std::stoull(tag.substr(16),nullptr,16)};
    if (!initial.host) boot.access.guest=invitation::random();
    SecureZeroMemory(seed.data(),seed.size());
    SecureZeroMemory(tag.data(),tag.size());
}
std::wstring endpoint_for(DWORD pid) {
    return LR"(\\.\pipe\mgmp-lab-session-v1-)"+std::to_wstring(pid);
}
template<class T> bool send_struct(HANDLE pipe,const T& data) {
    DWORD n=0;
    return WriteFile(pipe,&data,sizeof data,&n,nullptr) && n==sizeof data;
}
template<class T> int receive(HANDLE pipe,T& data) {
    DWORD available=0,n=0;
    if (!PeekNamedPipe(pipe,nullptr,0,nullptr,&available,nullptr)) return -1;
    if (!available) return 0;
    return available>=sizeof data && ReadFile(pipe,&data,sizeof data,&n,nullptr) && n==sizeof data?1:-1;
}

DWORD parent_pid() {
    Handle list{CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0)};
    PROCESSENTRY32W entry{sizeof(entry)};
    for (BOOL ok=Process32FirstW(list.h,&entry);ok;ok=Process32NextW(list.h,&entry))
        if (entry.th32ProcessID==GetCurrentProcessId()) return entry.th32ParentProcessID;
    return 0;
}
struct Worker {
    Handle manager,pipe;
    Cycle cycle;
    bool active=false;
    bool running() const {
        if (!active) return true;
        DWORD n=0;
        return cycle.active(GetTickCount64()) && WaitForSingleObject(manager.h,0)==WAIT_TIMEOUT &&
            PeekNamedPipe(pipe.h,nullptr,0,nullptr,&n,nullptr) && !n;
    }
    bool connect(const fs::path& here,uint32_t serial,uint64_t account,invitation::Run& run) {
        const auto id=parent_pid();
        if (!id) return false;
        manager.h=OpenProcess(SYNCHRONIZE|PROCESS_QUERY_LIMITED_INFORMATION,FALSE,id);
        wchar_t exe[MAX_PATH]{};
        DWORD n=MAX_PATH;
        if (!manager.h || !QueryFullProcessImageNameW(manager.h,0,exe,&n) || !n || n>=MAX_PATH) return false;
        auto root=fs::path(exe).parent_path();
        if (!fs::equivalent(exe,root/L"mgmp_station.exe")) return false;
        const auto receipt=station_update::local(root,kStationPublicPoint);
        if (receipt.serial>serial || !station_update::verified(root,receipt)) return false;
        if (receipt.serial==serial && !fs::equivalent(here,root)) return false;
        if (receipt.serial<serial && (here.parent_path()!=folder(FOLDERID_LocalAppData)/L"mgmp-lab" ||
            here.filename().wstring().rfind(L"kit-",0)!=0)) return false;
        pipe.h=CreateFileW(endpoint_for(id).c_str(),GENERIC_READ|FILE_WRITE_DATA,0,nullptr,OPEN_EXISTING,
                           SECURITY_SQOS_PRESENT|SECURITY_ANONYMOUS,nullptr);
        ULONG sender=0;
        if (pipe.h==INVALID_HANDLE_VALUE || !GetNamedPipeServerProcessId(pipe.h,&sender) || sender!=id)
            return false;
        Boot boot;
        const auto until=GetTickCount64()+5000;
        for (;;) {
            auto r=receive(pipe.h,boot);
            if (r==1) break;
            if (r<0 || GetTickCount64()>=until) return false;
            Sleep(10);
        }
        if (!boot.valid(GetTickCount64(),account,serial)) return false;
        active=true;
        cycle={boot.started,boot.access.expected_peer,boot.generation,boot.serial,bool(boot.previous_clean)};
        run.active=run.continuous=true;
        run.host=boot.access.hosting();
        run.auth=boot.access;
        run.key.assign(boot.local,32);
        if (cycle.generation==1) {
            run.invitation=invitation::encode(serial,run.auth,true);
            if (!run.host) run.clipboard=GetClipboardSequenceNumber();
        }
        SecureZeroMemory(&boot,sizeof boot);
        return running();
    }
    void ready(DWORD pid) {
        check(running() && send_struct(pipe.h,Notice{Note::Ready,pid}),L"Session no longer active.");
    }
    void finished(bool restart) {
        if (!running()) return;
        check(send_struct(pipe.h,Notice{Note::Finished,restart?cycle.target:0,cycle.peer}),
              L"Session already closed.");
    }
};
// A normal close request is allowed only for the exact still-live handle
// verified by Installation::launch. Never search for another game or kill it.
struct GameWindow {
    DWORD pid;
    HWND one=nullptr;
    bool ambiguous=false;
    static BOOL CALLBACK visit(HWND w,LPARAM data) {
        auto& self=*reinterpret_cast<GameWindow*>(data);
        DWORD owner=0;
        if (!GetWindowThreadProcessId(w,&owner) || owner!=self.pid || !IsWindowVisible(w) ||
            GetWindow(w,GW_OWNER)) return TRUE;
        if (self.one) self.ambiguous=true;
        self.one=w;
        return TRUE;
    }
    bool request(HANDLE process) {
        DWORD owner=0;
        return GetProcessId(process)==pid && EnumWindows(visit,reinterpret_cast<LPARAM>(this)) &&
            one && !ambiguous && GetWindowThreadProcessId(one,&owner) && owner==pid &&
            WaitForSingleObject(process,0)==WAIT_TIMEOUT && PostMessageW(one,WM_CLOSE,0,0);
    }
};

// Visible throughout the lease, including while the game and its Steam
// channel do not exist. No tray mode, service, saved credentials or autorun.
class Monitor {
    std::atomic<bool> open_{false},done_{false},stop_{false};
    uint64_t since_;
    bool host_;
    std::thread thread_;
    HWND status_=nullptr,button_=nullptr;
    HFONT font_=nullptr;
    void paint() {
        auto elapsed=GetTickCount64()-since_;
        if (elapsed>=Cycle::max_age) stop_=true;
        const auto sec=(Cycle::max_age-(std::min)(elapsed,Cycle::max_age))/1000;
        const wchar_t* text=L"正在核验本轮副本";
        switch (phase.load()) {
            case 1:text=L"测试中，接受配对端的固定游戏命令";break;
            case 2:text=L"游戏已关闭，正在验证签名更新";break;
            case 3:text=L"正在核对本轮退出结果";break;
            case 4:text=L"等待 Steam 确认上一轮游戏已退出";break;
        }
        wchar_t label[256]{};
        swprintf_s(label,L"%s   ·   第 %u 轮   ·   测试版 #%u   ·   剩余 %02llu:%02llu\n\n%s",
            host_?L"房主":L"客机",generation.load(),serial.load(),sec/60,sec%60,
            stop_?L"正在结束配对，不再启动新游戏":text);
        SetWindowTextW(status_,label);
        if (stop_) EnableWindow(button_,FALSE);
    }
    static LRESULT CALLBACK proc(HWND w,UINT msg,WPARAM a,LPARAM b) {
        if (msg==WM_NCCREATE)
            SetWindowLongPtrW(w,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(b)->lpCreateParams));
        auto self=reinterpret_cast<Monitor*>(GetWindowLongPtrW(w,GWLP_USERDATA));
        if (self && (msg==WM_CLOSE || (msg==WM_COMMAND && LOWORD(a)==1))) {
            self->stop_=true;
            return 0;
        }
        if (self && msg==WM_TIMER) {
            if (self->done_) DestroyWindow(w);
            else self->paint();
            return 0;
        }
        if (msg==WM_DESTROY) {PostQuitMessage(0);return 0;}
        return DefWindowProcW(w,msg,a,b);
    }
    void show() {
        const auto instance=GetModuleHandleW(nullptr);
        WNDCLASSW cls{};
        cls.lpfnWndProc=proc; cls.hInstance=instance; cls.hCursor=LoadCursorW(nullptr,IDC_ARROW);
        cls.hbrBackground=reinterpret_cast<HBRUSH>(COLOR_BTNFACE+1);
        cls.lpszClassName=L"MGMP_AttendedStation";
        if (!RegisterClassW(&cls)) return;
        HWND w=CreateWindowW(cls.lpszClassName,L"mgmp  ·  连续测试（需有人值守）",
            WS_OVERLAPPED|WS_CAPTION|WS_SYSMENU|WS_MINIMIZEBOX,CW_USEDEFAULT,CW_USEDEFAULT,
            470,210,nullptr,nullptr,instance,this);
        if (!w) return;
        font_=CreateFontW(-17,0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,
            CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH,L"Microsoft YaHei UI");
        status_=CreateWindowW(L"STATIC",L"",WS_CHILD|WS_VISIBLE|SS_LEFT,22,17,419,85,w,nullptr,instance,nullptr);
        button_=CreateWindowW(L"BUTTON",L"结束连续测试",WS_CHILD|WS_VISIBLE|WS_TABSTOP|BS_PUSHBUTTON,
            270,111,160,38,w,reinterpret_cast<HMENU>(1),instance,nullptr);
        if (status_ && button_ && SetTimer(w,1,250,nullptr)) {
            for (auto ctl:{status_,button_}) SendMessageW(ctl,WM_SETFONT,reinterpret_cast<WPARAM>(font_),TRUE);
            paint();
            ShowWindow(w,SW_SHOWNOACTIVATE);
            open_=true;
            MSG msg{};
            while (GetMessageW(&msg,nullptr,0,0)>0) {TranslateMessage(&msg); DispatchMessageW(&msg);}
        } else DestroyWindow(w);
        if (font_) DeleteObject(font_);
    }
public:
    std::atomic<uint32_t> generation{1},serial{0},phase{0};
    Monitor(uint64_t since,bool host,uint32_t v):since_(since),host_(host) {
        serial=v;
        thread_=std::thread([this] {show();stop_=true;});
    }
    ~Monitor() {done_=true;if (thread_.joinable()) thread_.join();}
    bool running() {
        if (host_) {
            DWORD n=0;
            if (!PeekNamedPipe(GetStdHandle(STD_INPUT_HANDLE),nullptr,0,nullptr,&n,nullptr) || n) stop_=true;
        }
        return !stop_ && GetTickCount64()-since_<Cycle::max_age;
    }
    bool visible() {
        auto until=GetTickCount64()+5000;
        while (!open_ && running() && GetTickCount64()<until) Sleep(20);
        return open_ && running();
    }
};

void line(const std::string& text) {
    DWORD n=0;
    const auto pipe=GetStdHandle(STD_OUTPUT_HANDLE);
    check(pipe && GetFileType(pipe)==FILE_TYPE_PIPE && WriteFile(pipe,text.data(),DWORD(text.size()),&n,nullptr) &&
          n==text.size(),L"Test driver unavailable.");
}
bool idle_for_round() {
    Handle list{CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0)};
    PROCESSENTRY32W e{sizeof(e)};
    if (!Process32FirstW(list.h,&e)) return false;
    do {
        if (e.th32ProcessID==GetCurrentProcessId()) continue;
        for (auto name:{L"Mewgenics.exe",L"mgmp_loader.exe",L"mgmp_preflight.exe",L"mgmp_station.exe"})
            if (!_wcsicmp(e.szExeFile,name)) return false;
    } while (Process32NextW(list.h,&e));
    return GetLastError()==ERROR_NO_MORE_FILES;
}
// Windows can signal process exit before Steam stops tracking the app.
// Read local status only. Do not change the client, cloud or registry.
enum class Activity { Unknown,Busy,Playing,Idle };
Activity activity() {
    auto read=[](const wchar_t* name) {
        DWORD v=2,n=sizeof v;
        auto error=RegGetValueW(HKEY_CURRENT_USER,LR"(Software\Valve\Steam\Apps\686060)",
                                name,RRF_RT_REG_DWORD,nullptr,&v,&n);
        return !error && n==sizeof v && v<=1?v:DWORD(2);
    };
    const auto running=read(L"Running"),updating=read(L"Updating");
    if (running>1 || updating>1 || read(L"Installed")!=1) return Activity::Unknown;
    if (updating) return Activity::Busy;
    return running?Activity::Playing:Activity::Idle;
}
struct SteamExit {
    uint64_t idle_since=0;
    bool ready(Activity state,uint64_t now) {
        if (state!=Activity::Idle) {
            idle_since=0;
            return false;
        }
        if (!idle_since || now<idle_since) idle_since=now;
        return now-idle_since>=2000;
    }
};
bool wait_for_steam(Monitor& view) {
    view.phase=4;
    SteamExit app;
    const auto end=GetTickCount64()+30000;
    while (view.running()) {
        auto now=GetTickCount64();
        if (now>=end) break;
        const auto state=activity();
        if (state==Activity::Unknown) break;
        if (app.ready(state,now)) return view.running() && idle_for_round();
        Sleep(200);
    }
    return false;
}
Notice one_round(const fs::path& root,const station_update::Index& receipt,Monitor& view,const Boot& boot) {
    check(station_update::verified(root,receipt) &&
          station_update::local(root,kStationPublicPoint).envelope==receipt.envelope &&
          idle_for_round() && activity()==Activity::Idle && view.running(),
          L"Station changed, session stopped, or Steam is not idle.");
    Handle pipe{mgmp::lab::local_pipe(endpoint_for(GetCurrentProcessId()),sizeof(Boot),sizeof(Notice))};
    check(pipe.h!=INVALID_HANDLE_VALUE,L"Cannot open local station channel.");
    const auto exe=root/L"mgmp_station.exe";
    std::wstring args=L"\""+exe.wstring()+L"\" --station-round";
    STARTUPINFOW info{sizeof(info)};
    PROCESS_INFORMATION pi{};
    check(CreateProcessW(exe.c_str(),args.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,
                         nullptr,root.c_str(),&info,&pi)!=FALSE,L"Cannot start signed station worker.");
    Handle child{pi.hProcess},thread{pi.hThread};
    const auto until=GetTickCount64()+15000;
    ULONG peer=0;
    while (!peer && WaitForSingleObject(child.h,0)==WAIT_TIMEOUT && GetTickCount64()<until) {
        if (ConnectNamedPipe(pipe.h,nullptr) || GetLastError()==ERROR_PIPE_CONNECTED) {
            check(GetNamedPipeClientProcessId(pipe.h,&peer) && peer==pi.dwProcessId,L"Unexpected station worker.");
            break;
        }
        Sleep(20);
    }
    check(peer && view.running() && send_struct(pipe.h,boot),L"Station handoff stopped.");
    bool stopping=false,ready=false;
    Notice finished{};
    for (;;) {
        if (!view.running() && !stopping) {
            send_struct(pipe.h,Notice{Note::Stop});
            stopping=true;
        }
        Notice note;
        const int state=receive(pipe.h,note);
        if (state>0) {
            if (note.kind==Note::Ready && !ready && note.value && !note.peer) {
                view.phase=1;
                ready=true;
                if (!stopping && boot.access.hosting()) line(std::to_string(note.value)+"\n");
            } else {
                check(note.kind==Note::Finished && ready && finished.kind==Note{} &&
                      (!note.value || note.value>=boot.serial),L"Invalid test completion.");
                finished=note;
                view.phase=3;
            }
            continue;
        }
        if (WaitForSingleObject(child.h,80)==WAIT_OBJECT_0) {
            // Drain the last message even if the worker exited just after our peek.
            if (finished.kind==Note{} && receive(pipe.h,note)==1 && ready && note.kind==Note::Finished)
                finished=note;
            break;
        }
    }
    DWORD exit=1;
    if (stopping) return {};
    check(GetExitCodeProcess(child.h,&exit) && !exit && ready && finished.kind==Note::Finished &&
          (!finished.value || (finished.value>=boot.serial && mgmp::steam::room::individual(finished.peer) &&
           finished.peer!=boot.self && (!boot.access.expected_peer || finished.peer==boot.access.expected_peer) &&
           (boot.access.hosting() || finished.peer==boot.access.host))),L"Round ended without verified cleanup.");
    if (boot.access.hosting()) line("closed "+std::to_string(boot.generation)+" "+std::to_string(finished.value)+"\n");
    return finished;
}

void supervise(fs::path root,station_update::Index receipt,invitation::Run& initial,uint64_t account) {
    const auto started=GetTickCount64();
    Monitor view(started,initial.host,receipt.serial);
    check(view.visible(),L"Continuous session requires a visible stop window and a live driver.");
    auto original=campaigns();
    auto base=folder(FOLDERID_LocalAppData)/L"mgmp-lab";
    fs::create_directories(base);
    plain(base);
    Boot boot;
    boot.started=started;
    boot.self=account;
    boot.access=initial.auth;
    boot.access.expires=started+Cycle::max_age;
    boot.generation=1;
    while (view.running()) {
        boot.serial=receipt.serial;
        rotate(boot,initial,receipt.commit);
        Installation kit{root,installed_game()};
        check(boot.valid(GetTickCount64(),std::stoull(kit.user_slot().parent_path().filename().wstring()),
                         receipt.serial) && campaigns()==original,L"Account or original campaign changed.");
        view.generation=boot.generation;
        view.serial=boot.serial;
        view.phase=0;
        auto next=one_round(root,receipt,view,boot);
        game_closed();
        check(campaigns()==original,L"Campaign check failed. Keep all local files.");
        if (!next.value || !view.running()) break;
        if (!wait_for_steam(view)) {
            if (!view.running()) break;
            throw L"Steam did not confirm a clean idle interval. No new game was launched.";
        }
        boot.access.expected_peer=next.peer;
        boot.previous_clean=1;
        ++boot.generation;
        if (next.value!=receipt.serial) {
            view.phase=2;
            root=base/(L"kit-"+invitation::hex(invitation::random()).substr(0,16));
            receipt=station_update::provision(root,receipt.serial,next.value,kStationPublicPoint,
                        station_update::fetch,[&] {return view.running() && idle_for_round();});
        }
    }
    SecureZeroMemory(&boot,sizeof boot);
}
bool self_test() {
    SteamExit idle;
    for (auto state:{Activity::Playing,Activity::Busy,Activity::Unknown}) {
        if (idle.ready(state,1000) || idle.ready(Activity::Idle,2000) ||
            idle.ready(Activity::Idle,3999) || idle.ready(state,4000) ||
            idle.ready(Activity::Idle,7000) || !idle.ready(Activity::Idle,9000) ||
            idle.ready(Activity::Idle,8000)) return false;
    }
    const auto h=mgmp::steam::room::kIndividual+317;
    const auto now=GetTickCount64();
    invitation::Run initial;
    initial.host=true;
    initial.key=std::string(32,'a');
    initial.auth={h,invitation::random(),{}};
    const std::string version(40,'a');
    Boot b;
    b.started=now; b.serial=7; b.generation=1; b.self=h;
    b.access=initial.auth; b.access.expires=now+Cycle::max_age;
    rotate(b,initial,version);
    if (!b.valid(now,h,7) || b.valid(now,h+1,7) || b.valid(now,h,8) || b.valid(now+Cycle::max_age,h,7) ||
        std::string(b.local,32)!="f117fe9add5b3fcf4111ef22a619fb9a" || b.access.ticket!=initial.auth.ticket) return false;
    auto one=b;
    ++b.generation;
    rotate(b,initial,version);
    if (b.valid(now,h,7)) return false;
    b.previous_clean=1; b.access.expected_peer=h+1;
    if (!b.valid(now,h,7) || b.access.ticket==one.access.ticket ||
        !std::memcmp(one.local,b.local,32)) return false;
    auto guest=b;
    guest.access.expected_peer=h; guest.self=h+1;
    initial.host=false; initial.key=std::string(32,'b');
    rotate(guest,initial,version);
    if (guest.access.ticket!=b.access.ticket || !guest.valid(now,h+1,7) ||
        !std::memcmp(guest.local,b.local,32)) return false;
    rotate(guest,initial,std::string(40,'b'));
    if (guest.access.ticket==b.access.ticket) return false;
    guest.serial=8;
    rotate(guest,initial,version);
    if (guest.access.ticket==b.access.ticket) return false;
    guest.access.expected_peer=h+2;
    if (guest.valid(now,h+1,8)) return false;
    auto invalid=b;
    invalid.local[13]=' ';
    if (invalid.valid(now,h,7)) return false;
    invalid=b;
    invalid.access.expires++;
    if (invalid.valid(now,h,7)) return false;
    invalid=b;
    invalid.magic++;
    if (invalid.valid(now,h,7)) return false;
    const auto self=GetCurrentProcessId();
    const auto name=endpoint_for(self);
    Handle server{mgmp::lab::local_pipe(name,sizeof(Boot),sizeof(Notice))};
    if (server.h==INVALID_HANDLE_VALUE) return false;
    Handle duplicate{mgmp::lab::local_pipe(name,sizeof(Boot),sizeof(Notice))};
    if (duplicate.h!=INVALID_HANDLE_VALUE) return false;
    Handle client{CreateFileW(name.c_str(),GENERIC_READ|FILE_WRITE_DATA,0,nullptr,OPEN_EXISTING,
                              SECURITY_SQOS_PRESENT|SECURITY_ANONYMOUS,nullptr)};
    ULONG sender=0,worker=0;
    if (client.h==INVALID_HANDLE_VALUE ||
        !GetNamedPipeServerProcessId(client.h,&sender) || sender!=self ||
        !GetNamedPipeClientProcessId(server.h,&worker) || worker!=self) return false;
    Boot seen;
    Notice status;
    return receive(client.h,seen)==0 && send_struct(server.h,b) && receive(client.h,seen)==1 &&
           seen.valid(now,h,7) && !std::memcmp(seen.local,b.local,32) &&
           send_struct(client.h,Notice{Note::Finished,8,h+1}) && receive(server.h,status)==1 &&
           status.kind==Note::Finished && status.value==8 && status.peer==h+1 &&
           send_struct(server.h,Notice{Note::Stop}) && receive(client.h,status)==1 && status.kind==Note::Stop;
}
} // namespace attended
