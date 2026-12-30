#pragma once

struct ImFont;
struct ImVec4;

// Draw only inside an active ImGui frame. Dimensions are in 1280 x 720
// design units, whereas ImGui itself takes pixels. Use scale() to convert.
namespace mgmp::menu::skin {

enum class Style { Primary, Normal, Quiet, Danger, Join };

float scale();
void heading_font(ImFont* font);
void portrait(float x,float y,float size,bool ginger);
// Slot order follows the equipment rack. Unknown items use a parcel.
void item_stamp(float x,float y,float size,int slot);
// Always pair begin/end. The body is a scrollable ImGui child. Use a
// different stable id for each page so scroll and edit state stay local.
void begin(const char* id, const char* title, float w = 530, float h = 500, bool cats = true);
void end();
bool button(const char* label, Style style = Style::Normal, float width = 0, float height = 44);
bool close_button();
bool over_paper();
void center(const char* text);

// Standalone windows. The entry is hit-tested only on its own paper tag.
bool entry(const char* label, bool title, bool notify);
bool over_entry();
ImVec4 entry_rect();
void note(const char* message);

} // namespace mgmp::menu::skin
