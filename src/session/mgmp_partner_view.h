#pragma once
#include "mgmp_box.h"
#include <algorithm>
#include <cmath>

namespace mgmp::expedition {
// Native 1280 x 720 canvas, excluding any window borders and letterboxing.
// Each position is a foot anchor. The selector and the local arrows, boxes
// and inventory must remain unmodified and usable.
enum class PartnerScene { Home, Collar, Equipment, Waiting };
struct PartnerSeat {
    double x,y,scale;
    double icon_x(int n,int count) const {return x+(n-(count-1)*.5)*18.;}
    double icon_y() const {return y+13.;}
    double collar_x(int i) const {return x+(i?36.:-36.);}
    double collar_y() const {return y-23.;}
};
inline PartnerSeat partner_seat(PartnerScene view,int i,bool pair,double cx=0,double cy=0) {
    // cx,cy is the chosen free seat, not a local cat's drag centre.
    if (view==PartnerScene::Home) return {cx,cy,.49};
    if (view==PartnerScene::Collar) return {i?563.:62.,251.,.57};
    if (view==PartnerScene::Equipment) return {i?583.:55.,258.,.49};
    return {pair?(i?716.:564.):640.,125.,.62};
}
// Only the visible model, collar and successfully drawn icons have targets.
// No native object addresses cross from the frame pump into input handling.
struct PartnerHit { int index=-1,slot=-1; };
struct PartnerTarget {
    PartnerSeat seat{};
    bool visible=false,collar=false;
    int count=0;
    std::array<int,5> slots{}; // display order -> native equipment slot
};
using PartnerTargets=std::array<PartnerTarget,2>;
inline PartnerHit partner_hit_at(const PartnerTargets& targets,float x,float y,float w,float h) {
    if (!(w>0 && h>0 && x>=0 && x<w && y>=0 && y<h) ||
        !std::isfinite(w) || !std::isfinite(h)) return {};
    const double scale=(std::min)(w/1280.,h/720.);
    const double mx=(x-w*.5)/scale+640.,my=(y-h*.5)/scale+360.;
    if (mx<0 || mx>=1280 || my<0 || my>=720) return {};
    for (int i=0;i<2;++i) {
        const auto& t=targets[i];
        if (!t.visible || t.count<0 || t.count>int(t.slots.size())) continue;
        const auto& p=t.seat;
        if (std::abs(my-p.icon_y())<=8.) {
            for (int j=0;j<t.count;++j)
                if (std::abs(mx-p.icon_x(j,t.count))<=8.) return {i,t.slots[j]};
        }
        if (t.collar && std::abs(mx-p.collar_x(i))<=8. && std::abs(my-p.collar_y())<=8.)
            return {i,-1};
        // Constrain the hit to the body, not the entire free seat, label or
        // neighbouring arrow. A drag started elsewhere must stay native.
        if (std::abs(mx-p.x)<=36.*p.scale && my>=p.y-95.*p.scale && my<=p.y) return {i,-1};
    }
    return {};
}
PartnerHit partner_hit(float x,float y,float w,float h);
std::string partner_tip(int index,int slot);
// A display-only projection. It is deliberately separate from the active
// roster, the two immutable selected records and the final validated kit.
inline bool free_box_seats(const void* const (&actors)[4],int (&seats)[2]) {
    int remaining=2;
    for (int i=3;i>=0 && remaining;--i)
        if (!actors[i]) seats[--remaining]=i;
    return remaining==0;
}
struct PartnerCard {
    Bytes raw;
    std::string name,job;
    std::array<bool,5> slots{};
    bool focused=false,equipped=false;
};
inline bool partner_card(const Box& box,int index,PartnerCard& out) {
    out={};
    if (index<0 || index>=2) return false;
    const auto& side=box.remote();
    const auto& cat=box.display_cat(true,index);
    if (!cat.key || cat.key!=side.cats[index].key) return false;
    Details info;
    Outfit outfit;
    if (!describe(cat.record,info,&outfit) ||
        !preview_raw(cat.record,side.info[index].identity,out.raw)) return false;
    out.name=info.name;
    out.job=info.job;
    const auto& p=box.equipment(true);
    if (p.count==2 && !box.packed(true) && p.cats[index].cat_id==int64_t(cat.key)) {
        if (p.cats[index].cat_class[0]) out.job=p.cats[index].cat_class;
        out.focused=p.focused_cat_id==int64_t(cat.key);
        // A summary-only update can't prove the boxed gear is still worn.
        if (!box.has_visual(true,index)) return true;
    }
    for (int i=0;i<5;++i) if (!outfit[i].empty()) out.equipped=out.slots[i]=true;
    return true;
}
} // namespace mgmp::expedition
