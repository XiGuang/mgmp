// In-process flat API fixture. No Steam client, game, disk saves or network.
#include "mgmp_net.h"
#include "mgmp_steam.h"
#include "mgmp_steam_wire.h"
#ifdef MGMP_LAB_PAIR
#include "mgmp_pair.h"
#include "mgmp_pair_link.h"
#endif
#include <algorithm>
#include <deque>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <chrono>
#include <thread>

namespace mgmp { void log_line(const char*, const char*, ...) {} }
namespace mgmp::steam { extern uint64_t test_clock_offset; }
using namespace mgmp;
using namespace mgmp::steam;
using Bytes = std::vector<uint8_t>;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "failed %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

namespace {
constexpr uint64_t me = room::kIndividual + 100, partner = room::kIndividual + 200;
constexpr uint64_t stranger = room::kIndividual + 300;
struct Id { int type, size; uint64_t id; uint8_t pad[120]; };
struct Msg { void* data; int size; uint32_t conn; Id peer; };
struct Mail { Bytes data; uint64_t sender; };
std::deque<Mail> inbox;
std::vector<Bytes> frames;
int released, invites, closed;
bool full, revoked;
bool broken, restart_fails;
int restarts, diagnostics, session_resets, final_packets;
int failure=3, sdk_state=5, sdk_reason=5003;
Bytes failed_offer;
struct Callback {
    virtual void run(void*) = 0;
    virtual void run(void*, bool, uint64_t) = 0;
    virtual int size() = 0;
};
Callback *join_cb = nullptr, *session_cb = nullptr;
struct Invitation { uint64_t id; char text[256]; };
bool manual;
int accepts;
#ifdef MGMP_LAB_PAIR
constexpr int lab_channel=0x4d58;
bool lab_fixture=false;
int lab_sends=0;
#endif
std::deque<Mail> sent;
Wire remote;
Msg current;
bool reply(Header h, uint64_t sender = partner) {
    Bytes buf(sizeof(h));
    memcpy(buf.data(), &h, sizeof(h));
    inbox.push_back({buf, sender});
    return true;
}
Header pop(uint64_t id, uint32_t kind, uint32_t magic = room::kMagic) {
    CHECK(!sent.empty() && sent.front().sender == id && sent.front().data.size() >= sizeof(Header));
    Header h;
    memcpy(&h, sent.front().data.data(), sizeof(h));
    sent.pop_front();
    CHECK(h.magic == magic && h.kind == kind);
    return h;
}
void inject(const Bytes& b, size_t start, size_t n) {
    auto h = remote.make(Stream);
    Bytes buf(sizeof(h) + n);
    memcpy(buf.data(), &h, sizeof(h));
    memcpy(buf.data() + sizeof(h), b.data() + start, n);
    inbox.push_back({std::move(buf), partner});
}
void connect(bool host) {
    remote = {};
    remote.hosting = !host;
    remote.local = 123;
    frames.clear();
    reply(remote.offer());
    CHECK(net_steam_start(host, partner));
    CHECK(net_state() == NetState::Connecting);
    if (host) CHECK(invite() && invites == 1);
    net_steam_pump();
    CHECK(net_state() == NetState::Connected && remote.ready && ready());
    CHECK(!invite());
}
}

