#include "mgmp_partner_view.h"
#include "expedition_fixtures.h"
#include <limits>
using namespace mgmp;
using namespace fixture;
int main() {
    // Every occupancy pattern, including an entirely empty local box.
    for (unsigned mask=0;mask<16;++mask) {
        int seats[2]{},count=0;
        const void* actors[4]{};
        for (int i=0;i<4;++i) if ((mask>>i)&1) {actors[i]=&mask;++count;}
        CHECK(free_box_seats(actors,seats)==(count<=2));
        if (count>2) continue;
        CHECK(seats[0]<seats[1] && !actors[seats[0]] && !actors[seats[1]]);
        for (int i=0;i<2;++i) {
            const double x=1020.+45.*seats[i];
            auto p=partner_seat(PartnerScene::Home,i,true,x,584.);
            CHECK(p.x==x && p.y==584.);
        }
    }
    for (auto scene:{PartnerScene::Collar,PartnerScene::Equipment}) for (int i=0;i<2;++i) {
        const auto p=partner_seat(scene,i,true);
        CHECK(p.icon_x(0,5)>8 && p.icon_x(4,5)<632);
        CHECK(p.icon_x(0,5)+p.icon_x(4,5)==2*p.x);
        CHECK(p.y+13+8<282 && p.y-95*p.scale-7>=195-6);
        CHECK(i?p.x>520:p.x<97);
        PartnerTargets targets{};
        auto& t=targets[i];
        t.seat=p;
        // Native equipment icons are packed with holes removed. The second
        // drawn item can be a neck item, even if neither head nor face exists.
        t.count=3; t.slots={3,2,4};
        auto probe=[&](double x,double y) {return partner_hit_at(targets,float(x),float(y),1280,720);};
        CHECK(probe(p.x,p.y-20).index==-1);
        t.visible=true;
        CHECK(probe(p.x,p.y-20).index==i && probe(p.x,p.y-20).slot==-1);
        CHECK(probe(p.x,p.y+2).index==-1);
        CHECK(probe(p.x+23,p.y-20).index==-1);
        CHECK(probe(p.collar_x(i),p.collar_y()).index==-1);
        t.collar=true;
        CHECK(probe(p.collar_x(i),p.collar_y()).index==i);
        for (int j=0;j<t.count;++j) {
            const double x=p.icon_x(j,t.count);
            CHECK(probe(x,p.icon_y()).index==i && probe(x,p.icon_y()).slot==t.slots[j]);
            CHECK(probe(x+9,p.icon_y()).index==-1);
            // The game camera centres a 16:9 canvas even on wider/taller windows.
            CHECK(partner_hit_at(targets,float(x*2+440),float(p.icon_y()*2),3440,1440).slot==t.slots[j]);
            CHECK(partner_hit_at(targets,float(x*.75),float(p.icon_y()*.75+90),960,720).slot==t.slots[j]);
        }
        CHECK(probe(p.x,p.icon_y()+9).index==-1);
        t.count=6;
        CHECK(probe(p.x,p.icon_y()).index==-1);
        t.count=3;
        CHECK(partner_hit_at(targets,100,100,0,720).index==-1);
        CHECK(partner_hit_at(targets,std::numeric_limits<float>::quiet_NaN(),100,1280,720).index==-1);
        targets={};
        CHECK(probe(p.x,p.icon_y()).index==-1);
    }
    Box a,b;
    a.begin(false,91);b.begin(true,91);
    auto first=picks(home(100,10)),second=picks(home(200,12));
    CHECK(first[0].key==second[0].key);
    ExpeditionMsg m{};
    Bytes data;
    Pair partial{};partial[0]=second[0];
    CHECK(b.change(partial,12,m,data) && a.receive(m));
    PartnerCard card;
    CHECK(partner_card(a,0,card) && !partner_card(a,1,card));
    CHECK(b.change({},0,m,data) && a.receive(m) && !partner_card(a,0,card));
    second[0].record=cat(201,10,1,0,"OldNeck");
    CHECK(same_box_cat(second[0],second[0]));
    CHECK(!same_box_cat(second[0],Cat{second[0].key,cat(201,10,1,0,"NewNeck")}));
    CHECK(!same_box_cat(second[0],Cat{second[0].key,cat(201,10,2,0,"OldNeck")}));
    CHECK(b.change(second,12,m,data) && a.receive(m));
    CHECK(partner_card(a,0,card) && card.equipped && card.slots[2]);
    CHECK(a.change(first,10,m,data) && b.receive(m));
    CHECK(a.ready(m) && b.receive(m) && b.ready(m) && a.receive(m));
    const auto key=a.fingerprint();
    HousePrepMsg state{};
    state.count=2;state.stage=1;state.focused_cat_id=1;
    state.cats[0].cat_id=1;state.cats[1].cat_id=2;
    strcpy_s(state.cats[0].cat_class,"Mage");
    CHECK(b.preview(state,m,data) && a.receive(m));
    CHECK(partner_card(a,0,card) && card.focused && !card.equipped && !card.slots[2]);
    CHECK(b.preview(state,m,data,second) && a.receive(m));
    CHECK(partner_card(a,0,card) && card.job=="Mage" && card.focused && card.equipped);
    Bytes packed,raw;
    CHECK(preview_record(card.raw,packed) && preview_raw(packed,201,raw) && raw==card.raw);
    CHECK(!preview_raw(packed,101,raw));
    auto kit=second;
    kit[1].record=cat(202,10,1,0,"Boots");
    state.stage=2;state.focused_cat_id=2;
    CHECK(b.preview(state,m,data,kit) && a.receive(m));
    CHECK(partner_card(a,1,card) && card.equipped && card.focused);
    CHECK(a.local().cats[1].record==first[1].record && a.remote().cats[1].record==second[1].record);
    CHECK(a.fingerprint()==key && a.together());
    const auto rev=a.display_revision();
    CHECK(!b.preview(state,m,data,first) && a.display_revision()==rev);
    CHECK(b.preview(state,m,data,second) && a.receive(m));
    CHECK(partner_card(a,1,card) && !card.equipped && a.display_revision()>rev);
    const auto seen=a.display_revision();
    CHECK(b.prepare({kit,12,"alley",{}},m,data) && a.receive(m));
    CHECK(a.display_revision()>seen && a.packed(true));
    CHECK(partner_card(a,1,card) && !card.focused && card.equipped && card.slots[2]);
    CHECK(partner_card(a,0,card) && card.job=="Fighter");
    a.begin(false,92);CHECK(!partner_card(a,0,card) && !a.receive(m));
}
