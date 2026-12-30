// Observation only. No button lookup that can create a default entry, no
// renderer calls and no ownership or availability inferred from bar position.
#include "mgmp_inspect_bar.h"
#include "mgmp_inspect_components.h"
#include "mgmp_config.h"
#include <cmath>
#include <cstring>

namespace mgmp::inspect {
namespace {
thread_local const void* active_menu=nullptr;
using components::read;

// In Steam 25143593 CombatMenu::init assigns the "bEnd" entry this name
// for Button::Click. "bEnd" itself is the menu key, not Button::name.
enum class Name { Other, End, Unreadable };
Name name_of(const void* button) noexcept {
    constexpr char expected[]="Combat_EndTurnButton";
    size_t length=0;
    if (!read(button,kBtn_Name+16,length)) return Name::Unreadable;
    if (length!=sizeof(expected)-1) return Name::Other;
    char text[64]{};
    if (!mem_read_std_string(static_cast<const uint8_t*>(button)+kBtn_Name,text,sizeof text))
        return Name::Unreadable;
    return std::memcmp(text,expected,sizeof expected)==0?Name::End:Name::Other;
}

const char* availability(const void* menu,const void* button,EndButton& out) noexcept {
    uint64_t live=0;
    if (!read(menu,kCM_Subject,out.subject) || !out.subject ||
        !read(menu,kCM_SubjectGen,out.generation) ||
        !mem_read(static_cast<const uint8_t*>(out.subject)-kRefGenOffset,&live,sizeof live) ||
        live!=out.generation) return "stale_subject";
    uintptr_t begin=0,end=0;
    if (!read(menu,kCM_ButtonsBegin,begin) || !read(menu,kCM_ButtonsEnd,end) ||
        !begin || end<=begin || (end-begin)%sizeof(void*) || end-begin>32*sizeof(void*))
        return "invalid_bar";
    unsigned count=0;
    bool member=false;
    for (auto cursor=begin;cursor<end;cursor+=sizeof(void*)) {
        const void* current=nullptr;
        if (!mem_read(reinterpret_cast<const void*>(cursor),&current,sizeof current) || !current)
            return "invalid_bar";
        const auto name=name_of(current);
        if (name==Name::Unreadable) return "invalid_bar";
        if (name==Name::End) ++count;
        member|=current==button;
    }
    if (count!=1 || !member) return "ambiguous_button";
    const void *handler=nullptr,*press_handler=nullptr;
    if (!read(button,kBtn_ClickHandler,handler) || !handler) return "unbound_button";
    uint8_t trigger=0,blocked=0;
    if (!read(button,89,trigger) || trigger>1 || !read(button,0x130,press_handler) || press_handler)
        return "unsupported_trigger";
    out.press=trigger!=0;
    int state=0,mode=0;
    if (!read(button,kBtn_State,state) || (state!=0 && state!=1)) return "disabled";
    if (!read(button,90,blocked) || blocked || !read(button,764,mode) || mode==1) return "blocked";
    double wait=0,elapsed=0;
    if (!read(button,96,wait) || !read(button,104,elapsed) ||
        !std::isfinite(wait) || !std::isfinite(elapsed) || wait>elapsed) return "cooldown";
    return nullptr;
}
} // namespace

BarScope::BarScope(const void* menu) noexcept:previous(active_menu) {
    const auto& c=config();
    active_menu=c.test_copy && c.live_inspect && c.net_native_box?menu:nullptr;
}
BarScope::~BarScope() {active_menu=previous;}

EndButton inspect_end_button(const void* button) noexcept {
    EndButton out;
    if (!active_menu || !button || name_of(button)!=Name::End) return out;
    out.found=true;
    out.blocked=availability(active_menu,button,out);
    return out;
}
} // namespace mgmp::inspect