// Execute the production symbol lookup against this test's own EXE.
#define API extern "C" __declspec(dllexport)
API void* SteamAPI_SteamUser_v023() { return &remote; }
API void* SteamAPI_SteamFriends_v018() { return &remote; }
API void* SteamAPI_SteamNetworkingMessages_SteamAPI_v002() { return &remote; }
API void* SteamAPI_SteamUtils_v010() { return &remote; }
API int SteamAPI_GetHSteamUser() { return 1; }
API void SteamAPI_RegisterCallback(Callback* p, int id) {
    if (id == 337) {
        CHECK(p->size() == sizeof(Invitation));
        join_cb = p;
    } else {
        CHECK(id == 1251 && p->size() == sizeof(Id) && !session_cb);
        session_cb = p;
    }
}
API void SteamAPI_UnregisterCallback(Callback* p) {
    CHECK(p && p == session_cb);
    session_cb = nullptr;
}
API bool SteamAPI_ISteamFriends_RequestUserInformation(void*, uint64_t, bool) { return true; }
API bool SteamAPI_ISteamNetworkingMessages_AcceptSessionWithUser(void*, const Id* v) {
#ifdef MGMP_LAB_PAIR
    if (lab_fixture) {CHECK(v->id==partner); ++accepts; return true;}
#endif
    CHECK(v->id == stranger);
    ++accepts;
    return true;
}
API uint32_t SteamAPI_ISteamUtils_GetAppID(void*) { return 686060; }
API bool SteamAPI_ISteamUser_BLoggedOn(void*) { return true; }
API uint64_t SteamAPI_ISteamUser_GetSteamID(void*) { return me; }
API int SteamAPI_ISteamFriends_GetFriendCount(void*, int flags) { CHECK(flags == 4); return 2; }
API uint64_t SteamAPI_ISteamFriends_GetFriendByIndex(void*, int i, int) {
    CHECK(i==0 || i==1);
    return i==0 ? partner+1 : partner;
}
API const char* SteamAPI_ISteamFriends_GetFriendPersonaName(void*, uint64_t id) {
    return id==partner ? "Player" : "Another";
}
API bool SteamAPI_ISteamFriends_GetFriendGamePlayed(void*, uint64_t id, void* data) {
    const uint64_t game=id==partner ? 686060 : 1;
    std::memcpy(data,&game,sizeof(game));
    return true;
}
API bool SteamAPI_ISteamFriends_HasFriend(void*, uint64_t id, int flags) { return !revoked && id == partner && flags == 4; }
API bool SteamAPI_ISteamFriends_InviteUserToGame(void*, uint64_t id, const char* text) {
    CHECK(id == partner && text == std::string("+mgmp_join ") + std::to_string(me));
    ++invites;
    return true;
}
API void SteamAPI_SteamNetworkingIdentity_SetSteamID64(Id* v, uint64_t id) { v->id = id; }
API uint64_t SteamAPI_SteamNetworkingIdentity_GetSteamID64(const Id* v) { return v->id; }
API bool SteamAPI_ISteamNetworkingMessages_CloseChannelWithUser(void*, const Id* v, int channel) {
#ifdef MGMP_LAB_PAIR
    if (lab_fixture) {CHECK(v->id==partner && channel==lab_channel); ++closed; return true;}
#endif
    CHECK((manual || v->id == partner) && channel == 0x4d47);
    ++closed;
    return true;
}
API bool SteamAPI_ISteamNetworkingMessages_CloseSessionWithUser(void*, const Id* v) {
    CHECK((manual || v->id==partner) && broken && failure==35 && (sdk_state==4 || sdk_state==5));
    ++session_resets;
    return true;
}
API int SteamAPI_ISteamNetworkingMessages_GetSessionConnectionInfo(void*, const Id*, void* info, void* quick) {
    CHECK(info && !quick);
    ++diagnostics;
    std::memcpy(static_cast<uint8_t*>(info)+180,&sdk_reason,4);
    return sdk_state;
}
API int SteamAPI_ISteamNetworkingMessages_SendMessageToUser(void*, const Id* v, const void* p,
                                                             uint32_t size, int flags, int channel) {
#ifdef MGMP_LAB_PAIR
    if (lab_fixture) {
        CHECK(channel==lab_channel && v->id==partner && size==sizeof(pair::Header));
        pair::Header h;
        std::memcpy(&h,p,size);
        ++lab_sends;
        if (flags==(8|1|32)) {
            CHECK(broken && h.type==pair::Type::Hello && !h.call.id && !h.size);
            ++restarts;
            if (restart_fails) return failure;
            broken=false;
        } else CHECK(flags==(8|1));
        if (broken) return failure;
        const auto* data=static_cast<const uint8_t*>(p);
        sent.push_back({Bytes(data,data+size),v->id});
        return 1;
    }
#endif
    CHECK((manual || v->id == partner) && channel == 0x4d47);
    if (flags == (8|32)) {
        CHECK(broken && size==sizeof(Header) && failed_offer.size()==size &&
              !memcmp(p,failed_offer.data(),size));
        ++restarts;
        if (restart_fails) return failure;
        broken = false;
    } else {
        if (flags==(8|1)) {
            CHECK(size==sizeof(Header));
            Header h;
            memcpy(&h,p,size);
            CHECK((h.magic==kMagic && h.kind==Bye) ||
                  (h.magic==room::kMagic && h.kind==room::Cancel));
            ++final_packets;
        } else CHECK(flags==8);
        if (broken) {
            failed_offer.assign((const uint8_t*)p,(const uint8_t*)p+size);
            return failure;
        }
    }
    if (full) return 25;
    if (manual) {
        const auto* data = (const uint8_t*)p;
        sent.push_back({Bytes(data, data+size), v->id});
        return 1;
    }
    bool accepted = false;
    const char* err = remote.receive((const uint8_t*)p, size, [](Header h) { return reply(h); },
        [](const uint8_t* data, uint32_t n) {
            frames.emplace_back(data, data + n);
            return true;
        }, accepted);
    CHECK(!err || !strcmp(err, "Steam friend disconnected"));
    return 1;
}
API int SteamAPI_ISteamNetworkingMessages_ReceiveMessagesOnChannel(void*, int channel, Msg** out, int n) {
#ifdef MGMP_LAB_PAIR
    if (lab_fixture) CHECK(n==1 && channel==lab_channel);
    else
#endif
    CHECK(n == 1 && channel == 0x4d47);
    if (inbox.empty()) return 0;
    current.peer.id = inbox.front().sender;
    current.data = inbox.front().data.data();
    current.size = int(inbox.front().data.size());
    *out = &current;
    return 1;
}
API void SteamAPI_SteamNetworkingMessage_t_Release(Msg* p) {
    CHECK(p == &current);
    ++released;
    inbox.pop_front();
}

