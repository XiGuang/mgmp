// Exercise the model and both ends of the P57 vote without game functions.
#include "mgmp_route_vote.h"
#include <cstdio>
#include <cstdlib>
using namespace mgmp::expedition::route;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr,"line %d: %s\n",__LINE__,#x); std::exit(1); } } while(0)
namespace {
const Choice alley{"alley.gon",0},desert{"desert.gon",0},hard{"desert.gon",1};
const Options regular{true,{alley,desert,hard}},direct{true,{alley}};
struct Pair {
    Revisions versions{11,37};
    Agreement host,guest;
    Pair(Options a=regular,Options b=regular)
        :host(false,99,777,versions,a,b),guest(true,99,777,versions,b,a) {}
    void propose(Choice route) {
        CHECK(host.propose(route));
        CHECK(guest.receive_proposal(host.proposal()));
        CHECK(!guest.receive_proposal(host.proposal()));
        CHECK(guest.accept(route));
        CHECK(!guest.receive(Step::Accept,host.proposal()));
        CHECK(!host.receive(Step::Acknowledge,guest.proposal()));
    }
    void lock() {
        CHECK(host.receive(Step::Accept,guest.proposal()));
        CHECK(!host.receive(Step::Accept,guest.proposal()));
        CHECK(!guest.receive(Step::Commit,host.proposal()));
        CHECK(guest.receive(Step::Lock,host.proposal()));
        CHECK(!guest.receive(Step::Lock,host.proposal()));
    }
    void commit() {
        CHECK(host.receive(Step::Acknowledge,guest.proposal()));
        CHECK(!host.receive(Step::Acknowledge,guest.proposal()));
        CHECK(guest.receive(Step::Commit,host.proposal()));
        CHECK(!guest.receive(Step::Commit,host.proposal()));
    }
};

void check_vote() {
    using mgmp::RouteFrame;
    using mgmp::RouteOp;
    using mgmp::expedition::RoutePhase;
    Vote h,g;
    auto hm=h.begin(false,99,777,7),gm=g.begin(true,99,777,3);
    RouteFrame r{},p{},a{},lock{},ack{},commit{};
    CHECK(!h.select(1,0,r) && !g.matches("alley.gon"));
    auto bad=gm;
    bad.mask=5;
    CHECK(!h.receive(bad,r));
    bad=gm; ++bad.roster;
    CHECK(!h.receive(bad,r));
    CHECK(h.receive(gm,r) && g.receive(hm,r) && h.receive(gm,r));
    CHECK(!h.receive(hm,r) && !h.select(3,0,r) && !g.select(2,4,r));
    CHECK(h.select(2,1,p) && !h.receive(p,r) && g.receive(p,r));
    bad=p; bad.difficulty=2;
    CHECK(!g.receive(bad,r));
    CHECK(g.select(2,2,a) && a.op==RouteOp::Suggest && h.receive(a,r));
    CHECK(!h.agreed() && h.view().suggested_difficulty==2);
    CHECK(g.select(2,1,a) && a.op==RouteOp::Accept);
    bad=a; bad.difficulty=3;
    CHECK(!h.receive(bad,r));
    CHECK(h.receive(a,lock) && lock.op==RouteOp::Lock && !h.withdraw(r));
    CHECK(g.withdraw(p) && h.receive(p,r) && h.receive(p,r));
    CHECK(g.receive(lock,r) && r.op==RouteOp{} && h.receive(a,r) && r.op==RouteOp{});
    CHECK(h.view().phase==RoutePhase::Editing && g.view().phase==RoutePhase::Editing);

    // A replacement message crosses a withdrawal. The next suggestion
    // belongs to the new revision, even though the peers saw different rounds.
    CHECK(h.select(1,1,p) && g.receive(p,r));
    CHECK(h.select(2,0,p) && g.withdraw(a));
    CHECK(g.receive(p,r) && h.receive(a,r));
    CHECK(g.select(2,3,p) && h.receive(p,r) && h.view().suggestion==2);
    CHECK(h.select(2,3,p) && g.receive(p,r) && r.op==RouteOp{});
    CHECK(!h.agreed() && !g.agreed() && g.select(2,3,a));
    CHECK(h.receive(a,lock) && h.receive(a,r) && r.op==RouteOp{});
    CHECK(g.receive(lock,ack) && g.receive(lock,r) && r.op==RouteOp{});
    CHECK(!g.take_prep(true,777) && !g.withdraw(r));
    CHECK(h.receive(ack,commit) && h.receive(ack,r) && r.op==RouteOp{});
    CHECK(g.receive(commit,r) && g.receive(commit,r) && r.op==RouteOp{});
    for (auto* side:{&g,&h}) {
        CHECK(side->agreed() && side->matches("desert.gon") && side->matches("data/maps/desert"));
        CHECK(!side->matches("alley.gon") && !side->matches("../desert.gon"));
        CHECK(side->take_prep(true,777) && !side->take_prep(true,777));
    }
    hm=h.begin(false,100,778,1); gm=g.begin(true,100,778,1);
    CHECK(g.receive(hm,r) && h.receive(gm,p) && p.op==RouteOp::Propose);
    CHECK(g.receive(p,a) && a.op==RouteOp::Accept && !g.withdraw(r));
    CHECK(h.receive(a,lock) && g.receive(lock,ack) && h.receive(ack,commit) && g.receive(commit,r));
    CHECK(h.matches("alley.gon") && !h.take_prep(true,777) && !h.take_prep(true,778));
    CHECK(g.take_prep(true,778));
}
}
int main() {
    check_vote();
    for (const auto& a:{regular,direct}) for (const auto& b:{regular,direct}) {
        Pair p(a,b);
        CHECK(p.host.allows(desert)==(a.allows(desert)&&b.allows(desert)));
        CHECK(!p.host.allows({"alley.gon",-1}));
        CHECK(!p.guest.propose(alley) && !p.guest.accept(alley));
        p.propose(alley);
        p.lock();
        CHECK(!p.guest.take_start(true,alley,p.versions));
        p.commit();
        for (auto* peer:{&p.host,&p.guest}) {
            CHECK(peer->take_start(true,alley,p.versions));
            CHECK(!peer->take_start(true,alley,p.versions));
            CHECK(peer->matches_launch(alley));
            CHECK(!peer->matches_launch(desert)); // equal on both sides but violates the agreement
        }
    }
    Pair unknown(regular,Options{false,{alley}});
    CHECK(unknown.host.phase()==Phase::Advisory && unknown.guest.phase()==Phase::Advisory);
    CHECK(!unknown.host.propose(alley));
    Pair p;
    CHECK(p.host.propose(desert));
    auto old=p.host.proposal();
    for (int i=0;i<3;++i) {
        auto wrong=old;
        if (i==0) ++wrong.run;
        if (i==1) ++wrong.roster;
        if (i==2) ++wrong.revision[0];
        CHECK(!p.guest.receive_proposal(wrong));
    }
    CHECK(p.guest.receive_proposal(old));
    CHECK(!p.guest.accept(hard));
    CHECK(p.guest.accept(desert));
    p.propose(hard);
    CHECK(!p.host.receive(Step::Accept,old));
    CHECK(!p.guest.receive_proposal(old));
    // The guest backed out before seeing Lock. Invalidate both votes,
    // including a delayed acceptance for the very same route.
    CHECK(p.host.receive(Step::Accept,p.guest.proposal()));
    old=p.host.proposal();
    CHECK(p.guest.revise(false,++p.versions[1]));
    CHECK(!p.guest.receive(Step::Lock,old));
    CHECK(p.host.revise(true,p.versions[1]));
    CHECK(!p.host.revise(true,p.versions[1]-1));
    p.propose(hard);
    CHECK(!p.host.receive(Step::Accept,old));
    p.lock();
    CHECK(!p.guest.revise(false,50) && p.guest.phase()==Phase::Stopped);
    p.host.stop();
    CHECK(!p.host.receive(Step::Acknowledge,p.guest.proposal()));
    for (int failure=0;failure<4;++failure) {
        Pair q;
        q.propose(desert); q.lock(); q.commit();
        if (failure==0) q.guest.stop();
        if (failure==1) ++q.versions[0];
        CHECK(!q.guest.take_start(failure!=2,failure==3?hard:desert,q.versions));
        CHECK(q.guest.phase()==Phase::Stopped);
    }
    return 0;
}
