#pragma once
#include "mgmp_update.h"
#include <functional>
#include <map>
#include <string>

namespace station_update {
namespace fs=std::filesystem;
constexpr size_t max_archive=32*1024*1024;
constexpr size_t max_index=8192;
constexpr char marker[]="station-installed.json";
constexpr char index_path[]="test/p57-live-inspect/tests/kits/p57-r1-lab.json";
struct File {
    size_t offset,length,size;
    std::string hash;
};
struct Index {
    uint32_t serial;
    std::string commit, envelope;
    mgmp_update::Release package;
    std::map<std::string,File> files;
    File launcher{};
};
using Fetch=std::function<std::string(const std::string&,size_t)>;
using Guard=std::function<bool()>;
std::string fetch(const std::string& path,size_t limit);
Index provision(const fs::path& fresh,uint32_t current,uint32_t requested,
                const std::string& public_key,const Fetch& load,const Guard& idle);
Index parse(const std::string& bytes,const std::string& public_key);
bool verified(const fs::path& root,const Index& index);
enum class Outcome { Current, Available, Installed, Enrolled };
Outcome refresh(const fs::path& root,const Index& next,const std::string& public_key,
                bool check_only,const Fetch& fetch,const Guard& idle);
Index local(const fs::path& root,const std::string& public_key);
void require(bool condition,const char* message);
} // namespace station_update