void room_tests() {
    // Only a matching Steam invitation from a current friend is surfaced.
    listen_for_invites();
    CHECK(join_cb);
    Invitation invitation{partner};
    sprintf_s(invitation.text, "+mgmp_join %llu", (unsigned long long)stranger);
    join_cb->run(&invitation);
    CHECK(!invited_by());
    invitation.id = stranger;
    join_cb->run(&invitation);
    CHECK(!invited_by());
    invitation.id = partner;
    sprintf_s(invitation.text, "+mgmp_join %llu", (unsigned long long)partner);
    join_cb->run(&invitation);
    CHECK(invited_by() == partner);
    dismiss_invite();
    CHECK(!invited_by());

    manual = true;
    CHECK(!net_steam_start(false, 0, "") && !active());
    CHECK(!net_steam_start(false, 0, "oops") && !active());
    CHECK(net_steam_start(true, 0, "") && in_room() && session_cb && !peer_id());
    room::Code code{};
    CHECK(!room::decode(room_code(), time(nullptr), code) && code.host == me && code.token);
    const std::string old = room_code();
    CHECK(!invite() && !ready() && room_seconds_left() > 0);
    Id applicant{0,0,stranger};
    session_cb->run(&applicant);
    reply({room::kMagic, room::Ask, 42, code.token ^ 1}, stranger);
    reply({kMagic, Guest, 42, 0}, stranger);
    reply({kMagic, Ack, 42, 0}, stranger);
    net_steam_pump();
    CHECK(accepts == 1 && !ready() && requests().empty());
    pop(stranger, room::Expired);
    reply({room::kMagic, room::Ask, 42, code.token}, stranger);
    reply({room::kMagic, room::Ask, 42, code.token}, stranger);
    net_steam_pump();
    const auto waiting = pop(stranger, room::Waiting);
    pop(stranger, room::Waiting);
    CHECK(requests().size() == 1 && !ready() && sent.empty());
    // Even if the applicant knows the epoch in Waiting, it cannot force ACK.
    reply({kMagic, Ack, 42, waiting.source}, stranger);
    net_steam_pump();
    const uint8_t ping = MSG_PING;
    CHECK(!ready() && !peer_id() && !net_send(&ping, 1));
    CHECK(decide(stranger, 42, false));
    pop(stranger, room::Reject);
    CHECK(requests().empty() && !decide(stranger, 42, true));
    reply({room::kMagic, room::Ask, 42, code.token}, stranger);
    net_steam_pump();
    pop(stranger,room::Reject);
    CHECK(requests().empty());
    reply({room::kMagic, room::Ask, 66, code.token}, stranger);
    net_steam_pump();
    pop(stranger,room::Waiting);
    CHECK(decide(stranger,66,true));
    pop(stranger,room::Admit);
    reply({room::kMagic,room::Cancel,66,code.token},stranger);
    net_steam_pump();
    CHECK(in_room() && !peer_id() && !ready());
    reply({room::kMagic, room::Ask, 43, code.token}, stranger);
    reply({room::kMagic, room::Ask, 44, code.token}, partner);
    net_steam_pump();
    pop(stranger, room::Waiting);
    pop(partner, room::Waiting);
    CHECK(requests().size() == 2 && !decide(stranger, 42, true));
    CHECK(decide(stranger, 43, true) && requests().empty() && !ready());
    auto admit = pop(stranger, room::Admit);
    pop(partner, room::Full);
    reply({kMagic, Ack, 43, admit.source}, partner);
    reply({kMagic, Ack, 42, admit.source}, stranger);
    net_steam_pump();
    CHECK(!ready());
    reply({kMagic, Ack, 43, admit.source}, stranger);
    net_steam_pump();
    pop(stranger, Ack, kMagic);
    CHECK(ready() && peer_id() == stranger && net_peer_count() == 0);
    // Approval establishes transport. A compatible game HELLO is still required.
    CHECK(!net_send(&ping,1) && !net_send_welcome_to(1,Welcome{}));
    reply({room::kMagic, room::Ask, 45, code.token}, partner);
    net_steam_pump();
    pop(partner, room::Full);
    stop(true);
    pop(stranger, Bye, kMagic);
    net_shutdown();
    CHECK(!session_cb && !in_room() && !net_steam_start(false, 0, old.c_str()));

    code.host = stranger;
    auto join = room::encode(code);
    broken = true;
    const int previous = restarts;
    CHECK(net_steam_start(false, 0, join.c_str()));
    CHECK(!broken && restarts==previous+1 && !room_request_delivered());
    auto ask = pop(stranger, room::Ask);
    CHECK(ask.destination == code.token);
    reply({kMagic, Host, 5678, 0}, stranger);
    reply({kMagic, Ack, 5678, ask.source}, stranger);
    reply({room::kMagic, room::Admit, 5678, ask.source}, partner);
    reply({room::kMagic, room::Reject, 5678, ask.source-1}, stranger);
    net_steam_pump();
    CHECK(!ready() && active() && sent.empty());
    CHECK(!room_request_delivered());
    reply({room::kMagic, room::Waiting, 5678, ask.source}, stranger);
    net_steam_pump();
    CHECK(room_request_delivered() && !ready() && !net_send(&ping,1));
    reply({room::kMagic, room::Admit, 5678, ask.source}, stranger);
    net_steam_pump();
    CHECK(pop(stranger, Ack, kMagic).destination == 5678 && !ready());
    reply({kMagic, Ack, 5678, ask.source}, stranger);
    net_steam_pump();
    CHECK(ready());
    reply({kMagic, Bye, 5678, ask.source}, stranger);
    net_steam_pump();
    CHECK(!active() && net_state() == NetState::Failed);
    net_shutdown();
    CHECK(!room_request_delivered());
    sent.clear();
    for (auto kind : {room::Full, room::Expired, room::Reject}) {
        CHECK(net_steam_start(false, 0, join.c_str()));
        auto attempt = pop(stranger, room::Ask);
        reply({room::kMagic, kind, 101, attempt.source}, stranger);
        net_steam_pump();
        CHECK(!active() && net_state() == NetState::Failed);
        pop(stranger, room::Cancel);
        net_shutdown();
    }
}

