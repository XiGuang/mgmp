// A fresh ephemeral CNG key per run. Neither a release nor a station secret
// is required to test verification, negative cases or transaction rollback.
#include "mgmp_station_update.h"
#include "mgmp_station_key.h"
#include "json.hpp"
#include <windows.h>
#include <bcrypt.h>
#include <iostream>
#include <fstream>

using namespace station_update;
using Json=nlohmann::json;
namespace {
#define CHECK(c) do {if (!(c)) {std::cerr<<__LINE__<<": "<<#c<<"\n";return 1;}} while(0)
template<class F> bool rejects(F fn) {
    try {fn();} catch (const std::exception&) {return true;}
    return false;
}
std::string read(const fs::path& path) {
    std::ifstream in(path,std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in),{});
}
std::string hex(const BYTE* p,int count) {
    std::string s;
    for (int i=0;i<count;++i) {
        s+="0123456789abcdef"[p[i]>>4];
        s+="0123456789abcdef"[p[i]&15];
    }
    return s;
}
struct Signer {
    BCRYPT_KEY_HANDLE key=nullptr;
    std::string pub;
    Signer() {
        BYTE blob[72]{};
        DWORD length=0;
        require(!BCryptGenerateKeyPair(BCRYPT_ECDSA_P256_ALG_HANDLE,&key,256,0) &&
                !BCryptFinalizeKeyPair(key,0) &&
                !BCryptExportKey(key,nullptr,BCRYPT_ECCPUBLIC_BLOB,blob,72,&length,0) &&
                length==72,"key generation");
        pub=hex(blob+8,64);
    }
    ~Signer(){ BCryptDestroyKey(key); }
    std::string sign(const Json& d) {
        auto body=d.dump();
        BYTE hash[32]{},sig[64]{};
        DWORD length=0;
        require(!BCryptHash(BCRYPT_SHA256_ALG_HANDLE,nullptr,0,(PUCHAR)body.data(),
                             ULONG(body.size()),hash,32) &&
                !BCryptSignHash(key,nullptr,hash,32,sig,64,&length,0) && length==64,"signature");
        return Json{{"payload",body},{"signature",hex(sig,64)}}.dump();
    }
};
}

