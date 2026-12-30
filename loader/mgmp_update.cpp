// Only the standalone loader performs HTTPS requests, before launching the game.
#include "mgmp_update.h"
#include "mgmp_update_key.h"
#include "mgmp_build.h"
#include <windows.h>
#include <winhttp.h>
#include <bcrypt.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <fstream>
#include <array>
#include <stdexcept>
#include "json.hpp"

namespace mgmp_update {
namespace fs=std::filesystem;
using json=nlohmann::json;
namespace {
constexpr size_t max_package=64*1024*1024;
void require(bool ok,const char* reason) {
    if (!ok) throw std::runtime_error(reason);
}
std::string decode(const std::string& s,size_t count) {
    require(s.size()==count*2,"invalid digest length");
    auto digit=[](char c) {
        if (c>='0' && c<='9') return c-'0';
        if (c>='a' && c<='f') return c-'a'+10;
        throw std::runtime_error("invalid hexadecimal value");
    };
    std::string bytes;
    for (size_t i=0;i<s.size();i+=2) bytes.push_back(char(digit(s[i])*16+digit(s[i+1])));
    return bytes;
}
std::string digest(const std::string& s) {
    std::string out(32,0);
    require(BCryptHash(BCRYPT_SHA256_ALG_HANDLE,nullptr,0,(PUCHAR)s.data(),ULONG(s.size()),
                       (PUCHAR)out.data(),32)==0,"SHA-256 unavailable");
    return out;
}
bool authentic(const std::string& payload,const std::string& sig,const std::string& point) {
    auto hash=digest(payload);
    BCRYPT_ECCKEY_BLOB header{BCRYPT_ECDSA_PUBLIC_P256_MAGIC,32};
    std::string blob(reinterpret_cast<char*>(&header),sizeof(header));
    blob+=point;
    BCRYPT_KEY_HANDLE key=nullptr;
    if (BCryptImportKeyPair(BCRYPT_ECDSA_P256_ALG_HANDLE,nullptr,BCRYPT_ECCPUBLIC_BLOB,&key,
                            (PUCHAR)blob.data(),ULONG(blob.size()),0)!=0) return false;
    const bool ok=BCryptVerifySignature(key,nullptr,(PUCHAR)hash.data(),32,(PUCHAR)sig.data(),64,0)==0;
    BCryptDestroyKey(key);
    return ok;
}
struct Internet {
    HINTERNET handle;
    ~Internet(){if(handle) WinHttpCloseHandle(handle);}
};
std::string fetch(const std::string& path,size_t limit) {
    const bool check=limit<=8192;
    Internet app{WinHttpOpen(L"mgmp updater/1",WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                             WINHTTP_NO_PROXY_NAME,WINHTTP_NO_PROXY_BYPASS,0)};
    const int ms=check?1800:12000;
    require(app.handle && WinHttpSetTimeouts(app.handle,ms,ms,ms,ms),"HTTPS unavailable");
    Internet server{WinHttpConnect(app.handle,L"raw.githubusercontent.com",INTERNET_DEFAULT_HTTPS_PORT,0)};
    require(server.handle!=nullptr,"cannot connect to GitHub");
    const auto url=L"/XiGuang/mgmp/"+std::wstring(path.begin(),path.end());
    Internet req{WinHttpOpenRequest(server.handle,L"GET",url.c_str(),nullptr,WINHTTP_NO_REFERER,
                                    WINHTTP_DEFAULT_ACCEPT_TYPES,WINHTTP_FLAG_SECURE|WINHTTP_FLAG_REFRESH)};
    DWORD policy=WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    if (!req.handle || !WinHttpSetOption(req.handle,WINHTTP_OPTION_REDIRECT_POLICY,&policy,sizeof(policy)) ||
        !WinHttpSendRequest(req.handle,WINHTTP_NO_ADDITIONAL_HEADERS,0,nullptr,0,0,0) ||
        !WinHttpReceiveResponse(req.handle,nullptr))
        throw std::runtime_error("GitHub unavailable, WinHTTP "+std::to_string(GetLastError()));
    DWORD status=0,n=sizeof(status);
    if (!WinHttpQueryHeaders(req.handle,WINHTTP_QUERY_STATUS_CODE|WINHTTP_QUERY_FLAG_NUMBER,
            nullptr,&status,&n,nullptr) || status!=200)
        throw std::runtime_error("GitHub HTTP "+std::to_string(status));
    std::string data;
    const auto end=GetTickCount64()+(check?3500:120000);
    for (;;) {
        char buf[32768];
        DWORD read=0;
        require(GetTickCount64()<end && WinHttpReadData(req.handle,buf,sizeof(buf),&read),
                "download interrupted");
        if (!read) break;
        require(data.size()+read<=limit,"oversized download");
        data.append(buf,read);
    }
    return data;
}
bool game_running() {
    HANDLE list=CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0);
    if (list==INVALID_HANDLE_VALUE) return true;
    PROCESSENTRY32W p{};p.dwSize=sizeof(p);
    bool busy=true;
    if (Process32FirstW(list,&p)) {
        do {
            if (!_wcsicmp(p.szExeFile,L"Mewgenics.exe")) { CloseHandle(list); return true; }
        } while (Process32NextW(list,&p));
        busy=GetLastError()!=ERROR_NO_MORE_FILES;
    }
    CloseHandle(list);
    return busy;
}
void unpack(const fs::path& stage) {
    wchar_t system[MAX_PATH]{};
    const UINT len=GetSystemDirectoryW(system,MAX_PATH);
    require(len && len<MAX_PATH,"Windows directory unavailable");
    auto tar=fs::path(system)/L"tar.exe";
    STARTUPINFOW si{};si.cb=sizeof(si);
    PROCESS_INFORMATION pi{};
    wchar_t args[]=L"tar.exe -xf package.zip --strip-components 1 -C new";
    require(CreateProcessW(tar.c_str(),args,nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,
                           stage.c_str(),&si,&pi)!=0,"Windows tar.exe unavailable");
    DWORD code=1;
    CloseHandle(pi.hThread);
    if (WaitForSingleObject(pi.hProcess,60000)==WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess,&code);
    CloseHandle(pi.hProcess);
    require(code==0,"could not extract verified archive");
}
unsigned file_version(const fs::path& path) {
    DWORD unused=0;
    std::string buf(GetFileVersionInfoSizeW(path.c_str(),&unused),0);
    VS_FIXEDFILEINFO* info=nullptr;
    UINT size=0;
    require(!buf.empty() && GetFileVersionInfoW(path.c_str(),0,DWORD(buf.size()),buf.data()) &&
            VerQueryValueW(buf.data(),L"\\",reinterpret_cast<void**>(&info),&size) &&
            size>=sizeof(*info) && info->dwSignature==VS_FFI_SIGNATURE,"invalid binary version");
    return (unsigned(LOWORD(info->dwFileVersionMS))<<16)|HIWORD(info->dwFileVersionLS);
}
}
unsigned version(const std::string& tag) {
    size_t pos=1;
    auto number=[&](){
        unsigned value=0;
        require(pos<tag.size() && tag[pos]!='0',"invalid version");
        while(pos<tag.size() && tag[pos]>='0' && tag[pos]<='9') {
            value=value*10+tag[pos++]-'0';
            require(value<=65535,"version overflow");
        }
        require(value>0,"empty version");
        return value;
    };
    require(!tag.empty() && tag[0]=='P',"invalid release");
    const auto protocol=number();
    require(tag.compare(pos,2,"-R")==0,"invalid revision");
    pos+=2;
    const auto revision=number();
    require(pos==tag.size(),"invalid suffix");
    return protocol<<16|revision;
}
Release parse(const std::string& manifest,bool lab,const std::string& public_key) {
    auto envelope=json::parse(manifest);
    const auto body=envelope.at("payload").get<std::string>();
    require(authentic(body,decode(envelope.at("signature").get<std::string>(),64),decode(public_key,64)),
            "untrusted release signature");
    const auto doc=json::parse(body);
    require(doc.at("format")==1,"unsupported manifest");
    const auto& pkg=doc.at(lab?"lab":"slot");
    Release result{doc.at("tag").get<std::string>(),pkg.at("sha256").get<std::string>(),pkg.at("size").get<size_t>()};
    version(result.tag);
    decode(result.hash,32);
    require(result.size && result.size<=max_package,"invalid archive size");
    return result;
}
void verify(const Release& release,const std::string& bytes) {
    require(bytes.size()==release.size && digest(bytes)==decode(release.hash,32),"archive verification failed");
}