void slow_invite_tests() {
    manual = true;
    sent.clear();
    inbox.clear();
    CHECK(net_steam_start(true,partner) && invite());
    const auto first=pop(partner,Host,kMagic);
    const auto count=restarts;
    CHECK(friend_seconds_left()>85);
    for (int i=0;i<5;++i) {
        test_clock_offset+=12000;
        broken=true;
        net_steam_pump();
        CHECK(active() && !ready() && restarts==count+i+1 && !broken);
        CHECK(pop(partner,Host,kMagic).source==first.source);
        CHECK(sent.empty() && !net_peer_count());
    }
    CHECK(friend_seconds_left()<=30);
    // The peer only received our last offer. Its ACK must be confirmed
    // before HELLO even if its own offer was lost on the previous channel.
    reply({kMagic,Ack,987,first.source});
    net_steam_pump();
    CHECK(ready() && !friend_seconds_left());
    CHECK(pop(partner,Ack,kMagic).destination==987);
    reply({kMagic,Ack,987,first.source});
    net_steam_pump();
    CHECK(sent.empty());
    net_shutdown();
    sent.clear();
    CHECK(net_steam_start(true,partner));
    test_clock_offset+=91000;
    net_steam_pump();
    CHECK(!active() && net_state()==NetState::Failed && restarts==count+5);
    net_shutdown();
    // Repeated failures that aren't the observed timeout still fail closed.
    broken=true;
    CHECK(net_steam_start(false,partner));
    test_clock_offset+=12000;
    sdk_reason=4001;
    broken=true;
    net_steam_pump();
    CHECK(!active() && net_state()==NetState::Failed && restarts==count+6);
    net_shutdown();
    broken=false;
    sdk_reason=5003;
    test_clock_offset=0;
}

