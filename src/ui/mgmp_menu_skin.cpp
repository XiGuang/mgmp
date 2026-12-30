// Player-facing co-op paper. Everything uses the active ImGui context and
// the game's aspect-fit canvas. No game objects, textures or game RNG here.
#include "mgmp_menu_skin.h"
#include "mgmp_gameui.h"
#include "imgui.h"

#include <algorithm>
#include <cmath>
#include <cfloat>
#include <cstring>
#include <initializer_list>

namespace mgmp::menu::skin {
namespace {

constexpr ImU32 ink   = IM_COL32(48, 35, 29, 255);
constexpr ImU32 cream = IM_COL32(255, 242, 208, 255);
constexpr ImU32 red   = IM_COL32(154, 54, 39, 255);
constexpr ImU32 warm  = IM_COL32(192, 76, 48, 255);
constexpr ImU32 ochre = IM_COL32(216, 186, 127, 255);
constexpr ImU32 brown = IM_COL32(110, 77, 52, 255);
constexpr ImGuiWindowFlags floating = ImGuiWindowFlags_NoDecoration |
    ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
    ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoFocusOnAppearing;

ImFont* headings = nullptr;
ImVec4 tag{};
bool tag_hovered = false, paper_hovered = false;
struct Close {
    ImDrawList* draw;
    ImVec2 pos;
    bool hover, clicked;
} close{};

struct Canvas {
    ImDrawList* dl;
    ImVec2 origin;
    float s, rot, a, b;
    Canvas(ImDrawList* list, ImVec2 top, float size, float angle = 0)
        : dl(list), origin(top), s(size), rot(angle),
          a(size * std::cos(angle)), b(size * std::sin(angle)) {}
    ImVec2 at(float x, float y) const {
        return {origin.x + x*a - y*b, origin.y + y*a + x*b};
    }
    void line(float x, float y, float u, float v, ImU32 color = ink, float pen = 2) const {
        dl->AddLine(at(x,y), at(u,v), color, pen*s);
    }
    void oval(float x, float y, float u, float v, ImU32 color, float angle = 0) const {
        dl->AddEllipseFilled(at(x,y), {u*s,v*s}, color, angle+rot, 20);
    }
    // Points run clockwise. A torn edge or ear is genuinely concave.
    void shape(std::initializer_list<ImVec2> points, ImU32 fill, float border = 0,
               ImU32 edge = ink) const {
        for (auto p : points) dl->PathLineTo(at(p.x,p.y));
        dl->PathFillConcave(fill);
        if (border > 0) {
            for (auto p : points) dl->PathLineTo(at(p.x,p.y));
            dl->PathStroke(edge, border*s, ImDrawFlags_Closed);
        }
    }
};

void paw(ImDrawList* dl, ImVec2 middle, float size, ImU32 color) {
    Canvas c(dl, middle, size/40, -.18f);
    c.oval(-15,-5,4,6,color,-.5f);
    c.oval(-5,-12,4.5f,6.2f,color);
    c.oval(6,-12,4.5f,6,color);
    c.oval(15,-4,4,5.5f,color,.5f);
    c.oval(0,6,9,11,color);
    c.oval(-7,11,7,6,color,-.36f);
    c.oval(7,11,7,6,color,.36f);
}

void key(ImDrawList* dl, ImVec2 middle, float size, ImU32 color) {
    Canvas c(dl,middle,size/40);
    dl->AddCircle(c.at(7,-7),11*c.s,color,19,3.6f*c.s);
    c.oval(10,-10,3.5f,3.5f,color);
    c.line(1,2,-13,18,color,3.4f);
    c.line(-13,18,-19,11,color,3.4f);
    c.line(-19,11,-15,7,color,3.4f);
    c.line(-15,7,-11,10,color,3.4f);
    c.line(-11,10,-1,0,color,3.4f);
}

// Cat heads overlap the back of the sheet. These are local coordinates
// around the bridge of each nose, so the tilts pivot with the eyes.
void cat(const Canvas& c, bool ginger) {
    constexpr ImU32 fur_dark = IM_COL32(89,83,81,255);
    constexpr ImU32 stripe = IM_COL32(120,57,35,255);
    constexpr ImU32 pink = IM_COL32(211,139,122,255);
    const auto fur = ginger ? IM_COL32(211,137,72,255) : fur_dark;
    c.shape({{-51,8},{-58,-19},{-58,-56},{-40,-48},{-29,-38},{-25,-43},
             {-16,-31},{-3,-34},{-7,-41},{8,-35},{21,-32},{38,-46},{54,-54},
             {52,-36},{46,-30},{53,-28},{54,-13},{52,2},{60,9},{54,13},
             {61,20},{54,21},{45,38},{25,48},{-20,52},{-40,45},{-51,35},
             {-64,34},{-55,26},{-63,24},{-54,18}}, fur, 4);
    c.shape({{-50,-42},{-30,-23},{-45,-11}},pink,2.6f);
    c.shape({{44,-40},{43,-15},{30,-23}},pink,2.6f);
    c.oval(2,32,36,20,IM_COL32(244,221,175,255));
    if (ginger) {
        c.shape({{-18,-28},{-10,-32},{-7,-17}},stripe);
        c.shape({{-3,-29},{8,-30},{2,-11}},stripe);
        c.shape({{12,-30},{21,-29},{11,-17}},stripe);
        c.shape({{-53,11},{-34,15},{-52,18}},stripe);
        c.shape({{50,7},{49,13},{35,14}},stripe);
    }
    for (float d : {-1.f,1.f}) {
        c.line(d*42,21,d*68,16,ink,2.8f);
        c.line(d*43,26,d*66,31,ink,2.5f);
        c.oval(d*25,27,1.5f,1.5f,ink);
        c.oval(d*18,25,1.3f,1.3f,ink);
        c.oval(d*24,3,20,19,ink);
        c.oval(d*24,3,16,15,cream);
        c.oval(d*21,3,4.6f,10,ink,-.14f);
        if (ginger) {
            c.line(d*24,-24,d*34,-21,ink,2.5f);
        } else {
            c.oval(d*24,-8,15,9,fur,d*-.24f);
            c.line(d*5,4,d*45,-9,ink,4.5f);
        }
    }
    c.shape({{-8,21},{0,19},{8,21},{0,28}},pink,2.6f);
    c.line(-1,28,-6,32,ink,2.7f);
    c.line(-6,32,-14,31,ink,2.7f);
    c.line(1,28,7,32,ink,2.7f);
    c.line(7,32,14,29,ink,2.7f);
    if (ginger) {
        c.shape({{-10,32},{0,29},{11,31},{6,41},{-4,42}},ink);
        c.oval(1,38,5,2.4f,pink);
    } else {
        c.shape({{4,32},{11,32},{6,39}},cream,1.6f);
    }
}

void stationery(const Canvas& c, float w, float h, float heads) {
    if (heads > 0) {
        const float m=w*.5f;
        cat({c.dl,c.at(m+61*heads,-39*heads),heads*c.s,.15f},false);
        cat({c.dl,c.at(m-64*heads,-38*heads),heads*c.s,-.15f},true);
        for (float d : {-1.f,1.f}) {
            Canvas accent(c.dl,c.at(m+d*134*heads,-40*heads),heads*c.s);
            accent.line(0,-6,d*17,-22,cream,4);
            accent.line(d*4,1,d*26,-5,cream,4);
        }
    }
    // Fixed creases stay still during scrolling, hover and idle frames.
    const std::initializer_list<ImVec2> edge = {
        {3,7},{.15f*w,2},{.23f*w,4},{.48f*w,1},{.61f*w,4},{w-15,0},
        {w-3,12},{w-4,.19f*h},{w,.21f*h},{w-3,.59f*h},{w-10,.6f*h},
        {w-2,.61f*h},{w-4,.82f*h},{w,h-13},{w-16,h-6},{.8f*w,h-7},
        {.78f*w,h-3},{.58f*w,h-4},{.51f*w,h},{.22f*w,h-4},{.14f*w,h-6},
        {.12f*w,h-3},{9,h},{2,h-16},{4,.74f*h},{0,.69f*h},{4,.43f*h},
        {9,.42f*h},{1,.41f*h},{3,.24f*h},{0,.2f*h}};
    Canvas(c.dl,c.at(3,8),c.s).shape(edge,IM_COL32(24,14,11,148),3);
    int first = c.dl->VtxBuffer.Size;
    c.shape(edge,cream);
    // Tint only this polygon, keeping the alpha feather generated by ImGui.
    for (int i=first;i<c.dl->VtxBuffer.Size;++i) {
        auto& v=c.dl->VtxBuffer[i];
        const float x=(v.pos.x-c.origin.x)/(c.s*w);
        const float y=(v.pos.y-c.origin.y)/(c.s*h);
        const float k=std::clamp(.16f*std::abs(x-.35f)+y*y*.87f,0.f,1.f);
        v.col = (v.col & IM_COL32_A_MASK) | IM_COL32(int(255-26*k),int(245-41*k),int(212-57*k),0);
    }
    for (auto p : edge) c.dl->PathLineTo(c.at(p.x,p.y));
    c.dl->PathStroke(ink,3.6f*c.s,ImDrawFlags_Closed);
    for (int i=0;i<23;++i) {
        float r=4.f*i;
        c.line(15,h-10-r,15+r*.45f,h-10,IM_COL32(102,72,31,24),1);
        c.line(w-18,10+r*.46f,w-18-r,10,IM_COL32(102,72,31,20),1);
    }
    c.line(12,h*.35f,w-12,h*.22f,IM_COL32(139,94,49,21),1);
    c.line(13,h*.35f+1,w-12,h*.22f+1,IM_COL32(255,255,254,78),1);
    Canvas tape(c.dl,c.at(-13,29),c.s,-.46f);
    tape.shape({{1,0},{99,1},{97,6},{100,13},{98,23},{0,22},{3,17},{0,12},{4,8}},
               IM_COL32(196,163,96,227));
    for (float x=6;x<97;x+=3) tape.line(x,2,x+1,21,IM_COL32(255,239,173,88),1.4f);
}

// Clip to a stable slot, not to glyph count. Names can include non-ASCII.
struct Lettering {
    ImFont* font;
    const char* text;
    const char* end;
    float px, width, height;
    Lettering(const char* label, float size, float maxwidth, bool display=true)
        : font(display && headings ? headings : ImGui::GetFont()), text(label),
          end(std::strstr(label,"##")), px(std::max(1.f,std::round(size))) {
        ImVec2 extent=font->CalcTextSizeA(px,FLT_MAX,0,text,end);
        if (extent.x > maxwidth && extent.x > 0) {
            px=std::max(std::ceil(px*.7f),std::floor(px*maxwidth/extent.x));
            extent=font->CalcTextSizeA(px,FLT_MAX,0,text,end);
        }
        width=extent.x;
        height=extent.y;
    }
    void put(ImDrawList* dl, ImVec2 mid, float room, ImU32 color, bool bold=true) const {
        if (room < 1) return;
        ImVec2 pos(mid.x-.5f*std::min(width,room),mid.y-.5f*height);
        ImVec4 clip(mid.x-room*.5f,mid.y-height,mid.x+room*.5f,mid.y+height);
        dl->AddText(font,px,pos,color,text,end,0,&clip);
        if (bold && px>=16) {
            pos.x+=std::max(1.f,std::floor(px*.032f));
            dl->AddText(font,px,pos,color,text,end,0,&clip);
        }
    }
};

constexpr struct Swatch { ImGuiCol idx; ImU32 color; } palette[] = {
    {ImGuiCol_Text,ink}, {ImGuiCol_TextDisabled,brown}, {ImGuiCol_Border,brown},
    {ImGuiCol_CheckMark,red}, {ImGuiCol_Separator,IM_COL32(114,82,53,125)},
    {ImGuiCol_FrameBg,IM_COL32(244,225,181,255)}, {ImGuiCol_FrameBgHovered,cream},
    {ImGuiCol_FrameBgActive,cream}, {ImGuiCol_Button,ochre}, {ImGuiCol_ButtonHovered,cream},
    {ImGuiCol_ButtonActive,IM_COL32(227,166,96,255)}, {ImGuiCol_Header,ochre},
    {ImGuiCol_HeaderHovered,IM_COL32(232,193,120,255)}, {ImGuiCol_HeaderActive,cream},
    {ImGuiCol_PopupBg,cream}, {ImGuiCol_ChildBg,0}, {ImGuiCol_TextSelectedBg,IM_COL32(191,94,46,86)},
    {ImGuiCol_ScrollbarBg,IM_COL32(110,77,52,36)}, {ImGuiCol_ScrollbarGrab,brown},
    {ImGuiCol_ScrollbarGrabHovered,red}, {ImGuiCol_ScrollbarGrabActive,ink}
};

} // namespace

float scale() {
    const ImVec2 v=ImGui::GetMainViewport()->Size;
    return std::max(.01f,std::min(v.x/float(kGameUiWidth),v.y/float(kGameUiHeight)));
}

void heading_font(ImFont* font) { headings=font; }
void item_stamp(float x,float y,float size,int slot) {
    Canvas c(ImGui::GetWindowDrawList(),{x,y},size/40.f,-.11f);
    constexpr ImU32 gold=IM_COL32(242,180,66,255), glass=IM_COL32(139,191,180,255);
    switch (slot) {
    case 0: // folded hat
        c.shape({{-14,7},{-10,-9},{-2,-14},{9,-12},{13,7}},warm,2.8f);
        c.shape({{-18,4},{16,4},{18,10},{-18,10}},gold,2.8f);
        c.line(-6,-5,1,-8,cream,2.4f);
        break;
    case 1: // spectacles
        c.line(-18,-6,-10,0,ink,3);
        c.line(10,0,18,-6,ink,3);
        c.line(-5,0,5,0,ink,3);
        for (float cx:{-9.f,9.f}) {
            c.oval(cx,1,9,10,ink);
            c.oval(cx,1,6.6f,7.5f,glass);
            c.line(cx-3,1,cx+1,-3,cream,2.2f);
        }
        break;
    case 2: // bell
        c.shape({{-17,-13},{0,-8},{17,-13},{15,-6},{0,1},{-15,-6}},warm,2.4f);
        c.oval(0,6,11,11,ink);
        c.oval(0,6,8.5f,8.5f,gold);
        c.oval(0,7,2.5f,2.5f,ink);
        c.line(0,7,0,15,ink,2.4f);
        c.oval(-3,2,2,1.5f,cream);
        break;
    case 3: // blade
        c.line(-14,14,-4,4,ink,7);
        c.line(-14,14,-4,4,warm,3);
        c.shape({{-9,3},{7,-14},{17,-16},{14,-5},{-3,10}},glass,2.5f);
        c.line(-4,4,11,-10,cream,2.2f);
        c.line(-14,0,1,15,ink,6);
        c.line(-14,0,1,15,gold,3);
        break;
    case 4: // lucky charm
        c.shape({{0,-17},{5,-6},{17,-5},{8,4},{10,16},{0,10},{-11,16},{-9,4},{-17,-5},{-5,-6}},gold,2.6f);
        c.oval(0,1,4,4,warm);
        break;
    default:
        c.shape({{-14,-9},{14,-9},{14,13},{-14,13}},ochre,2.5f);
        c.line(-14,-2,14,-2,ink,2);
        c.line(0,-9,0,12,red,5);
        c.shape({{-11,-15},{0,-10},{11,-15},{9,-9},{-9,-9}},warm,2);
        break;
    }
}

void portrait(float x,float y,float size,bool ginger) {
    cat(Canvas(ImGui::GetWindowDrawList(),{x,y},size/128.f,ginger?-.06f:.07f),ginger);
}

void begin(const char* id, const char* title, float w, float h, bool cats) {
    const auto vp=ImGui::GetMainViewport();
    const float s=scale();
    w=std::clamp(w,240.f,1240.f);
    h=std::clamp(h,160.f,680.f);
    ImGui::SetNextWindowPos(vp->Pos);
    ImGui::SetNextWindowSize(vp->Size);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,{0,0});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize,0.f);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize,std::max(1.f,s));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding,4*s);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,{8*s,6*s});
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,{9*s,8*s});
    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize,12*s);
    ImGui::PushStyleVar(ImGuiStyleVar_SeparatorTextPadding,{8*s,3*s});
    for (auto sw : palette) ImGui::PushStyleColor(sw.idx,sw.color);
    ImGui::PushFont(nullptr,std::max(10.f,19*s));
    ImGui::Begin(id,nullptr,floating | ImGuiWindowFlags_NoScrollWithMouse);
    auto* dl=ImGui::GetWindowDrawList();
    // Slide once on opening, not on every internal page change. All hit
    // rectangles use the same top left corner as the moving sheet.
    static int last=-2;
    static double opened=0;
    const int frame=ImGui::GetFrameCount();
    if (last+1!=frame) opened=ImGui::GetTime();
    last=frame;
    const float t=std::clamp(1.f-float(ImGui::GetTime()-opened)/.16f,0.f,1.f);
    const float f=t*t*t;
    dl->AddRectFilled(vp->Pos,{vp->Pos.x+vp->Size.x,vp->Pos.y+vp->Size.y},IM_COL32(21,13,16,int(126-56*f)));
    const float heads = cats ? std::min({1.22f,w/360.f,(672.f-h)/110.f}) : 0;
    const float rise = heads > .46f ? 49*heads : 0;
    const ImVec2 top(vp->GetCenter().x-w*s*.5f,vp->GetCenter().y+(rise-h*.5f+16*f)*s);
    const Canvas c(dl,top,s);
    stationery(c,w,h,rise ? heads : 0.f);
    paper_hovered=ImGui::IsMouseHoveringRect(top,c.at(w,h));
    const float slot=(w-154)*s;
    const Lettering caption(title,42*s,slot);
    caption.put(dl,c.at(w*.5f,43),slot,ink);
    const float flank=std::min(caption.width,slot)*.5f/s+10;
    if (flank+37 < w*.5f-60) {
        for (float d : {-1.f,1.f}) {
            const float x=w*.5f+d*flank;
            c.line(x+d*3,42,x+d*34,33,ink,2.6f);
            c.line(x,44,x+d*40,43,ink,3.6f);
            c.line(x+d*5,47,x+d*32,53,ink,2.6f);
        }
    }
    // Hit-test in the parent before entering the scroller. Only pages
    // which explicitly call close_button() render or act on this control.
    ImGui::SetCursorScreenPos(c.at(w-65,12));
    const bool clicked=ImGui::InvisibleButton("##dismiss",{48*s,48*s});
    close={dl,c.at(w-41,36),ImGui::IsItemHovered(),clicked};
    ImGui::SetCursorScreenPos(c.at(26,79));
    ImGui::BeginChild("##page",{(w-52)*s,(h-105)*s},0,ImGuiWindowFlags_NoSavedSettings);
}

