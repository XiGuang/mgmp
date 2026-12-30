#pragma once
#include <filesystem>
#include <string>

namespace mgmp_update {
enum class Mode { Startup, Check, Manual };
// Only Startup can return -1 to continue the normal launch.
int run(const std::filesystem::path& root,Mode mode);
struct Release {
    std::string tag,hash;
    size_t size;
};
unsigned version(const std::string& tag);
Release parse(const std::string& manifest,bool lab,const std::string& public_key);
void verify(const Release& release,const std::string& bytes);
void install(const std::filesystem::path& root,const std::filesystem::path& stage,
             const Release& release,const std::string& bytes);
}
