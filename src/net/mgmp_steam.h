#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include "mgmp_room.h"

namespace mgmp::steam {
struct Friend { uint64_t id; std::string name; bool playing = false; };
const char* friends(std::vector<Friend>& out);
const char* start(bool host, uint64_t friend_id);
// An empty code creates a room, otherwise this asks the encoded host to join.
const char* start_room(const char* code);
bool in_room();
bool room_request_delivered();
const char* room_code();
unsigned room_seconds_left();
const std::vector<room::Request>& requests();
bool decide(uint64_t id, uint64_t epoch, bool approve);
uint64_t peer_id();
uint64_t local_id(); // 0 when no Steam API is available
const char* persona(uint64_t id);
// Observe the game's existing callback pump. Never call SteamAPI_RunCallbacks.
void listen_for_invites();
uint64_t invited_by();
void dismiss_invite();
bool active();
bool ready();
unsigned friend_seconds_left();
bool invite();
void stop(bool notify);
// Game-thread only. Retire the private channel after Steam had a chance to
// transmit the final control packet, including while the panel is idle.
void drain_closing_channels(uint64_t now);
using Frame = bool (*)(const uint8_t*, uint32_t);
const char* pump(Frame frame);
const char* flush(const uint8_t* data, size_t length, size_t& consumed);
} // namespace mgmp::steam