void end() {
    ImGui::EndChild();
    ImGui::End();
    ImGui::PopFont();
    ImGui::PopStyleColor(IM_ARRAYSIZE(palette));
    ImGui::PopStyleVar(8);
}

bool close_button() {
    const Canvas c(close.draw,close.pos,scale()*(close.hover?1.14f:1.f),close.hover?-.09f:.06f);
    const ImU32 color=close.hover?red:ink;
    c.line(-11,-12,11,11,color,5.5f);
    c.line(11,-12,-11,11,color,5.5f);
    return close.clicked;
}

bool over_paper() { return paper_hovered; }

void center(const char* text) {
    const float width=ImGui::GetContentRegionAvail().x;
    const float offset=(width-ImGui::CalcTextSize(text).x)*.5f;
    if (offset > 0) ImGui::SetCursorPosX(ImGui::GetCursorPosX()+offset);
    ImGui::TextWrapped("%s",text);
}

bool button(const char* label, Style style, float width, float height) {
    const float s=scale(), available=std::max(1.f,ImGui::GetContentRegionAvail().x);
    const float px=width>0 ? std::min(width*s,available) : available;
    const ImVec2 p=ImGui::GetCursorScreenPos();
    const bool clicked=ImGui::InvisibleButton(label,{px,height*s},ImGuiButtonFlags_EnableNav);
    if (!ImGui::IsItemVisible() || px<20*s) return false;
    const bool hovering=ImGui::IsItemHovered() || ImGui::IsItemFocused();
    const bool down=ImGui::IsItemActive();
    const bool quiet=style==Style::Quiet, main=style==Style::Primary;
    const bool danger=style==Style::Danger;
    const ImU32 fg=ImGui::GetColorU32(quiet?(hovering?red:ink):
        main||hovering?cream:(danger?red:ink));
    const ImU32 bg=ImGui::GetColorU32(main?(hovering?warm:red):
        hovering?(danger?red:ink):cream);
    const Canvas c(ImGui::GetWindowDrawList(),{p.x,p.y+(down?2:hovering?-1:0)*s},s);
    const float w=px/s, h=height;
    if (!quiet) {
        c.shape({{5,5},{w*.25f,3},{w*.32f,4},{w-15,2},{w-4,5},{w-5,h*.31f},
                 {w-2,h*.37f},{w-6,h-9},{w-13,h-4},{w*.4f,h-2},{w*.13f,h-5},
                 {5,h-3},{7,h*.76f},{2,h*.64f}},bg,3.4f,ImGui::GetColorU32(danger?red:ink));
    }
    const float size=std::min(quiet?22.f:34.f,(quiet?.62f:.55f)*h);
    const float icon=((main || style==Style::Join) && w>160) ? size*1.32f : 0;
    const float slot=(w-20-icon)*s;
    const Lettering text(label,size*s,slot,!quiet || h>=40);
    if (icon) {
        const ImVec2 at=c.at(.5f*(w-std::min(text.width,slot)/s-icon)+size*.5f,h*.5f);
        if (main) paw(c.dl,at,size*s,fg);
        else key(c.dl,at,size*s,fg);
    }
    text.put(c.dl,c.at((w+icon)*.5f,h*.5f),slot,fg,!quiet);
    if (quiet && hovering) {
        const float half=std::min(text.width,slot)*.5f/s;
        c.line(w*.5f-half,h-3,w*.5f+half,h-4,fg);
    }
    return clicked;
}

