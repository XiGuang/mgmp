#include "mgmp_box.h"
#include <algorithm>
#include <tuple>

namespace mgmp::expedition {
namespace {
using Op=ExpeditionOp;
bool encode(uint64_t run, uint64_t revision, const Pair& cats, uint32_t day, const Loadout* kit,
            ExpeditionMsg& m, Bytes& data) {
    data.resize(3*kRecordLimit);
    Writer w(data.data(),uint32_t(data.size()));
    w.u64v(revision);
    w.u32v(day);
    for (const auto& c:cats) {
        if (c.record.size()>kRecordLimit || bool(c.key)==c.record.empty()) return false;
        w.u64v(c.key);
        w.u32v(uint32_t(c.record.size()));
        if (c.key) w.raw(c.record.data(),uint32_t(c.record.size()));
    }
    if (kit) {
        if (kit->route.empty() || kit->route.size()>96 || kit->bag.size()>32) return false;
        w.u8v(uint8_t(kit->route.size()));
        w.raw(kit->route.data(),uint32_t(kit->route.size()));
        Bytes bag(4);
        if (!append_items(bag,kit->bag)) return false;
        w.raw(bag.data(),uint32_t(bag.size()));
    }
    if (!w.ok) return false;
    data.resize(w.len);
    m={};
    m.run=run;
    m.op=kit ? Op::Loadout : Op::Box;
    m.data=data.data();
    m.size[0]=w.len;
    m.hash=savefile_hash(m.data,w.len);
    return expedition_valid(m);
}
}
bool same_box_cat(const Cat& before,const Cat& after) {
    if (before.key!=after.key) return false;
    if (before.record==after.record) return true;
    Details a,b;
    Outfit first,last;
    if (!describe(before.record,a,&first) || !describe(after.record,b,&last)) return false;
    auto identity=[](const Details& c) {
        return std::tie(c.identity,c.name,c.level,c.job,c.birthday,c.flags);
    };
    if (identity(a)!=identity(b)) return false;
    for (int i=0;i<5;++i) {
        if (first[i].empty() && last[i].empty()) continue;
        if (!first[i].same_departure_copy(last[i])) return false;
    }
    CatProfile p,q;
    const bool old=cat_profile(before.record,p), now=cat_profile(after.record,q);
    auto visible=[](const CatProfile& c) {
        return std::tie(c.base,c.growth,c.injury,c.hp,c.basic,c.active,c.passive,
                        c.mutation,c.passive_rank,c.mutation_rank);
    };
    return old==now && (!old || visible(p)==visible(q));
}

void Box::begin(bool guest,uint64_t run) {
    *this={};
    guest_=guest;
    run_=run;
}
uint64_t Box::fingerprint() const {
    uint64_t ids[13]{run_};
    size_t k=1;
    for (const auto& side:sides_) {
        ids[k++]=side.revision;
        ids[k++]=side.day;
        for (const auto& c:side.cats) {
            if (!c.key) return 0;
            ids[k++]=c.key;
            ids[k++]=savefile_hash(c.record.data(),uint32_t(c.record.size()));
        }
    }
    return savefile_hash(ids,sizeof(ids));
}
bool Box::change(const Pair& cats,uint32_t day,ExpeditionMsg& m,Bytes& storage) {
    return !together() && encode(run_,local().revision+1,cats,day,nullptr,m,storage) && update(m,false);
}
bool Box::ready(ExpeditionMsg& m) {
    m={};
    m.op=Op::Ready; m.run=run_; m.hash=fingerprint();
    return m.hash && update(m,false);
}
bool Box::prepare(const Loadout& kit,ExpeditionMsg& m,Bytes& storage) {
    return together() && encode(run_,fingerprint(),kit.cats,kit.day,&kit,m,storage) && update(m,false);
}
bool Box::preview(const HousePrepMsg& state,ExpeditionMsg& m,Bytes& storage,const Pair& visuals) {
    if (!together() || state.count!=2 || packed(false)) return false;
    storage.resize(1024+2*kRecordLimit);
    Writer w(storage.data(),uint32_t(storage.size()));
    w.u64v(fingerprint());
    w.u8v(state.stage);
    uint8_t focus=0;
    for (int i=0;i<2;++i)
        if (state.focused_cat_id && state.focused_cat_id==state.cats[i].cat_id) focus=uint8_t(i+1);
    w.u8v(focus);
    for (int i=0;i<2;++i) {
        const auto& c=state.cats[i];
        w.u64v(c.cat_id);
        w.str(c.cat_class); w.str(c.eq_summary);
        const auto& cat=visuals[i];
        if (cat.record.size()>kRecordLimit || (cat.key && cat.key!=uint64_t(c.cat_id))) return false;
        w.u32v(uint32_t(cat.record.size()));
        if (!cat.record.empty()) w.raw(cat.record.data(),uint32_t(cat.record.size()));
    }
    if (!w.ok) return false;
    storage.resize(w.len);
    m={};m.op=Op::Preview;m.run=run_;m.data=storage.data();m.size[0]=w.len;
    m.hash=savefile_hash(m.data,w.len);
    return update(m,false);
}
bool Box::receive(const ExpeditionMsg& m) { return update(m,true); }
bool Box::update(const ExpeditionMsg& m,bool remote) {
    if (!run_ || m.run!=run_ || !expedition_valid(m)) return false;
    const int index=guest_!=remote;
    auto& side=sides_[index];
    if (m.op==Op::Ready) {
        // Crossing a cancellation is harmless. Never accept a stale Ready.
        if (m.hash==fingerprint()) side.ready=true;
        return true;
    }
    if ((m.op!=Op::Preview && m.op!=Op::Box && m.op!=Op::Loadout) ||
        !m.data || savefile_hash(m.data,m.size[0])!=m.hash) return false;
    Reader r(m.data,m.size[0]);
    if (m.op==Op::Preview) {
        if (!together() || packed(remote) || r.u64v()!=fingerprint() || m.size[0]>1024+2*kRecordLimit) return false;
        Pair visuals{};
        HousePrepMsg state{};
        state.stage=r.u8v();state.count=2;
        const auto focus=r.u8v();
        if (focus>2) return false;
        if (!state.stage || state.stage>uint8_t(PrepStage::ActSelection)) return false;
        for (int i=0;i<2;++i) {
            auto& c=state.cats[i];
            c.cat_id=int64_t(r.u64v());
            if (c.cat_id!=int64_t(side.cats[i].key)) return false;
            if (focus==i+1) { state.focused_cat_id=c.cat_id;state.focused_index=i; }
            r.str(c.cat_class,sizeof(c.cat_class));r.str(c.eq_summary,sizeof(c.eq_summary));
            const auto n=r.u32v();
            if (!r.ok || n>kRecordLimit || n>r.len-r.pos) return false;
            if (n) {
                auto& visual=visuals[i];
                visual.key=side.cats[i].key;
                visual.record.assign(r.buf+r.pos,r.buf+r.pos+n); r.pos+=n;
                Details info;
                if (!describe(visual.record,info) || info.identity!=side.info[i].identity) return false;
            }
        }
        if (!r.ok || r.pos!=r.len) return false;
        if (last_preview_[index]==m.hash) return true;
        last_preview_[index]=m.hash;
        ++sheet_revision_;
        visuals_[index]=std::move(visuals);
        previews_[index]=state;
        if (remote) ++display_revision_;
        return true;
    }
    Side next;
    next.revision=r.u64v(); next.day=r.u32v();
    if (!next.revision || next.day>1000000) return false;
    for (size_t i=0;i<2;++i) {
        auto& c=next.cats[i];
        c.key=r.u64v();
        auto n=r.u32v();
        if (!r.ok || n>kRecordLimit || n>r.len-r.pos || c.key>INT64_MAX || !c.key!=!n) return false;
        if (!c.key) continue;
        if (i && (!next.cats[0].key || c.key==next.cats[0].key)) return false;
        c.record.assign(r.buf+r.pos,r.buf+r.pos+n); r.pos+=n;
        auto& info=next.info[i];
        if (!describe(c.record,info) || !info.eligible(next.day) ||
            (i && next.info[0].identity==info.identity)) return false;
        if (m.op==Op::Loadout && (side.cats[i].key!=c.key || info.identity!=side.info[i].identity)) return false;
    }
    if (m.op==Op::Box) {
        if (r.pos!=r.len) return false;
        if (next.revision<side.revision) return true;
        if (next.revision==side.revision) {
            for (int i=0;i<2;++i)
                if (side.cats[i].key!=next.cats[i].key || side.cats[i].record!=next.cats[i].record) return false;
            return side.day==next.day;
        }
        if (together()) return false;
        side=std::move(next);
        ++sheet_revision_;
        if (remote) ++display_revision_;
        sides_[!index].ready=false;
        return true;
    }
    if (!together() || next.day!=side.day || next.revision!=fingerprint() ||
        !next.cats[1].key || packed(remote)) return false;
    Loadout kit;
    const auto len=r.u8v();
    if (!r.ok || !len || len>96 || len>r.len-r.pos) return false;
    kit.route.assign(reinterpret_cast<const char*>(r.buf+r.pos),len);
    if (kit.route.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_./-")!=std::string::npos)
        return false;
    r.pos+=len;
    if (!read_items(Bytes(r.buf+r.pos,r.buf+r.len),kit.bag) || kit.bag.size()>32) return false;
    kit.day=next.day; kit.cats=std::move(next.cats);
    kits_[index]=std::move(kit);
    ++sheet_revision_;
    if (remote) ++display_revision_;
    return true;
}
} // namespace mgmp::expedition
