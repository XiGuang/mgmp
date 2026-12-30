#pragma once
#include "mgmp_journal.h"

namespace mgmp::continuity {
using expedition::Bytes;
using expedition::Secret;
// Direction is taken from the authenticated connection, not the payload.
// The subprotocol is ordered on the same stream as the associated SAVEFILE.
enum class Kind : uint8_t {
    Auth=1, Inventory, Match, Stage, Stored, Commit, Propose, Poll,
    Answer, Prepare, Prepared, Execute, Cancel, Failed, AtMenu, MapBusy, Suggest
};
struct Packet {
    Kind kind = Kind::Auth;
    uint64_t epoch=0;       // changed only after a jointly committed retry
    uint64_t id=0;          // checkpoint or review fingerprint
    uint64_t ticket=0;      // host-issued vote serial / inventory high water
    bool retry=false, yes=false;
    Secret proof{};
    std::vector<uint64_t> available;
    expedition::Review review;
    expedition::Point point;
    bool valid(bool sender_host) const;
    bool encode(uint64_t connection,bool sender_host,ExpeditionMsg& m,Bytes& data) const;
    bool decode(const ExpeditionMsg& m,bool sender_host);
};

// TCP is for trusted peers. The original HELLO is not encrypted. A new
// connection must prove it retained both halves of that original session.
// Steam also checks the two actual transport identities before this exchange.
bool authenticate(const expedition::Journal& book,const expedition::Partners& now,
                  uint64_t connection,bool guest,Secret& mac);
bool same_proof(const Secret& a,const Secret& b);
} // namespace mgmp::continuity
