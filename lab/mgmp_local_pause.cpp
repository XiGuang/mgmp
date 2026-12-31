// Only the foreground game can reliably hand its own focus to its peer.
// Resolve the peer from both directions of this exact local session. No
// command, configuration entry or remote message supplies a window or PID.
#include <winsock2.h>
#include <iphlpapi.h>
#include <vector>
#include "mgmp_control.h"

namespace mgmp::control {
namespace {
HWND game_window(DWORD pid) {
    HWND found=nullptr;
    for (HWND w=nullptr;(w=FindWindowExW(nullptr,w,nullptr,L"Mewgenics!"));) {
        DWORD owner=0;
        GetWindowThreadProcessId(w,&owner);
        if (owner!=pid) continue;
        if (found) return nullptr;
        found=w;
    }
    return found;
}
}

bool local_pause_partner(unsigned short port,bool guest,bool transfer) {
    const auto self=GetCurrentProcessId();
    const auto own=game_window(self);
    if (!own || (transfer && GetForegroundWindow()!=own)) return false;
    DWORD size=0;
    if (GetTcpTable2(nullptr,&size,FALSE)!=ERROR_INSUFFICIENT_BUFFER || !size || size>4*1024*1024) return false;
    std::vector<unsigned char> data(size);
    auto* table=reinterpret_cast<MIB_TCPTABLE2*>(data.data());
    if (GetTcpTable2(table,&size,FALSE)!=NO_ERROR) return false;
    const DWORD loop=htonl(INADDR_LOOPBACK);
    const MIB_TCPROW2 *mine=nullptr,*other=nullptr;
    for (DWORD i=0;i<table->dwNumEntries;++i) {
        const auto& row=table->table[i];
        if (row.dwState!=MIB_TCP_STATE_ESTAB || row.dwLocalAddr!=loop || row.dwRemoteAddr!=loop) continue;
        const bool local=row.dwOwningPid==self;
        if ((local!=guest?row.dwLocalPort:row.dwRemotePort)!=htons(port)) continue;
        auto& slot=local?mine:other;
        if (slot) return false;
        slot=&row;
    }
    if (!mine || !other || !other->dwOwningPid || mine->dwRemotePort!=other->dwLocalPort ||
        mine->dwLocalPort!=other->dwRemotePort) return false;
    const auto peer=game_window(other->dwOwningPid);
    if (!peer) return false;
    if (!transfer) return true;
    return IsWindowVisible(peer) && !IsIconic(peer) && GetForegroundWindow()==own && SetForegroundWindow(peer);
}
} // namespace mgmp::control
