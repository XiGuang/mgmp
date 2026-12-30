#pragma once
// A private two-player channel over reliable, ordered Steam messages. The
// transport authenticates the chosen SteamID. Epochs only reject stale traffic.
#include <cstdint>
#include <cstring>
#include <vector>
#include "mgmp_proto.h"

namespace mgmp::steam {
constexpr uint32_t kChunk = 64 * 1024;
constexpr uint32_t kFrameLimit = kMaxSaveBytes + 256;
constexpr uint32_t kMagic = 0x3150474d; // MGP1 (Windows LE)
enum Kind : uint32_t { Host = 1, Guest, Ack, Stream, Pulse, Bye };
struct Header {
    uint32_t magic, kind;
    uint64_t source, destination;
};
static_assert(sizeof(Header) == 24);

struct Wire {
    uint64_t local = 0, remote = 0;
    bool hosting = false, ready = false, peer_left = false;
    std::vector<uint8_t> pending;
    uint32_t expected = 0;

    // Both players explicitly select one another. Sending the first offer
    // implicitly accepts any pending Steam session from that one friend.
    Header offer() const { return {kMagic, hosting ? Host : Guest, local, 0}; }
    Header make(Kind kind) const { return {kMagic, kind, local, remote}; }

    template<class Reply, class Frame>
    const char* receive(const uint8_t* bytes, size_t n, Reply reply, Frame frame,
                        bool& current) {
        current = false;
        if (!bytes || n < sizeof(Header) || n > sizeof(Header) + kChunk)
            return "invalid Steam packet size";
        Header h;
        std::memcpy(&h, bytes, sizeof(h));
        if (h.magic != kMagic || !h.source) return "incompatible Steam protocol";
        bytes += sizeof(h);
        n -= sizeof(h);
        if (h.kind != Stream && n) return "unexpected control payload";
        if (h.kind == Host || h.kind == Guest) {
            if (h.destination || (ready && remote != h.source)) return nullptr;
            if ((h.kind == Host) == hosting) return "choose opposite Steam roles";
            remote = h.source;
            return reply(make(Ack)) ? nullptr : "Steam acknowledgement failed";
        }
        if (h.destination != local) return nullptr;
        if (h.kind == Ack && !ready) {
            // A fresh SDK session can lose one side's original offer. If
            // their ACK arrived first, confirm their epoch before our HELLO
            // so it cannot be dropped at a still-waiting receiver. Room
            // approval already pins remote and uses its own two-way ACK.
            const bool need_reply = remote != h.source;
            remote = h.source;
            if (need_reply && !reply(make(Ack))) return "Steam acknowledgement failed";
            ready = true;
        }
        if (!ready || remote != h.source) return nullptr;
        current = true;
        if (h.kind == Ack || h.kind == Pulse) return nullptr;
        if (h.kind == Bye) {
            peer_left = true;
            return "Steam friend disconnected";
        }
        if (h.kind != Stream || !n) return "invalid Steam message";

        // Same length-prefixed envelope as TCP. Packet boundaries may fall
        // inside the length word, or one packet may carry many small actions.
        while (n) {
            const size_t need = (expected ? expected : 4) - pending.size();
            const size_t take = n < need ? n : need;
            pending.insert(pending.end(), bytes, bytes + take);
            bytes += take;
            n -= take;
            if (take != need) break;
            if (!expected) {
                std::memcpy(&expected, pending.data(), 4);
                if (expected <= kEnvelopeBytes || expected > kFrameLimit)
                    return "bad Steam frame length";
            } else {
                if (!frame(pending.data(), expected)) return "invalid mgmp frame";
                expected = 0;
            }
            pending.clear();
        }
        return nullptr;
    }
};
} // namespace mgmp::steam
