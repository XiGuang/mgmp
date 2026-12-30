#pragma once
// The game-thread session owns proposals and agreement. The paper owns
// only the difficulty being browsed and the local cancel confirmation.
#include "mgmp_expedition.h"
#include "mgmp_menu_inspect.h"
#include "mgmp_menu_skin.h"
#include "mgmp_route_label.h"
#include "imgui.h"

namespace mgmp::menu::departure {
using expedition::RoutePhase;
using expedition::RouteView;
using skin::Style;

inline std::string chapter(uint8_t act) {
    if (act<1 || act>3) return tr("Unknown","未知");
    constexpr const char* files[]={"alley.gon","desert.gon","lab.gon"};
    auto name=route_label(files[act-1]);
    if (name!=files[act-1]) return name;
    const char* defaults[]={tr("The Alley","小巷"),tr("The Desert","沙漠"),tr("The Lab","实验室")};
    return defaults[act-1];
}
inline const char* difficulty(uint8_t level) {
    const char* names[]={tr("Normal","普通"),tr("Hard","困难"),tr("Crazy","疯狂"),tr("Impossible","离谱")};
    return level<4?names[level]:tr("Unknown","未知");
}
inline std::string choice(uint8_t act,uint8_t level) {
    return chapter(act)+" · "+difficulty(level);
}
inline std::string reminder(const RouteView& v) {
    return tr("Agreed · ","已约定 · ")+choice(v.act,v.difficulty)+
        tr(" · Match this if the game asks you to choose."," · 若出现选章页，请按约定选择。");
}

class Ballot {
    uint64_t run_=0, round_=0;
    uint8_t level_=0;
    bool cancelling_=false;
    double confirm_after_=0;

