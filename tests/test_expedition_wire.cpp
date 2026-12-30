#include "mgmp_proto.h"
#include <vector>
#include <cstdio>
using namespace mgmp;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "wire failure %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

static void test_route() {
    using R=RouteOp;
    static_assert(kRouteBytes==36 && uint8_t(ExpeditionOp::Continuity)==25 &&
                  uint8_t(ExpeditionOp::Route)==26);
    std::array<uint8_t,kRouteBytes+1> data{};
    RouteFrame out{};
    constexpr uint64_t roster=0x8123456789abcdefULL;
    for (bool host:{true,false}) {
        CHECK(expedition_allowed(ExpeditionOp::Route,host));
        RouteFrame options{R::Options,roster};
        for (int mask=0;mask<256;++mask) {
            options.mask=uint8_t(mask);
            const bool ok=mask==1 || mask==3 || mask==7;
            CHECK(encode_route(options,host,data.data())==ok);
            data[33]=uint8_t(mask);
            CHECK(decode_route(data.data(),kRouteBytes,host,out)==ok);
            if (ok) CHECK(out.op==R::Options && out.mask==mask && out.roster==roster);
        }
        options.mask=7;
        CHECK(encode_route(options,host,data.data()));
        for (int offset:{9,17,25,34,35}) {
            auto bad=data;
            bad[offset]=1;
            CHECK(!decode_route(bad.data(),kRouteBytes,host,out));
        }
        RouteFrame revise{R::Revise,roster};
        CHECK(!encode_route(revise,host,data.data()));
        revise.revision[host?0:1]=0x200000001ULL;
        CHECK(encode_route(revise,host,data.data()));
        CHECK(decode_route(data.data(),kRouteBytes,host,out) && out.revision[host?0:1]==0x200000001ULL);
        CHECK(!decode_route(data.data(),kRouteBytes,!host,out));
        CHECK(!encode_route(revise,!host,data.data()));
        revise.revision[host?1:0]=8;
        CHECK(!encode_route(revise,host,data.data()));
        for (int offset:{9,host?25:17,33,34,35}) {
            auto bad=data;
            bad[offset]=1;
            CHECK(!decode_route(bad.data(),kRouteBytes,host,out));
        }
    }
    for (R op:{R::Propose,R::Suggest,R::Accept,R::Lock,R::Ack,R::Commit}) {
        const bool host=op==R::Propose || op==R::Lock || op==R::Commit;
        RouteFrame f{op,roster,0x123400000005ULL,{0x3333333300000001ULL,0xee00000000000002ULL},0,3,3};
        CHECK(!encode_route(f,!host,data.data()));
        CHECK(encode_route(f,host,data.data()));
        CHECK(!decode_route(data.data(),kRouteBytes,!host,out));
        CHECK(decode_route(data.data(),kRouteBytes,host,out));
        CHECK(out.op==op && out.roster==roster && out.round==f.round &&
              out.revision[0]==f.revision[0] && out.revision[1]==f.revision[1] &&
              !out.mask && out.act==3 && out.difficulty==3);
        for (int offset:{1,9,17,25}) {
            auto bad=data;
            memset(bad.data()+offset,0,8);
            CHECK(decode_route(bad.data(),kRouteBytes,host,out)==(op==R::Suggest && offset==9));
        }
        for (int offset:{0,33,34,35}) {
            auto bad=data;
            bad[offset]=255;
            CHECK(!decode_route(bad.data(),kRouteBytes,host,out));
        }
        f.act=0; CHECK(!encode_route(f,host,data.data()));
        f.act=4; CHECK(!encode_route(f,host,data.data()));
        f.act=1; f.difficulty=4; CHECK(!encode_route(f,host,data.data()));
        f.difficulty=0; f.round=0;
        CHECK(encode_route(f,host,data.data())==(op==R::Suggest));
    }
    RouteFrame f{R::Propose,roster,7,{1,2},0,1,0};
    CHECK(!encode_route(f,true,nullptr) && !decode_route(nullptr,kRouteBytes,true,out));
    CHECK(encode_route(f,true,data.data()));
    for (uint32_t n=0;n<=kRouteBytes+1;++n)
        CHECK(decode_route(data.data(),n,true,out)==(n==kRouteBytes));

    // Exact outer length is checked before allocation, including when the
    // declared size and the bytes remaining agree on an invalid length.
    ExpeditionMsg m{};
    m.op=ExpeditionOp::Route; m.run=17; m.hash=savefile_hash(data.data(),kRouteBytes);
    m.size[0]=kRouteBytes; m.data=data.data();
    constexpr uint32_t length=22+kRouteBytes;
    uint8_t packet[length+1]{};
    CHECK(enc_expedition(packet,length,m)==length);
    for (uint32_t n=0;n<=length;++n) {
        Reader r(packet+1,n);
        ExpeditionMsg result{};
        CHECK(dec_expedition(r,result)==(n==length-1));
        if (n!=length-1) {CHECK(!result.data);continue;}
        CHECK(result.op==ExpeditionOp::Route && result.run==m.run && result.hash==m.hash);
        CHECK(decode_route(result.data,result.size[0],true,out) && out.round==7 && out.act==1);
        free(result.data);
    }
    for (uint32_t n:{0u,kRouteBytes-1,kRouteBytes+1,UINT32_MAX}) {
        m.size[0]=n;
        CHECK(!expedition_valid(m));
        memcpy(packet+18,&n,4);
        Reader bad(packet+1,21+(n<=kRouteBytes+1?n:kRouteBytes));
        ExpeditionMsg rejected{};
        CHECK(!dec_expedition(bad,rejected) && !rejected.data);
    }
}

