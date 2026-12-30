#include "mgmp_menu_flow.h"
#include <cstdio>

using namespace mgmp::menu;
#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr,"menu flow failure at %d: %s\n",__LINE__,#expr); return 1; } } while (0)

int main() {
    CHECK(layer(false,false,false,false)==Layer::None);
    CHECK(layer(false,true,false,false)==Layer::Return);
    CHECK(layer(false,true,true,true)==Layer::Return);
    CHECK(layer(true,true,false,false)==Layer::Checkpoint);
    CHECK(layer(false,false,true,true)==Layer::Diagnostics);
    CHECK(layer(false,false,false,true)==Layer::Overlay);
    CHECK(show_entry(true,true,false,false));
    CHECK(!show_entry(false,true,false,true));
    CHECK(!show_entry(false,false,true,true));
    CHECK(show_entry(false,false,false,true));
    Selection s;
    for (auto page : {Page::Join, Page::Create, Page::Direct, Page::Friends}) {
        s.start(page,1);
        CHECK(s.take_play(2) && !s.take_play(2));
        s.observe(false,3);
        CHECK(s.advance(3,false,false,true,false,false)==Page::Home);
        // A stale home sample cannot create a room without a real accepted click.
        CHECK(s.advance(4,false,false,false,true,false)==Page::Home);
        s.observe(true,5);
        s.observe(false,6);
        CHECK(s.advance(7,false,false,false,true,false)==page);
        CHECK(!s.active() && s.advance(8,false,false,false,true,false)==Page::Home);
    }
    for (int reason=0;reason<4;reason++) {
        s.start(Page::Create,10);
        s.observe(false,11);
        if (reason!=0) s.observe(true,12);
        // Return to title, resume interception, single-player run, loading timeout.
        CHECK(s.advance(reason==3?50000:13,reason==1,reason==0,false,false,reason==2)==Page::Home);
        CHECK(!s.active());
        CHECK(s.advance(51000,false,false,false,true,false)==Page::Home);
    }
    CHECK(box_task(0,0,false,false)==Task::Pick);
    CHECK(box_task(1,2,false,false)==Task::Pick);
    CHECK(box_task(2,1,false,false)==Task::Partner);
    CHECK(box_task(2,2,false,true)==Task::Depart);
    CHECK(box_task(2,2,true,false)==Task::Wait);
    CHECK(box_task(2,2,true,true)==Task::Prepare);
    return 0;
}
