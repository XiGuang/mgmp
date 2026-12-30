#pragma once
#include "mgmp_expedition_model.h"

// P51. All paths come from a native local slot. A Journal is durable state
// for ONE joint adventure, not a second campaign save. Its identity survives
// a new lobby. No actor, screen address, SQLite handle or network buffer is
// ever kept here. Only Trip::apply may replace a campaign during settlement.
namespace mgmp::expedition {

using Secret = std::array<uint8_t,32>;
struct Partners {
    uint64_t build = 0, resources = 0;
    uint64_t host = 0, guest = 0; // both zero for direct TCP
    Secret key{};                // established once per connection, never logged
    bool matches(const Partners& other) const;
    bool valid() const;
};

struct Target {
    EnterNodeMsg node{};
    std::array<uint64_t,3> rest{}; // all 32 bytes at MapNode+0x118
    bool valid() const;
    bool operator==(const Target& rhs) const;
    bool battle() const;
};
struct Point {
    uint64_t seq = 0, image = 0, exhausted = 0;
    Target target{}; // empty on an ordinary map checkpoint
    // Local observation, outside the shared checkpoint ID. A peer that
    // crashed before the first turn may not have observed this hash yet.
    uint64_t opening=0;
    uint64_t id(uint64_t run) const;
    void encode(Writer& w) const;
    bool decode(Reader& r);
};
constexpr size_t kHistory = 3;

struct Review {
    uint64_t image = 0, exhausted = 0, root = 0, head = 0;
    WornGear worn{};
    bool split_food = false; // pinned before P55, including partial writes
    std::vector<uint32_t> picks;
    // Bits 0 and 1 always mean host and guest respectively.
    uint8_t approvals = 0, applied = 0;
    uint32_t pending = kMaxLoot; // our last, possibly unacknowledged click
    bool valid() const;
    uint64_t fingerprint() const;
    void encode(Writer& w) const;
    bool decode(Reader& r);
};

// Recover from a lost delivery ACK. The only admissible difference in the
// draft is one click owned by the shorter side AND recorded there as pending.
bool reconcile_review(const Review& local,const Review& remote,bool guest,Review& out);

enum class Suspended { None, Adventure, Settlement, Damaged };
struct Journal {
    Path path;
    int slot = -1;
    bool guest = false;
    uint64_t run = 0, home = 0, launch = 0, sequence = 0;
    Partners partners{};
    Loadouts kits{};
    Keys keys{};
    // One extra entry while an ACK is travelling. The host only advertises
    // confirmed entries. The initial map is preserved independently as launch.
    std::vector<Point> points;
    Review review{};
    bool active() const { return run && revision_; }
    uint64_t signature() const;
    bool writing() const { return writing_; }
    bool authorize();
    bool remember_opening(uint64_t point,uint64_t value);
    uint8_t side() const { return guest ? 2 : 1; }
    Suspended open(const Path& slot_path, int index);
    const char* start(const Trip& trip,const Loadouts& both,const Partners& players);
    const char* restore(Trip& trip) const; // verifies ORIGINAL or prior applied image
    const char* stage(const Point& point,const Bytes& image,const Party& party);
    const char* commit(const Point& point,const Party& party);
    bool read(const Point& point,const Party& party,Bytes& image) const;
    std::vector<uint64_t> available(const Party& party) const;
    const char* select(uint64_t id,const Party& party,Bytes& image);
    bool returned(Bytes& image) const;
    const char* pin(const Review& state,const Bytes& image);
    const char* record(const Review& state);
    // Terminal operations only change the journal. Never restore an old
    // backup over a campaign, including on abandon or version mismatch.
    bool finish(bool abandon);
private:
    uint64_t revision_ = 0;
    bool writing_ = false;
    const char* persist();
};

uint64_t digest(const Bytes& b);
bool read_archive(const Path& slot,uint64_t run,Archive kind,Bytes& image);
bool applied_before(const Path& slot,uint64_t run,const Bytes& original,
                    const Bytes& result,Path& backup);
namespace journal_disk {
enum class Read { Missing, Ok, Error };
Read read(const Path& slot,Bytes& bytes);
bool update(const Path& slot,uint64_t expected,const Bytes& bytes);
bool store(const Path& slot,uint64_t run,uint64_t id,const Bytes& image);
bool load(const Path& slot,uint64_t run,uint64_t id,Bytes& image);
void retire(const Path& slot,uint64_t run,uint64_t id);
}
} // namespace mgmp::expedition
