// Included only in the paired diagnostic station. A one-use invitation is
// explicitly copied by the host and confirmed on the other workstation.
namespace invitation {
using namespace mgmp::pair;
Secret random() {
    Secret bytes{};
    check(BCryptGenRandom(nullptr,reinterpret_cast<BYTE*>(bytes.data()),sizeof bytes,
                          BCRYPT_USE_SYSTEM_PREFERRED_RNG)==0 && bytes[0] && bytes[1],
          L"Random generation failed.");
    return bytes;
}
std::wstring hex(const Secret& a) {
    wchar_t text[33]{};
    swprintf_s(text,L"%016llx%016llx",a[0],a[1]);
    return text;
}
std::wstring prefix(uint64_t serial) {
    return L"MGMP-P57-PAIR-"+std::to_wstring(serial)+L"-";
}
std::wstring encode(uint64_t serial,const Access& a,bool continuous=false) {
    wchar_t user[9]{};
    swprintf_s(user,L"%08x",uint32_t(a.host));
    return prefix(serial)+(continuous?L"C-":L"")+user+hex(a.ticket);
}
bool decode(const std::wstring& s,uint64_t serial,uint64_t self,Access& result,bool continuous=false) {
    const auto tag=prefix(serial)+(continuous?L"C-":L"");
    if (s.size()!=tag.size()+40 || s.compare(0,tag.size(),tag)!=0 ||
        s.find_first_not_of(L"0123456789abcdef",tag.size())!=s.npos) return false;
    auto read=[&](int begin,int size) {return std::stoull(s.substr(tag.size()+begin,size),nullptr,16);};
    Access a{mgmp::steam::room::kIndividual+read(0,8),{read(8,16),read(24,16)},{}};
    if (!mgmp::steam::room::individual(a.host) || a.host==self || !a.ticket[0] || !a.ticket[1]) return false;
    a.guest=random();
    result=a;
    return true;
}
std::wstring check_code(const std::wstring& text) {
    Bytes ascii;
    for (auto c:text) {
        check(c<=127,L"Invalid invitation character.");
        ascii.push_back(static_cast<unsigned char>(c));
    }
    return sha(ascii).substr(0,8);
}
bool self_test() {
    constexpr auto user=mgmp::steam::room::kIndividual+222;
    Access a{user,random(),{}},b{};
    const auto both=encode(23,a,true);
    if (!decode(both,23,user+1,b,true) || decode(both,23,user+1,b) ||
        decode(encode(23,a),23,user+1,b,true)) return false;
    auto s=encode(23,a);
    return decode(s,23,user+1,b) && b.host==user && !b.hosting() && b.ticket==a.ticket &&
        !decode(s,22,user+1,b) && !decode(s,23,user,b) && !decode(s+L" ",23,user+1,b) &&
        !decode(s.substr(1),23,user+1,b) && !decode(prefix(23)+std::wstring(40,L'0'),23,user+1,b) &&
        !decode(prefix(23)+std::wstring(40,L'g'),23,user+1,b);
}

struct Clipboard {
    HWND owner=CreateWindowExW(0,L"STATIC",L"",0,0,0,0,0,HWND_MESSAGE,nullptr,nullptr,nullptr);
    bool acquired=owner && OpenClipboard(owner);
    ~Clipboard() {if (acquired) CloseClipboard();if (owner) DestroyWindow(owner);}
    bool put(UINT type,const void* data,size_t size) {
        auto block=GlobalAlloc(GMEM_MOVEABLE,size);
        if (!block || !type) {if (block) GlobalFree(block);return false;}
        auto p=GlobalLock(block);
        if (p) {
            std::memcpy(p,data,size);
            GlobalUnlock(block);
            if (SetClipboardData(type,block)) return true;
        }
        GlobalFree(block);
        return false;
    }
    bool copy(const std::wstring& s) {
        const DWORD off=0;
        return acquired && EmptyClipboard() &&
            put(RegisterClipboardFormatW(L"CanIncludeInClipboardHistory"),&off,sizeof off) &&
            put(RegisterClipboardFormatW(L"CanUploadToCloudClipboard"),&off,sizeof off) &&
            put(CF_UNICODETEXT,s.c_str(),(s.size()+1)*sizeof(wchar_t));
    }
    std::wstring read() {
        if (!acquired || !IsClipboardFormatAvailable(CF_UNICODETEXT)) return {};
        auto block=GetClipboardData(CF_UNICODETEXT);
        if (!block || GlobalSize(block)>512) return {};
        const auto max=GlobalSize(block)/sizeof(wchar_t);
        auto* p=static_cast<const wchar_t*>(GlobalLock(block));
        if (!p) return {};
        auto n=wcsnlen_s(p,max);
        std::wstring result;
        if (n<max && n>14 && !wcsncmp(p,L"MGMP-P57-PAIR-",14)) result.assign(p,n);
        GlobalUnlock(block);
        return result;
    }
};

struct Run {
    Access auth{};
    bool active=false,host=false,continuous=false;
    std::string key;
    std::wstring invitation;
    fs::path profile_file;
    Bytes expected;
    DWORD clipboard=0;
    void clear_clipboard() {
        if (!clipboard || clipboard!=GetClipboardSequenceNumber()) return;
        Clipboard c;
        if (c.read()==invitation && clipboard==GetClipboardSequenceNumber()) EmptyClipboard();
        clipboard=0;
    }
    void remove_profile() {
        if (profile_file.empty()) return;
        plain(profile_file.parent_path());
        plain(profile_file);
        check(fs::is_regular_file(profile_file) && fs::hard_link_count(profile_file)==1 &&
              bytes(profile_file)==expected && fs::remove(profile_file),L"Private lab profile changed.");
        profile_file.clear();
        SecureZeroMemory(expected.data(),expected.size());
    }
    ~Run() {
        if (!active) return;
        try {remove_profile();} catch (...) {}
        try {clear_clipboard();} catch (...) {}
        SetEnvironmentVariableW(L"MGMP_LAB_KEY",nullptr);
        SecureZeroMemory(&auth,sizeof auth);
        SecureZeroMemory(key.data(),key.size());
    }
    bool choose(bool hosting,uint64_t serial,uint64_t self,bool keep=false) {
        host=hosting;
        continuous=hosting && keep;
        if (!hosting) {
            int choice=MessageBoxW(nullptr,
                L"是否仅在本次启动作为配对客机？\n\n是　从剪贴板读取开发机的一次性邀请，允许受限游戏命令并回传脱敏诊断。"
                L"\n否　只读测试，不接收配对命令。\n取消　退出。",title,
                MB_YESNOCANCEL|MB_DEFBUTTON2|MB_ICONQUESTION|MB_SETFOREGROUND);
            if (choice!=IDYES) return choice==IDNO;
        }
        active=true;
        if (host) {
            char secret[33]{};
            check(GetEnvironmentVariableA("MGMP_LAB_KEY",secret,sizeof secret)==32 &&
                  strspn(secret,"0123456789abcdef")==32 && strspn(secret,"0")!=32 &&
                  SetEnvironmentVariableA("MGMP_LAB_KEY",nullptr),L"Start the host with the test driver.");
            key.assign(secret,32);
            SecureZeroMemory(secret,sizeof secret);
            auth={self,random(),{}};
            invitation=encode(serial,auth,continuous);
        } else {
            const auto bytes=hex(random());
            for (auto c:bytes) key.push_back(static_cast<char>(c));
            for (;;) {
                invitation=Clipboard{}.read();
                continuous=invitation.rfind(prefix(serial)+L"C-",0)==0;
                if (decode(invitation,serial,self,auth,continuous)) break;
                if (MessageBoxW(nullptr,L"未找到同版本的有效配对邀请。请在开发机复制邀请并同步剪贴板。",
                    title,MB_RETRYCANCEL|MB_ICONWARNING|MB_SETFOREGROUND)!=IDRETRY) return false;
            }
            clipboard=GetClipboardSequenceNumber();
        }
        return true;
    }
    void prepare(Installation& kit) {
        if (!active) return;
        auto parent=folder(FOLDERID_LocalAppData)/L"mgmp-lab";
        fs::create_directories(parent);
        plain(parent);
        const auto dir=parent/(L"pair-"+hex(random()).substr(0,16));
        check(fs::create_directory(dir),L"Cannot create private deployment.");
        plain(dir);
        for (auto name:{L"mgmp.dll",L"mgmp_loader.exe"})
            check(fs::copy_file(kit.here/name,dir/name),L"Cannot deploy paired lab.");
        kit.here=dir;
        kit.expected["debug"]["live_control"]=true;
        kit.expected["debug"]["control_key"]=key;
        kit.expected["debug"]["pair_station"]=GetCurrentProcessId();
        auto raw=kit.expected.dump();
        expected.assign(raw.begin(),raw.end());
        create_private(dir/L"mgmp.json",expected);
        profile_file=dir/L"mgmp.json";
        kit.inspect();
    }
    std::wstring prompt() const {
        if (!active) return L"";
        auto label=host?L"\n配对房主":L"\n配对客机";
        if (continuous) return std::wstring(label)+L"　核对码 "+check_code(invitation)+
            L"\n\n确认本次连续测试？最长 90 分钟，需有人值守。"
            L"\n仅接受本次配对端的固定指令，回传脱敏诊断。"
            L"\n允许正常关闭测试游戏、更新签名测试版、重新"
            L"\n预检并重启隔离副本。可以在工作站随时结束。"
            L"\n若核对码不一致或不信任对方，请选否。";
        return std::wstring(label)+L"　核对码 "+check_code(invitation)+
            L"\n仅在两端核对码一致且信任对方时点是。\n允许本轮的受限游戏命令与脱敏诊断。";
    }
    void start(DWORD pid,bool resumed=false) {
        remove_profile();
        check(SetEnvironmentVariableA("MGMP_LAB_KEY",key.c_str())!=FALSE,L"Local key unavailable.");
        if (host && !resumed) {
            auto msg=L"PID、DLL、只读主菜单均已验证。\n核对码 "+check_code(invitation)+
                L"\n\n复制一次性邀请到剪贴板？请在五分钟内启动可信客机。\n不要把邀请粘贴到聊天、命令行或日志。";
            check(MessageBoxW(nullptr,msg.c_str(),title,MB_YESNO|MB_DEFBUTTON2|MB_SETFOREGROUND)==IDYES,
                  L"未复制邀请，请正常关闭测试游戏。");
            check(Clipboard{}.copy(invitation),L"Cannot copy invitation. Close the test game normally.");
            clipboard=GetClipboardSequenceNumber();
        }
        check(lab_rpc::start(pid,auth),L"配对服务未启动，请正常关闭测试游戏。");
        SecureZeroMemory(&auth,sizeof auth);
        if (host && !continuous) {
            const auto pipe=GetStdHandle(STD_OUTPUT_HANDLE);
            const auto line=std::to_string(pid)+"\n";
            DWORD n=0;
            check(pipe && GetFileType(pipe)==FILE_TYPE_PIPE &&
                  WriteFile(pipe,line.data(),DWORD(line.size()),&n,nullptr) && n==line.size(),
                  L"Test driver unavailable. Close the test game normally.");
        }
    }
};
} // namespace invitation