bool entry(const char* label, bool title, bool notify) {
    const auto vp=ImGui::GetMainViewport();
    const float s=scale();
    const Canvas stage(nullptr,{vp->GetCenter().x-640*s,vp->GetCenter().y-360*s},s);
    const Lettering text(label,(title?48:22)*s,(title?322:96)*s);
    const float w=title ? std::min(text.width/s,322.f)+84 : std::clamp(text.width/s+23,78.f,119.f);
    const float h=title ? 64.f : (std::strchr(label,'\n')?116.f:94.f);
    ImGui::SetNextWindowPos(title ? stage.at(38,355) : stage.at(1280-w,153));
    ImGui::SetNextWindowSize({w*s,h*s});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,{0,0});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize,{1,1});
    ImGui::Begin(title?"##coop_start":"##coop_tab",nullptr,floating | ImGuiWindowFlags_NoNav);
    ImGui::SetCursorScreenPos(ImGui::GetWindowPos());
    const bool clicked=ImGui::InvisibleButton("##open",ImGui::GetWindowSize());
    const ImVec2 lo=ImGui::GetItemRectMin(),hi=ImGui::GetItemRectMax();
    tag={lo.x,lo.y,hi.x,hi.y};
    tag_hovered=ImGui::IsItemHovered();
    auto* store=ImGui::GetStateStorage();
    float& t=*store->GetFloatRef(ImGui::GetID("##t"),0);
    t=std::clamp(t+(tag_hovered?9.f:-13.f)*ImGui::GetIO().DeltaTime,0.f,1.f);
    const float e=t*(2-t);
    const Canvas c(ImGui::GetWindowDrawList(),lo,s);
    if (title) {
        const float width=std::min(text.width,322*s);
        const float x=8+55*e+width*.5f/s;
        text.put(c.dl,c.at(x+2,35),width+3*s,ink);
        text.put(c.dl,c.at(x,32),width+3*s,cream);
        if (e>.01f) paw(c.dl,c.at(29,32),e*43*s,cream);
    } else {
        const float left=8-6*e, bottom=h-8;
        c.shape({{left+4,6},{w+5,2},{w+6,bottom-2},{left+8,bottom},{left,bottom-8}},
                tag_hovered?cream:IM_COL32(244,222,172,255),3.4f);
        const float x=(w+left)*.5f;
        paw(c.dl,c.at(x,33),s*(36+4*e),red);
        text.put(c.dl,c.at(x,(bottom+54)*.5f),s*(w-left-6),ink);
    }
    if (notify) {
        const float pulse=1.f+.09f*std::sin(float(ImGui::GetTime()*5));
        c.oval(w-14,16,12*pulse,12*pulse,red);
        c.line(w-14,9,w-14,17,cream,3);
        c.oval(w-14,21,1.6f,1.6f,cream);
    }
    ImGui::End();
    ImGui::PopStyleVar(2);
    return clicked;
}

