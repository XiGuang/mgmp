// Real loopback clients exercise connection reuse and 2/4-player membership.
// No campaign data or live Steam account is involved.
#include "mgmp_net.h"
#include <winsock2.h>
#include <cstdio>
#include <cstdarg>
#include <cstdlib>
#include <vector>
using namespace mgmp;
namespace mgmp {
void log_line(const char*,const char* fmt,...) {
    std::fprintf(stderr,"%llu [%lu] ",GetTickCount64(),GetCurrentThreadId());
    va_list ap; va_start(ap,fmt); std::vfprintf(stderr,fmt,ap); va_end(ap);
    std::fputc('\n',stderr);
}
}
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr,"Admission failure %d %s\n",__LINE__,#x); std::exit(1); } } while(0)

namespace {
sockaddr_in endpoint{};
void host(bool pair) {
    auto s=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
    endpoint.sin_family=AF_INET;
    endpoint.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    endpoint.sin_port=0;
    CHECK(!bind(s,reinterpret_cast<sockaddr*>(&endpoint),sizeof(endpoint)));
    int n=sizeof(endpoint);
    CHECK(!getsockname(s,reinterpret_cast<sockaddr*>(&endpoint),&n));
    closesocket(s);
    CHECK(net_host(ntohs(endpoint.sin_port),true,pair));
}
SOCKET dial() {
    auto s=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
    DWORD timeout=3000;
    CHECK(!setsockopt(s,SOL_SOCKET,SO_RCVTIMEO,reinterpret_cast<const char*>(&timeout),sizeof(timeout)));
    CHECK(!connect(s,reinterpret_cast<sockaddr*>(&endpoint),sizeof(endpoint)));
    return s;
}
void send_hello(SOCKET s) {
    uint8_t data[128]{};
    const uint32_t len=1+enc_hello(data+5,sizeof(data)-5,Hello{});
    memcpy(data,&len,4);
    data[4]=0;  // fake author should be overwritten
    CHECK(send(s,reinterpret_cast<char*>(data),4+len,0)==int(4+len));
}
uint8_t next(SOCKET s) {
    uint32_t length=0;
    CHECK(recv(s,reinterpret_cast<char*>(&length),4,MSG_WAITALL)==4 && length>1 && length<256);
    uint8_t body[256]{};
    CHECK(recv(s,reinterpret_cast<char*>(body),length,MSG_WAITALL)==int(length));
    CHECK(body[0]==kHostPeer);
    return body[1];
}
void expect_closed(SOCKET s) {
    char c;
    auto r=recv(s,&c,1,0);
    CHECK(r==0 || (r<0 && WSAGetLastError()==WSAECONNRESET));
    closesocket(s);
}
NetMsg poll(uint8_t type) {
    const auto until=GetTickCount64()+4000;
    NetMsg m{};
    while(!net_poll(m)) { CHECK(GetTickCount64()<until); Sleep(1); }
    CHECK(m.type==type);
    return m;
}
void only_after_hello(bool pair) {
    host(pair);
    const uint8_t ping=MSG_PING;
    auto bad=dial();
    send_hello(bad);
    auto first=poll(MSG_HELLO);
    CHECK(!net_link_active(1));
    CHECK(first.from==1 && !net_peer_count() && !net_send(&ping,1) && !net_send_peer(1,&ping,1));
    CHECK(net_send_refuse_to(1,"wrong mode") && next(bad)==MSG_REFUSE);
    expect_closed(bad);

    auto early=dial();
    uint8_t premature[]{2,0,0,0,0,MSG_PING};
    CHECK(send(early,reinterpret_cast<char*>(premature),sizeof(premature),0)==sizeof(premature));
    expect_closed(early);
    CHECK(!net_peer_count());

    auto old=dial();
    send_hello(old);
    auto prev=poll(MSG_HELLO);
    CHECK(prev.from==1 && prev.connection!=first.connection);
    shutdown(old,SD_SEND);
    expect_closed(old);
    auto a=dial();
    send_hello(a);
    const auto until=GetTickCount64()+3000;
    while(net_stats().received<3) { CHECK(GetTickCount64()<until); Sleep(1); }
    // No net_poll for this new socket yet: delayed approval of prev must fail.
    CHECK(!net_send_welcome_to(1,Welcome{}));
    auto now=poll(MSG_HELLO);
    CHECK(now.from==1 && now.connection!=prev.connection);
    CHECK(net_send_welcome_to(1,Welcome{}));
    CHECK(!net_send_welcome_to(1,Welcome{}));
    CHECK(next(a)==MSG_PEERS && next(a)==MSG_WELCOME);
    CHECK(poll(MSG_PEERS).peers.count==2 && net_peer_count()==2);
    CHECK(net_link_active(1) && !net_link_active(0) && !net_link_active(kNoPeer));
    std::vector<SOCKET> clients{a};
    for (int id=2; !pair && id<4; ++id) {
        auto pending=dial();
        send_hello(pending);
        auto msg=poll(MSG_HELLO);
        CHECK(msg.from==id && net_peer_count()==id && net_send(&ping,1));
        for(auto c:clients) CHECK(next(c)==MSG_PING);
        CHECK(net_send_welcome_to(msg.from,Welcome{}));
        clients.push_back(pending);
        // Nobody awaiting HELLO may see the prior broadcast.
        for(auto c:clients) CHECK(next(c)==MSG_PEERS);
        CHECK(next(pending)==MSG_WELCOME);
        CHECK(poll(MSG_PEERS).peers.count==id+1 && net_peer_count()==id+1);
    }
    auto full=dial();
    CHECK(next(full)==MSG_REFUSE);
    expect_closed(full);
    CHECK(net_peer_count()==(pair?2:4));
    // A guest that claims to be the host cannot make the others leave.
    uint8_t false_departure[]{3,0,0,0,0,MSG_HOSTLEFT,0};
    CHECK(send(a,reinterpret_cast<char*>(false_departure),sizeof(false_departure),0)==sizeof(false_departure));
    expect_closed(a);
    CHECK(poll(kNetPeerDisconnected).from==1);
    CHECK(!net_link_active(1));
    CHECK(poll(MSG_PEERS).peers.count==(pair?1:3));
    for (size_t i=1;i<clients.size();++i) CHECK(next(clients[i])==MSG_PEERS);
    auto again=dial();
    send_hello(again);
    CHECK(poll(MSG_HELLO).from==1 && net_send_welcome_to(1,Welcome{}));
    CHECK(next(again)==MSG_PEERS && next(again)==MSG_WELCOME);
    CHECK(poll(MSG_PEERS).peers.count==(pair?2:4));
    CHECK(net_link_active(1));
    net_shutdown();
    CHECK(!net_link_active(1));
    closesocket(again);
    for(size_t i=1;i<clients.size();++i) closesocket(clients[i]);
    CHECK(net_peer_count()==0);
}
}
int main() {
    WSADATA w{};
    CHECK(!WSAStartup(MAKEWORD(2,2),&w));
    only_after_hello(false);
    only_after_hello(true);
    WSACleanup();
    std::puts("TCP admission, refusal, reconnect and capacity passed");
}
