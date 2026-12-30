// Fixed HTTPS sources shared by the startup updater and the attended station.
#include "mgmp_station_update.h"
#include "mgmp_build.h"
#include <windows.h>
#include <winhttp.h>
#include <stdexcept>

namespace station_update {
namespace {
struct Http {
    HINTERNET h;
    ~Http(){if (h) WinHttpCloseHandle(h);}
};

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

}
std::string fetch(const std::string& path,size_t limit) {
    try { return request(path,limit,false); }
    catch (const std::runtime_error& e) {
        if (std::string(e.what())=="oversized_download") throw;
        return request(path,limit,true);
    }
}
} // namespace station_update
