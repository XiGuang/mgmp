#include "mgmp_ctl.h"
#include "mgmp_pair_client.h"
#include <cstring>

namespace lab_rpc {
using namespace mgmp::pair;
bool exchange(uint32_t pid,Envelope& e,Reply& r,uint64_t until) {
    struct Local {
        HANDLE h=INVALID_HANDLE_VALUE;
        ~Local() {if (h!=INVALID_HANDLE_VALUE) CloseHandle(h);}
    } pipe;
    if (!pid || e.size>sizeof(e.text)) return false;
    const auto name=endpoint(pid);
    while (GetTickCount64()<until) {
        pipe.h=CreateFileW(name.c_str(),GENERIC_READ|FILE_WRITE_DATA,0,nullptr,OPEN_EXISTING,
                           SECURITY_SQOS_PRESENT|SECURITY_ANONYMOUS,nullptr);
        if (pipe.h!=INVALID_HANDLE_VALUE) break;
        if (GetLastError()!=ERROR_PIPE_BUSY) return false;
        Sleep(6);
    }
    ULONG owner=0;
    if (pipe.h==INVALID_HANDLE_VALUE || !GetNamedPipeServerProcessId(pipe.h,&owner) || owner!=pid)
        return false;
    char key[33]{};
    if (GetEnvironmentVariableA("MGMP_LAB_KEY",key,sizeof key)!=32 ||
        strspn(key,"0123456789abcdef")!=32) return false;
    std::memcpy(e.key,key,sizeof e.key);
    SecureZeroMemory(key,sizeof key);
    e.pid=pid;
    DWORD n=0;
    const auto bytes=DWORD(offsetof(Envelope,text)+e.size);
    BOOL sent=WriteFile(pipe.h,&e,bytes,&n,nullptr);
    SecureZeroMemory(e.key,sizeof e.key);
    if (!sent || n!=bytes) return false;
    while (GetTickCount64()<until) {
        DWORD pending=0;
        if (!PeekNamedPipe(pipe.h,nullptr,0,nullptr,&pending,nullptr)) return false;
        if (!pending) {Sleep(6); continue;}
        return pending>=offsetof(Reply,text) && pending<=sizeof r &&
            ReadFile(pipe.h,&r,pending,&n,nullptr) && n==pending && r.schema==version &&
            r.size<=sizeof(r.text) && pending==offsetof(Reply,text)+r.size && r.frozen<=1;
    }
    return false;
}
bool start(uint32_t pid,const Access& a) {
    Envelope e;
    e.action=Action::Start;
    e.access=a;
    e.issued=GetTickCount64();
    Reply r;
    bool ok=exchange(pid,e,r,e.issued+3000) && r.result==Result::Waiting;
    SecureZeroMemory(&e,sizeof e);
    return ok;
}
State service(uint32_t pid,Station& local) {
    Envelope e;
    Reply r;
    // Lost local IPC may be a stalled frame or game shutdown. Permanently
    // freeze writes and allow polling the original link for evidence. No
    // new session, deadline, command ID or second dispatch is created.
    auto interrupted=[&] {local.stop();return State::Interrupted;};
    e.action=Action::Poll;
    e.freeze=local.frozen();
    if (!exchange(pid,e,r,GetTickCount64()+2500)) return interrupted();
    if (auto c=local.cycle(); c && r.size==sizeof(c->transport))
        std::memcpy(&c->transport,r.text,r.size);
    if (r.frozen) local.stop();
    if (r.result==Result::Waiting) return State::Waiting;
    if (auto c=local.cycle()) {
        const auto now=GetTickCount64();
        if (!c->active(now) || !c->bind(r.peer)) return State::Stopped;
        if (r.cycle_ack && !c->released) {
            if (!c->committed || c->commit_id!=r.cycle_ack || now-c->prepared>=30000) return State::Stopped;
            c->released=now;
        }
    }
    if (r.result==Result::Available) return State::Paired;
    if (r.result!=Result::Pending || !r.call.valid()) return State::Stopped;
    if (GetTickCount64()>=r.deadline) {
        local.stop();
        return State::Paired;
    }
    const auto receipt=local.invoke(r.call,r.deadline);
    const auto text=receipt.dump();
    if (text.empty() || text.size()>sizeof e.text) return State::Stopped;
    e.action=Action::Complete;
    e.accept_cycle=r.call.kind==Kind::StationCommit && receipt.at("ok")==true;
    e.call=r.call;
    e.freeze=local.frozen();
    e.size=uint32_t(text.size());
    std::memcpy(e.text,text.data(),text.size());
    if (!exchange(pid,e,r,GetTickCount64()+2500)) return interrupted();
    return r.result==Result::Available?State::Paired:State::Stopped;
}
} // namespace lab_rpc
