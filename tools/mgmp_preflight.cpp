// Each machine verifies its own private backup. An opt-in lab profile also
// prepares a test copy next to this tool. No network or native slot writes.
#include "mgmp_expedition_store.h"
#include "mgmp_journal.h"
#include "json.hpp"
#include <windows.h>
#include <shlobj.h>
#include <bcrypt.h>
#include <tlhelp32.h>
#include <winsqlite/winsqlite3.h>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>
#include <memory>
#include <map>
#include <string>
#include <algorithm>

namespace {
namespace fs = std::filesystem;
using Bytes = std::vector<unsigned char>;
void check(bool ok, const wchar_t* msg) { if (!ok) throw msg; }

fs::path folder(const KNOWNFOLDERID& id) {
    wchar_t* buffer = nullptr;
    check(SUCCEEDED(SHGetKnownFolderPath(id,0,nullptr,&buffer)),L"Cannot find local profile.");
    fs::path path(buffer);
    CoTaskMemFree(buffer);
    return path;
}

void game_closed() {
    auto h=CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0);
    check(h!=INVALID_HANDLE_VALUE,L"Cannot check running games.");
    PROCESSENTRY32W p{sizeof(p)};
    bool open=false;
    BOOL more=Process32FirstW(h,&p);
    const bool valid=more!=FALSE;
    for (;more;more=Process32NextW(h,&p)) {
        if (!_wcsicmp(p.szExeFile,L"Mewgenics.exe")) open=true;
    }
    CloseHandle(h);
    check(valid && !open,L"Close Mewgenics on this PC first.");
}

Bytes bytes(const fs::path& p) {
    auto len=fs::file_size(p);
    check(len<=256*1024*1024,L"Unexpected file size.");
    Bytes data(size_t(len),0);
    std::ifstream in(p,std::ios::binary);
    check(in.good() && (!len || bool(in.read(reinterpret_cast<char*>(data.data()),len))) &&
          in.peek()==std::char_traits<char>::eof(),L"Read failed. Check file access.");
    return data;
}

std::wstring sha(const Bytes& v) {
    BYTE digest[32]{};
    check(BCryptHash(BCRYPT_SHA256_ALG_HANDLE,nullptr,0,const_cast<PUCHAR>(v.data()),
                     ULONG(v.size()),digest,sizeof(digest))==0,L"SHA256 error.");
    std::wstring hex;
    for (auto b : digest) {
        hex+=L"0123456789abcdef"[b>>4];
        hex+=L"0123456789abcdef"[b&15];
    }
    return hex;
}

void integrity(const Bytes& input) {
    check(input.size()>=512 && !memcmp(input.data(),"SQLite format 3",16) &&
          (input[18]==1 || input[18]==2) && input[18]==input[19],L"Invalid SQLite save.");
    sqlite3* ptr=nullptr;
    const auto result=sqlite3_open(":memory:",&ptr);
    std::unique_ptr<sqlite3,decltype(&sqlite3_close)> db(ptr,sqlite3_close);
    check(!result,L"Cannot open private SQLite memory.");
    auto load=reinterpret_cast<decltype(&sqlite3_deserialize)>(
        GetProcAddress(GetModuleHandleW(L"winsqlite3.dll"),"sqlite3_deserialize"));
    check(load && sqlite3_libversion_number()>=3037000,L"Need Windows SQLite 3.37+.");
    auto* copy=static_cast<BYTE*>(sqlite3_malloc(int(input.size())));
    check(copy!=nullptr,L"Out of memory.");
    memcpy(copy,input.data(),input.size());
    copy[18]=copy[19]=1;
    check(!load(ptr,"main",copy,input.size(),input.size(),
                SQLITE_DESERIALIZE_FREEONCLOSE|SQLITE_DESERIALIZE_READONLY),L"Cannot read snapshot.");
    sqlite3_db_config(ptr,SQLITE_DBCONFIG_TRUSTED_SCHEMA,0,nullptr);
    sqlite3_stmt* st=nullptr;
    int rc=sqlite3_prepare_v2(ptr,"PRAGMA integrity_check(1)",-1,&st,nullptr);
    std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)> stmt(st,sqlite3_finalize);
    check(rc==SQLITE_OK && sqlite3_step(st)==SQLITE_ROW && sqlite3_column_text(st,0) &&
          !strcmp(reinterpret_cast<const char*>(sqlite3_column_text(st,0)),"ok") &&
          sqlite3_step(st)==SQLITE_DONE,L"SQLite integrity check failed.");
}