#ifdef MGMP_LAB_PAIR
void paired_start() {
    lab_fixture=true;
    constexpr uint64_t begin=10000;
    const pair::Access guest{partner,{22,33},{44,55},begin+pair::max_age,partner};
    const pair::Access host{me,{22,33},{},begin+pair::max_age,partner};
    pair::Link g;
    CHECK(g.start(guest,me,begin) && lab_open(g));
    // The other machine is still waiting on Steam. Several SDK transports
    // time out before its game even reaches the menu.
    for (int elapsed=0;elapsed<46000;elapsed+=250) {
        if (elapsed%10000==0) {
            broken=true;
            failure=elapsed?35:3;
        }
        lab_pump(g,begin+elapsed);
        CHECK(g.active() && !g.ready() && !g.frozen());
        for (const auto& m:sent) {
            pair::Header h;
            std::memcpy(&h,m.data.data(),sizeof h);
            CHECK(h.type==pair::Type::Hello && h.ticket==guest.ticket && h.guest==guest.guest &&
                  h.stamp==begin+elapsed && !h.call.id && !h.size);
        }
        sent.clear();
    }
    CHECK(restarts==5 && !session_resets && diagnostics==5 && lab_sends==51);
    auto transport=[&](pair::Link& link,uint64_t t,int rc) {
        pair::Envelope e;
        e.action=pair::Action::Poll;
        pair::Reply r;
        link.handle(e,r,t,false);
        CHECK(!r.size);
        link.handle(e,r,t,true);
        pair::Transport stats;
        CHECK(r.size==sizeof(stats));
        std::memcpy(&stats,r.text,r.size);
        CHECK(stats.hello_restarts==5 && stats.result==rc && stats.state==5 && stats.reason==5003);
    };
    transport(g,begin+46000,35);
    pair::Header welcome;
    welcome.type=pair::Type::Welcome;
    welcome.ticket=guest.ticket;
    welcome.guest=guest.guest;
    welcome.stamp=100;
    welcome.echo=begin+45000;
    auto queue=[&](uint64_t sender) {
        Bytes payload(sizeof(welcome));
        std::memcpy(payload.data(),&welcome,sizeof welcome);
        inbox.push_back({payload,sender});
    };
    queue(stranger);
    lab_pump(g,begin+46000);
    CHECK(!g.ready());
    queue(partner);
    lab_pump(g,begin+46250);
    CHECK(g.ready());
    // A broken live link, an unbound invitation, non-timeout, queue
    // pressure and remote close never receive this permission.
    broken=true;
    lab_pump(g,begin+46500);
    CHECK(!g.active() && restarts==5);
    transport(g,begin+46500,35);
    for (int i=0;i<4;++i) {
        auto access=guest;
        if (i==0) access.expected_peer=0;
        sdk_state=i==1?4:5;
        sdk_reason=i==2?5004:5003;
        failure=i==3?25:35;
        pair::Link bad;
        CHECK(bad.start(access,me,begin) && lab_open(bad));
        lab_pump(bad,begin);
        CHECK(!bad.active() && restarts==5);
    }
    sdk_reason=5003;
    failure=35;
    pair::Link idle;
    CHECK(idle.start(guest,me,begin) && lab_open(idle));
    lab_pump(idle,begin);
    CHECK(idle.active() && restarts==6);
    lab_pump(idle,begin+pair::invite_age);
    CHECK(!idle.active() && restarts==6);
    broken=restart_fails=true;
    pair::Link fail;
    CHECK(fail.start(guest,me,begin) && lab_open(fail));
    lab_pump(fail,begin);
    CHECK(!fail.active() && restarts==7);
    broken=restart_fails=false;
    // Host accepts a pre-existing session only from the pinned guest.
    pair::Link h;
    CHECK(h.start(host,me,begin) && lab_open(h));
    CHECK(accepts==1 && session_cb);
    Id other{0,0,stranger};
    session_cb->run(&other);
    lab_pump(h,begin);
    CHECK(!h.peer() && accepts==1);
    lab_close(h);
    CHECK(!session_cb && !session_resets);
}
#endif

