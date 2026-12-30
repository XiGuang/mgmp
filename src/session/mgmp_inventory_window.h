#pragma once
#include <cstdint>

namespace mgmp {
// A seedless message is the entry snapshot. A preview can neither cross a
// node boundary nor evict that snapshot while the guest is still catching up.
constexpr bool accept_inventory(uint64_t seed, uint64_t here, bool following,
                                bool pending, uint64_t pending_seed) {
    return !seed || (following && seed==here && (!pending || pending_seed!=0));
}
constexpr bool inventory_needs_frame(bool cats_changed, bool sent, uint64_t hash,
                                     uint64_t last_hash, uint64_t scope, uint64_t last_scope) {
    return cats_changed || !sent || hash!=last_hash || scope!=last_scope;
}
struct InventoryWindow {
    uint64_t next = 0;
    bool event = false;
    bool poll(uint64_t now, bool in_event, bool safe, bool& returning) {
        returning=false;
        if (now<next && in_event==event) return false;
        if (!in_event && !safe) return false;
        next=now+350;
        returning=event && !in_event;
        event=in_event;
        return true;
    }
};
}