void plain(const fs::path& path) {
    const DWORD attr=GetFileAttributesW(path.c_str());
    check(attr!=INVALID_FILE_ATTRIBUTES && !(attr&FILE_ATTRIBUTE_REPARSE_POINT),
          L"Cannot back up links or inaccessible files.");
}

using Files=std::map<fs::path,std::wstring>;
Files scan(const fs::path& root) {
    Files files;
    check(fs::is_directory(root),L"No Mewgenics profile found. Check game installation.");
    plain(root);
    for (const auto& user:fs::directory_iterator(root)) {
        if (!user.is_directory()) continue;
        plain(user.path());
        const auto dir=user.path()/L"saves";
        if (!fs::is_directory(dir)) continue;
        plain(dir);
        for (const auto& e:fs::recursive_directory_iterator(dir)) {
            plain(e.path());
            if (!e.is_regular_file()) continue;
            const auto ext=e.path().extension().wstring();
            check(_wcsicmp(ext.c_str(),L".sav-wal") && _wcsicmp(ext.c_str(),L".sav-shm") &&
                  _wcsicmp(ext.c_str(),L".sav-journal"),L"Pending SQLite journal. No writes allowed.");
            files.emplace(e.path().lexically_relative(root),sha(bytes(e.path())));
        }
    }
    return files;
}

fs::path installed_game() {
    for (DWORD view:{RRF_SUBKEY_WOW6464KEY,RRF_SUBKEY_WOW6432KEY}) {
        wchar_t path[MAX_PATH]{};
        DWORD size=sizeof(path);
        if (!RegGetValueW(HKEY_LOCAL_MACHINE,
                L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Steam App 686060",
                L"InstallLocation",RRF_RT_REG_SZ|view,nullptr,path,&size)) {
            auto game=fs::path(path)/L"Mewgenics.exe";
            if (fs::is_regular_file(game)) return game;
        }
    }
    throw L"Steam installation of Mewgenics was not found.";
}

// Build the manifest independent of the Windows locale. The checksum covers
// file data; the path column is UTF-8, with the original Windows separators.
Bytes index_bytes(const Files& files, bool* legacy_cut=nullptr) {
    Bytes result;
    if (legacy_cut) *legacy_cut=false;
    for (const auto& [path,hash] : files) {
        for (auto c : hash) result.push_back(static_cast<unsigned char>(c));
        result.insert(result.end(),{' ',' '});
        if (!legacy_cut) {
            const auto name=path.u8string();
            result.insert(result.end(),name.begin(),name.end());
        } else {
            // Old MSVC wofstream in the C locale wrote one byte per wchar_t
            // and failed exactly at the first unrepresentable character.
            for (wchar_t c : path.native()) {
                if (c>255) { *legacy_cut=true; return result; }
                result.push_back(static_cast<unsigned char>(c));
            }
        }
        result.insert(result.end(),{'\r','\n'});
    }
    return result;
}

struct IndexError { const wchar_t* step; DWORD code; };