    static bool button(const std::string& label,Style style,float width,bool enabled=true) {
        ImGui::BeginDisabled(!enabled);
        const bool pressed=skin::button(label.c_str(),style,width,37);
        ImGui::EndDisabled();
        return enabled && pressed;
    }
    static float cell(int n) {
        return (ImGui::GetContentRegionAvail().x-(n-1)*ImGui::GetStyle().ItemSpacing.x)/(n*skin::scale());
    }
    static bool allowed(const RouteView& v,uint8_t act,uint8_t level) {
        return act>=1 && act<=3 && (v.local_mask&v.peer_mask&(1<<(act-1))) && level<4 &&
               (!level || (v.local_mask!=1 && v.peer_mask!=1));
    }
    void toggle_cancel() {
        cancelling_=!cancelling_;
        confirm_after_=ImGui::GetTime()+ImGui::GetIO().MouseDoubleClickTime;
    }
    void cancel_page() {
        skin::begin("##cancel-route",tr("Cancel departure?","取消本次出发？"),616,306,false);
        if (skin::close_button()) toggle_cancel();
        ImGui::TextWrapped("%s",tr("This stops the departure for both players. Return to the main menu and reconnect from your original saves.",
            "双方都会中止本次出发。取消后，请各自回主菜单，从原存档重新组队。"));
        ImGui::Spacing();
        if (button(tr("Keep choosing","继续选路"),Style::Primary,0,cancelling_)) toggle_cancel();
        if (button(tr("Cancel for both players","确认取消双方出发"),Style::Danger,0,
                   cancelling_ && ImGui::GetTime()>=confirm_after_)) {
            expedition::cancel_route();
            confirm_after_=ImGui::GetTime()+ImGui::GetIO().MouseDoubleClickTime;
        }
        skin::end();
    }
    void controls(const RouteView& v) {
        const bool direct=v.local_mask==1 && v.peer_mask==1;
        const bool editing=!direct && (v.phase==RoutePhase::Editing || v.phase==RoutePhase::Proposed);
        const bool offered=v.phase==RoutePhase::Proposed;
        const bool agreed=v.phase==RoutePhase::Accepted || v.phase==RoutePhase::Locking;
        const bool limited=v.local_mask==1 || v.peer_mask==1;
        if (agreed) level_=v.difficulty;
        if (limited) level_=0;
        auto host=std::string(tr("Host","房主"))+(v.guest?"":tr(" (you)","（我）"));
        auto guest=std::string(tr("Guest","加入方"))+(v.guest?tr(" (you)","（我）"):"");
        host+="    ";
        guest+="    ";
        host+=offered || agreed?tr("Proposed  ","已提议  ")+choice(v.act,v.difficulty):tr("No proposal yet","尚未提议");
        if (agreed) guest+=tr("Agreed","已同意");
        else if (v.suggestion) guest+=tr("Suggests ","建议 ")+choice(v.suggestion,v.suggested_difficulty);
        else guest+=tr("Not confirmed","待确认");
        if (ImGui::BeginTable("##sides",2,ImGuiTableFlags_SizingStretchSame)) {
            ImGui::TableNextColumn();
            ImGui::TextWrapped("%s",host.c_str());
            ImGui::TableNextColumn();
            ImGui::TextWrapped("%s",guest.c_str());
            ImGui::EndTable();
        }
        ImGui::Separator();
        const char* instruction=
            v.phase==RoutePhase::Waiting?tr("Checking which chapters both players can select…","正在核对双方可选章节…"):
            direct?tr("Both saves start in the Alley on Normal. No choice needed.","双方均从小巷 · 普通出发，正在自动确认…"):
            v.phase==RoutePhase::Locking?tr("Both agreed. Locking the route…","双方已同意，正在锁定路线…"):
            v.phase==RoutePhase::Accepted?tr("Waiting for the host to lock the route…","已同意，等待房主锁定路线…"):
            limited?tr("Only the Alley on Normal is shared. Match it on the chapter screen if it appears.",
                       "双方只能约定小巷 · 普通。若出现原版选章页，请照此选择。"):
            v.guest?tr("Choose a difficulty and route. Match the agreed settings later if the game asks.",
                       "先选难度，再点路线。同意后各自整备，若出现原版选章页，请按约定选择。"):
                    tr("Pick a difficulty, then propose a route. Match it later if the game asks.",
                       "先选难度，再点路线发出提议。若出现原版选章页，仍需按约定选择路线与难度。");
        ImGui::TextWrapped("%s",instruction);
        const float difficulty_width=cell(4);
        for (uint8_t i=0;i<4;++i) {
            if (i) ImGui::SameLine();
            if (button(difficulty(i),i==level_?Style::Primary:Style::Normal,difficulty_width,
                       editing && (!limited || !i))) level_=i;
        }
        const float width=cell(3);
        for (uint8_t act=1;act<=3;++act) {
            if (act>1) ImGui::SameLine();
            const bool matching=(offered || agreed) && act==v.act && level_==v.difficulty;
            const auto bit=1<<(act-1);
            const char* action=
                v.phase==RoutePhase::Waiting?tr("Checking","核对中"):
                !(v.local_mask&bit)?tr("Locked for you","我方未解锁"):
                !(v.peer_mask&bit)?tr("Partner locked","队友未解锁"):
                direct?tr("Confirming","确认中"):
                agreed?(matching?tr("Agreed","已同意"):tr("Not selected","未选择")):
                matching?(v.guest?tr("Accept","同意房主方案"):tr("Proposed","已提议")):
                v.guest?tr("Suggest","建议"):tr("Propose","提议");
            const auto label=std::string(action)+" · "+chapter(act);
            ImGui::PushID(int(act));
            if (button(label,matching?Style::Primary:Style::Normal,width,
                       editing && allowed(v,act,level_) && !(matching && !v.guest)))
                expedition::request_route(act,level_);
            ImGui::PopID();
        }
        const bool accept=v.guest && offered && level_!=v.difficulty && allowed(v,v.act,v.difficulty);
        const bool adopt=!v.guest && editing && allowed(v,v.suggestion,v.suggested_difficulty) &&
            (!offered || v.suggestion!=v.act || v.suggested_difficulty!=v.difficulty);
        const bool withdraw=!direct && ((offered && !v.guest) || v.phase==RoutePhase::Accepted ||
            (v.guest && editing && v.suggestion));
        const float third=cell(3);
        const float cancel_x=ImGui::GetCursorPosX()+ImGui::GetContentRegionAvail().x-third*skin::scale();
        if (accept) {
            if (button(tr("Accept host proposal","同意房主方案"),Style::Primary,third))
                expedition::request_route(v.act,v.difficulty);
            ImGui::SameLine();
        } else if (adopt) {
            const auto key=choice(v.suggestion,v.suggested_difficulty);
            ImGui::PushID(key.c_str());
            if (button(tr("Propose suggestion","采用队友建议"),Style::Primary,third))
                expedition::request_route(v.suggestion,v.suggested_difficulty);
            ImGui::PopID();
            ImGui::SameLine();
        }
        if (withdraw) {
            const char* label=!v.guest?tr("Withdraw proposal","撤回提议"):
                v.phase==RoutePhase::Accepted?tr("Withdraw acceptance","撤回同意"):tr("Reset both choices","撤回建议并重选");
            if (button(label,Style::Normal,third))
                expedition::withdraw_route();
            ImGui::SameLine();
        }
        ImGui::SetCursorPosX(cancel_x);
        if (button(tr("Cancel departure…","取消本次出发…"),Style::Quiet,third)) toggle_cancel();
    }
public:
    void draw(const RouteView& v,bool escape) {
        if (run_!=v.run) {*this={};run_=v.run;}
        if (round_!=v.round) {
            round_=v.round;
            level_=v.difficulty;
        }
        if (escape && (cancelling_ || !dismiss_roster_hint())) toggle_cancel();
        if (cancelling_) {cancel_page();return;}
        skin::begin("##route-ballot",tr("Starting route","共同选路"),980,680,false);
        if (skin::close_button()) toggle_cancel();
        // A release over a replacement proposal must not accept it.
        const auto key=std::to_string(v.run)+"/"+std::to_string(v.round)+"/"+std::to_string(int(v.phase));
        ImGui::PushID(key.c_str());
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,{9*skin::scale(),4*skin::scale()});
        controls(v);
        ImGui::PopStyleVar();
        ImGui::PopID();
        // Keep the vote and the exit visible while inspecting longer cards.
        if (ImGui::BeginChild("##route-roster",{0,0})) draw_roster();
        ImGui::EndChild();
        skin::end();
    }
};

} // namespace mgmp::menu::departure
