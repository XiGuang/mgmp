#include "mgmp_journal.h"
#include "mgmp_proto.h"
#include <windows.h>
#include <cwchar>
#include <cstring>

namespace mgmp::expedition {
namespace {

struct File {
    HANDLE h = INVALID_HANDLE_VALUE;
    explicit File(HANDLE value) : h(value) {}
    File(const File&) = delete;
    File& operator=(const File&) = delete;
    ~File() { if (valid()) CloseHandle(h); }
    bool valid() const { return h != INVALID_HANDLE_VALUE; }
};

bool native_name(const Path& p) {
    if (!p.is_absolute()) return false;
    const auto name = p.filename().wstring();
    const wchar_t* part = name.c_str();
    if (!_wcsnicmp(part, L"steam", 5)) part += 5;
    return wcslen(part) == 14 && !_wcsnicmp(part, L"campaign", 8) &&
           part[8] >= L'0' && part[8] <= L'9' && part[9] >= L'0' && part[9] <= L'9' &&
           !_wcsicmp(part+10, L".sav");
}

bool clean(const Path& slot) {
    for (auto suffix : {L"-journal", L"-wal", L"-shm"}) {
        auto path = slot.wstring()+suffix;
        if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES ||
            GetLastError() != ERROR_FILE_NOT_FOUND)
            return false;
    }
    return true;
}

bool read_from(const File& file, Bytes& b,DWORD min_size=512) {
    BY_HANDLE_FILE_INFORMATION info{};
    if (!file.valid() || !GetFileInformationByHandle(file.h, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) ||
        info.nNumberOfLinks != 1 || info.nFileSizeHigh || info.nFileSizeLow < min_size ||
        info.nFileSizeLow > kMaxSaveBytes) return false;
    b.resize(info.nFileSizeLow);
    DWORD got = 0;
    return ReadFile(file.h, b.data(), info.nFileSizeLow, &got, nullptr) && got == b.size();
}

bool write_new(const Path& path, const Bytes& data) {
    File f(CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                       FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!f.valid()) return false;
    DWORD written = 0;
    return WriteFile(f.h, data.data(), DWORD(data.size()), &written, nullptr) &&
           written == data.size() && FlushFileBuffers(f.h);
}

bool same(const Path& path, const Bytes& expected) {
    File f(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                       FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    Bytes b;
    return read_from(f, b) && b == expected;
}

// MoveFileEx refuses an open destination even with FILE_SHARE_DELETE.
// FileRenameInfoEx permits keeping our deny-write guard through the rename.
// The staged file was flushed before this call. No copy/delete fallback.
bool replace_guarded(const Path& from, const Path& slot, const Bytes& expected,
                     const File& original) {
    File staged(CreateFileW(from.c_str(), GENERIC_READ | DELETE, 0, nullptr, OPEN_EXISTING,
                            FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    Bytes image;
    if (!read_from(staged, image) || image != expected || !clean(slot)) return false;
    const DWORD length = DWORD(slot.native().size()*sizeof(wchar_t));
    Bytes storage(sizeof(FILE_RENAME_INFO)+length);
    auto* rename = reinterpret_cast<FILE_RENAME_INFO*>(storage.data());
    rename->Flags = FILE_RENAME_FLAG_REPLACE_IF_EXISTS | FILE_RENAME_FLAG_POSIX_SEMANTICS;
    rename->FileNameLength = length;
    std::memcpy(rename->FileName, slot.c_str(), length);
    // A sync client can itself perform an atomic rename while the original
    // handle is open. Reopen the path immediately before the swap and check
    // that the name still refers to the file we read and backed up.
    File target(CreateFileW(slot.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    BY_HANDLE_FILE_INFORMATION before{}, now{};
    if (!target.valid() || !GetFileInformationByHandle(original.h,&before) ||
        !GetFileInformationByHandle(target.h,&now) || now.nNumberOfLinks != 1 ||
        now.dwVolumeSerialNumber != before.dwVolumeSerialNumber ||
        now.nFileIndexHigh != before.nFileIndexHigh || now.nFileIndexLow != before.nFileIndexLow ||
        !clean(slot)) return false;
    return SetFileInformationByHandle(staged.h, FileRenameInfoEx, rename,
                                      DWORD(storage.size())) != FALSE;
}

constexpr const char* kBusy = "Slot busy, linked or has a pending SQLite journal. Close other copies.";
constexpr const char* kBackupFailed = "Could not verify the local backup. No slot changed.";

} // namespace

const char* read_slot(const Path& path, Bytes& bytes) {
    bytes.clear();
    if (!native_name(path)) return "Choose a native campaign slot.";
    File f(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                       OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!f.valid() && GetLastError() == ERROR_FILE_NOT_FOUND)
        return "Choose an existing campaign at home.";
    if (!clean(path) || !read_from(f, bytes)) return kBusy;
    return nullptr;
}

bool mirror_matches(const Path& slot, const char* name, const Bytes& image) {
    if (!native_name(slot) || !name || std::strlen(name) != 15 ||
        std::strncmp(name, "mx", 2) || std::strspn(name+2,"0123456789abcdef") != 9 ||
        std::strcmp(name+11,".sav")) return false;
    const auto mirror = slot.parent_path() / name;
    return clean(mirror) && same(mirror, image);
}

namespace {
bool safe_directory(const Path& root,bool create=false) {
    if (create && !CreateDirectoryW(root.c_str(),nullptr) && GetLastError()!=ERROR_ALREADY_EXISTS)
        return false;
    auto attr=GetFileAttributesW(root.c_str());
    return attr!=INVALID_FILE_ATTRIBUTES && (attr&FILE_ATTRIBUTE_DIRECTORY) &&
           !(attr&FILE_ATTRIBUTE_REPARSE_POINT);
}

Path archive_path(const Path& slot,uint64_t run,Archive kind) {
    static const wchar_t* names[]={L"home",L"launch",L"return",L"approved"};
    wchar_t file[96]{};
    swprintf_s(file,L"%016llx.%s.savbackup",(unsigned long long)run,names[size_t(kind)]);
    return slot.parent_path()/L"mgmp_returns"/file;
}

// No CREATE_ALWAYS on save-adjacent data. Publish only flushed, read-back
// verified bytes. An interrupted write cannot damage the previous manifest.
bool atomic_file(const Path& path,const Bytes& data,bool replace,DWORD min_size=512) {
    static volatile LONG serial=0;
    wchar_t suffix[80]{};
    swprintf_s(suffix,L".%x.%llx.%x.tmp",GetCurrentProcessId(),GetTickCount64(),
               unsigned(InterlockedIncrement(&serial)));
    const Path tmp=path.wstring()+suffix;
    if (!write_new(tmp,data)) return false;
    bool ok=false;
    {
        File f(CreateFileW(tmp.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                           FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
        Bytes check;
        ok=read_from(f,check,min_size) && check==data;
    }
    if (ok && MoveFileExW(tmp.c_str(),path.c_str(),MOVEFILE_WRITE_THROUGH |
                          (replace?MOVEFILE_REPLACE_EXISTING:0))) return true;
    DeleteFileW(tmp.c_str());
    return false;
}
}

bool preserve_copy(const Path& slot,uint64_t run,Archive kind,const Bytes& image) {
    if (!native_name(slot) || !run || size_t(kind)>=4 || image.size()<512 ||
        image.size()>kMaxSaveBytes) return false;
    const auto target=archive_path(slot,run,kind);
    if (!safe_directory(target.parent_path(),true)) return false;
    if (GetFileAttributesW(target.c_str())==INVALID_FILE_ATTRIBUTES)
        atomic_file(target,image,false);
    return same(target,image);
}

bool read_archive(const Path& slot,uint64_t run,Archive kind,Bytes& image) {
    if (!native_name(slot) || !run || size_t(kind)>=4) return false;
    const auto path=archive_path(slot,run,kind);
    if (!safe_directory(path.parent_path())) return false;
    File f(CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                       FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    return read_from(f,image);
}

bool applied_before(const Path& slot,uint64_t run,const Bytes& original,
                    const Bytes& result,Path& backup) {
    if (!native_name(slot) || !run || result.empty()) return false;
    const auto dir=slot.parent_path()/L"mgmp_backups";
    wchar_t suffix[32];
    swprintf_s(suffix,L".%016llx.bak",(unsigned long long)run);
    auto path=dir/(slot.filename().wstring()+suffix);
    Bytes live,approved;
    if (!safe_directory(dir) || !same(path,original) || read_slot(slot,live) || live!=result ||
        !read_archive(slot,run,Archive::Approved,approved) || approved!=result) return false;
    backup=path;
    return true;
}

namespace journal_disk {
namespace {
Path manifest(const Path& slot) {
    return slot.parent_path()/L"mgmp_runs"/(slot.filename().wstring()+L".p51");
}
Path snapshot(const Path& slot,uint64_t run,uint64_t id) {
    wchar_t name[64]{};
    swprintf_s(name,L"%016llx.%016llx.point",run,id);
    return manifest(slot).parent_path()/name;
}
}
Read read(const Path& slot,Bytes& bytes) {
    bytes.clear();
    if (!native_name(slot)) return Read::Error;
    const Path file=manifest(slot);
    if (!safe_directory(file.parent_path())) {
        if (GetFileAttributesW(file.parent_path().c_str())==INVALID_FILE_ATTRIBUTES &&
            GetLastError()==ERROR_FILE_NOT_FOUND) return Read::Missing;
        return Read::Error;
    }
    File f(CreateFileW(file.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                       FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    if (!f.valid() && GetLastError()==ERROR_FILE_NOT_FOUND) return Read::Missing;
    return read_from(f,bytes,8)?Read::Ok:Read::Error;
}
bool update(const Path& slot,uint64_t expected,const Bytes& bytes) {
    if (!native_name(slot) || bytes.size()>kMaxSaveBytes) return false;
    const Path path=manifest(slot);
    if (!safe_directory(path.parent_path(),true)) return false;
    const Path lockfile=path.wstring()+L".lock";
    File lock(CreateFileW(lockfile.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,
                          FILE_FLAG_DELETE_ON_CLOSE,nullptr));
    if (!lock.valid()) return false;
    Bytes old,check;
    const auto state=read(slot,old);
    if (expected ? (state!=Read::Ok || digest(old)!=expected) : state!=Read::Missing)
        return false;
    if (bytes.empty()) return expected && DeleteFileW(path.c_str())!=FALSE;
    return atomic_file(path,bytes,expected!=0,8) && read(slot,check)==Read::Ok && check==bytes;
}
bool store(const Path& slot,uint64_t run,uint64_t id,const Bytes& image) {
    if (!native_name(slot) || !run || !id || image.size()<512 || image.size()>kMaxSaveBytes)
        return false;
    const Path file=snapshot(slot,run,id);
    if (!safe_directory(file.parent_path())) return false;
    return same(file,image) || (atomic_file(file,image,true) && same(file,image));
}
bool load(const Path& slot,uint64_t run,uint64_t id,Bytes& image) {
    if (!native_name(slot) || !run || !id) return false;
    const Path file=snapshot(slot,run,id);
    if (!safe_directory(file.parent_path())) return false;
    File f(CreateFileW(file.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                       FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    return read_from(f,image);
}
void retire(const Path& slot,uint64_t run,uint64_t id) {
    if (!native_name(slot) || !run || !id) return;
    const Path file=snapshot(slot,run,id);
    if (safe_directory(file.parent_path())) DeleteFileW(file.c_str());
}
} // namespace journal_disk

bool stage_mirror(const Path& slot, uint64_t run, const Bytes& image, char (&name)[16]) {
    if (!native_name(slot) || !run || image.size() < 512 || image.size() > kMaxSaveBytes)
        return false;
    char temp[16];
    const auto id = (run ^ (uint64_t(GetCurrentProcessId()) * 0x9e3779b1u)) & 0xfffffffffULL;
    sprintf_s(temp, "mx%09llx.sav", (unsigned long long)id);
    const auto mirror = slot.parent_path() / temp;
    if (!clean(mirror) || !write_new(mirror, image) || !mirror_matches(slot, temp, image))
        return false;
    strcpy_s(name, temp);
    return true;
}

const char* apply_result(const Path& slot, uint64_t run, const Bytes& expected,
                         const Result& result, Path& backup) {
    if (!native_name(slot) || !run || expected.size() < 512 || expected.size() > kMaxSaveBytes ||
        result.updated.size() < 512 || result.updated.size() > kMaxSaveBytes)
        return "No verified local result is available.";
    const Path dir = slot.parent_path() / L"mgmp_backups";
    if (!CreateDirectoryW(dir.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS)
        return kBackupFailed;
    const auto attr = GetFileAttributesW(dir.c_str());
    if (!(attr & FILE_ATTRIBUTE_DIRECTORY) || (attr & FILE_ATTRIBUTE_REPARSE_POINT))
        return kBackupFailed;
    // Serialize two local instances. The OS removes this lock even on a crash.
    File lock(CreateFileW((dir / L"settlement.lock").c_str(), GENERIC_WRITE, 0, nullptr,
                          CREATE_NEW, FILE_FLAG_DELETE_ON_CLOSE, nullptr));
    if (!lock.valid()) return kBusy;
    wchar_t suffix[32];
    swprintf_s(suffix, L".%016llx", (unsigned long long)run);
    const auto stem = slot.filename().wstring() + suffix;
    backup = dir / (stem + L".bak");
    // Deny writers all the way through the atomic same-volume rename.
    File guard(CreateFileW(slot.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    Bytes current;
    if (!clean(slot) || !read_from(guard, current)) return kBusy;
    if (current == result.updated && same(backup, expected)) return nullptr; // replay
    if (current != expected)
        return "Local slot changed since departure. Nothing was overwritten.";
    if (!write_new(backup, expected) && GetLastError() != ERROR_FILE_EXISTS) return kBackupFailed;
    if (!same(backup, expected)) return kBackupFailed;

    const Path staged = dir / (stem + L".tmp");
    if (!write_new(staged, result.updated) && GetLastError() != ERROR_FILE_EXISTS)
        return "Could not stage the result. Original and backup preserved.";
    if (!replace_guarded(staged, slot, result.updated, guard))
        return "Could not replace the slot. Check its backup and retry.";
    return nullptr;
}

} // namespace mgmp::expedition
