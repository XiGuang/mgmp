// Exercise the production lab preparation code without reading a Steam profile.
#include <iostream>
#include <chrono>
#include "../tools/mgmp_preflight.cpp"
#include "expedition_fixtures.h"

namespace {
void put(const fs::path& p, const Bytes& data) {
    fs::create_directories(p.parent_path());
    std::ofstream out(p,std::ios::binary);
    CHECK(out.write(reinterpret_cast<const char*>(data.data()),data.size()));
}
bool old_index(const fs::path& dir,const Files& files) {
    std::wofstream out(dir/L"SHA256SUMS.txt");
    for (const auto& [p,h] : files) out<<h<<L"  "<<p.wstring()<<L"\n";
    out.close();
    return out.good();
}
Files snapshot(const fs::path& dir, const Bytes& data) {
    put(dir/L"123/saves/steamcampaign01.sav",data);
    const auto files=scan(dir);
    write_index(dir,files);
    CHECK(complete_index(dir,files) && !fs::exists(dir/L"SHA256SUMS.txt.partial"));
    return files;
}
bool prepare(const fs::path& here,const fs::path& dir,const Files& files) {
    std::wostringstream status;
    try { lab(here,dir,L"123",files,status); }
    catch (const wchar_t* message) { std::wcerr<<message<<L"\n"; return false; }
    return status.str().find(L"LAB ")!=std::wstring::npos;
}
}