void install(const fs::path& root,const fs::path& stage,const Release& release,const std::string& bytes) {
    verify(release,bytes);
    require(!game_running(),"close Mewgenics before updating");
    require(fs::create_directory(stage),"backup already exists");
    const auto fresh=stage/L"new",old=stage/L"old";
    fs::create_directory(fresh);
    fs::create_directory(old);
    {
        std::ofstream out(stage/L"package.zip",std::ios::binary);
        out.write(bytes.data(),bytes.size());out.close();
        require(bool(out),"cannot save package");
    }
    unpack(stage);
    // Move only distribution files. Keep local settings, lab, saves and logs
    // in place. The old executable can be renamed while still running.
    const fs::path files[]={L"source",L"LICENSE",L"README.md",L"STEAM.zh-CN.md",L"先读我.txt",
                           L"SHA256SUMS.txt",L"mgmp_preflight.exe",L"mgmp.dll",L"mgmp_loader.exe"};
    for (const auto& file:files) {
        const auto p=fresh/file;
        require(file==L"source"?fs::is_directory(p):fs::is_regular_file(p),"incomplete release");
        if (file.extension()==L".exe" || file.extension()==L".dll")
            require(file_version(p)==version(release.tag),"mixed binary versions");
    }
    require(!game_running(),"game started during update");
    size_t done=0;
    try {
        for (const auto& file:files) {
            if (fs::exists(root/file)) fs::rename(root/file,old/file);
            ++done;
            fs::rename(fresh/file,root/file);
        }
    } catch (...) {
        bool ok=true;
        while (done) {
            const auto& file=files[--done];
            std::error_code ec;
            if (fs::exists(root/file,ec)) fs::rename(root/file,fresh/file,ec);
            if (ec) ok=false;
            if (fs::exists(old/file,ec)) fs::rename(old/file,root/file,ec);
            if (ec) ok=false;
        }
        require(ok,"rollback incomplete, restore from backup");
        throw;
    }
    std::error_code ec;
    fs::remove(stage/L"package.zip",ec);
    fs::remove(fresh/L"mgmp.json",ec);
    fs::remove(fresh/L"mgmp-update.enabled",ec);
    fs::remove(fresh,ec);
}
int run(const fs::path& root,Mode mode) {
    bool installing=false;
    const bool automatic=mode==Mode::Startup;
    try {
        if (automatic && !fs::is_regular_file(root/L"mgmp-update.enabled")) return -1;
        std::ifstream config(root/L"mgmp.json");
        const auto settings=json::parse(config,nullptr,true,true);
        const bool lab=settings.value("debug",json::object()).value("test_copy",false);
        const auto release=parse(fetch("mgmp-updates/latest.json",8192),lab,kUpdateKey);
        const bool newer=version(release.tag)>version(mgmp::kBuildLabel);
        wprintf(L"[mgmp] %hs -> %hs (%hs)%ls\n",mgmp::kBuildLabel,release.tag.c_str(),lab?"lab":"slot",
                newer?L" update available":L" up to date");
        if (mode==Mode::Check) return 0;
        if (!newer) {
            if (!automatic) MessageBoxW(nullptr,L"已是最新版本。",L"mgmp",MB_OK);
            return automatic?-1:0;
        }
        wchar_t question[512]{};
        swprintf_s(question,L"发现新版本 %hs（当前 %hs）。\n\n现在下载并安装吗？将保留配置、存档和旧版备份。"
                   L"\n%ls",release.tag.c_str(),mgmp::kBuildLabel,
                   automatic?L"选「否」继续使用当前版本。":L"选「否」退出。");
        if (MessageBoxW(nullptr,question,L"mgmp · GitHub 更新",MB_YESNO|MB_ICONQUESTION)!=IDYES)
            return automatic?-1:0;
        installing=true;
        require(!game_running(),"close Mewgenics before updating");
        wprintf(L"[mgmp] Downloading %hs (%zu bytes)...\n",release.tag.c_str(),release.size);
        const auto bytes=fetch(release.tag+(lab?"/mgmp-lab-win64.zip":"/mgmp-slot-win64.zip"),release.size);
        // Serialize installers, and reject a stale prompt from another loader.
        struct Guard { HANDLE h; ~Guard(){if(h!=INVALID_HANDLE_VALUE) CloseHandle(h);} };
        Guard lock{CreateFileW((root/L"mgmp-update.lock").c_str(),GENERIC_WRITE|DELETE,0,nullptr,
                               CREATE_NEW,FILE_ATTRIBUTE_TEMPORARY|FILE_FLAG_DELETE_ON_CLOSE,nullptr)};
        require(lock.h!=INVALID_HANDLE_VALUE,"directory is read-only or another installer is active");
        require(file_version(root/L"mgmp_loader.exe")==version(mgmp::kBuildLabel),"loader changed");
        auto stage=root/(L"mgmp-backup-"+std::to_wstring(GetTickCount64()));
        install(root,stage,release,bytes);
        if (automatic) {
            const auto result=ShellExecuteW(nullptr,L"open",(root/L"mgmp_loader.exe").c_str(),L"--no-update",
                                            root.c_str(),SW_SHOWNORMAL);
            if (INT_PTR(result)>32) return 0;
        }
        MessageBoxW(nullptr,L"更新完成。请启动 mgmp_loader.exe。",L"mgmp",MB_OK);
        return 0;
    } catch(const std::exception& e) {
        fwprintf(stderr,L"[mgmp] Update failed: %hs\n",e.what());
        if (automatic && !installing) return -1;
        if (mode!=Mode::Check) {
            wchar_t error[768]{};
            _snwprintf_s(error,_TRUNCATE,L"%ls\n%.400hs",installing?
                L"更新未完成，请关闭游戏后重试。若文件缺失，请查看 mgmp-backup 目录中的 old 文件夹。":
                L"未能检查更新，请检查 GitHub 网络连接。",e.what());
            MessageBoxW(nullptr,error,L"mgmp",MB_OK|MB_ICONWARNING);
        }
        return 1;
    }
}
}
