// Diagnostic-only preparation commands. Follow the native button binding on
// the game thread and require a second, independently observed result.
#include "mgmp_control_prep.h"
#include "mgmp_inspect.h"
#include "mgmp_inspect_prep.h"
#include "mgmp_mem.h"
#include <algorithm>

namespace mgmp::control {
PrepParty capture_party(uint64_t a,uint64_t b,uint64_t run,uint64_t roster) noexcept {
    try {
        PrepParty out{{a,b},{},run,roster};
        if (!out.valid() || a>INT64_MAX || b>INT64_MAX) return {};
        expedition::Home home;
        if (!run) {
            auto* image=inspect_solo_home();
            if (!image || expedition::read_home(*image,home,true)) return {};
        }
        for (size_t i=0;i<2;++i) {
            const expedition::Details* found=nullptr;
            if (run) {
                const auto& local=expedition::box().local();
                if (local.cats[i].key!=out.ids[i]) return {};
                found=&local.info[i];
            } else {
                for (const auto& c:home.cats) if (c.cat.key==out.ids[i]) {
                    if (found) return {};
                    found=&c.info;
                }
            }
            if (!found || !found->identity) return {};
            out.original[i]=lab::job_id(found->job);
            if (!out.original[i] && found->job!="Colorless") return {};
        }
        return out;
    } catch (...) {return {};}
}

namespace {
using namespace inspect::prep;
int member(const PrepParty& p,int64_t key) {
    if (key<=0) return -1;
    for (int i=0;i<2;++i) if (p.ids[i]==uint64_t(key)) return i;
    return -1;
}

const char* snapshot(const PrepParty& p,View& v,PrepPlan& state) {
    int classes=0,storage=0;
    for (const auto& s:inspect::scenes()) if (s.controllable) {
        classes+=s.name=="ClassChooser";
        storage+=s.name=="StorageItems";
    }
    if (classes+storage!=1 || !p.valid()) return "prep_unavailable";
    if (const auto* error=sample(classes!=0,v)) return error;
    if (v.count!=2 || v.roster.size()!=2 || member(p,v.roster[0])<0 ||
        member(p,v.roster[1])<0 || v.roster[0]==v.roster[1]) return "prep_party_changed";
    if (v.cat!=v.selected || v.cat!=v.roster[(v.index%2+2)%2]) return "prep_focus_pending";
    state={v.classes,v.index,uint64_t(v.cat),p.original};
    if (v.classes) {
        bool assigned[2]{};
        for (const auto& e:v.entries) if (e.cat!=-1) {
            int i=member(p,e.cat);
            auto job=lab::job_id(e.job);
            if (i<0 || !job || assigned[i] || (p.original[i] && p.original[i]!=job))
                return "prep_assignment_invalid";
            state.jobs[i]=job;
            assigned[i]=true;
        }
    }
    return nullptr;
}
} // namespace

const char* plan_prep(const PrepParty& p,Op op,const Arguments& args,PrepPlan& state,PrepTarget& target) {
    target={};
    if (!prep_op(op) || !allowed(op,args)) return "invalid_request";
    View v;
    if (auto error=snapshot(p,v,state)) return error;
    std::string_view binding;
    int entry=-1;
    if (op==Op::PrepFocus) {
        if (member(p,int64_t(args.cat))<0) return "not_local_cat";
        if (state.focus==args.cat) return "already_focused";
        if (v.index==INT32_MAX) return "prep_index_limit";
        binding="selector_2"; // next, +1 modulo the two verified residents
    } else if (op==Op::Launch) {
        if (v.classes) return "wrong_prep_page";
        binding="storage_1";
    } else if (!v.classes) return "wrong_prep_page";
    else if (op==Op::ClassConfirm) {
        if (!state.jobs[0] || !state.jobs[1]) return "unassigned_class";
        binding="chooser_1";
    } else {
        int i=member(p,int64_t(args.cat));
        if (i<0) return "not_local_cat";
        if (state.focus!=args.cat) return "wrong_focus";
        if (state.jobs[i]) return "class_already_set";
        binding="class_tag";
        for (size_t j=0;j<v.entries.size();++j) {
            const auto& e=v.entries[j];
            if (e.cat!=-1 || e.job!=lab::jobs[args.act]) continue;
            if (entry>=0) return "ambiguous_class";
            entry=int(j);
        }
        if (entry<0) return "class_unavailable";
    }
    const Button* matched=nullptr;
    for (const auto& b:v.buttons) if (b.kind==binding && b.entry==entry) {
        if (matched) return "ambiguous_prep_button";
        matched=&b;
    }
    if (!matched || !matched->button || matched->blocked || matched->on_press ||
        std::string_view(matched->trigger)!=(entry>=0?"press":"release"))
        return "prep_button_unavailable";
    if (entry>=0) {
        // ClassTagBox::init stores this button in the reverse link too.
        const void* back=nullptr;
        const auto* box=static_cast<const uint8_t*>(v.entries[entry].box);
        if (!box || !mem_read(box+0x48,&back,sizeof back) || back!=matched->button)
            return "prep_binding_changed";
    }
    target={matched->button,entry>=0};
    return nullptr;
}

bool observed_prep(const PrepParty& p,Op op,const Arguments& args,const PrepPlan& before) {
    View v;
    PrepPlan now;
    if (snapshot(p,v,now)) return false;
    if (op==Op::ClassConfirm) return before.classes && !now.classes;
    if (now.classes!=before.classes || now.focus!=args.cat) return false;
    if (op==Op::PrepFocus)
        return int64_t(now.index)==int64_t(before.index)+1 && now.jobs==before.jobs;
    int i=member(p,int64_t(args.cat));
    if (op!=Op::ClassSelect || i<0 || now.index!=before.index) return false;
    auto expected=before.jobs;
    expected[i]=args.act;
    return now.jobs==expected;
}
} // namespace mgmp::control
