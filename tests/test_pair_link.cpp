#include "mgmp_pair_link.h"
#include <cstdio>
#include <cstdlib>

namespace {
using namespace mgmp;
using namespace pair;
#define EXPECT(x) do {if (!(x)) {std::fprintf(stderr,"check failed at line %d\n",__LINE__);std::exit(1);}} while(0)
constexpr auto host=steam::room::kIndividual+301,guest=host+1,third=host+2;
const Access issue{host,{101,102},{}},redeem{host,{101,102},{103,104}};
constexpr uint64_t a=675000000,b=10000;
struct Packet {
    Header header{};
    std::string bytes;
    void accept(Link& dst,uint64_t id,uint64_t now) {
        std::memcpy(bytes.data(),&header,sizeof header);
        dst.receive(id,bytes.data(),bytes.size(),now);
    }
};
Packet send(Link& link,uint64_t target,uint64_t now) {
    Packet p;
    link.flush(now,{host,111,222},[&](uint64_t peer,const Header& h,const char* data) {
        EXPECT(target==peer);
        p.header=h;
        p.bytes.assign(reinterpret_cast<const char*>(&h),sizeof h);
        if (data) p.bytes.append(data,h.size);
        return true;
    });
    EXPECT(!p.bytes.empty());
    return p;
}
Reply ask(Link& l,Action action,uint64_t now,Call q={},bool station=false,bool freeze=false,
          uint64_t issued=0) {
    Envelope e;
    e.action=action;
    e.call=q;
    e.issued=issued?issued:now;
    e.size=2;
    e.freeze=freeze;
    std::memcpy(e.text,"{}",2);
    Reply r;
    l.handle(e,r,now,station);
    return r;
}
Call play{1,rpc::Kind::Play},inspect{2,rpc::Kind::Status},load{3,rpc::Kind::LoadLab};
struct Lab {
    Link h,g;
    Lab() {
        EXPECT(h.start(issue,host,a) && g.start(redeem,guest,b));
        EXPECT(!h.start(issue,host,a+1));
        EXPECT(ask(g,Action::Remote,b,play).result==Result::Invalid);
        EXPECT(ask(h,Action::Remote,a,play).result==Result::Offline);
        auto hello=send(g,host,b);
        auto bad=hello;
        bad.header.ticket[0]++;
        bad.accept(h,guest,a);
        EXPECT(!h.peer());
        hello.accept(h,host,a);
        hello.accept(h,111,a);
        h.receive(guest,hello.bytes.data(),hello.bytes.size()-1,a);
        EXPECT(!h.peer());
        hello.accept(h,guest,a+10);
        hello.accept(h,third,a+11);
        EXPECT(h.peer()==guest && !h.ready());
        auto ack=send(h,guest,a+12);
        ack.accept(g,third,b+18);
        EXPECT(!g.ready());
        ack.accept(g,host,b+20);
        auto pulse=send(g,host,b+22);
        pulse.accept(h,guest,a+32);
        EXPECT(g.ready() && h.ready());
        send(h,guest,a+280).accept(g,host,b+290);
        EXPECT(g.room().host==host && g.room().token==111 && g.room().expires==222);
    }
    Packet request() {
        EXPECT(ask(h,Action::Remote,a+291,play).result==Result::Pending);
        return send(h,guest,a+292);
    }
};
void commands() {
    Lab l;
    auto p=l.request();
    auto bad=p;
    bad.header.call.kind=rpc::Kind(555);
    bad.accept(l.g,host,b+300);
    bad=p;
    bad.header.guest[0]++;
    bad.accept(l.g,host,b+300);
    bad=p;
    bad.header.budget_ms=play.timeout_ms+1;
    bad.accept(l.g,host,b+300);
    bad=p;
    bad.header.echo=b+9999;
    bad.accept(l.g,host,b+300);
    p.accept(l.g,third,b+300);
    p.accept(l.h,guest,a+301);
    EXPECT(ask(l.g,Action::Poll,b+300,{},true).result==Result::Available);
    p.accept(l.g,host,b+301);
    EXPECT(!l.g.allows(1,play.kind,b+302));
    EXPECT(ask(l.g,Action::Poll,b+302).result==Result::Invalid);
    auto r=ask(l.g,Action::Poll,b+303,{},true);
    EXPECT(r.call==play && r.result==Result::Pending && r.deadline==b+22+play.timeout_ms-1);
    EXPECT(l.g.allows(1,play.kind,b+304));
    EXPECT(!l.g.allows(1,load.kind,b+304) && !l.g.allows(2,play.kind,b+305));
    EXPECT(ask(l.g,Action::Complete,b+305,play).result==Result::Invalid);
    EXPECT(ask(l.g,Action::Complete,b+305,inspect,true).result==Result::Invalid);
    EXPECT(ask(l.g,Action::Complete,b+306,play,true).result==Result::Available);
    EXPECT(!l.g.allows(1,play.kind,b+307));
    p.accept(l.g,host,b+308);
    EXPECT(ask(l.g,Action::Poll,b+309,{},true).result==Result::Available);
    EXPECT(ask(l.h,Action::Remote,a+310,inspect).result==Result::Busy);
    auto ans=send(l.g,host,b+311);
    ans.accept(l.h,third,a+313);
    EXPECT(ask(l.h,Action::Remote,a+314,play).result==Result::Pending);
    ans.accept(l.h,guest,a+315);
    r=ask(l.h,Action::Remote,a+316,play);
    EXPECT(r.result==Result::Completed && r.size==2 && !std::memcmp(r.text,"{}",2));
    auto conflict=play;
    conflict.timeout_ms++;
    EXPECT(ask(l.h,Action::Remote,a+317,conflict).result==Result::Conflict);
    EXPECT(ask(l.h,Action::Local,a+318,play).result==Result::Pending);
    EXPECT(ask(l.h,Action::Poll,a+319,{},true).call==play);
    EXPECT(ask(l.h,Action::Complete,a+320,play,true,true).frozen);
    EXPECT(ask(l.h,Action::Local,a+321,load).result==Result::Frozen);
    EXPECT(ask(l.h,Action::Remote,a+322,load).result==Result::Frozen);
    EXPECT(ask(l.h,Action::Remote,a+323,inspect).result==Result::Pending);
    send(l.h,guest,a+324).accept(l.g,host,b+330);
    EXPECT(l.g.frozen() && ask(l.g,Action::Poll,b+331,{},true).call==inspect);
    EXPECT(ask(l.h,Action::Remote,a+332,play).result==Result::Conflict);
}
void expiry() {
    Lab l;
    auto late=l.request();
    late.accept(l.g,host,b+10050);
    EXPECT(l.g.frozen() && !l.g.allows(1,play.kind,b+10051));
    EXPECT(ask(l.h,Action::Remote,a+10291,play).result==Result::TimedOut);
    EXPECT(l.h.frozen());
    auto ack=ask(l.g,Action::Complete,b+10051,play,true,true);
    EXPECT(ack.result==Result::Available && ack.frozen && l.g.active());
    EXPECT(!l.g.allows(1,play.kind,b+10051));
    l.g.advance(b+10050+stale);
    EXPECT(!l.g.active() && !l.g.start(redeem,guest,b+26000));
    Lab k;
    EXPECT(ask(k.h,Action::Local,a+11000,play,false,false,a+300).result==Result::TimedOut);
    k.h.advance(a+max_age);
    EXPECT(ask(k.h,Action::Remote,a+max_age,play).result==Result::Stopped);
    Link idle;
    EXPECT(!idle.start(issue,guest,a) && !idle.start(redeem,host,a));
    EXPECT(idle.start(issue,host,a));
    idle.advance(a+invite_age);
    EXPECT(!idle.ready() && !idle.active());
    Lab m;
    m.h.flush(a+1000,{},[](uint64_t,const Header&,const char*) {return false;});
    EXPECT(!m.h.active());
}
}
int main() { commands();expiry(); }
