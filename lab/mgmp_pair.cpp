// Local, logon-restricted, PID-verified bridge. All SDK and pipe polling takes
// place on FrameBegin. A station must live for the whole pairing.
#include "mgmp_pair.h"
#include "mgmp_pair_link.h"
#include "mgmp_config.h"
#include "mgmp_lab_pipe.h"
#include "mgmp_steam.h"

namespace mgmp::pair {
namespace {
Link bridge;
struct Server {
    HANDLE channel=INVALID_HANDLE_VALUE,station=nullptr;
    uint64_t since=0,contact=0;
    bool written=false;
    ~Server() {
        if (channel!=INVALID_HANDLE_VALUE) CloseHandle(channel);
        if (station) CloseHandle(station);
    }
    void reset() {
        if (channel!=INVALID_HANDLE_VALUE) DisconnectNamedPipe(channel);
        since=0;
        written=false;
    }
    void handle(const Envelope& e,Reply& r,uint32_t pid,uint64_t now) {
        if (!pid || e.pid!=GetCurrentProcessId() || e.schema!=version || e.freeze>1 ||
            e.accept_cycle>1 || (e.accept_cycle && e.action!=Action::Complete) || e.size>rpc::max_response ||
            std::memcmp(e.key,config().control_key,sizeof e.key)) return;
        const bool trusted=pid==config().pair_station;
        if (e.action==Action::Start) {
            if (!trusted || station || e.size || !e.issued || e.issued>now || now-e.issued>3000) return;
            station=OpenProcess(SYNCHRONIZE,FALSE,pid);
            if (!station || !bridge.start(e.access,steam::local_id(),now) || !steam::lab_open(bridge)) {
                bridge.stop();
                r.result=Result::Stopped;
                return;
            }
            contact=now;
            r.result=Result::Waiting;
        } else {
            if (trusted && (e.action==Action::Poll || e.action==Action::Complete)) contact=now;
            bridge.handle(e,r,now,trusted);
        }
    }
    void poll(uint64_t now) {
        if (bridge.active()) {
            if (!station || WaitForSingleObject(station,0)!=WAIT_TIMEOUT || now-contact>30000)
                steam::lab_close(bridge);
            else steam::lab_pump(bridge,now);
        }
        if (channel==INVALID_HANDLE_VALUE) {
            channel=lab::local_pipe(endpoint(GetCurrentProcessId()),sizeof(Reply),sizeof(Envelope));
            if (channel==INVALID_HANDLE_VALUE) return;
        }
        if (!since) {
            if (ConnectNamedPipe(channel,nullptr)) return;
            const auto err=GetLastError();
            if (err==ERROR_PIPE_LISTENING) return;
            if (err!=ERROR_PIPE_CONNECTED) return reset();
            since=now;
        }
        DWORD bytes=0;
        if (!PeekNamedPipe(channel,nullptr,0,nullptr,&bytes,nullptr) || now-since>=1000) return reset();
        if (written || !bytes) return;
        Envelope e;
        Reply r;
        DWORD count=0;
        ULONG pid=0;
        if (!GetNamedPipeClientProcessId(channel,&pid) || bytes<offsetof(Envelope,text) ||
            bytes>sizeof(e) || !ReadFile(channel,&e,bytes,&count,nullptr) || count!=bytes ||
            bytes!=offsetof(Envelope,text)+e.size) return reset();
        handle(e,r,pid,now);
        SecureZeroMemory(&e,sizeof e);
        const auto size=DWORD(offsetof(Reply,text)+r.size);
        if (!WriteFile(channel,&r,size,&count,nullptr) || count!=size) return reset();
        written=true;
    }
};
rpc::Kind request_kind(control::Op op) {
    using control::Op;
    using rpc::Kind;
    switch (op) {
        case Op::SteamHost:return Kind::SteamHost;
        case Op::SteamJoin:return Kind::SteamJoin;
        case Op::SteamApprove:return Kind::SteamApprove;
        case Op::Play:return Kind::Play;
        case Op::LoadLab:return Kind::LoadLab;
        case Op::BoxAdd:return Kind::BoxAdd;
        case Op::BoxRemove:return Kind::BoxRemove;
        case Op::Ready:return Kind::Ready;
        case Op::PrepFocus:return Kind::PrepFocus;
        case Op::ClassSelect:return Kind::ClassSelect;
        case Op::ClassConfirm:return Kind::ClassConfirm;
        case Op::Launch:return Kind::Launch;
        case Op::EndTurn:return Kind::EndTurn;
        case Op::SelectSkill:return Kind::SelectSkill;
        case Op::ConfirmTarget:return Kind::ConfirmTarget;
        case Op::LevelSelect:return Kind::LevelSelect;
        case Op::MapSelect:return Kind::MapSelect;
        case Op::Propose:return Kind::Propose;
        case Op::Accept:return Kind::Accept;
        default:return {};
    }
}
} // namespace

void tick() noexcept {
    if (!config().pair_station) return;
    static Server server;
    try {server.poll(GetTickCount64());}
    catch (...) {
        if (bridge.active()) steam::lab_close(bridge);
        server.reset();
    }
}
const Link& link() {return bridge;}
bool room_matches() noexcept {
    if (!bridge.ready() || !steam::in_room()) return false;
    return steam::peer_id()==bridge.peer() || (!steam::peer_id() && bridge.hosting());
}
uint64_t applicant() noexcept {
    const auto& applicants=steam::requests();
    if (!room_matches() || !bridge.hosting() || steam::peer_id() || applicants.size()!=1 ||
        applicants.front().id!=bridge.peer()) return 0;
    return applicants.front().epoch;
}
bool writes_allowed() noexcept {
    if (!config().pair_station) return true;
    return bridge.ready() && !bridge.frozen();
}
bool authorized(uint32_t caller,const control::Request& q) noexcept {
    if (q.op==control::Op::MapSelect && !bridge.matches_map(q.args.cat,q.args.round,q.args.act))
        return false;
    if (q.op==control::Op::LevelSelect &&
        !bridge.matches_level(q.args.cat,q.args.round,q.args.act,q.args.level)) return false;
    if (control::battle_op(q.op) &&
        !bridge.matches_battle(request_kind(q.op),q.args.cat,q.args.round,q.args.act,q.args.level))
        return false;
    return caller && config().pair_station==caller &&
        bridge.allows(q.id,request_kind(q.op),GetTickCount64()) && q.deadline<=bridge.local_deadline();
}
} // namespace mgmp::pair
