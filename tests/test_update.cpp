#include "mgmp_update.h"
#include "mgmp_update_key.h"
#include <fstream>
#include <iostream>
using namespace mgmp_update;
#define CHECK(x) do {if (!(x)) {std::cerr<<__LINE__<<": "<<#x;return 1;}} while(0)
template<typename F> bool rejects(F f){try{f();return false;}catch(...){return true;}}
int wmain(int argc,wchar_t** argv) {
    // Test-only runner. Exercise the running loader rename using a scratch copy.
    if (argc==3) {
        namespace fs=std::filesystem;
        auto root=fs::absolute(argv[0]).parent_path();
        std::ifstream file(argv[1],std::ios::binary),zip(argv[2],std::ios::binary);
        auto read=[](auto& f){return std::string(std::istreambuf_iterator<char>(f),{});};
        try {
            auto r=parse(read(file),false,kUpdateKey);
            install(root,root/L"backup",r,read(zip));
        } catch(const std::exception& e) {std::cerr<<e.what();return 2;}
        return 0;
    }
    const std::string key="11cdaaab1b02e369a8fd540baf837c7cf59ba3a831ddc185021dcb4cd7a1a7ee4ff2fa3936589d97b56e5b3e2aad76e5448e86ec80969676206ae1ba37ed0965";
    const std::string manifest=R"fixture({"payload": "{\"format\": 1, \"tag\": \"P56-R10\", \"slot\": {\"size\": 4, \"sha256\": \"6558838331b742a6f1d5935b32b4612aecdbcc7254868c7eeece68fbd0149ea3\"}, \"lab\": {\"size\": 3, \"sha256\": \"a51146d38077ff992eba84cf1d5e9b249073503eb74868699016153b031a38f7\"}}", "signature": "e9bf1d921b8025d871b8152b60d9bf85b1c6d730845630f42f113c56dc51044befbbed9037b174d558f54c94ebd120221f0fefdf59945511df14c81a8c5e9c2e"})fixture";
    auto slot=parse(manifest,false,key),lab=parse(manifest,true,key);
    CHECK(version(slot.tag)>version("P56-R9") && version(slot.tag)<version("P57-R1"));
    verify(slot,"slot");verify(lab,"lab");
    CHECK(rejects([&]{verify(slot,"Slot");}) && rejects([&]{verify(lab,"lab!");}));
    CHECK(rejects([&]{parse(manifest,true,kUpdateKey);}));
    auto corrupt=manifest;
    corrupt[corrupt.find("P56")]='Q';
    CHECK(rejects([&]{parse(corrupt,false,key);}));
    for (auto bad:{"","P56","P0-R1","P52-R01","P56-R2/x","P57-R999999","P-2-R1","P56-R3.."})
        CHECK(rejects([&]{version(bad);}));
    return 0;
}
