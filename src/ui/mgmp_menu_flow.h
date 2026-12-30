#pragma once
#include "mgmp_menu.h"
#include <cstdint>

namespace mgmp::menu {

// A return may be the only visible UI. Decide which surface owns the
// frame before the renderer's idle fast path or any diagnostic windows.
enum class Layer { None, Overlay, Diagnostics, Return, Checkpoint };
inline Layer layer(bool checkpoint, bool rewards, bool diagnostics, bool overlay) {
    if (checkpoint) return Layer::Checkpoint;
    if (rewards) return Layer::Return;
    if (diagnostics) return Layer::Diagnostics;
    return overlay ? Layer::Overlay : Layer::None;
}

// An unmerged map must remain locked, but the failed session still needs a
// way out. isolated_start can outlive the connection until a new slot opens.
inline bool show_entry(bool aborted, bool forming, bool selecting, bool reachable) {
    return aborted || (!forming && !selecting && reachable);
}

// The title may press Play once. Only an accepted native slot click in
// this particular selection can advance to a connection request.
class Selection {
    enum class Step { Idle, Title, Picker, Loading };
    Step step = Step::Idle;
    Page target = Page::Home;
    uint64_t until = 0;
    bool click = false;
public:
    bool active() const { return step != Step::Idle; }
    void cancel() { *this = {}; }
    void start(Page page, uint64_t now) {
        target = page;
        step = Step::Title;
        click = true;
        until = now + 10000;
    }
    bool take_play(uint64_t now) {
        if (!click || step != Step::Title || now >= until) return false;
        click = false;
        return true;
    }
    void observe(bool opened, uint64_t now) {
        if (!active() || now >= until || step == Step::Loading) return;
        step = opened ? Step::Loading : Step::Picker;
        until = now + (opened ? 45000 : 5000);
    }
    Page advance(uint64_t now, bool blocked, bool title, bool picker, bool home, bool in_run) {
        if (!active()) return Page::Home;
        if (blocked || now >= until || in_run ||
            (step != Step::Title && title && !picker)) {
            cancel();
        } else if (step == Step::Loading && home && !picker) {
            auto page = target;
            cancel();
            return page;
        }
        return Page::Home;
    }
};

// 4/4 only describes the roster. Readiness and both MapLoaded receipts
// are separate gates owned by the existing session.
enum class Task { Pick, Partner, Depart, Wait, Prepare };
inline Task box_task(int mine, int theirs, bool ready, bool other_ready) {
    if (mine < 2) return Task::Pick;
    if (theirs < 2) return Task::Partner;
    if (!ready) return Task::Depart;
    return other_ready ? Task::Prepare : Task::Wait;
}
}
