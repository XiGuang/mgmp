#include "mgmp_room.h"
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <random>
using namespace mgmp::steam::room;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "room failure %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

int main() {
    constexpr uint64_t now = 65532 * 60;   // expiry wraps
    constexpr Code c{kIndividual+123, 456, 6};
    auto text = encode(c);
    Code out{};
    CHECK(text.size() == 29 && !decode(text, now, out));
    CHECK(out.host == c.host && out.token == c.token && out.expires == c.expires);
    CHECK(decode(text, now+600, out) && !out.host);
    CHECK(decode(text+"0", now, out) && decode("", now, out));
    CHECK(decode(text.substr(1), now, out) && decode("not a code", now, out));
    CHECK(encode({kIndividual, 1, 6}).empty() && encode({c.host,0,6}).empty());
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '-') continue;
        for (char b : std::string(kAlphabet)) {
            if (text[i] == b) continue;
            auto typo = text;
            typo[i] = b;
            CHECK(decode(typo, now, out));
        }
    }
    std::mt19937_64 rng(1588);
    for (int i = 0; i < 10000; ++i) {
        const uint64_t utc = uint32_t(rng());
        Code in{kIndividual | uint32_t(rng()) | 1, rng(), uint16_t((utc + 659)/60)};
        auto s = encode(in);
        for (auto& ch : s) ch = ch == '-' ? ' ' : char(std::tolower(ch));
        CHECK(!decode("\n"+s+"\r", utc, out));
        CHECK(out.host == in.host && out.token == in.token && out.expires == in.expires);
    }
    Door d{c, 600000};
    CHECK(d.ask(99, 1, c.token, 1000, false) == Expired);
    CHECK(d.ask(c.host, 1, c.token, 1000, false) == Expired);
    for (uint64_t i=1; i<=kMaxRequests; ++i)
        CHECK(d.ask(kIndividual+i, i, c.token, 1000, false) == Waiting);
    CHECK(d.ask(kIndividual+200, 1, c.token, 2000, false) == Full);
    CHECK(d.ask(kIndividual+2, 42, c.token, 3000, false) == Waiting);
    CHECK(d.ask(kIndividual+2, 2, c.token, 3000, false) == Reject);
    CHECK(d.queue.size()==kMaxRequests && d.queue[1].epoch==42);
    CHECK(!d.take(kIndividual+2, 2, 3001));
    CHECK(!d.take(kIndividual+1, 1, 16000));
    CHECK(d.take(kIndividual+2, 42, 16000) && d.queue.empty());
    CHECK(d.ask(kIndividual+1, 5, c.token, 599999, false) == Waiting);
    CHECK(!d.take(kIndividual+1, 5, 600000));
    CHECK(d.ask(kIndividual+2, 9, c.token, 600001, false) == Expired);
    std::puts("Room codes and admission expiry passed");
}