int wmain(int argc,wchar_t** argv) {
    if (argc==3 && !wcscmp(argv[1],L"--check-lab")) {
        // Offline migration check. Read the private slot and its backup
        // chain only. No Steam profile, game process or new backup required.
        try {
            const fs::path dir=argv[2];
            plain(dir);
            const auto marker=dir/L"campaign01.origin.sha256";
            plain(marker);
            CHECK(fs::file_size(marker)==64);
            const auto hash=bytes(marker);
            const std::wstring baseline(hash.begin(),hash.end());
            CHECK(baseline.find_first_not_of(L"0123456789abcdef")==std::wstring::npos);
            Bytes now;
            OK(mgmp::expedition::read_slot(dir/L"campaign01.sav",now));
            integrity(now);
            OK(mgmp::expedition::check_solo(now));
            std::wostringstream status;
            audit_lab(dir,baseline,now,status);
            std::wcout<<status.str()<<L"Private lab chain verified.\n";
            return 0;
        } catch (const wchar_t* message) {
            std::wcerr<<message<<L"\n";
            return 1;
        }
    }
    CHECK(argc==1);
    const auto root=fs::temp_directory_path()/("mgmp-preflight-"+std::to_string(GetCurrentProcessId())+
                    "-"+std::to_string(GetTickCount64()));
    CHECK(fs::create_directory(root));
    const auto here=root/L"mod", archive=root/L"archives";
    const auto first=archive/L"20261226-212303-203", second=archive/L"20261227-153553-377";
    const auto third=archive/L"20261228-010101-123";
    const auto file=here/L"mgmp-lab/123/campaign01.sav";
    const auto native=L"123/saves/steamcampaign01.sav";
    const std::string profile=R"({"debug":{"test_copy":true}})";
    put(here/L"mgmp.json",Bytes(profile.begin(),profile.end()));
    auto day3=fixture::home(100,3), day7=fixture::home(120,7), day8=fixture::home(130,8);
    const auto unicode=L"123/saves/backup/\u732b\u54aa\u5907\u4efd \U0001F431.savbackup";
    const auto index=L"SHA256SUMS.txt";
    const auto broken=archive/L"20261225-212303-203";
    put(broken/native,day3);
    put(broken/unicode,day3);
    CHECK(!old_index(broken,scan(broken)));
    CHECK(!complete_index(broken,scan(broken)));
    const auto fragment=bytes(broken/index);
    put(first/unicode,day3);
    const auto old=snapshot(first,day3), current=snapshot(second,day7);
    const auto utf=bytes(first/index);
    CHECK(std::string(utf.begin(),utf.end()).find(fs::path(unicode).make_preferred().u8string())!=std::string::npos);
    // Missing tail at any other position and modified hashes must still stop.
    auto short_index=fragment;
    short_index.pop_back();
    put(broken/index,short_index);
    CHECK(!prepare(here,second,current) && !fs::exists(file));
    put(broken/index,fragment);
    // A new test folder must get the verified current home, never the old one.
    CHECK(prepare(here,second,current));
    CHECK(bytes(broken/index)==fragment);
    CHECK(bytes(file)==day7 && scan(first)==old && scan(second)==current);
    const auto newer=snapshot(third,day8);
    CHECK(prepare(here,third,newer));
    CHECK(bytes(file)==day7 && scan(third)==newer);
    // Untracked lab modifications and mismatches in archived data still fail.
    put(file,day8);
    CHECK(!prepare(here,third,newer) && bytes(file)==day8);
    put(file,day7);
    put(first/native,day8);
    CHECK(!prepare(here,third,newer) && bytes(file)==day7);
    put(first/native,day3);
    CHECK(!prepare(here,third,{}));
    // Older private copies and changed current backups remain isolated.
    // A lab can have a settlement, then multiple ordinary home saves
    // before the next joint run. Spending food overnight is legal here.
    const auto branch=root/L"mixed";
    put(branch/L"mgmp.json",Bytes(profile.begin(),profile.end()));
    CHECK(prepare(branch,second,current));
    const auto local=branch/L"mgmp-lab/123";
    const auto live=local/L"campaign01.sav";
    const auto dir=local/L"mgmp_backups";
    const auto seal=local/L"mgmp_returns/80000000000000aa.home.savbackup";
    const auto a=dir/L"campaign01.sav.00000000000000ab.bak";
    const auto b=dir/L"campaign01.sav.00000000000000a8.bak";
    put(a,day7);
    put(b,day8);
    fs::last_write_time(a,fs::last_write_time(b)-std::chrono::seconds(5));
    put(live,day8);
    CHECK(!prepare(branch,second,current));
    put(seal,day8);
    CHECK(prepare(branch,second,current));
    put(live,day3);
    CHECK(!prepare(branch,second,current) && bytes(live)==day3);
    put(live,day8);
    put(seal,day7);
    CHECK(!prepare(branch,second,current));
    put(seal,day8);
    const auto other=dir/L"campaign01.sav.00000000000000a9.bak";
    fs::rename(b,other);
    put(other,day3);
    CHECK(!prepare(branch,second,current));
    // Exact receipts are mandatory for modern results, even if a
    // different result would pass an ordinary additive settlement audit.
    const auto result=root/L"settled";
    put(result/L"mgmp.json",Bytes(profile.begin(),profile.end()));
    CHECK(prepare(result,second,current));
    const auto sub=result/L"mgmp-lab/123";
    const auto output=sub/L"campaign01.sav";
    const auto approved=sub/L"mgmp_returns/000000000000007b.approved.savbackup";
    put(sub/L"mgmp_backups/campaign01.sav.000000000000007b.bak",day7);
    put(sub/L"mgmp_returns/000000000000007b.home.savbackup",day7);
    fixture::DB earned(day7);
    earned.set("house_gold",125);
    const auto updated=earned.bytes();
    put(output,updated);
    CHECK(!prepare(result,second,current));
    put(approved,updated);
    CHECK(prepare(result,second,current));
    put(approved,day7);
    CHECK(!prepare(result,second,current) && bytes(output)==updated);
    put(approved,day8);
    put(output,day8);
    CHECK(!prepare(result,second,current));
    const auto legacy=root/L"old";
    put(legacy/L"mgmp.json",Bytes(profile.begin(),profile.end()));
    put(legacy/L"mgmp-lab/123/campaign01.sav",day3);
    CHECK(prepare(legacy,third,newer));
    const auto clean=root/L"new";
    put(clean/L"mgmp.json",Bytes(profile.begin(),profile.end()));
    put(third/native,day7);
    CHECK(!prepare(clean,third,newer) && !fs::exists(clean/L"mgmp-lab/123/campaign01.sav"));
    put(third/native,day8);
    CHECK(fs::remove(file));
    CHECK(!prepare(here,third,newer) && !fs::exists(file));
    CHECK(scan(first)==old && scan(second)==current && scan(third)==newer);
    const auto ascii=root/L"ascii";
    put(ascii/native,day3);
    CHECK(old_index(ascii,scan(ascii)) && complete_index(ascii,scan(ascii)));
    put(ascii/L"123/saves/caf\u00e9.bak",day3);
    CHECK(old_index(ascii,scan(ascii)) && complete_index(ascii,scan(ascii)));
    // Neither an existing manifest nor an unfinished write may be overwritten.
    bool refused=false;
    try { write_index(first,current); }
    catch (const IndexError& e) { refused=e.code!=0; }
    CHECK(refused && bytes(first/index)==utf);
    refused=false;
    try { write_index(first,old); }
    catch (const IndexError& e) { refused=e.code==ERROR_FILE_EXISTS || e.code==ERROR_ALREADY_EXISTS; }
    CHECK(refused && bytes(first/index)==utf);
    fs::remove_all(root);
}
