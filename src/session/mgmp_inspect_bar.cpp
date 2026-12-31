// Observation only. No button lookup that can create a default entry, no
// renderer calls and no ownership or availability inferred from bar position.
#include "mgmp_inspect_bar.h"
#include "mgmp_inspect_components.h"
#include "mgmp_config.h"
#include "mgmp_rtti.h"
#include "mgmp_log.h"
#include <cstring>

namespace mgmp::inspect {
namespace {
thread_local BarScope* active=nullptr;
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

const char* bar_members(const void* menu,const void*& subject,uint64_t& gen,
                        uintptr_t& begin,uintptr_t& end) noexcept {
    uint64_t live=0;
    if (!read(menu,kCM_Subject,subject) || !subject ||
        !read(menu,kCM_SubjectGen,gen) ||
        !mem_read(static_cast<const uint8_t*>(subject)-kRefGenOffset,&live,sizeof live) ||
        live!=gen) return "stale_subject";
    if (!read(menu,kCM_ButtonsBegin,begin) || !read(menu,kCM_ButtonsEnd,end) ||
        !begin || end<=begin || (end-begin)%sizeof(void*) || end-begin>max_bar_buttons*sizeof(void*))
        return "invalid_bar";
    return nullptr;
}

const char* availability(const void* menu,const void* button,EndButton& out) noexcept {
    uintptr_t begin=0,end=0;
    if (auto failure=bar_members(menu,out.subject,out.generation,begin,end)) return failure;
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
    return components::click_blocker(button,out.press);
}

// 25143593 PlayerBrain::RefreshButtons builds the handler at 0x77B521.
// CombatMenu::show copies Option::onClick into the button at 0x2B09C8.
// The lambda's operator() at 0x77C5D0 reads the captured brain and ability.
// Never invoke it to infer what the button does.
const char* skill_binding(const void* button,const void* actor,const void* brain,SkillBar::Item& item) noexcept {
    constexpr char expected[]=".?AV?$_Func_impl_no_alloc@V<lambda_1>@?O@??RefreshButtons@"
                              "PlayerBrain@glaiel@@QEAAX_N@Z@X$$V@std@@";
    size_t n=0;
    if (!read(button,kBtn_Name+16,n)) return "invalid_bar";
    if (n!=sizeof("Combat_MoveButton")-1 && n!=sizeof("Combat_AttackButton")-1 &&
        n!=sizeof("Combat_SpellButton")-1) return nullptr;
    char name[64]{};
    if (!mem_read_std_string(static_cast<const uint8_t*>(button)+kBtn_Name,name,sizeof name))
        return "invalid_bar";
    const bool move=!std::strcmp(name,"Combat_MoveButton"),attack=!std::strcmp(name,"Combat_AttackButton");
    if (!move && !attack && std::strcmp(name,"Combat_SpellButton")) return nullptr;
    uint8_t is_active=0,enabled=0,destroyed=0;
    if (!read(button,kComp_Active,is_active) || !read(button,kComp_Enabled,enabled) ||
        !read(button,kComp_Destroyed,destroyed)) return "invalid_bar";
    if (is_active!=1 || enabled!=1 || destroyed) return nullptr;
    const void *handler=nullptr,*owner=nullptr,*caster=nullptr;
    char raw[160]{};
    // Log each failed invariant once per button family. Never include a
    // pointer, character identifier or string read from the game.
    auto rejected=[&](unsigned step) {
        static thread_local uint32_t seen=0;
        constexpr const char* checks[]={"handler","type","brain","ability","caster","slot","inverse"};
        const uint32_t bit=1u<<(step+(move?0u:attack?8u:16u));
        if (!(seen&bit)) {
            seen|=bit;
            log_line("INSPECT","bar=%s binding=%s",move?"move":attack?"attack":"spell",checks[step]);
        }
        return "unverified_binding";
    };
    if (n!=std::strlen(name) || !read(button,kBtn_ClickHandler,handler)) return rejected(0);
    if (!handler) {
        // LAB-016: CombatMenu still updates disabled empty spell slots.
        // Ignore only that exact inert shape, never an interactive button.
        int state=0;
        const void* press=nullptr;
        if (!move && !attack && read(button,kBtn_State,state) && state==kBtnState_Disabled &&
            read(button,0x130,press) && !press) return nullptr;
        return rejected(0);
    }
    if (std::strcmp(rtti_class_name(handler,raw,sizeof raw),expected)) return rejected(1);
    if (!read(handler,8,owner) || owner!=brain) return rejected(2);
    if (!read(handler,16,item.ability) || !item.ability) return rejected(3);
    if (!read(item.ability,kAbility_Character,caster) || caster!=actor) return rejected(4);
    auto slot=ability_slot_of(actor,item.ability);
    if (move?slot.kind!=SLOT_MOVE:attack?slot.kind!=SLOT_ATTACK:
        (slot.kind!=SLOT_SPELL && slot.kind!=SLOT_BONUS)) return rejected(5);
    if (ability_from_slot(actor,slot)!=item.ability) return rejected(6);
    item.slot=slot;
    item.blocked=components::click_blocker(button,item.press);
    uint32_t mode=0;
    if (!item.blocked && (!read(item.ability,kAbility_TargetMode,mode) || mode>2))
        item.blocked="unsupported_target_mode";
    return nullptr;
}
} // namespace

BarScope::BarScope(const void* current) noexcept:menu(nullptr),previous(active) {
    const auto& c=config();
    if (c.test_copy && c.live_inspect && c.net_native_box) menu=current;
    active=this;
}
BarScope::~BarScope() {
    if (menu) battle_bar_finished();
    active=previous;
}
void BarScope::updated(const void* button) noexcept {
    if (active && active->menu && button && active->count<=max_bar_buttons) {
        if (active->count<max_bar_buttons) active->seen[active->count]=button;
        ++active->count;
    }
}

bool BarScope::current(const void* button) noexcept {
    return active && active->menu && active->count && active->count<=max_bar_buttons &&
           active->seen[active->count-1]==button;
}

const char* inspect_skill_bar(SkillBar& out,const void* button) noexcept {
    if (!active || !active->menu || !active->count) return "unobserved";
    const void* menu=active->menu;
    const void* owner=nullptr;
    uintptr_t begin=0,end=0;
    if (active->count>max_bar_buttons) return "invalid_bar";
    if (auto failure=bar_members(menu,out.subject,out.generation,begin,end)) return failure;
    if (!read(out.subject,kChar_Brain,out.brain) || !out.brain ||
        !read(out.brain,kBrain_Character,owner) || owner!=out.subject) return "stale_subject";
    for (auto cursor=begin;cursor<end;cursor+=sizeof(void*)) {
        const void* current=nullptr;
        if (!mem_read(reinterpret_cast<const void*>(cursor),&current,sizeof current) || !current)
            return "invalid_bar";
        unsigned updates=0;
        for (unsigned i=0;i<active->count;++i) updates+=active->seen[i]==current;
        // At dispatch, also reject a duplicate bound to another active
        // button later in this menu's traversal. Never click that button.
        if (!updates && !button) continue;
        SkillBar::Item item{};
        if (auto failure=skill_binding(current,out.subject,out.brain,item)) return failure;
        if (!item.ability) continue;
        item.candidate=current==button;
        if (updates>1 || (item.candidate && !updates)) return "ambiguous_button";
        for (unsigned i=0;i<out.count;++i) if (out.items[i].ability==item.ability)
            return "ambiguous_button";
        out.items[out.count++]=item;
    }
    return out.count?nullptr:"unobserved";
}

EndButton inspect_end_button(const void* button) noexcept {
    EndButton out;
    const void* active_menu=active?active->menu:nullptr;
    if (!active_menu || !button || name_of(button)!=Name::End) return out;
    out.found=true;
    out.blocked=availability(active_menu,button,out);
    return out;
}
} // namespace mgmp::inspect
