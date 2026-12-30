#pragma once
// Rehearse the same Box and Vote protocol from two independent images.
// Nothing here opens a slot, starts a game or writes a checkpoint.
#include "mgmp_route_vote.h"
#include <cstdlib>
#include <memory>
#include <set>

namespace save_pair {
using namespace mgmp::expedition;
struct Error {const char* reason;};
inline void need(bool ok,const char* reason) {if (!ok) throw Error{reason};}
constexpr uint64_t run=1;
struct Peer {
    Trip trip;
    Box box;
    route::Vote vote;
    Loadout kit;
    uint8_t mask=0;

    void begin(const Bytes& image,const std::array<unsigned,2>& ids,bool guest) {
        trip.begin(guest,run);
        need(!trip.enter_home({},0,&image) && !starting_routes(image,mask),"home_required");
        const auto& home=trip.home();
        Pair selected;
        for (unsigned i=0;i<2;++i) {
            need(ids[i]<home.cats.size(),"invalid_pair");
            selected[i]=home.cats[ids[i]].cat;
        }
        need(!trip.depart(selected,image) && trip.stage()==Stage::Prep,"selection_changed");
        box.begin(guest,run);
    }
    void departure(const Bytes& checkpoint) {
        need(!private_launch(checkpoint,trip.selected(),kit),"private_launch_rejected");
        need(!verify_private_loadout(trip.baseline(),trip.selected(),kit),"loadout_rejected");
    }
};

inline void deliver(const mgmp::ExpeditionMsg& frame,Box& other) {
    Bytes encoded(frame.size[0]+64);
    auto n=mgmp::enc_expedition(encoded.data(),uint32_t(encoded.size()),frame);
    mgmp::Reader r(encoded.data(),n);
    mgmp::ExpeditionMsg copy{};
    const bool ok=n && r.u8v()==mgmp::MSG_EXPEDITION && mgmp::dec_expedition(r,copy);
    std::unique_ptr<uint8_t,decltype(&std::free)> buffer(copy.data,std::free);
    need(ok && other.receive(copy),"box_exchange_failed");
}
inline void send(const mgmp::RouteFrame& frame,Peer& to,mgmp::RouteFrame& reply) {
    uint8_t bytes[mgmp::kRouteBytes]{};
    mgmp::RouteFrame copy{};
    const bool host=to.trip.guest();
    need(mgmp::encode_route(frame,host,bytes) && mgmp::decode_route(bytes,sizeof bytes,host,copy) &&
         to.vote.receive(copy,reply),"route_exchange_failed");
}

inline void agree(Peer& h,Peer& g,uint8_t act,uint8_t difficulty) {
    std::set<uint64_t> identities;
    for (auto* peer:{&h,&g}) {
        auto& other=peer==&h?g:h;
        mgmp::ExpeditionMsg m{};
        Bytes bytes;
        need(peer->box.change(peer->trip.selected(),uint32_t(peer->trip.home().day),m,bytes),
             "box_selection_failed");
        deliver(m,other.box);
        for (const auto& c:peer->box.local().info)
            need(c.identity && identities.insert(c.identity).second,"overlapping_cats");
    }
    const auto roster=h.box.fingerprint();
    need(roster && roster==g.box.fingerprint(),"roster_changed");
    for (auto* peer:{&h,&g}) {
        auto& other=peer==&h?g:h;
        for (unsigned i=0;i<2;++i)
            need(same_box_cat(peer->trip.selected()[i],other.box.remote().cats[i]),"owner_changed");
        mgmp::ExpeditionMsg m{};
        need(peer->box.ready(m),"box_ready_failed");
        deliver(m,other.box);
    }
    need(h.box.together() && g.box.together(),"ready_unconfirmed");
    const auto host=h.vote.begin(false,run,roster,h.mask),guest=g.vote.begin(true,run,roster,g.mask);
    mgmp::RouteFrame r{},proposal{},accept{},lock{},ack{},commit{};
    send(host,g,r);
    send(guest,h,proposal);
    if (proposal.op==mgmp::RouteOp{})
        need(h.vote.select(act,difficulty,proposal),"route_unavailable");
    need(proposal.act==act && proposal.difficulty==difficulty,"route_unavailable");
    send(proposal,g,accept);
    if (accept.op==mgmp::RouteOp{})
        need(g.vote.select(act,difficulty,accept),"route_unavailable");
    send(accept,h,lock);
    send(lock,g,ack);
    send(ack,h,commit);
    send(commit,g,r);
    for (auto* peer:{&h,&g}) {
        const auto view=peer->vote.view();
        need(peer->vote.agreed() && view.act==act && view.difficulty==difficulty &&
             peer->vote.take_prep(true,roster),"route_not_agreed");
    }
}

// Historical private starts only. Never synthesize a map or an action.
inline size_t replay(Peer& h,Peer& g,const Bytes& host,const Bytes& guest) {
    h.departure(host);
    g.departure(guest);
    for (auto* peer:{&g,&h}) {
        auto& other=peer==&h?g:h;
        mgmp::ExpeditionMsg m{};
        Bytes bytes;
        need(peer->vote.matches(peer->kit.route),"actual_route_changed");
        need(peer->box.prepare(peer->kit,m,bytes),"loadout_prepare_failed");
        deliver(m,other.box);
    }
    Bytes sandbox;
    Keys keys{};
    need(!merge_launch(host,h.box.kits(),keys,sandbox),"joint_launch_rejected");
    for (auto* peer:{&h,&g}) {
        Party party;
        need(!inspect_launch(sandbox,peer->box.kits(),keys,party) && valid_map(sandbox,party),
             "joint_inspection_failed");
        for (unsigned i=0;i<4;++i)
            need(party.identities[i]==(i<2?h:g).box.local().info[i%2].identity,"owner_changed");
    }
    return h.kit.bag.size()+g.kit.bag.size();
}
} // namespace save_pair
