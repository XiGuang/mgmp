// Replay both directions of the real first-entry check. No game process.
#include "mgmp_addresses.h"
#include "mgmp_config.h"
#include "mgmp_log.h"
#include "mgmp_net.h"
#include "mgmp_nodehash.h"
#include "mgmp_inventory_window.h"
#include "mgmp_resolve.h"
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

namespace mgmp {
NodeHashMsg last;
uint64_t tls[4] = {1,2,3,4};
int agreed = 0, mismatches = 0;
const Config& config() { static Config c; return c; }
uintptr_t addr_of_data(DataSym) { return 0; }
uint64_t* rng_global_stream() { return tls; }
uint64_t runhist_hash() { return 41; }
uint64_t follow_here_seed() { return last.node_seed; }
bool net_active() { return true; }
uint8_t net_self() { return 1; }
bool net_send_nodehash(const NodeHashMsg& m) {
    uint8_t buf[192]{};
    auto len=enc_nodehash(buf,sizeof(buf),m);
    CHECK(len>1);
    Reader r(buf+1,len-1);
    CHECK(dec_nodehash(r,last));
    return true;
}
void log_line(const char*, const char* fmt, ...) {
    if (strstr(fmt,"AGREES")) ++agreed;
    if (strstr(fmt,"MISMATCH")) ++mismatches;
}
void log_line_lvl(LogLevel,const char*,const char*,...) {}
}

int main() {
    using namespace mgmp;
    CHECK(accept_inventory(0,42,false,true,33));
    CHECK(!accept_inventory(42,42,true,true,0));
    CHECK(!accept_inventory(43,42,true,true,42));
    CHECK(!accept_inventory(42,42,false,false,0));
    CHECK(accept_inventory(42,42,true,true,42));
    // Same node after a passive map checkpoint. Changing just the cat,
    // just the bag, or the delivery scope must still reach the guest.
    CHECK(!inventory_needs_frame(false,true,12,12,42,42));
    CHECK(inventory_needs_frame(true,true,12,12,42,42));
    CHECK(inventory_needs_frame(false,true,13,12,42,42));
    CHECK(inventory_needs_frame(false,true,12,12,0,42));
    CHECK(inventory_needs_frame(false,true,12,12,42,0));
    CHECK(inventory_needs_frame(false,false,12,12,42,42));
    InventoryWindow w;
    bool returning=false;
    CHECK(w.poll(1,true,false,returning) && !returning);
    CHECK(!w.poll(20,true,false,returning));
    CHECK(!w.poll(90,false,false,returning));
    CHECK(w.poll(100,false,true,returning) && returning);
    CHECK(!w.poll(150,false,true,returning));
    CHECK(w.poll(450,false,true,returning) && !returning);
    std::array<unsigned char,kNode_Seed+32> node{};
    const uint64_t seed[4]={91,92,93,94};
    memcpy(node.data()+kNode_Seed,seed,sizeof(seed));
    nodehash_init();
    nodehash_on_node(seed[0],5,node.data());
    CHECK(!memcmp(last.rng,seed,sizeof(seed)) && !strcmp(last.event,"map-seed"));
    const auto host=last;
    CHECK(tls[0]==1 && tls[3]==4);
    nodehash_shutdown();
    nodehash_init();
    tls[0]=66;
    nodehash_on_message(0,host);
    nodehash_on_node(seed[0],5,node.data());
    CHECK(agreed==1 && mismatches==0 && tls[0]==66);
    auto other=host;
    other.rng[3]++;
    nodehash_on_message(0,other);
    CHECK(mismatches==1);
    other=host; other.hist_hash++;
    nodehash_on_message(0,other);
    CHECK(mismatches==2);
    nodehash_on_node(88,6,nullptr);
    CHECK(!memcmp(last.rng,tls,sizeof(tls)) && !last.event[0]);
    other=last; other.rng[1]++;
    nodehash_on_message(0,other);
    CHECK(mismatches==3);
    nodehash_on_node(77,1,node.data()); // changed identity: refuse the stale seed
    CHECK(!memcmp(last.rng,tls,sizeof(tls)) && !last.event[0]);
    nodehash_shutdown();
    std::puts("Full first map seed, unmodified TLS and later divergence checks passed");
}
