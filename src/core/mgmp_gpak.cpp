// mgmp_gpak.cpp -- see mgmp_gpak.h for the format and why this reads the
// shipped archive instead of embedding a copy of the art.
#include "mgmp_gpak.h"

#include "mgmp_log.h"

#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace mgmp {
namespace {

// A 5 GB archive means 64-bit offsets, even though every field in the index is
// 32-bit: the offsets are a running SUM of u32 sizes and overflow long before
// the end of the file.
constexpr uint64_t kMaxEntrySize = 64u * 1024u * 1024u;   // no cursor is bigger
constexpr uint32_t kMaxEntries   = 1u << 20;              // 19900 in this build
constexpr uint16_t kMaxNameLen   = 1024;

// resources.gpak sits beside the game executable, which is where GPak looks.
bool archive_path(wchar_t* out,size_t cap) {
    const DWORD n=GetModuleFileNameW(nullptr,out,DWORD(cap));
    if (!n || n>=cap) return false;
    auto slash=wcsrchr(out,L'\\');
    if (!slash || size_t(slash+1-out)+sizeof(L"resources.gpak")/sizeof(wchar_t)>cap) return false;
    return wcscpy_s(slash+1,cap-(slash+1-out),L"resources.gpak")==0;
}
} // namespace

GpakReader::GpakReader(const wchar_t* path,const char* only) {
    wchar_t local[MAX_PATH*2]{};
    if (!path) {
        if (!archive_path(local,sizeof(local)/sizeof(*local))) return;
        path=local;
    }
    FILE* f=nullptr;
    if (_wfopen_s(&f,path,L"rb")!=0 || !f) {
        log_line("GPAK","!! cannot open resources.gpak");
        return;
    }
    file_.reset(f);
    uint32_t count=0;
    if (fread(&count,4,1,f)!=1 || count==0 || count>kMaxEntries) return;
    uint64_t offset=0;
    char entry[kMaxNameLen+1];
    for (uint32_t i=0;i<count;++i) {
        uint16_t len=0;
        uint32_t size=0;
        if (fread(&len,2,1,f)!=1 || !len || len>kMaxNameLen ||
            fread(entry,1,len,f)!=len || fread(&size,4,1,f)!=1) return;
        entry[len]=0;
        if (only ? strcmp(entry,only)==0 : strncmp(entry,"data/",5)==0)
            index_.emplace(std::string(entry,len),Entry{offset,size});
        offset+=size;
    }
    // Nothing can be read until the entire index and payload are accounted
    // for. A partial walk would interpret index bytes as the first entries.
    const int64_t base=_ftelli64(f);
    if (base<0 || _fseeki64(f,0,SEEK_END)!=0 || _ftelli64(f)<base+int64_t(offset)) return;
    base_=base;
}

uint32_t GpakReader::seek(const std::string& name) {
    if (base_<0) return 0;
    const auto it=index_.find(name);
    if (it==index_.end() || it->second.size>kMaxEntrySize || !it->second.size) return 0;
    if (_fseeki64(file_.get(),base_+int64_t(it->second.offset),SEEK_SET)!=0) return 0;
    return it->second.size;
}

std::string GpakReader::text(const std::string& name) {
    const auto n=seek(name);
    if (!n) return {};
    std::string s(n,'\0');
    if (fread(s.data(),1,n,file_.get())!=n) return {};
    return s;
}

bool gpak_read(const char* name,uint8_t** out,uint32_t* out_size) {
    *out=nullptr;
    *out_size=0;
    if (!name) return false;
    GpakReader reader(nullptr,name);
    const auto n=reader.seek(name);
    if (!n) {
        log_line("GPAK","!! cannot locate '%s' in archive",name);
        return false;
    }
    auto* buf=static_cast<uint8_t*>(malloc(n));
    if (!buf) return false;
    if (fread(buf,1,n,reader.file_.get())!=n) {
        log_line("GPAK","!! short read on '%s'",name);
        free(buf);
        return false;
    }
    *out=buf;
    *out_size=n;
    return true;
}
} // namespace mgmp
