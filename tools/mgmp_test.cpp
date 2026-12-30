// Opt-in station launcher, separate from the loader's release channel.
#include "mgmp_station_update.h"
#include "mgmp_station_key.h"
#include "mgmp_build.h"
#include <windows.h>
#include <tlhelp32.h>
#include <winhttp.h>
#include <stdexcept>

namespace {
using namespace station_update;
constexpr wchar_t title[]=L"mgmp P57-R1 · 双机测试版";
constexpr char index_path[]="test/p57-live-inspect/tests/kits/p57-r1-lab.json";
struct Handle {
    HANDLE h;
    ~Handle() { if (h && h!=INVALID_HANDLE_VALUE) CloseHandle(h); }
};
struct Http {
    HINTERNET h;
    ~Http(){if (h) WinHttpCloseHandle(h);}
};
bool idle() {
    Handle list{CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0)};
    if (list.h==INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W entry{sizeof(entry)};
    if (!Process32FirstW(list.h,&entry)) return false;
    do {
        for (auto name:{L"Mewgenics.exe",L"mgmp_station.exe",L"mgmp_preflight.exe",L"mgmp_loader.exe"})
            if (!_wcsicmp(entry.szExeFile,name)) return false;
    } while (Process32NextW(list.h,&entry));
    return GetLastError()==ERROR_NO_MORE_FILES;
}

std::string request(const std::string& path,size_t limit,bool api) {
    Http app{WinHttpOpen(L"mgmp " MGMP_BUILD_LABEL L" station/1",WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                         WINHTTP_NO_PROXY_NAME,WINHTTP_NO_PROXY_BYPASS,0)};
    require(app.h && WinHttpSetTimeouts(app.h,10000,15000,15000,20000),"https_unavailable");
    Http server{WinHttpConnect(app.h,api?L"api.github.com":L"raw.githubusercontent.com",
                               INTERNET_DEFAULT_HTTPS_PORT,0)};
    require(server.h!=nullptr,"github_unavailable");
    // Two fixed origins. A new archive always comes from the signed commit.
    const std::wstring resource(path.begin(),path.end());
    const auto url=!api?L"/XiGuang/mgmp/"+resource:path==index_path?
        L"/repos/XiGuang/mgmp/contents/tests/kits/p57-r1-lab.json?ref=test%2Fp57-live-inspect":
        L"/repos/XiGuang/mgmp/contents/tests/kits/p57-r1-lab.zip?ref="+resource.substr(0,40);
    const wchar_t* types[]={L"application/vnd.github.raw+json",nullptr};
    Http req{WinHttpOpenRequest(server.h,L"GET",url.c_str(),nullptr,WINHTTP_NO_REFERER,
                                api?types:WINHTTP_DEFAULT_ACCEPT_TYPES,WINHTTP_FLAG_SECURE|WINHTTP_FLAG_REFRESH)};
    DWORD policy=WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    DWORD disable=WINHTTP_DISABLE_COOKIES|WINHTTP_DISABLE_AUTHENTICATION;
    require(req.h && WinHttpSetOption(req.h,WINHTTP_OPTION_REDIRECT_POLICY,&policy,sizeof(policy)) &&
            WinHttpSetOption(req.h,WINHTTP_OPTION_DISABLE_FEATURE,&disable,sizeof(disable)) &&
            WinHttpSendRequest(req.h,WINHTTP_NO_ADDITIONAL_HEADERS,0,nullptr,0,0,0) &&
            WinHttpReceiveResponse(req.h,nullptr),"github_unavailable");
    DWORD status=0,size=sizeof(status);
    require(WinHttpQueryHeaders(req.h,WINHTTP_QUERY_STATUS_CODE|WINHTTP_QUERY_FLAG_NUMBER,nullptr,
                                &status,&size,nullptr) && status==200,"github_http_error");
    std::string data;
    auto end=GetTickCount64()+(limit==max_index?20000:120000);
    for (;;) {
        char buf[32768];
        DWORD count=0;
        require(GetTickCount64()<end && WinHttpReadData(req.h,buf,sizeof(buf),&count),"download_interrupted");
        if (!count) break;
        require(count<=limit-data.size(),"oversized_download");
        data.append(buf,count);
    }
    return data;
}

std::string fetch(const std::string& path,size_t limit) {
    try { return request(path,limit,false); }
    catch (const std::runtime_error& e) {
        if (std::string(e.what())=="oversized_download") throw;
        return request(path,limit,true);
    }
}

void run_station(const fs::path& root,const Index& expected) {
    require(verified(root,expected) && idle(),"station_changed_or_running");
    auto exe=root/L"mgmp_station.exe";
    std::wstring line=L"\""+exe.wstring()+L"\"";
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    require(CreateProcessW(exe.c_str(),line.data(),nullptr,nullptr,FALSE,0,
                           nullptr,root.c_str(),&si,&pi)!=0,"station_launch_failed");
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
}
}

int WINAPI wWinMain(HINSTANCE,HINSTANCE,wchar_t* args,int) {
    using namespace station_update;
    const bool check=!wcscmp(args,L"--check"),only=!wcscmp(args,L"--update-only");
    if (*args && !check && !only) return 2;
    try {
        Handle lock{CreateMutexW(nullptr,TRUE,L"Local\\mgmp-test-p57-station-refresh-v1")};
        require(lock.h && GetLastError()!=ERROR_ALREADY_EXISTS && idle(),"close_game_and_station");
        wchar_t exe[MAX_PATH]{};
        const auto n=GetModuleFileNameW(nullptr,exe,MAX_PATH);
        require(n && n<MAX_PATH,"station_path");
        const auto root=fs::path(exe).parent_path();
        std::string body;
        try {
            body=fetch(index_path,max_index);
        } catch (const std::runtime_error& e) {
            if (only || check || std::string(e.what())=="oversized_download") throw;
            // No automatic downgrade. Offer offline only when every installed
            // byte still agrees with the last signed installation receipt.
            if (!fs::exists(root/marker)) throw;
            auto old=local(root,kStationPublicPoint);
            require(verified(root,old),"offline_verification_failed");
            const auto prompt=L"无法连接更新源。上次验证的版本为 #"+std::to_wstring(old.serial)+
                L"。\n请先确认两端版本相同。是否离线使用这个版本？";
            if (MessageBoxW(nullptr,prompt.c_str(),title,MB_YESNO|MB_DEFBUTTON2|MB_ICONWARNING)==IDYES)
                run_station(root,old);
            return 0;
        }
        const auto index=parse(body,kStationPublicPoint);
        const auto outcome=refresh(root,index,kStationPublicPoint,check,fetch,idle);
        if (check) return outcome==Outcome::Available?3:0;
        if (!only) run_station(root,index);
        return 0;
    } catch (const std::exception& e) {
        if (!check && !only) {
            // Do not echo untrusted JSON, response data or local paths.
            std::string reason=e.what();
            if (reason.size()>60 || reason.find_first_not_of("abcdefghijklmnopqrstuvwxyz_ -256")!=reason.npos)
                reason="verification_or_file_error";
            auto msg=std::wstring(L"测试版更新已停止，未启动游戏。\n")+
                std::wstring(reason.begin(),reason.end())+
                L"\n请关闭游戏、预检和监测窗口，检查网络及测试目录后再试。";
            MessageBoxW(nullptr,msg.c_str(),title,MB_ICONWARNING);
        }
        return 1;
    } catch (...) { return 1; }
}