void write_index(const fs::path& dir,const Files& files) {
    const auto tmp=dir/L"SHA256SUMS.txt.partial", final=dir/L"SHA256SUMS.txt";
    const auto data=index_bytes(files);
    check(!data.empty() && data.size()<=256*1024*1024,L"Invalid backup index size.");
    HANDLE f=CreateFileW(tmp.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
    if (f==INVALID_HANDLE_VALUE) throw IndexError{L"create",GetLastError()};
    DWORD written=0, error=ERROR_SUCCESS;
    if (!WriteFile(f,data.data(),DWORD(data.size()),&written,nullptr)) error=GetLastError();
    else if (written!=data.size()) error=ERROR_WRITE_FAULT;
    else if (!FlushFileBuffers(f)) error=GetLastError();
    if (!CloseHandle(f) && !error) error=GetLastError();
    if (error) throw IndexError{L"write",error};
    plain(tmp);
    check(bytes(tmp)==data,L"Local backup index readback mismatch.");
    // Only a completely verified archive may be selected on the next run.
    if (!MoveFileExW(tmp.c_str(),final.c_str(),MOVEFILE_WRITE_THROUGH))
        throw IndexError{L"publish",GetLastError()};
}

bool complete_index(const fs::path& dir,const Files& files) {
    const auto index=dir/L"SHA256SUMS.txt";
    plain(index);
    const auto actual=bytes(index);
    if (actual==index_bytes(files)) return true;
    bool cut=false;
    const auto legacy=index_bytes(files,&cut);
    // Only skip the exact legacy encoding failure, never an arbitrary
    // truncation, hash mismatch or changed file. Do not edit old archives.
    check(actual==legacy,L"Original backup index mismatch.");
    return !cut;
}

// Keep the first archive immutable. Ordinary progress in the live profile
// is allowed after the new backup has been verified and the profile rescanned.
fs::path originals(const fs::path& dest, const std::wstring& account,
                   const Files& files, std::wostringstream& status) {
    std::vector<fs::path> archives{dest};
    for (const auto& entry : fs::directory_iterator(dest.parent_path())) {
        const auto path=entry.path();
        const auto stamp=path.filename().wstring();
        if (stamp.size()!=19 || stamp[8]!=L'-' || stamp[15]!=L'-' ||
            stamp.find_first_not_of(L"0123456789-")!=std::wstring::npos ||
            !entry.is_directory() || path>=dest) continue;
        plain(path);
        if (fs::is_regular_file(path/L"SHA256SUMS.txt") &&
            fs::is_regular_file(path/account/L"saves"/L"steamcampaign01.sav"))
            archives.push_back(path);
    }
    std::sort(archives.begin(),archives.end());
    fs::path first;
    Files source;
    for (const auto& archive : archives) {
        source=scan(archive);
        check(!source.empty(),L"The original lab backup is empty.");
        if (complete_index(archive,source)) { first=archive; break; }
        check(archive!=dest,L"Incomplete current backup index.");
        status << L"Skipped incomplete legacy index " << archive.filename().wstring() << L"\n";
    }
    check(!first.empty(),L"No complete backup index.");
    size_t same=0;
    for (const auto& [path,hash] : source) {
        auto it=files.find(path);
        if (it!=files.end() && it->second==hash) ++same;
        else if (it==files.end() && *path.begin()==account &&
                 !_wcsicmp(path.extension().c_str(),L".sav") &&
                 !_wcsnicmp(path.filename().c_str(),L"steamcampaign",13))
            throw L"A campaign from the original backup is missing. Review before testing.";
    }
    status << L"Originals    " << same << L"/" << source.size() << L" unchanged  ("
           << first.filename().wstring() << L")\n";
    if (same!=source.size())
        status << L"Profile changed since first backup. Current snapshot verified.\n";
    return first;
}

void create_private(const fs::path& file, const Bytes& data) {
    HANDLE f=CreateFileW(file.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,
                         FILE_ATTRIBUTE_NORMAL,nullptr);
    check(f!=INVALID_HANDLE_VALUE,L"Cannot create private test file.");
    DWORD n=0;
    const bool ok=WriteFile(f,data.data(),DWORD(data.size()),&n,nullptr) &&
                  n==data.size() && FlushFileBuffers(f);
    CloseHandle(f);
    check(ok && bytes(file)==data,L"Could not verify private test file.");
}

// flush_lab keeps a pre-image for every local house save while connected.
// Their ids are run ^ (high_bit + revision), starting at one. A completed
// chain must end at the exact independent home archived by Trip::joint.
uint64_t lab_backup_id(const fs::path& path) {
    const auto name=path.stem().extension().wstring();
    check(name.size()==17 && name[0]==L'.' &&
          name.find_first_not_of(L"0123456789abcdef",1)==std::wstring::npos,
          L"Unrecognized lab backup identifier.");
    return std::stoull(name.substr(1),nullptr,16);
}

void audit_lab(const fs::path& dir, const std::wstring& baseline, const Bytes& now,
               std::wostringstream& status) {
    const auto backups=dir/L"mgmp_backups";
    if (!fs::exists(backups)) {
        check(sha(now)==baseline,L"Lab changed without a settlement backup.");
        status << L"Unchanged lab copy. No settlement.\n";
        return;
    }
    plain(backups);
    std::vector<fs::path> paths;
    for (const auto& f : fs::directory_iterator(backups)) {
        plain(f.path());
        if (f.is_regular_file() && f.path().extension()==L".bak" &&
            f.path().filename().wstring().find(L"campaign01.sav.")==0)
            paths.push_back(f.path());
    }
    if (paths.empty() && sha(now)==baseline) {
        status << L"Unchanged lab copy. No settlement.\n";
        return;
    }
    check(!paths.empty(),L"Missing lab backup.");
    std::sort(paths.begin(),paths.end(),[](const fs::path& a,const fs::path& b) {
        return fs::last_write_time(a) < fs::last_write_time(b);
    });
    Bytes old=bytes(paths.front());
    check(sha(old)==baseline,L"Lab backup does not match its original.");
    namespace ex=mgmp::expedition;
    const auto slot=dir/L"campaign01.sav";
    constexpr uint64_t high=0x8000000000000000ULL;
    for (size_t i=0; i<paths.size(); ++i) {
        const uint64_t id=lab_backup_id(paths[i]);
        const uint64_t run=id^(high+1);
        Bytes home;
        if (run && ex::read_archive(slot,run,ex::Archive::Home,home)) {
            size_t revision=1;
            for (;;) {
                integrity(old);
                ex::Home checked;
                check(!ex::read_home(old,checked,true),L"Invalid lab home checkpoint.");
                old=i+1<paths.size()?bytes(paths[i+1]):now;
                if (i+1==paths.size() || lab_backup_id(paths[i+1])!=(run^(high+revision+1))) break;
                ++i;
                ++revision;
            }
            integrity(old);
            ex::Home checked;
            check(old==home && !ex::read_home(old,checked,true),
                  L"Local home backups do not match the archived departure.");
            status << L"Local house checkpoints verified: " << revision << L".\n";
            continue;
        }
        const Bytes next=i+1<paths.size()?bytes(paths[i+1]):now;
        integrity(old);
        integrity(next);
        // A modern settlement can consume equipment brought from storage.
        // Match both immutable receipts before accepting such a change.
        const bool archived=ex::read_archive(slot,id,ex::Archive::Home,home);
        if (archived) {
            Bytes approved;
            check(home==old && ex::read_archive(slot,id,ex::Archive::Approved,approved) &&
                  approved==next && !ex::check_solo(approved),L"Lab settlement receipt mismatch.");
        }
        ex::SettlementAudit audit;
        if (ex::audit_settlement(old,next,audit)) {
            // Trip::apply already audited these exact bytes with the debit
            // ledger before publishing Approved. The ledger is not part of
            // the backup, so this read-only check cannot recompute charges.
            ex::Home before,after;
            check(archived && !ex::read_home(old,before,true) && !ex::read_home(next,after,true) &&
                  before.day==after.day && before.gold<=after.gold && before.food<=after.food,
                  L"Invalid settlement changes.");
            status << L"Verified exact departure and approved settlement copies.\n";
        } else if (i+1==paths.size()) {
            status << paths.size() << L" backup(s), original verified.  Day " << audit.day
                   << L"  +" << audit.gold << L" gold  +" << audit.food << L" food\n"
                   << audit.changed.size() << L"/" << audit.cats << L" cats changed: ";
            for (const auto& cat : audit.changed)
                status << L" #" << cat.key << L" Lv" << cat.before.level << L"->" << cat.after.level
                       << (cat.after.retired()?L" retired":L"");
            status << L"\nStorage +" << audit.stored << L", trash +" << audit.overflow
                   << L". Net +" << audit.gains.size() << L" items";
            size_t count=0;
            for (const auto& item : audit.gains) {
                if (count==12) { status << L" ..."; break; }
                status << (count++%3==0?L"\n":L", ") << item.name.substr(0,26).c_str();
            }
            status << L"\n";
        }
        old=next;
    }
}

void lab(const fs::path& here, const fs::path& backup, const std::wstring& account,
         const Files& files, std::wostringstream& status) {
    std::ifstream profile(here/L"mgmp.json",std::ios::binary);
    if (!profile) return;
    const auto cfg=nlohmann::json::parse(profile,nullptr,false);
    check(cfg.is_object(),L"Invalid local mgmp.json.");
    if (!cfg.contains("debug") || !cfg["debug"].contains("test_copy") ||
        cfg["debug"]["test_copy"]!=true) return;
    const auto original=originals(backup,account,files,status);
    const auto root=here/L"mgmp-lab";
    fs::create_directory(root); plain(root);
    const auto dir=root/account;
    fs::create_directory(dir); plain(dir);
    const auto file=dir/L"campaign01.sav";
    const auto origin=dir/L"campaign01.origin.sha256";
    namespace ex=mgmp::expedition;
    const auto slot=fs::path(account)/L"saves"/L"steamcampaign01.sav";
    const auto saved=files.find(slot);
    check(saved!=files.end(),L"No slot 1 backup for this Steam user.");
    auto home_image=[&](const fs::path& archive) {
        const auto snapshot=bytes(archive/slot);
        if (archive==backup)
            check(sha(snapshot)==saved->second,L"Slot 1 backup changed during preparation.");
        ex::Home home;
        Bytes data;
        check(!ex::lab_home(snapshot,data,home),L"No usable test home in slot 1 backup.");
        integrity(data);
        check(!ex::check_solo(data),L"Cannot load this test home.");
        return data;
    };
    auto lab_origin=[&](const fs::path& folder) {
        const auto marker=folder/L"campaign01.origin.sha256";
        // Older versions could only create a lab from the first archive.
        if (!fs::exists(marker)) return sha(home_image(original));
        plain(marker);
        check(fs::file_size(marker)==64,L"Invalid lab origin hash.");
        const auto hash=bytes(marker);
        std::wstring value(hash.begin(),hash.end());
        check(value.find_first_not_of(L"0123456789abcdef")==std::wstring::npos,
              L"Invalid lab origin hash.");
        return value;
    };
    const bool fresh=!fs::exists(file);
    std::wstring baseline;
    if (fresh) {
        check(!fs::exists(origin) && !fs::exists(dir/L"mgmp_backups") &&
              !fs::exists(dir/L"mgmp_runs") && !fs::exists(dir/L"mgmp_returns"),
              L"Lab save missing in an existing test directory. Review before testing.");
        const auto data=home_image(backup);
        baseline=sha(data);
        Bytes hash;
        for (auto c : baseline) hash.push_back(static_cast<unsigned char>(c));
        create_private(origin,hash);
        create_private(file,data);
        status << L"Created private copy from current slot 1.\n";
    } else {
        // Do not silently rebase the lab when the native campaign advances.
        baseline=lab_origin(dir);
    }
    Bytes reloaded;
    check(!ex::read_slot(file,reloaded) && (!fresh || sha(reloaded)==baseline),L"Could not verify private test copy.");
    integrity(reloaded);
    check(!ex::check_solo(reloaded),L"Cannot load the private test copy.");
    ex::Home home;
    status<<L"\nLAB     "<<sha(reloaded).substr(0,12);
    if (!ex::read_home(reloaded,home))
        status<<L"    "<<home.cats.size()<<L" eligible"
              <<L"\nDay "<<home.day<<L"   Gold "<<home.gold<<L"   Food "<<home.food<<L"\n";
    else status<<L"    Unavailable for a new run.\n";
    if (!fresh) audit_lab(dir,baseline,reloaded,status);
    // Optional comparison with a previous local test build. Accept only a
    // version label, never a path, and never write in the previous folder.
    if (sha(reloaded)==baseline && cfg["debug"].contains("audit_previous")) {
        const auto version=cfg["debug"]["audit_previous"].get<std::string>();
        check(version.size()>=3 && version.size()<=14 && version.find('R')!=std::string::npos &&
              version.find_first_not_of("0123456789R")==std::string::npos,L"Invalid previous lab label.");
        auto previous=here.parent_path()/((here.filename().wstring().find(L"MGMP")==0?"MGMP":"")+version);
        plain(previous);
        previous/=L"mgmp-lab"; plain(previous);
        previous/=account; plain(previous);
        Bytes prior;
        check(!ex::read_slot(previous/L"campaign01.sav",prior),L"Could not read prior lab.");
        status << L"Previous " << version.c_str() << L"    " << sha(prior).substr(0,12) << L"\n";
        audit_lab(previous,lab_origin(previous),prior,status);
    }
}

void run(std::wostringstream& status,const fs::path& deployment={}) {
    game_closed();
    wchar_t self[MAX_PATH]{};
    const auto length=GetModuleFileNameW(nullptr,self,MAX_PATH);
    check(length && length<MAX_PATH,L"Cannot locate preflight executable.");
    const auto here=deployment.empty()?fs::path(self).parent_path():deployment;
    const auto game=installed_game();
    status << L"Game    " << sha(bytes(game)).substr(0,16)
           << L"\nDLL       " << sha(bytes(here/L"mgmp.dll")).substr(0,16)
           << L"\nLoader  " << sha(bytes(here/L"mgmp_loader.exe")).substr(0,16) << L"\n";
    DWORD user=0,size=sizeof(user);
    check(!RegGetValueW(HKEY_CURRENT_USER,L"Software\\Valve\\Steam\\ActiveProcess",
                        L"ActiveUser",RRF_RT_DWORD,nullptr,&user,&size) && user,L"No active Steam user.");
    const auto account=std::to_wstring(76561197960265728ULL+user);
    status << L"Active Steam ID    " << account << L"\n";
    const auto root=folder(FOLDERID_RoamingAppData)/L"Glaiel Games"/L"Mewgenics";
    const auto files=scan(root);
    SYSTEMTIME t{}; GetLocalTime(&t);
    wchar_t stamp[64]{};
    swprintf_s(stamp,L"%04d%02d%02d-%02d%02d%02d-%03d",t.wYear,t.wMonth,t.wDay,
               t.wHour,t.wMinute,t.wSecond,t.wMilliseconds);
    auto parent=folder(FOLDERID_LocalAppData)/L"mgmp-lab";
    fs::create_directories(parent); plain(parent);
    const auto dest=parent/stamp;
    check(fs::create_directory(dest),L"Could not create unique backup.");
    size_t databases=0;
    for (const auto& [path,hash] : files) {
        auto target=dest/path;
        fs::create_directories(target.parent_path());
        check(fs::copy_file(root/path,target),L"Copy failed.");
        const auto copy=bytes(target);
        check(sha(copy)==hash,L"Backup hash mismatch.");
        if (!_wcsicmp(path.extension().c_str(),L".sav")) {
            integrity(copy);
            ++databases;
            if (*path.begin()==account)
                status << path.filename().wstring() << L"     " << hash.substr(0,12) << L"\n";
        }
    }
    game_closed();
    check(files==scan(root),L"Saves changed during backup.");
    write_index(dest,files);
    status << L"Backup index verified (UTF-8).\n";
    lab(here,dest,account,files,status);
    game_closed();
    check(files==scan(root),L"Source files changed during preparation.");
    status << L"\nVERIFIED   " << files.size() << L" files,  " << databases
           << L" SQLite saves\n%LOCALAPPDATA%\\mgmp-lab\\" << stamp;
}
}

