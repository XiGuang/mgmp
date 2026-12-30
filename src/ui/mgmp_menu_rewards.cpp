// Native two-player returns. Only presentation and local navigation live here.
// Decisions still go through expedition::pump and its durable receipt checks.
#include "mgmp_menu.h"
#include "mgmp_menu_skin.h"
#include "mgmp_item_text.h"
#include "mgmp_route_label.h"
#include "mgmp_config.h"
#include "mgmp_continuity.h"
#include "mgmp_expedition.h"
#include "mgmp_net.h"
#include "mgmp_session.h"
#include "imgui.h"
#include <algorithm>

namespace mgmp::menu {
namespace {
using namespace expedition;
using skin::Style;

enum class Sheet { Verifying, Overview, Draft, Split, Write, Saved, Disconnect };

struct Book {
    uint64_t run = 0, head = 0;
    int frame = -1;
    int seat = 0;
    uint32_t selected = kMaxLoot;
    bool opened = false, confirm = false, leave = false, going_home = false;
    Sheet sheet = Sheet::Verifying;
    double arm_at = 0;

    // A second release from a double-click must not choose an item, authorize
    // a write, or leave the room when a different button moves under it.
    void arm_later() { arm_at = ImGui::GetTime() + ImGui::GetIO().MouseDoubleClickTime; }
    Sheet current(const Trip& t) const {
        if (leave) return Sheet::Disconnect;
        if (t.stage() == Stage::Applied) return Sheet::Saved;
        if (t.stage() != Stage::Review) return Sheet::Verifying;
        if (!opened) return Sheet::Overview;
        if (t.drafting()) return Sheet::Draft;
        return confirm && ready_to_write() ? Sheet::Write : Sheet::Split;
    }
    void update(const Trip& t, bool escape) {
        // Reconnecting to the same journal reuses the trip id. Never carry
        // a previous confirmation page or highlighted choice across sessions.
        if (run != t.id() || frame + 1 != ImGui::GetFrameCount()) {
            *this = {};
            run = t.id();
            seat = t.guest()?2:0;
            opened = t.picked() || t.approved() || t.remote_approved();
        }
        frame = ImGui::GetFrameCount();
        // The head advances on every accepted pick, including the peer's.
        if (head != t.review_hash()) {
            head = t.review_hash();
            selected = kMaxLoot;
            confirm = false;
        }
        if (!ready_to_write()) confirm = false;
        if (escape) {
            if (leave) leave = false;
            else if (confirm) confirm = false;
            else if (selected != kMaxLoot) selected = kMaxLoot;
            else if (t.stage() == Stage::Review) opened = false;
        }
        if (sheet != current(t)) {
            sheet = current(t);
            arm_later();
        }
    }
    bool commit(const char* label, bool enabled, Style style = Style::Primary) {
        const bool blocked = !enabled || leave != (sheet == Sheet::Disconnect) ||
                             session_request_pending() || ImGui::GetTime() < arm_at;
        ImGui::BeginDisabled(blocked);
        const bool click = skin::button(label,style);
        ImGui::EndDisabled();
        if (blocked || !click) return false;
        arm_later();
        return true;
    }
};

const char* title(Sheet sheet) {
    switch (sheet) {
    case Sheet::Overview: return tr("Return together  ·  Rewards","合作返程 · 冒险收获");
    case Sheet::Draft: return tr("Take turns picking","轮流选战利品");
    case Sheet::Split: return tr("Review the split","核对分配");
    case Sheet::Write: return tr("Save my rewards","保存到本机");
    case Sheet::Saved: return tr("Saved locally","本机已保存");
    case Sheet::Disconnect: return tr("Leave co-op?","断开联机？");
    default: return tr("Return together","合作返程");
    }
}

const char* owner(const Trip& t, int side) {
    if (side == 0) return t.guest() ? tr("Host","房主") : tr("Host (you)","房主（我）");
    return t.guest() ? tr("You","我") : tr("Guest","队友");
}

void warning(const char* message) {
    ImGui::PushStyleColor(ImGuiCol_Text,IM_COL32(144,43,26,255));
    ImGui::TextWrapped("%s",message);
    ImGui::PopStyleColor();
}

void share(const Result& r) {
    ImGui::Text(tr("Your share     +%u gold     +%u food","我的收获     金币 +%u     食物 +%u"),r.gold,r.food);
}

void overflow(const Result& r) {
    if (r.overflow.empty()) return;
    warning(tr("Storage full. Retrieve these items from the trash before ending the day.",
               "仓库已满。以下物品会进入垃圾箱，记得在结束当天前取出。"));
    for (const auto& item : r.overflow) ImGui::TextWrapped("  %s",loot_label(item).c_str());
}

// A skill may move to another slot without changing. Keep paired ranks
// attached to their identifiers and only compare within the same group.
template<size_t N>
bool skill_changes(const char* heading,const char* category,
                   const std::array<std::string,N>& before,const std::array<std::string,N>& after,
                   const int32_t* old_rank=nullptr,const int32_t* new_rank=nullptr) {
    auto group=[](const auto& names,const int32_t* ranks) {
        std::vector<std::pair<std::string,int>> entries;
        for (size_t i=0;i<names.size();++i)
            if (!names[i].empty()) entries.emplace_back(names[i],ranks?ranks[i]:0);
        std::sort(entries.begin(),entries.end());
        return entries;
    };
    const auto a=group(before,old_rank),b=group(after,new_rank);
    if (a==b) return false;
    auto label=[&](const auto& entries) {
        std::string text;
        for (const auto& [name,rank]:entries) {
            if (!text.empty()) text+=" / ";
            const auto skill=catalog().skill(category,name,rank,chinese());
            text+=skill.name;
            if (skill.rank>1) text+=" +"+std::to_string(skill.rank-1);
        }
        return text.empty()?std::string(tr("None","无")):text;
    };
    ImGui::TextWrapped("%s    %s  ->  %s",heading,label(a).c_str(),label(b).c_str());
    return true;
}

void growth(const Trip& t,int seat) {
    const auto& start=t.party().departed[seat];
    const auto& end=t.result().arrived[seat];
    const auto& a=start.info;
    const auto& b=end.info;
    if (!a.identity || a.identity!=t.party().identities[seat] || (b.identity && a.identity!=b.identity)) {
        ImGui::TextWrapped("%s",tr("Departure details unavailable.","暂无可核对的出发记录。"));
        return;
    }
    if (!b.identity) {
        ImGui::TextWrapped("%s    %s",a.name.c_str(),tr("No verified return. Original cat retained.",
            "未确认归队，保留原猫。"));
        return;
    }
    auto job=[](const Details& d) { return catalog().term("CATCLASS",d.job,chinese()); };
    ImGui::TextWrapped("%s    %s Lv.%u  ->  %s Lv.%u  %s",b.name.c_str(),job(a).c_str(),a.level,
        job(b).c_str(),b.level,b.retired()?tr("Retired","已退役"):"");
    if (!start.detailed || !end.detailed) {
        ImGui::TextWrapped("%s",tr("Stat and skill comparison unavailable.","暂无可对比的属性和技能记录。"));
        return;
    }
    const auto& p=start.profile;
    const auto& q=end.profile;
    bool changed=false;
    const char* en[]={"STR","DEX","CON","INT","SPD","CHA","LCK"};
    const char* zh[]={"力量","敏捷","体质","智力","速度","魅力","幸运"};
    for (size_t i=0;i<p.base.size();++i) {
        std::string diff;
        auto part=[&](const char* title,int delta) {
            if (delta) diff+=std::string("    ")+title+(delta>0?" +":" ")+std::to_string(delta);
        };
        part(tr("Base","基础"),q.base[i]-p.base[i]);
        part(tr("Growth","成长"),q.growth[i]-p.growth[i]);
        part(tr("Injury modifier","伤病修正"),q.injury[i]-p.injury[i]);
        if (diff.empty()) continue;
        changed=true;
        auto total=[i](const CatProfile& v) { return v.base[i]+v.growth[i]+v.injury[i]; };
        ImGui::TextWrapped("%s    %d  ->  %d%s",tr(en[i],zh[i]),total(p),total(q),diff.c_str());
    }
    if (changed) ImGui::TextWrapped("%s",tr("Stats exclude class and gear bonuses.","属性未计入职业与装备加成。"));
    changed|=skill_changes(tr("Basic","基础技能"),"ABILITY",p.basic,q.basic);
    changed|=skill_changes(tr("Active","主动"),"ABILITY",p.active,q.active);
    changed|=skill_changes(tr("Inherited","继承"),"ABILITY",p.inherited,q.inherited);
    changed|=skill_changes(tr("Passive","被动"),"PASSIVE",p.passive,q.passive,p.passive_rank.data(),q.passive_rank.data());
    changed|=skill_changes(tr("Mutation","变异被动"),"MUTATION",p.mutation,q.mutation,p.mutation_rank.data(),q.mutation_rank.data());
    if (!changed) ImGui::TextWrapped("%s",tr("No stat or skill changes.","属性和技能无变化。"));
}

void cat_cards(Book& book,const Trip& t) {
    ImGui::SeparatorText(tr("Select a cat to compare departure and return","点击猫咪对比出发与返程"));
    if (ImGui::BeginTable("##returns",2,ImGuiTableFlags_SizingStretchSame|ImGuiTableFlags_BordersInnerV)) {
        for (int col=0;col<2;++col) {
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(col?tr("Partner's cats","队友的猫"):tr("My cats","我的猫"));
            for (int i=0;i<2;++i) {
                const int seat=2*(col!=int(t.guest()))+i;
                const auto& a=t.party().departed[seat].info;
                const auto& b=t.result().arrived[seat].info;
                const auto& name=a.identity?a.name:t.party().cats[seat].name;
                const bool selected=book.seat==seat;
                const bool verified=a.identity && a.identity==t.party().identities[seat] && b.identity==a.identity;
                const auto level=verified?"Lv."+std::to_string(a.level)+" -> "+std::to_string(b.level):
                    std::string(a.identity && !b.identity?tr("Not returned","未归队"):tr("Unavailable","暂无数据"));
                const float s=skin::scale(),h=ImGui::GetFontSize()+8*s;
                const auto p=ImGui::GetCursorScreenPos();
                const float w=ImGui::GetContentRegionAvail().x;
                ImGui::PushID(seat);
                if (ImGui::Selectable("##cat",selected,ImGuiSelectableFlags_None,{0,h})) book.seat=seat;
                ImGui::PopID();
                // Names can include ## or exceed the available width. Keep the
                // button ID independent and reserve the trailing level label.
                auto* dl=ImGui::GetWindowDrawList();
                const float start=p.x+w-ImGui::CalcTextSize(level.c_str()).x-6*s;
                const auto ink=ImGui::GetColorU32(ImGuiCol_Text);
                dl->PushClipRect(p,{(std::max)(p.x,start-5*s),p.y+h},true);
                dl->AddText({p.x+6*s,p.y+4*s},ink,name.c_str());
                dl->PopClipRect();
                dl->AddText({start,p.y+4*s},ink,level.c_str());
            }
        }
        ImGui::EndTable();
    }
    growth(t,book.seat);
}

void item_tip(const Item& item) {
    if (!ImGui::BeginItemTooltip()) return;
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX()+320*skin::scale());
    ImGui::TextUnformatted(loot_label(item).c_str());
    const auto text=item_description(item.name);
    if (!text.empty()) ImGui::TextUnformatted(text.c_str());
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
}

void division(const Trip& t) {
    const auto& r=t.result();
    if (ImGui::BeginTable("##division",2,ImGuiTableFlags_SizingStretchSame|ImGuiTableFlags_BordersInnerV)) {
        for (int col=0;col<2;++col) {
            const int side=col!=int(t.guest());
            ImGui::TableNextColumn();
            ImGui::SeparatorText(owner(t,side));
            ImGui::TextUnformatted(tr("Gear by wearer","随猫带回的装备"));
            int count=0;
            for (const auto& a:r.worn) if (a.cat/2==side) {
                ImGui::TextWrapped("%s    %s",t.party().cats[a.cat].name.c_str(),loot_label(a.item).c_str());
                item_tip(a.item);
                ++count;
            }
            if (!count) ImGui::TextUnformatted(tr("None","无"));
            ImGui::TextUnformatted(tr("Draft results","轮选所得"));
            count=0;
            for (size_t i=0;i<r.choices.size();++i) if (r.choices[i].owner==side) {
                ImGui::TextWrapped("#%zu    %s",i+1,loot_label(r.choices[i].item).c_str());
                item_tip(r.choices[i].item);
                ++count;
            }
            if (!count) ImGui::TextUnformatted(tr("None","无"));
        }
        ImGui::EndTable();
    }
}

void carried(const Result& r,bool split) {
    if (r.debits.empty()) return;
    auto rows=[&](bool changes_only) {
        bool first=true;
        for (const auto& d:r.debits) {
            if (changes_only && d.before.bytes==d.after.bytes) continue;
            const auto old=loot_label(d.before);
            const auto next=d.after.empty()?tr("Not brought back","未带回"):loot_label(d.after);
            if (changes_only && old==next) continue;
            if (changes_only && first) ImGui::SeparatorText(tr("Changes to my carried items","我的出发物品变化"));
            first=false;
            ImGui::TextWrapped("%s  ->  %s",old.c_str(),next.c_str());
            item_tip(d.before);
        }
    };
    if (split) rows(true);
    if (ImGui::TreeNode("carried",tr("All my carried items (%zu)","全部出发物品（%zu 件）"),r.debits.size())) {
        rows(false);
        ImGui::TreePop();
    }
}

void summary(Book& book,const Trip& t, bool split) {
    const auto& r = t.result();
    share(r);
    if (split) overflow(r);
    else ImGui::TextWrapped("%s",t.party().payout == Payout::SplitFood
        ? tr("This return keeps its original food split.","本次返程沿用原先的食物平分方案。")
        : tr("Each player gets all gold gained and 80% of food gained, rounded to the nearest unit.",
             "每人获得全部净新增金币和 80% 的净新增食物，食物四舍五入到整份。"));
    if (split) division(t);
    else cat_cards(book,t);
    if (!split && !r.worn.empty()) {
        ImGui::SeparatorText(tr("Gear by wearer","随猫带回的装备"));
        for (const auto& a : r.worn) {
            ImGui::TextWrapped("%s    %s    %s",owner(t,a.cat/2),
                t.party().cats[a.cat].name.c_str(),loot_label(a.item).c_str());
            item_tip(a.item);
        }
    }
    if (!split) {
        ImGui::TextWrapped(tr("Items to divide    %zu","可轮选物品    %zu 件"),r.choices.size()-t.picked());
    }
    if (split && !r.stored.empty()) {
        ImGui::SeparatorText(tr("Going to my storage","放入我的仓库"));
        for (const auto& item : r.stored) ImGui::TextWrapped("%s",loot_label(item).c_str());
    }
    carried(r,split);
    const auto& progress = r.permanent;
    if (!progress.milestones.empty() && ImGui::TreeNode(tr("Joint milestones","共同冒险节点"))) {
        for (const auto& item : progress.milestones)
            ImGui::TextWrapped("%s    %s",item.compare(0,6,"clear ")==0?tr("Cleared","通关"):tr("Visited","到达"),
                               route_label(item.size()>=6?item.substr(6):item).c_str());
        ImGui::TreePop();
    }
    if (!progress.entries.empty() && ImGui::TreeNode(tr("My permanent progress","我的永久进度"))) {
        for (const auto& item : progress.entries) ImGui::TextWrapped("%s",item.c_str());
        ImGui::TreePop();
    }
    if (progress.partial)
        ImGui::TextWrapped("%s",tr("Some goals could not be verified. Personal quests and dialogue stay local.",
                                  "部分目标无法核对。个人任务和对话保留本地进度。"));
}

// Keep the packet's original index even after an item is assigned. Names,
// instances and use counts can all repeat across the two players' bags.
void draft_tile(Book& book,const Trip& t,int index,float width,float height) {
    const auto& c=t.result().choices[index];
    const auto title=loot_label(c.item);
    const float s=skin::scale(),font=ImGui::GetFontSize();
    const auto lo=ImGui::GetCursorScreenPos();
    const ImVec2 hi{lo.x+width,lo.y+height};
    ImGui::PushID(index);
    if (ImGui::InvisibleButton("##loot",{width,height})) {
        book.selected=uint32_t(index);
        book.arm_later();
    }
    const bool selected=book.selected==uint32_t(index);
    const bool hovered=ImGui::IsItemHovered();
    ImGui::PopID();
    if (!ImGui::IsItemVisible()) return;
    auto* dl=ImGui::GetWindowDrawList();
    const auto edge=selected?IM_COL32(150,53,35,255):IM_COL32(148,106,69,155);
    const auto ink=IM_COL32(62,44,36,255);
    const auto muted=IM_COL32(117,85,61,255);
    const auto teal=IM_COL32(34,102,89,255);
    const bool taken=c.owner>=0;
    const auto fill=hovered?IM_COL32(243,209,148,255):taken?IM_COL32(219,200,163,255):
                    IM_COL32(255,242,209,255);
    dl->AddRectFilled(lo,hi,fill,5*s);
    dl->AddRect(lo,hi,edge,5*s,(selected?2.5f:1.f)*s);
    dl->PushClipRect({lo.x+4*s,lo.y+2*s},{hi.x-4*s,hi.y-2*s},true);
    skin::item_stamp(lo.x+23*s,lo.y+height*.5f,33*s,catalog().item_slot(c.item.name));
    const float x=lo.x+44*s;
    const auto note="#"+std::to_string(index+1)+"   "+(taken?owner(t,c.owner):tr("Available","可选"));
    dl->AddText({x,lo.y+height*.5f-font-3*s},taken?muted:teal,note.c_str());
    dl->AddText({x,lo.y+height*.5f+3*s},taken?muted:ink,title.c_str());
    dl->PopClipRect();
}

void draft(Book& b, const Trip& t, bool linked) {
    const auto& choices = t.result().choices;
    const bool waiting = awaiting_delivery();
    ImGui::Text(tr("Pick %zu of %zu    %s","第 %zu 件，共 %zu 件    %s"),t.picked()+1,choices.size(),
        waiting?tr("Waiting for a receipt","等待队友收到上次选择"):
        t.my_turn()?tr("Your turn","轮到你选"):tr("Partner's turn","轮到队友选"));
    ImGui::TextWrapped("%s",tr("The guest picks first. Inspect an item, then pick it. Picks are final.",
                               "加入方先选，双方轮流拿一件。点物品查看详情，选定后不能撤回。"));
    const float height = (std::max)(160.f*skin::scale(),ImGui::GetContentRegionAvail().y-64.f*skin::scale());
    const float width = ImGui::GetContentRegionAvail().x;
    const auto previous = b.selected;
    const float s=skin::scale();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,{12*s,12*s});
    if (ImGui::BeginChild("choices",{width*.58f,height},ImGuiChildFlags_Borders)) {
        const auto gap=ImGui::GetStyle().ItemSpacing;
        const auto room=ImGui::GetContentRegionAvail().x;
        const int cols=room>=18*ImGui::GetFontSize()?2:1;
        const float cell=(room-(cols-1)*gap.x)/cols;
        const float h=(std::max)(64.f*skin::scale(),ImGui::GetFontSize()*2.8f);
        ImGuiListClipper rows;
        rows.Begin((int(choices.size())+cols-1)/cols);
        while (rows.Step()) for (int row=rows.DisplayStart;row<rows.DisplayEnd;++row) {
            for (int col=0;col<cols && row*cols+col<int(choices.size());++col) {
                if (col) ImGui::SameLine();
                draft_tile(b,t,row*cols+col,cell,h);
            }
        }
    }
    ImGui::EndChild();
    ImGui::SameLine();
    const Choice* choice = b.selected < choices.size() ? &choices[b.selected] : nullptr;
    if (ImGui::BeginChild("inspect",{0,height},ImGuiChildFlags_Borders)) {
        if (previous != b.selected) ImGui::SetScrollY(0);
        if (choice) {
            const auto p=ImGui::GetCursorScreenPos();
            const auto& item=choice->item;
            const auto kind=catalog().item_slot(item.name);
            skin::item_stamp(p.x+24*s,p.y+24*s,44*s,kind);
            ImGui::Dummy({48*s,48*s});
            ImGui::SameLine();
            ImGui::BeginGroup();
            const char* slots[]={tr("Head","头部"),tr("Face","脸部"),tr("Neck","颈部"),
                                 tr("Weapon","武器"),tr("Charm","饰品")};
            ImGui::TextDisabled("#%u   %s",b.selected+1,
                kind>=0 && kind<5?slots[kind]:tr("Item","物品"));
            ImGui::TextWrapped("%s",loot_label(item).c_str());
            ImGui::EndGroup();
            ImGui::Separator();
            if (choice->owner >= 0) ImGui::TextWrapped("%s",owner(t,choice->owner));
            const auto text = item_description(choice->item.name);
            ImGui::TextWrapped("%s",text.empty()?tr("No local description available.","本机没有这件物品的说明。"):text.c_str());
        } else ImGui::TextWrapped("%s",tr("Select an item to see its effects.","点击左边的物品查看效果。"));
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    if (skin::button(tr("Overview","收获一览"),Style::Quiet,185)) b.opened = false;
    ImGui::SameLine();
    if (b.commit(tr("Pick this item","选这件"),linked && t.my_turn() && !waiting && choice && choice->owner == -1))
        request_pick(b.selected);
}

void split(Book& b, const Trip& t, bool linked) {
    if (awaiting_delivery()) {
        skin::center(tr("Waiting for delivery confirmation. Stay connected.","正在等队友收到分配结果，请保持连接。"));
        return;
    } else if (ready_to_write()) {
        skin::center(t.remote_applied()?tr("Your partner already saved.","队友已保存。"):
                    tr("Both players approved. Save separately.","双方已确认分配，请分别保存。"));
    } else if (t.approved()) {
        skin::center(tr("Approved. Waiting for your partner.","你已确认，正在等队友确认。"));
    } else {
        skin::center(t.remote_approved()?tr("Your partner approved.","队友已确认。"):
            tr("Both players must approve before saving.","双方都确认分配后，才能各自保存。"));
    }
    if (skin::button(tr("Overview","收获一览"),Style::Quiet,185)) b.opened = false;
    if (ready_to_write()) {
        ImGui::SameLine();
        if (b.commit(config().test_copy?tr("Save to my test copy...","结算到测试副本…"):
                     tr("Save to my slot...","结算到我的存档…"),linked)) b.confirm = true;
    } else if (!t.approved()) {
        ImGui::SameLine();
        if (b.commit(tr("Approve split","确认分配方案"),linked)) request_approval();
    }
}

void write_page(Book& b, const Trip& t, bool linked) {
    share(t.result());
    ImGui::SeparatorText(tr("Destination","写入目标"));
    if (config().test_copy) {
        ImGui::TextWrapped("%s",tr("Only the private test copy will be updated.","仅更新独立测试副本。"));
        ImGui::TextWrapped("mgmp-lab/<SteamID>/%s",t.path().filename().u8string().c_str());
    } else {
        ImGui::TextWrapped(tr("Slot %d    %s","存档 %d    %s"),t.slot()+1,t.path().filename().u8string().c_str());
    }
    ImGui::TextWrapped("%s",tr("We will back up and verify the original before writing. Stay connected until both saves are confirmed.",
                               "先备份并验证原档，再写入奖励。请等双方都收到写档回执后再离开。"));
    overflow(t.result());
    ImGui::Spacing();
    if (skin::button(tr("Go back","返回核对"),Style::Quiet,185)) b.confirm = false;
    ImGui::SameLine();
    if (b.commit(tr("Back up and apply","备份并写入"),linked && b.confirm && ready_to_write())) {
        b.confirm = false;
        request_apply();
    }
}

void saved(Book& b, const Trip& t, bool linked) {
    share(t.result());
    ImGui::TextWrapped(tr("Backup    %s","备份    %s"),t.backup().filename().u8string().c_str());
    if (!linked) return;
    if (!t.remote_applied() || awaiting_delivery()) {
        ImGui::TextWrapped("%s",t.remote_applied()
            ? tr("Both saved. Waiting for your partner to acknowledge your receipt.","双方已写档，正在等队友确认收到本机回执。")
            : tr("Your save is complete. Wait for your partner before leaving.","本机已保存，请等队友也保存后再离开。"));
        return;
    }
    const bool resumed = continuity::reviewing_from_menu();
    ImGui::TextWrapped("%s",resumed
        ? tr("Both players must finish. Then select your slot again to go home.","双方都点击后结束联机，重新选择自己的存档回家。")
        : tr("Both players must return. You can stay together for the next trip.","双方都点击后回到各自住宅，保留队伍继续下一次冒险。"));
    if (b.going_home && status_is_error()) {
        ImGui::TextWrapped("%s",tr("Your save is complete. Return to the menu and reopen your slot.",
            "保存已完成，请返回主菜单并重新选择自己的存档。"));
        if (skin::button(tr("Disconnect…","断开联机…"),Style::Quiet)) b.leave=true;
    } else if (b.going_home) {
        skin::center(tr("Waiting for both players to finish...","正在等待双方完成返程…"));
    } else if (b.commit(resumed?tr("Finish and unlock this slot","完成结算并解锁存档"):
                        tr("Return to my home","返回自己的住宅"),true)) {
        b.going_home = true;
        back_home();
    }
}
} // namespace

