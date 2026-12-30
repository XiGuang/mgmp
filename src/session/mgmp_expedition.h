#pragma once
#include "mgmp_expedition_model.h"

namespace mgmp::expedition {

// All calls on the game thread. The panel queues disk/server actions for the
// next frame, never a native scene change during SwapWindow.
void init(bool guest, uint64_t id);
const Box& box();
bool local_box(const uint64_t* ids,size_t count);
bool native_depart(const HousePrepMsg& request);
void cancel_ready();
// After the two Ready messages and before entering native prep. The menu
// queues intent only. All sends and transitions run in the session pump.
enum class RoutePhase { Off, Waiting, Editing, Proposed, Accepted, Locking, Agreed };
struct RouteView {
    RoutePhase phase=RoutePhase::Off;
    bool guest=false;
    uint8_t local_mask=0, peer_mask=0, act=0, difficulty=0, suggestion=0, suggested_difficulty=0;
    uint64_t run=0, round=0;
    bool active() const {return phase!=RoutePhase::Off && phase!=RoutePhase::Agreed;}
};
RouteView route_view();
void request_route(uint8_t act,uint8_t difficulty);
void withdraw_route();
void cancel_route();
// Diagnostic sample only. Keep the native start and input guard after this.
void native_starting();
void native_started();
void native_slot_opened();
bool private_map_pending();
bool private_map_blocks_input();
bool waiting_for_peer_map();
void home_saved();
bool native_waiting();
bool native_review();
void back_home();
void reset();
void install_resume(Trip&& restored,uint64_t exhausted);
uint64_t exhausted_items();
bool returning_home();
const Trip& trip();
const char* status();
bool status_is_error();
void pick_slot(const Path& path, int index);
void toggle(size_t index);
void request_lock();
void request_pick(uint32_t index);
void request_approval();
void request_apply();
bool awaiting_delivery();
bool ready_to_write();
bool allow_new_day();
void pump();
void receive(uint8_t from, const ExpeditionMsg& message);
void interrupt(const char* reason, bool tell_peer = true);

// The initial Party checkpoint is assembled in pump(). The other two arrive
// through the existing House WAL-checkpointed save publish path.
bool publish_marker(Op operation, const SaveFileMsg& checkpoint);
bool accept_checkpoint(const SaveFileMsg& checkpoint);
void observe_inventory(const InventoryMsg& inventory, const WornGear& equipped);
void remember_worn(size_t party_index, const CatDataMsg& raw);
void returning(bool success);
bool can_publish();

} // namespace mgmp::expedition