// One admitted guest. Compare the actual queued payload with each wire encoder.
static void verify_variable_frames() {
    uint8_t data[]{3, 7, 11};
    auto expect = [](const auto& msg, auto encode, bool queued) {
        const size_t before = frames.size();
        Bytes expected(512);
        expected[0] = kHostPeer;
        const auto n = encode(expected.data()+1, 511, msg);
        CHECK(queued && n);
        expected.resize(n+1);
        net_steam_pump();
        CHECK(frames.size() == before+1 && frames.back() == expected);
    };
    SaveFileMsg save{}; save.size = sizeof(data); save.data = data;
    HouseInterstitialsMsg scene{2, sizeof(data), data};
    HouseFurnitureMsg furniture{5, sizeof(data), data};
    HouseBaselineMsg base{};
    // A missing recipient must never turn a targeted send into a broadcast.
    CHECK(!net_send_savefile_to(kNoPeer, save) && !net_send_house_baseline_to(kNoPeer, base));
    CHECK(!net_send_house_interstitials_to(kNoPeer, scene) && !net_send_house_furniture_to(kNoPeer, furniture));
    CHECK(!net_send_savefile(SaveFileMsg{}));
    expect(save, enc_savefile, net_send_savefile_to(1, save));
    expect(scene, enc_house_interstitials, net_send_house_interstitials(scene));
    expect(furniture, enc_house_furniture, net_send_house_furniture_to(1, furniture));
    expect(base, enc_house_baseline, net_send_house_baseline_to(1, base));
    HousePoseMsg pose{};
    expect(pose, enc_house_pose, net_send_house_pose(pose));
    CatDataMsg cat{}; cat.size = sizeof(data); cat.data = data;
    expect(cat, enc_catdata, net_send_catdata(cat));
    expect(cat, enc_catdata, net_send_catdata(cat, 1));
    RunHistMsg history{}; history.size = sizeof(data); history.data = data;
    expect(history, enc_runhist, net_send_runhist(history));
    InventoryMsg inv{}; inv.size[0] = sizeof(data); inv.data[0] = data;
    expect(inv, enc_inventory, net_send_inventory(inv));
    StateDumpMsg dump{9, 10, 1, sizeof(data), sizeof(data), data};
    expect(dump, enc_statedump, net_send_statedump(dump));
}

