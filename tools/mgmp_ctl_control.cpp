// Local command client. The observer remains an entirely separate protocol.
#include "mgmp_ctl.h"
#include "mgmp_control_wire.h"
#include <charconv>
#include <iostream>
#include <cstring>

namespace ctl {
namespace {
using namespace mgmp::control;
constexpr const char* help=
    "mgmp_ctl --control --pid N --json [--batch]\n"
    "One JSON object per line: positive increasing id, command, optional timeout_ms (250..20000).\n"
    "game play | game load-lab | session host | session join | session disconnect\n"
    "Requires an explicitly enabled local control build and MGMP_LAB_KEY from this lab run.\n";

struct Pipe {
    HANDLE h=INVALID_HANDLE_VALUE;
    ~Pipe() {if (h!=INVALID_HANDLE_VALUE) CloseHandle(h);}
};

Json error(const char* why,const char* result="refused") {
    return {{"ok",false},{"result",result},{"reason",why}};
}
Op parse(const std::string& name) {
    if (name=="game play") return Op::Play;
    if (name=="game load-lab") return Op::LoadLab;
    if (name=="session host") return Op::Host;
    if (name=="session join") return Op::Join;
    if (name=="session disconnect") return Op::Disconnect;
    return {};
}

Json send(unsigned pid,uint64_t id,Op op,uint32_t wait) {
    Request q;
    q.op=op;
    q.pid=pid;
    q.id=id;
    q.deadline=GetTickCount64()+wait;
    Pipe pipe;
    const auto name=endpoint(pid);
    for (;;) {
        pipe.h=CreateFileW(name.c_str(),GENERIC_READ|FILE_WRITE_DATA,0,nullptr,OPEN_EXISTING,
                           SECURITY_SQOS_PRESENT|SECURITY_ANONYMOUS,nullptr);
        if (pipe.h!=INVALID_HANDLE_VALUE) break;
        if (GetLastError()!=ERROR_PIPE_BUSY) return error("control_unavailable");
        if (GetTickCount64()>=q.deadline) return error("pipe_busy","timeout");
        Sleep(10);
    }
    ULONG owner=0;
    if (!GetNamedPipeServerProcessId(pipe.h,&owner) || owner!=pid) return error("pid_mismatch");
    char key[33]{};
    if (GetEnvironmentVariableA("MGMP_LAB_KEY",key,sizeof(key))!=32 ||
        strspn(key,"0123456789abcdef")!=32) return error("missing_lab_key");
    memcpy(q.key,key,32);
    SecureZeroMemory(key,sizeof(key));
    DWORD count=0;
    const BOOL sent=WriteFile(pipe.h,&q,sizeof(q),&count,nullptr);
    SecureZeroMemory(q.key,sizeof(q.key));
    if (!sent || count!=sizeof(q)) return error("write_failed","failed");
    // A transport timeout after the write is ambiguous. Retry only the same
    // identifier, never manufacture a second request to "make sure".
    for (;;) {
        DWORD bytes=0;
        if (!PeekNamedPipe(pipe.h,nullptr,0,nullptr,&bytes,nullptr)) return error("reply_lost","failed");
        if (bytes) {
            char buffer[max_reply]{};
            if (bytes>max_reply || !ReadFile(pipe.h,buffer,bytes,&count,nullptr) || count!=bytes)
                return error("invalid_reply","failed");
            auto r=Json::parse(buffer,buffer+bytes,nullptr,false);
            if (!r.is_object() || r["id"]!=id || !r["result"].is_string() || !r["ok"].is_boolean() ||
                !r["reason"].is_string() || !r["replayed"].is_boolean() || !r["dispatched"].is_boolean())
                return error("invalid_reply","failed");
            return r;
        }
        if (GetTickCount64()>q.deadline+500) return error("reply_timeout","timeout");
        Sleep(10);
    }
}
Json execute(unsigned pid,const std::string& line) {
    if (line.size()>512) return error("request_too_long");
    auto r=Json::parse(line,nullptr,false);
    if (!r.is_object() || !r["id"].is_number_unsigned() || r["id"]==0 || !r["command"].is_string())
        return error("invalid_request");
    for (const auto& item:r.items()) {
        if (item.key()!="id" && item.key()!="command" && item.key()!="timeout_ms")
            return error("unexpected_field");
    }
    auto op=parse(r["command"].get<std::string>());
    if (!allowed(op)) return error("unknown_command");
    uint32_t wait=10000;
    if (r.contains("timeout_ms")) {
        const auto& value=r.at("timeout_ms");
        if (!value.is_number_unsigned() || value<250 || value>max_wait_ms)
            return error("invalid_timeout");
        wait=value.get<uint32_t>();
    }
    const auto id=r["id"].get<uint64_t>();
    auto result=send(pid,id,op,wait);
    result["id"]=id;
    result["command"]=r.at("command");
    return result;
}
} // namespace

int control_cli(int argc,char** argv) {
    unsigned pid=0;
    bool json=false,batch=false;
    for (int i=2;i<argc;++i) {
        const std::string arg=argv[i];
        if (arg=="--help") {std::cout<<help;return 0;}
        if (arg=="--json") json=true;
        else if (arg=="--batch") batch=true;
        else if (arg=="--pid" && !pid && i+1<argc) {
            const std::string value=argv[++i];
            const auto end=value.data()+value.size();
            const auto p=std::from_chars(value.data(),end,pid);
            if (p.ec!=std::errc{} || p.ptr!=end || !pid) return 2;
        } else {std::cerr<<help;return 2;}
    }
    if (!pid || !json) {std::cerr<<help;return 2;}
    bool any=false,ok=true;
    for (std::string line;std::getline(std::cin,line);) {
        if (line.empty()) continue;
        any=true;
        Json r;
        try { r=execute(pid,line); }
        catch (...) { r=error("client_error","failed"); }
        r["mode"]="control";
        std::cout<<r.dump()<<'\n'<<std::flush;
        if (r["ok"]!=true) {
            ok=false;
            if (batch) break;
        }
    }
    return !any?2:ok?0:1;
}
} // namespace ctl