bool over_entry() { return tag_hovered; }
ImVec4 entry_rect() { return tag; }

void note(const char* message) {
    if (!message || !*message) return;
    const float s=scale();
    const auto vp=ImGui::GetMainViewport();
    ImGui::PushFont(nullptr,std::max(11.f,21*s));
    const ImVec2 size=ImGui::CalcTextSize(message,nullptr,false,820*s);
    const float w=size.x/s+56, h=size.y/s+26;
    // A map wait can arrive while a short room notification is still up.
    // Separate windows avoid clipping the second line to the first one's size.
    static int last=-1;
    static float offset=0;
    const bool second=last==ImGui::GetFrameCount();
    last=ImGui::GetFrameCount();
    const float top=vp->GetCenter().y-343*s+(second?offset:0);
    offset=(h+3)*s;
    ImGui::SetNextWindowPos({vp->GetCenter().x,top},ImGuiCond_Always,{.5f,0});
    ImGui::SetNextWindowSize({w*s,h*s});
    ImGui::Begin(second?"##coop_hint":"##coop_note",nullptr,floating | ImGuiWindowFlags_NoInputs);
    const Canvas c(ImGui::GetWindowDrawList(),ImGui::GetWindowPos(),s);
    c.shape({{8,4},{w*.37f,1},{w-8,3},{w,h-4},{w*.67f,h-2},{1,h-3}},
            IM_COL32(46,32,28,240));
    c.dl->AddText(ImGui::GetFont(),ImGui::GetFontSize(),c.at(28,13),cream,message,nullptr,820*s);
    ImGui::End();
    ImGui::PopFont();
}

} // namespace mgmp::menu::skin