int main() {
    test_route();
    uint8_t hello[160]{};
    Hello h{}, other{};
    h.expedition_nonce = 0x8123456789abcdefULL;
    uint32_t len = enc_hello(hello,sizeof(hello),h);
    for (uint32_t i=1; i<len; ++i) {
        Reader r(hello,i);
        r.u8v();
        CHECK(!dec_hello(r,other));
    }
    Reader hr(hello,len);
    CHECK(hr.u8v()==MSG_HELLO && dec_hello(hr,other) && other.expedition_nonce==h.expedition_nonce);
    // P56 can still be identified for an explicit version refusal. Never
    // install its own-cats session before the P57 agreement is available.
    for (uint8_t old:{47,56}) {
        hello[1]=old;
        Reader legacy(hello,len);
        CHECK(legacy.u8v()==MSG_HELLO && dec_hello(legacy,other) && other.proto==old &&
              other.proto!=kProtoVersion && !other.expedition_nonce && !other.native_box);
    }

    using Op=ExpeditionOp;
    CHECK(expedition_allowed(Op::ReviewOpen,true) && !expedition_allowed(Op::ReviewOpen,false));
    CHECK(expedition_allowed(Op::Delivered,true) && expedition_allowed(Op::Delivered,false));
    CHECK(expedition_allowed(Op::OfferAck,true) && !expedition_allowed(Op::OfferAck,false));
    CHECK(expedition_allowed(Op::Offer,false) && !expedition_allowed(Op::Offer,true));
    std::vector<uint8_t> buf(2*kExpeditionRecord+100);
    std::vector<uint8_t> data(2*kExpeditionRecord,123);
    for (uint8_t op=1; op<=uint8_t(Op::Cancel); ++op) {
        ExpeditionMsg m{};
        m.op=Op(op); m.run=71; m.hash=56;
        m.exhausted=0x987654321ull; m.worn[19]={49,111}; m.pick=kMaxLoot-1;
        m.keys[0]=7; m.keys[1]=6; m.keys[2]=9; m.keys[3]=10;
        m.size[0]=17; m.size[1]=32; m.data=data.data();
        auto n=enc_expedition(buf.data(),uint32_t(buf.size()),m);
        CHECK(n && !enc_expedition(buf.data(),n-1,m));
        for (uint32_t cut=1; cut<=n+1; ++cut) {
            Reader r(buf.data(),cut);
            ExpeditionMsg d{};
            CHECK(r.u8v()==MSG_EXPEDITION);
            const bool ok=dec_expedition(r,d);
            CHECK(ok==(cut==n));
            if (!ok) { CHECK(!d.data); continue; }
            CHECK(d.op==m.op && d.run==71);
            if (m.op==Op::Offer) {
                CHECK(d.size[0]==17 && d.size[1]==32 && d.keys[0]==7 && d.keys[1]==6 &&
                      d.data && !memcmp(d.data,data.data(),49));
                free(d.data);
            } else if (m.op!=Op::Cancel) CHECK(d.hash==56);
            if (m.op==Op::Party) CHECK(!memcmp(d.keys,m.keys,sizeof(m.keys)));
            if (m.op==Op::Return) CHECK(d.exhausted==m.exhausted && d.worn[19].name==49 && d.worn[19].fields==111);
            if (m.op==Op::Pick) CHECK(d.pick==kMaxLoot-1);
        }
        m.run=0;
        CHECK(!enc_expedition(buf.data(),uint32_t(buf.size()),m));
    }

    ExpeditionMsg m{};
    m.run=1; m.hash=1;
    m.op=Op::Pick; m.pick=kMaxLoot;
    CHECK(!expedition_valid(m));
    m.op=Op::Return; m.worn[1]={0,1};
    CHECK(!expedition_valid(m));
    for (bool host : {true,false})
        CHECK(expedition_allowed(Op::Pick,host) && expedition_allowed(Op::Approve,host));
    m={};
    m.op=Op::Offer; m.run=1; m.keys[0]=1; m.keys[1]=2;
    m.size[0]=m.size[1]=kExpeditionRecord;
    m.data=data.data();
    auto n=enc_expedition(buf.data(),uint32_t(buf.size()),m);
    CHECK(n==2*kExpeditionRecord+38);
    ExpeditionMsg d{};
    Reader r(buf.data()+1,n-1);
    CHECK(dec_expedition(r,d));
    free(d.data);
    for (int offset : {22,34}) {
        enc_expedition(buf.data(),uint32_t(buf.size()),m);
        memset(buf.data()+offset,255,4);
        Reader bad(buf.data()+1,n-1);
        CHECK(!dec_expedition(bad,d) && !d.data);
    }
    m.keys[1]=1;
    CHECK(!expedition_valid(m));
    m.keys[1]=2; m.size[1]=kExpeditionRecord+1;
    CHECK(!expedition_valid(m));
    m.op=Op::Sync;
    CHECK(!expedition_valid(m));
    for (auto op:{Op::Box,Op::Preview,Op::Loadout,Op::Joint,Op::Ready,Op::MapLoaded,Op::HomeAgain,Op::HomeLoaded}) {
        m={};m.op=op;m.hash=17;m.run=2;
        for (int i=0;i<4;++i) m.keys[i]=i+1;
        m.size[0]=97;m.data=data.data();
        n=enc_expedition(buf.data(),uint32_t(buf.size()),m);
        CHECK(n && !enc_expedition(buf.data(),n-1,m));
        for (uint32_t cut=1;cut<=n+1;cut++) {
            Reader input(buf.data()+1,cut-1);
            ExpeditionMsg packet{};
            CHECK(dec_expedition(input,packet)==(cut==n));
            if (cut!=n) CHECK(!packet.data);
            else {
                CHECK(packet.hash==17 && packet.run==2 && packet.op==op);
                if (expedition_payload(op)) CHECK(packet.size[0]==97 && !memcmp(packet.data,data.data(),97));
                free(packet.data);
            }
        }
    }
    CHECK(!expedition_allowed(Op::Joint,false));
    m.op=Op(255);
    CHECK(!expedition_valid(m));
    std::puts("Expedition wire limits, route role checks, malformed inputs, legacy HELLO passed");
}
