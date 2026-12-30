// Only MGMP_LAB_PAIR. Same SDK binding and frame thread as mgmp_steam.cpp.
// Never interpret a game packet as a station packet, or vice versa.
namespace {
constexpr int kLabChannel=0x4d58;
static_assert(kLabChannel!=kChannel);
OnSession lab_session;
bool lab_listening=false;
void lab_unsubscribe() {
    if (lab_listening && steam_module()) api.unsubscribe(&lab_session);
    lab_listening=false;
}
}
bool lab_open(pair::Link& bridge) {
    if (active() || !bridge.active() || !steam_module() || bind_api() ||
        api.id(api.user)!=bridge.owner()) return false;
    if (bridge.hosting()) {
        lab_session.take(nullptr);
        lab_session.number=1251;
        api.subscribe(&lab_session,lab_session.number);
        lab_listening=true;
        // The guest may have sent before the host reached the menu and
        // subscribed. A pending SDK session cannot stand in for a ticket.
        if (bridge.expected_peer()) {
            Identity id{};
            api.set_id(&id,bridge.expected_peer());
            api.accept(api.messages,&id);
        }
    }
    return true;
}
void lab_close(pair::Link& bridge) {
    lab_unsubscribe();
    if (bridge.peer() && api.messages && steam_module()) {
        Identity id{};
        api.set_id(&id,bridge.peer());
        api.close(api.messages,&id,kLabChannel);
    }
    bridge.stop();
}
void lab_pump(pair::Link& bridge,uint64_t now) {
    bridge.advance(now);
    if (!bridge.active() || !steam_module() || !api.online(api.user) ||
        api.id(api.user)!=bridge.owner()) return lab_close(bridge);
    if (lab_listening) {
        if (bridge.peer()) lab_unsubscribe();
        else {
            // Accept transport to read the one-time invitation only. Nothing
            // is delivered to a station until both halves have been checked.
            Identity incoming[16];
            const int n=lab_session.take(incoming);
            for (int i=0;i<n;++i) {
                auto id=api.get_id(&incoming[i]);
                if (room::individual(id) && id!=bridge.owner() &&
                    (!bridge.expected_peer() || bridge.expected_peer()==id))
                    api.accept(api.messages,&incoming[i]);
            }
        }
    }
    for (int i=0;i<8;++i) {
        Message* m=nullptr;
        int n=api.receive(api.messages,kLabChannel,&m,1);
        if (!n) break;
        if (n<0 || !m) return lab_close(bridge);
        struct Release {Message* m; ~Release() {api.release(m);}} release{m};
        if (m->size>0) bridge.receive(api.get_id(&m->peer),m->data,size_t(m->size),now);
    }
    if (active() && (!in_room() || (selected && selected!=bridge.peer()))) bridge.freeze();
    const auto offer=in_room() && wire.hosting && !selected ? door.code:room::Code{};
    bridge.flush(now,offer,[&bridge](uint64_t dst,const pair::Header& h,const char* p) {
        Identity id{};
        api.set_id(&id,dst);
        char frame[sizeof(h)+rpc::max_response];
        std::memcpy(frame,&h,sizeof h);
        if (h.size) std::memcpy(frame+sizeof h,p,h.size);
        const auto send=[&](int extra) {
            return api.send(api.messages,&id,frame,uint32_t(sizeof h+h.size),
                            kReliable|kNoNagle|extra,kLabChannel);
        };
        int rc=send(0);
        if (rc==kOK) return true;
        ConnectionInfo info{};
        int state=api.connection_info?api.connection_info(api.messages,&id,&info,nullptr):-1;
        // Only acknowledge a local transport timeout while sending a
        // credential-rotated, empty Hello to the original host. Never
        // reset a shared Steam session, retry a call or extend the lease.
        const bool retry=!active() && bridge.resuming() && dst==bridge.expected_peer() &&
            h.type==pair::Type::Hello && !h.size && !h.call.id &&
            (rc==kNoConnection || rc==kConnectFailed) &&
            state==kProblemDetectedLocally && info.end_reason==5003;
        bridge.failed_send(h.type,rc,state,info.end_reason,retry);
        if (!retry) return false;
        rc=send(kAutoRestartBrokenSession);
        if (rc==kOK) return true;
        info={};
        state=api.connection_info?api.connection_info(api.messages,&id,&info,nullptr):-1;
        bridge.failed_send(h.type,rc,state,info.end_reason,false);
        return false;
    });
    if (!bridge.active()) lab_close(bridge);
}
