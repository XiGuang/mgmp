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
    explicit Lab(bool cycle=false) {
        Access hi=issue,gi=redeem;
        if (cycle) {
            hi.expires=a+5000; hi.expected_peer=guest;
            gi.expires=b+5000; gi.expected_peer=host;
        }
        EXPECT(h.start(hi,host,a) && g.start(gi,guest,b));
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
        if (cycle) {hello.accept(h,third,a+9); EXPECT(!h.peer());}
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
void end_turn() {
    Lab l;
    const Call end{1,rpc::Kind::EndTurn,5000,0,7,42,10};
    EXPECT(end.valid() && !rpc::read(end.kind));
    EXPECT(ask(l.h,Action::Remote,a+291,end).result==Result::Pending);
    send(l.h,guest,a+292).accept(l.g,host,b+300);
    EXPECT(!l.g.allows(1,end.kind,b+301));
    EXPECT(ask(l.g,Action::Poll,b+302,{},true).call==end);
    EXPECT(l.g.allows(1,end.kind,b+303) && l.g.matches_battle(end.kind,0,7,42,10));
    EXPECT(!l.g.matches_battle(end.kind,1,7,42,10) && !l.g.matches_battle(end.kind,0,6,42,10));
    EXPECT(!l.g.matches_battle(end.kind,0,7,43,10) && !l.g.matches_battle(end.kind,0,7,42,11));
    EXPECT(!l.g.allows(1,play.kind,b+304));
    EXPECT(ask(l.g,Action::Complete,b+305,end,true).result==Result::Available);
    EXPECT(!l.g.allows(1,end.kind,b+306));
}
void select_skill() {
    Lab l;
    const auto slot=lab::selection(253,"spell",63);
    const Call select{1,rpc::Kind::SelectSkill,5000,slot,7,42,10};
    EXPECT(select.valid() && !rpc::read(select.kind) && lab::actor_of(slot)==253);
    EXPECT(lab::skill_of(slot).kind==SLOT_SPELL && lab::skill_of(slot).index==63);
    for (auto cat:{0u,253u,slot+1,68u<<8,UINT32_MAX}) {
        auto invalid=select;
        invalid.cat=cat;
        EXPECT(!invalid.valid());
    }
    EXPECT(ask(l.h,Action::Remote,a+291,select).result==Result::Pending);
    send(l.h,guest,a+292).accept(l.g,host,b+300);
    EXPECT(!l.g.allows(1,select.kind,b+301));
    EXPECT(ask(l.g,Action::Poll,b+302,{},true).call==select);
    EXPECT(l.g.allows(1,select.kind,b+303));
    EXPECT(l.g.matches_battle(select.kind,slot,7,42,10));
    EXPECT(!l.g.matches_battle(rpc::Kind::EndTurn,slot,7,42,10));
    EXPECT(!l.g.matches_battle(select.kind,lab::selection(253,"spell",62),7,42,10));
    EXPECT(!l.g.matches_battle(select.kind,slot-1,7,42,10));
    EXPECT(!l.g.matches_battle(select.kind,slot,7,42,11));
    EXPECT(ask(l.g,Action::Complete,b+305,select,true).result==Result::Available);
    EXPECT(!l.g.allows(1,select.kind,b+306));
    for (auto mode:{0u,1u,2u}) {
        const auto aim=lab::confirmation(slot,mode,mode?-1:255,mode?1:254);
        const Call commit{2,rpc::Kind::ConfirmTarget,5000,aim,7,42,10};
        EXPECT(commit.valid() && !rpc::read(commit.kind) && lab::selected(aim)==slot);
        const auto goal=lab::goal_of(aim);
        EXPECT(goal.mode==mode && goal.x==(mode?-1:255) && goal.y==(mode?1:254));
        EXPECT(!lab::valid_confirmation(uint64_t(aim)+(1ULL<<32)));
        if (mode) EXPECT(!lab::valid_confirmation(aim | 0x80000000u));
        Lab fresh;
        EXPECT(ask(fresh.h,Action::Remote,a+291,commit).result==Result::Pending);
        send(fresh.h,guest,a+292).accept(fresh.g,host,b+300);
        EXPECT(ask(fresh.g,Action::Poll,b+302,{},true).call==commit);
        EXPECT(fresh.g.allows(2,commit.kind,b+303));
        EXPECT(fresh.g.matches_battle(commit.kind,aim,7,42,10));
        EXPECT(!fresh.g.matches_battle(select.kind,aim,7,42,10));
        EXPECT(!fresh.g.matches_battle(commit.kind,aim^0x10000u,7,42,10));
        EXPECT(!fresh.g.matches_battle(commit.kind,aim,7,42,11));
    }
    EXPECT(!lab::confirmation(slot,0,256,1) && !lab::confirmation(slot,1,0,0));
    EXPECT(!lab::confirmation(slot,2,1,-2) && !lab::confirmation(slot,3,1,1));
    EXPECT(!lab::valid_confirmation(slot | 0x48000u)); // direction (0,0)
}
void map_select() {
    Lab l;
    const Call select{1,rpc::Kind::MapSelect,5000,1,0,5,7};
    EXPECT(select.valid() && !rpc::read(select.kind));
    EXPECT(ask(l.h,Action::Local,a+291,select).result==Result::Pending);
    EXPECT(!l.h.allows(1,select.kind,a+292));
    EXPECT(ask(l.h,Action::Poll,a+293,{},true).call==select);
    EXPECT(l.h.allows(1,select.kind,a+294) && l.h.matches_map(1,0,5));
    EXPECT(!l.h.matches_map(2,0,5) && !l.h.matches_map(1,2,5) && !l.h.matches_map(1,0,6));
    EXPECT(ask(l.h,Action::Complete,a+295,select,true).result==Result::Available);
    EXPECT(!l.h.allows(1,select.kind,a+296));
    EXPECT(ask(l.h,Action::Remote,a+297,select).result==Result::Pending);
    send(l.h,guest,a+298).accept(l.g,host,b+310);
    EXPECT(ask(l.g,Action::Poll,b+312,{},true).call==select);
    EXPECT(!l.g.matches_map(1,0,5));
}
void level_select() {
    Lab l;
    const Call choose{1,rpc::Kind::LevelSelect,5000,2,1,3,100};
    EXPECT(choose.valid() && !rpc::read(choose.kind));
    for (int i=0;i<6;++i) {
        auto invalid=choose;
        if (i==0) invalid.cat=8;
        if (i==1) invalid.round=4;
        if (i==2) invalid.act=0;
        if (i==3) invalid.level=0;
        if (i==4) invalid.level=2;
        if (i==5) invalid.level=UINT32_MAX;
        EXPECT(!invalid.valid());
    }
    EXPECT(ask(l.h,Action::Remote,a+291,choose).result==Result::Pending);
    send(l.h,guest,a+292).accept(l.g,host,b+310);
    EXPECT(ask(l.g,Action::Poll,b+312,{},true).call==choose);
    EXPECT(l.g.allows(1,choose.kind,b+313) && l.g.matches_level(2,1,3,100));
    EXPECT(!l.g.matches_level(1,1,3,100) && !l.g.matches_level(2,0,3,100));
    EXPECT(!l.g.matches_level(2,1,2,100) && !l.g.matches_level(2,1,3,99));
    EXPECT(!l.g.matches_battle(choose.kind,2,1,3,100));
    EXPECT(ask(l.g,Action::Complete,b+314,choose,true).result==Result::Available);
    EXPECT(!l.g.allows(1,choose.kind,b+315));
}
void commands() {
    level_select();
    end_turn();
    select_skill();
    map_select();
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
void cycles() {
    Lab l(true);
    EXPECT(ask(l.h,Action::Poll,a+292,{},true).peer==guest);
    EXPECT(ask(l.h,Action::Poll,a+293).peer==0 && ask(l.h,Action::Status,a+294).peer==0);
    EXPECT(ask(l.g,Action::Poll,b+294,{},true).peer==host);
    auto r=ask(l.h,Action::Local,a+295,play);
    EXPECT(r.result==Result::Pending);
    EXPECT(ask(l.h,Action::Poll,a+296,{},true).deadline==a+5000);
    EXPECT(l.h.allows(1,play.kind,a+4999) && !l.h.allows(1,play.kind,a+5000));
    l.h.advance(a+5000); EXPECT(!l.h.active());
    auto bad=issue;
    Link fresh;
    bad.expires=a+max_age+1; EXPECT(!fresh.start(bad,host,a));
    bad.expires=a; EXPECT(!fresh.start(bad,host,a));
    bad.expires=a+10000; bad.expected_peer=host; EXPECT(!fresh.start(bad,host,a));
    bad.expected_peer=123; EXPECT(!fresh.start(bad,host,a));
    bad.expected_peer=guest; bad.expires=0; EXPECT(!fresh.start(bad,host,a));
    Lab initial;
    auto old=initial.request();
    auto rotated=redeem;
    rotated.ticket[0]++;
    rotated.expected_peer=host;
    rotated.expires=b+1000;
    EXPECT(fresh.start(rotated,guest,b));
    old.accept(fresh,host,b+300);
    EXPECT(!fresh.ready() && ask(fresh,Action::Poll,b+301,{},true).peer==0);
    EXPECT(ask(initial.h,Action::Poll,a+303,{},true).peer==0);
    const Call begin{2,rpc::Kind::StationPrepare,10000,0,1,8};
    initial.h.freeze();
    EXPECT(ask(initial.h,Action::Local,a+304,begin).result==Result::Frozen);
    Lab opt(true);
    opt.h.freeze();
    EXPECT(ask(opt.h,Action::Local,a+305,begin).result==Result::Pending);
    EXPECT(ask(opt.h,Action::Poll,a+306,{},true).call==begin);
    EXPECT(!opt.h.allows(2,begin.kind,a+307));
    EXPECT(ask(opt.g,Action::Poll,b+308,{},true).cycle_ack==0);
}
void no_unilateral_restart() {
    auto accept=[](Link& l,const Call& c,uint64_t now) {
        EXPECT(ask(l,Action::Poll,now,{},true).call==c);
        Envelope e;
        e.action=Action::Complete; e.call=c; e.size=2; e.freeze=e.accept_cycle=1;
        Reply r;
        l.handle(e,r,now+1,true);
        EXPECT(r.result==Result::Available);
    };
    const Call gc{3,rpc::Kind::StationCommit,10000,0,2,8};
    const Call hc{7,rpc::Kind::StationCommit,10000,0,2,8};
    for (int fault=0;fault<4;++fault) {
        Lab t(true);
        Call host_commit=hc;
        if (fault==1) host_commit.act++; // different target
        if (fault==2) host_commit.round++; // different generation
        EXPECT(ask(t.h,Action::Remote,a+300,gc).result==Result::Pending);
        send(t.h,guest,a+301).accept(t.g,host,b+302);
        accept(t.g,gc,b+303);
        send(t.g,host,b+305).accept(t.h,guest,a+308);
        EXPECT(ask(t.h,Action::Remote,a+309,gc).result==Result::Completed);
        EXPECT(!ask(t.g,Action::Poll,b+310,{},true).cycle_ack);
        EXPECT(ask(t.h,Action::Local,a+312,host_commit).result==Result::Pending);
        accept(t.h,host_commit,a+315);
        if (fault!=3) EXPECT(ask(t.h,Action::Local,a+317,host_commit).result==Result::Completed);
        send(t.h,guest,a+600).accept(t.g,host,b+602);
        EXPECT(!ask(t.h,Action::Poll,a+603,{},true).cycle_ack);
        send(t.g,host,b+605).accept(t.h,guest,a+607);
        EXPECT(ask(t.h,Action::Poll,a+608,{},true).cycle_ack==(fault?0:hc.id));
        EXPECT(ask(t.g,Action::Poll,b+608,{},true).cycle_ack==(fault?0:gc.id));
        EXPECT(!ask(t.h,Action::Status,a+609).cycle_ack);
    }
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
int main() { commands();expiry();cycles();no_unilateral_restart(); }