void draw_rewards(bool escape) {
    static Book book;
    const auto& t = expedition::trip();
    book.update(t,escape);
    const bool linked = net_peer_count()==2 && net_link_active(t.guest()?kHostPeer:1);
    // Each sheet owns its scroll offset, including potentially long overflow lists.
    const char* heading = title(book.sheet);
    switch (book.sheet) {
    case Sheet::Verifying: skin::begin(heading,heading,590,235,false); break;
    case Sheet::Disconnect: skin::begin(heading,heading,610,330,false); break;
    case Sheet::Overview: skin::begin(heading,heading,816,610); break;
    case Sheet::Draft: skin::begin(heading,heading,878,
        t.result().choices.size()<=6?484.f:620.f,false); break;
    case Sheet::Saved: skin::begin(heading,heading,640,365); break;
    case Sheet::Write: skin::begin(heading,heading,680,t.result().overflow.empty()?390.f:590.f,false); break;
    default: skin::begin(heading,heading,760,620,false); break;
    }
    if (book.sheet != Sheet::Disconnect && skin::close_button()) {
        book.leave = true;
        book.confirm = false;
    }
    if (expedition::status_is_error()) warning(problem(expedition::status()));
    if (!linked && book.sheet != Sheet::Disconnect)
        warning(tr("Connection lost. Reopen the original slot to verify both saves.",
                   "连接中断，暂时无法核实双方保存状态。请重选原档并与原队友核对。"));
    switch (book.sheet) {
    case Sheet::Verifying:
        ImGui::TextWrapped("%s",tr("Checking both return records. Wait before sorting items or ending the day.",
                                  "正在核对双方返程记录。请先不要整理仓库或结束当天。"));
        break;
    case Sheet::Overview:
    case Sheet::Split: {
        const bool review = book.sheet == Sheet::Split;
        const float footer = (review?102.f:64.f)*skin::scale();
        const float h = (std::max)(160.f*skin::scale(),ImGui::GetContentRegionAvail().y-footer);
        if (ImGui::BeginChild("details",{0,h})) summary(book,t,review);
        ImGui::EndChild();
        if (review) split(book,t,linked);
        else if (skin::button(t.drafting()?tr("Go to draft","轮流选战利品"):tr("Review split","核对分配"),Style::Primary))
            book.opened = true;
        break;
    }
    case Sheet::Draft: draft(book,t,linked); break;
    case Sheet::Write: write_page(book,t,linked); break;
    case Sheet::Saved: saved(book,t,linked); break;
    case Sheet::Disconnect:
        warning(tr("Disconnecting interrupts the return. Completed writes cannot be undone.",
                   "断开会中断本次返程。已经保存的结果不会回滚。"));
        ImGui::TextWrapped("%s",tr("For an unfinished settlement, reconnect with the original partner from the same slot.",
                                  "若还没有完成结算，请从原存档与原队友重连，核对记录。"));
        if (skin::button(tr("Stay","继续结算"),Style::Normal,245)) book.leave = false;
        ImGui::SameLine();
        if (book.commit(tr("Disconnect","确认断开"),book.leave,Style::Danger)) session_request_disconnect();
        break;
    }
    skin::end();
}
} // namespace mgmp::menu
