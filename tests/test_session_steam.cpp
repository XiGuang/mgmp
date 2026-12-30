// Two-process Steam API fixture. Test-only executable exports replace the SDK,
// while mgmp_steam.cpp, its callbacks, framing and sessions are unmodified.
// Each direction is an ordered single-producer queue in an anonymous inherited
// mapping. No real Steam account, public name, sockets, or disk mailbox.
#include "mgmp_steam.h"
#include "mgmp_steam_wire.h"
#include "mgmp_session.h"
#include "mgmp_net.h"
#include "expedition_fixtures.h"

using namespace mgmp;
namespace {
constexpr auto host_id=steam::room::kIndividual+501;
constexpr auto guest_id=steam::room::kIndividual+502;
struct Id { int type, size; uint64_t id; uint8_t pad[120]; };
struct Msg { void* data; int size; uint32_t connection; Id peer; };
struct Callback {
    virtual void run(void*)=0;
    virtual void run(void*,bool,uint64_t)=0;
    virtual int size()=0;
};
struct Invite { uint64_t id; char text[256]; };
struct Packet { uint32_t size; uint8_t data[sizeof(steam::Header)+steam::kChunk]; };
struct Direction {
    volatile LONG read, write;
    Packet packets[16];
};
struct Channel {
    Direction into_host, into_guest;
#ifdef MGMP_LAB_PAIR
    Direction lab_host,lab_guest;
    volatile LONG lab_request;
#endif
    Invite invite;
    volatile LONG invited, requested;
    char code[96];
};
Channel* shared=nullptr;
HANDLE handle=nullptr;
Direction *incoming, *outgoing,*reading;
#ifdef MGMP_LAB_PAIR
Direction *lab_in,*lab_out;
#endif
uint64_t me, partner;
bool room_mode, is_guest, accepted, declined;
bool omit_offer, omit_ack, omit_all;
bool lose_control, lose_end;
int offers, acknowledgements;
Callback *join_prompt, *steam_request;
Msg current{};
LONG value(volatile LONG& n) { return InterlockedCompareExchange(&n,0,0); }
} // namespace

namespace fixture {
void battle_faults() { lose_control=lose_end=true; }
void selection_faults(const std::string& mode) {
    omit_offer=mode=="lost_selection";
    omit_ack=mode=="lost_selection_ack";
    omit_all=mode=="selection_timeout";
}
int offer_count() { return offers; }
uintptr_t setup_steam(bool guest,bool room,uintptr_t inherited) {
    is_guest=guest;
    room_mode=room;
    if (inherited) handle=reinterpret_cast<HANDLE>(inherited);
    else {
        SECURITY_ATTRIBUTES sa{sizeof(SECURITY_ATTRIBUTES),nullptr,TRUE};
        handle=CreateFileMappingW(INVALID_HANDLE_VALUE,&sa,PAGE_READWRITE,0,sizeof(Channel),nullptr);
    }
    CHECK(handle && handle!=INVALID_HANDLE_VALUE);
    shared=static_cast<Channel*>(MapViewOfFile(handle,FILE_MAP_ALL_ACCESS,0,0,sizeof(Channel)));
    CHECK(shared);
    incoming=guest?&shared->into_guest:&shared->into_host;
    outgoing=guest?&shared->into_host:&shared->into_guest;
#ifdef MGMP_LAB_PAIR
    lab_in=guest?&shared->lab_guest:&shared->lab_host;
    lab_out=guest?&shared->lab_host:&shared->lab_guest;
#endif
    me=guest?guest_id:host_id;
    partner=guest?host_id:guest_id;
    return uintptr_t(handle);
}
uint64_t local_account() { return me; }

void start_steam_host() {
    if (room_mode) session_request_room(nullptr);
    else session_request_steam(true,partner);
    session_update();
    CHECK(steam::active() && !steam::ready() && !session_ready());
    if (room_mode) {
        CHECK(steam_request && steam::in_room() && !steam::peer_id());
        strcpy_s(shared->code,steam::room_code());
        CHECK(shared->code[0] && !steam::invite());
    } else CHECK(steam::invite());
}
void join_steam_host() {
    if (room_mode) session_request_room(shared->code);
    else {
        session_update(); // register with the simulated game callback pump
        CHECK(join_prompt && value(shared->invited));
        join_prompt->run(&shared->invite);
        CHECK(steam::invited_by()==partner && !net_active());
        session_request_steam(false,steam::invited_by());
    }
}
#ifdef MGMP_LAB_PAIR
void lab_callbacks() {
    if (!shared || is_guest || !steam_request) return;
    if (!accepted && InterlockedExchange(&shared->lab_request,0)) {
        Id id{0,0,partner};
        steam_request->run(&id);
    }
}
#endif
void steam_callbacks() {
    if (!shared || !room_mode || is_guest || session_ready()) return;
    if (InterlockedExchange(&shared->requested,0)) {
        CHECK(steam_request);
        Id id{0,0,partner};
        steam_request->run(&id);
    }
    if (steam::requests().empty() || session_request_pending()) return;
    // Decline the first request, approve only a new request with a new epoch.
    const auto r=steam::requests().front();
    static uint64_t old=0;
    CHECK(r.id==partner && r.epoch && r.epoch!=old && !steam::ready());
    CHECK(!net_peer_count() && !steam::peer_id());
    if (!declined) old=r.epoch;
    session_room_decide(r.id,r.epoch,declined);
    declined=true;
}
void finish_steam() {
    CHECK(!lose_control && !lose_end);
    if (!shared) return;
    if (is_guest && (omit_offer || omit_ack)) CHECK(offers==2);
    if (!is_guest && omit_ack) CHECK(acknowledgements==2);
    if (is_guest && omit_all) CHECK(offers==8);
    if (room_mode && !is_guest) CHECK(accepted && declined);
    if (!room_mode) CHECK(value(shared->invited)==1);
    CHECK(UnmapViewOfFile(shared) && CloseHandle(handle));
    shared=nullptr;
}
} // namespace fixture

