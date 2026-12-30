#pragma once
// An invitation routes directly to an individual account in the public Steam
// universe. The opaque room nonce is checked by the host. Possession only
// allows asking to join. The host must approve the specific SteamID + attempt.
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace mgmp::steam::room {

constexpr uint64_t kIndividual = 0x0110000100000000ULL;
constexpr uint32_t kLifetime = 600;  // seconds, enforced on the host's monotonic clock
constexpr size_t kMaxRequests = 8;
constexpr uint64_t kRequestTimeout = 15000;

inline bool individual(uint64_t id) {
    return (id >> 32) == (kIndividual >> 32) && uint32_t(id) != 0;
}

struct Code {
    uint64_t host = 0;
    uint64_t token = 0;
    uint16_t expires = 0;  // UTC minute modulo 65536, for early typo/expiry feedback
};

constexpr char kAlphabet[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
using Raw = std::array<uint8_t, 15>;

inline uint8_t checksum(const Raw& b) {
    uint8_t crc = 1; // format version
    for (size_t i = 0; i < b.size() - 1; ++i) {
        crc ^= b[i];
        for (int j = 0; j < 8; ++j)
            crc = uint8_t((crc << 1) ^ ((crc & 128) ? 7 : 0));
    }
    return crc;
}

inline std::string encode(const Code& c) {
    if (!individual(c.host) || !c.token) return {};
    Raw b{};
    for (int i = 0; i < 4; ++i) b[i] = uint8_t(c.host >> (8*i));
    for (int i = 0; i < 8; ++i) b[i+4] = uint8_t(c.token >> (8*i));
    b[12] = uint8_t(c.expires);
    b[13] = uint8_t(c.expires >> 8);
    b[14] = checksum(b);
    std::string text;
    uint32_t bits = 0;
    int n = 0, digits = 0;
    for (auto v : b) {
        bits = (bits << 8) | v;
        n += 8;
        while (n >= 5) {
            n -= 5;
            if (digits && digits % 4 == 0) text += '-';
            text += kAlphabet[(bits >> n) & 31];
            ++digits;
        }
    }
    return text;
}

inline const char* decode(std::string_view text, uint64_t utc_seconds, Code& out) {
    constexpr const char* bad = "Invalid room code. Check the 24 characters.";
    out = {};
    Raw b{};
    int count = 0, n = 0;
    uint32_t bits = 0;
    for (char c : text) {
        if (c == '-' || c == ' ' || c == '\r' || c == '\n' || c == '\t') continue;
        if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
        const auto v = std::string_view(kAlphabet).find(c);
        if (v == std::string_view::npos || count >= int(b.size())) return bad;
        bits = (bits << 5) | uint32_t(v);
        n += 5;
        if (n >= 8) {
            n -= 8;
            b[count++] = uint8_t(bits >> n);
        }
    }
    if (count != int(b.size()) || n || b[14] != checksum(b)) return bad;
    Code c{kIndividual};
    for (int i = 0; i < 4; ++i) c.host |= uint64_t(b[i]) << (8*i);
    for (int i = 0; i < 8; ++i) c.token |= uint64_t(b[i+4]) << (8*i);
    c.expires = uint16_t(b[12] | b[13] << 8);
    if (!individual(c.host) || !c.token) return bad;
    const auto left = uint16_t(c.expires - uint16_t(utc_seconds / 60));
    if (!left || left > kLifetime / 60 + 2)
        return "Room code expired or system clock incorrect.";
    out = c;
    return nullptr;
}

struct Request {
    uint64_t id, epoch, seen;
};

// Admission packets share Header's shape but have a separate magic. None
// of these reach the gameplay decoder or change Wire's handshake by themselves.
constexpr uint32_t kMagic = 0x3152474d;  // MGR1
enum Control : uint32_t { Ask = 1, Admit, Reject, Full, Expired, Cancel, Waiting };

struct Door {
    Code code{};
    uint64_t deadline = 0;
    std::vector<Request> queue;
    // Reliable resends may already be in flight when a row is dismissed.
    // Remember attempts, not people: an explicit new join gets a new epoch.
    std::array<Request, kMaxRequests * 4> dismissed{};
    size_t next = 0;

    void dismiss(uint64_t id, uint64_t epoch, uint64_t now) {
        dismissed[next] = {id,epoch,now};
        next = (next+1) % dismissed.size();
    }

    bool expired(uint64_t now) const { return now >= deadline; }

    void prune(uint64_t now) {
        for (auto it = queue.begin(); it != queue.end();) {
            if (expired(now) || now - it->seen >= kRequestTimeout) it = queue.erase(it);
            else ++it;
        }
    }

    Control ask(uint64_t id, uint64_t epoch, uint64_t token, uint64_t now, bool occupied) {
        prune(now);
        if (!individual(id) || id == code.host || !epoch || !token || token != code.token ||
            expired(now)) return Expired;
        if (occupied) return Full;
        for (const auto& r : dismissed)
            if (r.id == id && r.epoch == epoch) return Reject;
        for (auto& r : queue) {
            if (r.id == id) {
                if (r.epoch != epoch) dismiss(id,r.epoch,now);
                r = {id, epoch, now};
                return Waiting;
            }
        }
        if (queue.size() >= kMaxRequests) return Full;
        queue.push_back({id, epoch, now});
        return Waiting;
    }

    // A click on an old row can never approve a newer retry, even for the same ID.
    bool take(uint64_t id, uint64_t epoch, uint64_t now) {
        prune(now);
        for (auto it = queue.begin(); it != queue.end(); ++it) {
            if (it->id == id && it->epoch == epoch) {
                queue.erase(it);
                return true;
            }
        }
        return false;
    }
};

} // namespace mgmp::steam::room
