#include "mgmp_journal.h"
#include <algorithm>
#include <set>

namespace mgmp::expedition {
namespace {
constexpr uint64_t kFormat=0x023135504d50474dULL;
// This is part of the disk signature, not the negotiated wire protocol.
// Keep P53 map checkpoints readable. A return-only flag uses one reserved
// bit outside the 52 carried slots. Old builds reject this bit on new reviews.
constexpr uint64_t kFood80=uint64_t(1)<<63;
constexpr uint32_t kJournalSchema=53;
constexpr uint32_t kManifestLimit=512*1024;
constexpr auto kBad="Invalid joint checkpoint. No slot changed.";
constexpr auto kDisk="Cannot verify the local adventure journal. No further play or writes.";
constexpr auto kChanged="Local slot differs from departure or the verified settlement. Nothing overwritten.";
constexpr auto kGone="Missing or damaged local checkpoint. No slot changed.";

bool valid_mask(uint64_t mask,const Party& party) {
    return party.carried.size()<=52 && !(mask>>party.carried.size());
}
void write_kit(Writer& w,const Loadout& kit) {
    w.u32v(kit.day);
    w.str(kit.route.c_str());
    for (const auto& cat:kit.cats) {
        w.u64v(cat.key);
        w.u32v(uint32_t(cat.record.size()));
        w.raw(cat.record.data(),uint32_t(cat.record.size()));
    }
    Bytes bag(4);
    if (!append_items(bag,kit.bag)) { w.ok=false;return; }
    w.u32v(uint32_t(bag.size()));
    w.raw(bag.data(),uint32_t(bag.size()));
}
bool blob(Reader& r,Bytes& data,uint32_t max) {
    const auto n=r.u32v();
    if (!r.ok || !n || n>max || n>r.len-r.pos) return false;
    data.assign(r.buf+r.pos,r.buf+r.pos+n);
    r.pos+=n;
    return true;
}
bool read_kit(Reader& r,Loadout& kit) {
    kit.day=r.u32v();
    char name[97]{};
    const auto before=r.pos;
    r.str(name,sizeof name);
    kit.route=name;
    if (!r.ok || kit.day>1000000 || kit.route.empty() || kit.route.size()+1!=r.pos-before) return false;
    for (auto& cat:kit.cats) {
        cat.key=r.u64v();
        if (!cat.key || cat.key>INT64_MAX || !blob(r,cat.record,kRecordLimit)) return false;
    }
    Bytes bag;
    return kit.cats[0].key!=kit.cats[1].key && blob(r,bag,3*kRecordLimit) &&
           read_items(bag,kit.bag) && kit.bag.size()<=32;
}
void common(Writer& w,const Journal& j) {
    w.u64v(kFormat); w.u32v(kJournalSchema);
    w.u64v(j.run); w.u64v(j.launch);
    w.u64v(j.partners.build); w.u64v(j.partners.resources);
    w.u64v(j.partners.host); w.u64v(j.partners.guest);
    for (auto id:j.keys) w.u64v(id);
    for (const auto& kit:j.kits) write_kit(w,kit);
}
bool parse(Reader& r,Journal& j,bool& writing) {
    if (r.u64v()!=kFormat || r.u32v()!=kJournalSchema) return false;
    j.run=r.u64v(); j.launch=r.u64v();
    auto& p=j.partners;
    p.build=r.u64v(); p.resources=r.u64v(); p.host=r.u64v(); p.guest=r.u64v();
    for (auto& id:j.keys) id=r.u64v();
    for (auto& kit:j.kits) if (!read_kit(r,kit)) return false;
    if (r.i32v()!=j.slot) return false;
    const auto role=r.u8v();
    j.guest=role!=0; j.home=r.u64v(); j.sequence=r.u64v();
    r.raw(p.key.data(),uint32_t(p.key.size()));
    const auto n=r.u8v();
    if (!r.ok || !j.run || !j.home || !j.launch || role>1 || !p.valid() ||
        !n || n>kHistory+1 || !j.sequence || j.sequence==UINT64_MAX) return false;
    j.points.resize(n);
    uint64_t last=0;
    for (auto& a:j.points) {
        if (!a.decode(r) || a.seq<=last || a.seq>j.sequence ||
            (a.seq==1 && (a.image!=j.launch || a.target.node.node_count || a.exhausted))) return false;
        a.opening=r.u64v();
        if (a.opening && !a.target.battle()) return false;
        last=a.seq;
    }
    const auto flag=r.u8v();
    writing=flag!=0;
    return flag<=1 && j.review.decode(r) && r.ok && r.pos==r.len &&
           (!writing || j.review.approvals==3);
}
}
uint64_t digest(const Bytes& b) {
    return b.empty()?0:savefile_hash(b.data(),uint32_t(b.size()));
}
bool Partners::matches(const Partners& b) const {
    return valid() && b.valid() && build==b.build && resources==b.resources &&
           host==b.host && guest==b.guest;
}
bool Partners::valid() const {
    return build && resources && ((!host && !guest) || (host && guest && host!=guest)) && key!=Secret{};
}

bool Target::valid() const {
    if (!node.node_count) return *this==Target{};
    return node.node_count<4096 && node.index<node.node_count && node.type<=18 &&
           (node.seed0 || rest!=std::array<uint64_t,3>{});
}
bool Target::operator==(const Target& rhs) const {
    return node.index==rhs.node.index && node.node_count==rhs.node.node_count &&
           node.type==rhs.node.type && node.seed0==rhs.node.seed0 && rest==rhs.rest;
}
bool Target::battle() const { return node.node_count && node.type>=5 && node.type<=8; }
void Point::encode(Writer& w) const {
    w.u64v(seq); w.u64v(image); w.u64v(exhausted);
    const auto& n=target.node;
    w.u32v(n.index); w.u32v(n.node_count); w.u32v(n.type); w.u64v(n.seed0);
    for (auto word:target.rest) w.u64v(word);
}
bool Point::decode(Reader& r) {
    seq=r.u64v();image=r.u64v();exhausted=r.u64v();
    auto& n=target.node;
    n.index=r.u32v(); n.node_count=r.u32v(); n.type=r.u32v(); n.seed0=r.u64v();
    for (auto& word:target.rest) word=r.u64v();
    return r.ok && seq && seq!=UINT64_MAX && image && !(exhausted>>52) && target.valid();
}
uint64_t Point::id(uint64_t run) const {
    uint8_t data[96]{};
    Writer w(data,sizeof data);
    w.u64v(run);
    encode(w);
    return w.ok?savefile_hash(data,w.len):0;
}
bool Review::valid() const {
    if (pending>kMaxLoot || picks.size()>kMaxLoot || approvals>3 || applied>3 ||
        (applied && approvals!=3) || (approvals && pending!=kMaxLoot) || (exhausted>>52))
        return false;
    for (const auto& h:worn)
        if ((!h.name && h.fields) || (!image && h.name)) return false;
    if (!image) return !split_food && !root && !head && picks.empty() && !exhausted && !approvals && pending==kMaxLoot;
    if (!root || !head || (picks.empty() && head!=root)) return false;
    std::set<uint32_t> seen;
    for (auto i:picks) if (i>=kMaxLoot || !seen.insert(i).second) return false;
    return pending==kMaxLoot || !seen.count(pending);
}
void Review::encode(Writer& w) const {
    w.u64v(image);
    if (!image) return;
    w.u64v(exhausted | (split_food ? 0 : kFood80)); w.u64v(root); w.u64v(head);
    for (const auto& h:worn) { w.u64v(h.name); w.u64v(h.fields); }
    w.u8v(approvals); w.u8v(applied); w.u32v(pending);
    w.u32v(uint32_t(picks.size()));
    for (auto i:picks) w.u32v(i);
}
bool Review::decode(Reader& r) {
    *this={};
    image=r.u64v();
    if (!image) return r.ok;
    const auto flags=r.u64v();
    split_food=!(flags & kFood80);
    exhausted=flags & ~kFood80;
    root=r.u64v(); head=r.u64v();
    for (auto& h:worn) { h.name=r.u64v(); h.fields=r.u64v(); }
    approvals=r.u8v(); applied=r.u8v(); pending=r.u32v();
    auto n=r.u32v();
    if (!r.ok || n>kMaxLoot || n*4>r.len-r.pos) return false;
    picks.resize(n);
    for (auto& i:picks) i=r.u32v();
    return r.ok && valid();
}
uint64_t Review::fingerprint() const {
    Bytes bytes(kMaxLoot*4+512);
    Writer w(bytes.data(),uint32_t(bytes.size()));
    encode(w);
    return w.ok?savefile_hash(w.buf,w.len):0;
}

bool reconcile_review(const Review& a,const Review& b,bool guest,Review& out) {
    if (!a.image || !a.valid() || !b.valid() || a.image!=b.image || a.exhausted!=b.exhausted ||
        a.root!=b.root || a.split_food!=b.split_food || std::memcmp(a.worn.data(),b.worn.data(),sizeof(a.worn))) return false;
    // A receipt can go missing. The far side may only attest to its OWN
    // approval/write, never infer those bits for the local slot.
    const auto mine=guest?2:1, theirs=3-mine;
    if (((b.approvals&mine)&~a.approvals) || ((a.approvals&theirs)&~b.approvals) ||
        ((b.applied&mine)&~a.applied) || ((a.applied&theirs)&~b.applied)) return false;
    const bool shorter=a.picks.size()<b.picks.size();
    const auto& x=shorter?a:b;
    const auto& y=shorter?b:a;
    if (!std::equal(x.picks.begin(),x.picks.end(),y.picks.begin())) return false;
    if (x.picks.size()==y.picks.size()) {
        if (x.head!=y.head || (x.pending!=kMaxLoot && y.pending!=kMaxLoot)) return false;
    } else if (y.picks.size()!=x.picks.size()+1 || x.pending!=y.picks.back() ||
               (x.picks.size()%2==0)!=(shorter?guest:!guest)) return false;
    out=y;
    out.pending=kMaxLoot; // unreceived inputs may be chosen again
    out.approvals=a.approvals|b.approvals;
    out.applied=a.applied|b.applied;
    return out.valid();
}

uint64_t Journal::signature() const {
    Bytes bytes(kManifestLimit);
    Writer w(bytes.data(),uint32_t(bytes.size()));
    common(w,*this);
    return w.ok?savefile_hash(w.buf,w.len):0;
}
Suspended Journal::open(const Path& slot_path,int index) {
    Journal next;
    next.path=slot_path; next.slot=index;
    *this={};
    Bytes bytes;
    const auto state=journal_disk::read(next.path,bytes);
    if (state==journal_disk::Read::Missing) return Suspended::None;
    if (state!=journal_disk::Read::Ok || bytes.size()<16 ||
        bytes.size()>kManifestLimit || index<0) return Suspended::Damaged;
    Reader r(bytes.data(),uint32_t(bytes.size()-8));
    uint64_t seal=0;
    std::memcpy(&seal,r.buf+r.len,sizeof seal);
    if (seal!=savefile_hash(r.buf,r.len) || !parse(r,next,next.writing_)) return Suspended::Damaged;
    next.revision_=digest(bytes);
    *this=std::move(next);
    return review.image?Suspended::Settlement:Suspended::Adventure;
}

const char* Journal::persist() {
    if (!partners.valid() || !run || !home || !launch || points.empty() ||
        points.size()>kHistory+1 || !review.valid()) return kBad;
    Bytes bytes(kManifestLimit);
    Writer w(bytes.data(),uint32_t(bytes.size()));
    common(w,*this);
    w.i32v(slot); w.u8v(guest); w.u64v(home); w.u64v(sequence);
    w.raw(partners.key.data(),uint32_t(partners.key.size()));
    w.u8v(uint8_t(points.size()));
    for (const auto& a:points) { a.encode(w); w.u64v(a.opening); }
    w.u8v(writing_);
    review.encode(w);
    w.u64v(savefile_hash(w.buf,w.len));
    if (!w.ok) return kBad;
    bytes.resize(w.len);
    Journal check;
    check.slot=slot;
    Reader r(bytes.data(),w.len-8);
    if (!parse(r,check,check.writing_)) return kBad;
    if (!journal_disk::update(path,revision_,bytes)) return kDisk;
    revision_=digest(bytes);
    return nullptr;
}

const char* Journal::start(const Trip& t,const Loadouts& both,const Partners& players) {
    if (active() || t.stage()!=Stage::Loading || !t.party().separate || !players.valid()) return kBad;
    Journal next;
    next.path=t.path(); next.slot=t.slot(); next.guest=t.guest(); next.run=t.id();
    next.home=digest(t.baseline()); next.launch=t.launch_hash();
    next.partners=players; next.kits=both; next.keys=t.party().keys;
    next.sequence=1; next.points.push_back(Point{1,next.launch});
    Bytes check;
    if (read_slot(next.path,check) || check!=t.baseline()) return kChanged;
    if (!next.read(next.points.back(),t.party(),check)) return kGone;
    if (auto e=next.persist()) return e;
    *this=std::move(next);
    return nullptr;
}

const char* Journal::restore(Trip& trip) const {
    Bytes original,initial,live;
    if (!active() || !read_archive(path,run,Archive::Home,original) || digest(original)!=home ||
        !read_archive(path,run,Archive::Launch,initial) || digest(initial)!=launch) return kGone;
    Trip t;
    t.begin(guest,run);
    if (auto e=t.enter_home(path,slot,&original)) return e;
    if (auto e=t.depart(kits[guest].cats,original)) return e;
    ExpeditionMsg m{};
    m.op=Op::Joint; m.hash=launch; m.run=run;
    std::copy(keys.begin(),keys.end(),m.keys);
    if (auto e=t.joint(kits,m,initial)) return e;
    if (auto e=read_slot(path,live)) return e;
    if (review.image) {
        Bytes image;
        if (!returned(image)) return kGone;
        if (auto e=t.replay_review(review,image)) return e;
        if (t.recognize_applied()) {
            trip=std::move(t);
            return nullptr;
        }
        if (review.applied&side()) return kChanged;
    }
    if (live!=original) return kChanged;
    trip=std::move(t);
    return nullptr;
}

const char* Journal::stage(const Point& point,const Bytes& image,const Party& party) {
    if (!active() || review.image || point.seq<=sequence || point.seq==UINT64_MAX ||
        !point.target.valid() || !valid_mask(point.exhausted,party) ||
        (point.exhausted&points.back().exhausted)!=points.back().exhausted ||
        digest(image)!=point.image || !valid_map(image,party)) return kBad;
    if (!journal_disk::store(path,run,point.id(run),image)) return kDisk;
    return nullptr;
}
const char* Journal::commit(const Point& point,const Party& party) {
    Bytes image;
    if (!active() || review.image || point.seq<=sequence || !read(point,party,image) ||
        (point.exhausted&points.back().exhausted)!=points.back().exhausted) return kBad;
    Journal next=*this;
    next.sequence=point.seq;
    next.points.push_back(point);
    const auto limit=kHistory+(guest?1:0);
    const auto old=next.points.front();
    if (next.points.size()>limit) next.points.erase(next.points.begin());
    if (auto e=next.persist()) return e;
    *this=std::move(next);
    if (points.front().seq!=old.seq && old.seq!=1) journal_disk::retire(path,run,old.id(run));
    return nullptr;
}
bool Journal::read(const Point& a,const Party& party,Bytes& image) const {
    if (!a.seq || !a.target.valid() || !valid_mask(a.exhausted,party) ||
        party.keys!=keys || !a.image) return false;
    if (a.seq==1) {
        if (a.image!=launch || a.exhausted || a.target.node.node_count ||
            !read_archive(path,run,Archive::Launch,image)) return false;
    } else if (!journal_disk::load(path,run,a.id(run),image)) return false;
    return digest(image)==a.image && valid_map(image,party);
}
std::vector<uint64_t> Journal::available(const Party& party) const {
    std::vector<uint64_t> ids;
    if (!active() || review.image) return ids;
    Bytes image;
    for (auto it=points.rbegin();it!=points.rend();++it)
        if (read(*it,party,image)) ids.push_back(it->id(run));
    return ids;
}
const char* Journal::select(uint64_t id,const Party& party,Bytes& image) {
    if (!active() || !id || review.image) return kBad;
    const auto it=std::find_if(points.begin(),points.end(),[&](const Point& p){return p.id(run)==id;});
    if (it==points.end() || !read(*it,party,image)) return kGone;
    if (it+1==points.end()) return nullptr;
    Journal next=*this;
    next.points.resize(size_t(it-points.begin()+1)); // keep high water mark
    if (auto e=next.persist()) return e;
    for (auto i=it+1;i!=points.end();++i) journal_disk::retire(path,run,i->id(run));
    *this=std::move(next);
    return nullptr;
}
namespace {
uint64_t return_id(uint64_t run,const Review& review) {
    const uint64_t key[]{0x353152455455524eULL,run,review.image,review.root};
    return savefile_hash(key,sizeof key);
}
}
bool Journal::returned(Bytes& image) const {
    if (!active() || !review.image) return false;
    if (read_archive(path,run,Archive::Return,image) && digest(image)==review.image) return true;
    // Power loss after committing the journal and before exporting the
    // immutable archive. Only the exact pinned image can fill this gap.
    return journal_disk::load(path,run,return_id(run,review),image) && digest(image)==review.image &&
           preserve_copy(path,run,Archive::Return,image);
}
const char* Journal::pin(const Review& state,const Bytes& image) {
    if (!active() || review.image || !state.valid() || !state.image ||
        digest(image)!=state.image || !state.picks.empty() || state.pending!=kMaxLoot ||
        state.approvals || state.applied ||
        (points.back().exhausted&state.exhausted)!=points.back().exhausted) return kBad;
    // The journal is the commit point. Before it, a crash leaves at most
    // an unreferenced point. Afterwards this run can only resume review.
    const auto id=return_id(run,state);
    if (!journal_disk::store(path,run,id,image)) return kDisk;
    Journal next=*this;
    next.review=state;
    if (auto e=next.persist()) return e;
    *this=std::move(next);
    if (!preserve_copy(path,run,Archive::Return,image)) return kDisk;
    return nullptr;
}
const char* Journal::record(const Review& state) {
    if (!active() || !review.image || !state.image || !state.valid()) return kBad;
    if (review.image && (state.image!=review.image || review.root!=state.root ||
        state.split_food!=review.split_food || state.exhausted!=review.exhausted || std::memcmp(review.worn.data(),state.worn.data(),sizeof(state.worn)) ||
        state.picks.size()<review.picks.size() || state.picks.size()>review.picks.size()+1 ||
        (state.picks.size()==review.picks.size() && state.head!=review.head) ||
        !std::equal(review.picks.begin(),review.picks.end(),state.picks.begin()) ||
        (review.approvals&~state.approvals) || (review.applied&~state.applied))) return kBad;
    Journal next=*this;
    next.review=state;
    if (auto e=next.persist()) return e;
    *this=std::move(next);
    return nullptr;
}
bool Journal::remember_opening(uint64_t point,uint64_t value) {
    if (!active() || review.image || !value || points.back().id(run)!=point ||
        !points.back().target.battle()) return false;
    auto& old=points.back();
    if (old.opening) return old.opening==value;
    Journal next=*this;
    next.points.back().opening=value;
    if (next.persist()) return false;
    *this=std::move(next);
    return true;
}
bool Journal::authorize() {
    // Persist a local write intent BEFORE Trip::apply. A stale second UI
    // cannot discard this journal between the approvals and the slot swap.
    if (!active() || !review.image || review.approvals!=3 || (review.applied&side())) return false;
    Journal next=*this;
    next.writing_=true;
    if (next.persist()) return false;
    *this=std::move(next);
    return true;
}
bool Journal::finish(bool abandon) {
    if (!active() || (abandon?(review.applied!=0 || writing_):review.applied!=3)) return false;
    if (abandon) {
        Bytes live;
        if (read_slot(path,live) || digest(live)!=home) return false;
    }
    if (!journal_disk::update(path,revision_,{})) return false;
    for (const auto& p:points) if (p.seq!=1) journal_disk::retire(path,run,p.id(run));
    if (review.image) journal_disk::retire(path,run,return_id(run,review));
    *this={};
    return true;
}
} // namespace mgmp::expedition
