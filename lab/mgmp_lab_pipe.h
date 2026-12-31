#pragma once
#include <windows.h>
#include <sddl.h>
#include <string>

namespace mgmp::lab {
// Restrict access to the interactive logon. Deny remote access, never adopt
// an existing pipe and never fall back to a default descriptor on failure.
inline HANDLE local_pipe(const std::wstring& name,DWORD out_size,DWORD in_size=0) {
    HANDLE token=nullptr;
    if (!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&token)) return INVALID_HANDLE_VALUE;
    alignas(TOKEN_GROUPS) BYTE storage[sizeof(TOKEN_GROUPS)+SECURITY_MAX_SID_SIZE+64]{};
    DWORD n=0;
    const bool ok=GetTokenInformation(token,TokenLogonSid,storage,sizeof(storage),&n)!=FALSE;
    CloseHandle(token);
    auto* groups=reinterpret_cast<const TOKEN_GROUPS*>(storage);
    LPWSTR sid=nullptr;
    if (!ok || groups->GroupCount!=1 || !ConvertSidToStringSidW(groups->Groups[0].Sid,&sid))
        return INVALID_HANDLE_VALUE;
    // FILE_GENERIC_READ plus FILE_WRITE_DATA only. GENERIC_WRITE also
    // includes FILE_CREATE_PIPE_INSTANCE, which a client must never receive.
    auto dacl=std::wstring(in_size?L"D:P(A;;0x0012008b;;;":L"D:P(A;;GR;;;")+sid+L")";
    LocalFree(sid);
    PSECURITY_DESCRIPTOR desc=nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(dacl.c_str(),SDDL_REVISION_1,&desc,nullptr))
        return INVALID_HANDLE_VALUE;
    SECURITY_ATTRIBUTES sa{sizeof(sa),desc,FALSE};
    HANDLE pipe=CreateNamedPipeW(name.c_str(),
        (in_size?PIPE_ACCESS_DUPLEX:PIPE_ACCESS_OUTBOUND)|FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_MESSAGE|PIPE_READMODE_MESSAGE|PIPE_NOWAIT|PIPE_REJECT_REMOTE_CLIENTS,
        1,out_size,in_size,0,&sa);
    LocalFree(desc);
    return pipe;
}
} // namespace mgmp::lab