int main(int argc,char** argv) {
    if (argc==4 && std::string(argv[1])=="--verify-channel") {
        const auto index=parse(read(argv[2]),kStationPublicPoint);
        mgmp_update::verify(index.package,read(argv[3]));
        std::cout<<"Verified station #"<<index.serial<<" @ "<<index.commit<<"\n";
        return 0;
    }
    CHECK(argc==1);
    const auto root=fs::canonical("fixture");
    CHECK(read(root/"mgmp-lab"/"sentinel")=="untouched");
    auto doc=Json::parse(read("index.json"));
    Signer test;
    const auto text=test.sign(doc);
    const auto current=parse(text,test.pub);
    auto tampered=text;
    tampered[tampered.find("P57")]='Q';
    CHECK(rejects([&]{parse(text,kStationPublicPoint);}));
    CHECK(rejects([&]{parse(tampered,test.pub);}));
    auto invalid=[&](Json d){return rejects([&]{parse(test.sign(d),test.pub);});};
    for (const auto& pair:Json::array({Json::array({"channel","other"}),Json::array({"serial",-1}),
                                      Json::array({"commit","/another"}),Json::array({"tag","P58-R1"})})) {
        auto bad=doc;
        bad[pair.at(0).get<std::string>()]=pair.at(1);
        CHECK(invalid(bad));
    }
    auto bad=doc;
    bad["files"]["mgmp.json"]["sha256"]=std::string(64,'a');
    CHECK(invalid(bad));
    bad=doc;
    bad["files"]["../other"]=bad["files"]["mgmp.dll"];bad["files"].erase("mgmp.dll");
    CHECK(invalid(bad));
    bad=doc;
    bad["files"]["mgmp.dll"]["offset"]=1;
    CHECK(invalid(bad));

    int downloads=0;
    auto archive=read("kit.zip");
    auto download=[&](const std::string& path,size_t limit) {
        ++downloads;
        require(path==std::string(40,'a')+"/tests/kits/p57-r1-lab.zip" &&
                limit==archive.size(),"wrong URL");
        return archive;
    };
    auto idle=[] {return true;};
    auto update=[&](const Index& index) {return refresh(root,index,test.pub,false,download,idle);};
    CHECK(rejects([&]{refresh(root,current,test.pub,false,download,[]{return false;});}));
    CHECK(refresh(root,current,test.pub,true,download,idle)==Outcome::Available);
    CHECK(downloads==0 && !fs::exists(root/marker));
    CHECK(rejects([&]{refresh(root,current,test.pub,false,[](auto,auto)->std::string{
        throw std::runtime_error("interrupted");
    },idle);}));
    archive[150]^=1;
    CHECK(rejects([&]{update(current);}));
    archive[150]^=1;
    CHECK(read(root/"mgmp.dll")=="previous" && !fs::exists(root/marker));
    bad=doc;
    bad["files"]["mgmp.dll"]["sha256"]=std::string(64,'0');
    CHECK(rejects([&]{update(parse(test.sign(bad),test.pub));}));
    int polls=0;
    CHECK(rejects([&]{refresh(root,current,test.pub,false,download,[&]{return ++polls<8;});}));
    CHECK(polls==8 && !fs::exists(root/marker));
    for (auto& [name,file]:current.files)
        if (name!="mgmp.json") CHECK(read(root/name)=="previous");
    fs::create_hard_link(root/"mgmp.dll",root/"duplicate");
    CHECK(rejects([&]{update(current);}));
    fs::remove(root/"duplicate");
    fs::rename(root/"mgmp.dll",root/"missing");
    CHECK(rejects([&]{update(current);}));
    fs::rename(root/"missing",root/"mgmp.dll");
    std::ofstream(root/"mgmp-update.enabled")<<"release";
    CHECK(rejects([&]{update(current);}));
    fs::remove(root/"mgmp-update.enabled");
    const auto profile=read(root/"mgmp.json");
    std::ofstream(root/"mgmp.json")<<"{}";
    CHECK(rejects([&]{update(current);}));
    CHECK(read(root/"mgmp.json")=="{}");
    std::ofstream(root/"mgmp.json",std::ios::binary)<<profile;
    CHECK(update(current)==Outcome::Installed && verified(root,current));
    CHECK(local(root,test.pub).serial==2);
    downloads=0;
    CHECK(update(current)==Outcome::Current && downloads==0);
    auto other=doc;
    other["commit"]=std::string(40,'b');
    CHECK(rejects([&]{update(parse(test.sign(other),test.pub));}));
    other=doc;other["serial"]=1;
    CHECK(rejects([&]{update(parse(test.sign(other),test.pub));}));
    other["serial"]=3;
    const auto newer=parse(test.sign(other),test.pub);
    CHECK(update(newer)==Outcome::Enrolled && downloads==0);
    CHECK(rejects([&]{update(current);}));
    std::ofstream(root/"mgmp.dll")<<"changed";
    CHECK(!verified(root,newer));
    CHECK(update(newer)==Outcome::Installed && verified(root,newer) && downloads==1);
    CHECK(read(root/"mgmp_test.exe")=="previous" && read(root/"private.log")=="untouched");

    auto channel=[&](const std::string& path,size_t limit) {
        if (path==index_path) {
            require(limit==max_index,"invalid request");
            return newer.envelope;
        }
        return download(path,limit);
    };
    const auto dir=root.parent_path()/"between-games";
    CHECK(rejects([&]{provision(dir,3,3,test.pub,channel,idle);}));
    CHECK(rejects([&]{provision(dir,3,2,test.pub,channel,idle);}));
    CHECK(rejects([&]{provision(dir,2,4,test.pub,channel,idle);}));
    CHECK(rejects([&]{provision(dir,2,3,kStationPublicPoint,channel,idle);}));
    CHECK(rejects([&]{provision(dir,2,3,test.pub,channel,[]{return false;});}));
    CHECK(rejects([&]{provision(root,2,3,test.pub,channel,idle);}));
    archive[150]^=1;
    CHECK(rejects([&]{provision(dir,2,3,test.pub,channel,idle);}));
    archive[150]^=1;
    CHECK(!fs::exists(dir));
    polls=0;
    auto early=root.parent_path()/"stopped";
    CHECK(rejects([&]{provision(early,2,3,test.pub,channel,[&]{return ++polls<5;});}));
    CHECK(!fs::exists(early/marker));
    CHECK(rejects([&]{provision(early,2,3,test.pub,channel,idle);}));
    auto installed=provision(dir,2,3,test.pub,channel,idle);
    CHECK(verified(dir,installed) && installed.envelope==newer.envelope && local(dir,test.pub).serial==3);
    CHECK(!fs::exists(dir/"mgmp-lab") && !fs::exists(dir/"private.log"));
    CHECK(read(dir/"mgmp_test.exe")!="previous" && read(root/"mgmp_test.exe")=="previous");
    CHECK(rejects([&]{provision(dir,2,3,test.pub,channel,idle);}));
    return 0;
}