int main(int argc,char** argv) {
#ifdef MGMP_LAB_PAIR
    if (argc==2 && !std::strcmp(argv[1],"--paired-start")) {
        paired_start();
        return 0;
    }
#endif
    std::vector<Friend> list;
    CHECK(!friends(list) && list.size()==2 && list[0].id==partner &&
          list[0].playing && !list[1].playing);
    CHECK(!net_steam_start(true, 999) && !active());
    connect(true);
    NetMsg m{};
    CHECK(!net_poll(m) && !net_peer_count() && frames.empty());
    Bytes hello(128);
    uint32_t hello_len = enc_hello(hello.data()+5,123,Hello{})+1;
    memcpy(hello.data(),&hello_len,4);
    inject(hello,0,hello_len+4);
    net_steam_pump();
    CHECK(net_poll(m) && m.type == MSG_HELLO && m.from == 1);
    CHECK(net_send_welcome_to(m.from,Welcome{}));
    net_steam_pump();
    CHECK(net_poll(m) && m.type == MSG_PEERS && m.peers.count == 2);
    CHECK(frames.size() == 2 && frames[0][1] == MSG_PEERS && frames[1][1] == MSG_WELCOME);
    // Wrong sender and stale epoch must never reach the game's decoder.
    inbox.push_back({Bytes{42}, 999});
    reply({room::kMagic,room::Expired,123,456});
    auto stale = remote.make(Bye);
    --stale.destination;
    reply(stale);
    Bytes ping{2, 0, 0, 0, kHostPeer, MSG_PING};
    inject(ping, 0, 2);
    inject(ping, 2, 4);
    net_steam_pump();
    CHECK(net_poll(m) && m.type == MSG_PING && m.from == 1 && !net_poll(m));
    CHECK(released == 8);
    Bytes data(kMaxSaveBytes, 0x55);
    SaveFileMsg save{};
    save.size = uint32_t(data.size());
    save.data = data.data();
    save.hash = savefile_hash(save.data, save.size);
    full = true;
    CHECK(net_send_savefile(save));
    net_steam_pump();
    CHECK(frames.size() == 2);
    full = false;
    for (int i = 0; i < 20; ++i) net_steam_pump();
    CHECK(frames.size() == 3 && frames[2][1] == MSG_SAVEFILE);
    auto original = frames[2];
    // Loop a tracked decision through the real Steam decoder twice, as if
    // its first acknowledgement never reached the sender. Even identical
    // actions on the same turn need distinct numbers.
    ActionMsg action{};
    action.type=2; action.actor=30; action.turn=1; action.battle_id=24;
    action.tx=5; action.ty=2;
    CHECK(net_send_action(action) && net_send_action(action));
    net_steam_pump();
    CHECK(frames.size()==5 && frames[3]!=frames[4]);
    auto loop=[&](size_t index) {
        Bytes data(4);
        const auto& f=frames.at(index);
        uint32_t length=uint32_t(f.size());
        memcpy(data.data(),&length,4);
        data.insert(data.end(),f.begin(),f.end());
        inject(data,0,data.size());
        net_steam_pump();
    };
    loop(4); // gap
    CHECK(!net_poll(m));
    loop(3);
    CHECK(net_poll(m) && m.type==MSG_ACTION && m.action.actor==30 && !net_poll(m));
    loop(3); // lost receipt
    CHECK(!net_poll(m) && frames.size()==8 && frames[6]==frames[7]);
    loop(4);
    CHECK(net_poll(m) && m.type==MSG_ACTION && m.action.tx==5 && !net_poll(m));
    loop(8); // cumulative receipt for both
    loop(6); // stale acknowledgement
    CHECK(!net_poll(m) && frames.size()==9 && active());
    std::this_thread::sleep_for(std::chrono::milliseconds(800));
    net_steam_pump();
    CHECK(frames.size()==9);
    verify_variable_frames();
    stop(true);
    net_shutdown();
    CHECK(closed == 0 && !active() && final_packets==1);
    drain_closing_channels(0);
    CHECK(closed==0);
    drain_closing_channels(UINT64_MAX);
    CHECK(closed==1);

    connect(false);
    Bytes encoded(4 + original.size());
    uint32_t length = uint32_t(original.size());
    memcpy(encoded.data(), &length, 4);
    memcpy(encoded.data() + 4, original.data(), length);
    encoded.insert(encoded.end(), ping.begin(), ping.end());
    for (size_t pos = 0; pos < encoded.size(); pos += kChunk)
        inject(encoded, pos, (std::min)(encoded.size() - pos, size_t(kChunk)));
    net_steam_pump();
    net_steam_pump();
    CHECK(net_poll(m) && m.type == MSG_SAVEFILE && m.from == kHostPeer);
    CHECK(m.savefile.size == data.size() && !memcmp(m.savefile.data, data.data(), data.size()));
    net_msg_release(m);
    CHECK(net_poll(m) && m.type == MSG_PING && !net_poll(m));
    inject(Bytes{255,255,255,255}, 0, 4);
    net_steam_pump();
    CHECK(!active() && net_state() == NetState::Failed);
    drain_closing_channels(UINT64_MAX);
    CHECK(closed==2);
    net_shutdown();
    connect(false);
    reply(remote.make(Bye));
    net_steam_pump();
    CHECK(!active() && net_state() == NetState::Failed && inbox.empty());
    net_shutdown();
    revoked = true;
    CHECK(!net_steam_start(false, partner) && !active());
    revoked = false;
    remote = {};
    remote.local = 567;
    auto other_host = remote.offer();
    other_host.kind = Host;
    reply(other_host);
    CHECK(net_steam_start(true, partner));
    net_steam_pump();
    CHECK(!active() && net_state() == NetState::Failed);
    CHECK(!strcmp(net_error(), "choose opposite Steam roles"));
    net_shutdown();
    inbox.clear();
    // Steam may keep returning NoConnection after a role collision, even
    // after CloseChannelWithUser. Correct roles should recover in-process.
    broken = true;
    connect(false);
    CHECK(!broken && restarts==1 && diagnostics==1);
    broken = true;
    CHECK(net_send_hello(Hello{}));
    net_steam_pump();
    CHECK(!active() && net_state()==NetState::Failed && restarts==1);
    net_shutdown();
    inbox.clear();
    restart_fails = true;
    CHECK(!net_steam_start(true,partner) && !active() && restarts==2);
    restart_fails = false;
    broken = false;
    net_shutdown();
    // The real A/B clients returned 35 / 5 / 5003 on role reversal.
    // Exercise exact opening-packet replay and make sure closing the old
    // private channel never cuts off a new session to that same account.
    failure = 35;
    broken = true;
    connect(false);
    CHECK(restarts==3 && session_resets==1 && !broken);
    stop(true);
    net_shutdown();
    const int before_close=closed;
    connect(false);
    drain_closing_channels(UINT64_MAX);
    CHECK(ready() && closed==before_close);
    broken=true;
    CHECK(net_send_hello(Hello{}));
    net_steam_pump();
    CHECK(!active() && net_state()==NetState::Failed && restarts==3 && session_resets==1);
    net_shutdown();
    sdk_state=3;
    connect(false);
    CHECK(!broken && session_resets==1 && restarts==4);
    const int before_bye=final_packets;
    reply(remote.make(Bye));
    net_steam_pump();
    CHECK(!active() && final_packets==before_bye);
    net_shutdown();
    sdk_state=5;
    broken=restart_fails=true;
    CHECK(!net_steam_start(true,partner) && !active() && restarts==5 && session_resets==2);
    net_shutdown();
    broken=restart_fails=false;
    // Also exercise 35 for a non-friend room. No permission to send game
    // data until the host accepted this particular request.
    room_tests();
    CHECK(session_resets==3);
    slow_invite_tests();
    std::puts("Steam fixture passed");
}
