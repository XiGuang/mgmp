#pragma once
#include "mgmp_continuity.h"
#include "mgmp_resume_wire.h"

// Game thread only. Input callbacks set an intent. Networking, writes and
// native transitions run outside ImGui and native button callbacks.
namespace mgmp::continuity::detail {
using namespace expedition;
enum class Phase {
    Off, Auth, List, NeedReturn, Match, Install, Loading, Live,
    Capture, Storing, Receiving, WaitMap, Committing, Execute, Review, Closing, Stopped
};
struct Vote {
    uint64_t id=0,ticket=0,until=0;
    bool retry=false,mine=false,local=false,remote=false,preparing=false;
    bool active() const { return id!=0; }
};
// The slot picker, an interrupted mission and a stop request survive socket
// teardown. Everything else (especially previous votes) is session scoped.
struct Desk {
    Panel panel=Panel::None;
    Action action=Action::None;
    Journal selection{};
    const char* error=nullptr;
    bool exiting=false, close_on_disconnect=false;
    uint64_t since=0;
};
struct Runtime {
    Journal book{};
    uint64_t session=0,epoch=0,deadline=0,match=0,high=0,last_ticket=0;
    Phase phase=Phase::Off;
    bool guest=false,resuming=false,restored_review=false;
    Trip prepared{};
    Bytes image;
    Packet peer{};
    Point pending{};
    Target requested{},deferred{},suggestion{};
    uint64_t suggest_until=0, heartbeat=0;
    bool peer_busy=false;
    bool enter=false,inside=false,after_vote=false,vote_from_guest=false;
    bool menu_local=false,menu_peer=false;
    uint64_t entered_at=0,map_since=0;
    uint64_t next_capture=0;
    const char* capture_wait=nullptr;
    uint64_t pending_opening=0;
    bool checked_opening=false;
    Vote vote{};
    bool live() const { return book.active() && phase==Phase::Live; }
    uint64_t point() const { return book.points.empty()?0:book.points.back().id(book.run); }
};
extern Desk desk;
extern Runtime g;
uint64_t now();
void phase(Phase p,uint64_t timeout=0);
bool send(Packet p);
bool fail(const char* why);
bool send_image(const Bytes& image);
void resume_packet(const Packet& p);
bool install();
bool receive_return(const Bytes& image);
void checkpoint_packet(const Packet& p);
bool receive_map(const Bytes& image);
void tick_live();
void commit_vote();
void arm_exit();
bool at_menu();
void release_slot();
} // namespace mgmp::continuity::detail
