#include "../tools/mgmp_ctl.h"
#include "mgmp_inspect.h"
namespace mgmp {
// The solo fixture has one of two eligible residents in its observed box.
bool inspect_solo_box(uint64_t (&ids)[4],size_t& count) {
    count=1;
    ids[0]=1;
    return true;
}
}
int main(int argc,char** argv) {
    if (argc!=2 && argc!=3) return 2;
    return ctl::peer(argc==3,argv[1],argc==3?unsigned(std::stoul(argv[2])):0);
}
