#pragma once
#include "mgmp_journal.h"

namespace mgmp::continuity {
using expedition::Target;
using expedition::Path;
enum class Panel { None, Slot, Damaged, Abandon, Lobby, Sync, Vote, Leaving, Lost, Finished };
enum class Action { None, Resume, Abandon, ConfirmAbandon, Back, Retry, Suspend, Yes, No, Close, ConfirmUnlock };
struct View {
    Panel panel = Panel::None;
    bool guest=false, steam=false, review=false, mine=false, retry=false, approved=false, paid=false, done=false;
    bool waiting_menu=false, peer_busy=false, finish_screen=false;
    uint64_t partner=0, generation=0;
    uint32_t seconds=0;
    int slot=-1;
    Target target{};
    const char* error=nullptr;
};
View view();
void request(Action action); // enqueued only. No disk or native calls in SwapWindow.
bool inspect(const Path& path,int slot);
bool reconnecting();
bool connect_as(bool host,bool steam);
bool blocks_input();
bool block_gameplay();
bool entry_pending();
bool before_payment();
bool leaving();
bool should_open_pause();
bool manual_exit();
bool can_retry();
bool can_suspend();
bool awaiting_map();
bool reviewing_from_menu();
void offline_pump();
void disconnect();
void reset();
void init(uint64_t session);
const char* start(const expedition::Loadouts& kits);
bool pump(); // true while a protocol transition owns the frame
void receive(const ExpeditionMsg& m);
bool incoming(const SaveFileMsg& m);
bool accepting_game();
bool return_saved(const ExpeditionMsg& m,const expedition::Bytes& image);
bool decision(const ExpeditionMsg& m,bool pending=false);
bool completed();
void failed();
void abort(const char* reason);
uint64_t map_receipt();
uint64_t battle_identity(uint64_t seed);
bool check_opening(const HashMsg& hash);
void loaded();
// Between-node gate. Staging never saves the middle of a battle or event.
bool before_node(const Target& target);
bool next_entry(Target& target);
void entered(const Target& target);
void map_tick();
void suggest(const Target& target);
bool suggestion(Target& target);
#ifdef MGMP_SESSION_TEST
extern uint64_t test_clock_ms;
#endif
} // namespace mgmp::continuity
