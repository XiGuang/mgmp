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
                if (room::individual(id) && id!=bridge.owner()) api.accept(api.messages,&incoming[i]);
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
    bridge.flush(now,offer,[](uint64_t dst,const pair::Header& h,const char* p) {
        Identity id{};
        api.set_id(&id,dst);
        char frame[sizeof(h)+rpc::max_response];
        std::memcpy(frame,&h,sizeof h);
        if (h.size) std::memcpy(frame+sizeof h,p,h.size);
        return api.send(api.messages,&id,frame,uint32_t(sizeof h+h.size),
                        kReliable|kNoNagle,kLabChannel)==kOK;
    });
    if (!bridge.active()) lab_close(bridge);
}
