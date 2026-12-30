#include "mgmp_resume_wire.h"
#include <windows.h>
#include <bcrypt.h>
#include <set>

namespace mgmp::continuity {
bool authenticate(const expedition::Journal& book,const expedition::Partners& now,
                  uint64_t connection,bool guest,Secret& mac) {
    if (!book.active() || !book.partners.matches(now) || !connection ||
        book.partners.key==now.key) return false;
    uint8_t context[72]{};
    Writer w(context,sizeof context);
    w.u32v(kProtoVersion);w.u64v(connection);w.u8v(guest);
    w.u64v(book.signature());w.raw(now.key.data(),uint32_t(now.key.size()));
    BCRYPT_ALG_HANDLE alg=nullptr;
    if (!w.ok || BCryptOpenAlgorithmProvider(&alg,BCRYPT_SHA256_ALGORITHM,nullptr,
                                             BCRYPT_ALG_HANDLE_HMAC_FLAG)<0) return false;
    auto key=book.partners.key;
    const auto status=BCryptHash(alg,key.data(),ULONG(key.size()),context,w.len,
                                 mac.data(),ULONG(mac.size()));
    SecureZeroMemory(key.data(),key.size());
    BCryptCloseAlgorithmProvider(alg,0);
    return status>=0;
}
bool same_proof(const Secret& a,const Secret& b) {
    volatile unsigned mismatch=0;
    for (size_t i=0;i<a.size();++i) mismatch|=a[i]^b[i];
    return !mismatch;
}
bool Packet::valid(bool host) const {
    if (!id || kind<Kind::Auth || kind>Kind::Suggest) return false;
    switch (kind) {
    case Kind::AtMenu: return epoch!=0;
    case Kind::Auth: return !epoch && proof!=Secret{};
    case Kind::Inventory: {
        if (epoch || !ticket || ticket==UINT64_MAX || !review.valid() ||
            available.size()>expedition::kHistory+1 || (review.image && !available.empty())) return false;
        std::set<uint64_t> seen;
        for (auto v:available) if (!v || !seen.insert(v).second) return false;
        return true;
    }
    case Kind::Match: return !epoch;
    case Kind::Stage: return host && point.seq>1 && point.image && point.target.valid();
    case Kind::Suggest: return !host && point.target.node.node_count && point.target.valid();
    case Kind::MapBusy:
    case Kind::Stored:
    case Kind::Propose: return !host;
    case Kind::Commit:
    case Kind::Failed: return host;
    case Kind::Answer:
    case Kind::Prepared: return !host && ticket && ticket!=UINT64_MAX;
    case Kind::Poll:
    case Kind::Cancel:
    case Kind::Prepare:
    case Kind::Execute: return host && ticket && ticket!=UINT64_MAX;
    default: return false;
    }
}
bool Packet::encode(uint64_t connection,bool host,ExpeditionMsg& m,Bytes& data) const {
    if (!connection || !valid(host)) return false;
    data.resize(kind==Kind::Inventory ? 24*1024 : 128);
    Writer w(data.data(),uint32_t(data.size()));
    w.u8v(uint8_t(kind)); w.u64v(epoch); w.u64v(id);
    if (kind==Kind::Auth) w.raw(proof.data(),uint32_t(proof.size()));
    if (kind==Kind::Inventory) {
        w.u64v(ticket); w.u8v(uint8_t(available.size()));
        for (auto a:available) w.u64v(a);
        review.encode(w);
    }
    if (kind==Kind::Stage) point.encode(w);
    if (kind==Kind::Suggest) {
        const auto& n=point.target.node;
        w.u32v(n.index);w.u32v(n.node_count);w.u32v(n.type);w.u64v(n.seed0);
        for (auto v:point.target.rest) w.u64v(v);
    }
    if (kind>=Kind::Propose && kind<=Kind::Cancel) {
        w.u8v(retry);
        if (kind!=Kind::Propose) w.u64v(ticket);
        if (kind==Kind::Poll || kind==Kind::Answer) w.u8v(yes);
    }
    if (!w.ok) return false;
    data.resize(w.len);
    m={};
    m.op=ExpeditionOp::Continuity; m.run=connection;
    m.size[0]=w.len; m.data=data.data(); m.hash=expedition::digest(data);
    return expedition_valid(m);
}
bool Packet::decode(const ExpeditionMsg& m,bool host) {
    if (m.op!=ExpeditionOp::Continuity || !expedition_valid(m) || !m.data ||
        savefile_hash(m.data,m.size[0])!=m.hash) return false;
    *this={};
    Reader r(m.data,m.size[0]);
    kind=Kind(r.u8v()); epoch=r.u64v(); id=r.u64v();
    if (kind==Kind::Auth) r.raw(proof.data(),uint32_t(proof.size()));
    if (kind==Kind::Inventory) {
        ticket=r.u64v();
        auto n=r.u8v();
        if (n>expedition::kHistory+1) return false;
        available.resize(n);
        for (auto& a:available) a=r.u64v();
        if (!review.decode(r)) return false;
    }
    if (kind==Kind::Stage && !point.decode(r)) return false;
    if (kind==Kind::Suggest) {
        auto& n=point.target.node;
        n.index=r.u32v();n.node_count=r.u32v();n.type=r.u32v();n.seed0=r.u64v();
        for (auto& v:point.target.rest) v=r.u64v();
    }
    if (kind>=Kind::Propose && kind<=Kind::Cancel) {
        auto b=r.u8v();
        if (b>1) return false;
        retry=b!=0;
        if (kind!=Kind::Propose) ticket=r.u64v();
        if (kind==Kind::Poll || kind==Kind::Answer) {
            b=r.u8v();
            if (b>1) return false;
            yes=b!=0;
        }
    }
    return r.ok && r.pos==r.len && valid(host);
}
} // namespace mgmp::continuity
