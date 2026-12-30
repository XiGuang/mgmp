#include "mgmp_journal.h"
#include <algorithm>

namespace mgmp::expedition {
namespace {
constexpr auto kUnexpected = "Unexpected expedition message or checkpoint.";
constexpr auto kMissing = "Select exactly two cats first.";
constexpr auto kDispute = "Equipment draft mismatch. No slot changed.";
static_assert(kRecordLimit == kExpeditionRecord);

// Delivery of the immutable selection is distinct from forming the party.
// Include the source day, both IDs and their exact records, in selection order.
uint64_t selection_hash(uint32_t day, const Pair& pair) {
    const uint64_t fields[]{day, pair[0].key, pair[0].record.size(),
        savefile_hash(pair[0].record.data(),uint32_t(pair[0].record.size())),
        pair[1].key, pair[1].record.size(),
        savefile_hash(pair[1].record.data(),uint32_t(pair[1].record.size()))};
    return savefile_hash(fields,sizeof(fields));
}
}

void Trip::begin(bool guest, uint64_t run) {
    *this = {};
    guest_ = guest;
    run_ = run;
    stage_ = run ? Stage::Picking : Stage::Off;
}

void Trip::abort() {
    if (stage_ == Stage::Off || stage_ == Stage::Applied) return;
    stage_ = Stage::Aborted;
    original_.clear();
    result_ = {};
    visitors_ = {};
    home_ = {};
}

bool Trip::in_sandbox() const {
    return stage_ == Stage::House || stage_ == Stage::Adventure ||
           stage_ == Stage::Prepared || stage_ == Stage::Confirming ||
           stage_ == Stage::Review || stage_ == Stage::Applied;
}

bool Trip::owner(uint64_t uid, uint8_t& peer) const {
    if (!uid || !in_sandbox()) return false;
    for (size_t i=0; i<party_.keys.size(); ++i) {
        if (party_.keys[i] == uid) {
            peer = i < 2 ? kHostPeer : 1;
            return true;
        }
    }
    return false;
}

const char* Trip::select_slot(const Path& slot, int index) {
    if (stage_ != Stage::Picking || index < 0) return "This party has already been locked.";
    mine_ = {};
    home_ = {};
    original_.clear();
    path_.clear();
    slot_ = -1;
    if (auto e = read_slot(slot, original_)) return e;
    if (auto e = read_home(original_, home_)) return e;
    path_ = slot;
    slot_ = index;
    return nullptr;
}

const char* Trip::enter_home(const Path& path,int slot,const Bytes* verified) {
    if (stage_!=Stage::Picking || slot<0) return kUnexpected;
    Bytes snapshot;
    Home home;
    if (verified) snapshot=*verified;
    else if (auto e=read_slot(path,snapshot)) return e;
    if (auto e=read_home(snapshot,home,true)) return e;
    path_=path; slot_=slot;
    original_=std::move(snapshot); home_=std::move(home);
    stage_=Stage::Local;
    return nullptr;
}

const char* Trip::save_lab_home(const Bytes& snapshot,uint64_t backup_id) {
    if (stage_!=Stage::Local || path_.filename()!=L"campaign01.sav" ||
        path_.parent_path().parent_path().filename()!=L"mgmp-lab") return kUnexpected;
    if (snapshot==original_) return nullptr;
    Home home;
    if (auto e=read_home(snapshot,home,true)) return e;
    Result saved;
    saved.updated=snapshot;
    Path backup;
    if (auto e=apply_result(path_,backup_id,original_,saved,backup)) return e;
    original_=snapshot;home_=std::move(home);
    return nullptr;
}

const char* Trip::depart(const Pair& selected,const Bytes& snapshot) {
    if (stage_!=Stage::Local || selected[0].key==selected[1].key) return kUnexpected;
    Home home;
    if (auto e=read_home(snapshot,home)) return e;
    Pair chosen;
    for (int i=0;i<2;++i) {
        Details info;
        if (!describe(selected[i].record,info)) return kUnexpected;
        for (const auto& c:home.cats)
            if (c.cat.key==selected[i].key && c.info.identity==info.identity) chosen[i]=c.cat;
        if (!chosen[i].key) return "Box changed before departure. Original preserved.";
    }
    original_=snapshot; mine_=std::move(chosen); home_=std::move(home);
    stage_=Stage::Prep;
    return nullptr;
}

const char* Trip::joint(const Loadouts& kits,const ExpeditionMsg& m,const Bytes& image) {
    if (stage_!=Stage::Prep || m.run!=run_ || m.op!=Op::Joint || !expedition_valid(m) ||
        image.empty() || image.size()>kMaxSaveBytes ||
        m.hash!=savefile_hash(image.data(),uint32_t(image.size()))) return kUnexpected;
    Keys ids;
    std::copy_n(m.keys,4,ids.begin());
    if (auto e=inspect_launch(image,kits,ids,party_)) return e;
    if (kits[guest_].day!=home_.day) return kUnexpected;
    for (int i=0;i<2;++i) {
        Details d;
        if (!describe(mine_[i].record,d) || party_.identities[2*int(guest_)+i]!=d.identity)
            return kUnexpected;
    }
    if (!preserve_copy(path_,run_,Archive::Home,original_) ||
        !preserve_copy(path_,run_,Archive::Launch,image)) return "Cannot verify checkpoint backup.";
    party_hash_=launch_hash_=m.hash;
    stage_=Stage::Loading;
    return nullptr;
}
bool Trip::loaded(uint64_t hash) {
    if (stage_!=Stage::Loading || hash!=launch_hash_) return false;
    stage_=Stage::Adventure;
    return true;
}

bool Trip::toggle(size_t index) {
    if (stage_ != Stage::Picking || index >= home_.cats.size()) return false;
    const auto& cat = home_.cats[index].cat;
    for (auto& p : mine_) if (p.key == cat.key) { p = {}; return true; }
    for (auto& p : mine_) if (!p.key) { p = cat; return true; }
    return false;
}

const char* Trip::lock() {
    if (stage_ != Stage::Picking || !mine_[0].key || !mine_[1].key) return kMissing;
    Bytes current;
    if (auto e = read_slot(path_, current)) return e;
    if (current != original_) return "Slot changed. Pick it again.";
    if (guest_) offer_hash_ = selection_hash(uint32_t(home_.day),mine_);
    stage_ = Stage::Locked;
    return nullptr;
}

bool Trip::offer(ExpeditionMsg& m, Bytes& buffer) const {
    if (!guest_ || stage_ != Stage::Locked) return false;
    m = {};
    m.op = Op::Offer;
    m.run = run_;
    m.day = uint32_t(home_.day);
    buffer.clear();
    for (int i=0; i<2; ++i) {
        m.keys[i] = mine_[i].key;
        m.size[i] = uint32_t(mine_[i].record.size());
        buffer.insert(buffer.end(), mine_[i].record.begin(), mine_[i].record.end());
    }
    m.data = buffer.data();
    return expedition_valid(m);
}

const char* Trip::accept_offer(const ExpeditionMsg& m) {
    if (guest_ || m.op != Op::Offer || m.run != run_ || !m.data || !expedition_valid(m))
        return kUnexpected;
    if (remote_locked()) {
        // An ACK and a retry can cross even after the Party has been sent.
        // Never replace a locked pair, reload the slot or form another party.
        const auto* p = m.data;
        if (m.day != guest_day_) return kUnexpected;
        for (int i=0; i<2; ++i) {
            const auto& cat = visitors_[i];
            if (cat.key != m.keys[i] || cat.record.size() != m.size[i] ||
                std::memcmp(cat.record.data(),p,m.size[i])) return kUnexpected;
            p += m.size[i];
        }
        return nullptr;
    }
    if (stage_ != Stage::Locked && stage_ != Stage::Picking) return kUnexpected;
    Pair offer{};
    auto data = m.data;
    for (int i=0; i<2; ++i) {
        offer[i] = {m.keys[i], Bytes(data,data+m.size[i])};
        data += m.size[i];
        Details info;
        if (!describe(offer[i].record, info) || !info.eligible(m.day))
            return "Guest offered an invalid or ineligible cat.";
    }
    visitors_ = std::move(offer);
    guest_day_ = m.day;
    offer_hash_ = selection_hash(m.day,visitors_);
    return nullptr;
}

const char* Trip::create_party(ExpeditionMsg& m, Bytes& sandbox) {
    if (!can_assemble()) return kUnexpected;
    Keys keys;
    if (auto e = assemble(original_,mine_,visitors_,guest_day_,keys,sandbox)) return e;
    m = {};
    m.op = Op::Party;
    m.run = run_;
    m.hash = savefile_hash(sandbox.data(), uint32_t(sandbox.size()));
    std::copy(keys.begin(),keys.end(),m.keys);
    return checkpoint(m,sandbox);
}

const char* Trip::checkpoint(const ExpeditionMsg& m, const Bytes& image) {
    if (m.run != run_ || !expedition_valid(m) || image.empty() ||
        image.size() > kMaxSaveBytes || savefile_hash(image.data(), uint32_t(image.size())) != m.hash)
        return kUnexpected;
    if (m.op == Op::Party && stage_ == Stage::Locked) {
        Keys keys;
        std::copy_n(m.keys,4,keys.begin());
        if (auto e = inspect_party(image, keys, mine_, guest_, home_.day, party_)) return e;
        party_hash_ = m.hash;
        stage_ = Stage::Staging;
        return nullptr;
    }
    if (m.op == Op::Launch && stage_ == Stage::House) {
        if (!verify_departure(image, party_))
            return "The four departing cats did not match the selected party.";
        stage_ = Stage::Adventure;
        launch_hash_ = m.hash;
        return nullptr;
    }
    if (m.op == Op::Return && stage_ == Stage::Adventure) {
        if (m.exhausted && (!party_.separate || party_.carried.size()>52 ||
            (m.exhausted>>party_.carried.size()))) return kUnexpected;
        party_.exhausted=m.exhausted;
        // P51 pins the successful calculation and its return together in
        // Journal::pin. Never publish an immutable archive before validation.
        if (auto e = settle(original_,mine_,party_,guest_,image,result_,m.worn)) {
            // Retry only with the last committed home-entry snapshot of this
            // exact trip. A pinned review must replay from the same evidence.
            if (!party_.separate || party_.legacy_progress) return e;
            Journal journal;
            journal.open(path_,slot_);
            if (!journal.active() || journal.run!=run_ || journal.guest!=guest_ ||
                journal.launch!=launch_hash_ || journal.home!=digest(original_) ||
                (journal.review.image && journal.review.image!=m.hash) || journal.points.empty())
                return e;
            const auto& point=journal.points.back();
            Bytes map;
            MapKit kit;
            if (point.target.node.type!=4 || point.exhausted!=m.exhausted ||
                !journal.read(point,party_,map) || read_map_kit(map,party_,kit)) return e;
            if (auto error=settle(original_,mine_,party_,guest_,image,result_,m.worn,&kit))
                return error;
        }
        stage_ = Stage::Prepared;
        // Bind the review to all common inputs, including the exact order
        // and ownership of the transferable items. Private slots differ.
        std::vector<uint64_t> ids{party_hash_,launch_hash_,m.hash,m.exhausted,
            savefile_hash(m.worn.data(),sizeof(m.worn)),result_.worn.size(),result_.choices.size()};
        for (const auto& a : result_.worn) {
            ids.push_back(a.cat);
            ids.push_back(savefile_hash(a.item.bytes.data(),uint32_t(a.item.bytes.size())));
        }
        for (const auto& c : result_.choices)
            ids.push_back(savefile_hash(c.item.bytes.data(),uint32_t(c.item.bytes.size())));
        // The prior split could differ by one between the two players.
        // Keep its exact root for replays. New reviews bind both equal payouts.
        if (party_.payout==Payout::Food80) {
            ids.push_back(result_.gold);
            ids.push_back(result_.food);
            // A replay must never silently change an already approved award.
            if (party_.separate && !party_.legacy_progress) ids.push_back(0x485041544831ull); // HPATH1
        }
        final_hash_ = savefile_hash(ids.data(),uint32_t(ids.size()*sizeof(uint64_t)));
        return nullptr;
    }
    return kUnexpected;
}

bool Trip::receipt(ExpeditionMsg& out) const {
    out = {};
    out.hash = final_hash_;
    out.run = run_;
    if (!guest_ && remote_locked() && (stage_ == Stage::Picking || stage_ == Stage::Locked)) {
        out.op = Op::OfferAck;
        out.hash = offer_hash_;
    } else if (guest_ && stage_ == Stage::Staging) {
        out.op = Op::Staged;
        out.hash = party_hash_;
    } else if (!guest_ && stage_ == Stage::House) {
        out.op = Op::Enter;
        out.hash = party_hash_;
    } else if (stage_ == Stage::Applied) out.op = Op::Applied;
    else if (guest_ && stage_ == Stage::Prepared) out.op = Op::Prepared;
    else if (!guest_ && stage_ == Stage::Confirming) out.op = Op::Confirm;
    else if (guest_ && stage_ == Stage::Confirming) out.op = Op::Receipt;
    else if (!guest_ && stage_ == Stage::Review && !picked_) out.op = Op::ReviewOpen;
    else return false;
    return true;
}

bool Trip::acknowledge(const ExpeditionMsg& m) {
    if (m.run != run_ || !m.hash) return false;
    if (guest_ && stage_ == Stage::Locked && m.op == Op::OfferAck && m.hash == offer_hash_) {
        offer_acknowledged_ = true;
        return true;
    }
    if (stage_ == Stage::Staging && m.hash == party_hash_ &&
        m.op == (guest_ ? Op::Enter : Op::Staged)) {
        stage_ = Stage::House;
        return true;
    }
    if (!final_hash_ || m.hash != final_hash_) return false;
    if (m.op == Op::Applied && (can_apply() || stage_ == Stage::Applied)) {
        remote_applied_ = true;
        return true;
    }
    if (stage_ == Stage::Prepared && m.op == (guest_ ? Op::Confirm : Op::Prepared))
        stage_ = Stage::Confirming;
    else if (stage_ == Stage::Confirming && m.op == (guest_ ? Op::ReviewOpen : Op::Receipt))
        stage_ = Stage::Review;
    else return false;
    return true;
}

const char* Trip::assign(uint32_t index, bool guest) {
    if (!drafting() || guest != (picked_%2 == 0) || index >= result_.choices.size() ||
        result_.choices[index].owner != -1) return kDispute;
    result_.choices[index].owner = int(guest);
    const uint64_t entry[]{final_hash_,picked_,index,uint64_t(guest)};
    final_hash_ = savefile_hash(entry,sizeof(entry));
    if (++picked_ == result_.choices.size()) return complete_loot(guest_,result_);
    return nullptr;
}

const char* Trip::pick(uint32_t index, ExpeditionMsg& out) {
    out = {};
    out.op = Op::Pick;
    out.run = run_;
    out.hash = final_hash_;
    out.pick = index;
    return assign(index,guest_);
}

bool Trip::approve(ExpeditionMsg& out) {
    if (stage_ != Stage::Review || drafting() || approved_ || result_.updated.empty()) return false;
    out = {};
    out.op = Op::Approve;
    out.run = run_;
    out.hash = final_hash_;
    approved_ = true;
    return true;
}

const char* Trip::accept_decision(const ExpeditionMsg& m) {
    if (stage_ != Stage::Review || m.run != run_ || m.hash != final_hash_ || !expedition_valid(m))
        return kDispute;
    if (m.op == Op::Pick) return assign(m.pick,!guest_);
    if (m.op != Op::Approve || drafting() || result_.updated.empty()) return kDispute;
    remote_approved_ = true;
    return nullptr;
}

const char* Trip::replay_review(const Review& review,const Bytes& image) {
    if (!review.valid() || !review.image || stage_!=Stage::Loading || !loaded(launch_hash_))
        return kUnexpected;
    ExpeditionMsg m{};
    m.run=run_; m.hash=review.image; m.worn=review.worn; m.exhausted=review.exhausted;
    m.op=Op::Return;
    if (review.split_food) party_.payout=Payout::SplitFood;
    party_.legacy_progress=review.split_food;
    if (auto e=checkpoint(m,image)) return e;
    if (final_hash_!=review.root && party_.separate && !party_.legacy_progress) {
        // P55 through P56-R3 used Food80 without the hard-path rule marker.
        // Recompute the original result and require its exact receipt.
        party_.legacy_progress=true;
        stage_=Stage::Adventure;
        if (auto e=checkpoint(m,image)) return e;
    }
    if (final_hash_!=review.root) return kDispute;
    stage_=Stage::Review;
    for (auto pick:review.picks)
        if (auto e=assign(pick,picked_%2==0)) return e;
    if (final_hash_!=review.head || (review.approvals && (drafting() || result_.updated.empty())) ||
        (review.pending!=kMaxLoot && (!my_turn() || review.pending>=result_.choices.size() ||
                                     result_.choices[review.pending].owner!=-1))) return kDispute;
    approved_=(review.approvals&(guest_?2:1))!=0;
    remote_approved_=(review.approvals&(guest_?1:2))!=0;
    remote_applied_=(review.applied&(guest_?1:2))!=0;
    return nullptr;
}

bool Trip::recognize_applied() {
    if (!can_apply() || !applied_before(path_,run_,original_,result_.updated,backup_)) return false;
    SettlementAudit audit;
    if (audit_settlement(original_,result_.updated,audit,result_.debits,mine_) ||
        !result_matches(audit,mine_,guest_,result_)) return false;
    stage_=Stage::Applied;
    return true;
}

const char* Trip::apply() {
    if (stage_ == Stage::Applied) return nullptr;
    if (!can_apply()) return "Waiting for both players to approve the split.";
    SettlementAudit audit;
    if (audit_settlement(original_,result_.updated,audit,result_.debits,mine_) || !result_matches(audit,mine_,guest_,result_))
        return "Settlement verification failed. No slot changed.";
    if (party_.separate && !preserve_copy(path_,run_,Archive::Approved,result_.updated))
        return "Cannot verify checkpoint backup.";
    if (auto e = apply_result(path_,run_,original_,result_,backup_)) return e;
    stage_ = Stage::Applied;
    return nullptr;
}

} // namespace mgmp::expedition
