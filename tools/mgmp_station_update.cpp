// The test channel shares only the release verifier, never its trust anchor,
// network paths or installer. Signed deflate ranges are read from memory.
// No archive path is interpreted, no script or unpacker is run.
#include "mgmp_station_update.h"
#include "json.hpp"
#include <windows.h>
#include <bcrypt.h>
#include <fstream>
#include <vector>
#include <stdexcept>
#include <string_view>
#define STBI_ONLY_ZLIB
#define STBI_SUPPORT_ZLIB
#define STBI_NO_STDIO
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

namespace station_update {
void require(bool condition,const char* message) {
    if (!condition) throw std::runtime_error(message);
}

namespace {
using Json=nlohmann::json;
constexpr char channel[]="XiGuang/mgmp/test/p57-live-inspect/station-v1";
constexpr char profile[]="f31b6dc0d15d6ca4aff4467780a5e77631b6da80618816614debdbaf01903fc9";
constexpr const char* members[]={"LICENSE","README.txt","SHA256SUMS.txt","mgmp.dll","mgmp.json",
                                "mgmp_loader.exe","mgmp_preflight.exe","mgmp_station.exe","mgmp_test.exe"};
bool hex(const std::string& value,size_t count) {
    return value.size()==count && value.find_first_not_of("0123456789abcdef")==value.npos;
}
size_t number(const Json& obj,const char* key,size_t limit) {
    const auto& value=obj.at(key);
    require(value.is_number_unsigned() && value>0 && value<=limit,"invalid_size_or_serial");
    return value.get<size_t>();
}
bool exists_plain(const fs::path& p,bool directory=false) {
    const DWORD a=GetFileAttributesW(p.c_str());
    if (a==INVALID_FILE_ATTRIBUTES) {
        require(GetLastError()==ERROR_FILE_NOT_FOUND,"file_inaccessible");
        return false;
    }
    require(!(a&FILE_ATTRIBUTE_REPARSE_POINT) && bool(a&FILE_ATTRIBUTE_DIRECTORY)==directory &&
            (directory || (fs::is_regular_file(p) && fs::hard_link_count(p)==1)), "unsafe_path");
    return true;
}
std::string bytes(const fs::path& p,size_t limit) {
    require(exists_plain(p),"missing_file");
    const auto n=fs::file_size(p);
    require(n && n<=limit,"wrong_file_size");
    std::string data(size_t(n),0);
    std::ifstream in(p,std::ios::binary);
    require(in.read(data.data(),n) && in.peek()==std::char_traits<char>::eof(),"read_failed");
    return data;
}
void write_new(const fs::path& path,const std::string& data) {
    HANDLE h=CreateFileW(path.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
    require(h!=INVALID_HANDLE_VALUE,"create_failed");
    DWORD size=0;
    const bool ok=WriteFile(h,data.data(),DWORD(data.size()),&size,nullptr) &&
        size==data.size() && FlushFileBuffers(h);
    CloseHandle(h);
    require(ok,"write_failed");
}
void match(const File& member,const std::string& data) {
    mgmp_update::verify({"P57-R1",member.hash,member.size},data);
}
void directory(const fs::path& root,const Index& index) {
    require(root.is_absolute() && exists_plain(root,true) && fs::canonical(root)==root &&
            !exists_plain(root/"mgmp-update.enabled"),"wrong_test_folder");
    for (auto name:members) require(exists_plain(root/name),"incomplete_test_kit");
    // This is an exact test profile, independent of the publisher's manifest.
    // Never create, migrate or reset a user's edited configuration.
    match(index.files.at("mgmp.json"),bytes(root/"mgmp.json",4096));
}
std::string unpack(const std::string& archive,const File& member) {
    std::string data(member.size,0);
    const auto n=stbi_zlib_decode_noheader_buffer(data.data(),int(member.size),
                  archive.data()+member.offset,int(member.length));
    require(n==int(member.size),"invalid_compressed_member");
    match(member,data);
    return data;
}
} // namespace

Index parse(const std::string& bytes,const std::string& public_key) {
    require(bytes.size()<=max_index,"oversized_index");
    auto r=mgmp_update::parse(bytes,true,public_key);
    const auto envelope=Json::parse(bytes);
    require(envelope.is_object() && envelope.size()==2,"invalid_envelope");
    const Json doc=Json::parse(envelope.at("payload").get<std::string>());
    require(doc.size()==7 && doc.at("channel")==channel && r.tag=="P57-R1" &&
            doc.at("lab").size()==2 && number(doc.at("lab"),"size",max_archive)==r.size,"wrong_test_channel");
    auto serial=uint32_t(number(doc,"serial",INT32_MAX));
    auto commit=doc.at("commit").get<std::string>();
    const auto& files=doc.at("files");
    require(hex(commit,40) && files.is_object() && files.size()==std::size(members),"invalid_members");
    Index result{serial,commit,bytes,r,{}};
    size_t end=0,total=0;
    for (auto name:members) {
        const auto& row=files.at(name);
        File f{number(row,"offset",r.size),number(row,"length",r.size),
               number(row,"size",max_archive),row.at("sha256").get<std::string>()};
        total+=f.size;
        require(row.size()==4 && hex(f.hash,64) && total<=max_archive &&
                f.offset>=end && f.length<=r.size-f.offset,"invalid_member");
        end=f.offset+f.length;
        result.files.emplace(name,f);
    }
    require(result.files.at("mgmp.json").hash==profile,"unexpected_profile");
    // The initial launcher is the local trust anchor. It is never replaced.
    result.launcher=result.files.at("mgmp_test.exe");
    result.files.erase("mgmp_test.exe");
    return result;
}

Index local(const fs::path& root,const std::string& public_key) {
    return parse(bytes(root/marker,max_index),public_key);
}
bool verified(const fs::path& root,const Index& index) {
    directory(root,index);
    try {
        for (auto& [name,file]:index.files) match(file,bytes(root/name,max_archive));
        return true;
    } catch (const std::exception&) { return false; }
}

// Never patch the directory of a running supervisor. A newer signed kit is
// staged into a NEW directory between verified, fully closed game processes.
// A failed or incomplete stage is not reused, and has no installation receipt.
Index provision(const fs::path& fresh,uint32_t current,uint32_t requested,
                const std::string& public_key,const Fetch& load,const Guard& idle) {
    require(idle() && current && requested>current && requested<=INT32_MAX,"bad_update_request");
    require(fresh.is_absolute() && exists_plain(fresh.parent_path(),true) &&
            fs::canonical(fresh.parent_path())==fresh.parent_path() &&
            !exists_plain(fresh,true),"invalid_cycle_directory");
    auto next=parse(load(index_path,max_index),public_key);
    require(next.serial==requested,"wrong_cycle_serial");
    const auto archive=load(next.commit+"/tests/kits/p57-r1-lab.zip",next.package.size);
    mgmp_update::verify(next.package,archive);
    require(idle() && fs::create_directory(fresh),"cycle_stage_unavailable");
    for (auto name:members) {
        const File& m=std::string_view(name)=="mgmp_test.exe"?next.launcher:next.files.at(name);
        auto data=unpack(archive,m);
        match(m,data);
        require(idle() && exists_plain(fresh,true),"cycle_stage_interrupted");
        write_new(fresh/name,data);
    }
    require(idle() && verified(fresh,next),"cycle_image_changed");
    match(next.launcher,bytes(fresh/"mgmp_test.exe",max_archive));
    write_new(fresh/marker,next.envelope);
    require(local(fresh,public_key).envelope==next.envelope,"bad_cycle_receipt");
    return next;
}

Outcome refresh(const fs::path& root,const Index& next,const std::string& public_key,
                bool check_only,const Fetch& fetch,const Guard& idle) {
    require(idle(),"close_game_and_station");
    directory(root,next);
    const bool enrolled=exists_plain(root/marker);
    if (enrolled) {
        const auto old=local(root,public_key);
        require(next.serial>old.serial || next.envelope==old.envelope,"stale_or_conflicting_index");
    }
    const bool same=verified(root,next);
    if (check_only) return same?Outcome::Current:Outcome::Available;
    if (same && enrolled && local(root,public_key).serial==next.serial) return Outcome::Current;
    std::string archive;
    if (!same) {
        archive=fetch(next.commit+"/tests/kits/p57-r1-lab.zip",next.package.size);
        mgmp_update::verify(next.package,archive);
    }
    require(idle(),"close_game_and_station");
    // Stage beside the station so all replacements are same-volume. The
    // backup contains only distribution files and the last signed receipt.
    const auto stage=root/("station-update-"+std::to_string(next.serial)+"-"+
        std::to_string(GetCurrentProcessId())+"-"+std::to_string(GetTickCount64()));
    const auto fresh=stage/"new",old=stage/"previous";
    require(fs::create_directory(stage) && fs::create_directory(fresh) && fs::create_directory(old),
            "staging_unavailable");
    std::vector<std::string> change;
    if (!same) for (const auto& [name,file]:next.files) {
        if (name=="mgmp.json") continue;
        write_new(fresh/name,unpack(archive,file));
        match(file,bytes(fresh/name,max_archive));
        change.push_back(name);
    }
    write_new(fresh/marker,next.envelope);
    change.emplace_back(marker);
    directory(root,next);
    for (const auto& name:change) {
        if (exists_plain(root/name))
            require(CopyFileW((root/name).c_str(),(old/name).c_str(),TRUE)!=0,"backup_failed");
    }
    size_t replaced=0;
    try {
        for (const auto& name:change) {
            require(idle(),"close_game_and_station");
            require(MoveFileExW((fresh/name).c_str(),(root/name).c_str(),
                                MOVEFILE_WRITE_THROUGH|MOVEFILE_REPLACE_EXISTING)!=0,"replace_failed");
            ++replaced;
        }
        require(verified(root,next) && local(root,public_key).envelope==next.envelope,"verify_failed");
    } catch (...) {
        bool restored=true;
        while (replaced) {
            const auto& name=change[--replaced];
            if (name==marker && !enrolled)
                restored&=DeleteFileW((root/name).c_str())!=FALSE;
            else
                restored&=CopyFileW((old/name).c_str(),(root/name).c_str(),FALSE)!=FALSE;
        }
        require(restored,"restore_failed_keep_previous");
        throw;
    }
    return same?Outcome::Enrolled:Outcome::Installed;
}
} // namespace station_update
