#pragma once

#include "mgmp_box.h"
#include "mgmp_item_text.h"

namespace mgmp::menu {

// Presentation snapshots only. Registry IDs overlap across homes, and
// the two display clones are retired asynchronously during scene changes.
struct CatSheet {
    expedition::Details info;
    expedition::Outfit gear;
    expedition::CatProfile profile;
    std::string summary;
    bool detailed=false, stale=false, focused=false;
    int initial_slot() const {
        for (int i=0;i<5;++i) if (!gear[i].empty()) return i;
        return 0;
    }
    bool read(const expedition::Box& box,bool remote,int seat) {
        *this={};
        if (seat<0 || seat>=2) return false;
        const auto& side=remote?box.remote():box.local();
        const auto& cat=box.display_cat(remote,seat);
        if (!cat.key || cat.key!=side.cats[seat].key ||
            !describe(cat.record,info,&gear) || info.identity!=side.info[seat].identity) {
            *this={};return false;
        }
        const auto& preview=box.equipment(remote);
        if (!box.packed(remote) && preview.count==2) {
            const auto& live=preview.cats[seat];
            focused=preview.focused_cat_id==int64_t(cat.key);
            if (live.cat_class[0]) info.job=live.cat_class;
            if (!box.has_visual(remote,seat)) {
                stale=true;
                summary=live.eq_summary;
                gear={};
                return true;
            }
        }
        detailed=expedition::cat_profile(cat.record,profile);
        return true;
    }
    struct Modifiers {
        ItemText::Stats job{},items[5]{},total{};
        bool known_job=false,known_item[5]{};
    };
    Modifiers modifiers(const ItemText& text) const {
        Modifiers result;
        if (stale) return result;
        auto add=[&](const auto& map,const std::string& key,ItemText::Stats& row) {
            const auto it=map.find(key);
            if (it==map.end()) return false;
            row=it->second;
            for (size_t i=0;i<7;++i) result.total[i]+=row[i];
            return true;
        };
        result.known_job=add(text.collar_stats,info.job,result.job);
        for (size_t i=0;i<gear.size();++i) if (!gear[i].empty())
            result.known_item[i]=add(text.gear_stats,gear[i].name,result.items[i]);
        return result;
    }
    ItemText::Stats fixed_bonus(const ItemText& text) const {return modifiers(text).total;}
};

void draw_roster();
bool dismiss_roster_hint();
void draw_waiting_roster();
void inspect_hover(bool escape);
void close_inspection();
bool inspection_hit(float x,float y);
bool inspection_pinned();
} // namespace mgmp::menu
