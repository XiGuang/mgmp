// The observer endpoint is strictly outbound. Query selection and JSON
// filtering happen here, with no command channel into the game.
#include "mgmp_ctl.h"
#include "mgmp_inspect_wire.h"
#include <charconv>

namespace ctl {
namespace {
using namespace mgmp::inspect;

unsigned discover() {
    WIN32_FIND_DATAW entry{};
    const auto pattern=std::wstring(prefix)+L"*";
    HANDLE it=FindFirstFileW(pattern.c_str(),&entry);
    unsigned found=0;
    if (it!=INVALID_HANDLE_VALUE) {
        do {
            const wchar_t* name=entry.cFileName;
            constexpr auto base=L"mgmp-inspect-v1-";
            if (wcsncmp(name,base,wcslen(base))!=0) continue;
            const auto* suffix=name+wcslen(base);
            wchar_t* end=nullptr;
            unsigned pid=wcstoul(suffix,&end,10);
            if (!pid || *end || std::to_wstring(pid)!=suffix) continue;
            if (found) {
                FindClose(it);
                throw std::runtime_error("multiple observers, specify --pid N");
            }
            found=pid;
        } while (FindNextFileW(it,&entry));
        FindClose(it);
    }
    if (!found) throw std::runtime_error("no local lab observer, check the diagnostic build and lab settings");
    return found;
}

struct Pipe {
    HANDLE handle=INVALID_HANDLE_VALUE;
    ~Pipe() { if (handle!=INVALID_HANDLE_VALUE) CloseHandle(handle); }
};
Json receive(unsigned pid) {
    const auto name=pipe_name(pid);
    Pipe pipe;
    const auto deadline=GetTickCount64()+3500;
    for (;;) {
        pipe.handle=CreateFileW(name.c_str(),GENERIC_READ,0,nullptr,OPEN_EXISTING,
            SECURITY_SQOS_PRESENT|SECURITY_ANONYMOUS,nullptr);
        if (pipe.handle!=INVALID_HANDLE_VALUE) break;
        const DWORD err=GetLastError();
        if (err!=ERROR_PIPE_BUSY || GetTickCount64()>=deadline)
            throw std::runtime_error("observer unavailable (Win32 "+std::to_string(err)+")");
        Sleep(15);
    }
    ULONG owner=0;
    if (!GetNamedPipeServerProcessId(pipe.handle,&owner) || owner!=pid)
        throw std::runtime_error("observer PID mismatch");
    DWORD available=0;
    while (true) {
        if (!PeekNamedPipe(pipe.handle,nullptr,0,nullptr,&available,nullptr))
            throw std::runtime_error("observer disconnected");
        if (available) break;
        if (GetTickCount64()>=deadline) throw std::runtime_error("no frame from observer within 3.5s");
        Sleep(10);
    }
    if (available>max_bytes) throw std::runtime_error("oversized observer frame");
    std::string frame(available,0);
    DWORD received=0;
    if (!ReadFile(pipe.handle,frame.data(),available,&received,nullptr) || received!=available)
        throw std::runtime_error("incomplete observer frame");
    auto result=Json::parse(frame);
    if (result.contains("error")) throw std::runtime_error("observer could not provide snapshot");
    if (result.at("schema")!=version || result.at("pid")!=pid ||
        (result.at("source")!="game" && result.at("source")!="fixture"))
        throw std::runtime_error("unexpected observer response");
    return result;
}
}

Json observe(unsigned pid,const std::string& line) {
    const auto words=split(line);
    if (words==Words{"help"}) return {{"ok",true},{"help",live_help}};
    if (words==Words{"quit"}) return {{"ok",true},{"quit",true}};
    const bool one=words.size()==3 && words[0]=="cat" && words[1]=="inspect";
    const bool list=words==Words{"cats","list"};
    const bool party=words==Words{"party","inspect"};
    const bool snapshot=words==Words{"snapshot"};
    const bool prep=words==Words{"prep","inspect"};
    const bool map=words==Words{"map","inspect"};
    const bool level=words==Words{"level","inspect"};
    const bool battle=words==Words{"battle","status"};
    const bool actors=words==Words{"battle","actors"};
    const bool actions=words==Words{"battle","actions"};
    if (!one && !list && !party && !snapshot && !prep && !map && !level && !battle && !actors && !actions &&
        words!=Words{"status"} && words!=Words{"game","status"} && words!=Words{"route","status"})
        throw std::invalid_argument("read-only mode, use help for supported queries");
    auto s=receive(pid?pid:discover());
    Json result={{"ok",true}};
    if (one || list) {
        if (!s.contains("cats")) throw std::runtime_error("home snapshot unavailable in this scene");
        if (list) result["data"]=s["cats"];
        else {
            for (auto& c:s.at("cats")) if (c.at("id").dump()==words[2]) result["data"]=c;
            if (!result.contains("data")) throw std::runtime_error("eligible local cat not found in snapshot");
        }
    }
    if (party) result["data"]=s.at("party");
    if (prep && (!s.contains("prep") || !s["prep"].value("observed",false)))
        throw std::runtime_error("no controllable prep page observed");
    if (s.contains("prep") && s["prep"].contains("entries")) {
        for (const auto* key:{"entries","buttons"}) {
            if (prep) result["data"][key]=std::move(s["prep"][key]);
            if (snapshot) result["data"]["prep"][key]=std::move(s["prep"][key]);
            s["prep"].erase(key);
        }
    }
    if (level) {
        if (!s.contains("level") || !s["level"].value("observed",false))
            throw std::runtime_error("no verified post-combat level offer");
        result["data"]=s.at("level");
    }
    if (map && (!s.contains("map") || !s["map"].value("observed",false)))
        throw std::runtime_error("no fresh map observation");
    if (s.contains("map") && s["map"].contains("nodes")) {
        if (map) result["data"]=std::move(s["map"]["nodes"]);
        if (snapshot) result["data"]["nodes"]=std::move(s["map"]["nodes"]);
        s["map"].erase("nodes");
    }
    if ((battle || actors || actions) && !s.contains("battle"))
        throw std::runtime_error("battle observation unavailable on this build");
    if (actors || actions) {
        auto& b=s.at("battle");
        if (!b.value("observed",false)) throw std::runtime_error("no current battle boundary");
        if (actions && !b.value("waiting_input",false))
            throw std::runtime_error("no fresh player input poll");
        result["data"]=std::move(b.at(actors?"actors":"input"));
    }
    if (s.contains("battle") && !snapshot) {
        auto& b=s.at("battle");
        b.erase("actors");
        if (actions) b.erase("input");
        else if (b.contains("input") && b["input"].is_object()) b["input"].erase("slots");
    }
    if (snapshot && s.contains("battle") && s["battle"].contains("actors")) {
        result["data"]["actors"]=std::move(s["battle"].at("actors"));
        s["battle"].erase("actors");
    }
    if (snapshot) {
        // A missing home is distinct from an observed empty home. Keep both
        // views from the same frame even during a native scene transition.
        result["data"]["party"]=std::move(s.at("party"));
        if (s.contains("cats")) result["data"]["cats"]=std::move(s.at("cats"));
    }
    s.erase("cats");
    s.erase("party");
    result["state"]=std::move(s);
    return result;
}
}