#define API extern "C" __declspec(dllexport)
API void* SteamAPI_SteamUser_v023() { return shared; }
API void* SteamAPI_SteamFriends_v018() { return shared; }
API void* SteamAPI_SteamNetworkingMessages_SteamAPI_v002() { return shared; }
API void* SteamAPI_SteamUtils_v010() { return shared; }
API int SteamAPI_GetHSteamUser() { return shared?1:0; }
API uint32_t SteamAPI_ISteamUtils_GetAppID(void*) { return 686060; }
API bool SteamAPI_ISteamUser_BLoggedOn(void*) { return shared!=nullptr; }
API uint64_t SteamAPI_ISteamUser_GetSteamID(void*) { return me; }
API int SteamAPI_ISteamFriends_GetFriendCount(void*,int) { return room_mode?0:1; }
API uint64_t SteamAPI_ISteamFriends_GetFriendByIndex(void*,int,int) { return partner; }
API const char* SteamAPI_ISteamFriends_GetFriendPersonaName(void*,uint64_t) { return "Test player"; }
API bool SteamAPI_ISteamFriends_RequestUserInformation(void*,uint64_t,bool) { return true; }
API bool SteamAPI_ISteamFriends_HasFriend(void*,uint64_t id,int flags) {
    return !room_mode && id==partner && flags==4;
}
API bool SteamAPI_ISteamFriends_InviteUserToGame(void*,uint64_t id,const char* text) {
    CHECK(!room_mode && !is_guest && id==partner);
    shared->invite.id=me;
    strcpy_s(shared->invite.text,text);
    InterlockedIncrement(&shared->invited);
    return true;
}
API void SteamAPI_RegisterCallback(Callback* callback,int id) {
    if (id==337) { CHECK(callback->size()==sizeof(Invite)); join_prompt=callback; }
    else { CHECK(id==1251 && callback->size()==sizeof(Id)); steam_request=callback; }
}
API void SteamAPI_UnregisterCallback(Callback* p) {
    CHECK(p && p==steam_request);
    steam_request=nullptr;
}
API void SteamAPI_SteamNetworkingIdentity_SetSteamID64(Id* v,uint64_t id) { v->id=id; }
API uint64_t SteamAPI_SteamNetworkingIdentity_GetSteamID64(const Id* v) { return v->id; }
API bool SteamAPI_ISteamNetworkingMessages_AcceptSessionWithUser(void*,const Id* v) {
    CHECK(room_mode && !is_guest && v->id==partner);
    accepted=true;
    return true;
}
API bool SteamAPI_ISteamNetworkingMessages_CloseChannelWithUser(void*,const Id* v,int channel) {
#ifdef MGMP_LAB_PAIR
    if (channel==0x4d58) return v->id==partner;
#endif
    CHECK(v->id==partner && channel==0x4d47);
    return true;
}
API int SteamAPI_ISteamNetworkingMessages_SendMessageToUser(void*,const Id* v,const void* data,
                                                            uint32_t size,int flags,int channel) {
#ifdef MGMP_LAB_PAIR
    if (channel==0x4d58) {
        CHECK(v->id==partner && flags==9);
        const LONG n=value(lab_out->write);
        if (n-value(lab_out->read)>=16) return 25;
        auto& p=lab_out->packets[n%16];
        CHECK(size && size<=sizeof(p.data));
        p.size=size;
        std::memcpy(p.data,data,size);
        InterlockedIncrement(&lab_out->write);
        if (is_guest) InterlockedExchange(&shared->lab_request,1);
        return 1;
    }
#endif
    CHECK(v->id==partner && (flags==8 || flags==9) && channel==0x4d47);
    const LONG n=value(outgoing->write);
    if (n-value(outgoing->read)>=16) return 25;
    auto& packet=outgoing->packets[n%16];
    CHECK(size>=sizeof(steam::Header) && size<=sizeof(packet.data));
    steam::Header h;
    std::memcpy(&h,data,sizeof(h));
    if (flags==9)
        CHECK((h.magic==steam::kMagic && h.kind==steam::Bye) ||
              (h.magic==steam::room::kMagic && h.kind==steam::room::Cancel));
    if (room_mode && is_guest && h.magic==steam::room::kMagic && h.kind==steam::room::Ask)
        InterlockedExchange(&shared->requested,1);
    if (room_mode && h.magic==steam::kMagic && h.kind==steam::Stream)
        CHECK(steam::ready() && steam::peer_id()==partner);
    // Deliberately lose one complete SDK packet *after* it was accepted.
    // Only target standalone selection frames. No forged Steam approvals.
    if (room_mode && h.magic==steam::kMagic && h.kind==steam::Stream &&
        size>=sizeof(h)+7) {
        auto p=static_cast<const uint8_t*>(data)+sizeof(h);
        uint32_t length=0;
        std::memcpy(&length,p,sizeof(length));
        if (p[5]==MSG_EXPEDITION && p[6]==uint8_t(ExpeditionOp::Offer)) {
            ++offers;
            if (omit_all || (omit_offer && offers==1)) {
                CHECK(is_guest && length+4==size-sizeof(h));
                return 1;
            }
        }
        if (p[5]==MSG_EXPEDITION && p[6]==uint8_t(ExpeditionOp::OfferAck)) {
            ++acknowledgements;
            if (omit_ack && acknowledgements==1) {
                CHECK(!is_guest && length+4==size-sizeof(h));
                return 1;
            }
        }
    }
    // Accept but lose the first split and the later end-turn. Both are
    // flushed independently so the following hash crosses the gap.
    if (!is_guest && h.magic==steam::kMagic && h.kind==steam::Stream &&
        (lose_control || lose_end) && size>sizeof(h)+10) {
        const auto* p=static_cast<const uint8_t*>(data)+sizeof(h);
        uint32_t len=0;
        std::memcpy(&len,p,4);
        if (p[5]==0xfc && len+4==size-sizeof(h)) {
            if (lose_control && p[10]==MSG_CONTROL) { lose_control=false; return 1; }
            if (lose_end && p[10]==MSG_ACTION && len>=24 && p[27]==3) {
                lose_end=false; return 1;
            }
        }
    }
    packet.size=size;
    std::memcpy(packet.data,data,size);
    InterlockedIncrement(&outgoing->write);
    return 1;
}
API int SteamAPI_ISteamNetworkingMessages_ReceiveMessagesOnChannel(void*,int channel,Msg** out,int count) {
    CHECK(count==1 && !current.data);
    reading=incoming;
#ifdef MGMP_LAB_PAIR
    if (channel==0x4d58) reading=lab_in;
    else
#endif
    CHECK(channel==0x4d47);
    const LONG n=value(reading->read);
    if (n==value(reading->write) || (room_mode && !is_guest && !accepted)) return 0;
    auto& packet=reading->packets[n%16];
    current={packet.data,int(packet.size),0,{0,0,partner}};
    *out=&current;
    return 1;
}
API void SteamAPI_SteamNetworkingMessage_t_Release(Msg* msg) {
    CHECK(msg==&current && current.data);
    current={};
    InterlockedIncrement(&reading->read);
}