#ifdef MGMP_LAB_STATION
#include "mgmp_station.inl"
#else
int WINAPI wWinMain(HINSTANCE,HINSTANCE,wchar_t* args,int) {
    std::wostringstream status;
    bool ok=false;
    try { run(status); ok=true; }
    catch (const IndexError& e) {
        status << L"\nSTOP   Could not " << e.step << L" local backup index (Windows " << e.code << L").\n";
        if (e.code==ERROR_DISK_FULL || e.code==ERROR_HANDLE_DISK_FULL)
            status << L"Insufficient disk space for %LOCALAPPDATA%\\mgmp-lab.";
        else if (e.code==ERROR_ACCESS_DENIED || e.code==ERROR_WRITE_PROTECT)
            status << L"Write access denied in %LOCALAPPDATA%\\mgmp-lab.";
        else if (e.code==ERROR_SHARING_VIOLATION || e.code==ERROR_LOCK_VIOLATION)
            status << L"The index is in use. Close the other program and retry.";
        else status << L"Check %LOCALAPPDATA%\\mgmp-lab and the Windows error code.";
    }
    catch (const fs::filesystem_error& e) {
        status << L"\nSTOP   File access failed (Windows " << e.code().value() << L").";
    }
    catch (const wchar_t* msg) { status << L"\nSTOP   " << msg; }
    catch (...) { status << L"\nSTOP   File access or verification failed."; }
    if (!wcscmp(args,L"--quiet")) {
        OutputDebugStringW(ok?L"mgmp backup verified":L"mgmp backup failed");
        // Local CI may redirect stdout for a diagnostic. Keep the Steam ID
        // out of captured output. No network or extra report file.
        auto out=GetStdHandle(STD_OUTPUT_HANDLE);
        if (out && out!=INVALID_HANDLE_VALUE) {
            auto summary=status.str();
            const auto pos=summary.find(L"Active Steam ID");
            if (pos!=std::wstring::npos) summary.erase(pos,summary.find(L'\n',pos)-pos);
            int size=WideCharToMultiByte(CP_UTF8,0,summary.data(),int(summary.size()),nullptr,0,nullptr,nullptr);
            std::string text(size,'\0');
            if (size) WideCharToMultiByte(CP_UTF8,0,summary.data(),int(summary.size()),
                                          text.data(),size,nullptr,nullptr);
            DWORD n=0;
            WriteFile(out,text.data(),DWORD(text.size()),&n,nullptr);
        }
    }
    else MessageBoxW(nullptr,status.str().c_str(),ok?L"mgmp lab - verified":L"mgmp lab - STOP",
                     MB_OK | (ok?MB_ICONINFORMATION:MB_ICONWARNING) | MB_SETFOREGROUND);
    return ok?0:1;
}
#endif
