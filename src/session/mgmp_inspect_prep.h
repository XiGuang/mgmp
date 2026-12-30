#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace mgmp::inspect::prep {
// The native references are frame-local. Never retain them across an update,
// serialize them or accept one from an observer or command client.
struct Entry {
    const void* box=nullptr;
    int64_t cat=-1,item=0;
    std::string job;
};
struct Button {
    const void* button=nullptr;
    const char* kind=nullptr;
    int entry=-1;
    const char* blocked=nullptr;
    const char* trigger="unknown";
    bool on_press=false;
};
struct View {
    bool classes=false;
    const void *scene=nullptr,*screen=nullptr,*selector=nullptr;
    int64_t cat=0,selected=0;
    int32_t index=0;
    unsigned count=0;
    const void* director=nullptr;
    std::vector<int64_t> roster;
    std::vector<Entry> entries;
    std::vector<Button> buttons;
};
bool candidate(const void* button,const char* kind);
const char* sample(bool classes,View& out);
} // namespace mgmp::inspect::prep
