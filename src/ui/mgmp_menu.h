#pragma once
#include <cstdint>
#include <string>

namespace mgmp { struct ItemText; }
namespace mgmp::expedition { struct Item; }

namespace mgmp::menu {
enum class Page { Home, Create, Join, Friends, Direct, Waiting, Party, Leave };
struct Lobby {
    Page page = Page::Home;
    char addr[64]{};
    int port = 27600;
    uint64_t partner = 0; // Only this Steam ID can be approved for a suspended run.
};

const char* tr(const char* en, const char* zh);
const char* problem(const char* text);
bool chinese();
const ItemText& catalog();
std::string loot_label(const expedition::Item& item);
std::string item_description(const std::string& name);
void navigate(Page page);
void draw_lobby(Lobby& lobby);
void draw_rewards(bool escape);
void draw_party(int port);
void draw_legacy();
std::string party_note();
std::string party_tag();
bool can_leave();

// UI state is local. Network, simulation and file operations remain deferred.
void init(const char* address, int port);
void observe_button(void* button);
void observe_selection(bool opened);
bool update(bool blocked);
void draw(bool escape);
bool modal();
bool hit(float x, float y);
void clear_hit();
}
