#include "mgmp_continuity_internal.h"
#include "mgmp_expedition.h"
#include "mgmp_session.h"
#include "mgmp_savefile.h"
#include "mgmp_log.h"
#include <algorithm>

namespace mgmp::continuity::detail {
namespace {
bool announce(uint64_t id) {
    Packet m;
    m.kind=Kind::Match;m.id=id;
    g.match=id;
    phase(Phase::Match,90000);
    return send(m);
}
bool compare_review(const Review& merged) {
    // The peer contributes only its ordered click receipts. Reconstruct all
    // cats, item debits and local deltas from the original frozen images.
    // No remotely supplied award or destination ever enters a campaign.
    auto candidate=g.book;
    candidate.review=merged;
    Trip ready;
    if (auto e=candidate.restore(ready)) return fail(e);
    if (auto e=g.book.record(merged)) return fail(e);
    g.prepared=std::move(ready);
    return announce(merged.fingerprint());
}
void compare(const Packet& peer) {
    g.high=(std::max)(g.book.sequence,peer.ticket);
    const auto& r=g.book.review;
    if (r.image || peer.review.image) {
        if (r.image && peer.review.image) {
            Review merged;
            if (!reconcile_review(r,peer.review,g.guest,merged)) {
                fail("Different settlement histories. Neither slot was changed.");return;
            }
            compare_review(merged);
            return;
        }
        const auto& host=g.guest?peer.review:r;
        if (!host.image || !host.picks.empty() || host.pending!=kMaxLoot ||
            host.approvals || host.applied) {
            fail("Missing a confirmed settlement. Refusing adventure rollback.");return;
        }
        // Host was interrupted between pinning the final house and delivery.
        // No decisions are possible until BOTH possess this exact return.
        if (g.guest) {
            g.peer=peer;
            phase(Phase::NeedReturn,90000);
        } else {
            Bytes image;
            if (!g.book.returned(image)) {fail("Cannot re-read the final house.");return;}
            if (send_image(image)) announce(host.fingerprint());
        }
        return;
    }
    auto ours=g.book.available(g.prepared.party());
    // Both independently choose from the host's newest-to-oldest order.
    // A guest may be one entry ahead if a crash interrupted a Stored ACK.
    const auto& host=g.guest?peer.available:ours;
    const auto& guest=g.guest?ours:peer.available;
    for (auto id:host) {
        if (std::find(guest.begin(),guest.end(),id)==guest.end()) continue;
        g.match=id;
        // Do not discard newer generations until the peer explicitly
        // confirms the same fallback ID.
        announce(id);
        return;
    }
    fail("No common verified checkpoint. Both original saves preserved.");
}
}
bool receive_return(const Bytes& image) {
    const auto& review=g.peer.review;
    if (!review.image || digest(image)!=review.image || !g.guest || g.book.review.image ||
        !review.picks.empty() || review.pending!=kMaxLoot || review.approvals || review.applied)
        return fail("Final checkpoint mismatch.");
    // A host can have pinned the review under an earlier payout rule before
    // its guest received the image. Verify the original root before pinning.
    if (auto e=g.prepared.replay_review(review,image)) return fail(e);
    if (auto e=g.book.pin(review,image)) return fail(e);
    return compare_review(review);
}
void resume_packet(const Packet& p) {
    if (!g.resuming) return;
    if (p.kind==Kind::Auth && g.phase==Phase::Auth) {
        Secret expected{};
        if (p.id!=g.book.signature() ||
            !authenticate(g.book,session_partners(),g.session,!g.guest,expected) ||
            !same_proof(expected,p.proof)) {
            fail("Partner cannot prove possession of the original joint adventure.");return;
        }
        Packet list;
        list.kind=Kind::Inventory;list.id=p.id;list.ticket=g.book.sequence;
        list.review=g.book.review;
        list.available=g.book.available(g.prepared.party());
        phase(Phase::List,30000);
        send(list);
        return;
    }
    if (p.kind==Kind::Inventory && g.phase==Phase::List && p.id==g.book.signature()) {
        compare(p);
        return;
    }
    if (p.kind==Kind::Match && g.phase==Phase::Match && g.match && p.id==g.match) {
        phase(Phase::Install);
        return;
    }
    fail("Suspended adventure handshake mismatch.");
}

bool install() {
    // Re-open both manifest and local slot after the lobby. Cloud clients
    // and other game instances may have changed either while we were waiting.
    Journal disk;
    const auto type=disk.open(g.book.path,g.book.slot);
    if ((type!=Suspended::Adventure && type!=Suspended::Settlement) ||
        disk.signature()!=g.book.signature() || disk.guest!=g.guest ||
        disk.review.fingerprint()!=g.book.review.fingerprint() ||
        disk.sequence!=g.book.sequence || disk.partners.key!=g.book.partners.key)
        return fail("Adventure journal changed during reconnect.");
    if (auto e=disk.restore(g.prepared)) return fail(e);
    g.book=std::move(disk);
    if (g.book.review.image) {
        if (g.match!=g.book.review.fingerprint()) return fail("Review receipt mismatch.");
        install_resume(std::move(g.prepared),g.book.review.exhausted);
        g.restored_review=true;
        g.resuming=false;
        phase(Phase::Review);
        log_line("RESUME","reopened review picks=%zu approvals=%u applied=%u, no campaign writes",
                 g.book.review.picks.size(),unsigned(g.book.review.approvals),unsigned(g.book.review.applied));
        return true;
    }
    Bytes image;
    const bool fallback=g.point()!=g.match;
    if (auto e=g.book.select(g.match,g.prepared.party(),image)) return fail(e);
    install_resume(std::move(g.prepared),g.book.points.back().exhausted);
    phase(Phase::Loading,120000);
    if (!savefile_resume_map(image)) return fail("Cannot stage the verified resume mirror.");
    log_line("RESUME","selected gen=%llu fallback=%u image=%016llx",
             g.book.points.back().seq,unsigned(fallback),digest(image));
    return true;
}
} // namespace mgmp::continuity::detail
