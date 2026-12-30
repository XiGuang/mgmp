// Offline two-player recovery. No networking, no injection, no replacement
// of any campaign. Inputs are read-only. Only a new second slot can be added.
#include "mgmp_recovery.h"
#include "json.hpp"
#include <windows.h>
#include <bcrypt.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <sstream>
#include <stdexcept>

namespace {
using namespace mgmp::expedition;
namespace fs=std::filesystem;
using Json=nlohmann::json;
using Text=std::string;
constexpr auto kSlot=L"steamcampaign02.sav";
constexpr auto kBase=L"steamcampaign01.sav";
constexpr auto kCaption=L"MGMP · 双人冒险补结算 R1";
void ensure(bool ok,const char* reason) { if (!ok) throw std::runtime_error(reason); }
void valid(const char* e) { if (e) throw std::runtime_error(e); }
std::wstring wide(const Text& s) {
    const auto n=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,s.c_str(),-1,nullptr,0);
    if (n<=0) return L"数据错误";
    std::wstring w(size_t(n),0);
    MultiByteToWideChar(CP_UTF8,0,s.c_str(),-1,w.data(),n);
    w.pop_back();return w;
}
struct File {
    HANDLE h;
    explicit File(HANDLE handle):h(handle){}
    File(const File&)=delete;
    ~File(){ if (h!=INVALID_HANDLE_VALUE) CloseHandle(h); }
};
void ordinary(const Path& path) {
    auto a=GetFileAttributesW(path.c_str());
    ensure(a!=INVALID_FILE_ATTRIBUTES && !(a&FILE_ATTRIBUTE_REPARSE_POINT),"路径不可用或含有链接。");
}
void absent(const Path& path) {
    auto a=GetFileAttributesW(path.c_str());
    ensure(a==INVALID_FILE_ATTRIBUTES && GetLastError()==ERROR_FILE_NOT_FOUND,
           "目标已存在或无法确认它为空。不会覆盖任何文件。");
}
void clean(const Path& p) {
    for (const auto* ext:{L"-journal",L"-wal",L"-shm"}) absent(p.wstring()+ext);
}
Bytes read_bytes(const Path& path,DWORD limit=mgmp::kMaxSaveBytes) {
    File f(CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                       FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    BY_HANDLE_FILE_INFORMATION st{};
    ensure(f.h!=INVALID_HANDLE_VALUE && GetFileInformationByHandle(f.h,&st) &&
           !(st.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)) &&
           !st.nFileSizeHigh && st.nFileSizeLow>0 && st.nFileSizeLow<=limit,"无法读取输入文件或文件长度异常。");
    Bytes data(st.nFileSizeLow);
    DWORD n=0;
    ensure(ReadFile(f.h,data.data(),st.nFileSizeLow,&n,nullptr) && n==data.size(),"读取不完整。");
    return data;
}
Bytes image(const Path& path) {
    clean(path);auto data=read_bytes(path);clean(path);return data;
}
Bytes slot(const Path& p) {
    Bytes bytes;valid(read_slot(fs::absolute(p),bytes));return bytes;
}
Text sha(const Bytes& data) {
    BYTE hash[32];
    ensure(BCryptHash(BCRYPT_SHA256_ALG_HANDLE,nullptr,0,const_cast<BYTE*>(data.data()),
           ULONG(data.size()),hash,32)==0,"无法计算文件摘要。");
    Text out;
    for (auto b:hash) {
        out+="0123456789abcdef"[b>>4];out+="0123456789abcdef"[b&15];
    }
    return out;
}
void put(const Path& p,const Bytes& b) {
    {
        File f(CreateFileW(p.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr));
        DWORD n=0;
        ensure(f.h!=INVALID_HANDLE_VALUE && WriteFile(f.h,b.data(),DWORD(b.size()),&n,nullptr) &&
               n==b.size() && FlushFileBuffers(f.h),"无法新建输出文件。已有文件不会被替换。");
    }
    ensure(read_bytes(p,32u<<20)==b,"文件回读不一致。");
}
void put_text(const Path& p,const Text& text) { put(p,Bytes(text.begin(),text.end())); }
void create(const Path& p) {
    ensure(fs::create_directory(p),"输出文件夹已存在。请使用新的目录。");ordinary(p);
}
struct Trace {
    unsigned long long hash=0,seed=0;
    unsigned coins=0,food=0;
};
Trace parse_log(const Bytes& raw,bool guest) {
    Trace t;
    bool cancelled=false,success=false,arrived=false;
    unsigned home_count=0;
    std::istringstream stream(Text(raw.begin(),raw.end()));
    for (Text line;std::getline(stream,line);) {
        ensure(line.size()<65536,"日志行过长。");
        if (line.find("EXPEDITION ")!=Text::npos) {
            ensure(line.find("Saved once")==Text::npos && line.find("saved once")==Text::npos &&
                   line.find("Saved locally")==Text::npos && line.find("Return verified")==Text::npos,
                   "已有结算或批准记录，禁止重复补发。");
            if (line.find(guest?"Partner cancelled. Original preserved.":"Timed out waiting for the same checkpoint. Original preserved.")!=Text::npos)
                cancelled=arrived;
        }
        if (line.find("INVSYNC")!=Text::npos) {
            auto index=line.find(guest?"<- inventory ":"-> inventory ");
            if (index==Text::npos) continue;
            auto values=line.find(guest?"3/3 buckets applied, ":"(backpack/storage/trash), ",index);
            ensure(values!=Text::npos && line.find("INCOMPLETE")==Text::npos,"背包记录不完整。");
            values=line.find(", ",values)+2;
            unsigned boxes=1;
            ensure(sscanf_s(line.c_str()+index+13,"%llx:",&t.hash)==1 && t.hash &&
                sscanf_s(line.c_str()+values,"%u coins %u food %u boxes",&t.coins,&t.food,&boxes)==3 &&
                !boxes && t.coins<1000000 && t.food<1000000,"无法核验回家背包。");
        }
        auto marker=line.find("(home) seed0=");
        if (line.find("FOLLOW")!=Text::npos && marker!=Text::npos) {
            ++home_count;
            ensure(sscanf_s(line.c_str()+marker+13,"%llx",&t.seed)==1 && t.seed,"未找到住宅节点。");
            arrived=true;
        }
        if (arrived && line.find("ReturnToHouseSuccess")!=Text::npos) success=true;
    }
    ensure(home_count==1 && t.hash && cancelled && (guest || success),"需要相同对局的成功返程和取消记录。");
    return t;
}
struct Inputs {
    Bytes host,guest,departure,late,returned;
    Trace trace;
};
Inputs load(const Path& folder) {
    Inputs i;
    i.host=image(folder/L"host.sav");i.guest=image(folder/L"guest.sav");
    i.departure=image(folder/L"departure.sav");i.late=image(folder/L"late.sav");
    i.returned=image(folder/L"return.sav");
    auto h=parse_log(read_bytes(folder/L"host.log",64u<<20),false);
    auto g=parse_log(read_bytes(folder/L"guest.log",64u<<20),true);
    ensure(h.hash==g.hash && h.seed==g.seed && h.coins==g.coins && h.food==g.food,
           "两份日志的返程节点或背包不一致。");
    i.trace=h;return i;
}
Json receipt(const Bytes& old,const Bytes& now,bool guest) {
    SettlementAudit a;bool bird=false;
    valid(audit_recovery(old,now,a,bird));
    Json data={{"format",1},{"role",guest?"guest":"host"},{"day",a.day},{"gold",a.gold},{"food",a.food},
        {"source_sha256",sha(old)},{"result_sha256",sha(now)},{"stored",a.stored},{"overflow",a.overflow},
        {"bonus_bird",bird},{"progress",a.permanent.entries},{"cats",Json::array()},{"items",Json::array()}};
    for (const auto& c:a.changed)
        data["cats"].push_back({{"key",c.key},{"name",c.after.name},{"class",c.after.job},{"level",c.after.level}});
    for (const auto& item:a.gains) data["items"].push_back(item.name);
    return data;
}
Text summary(const Json& j) {
    std::ostringstream s;
    s<<(j.at("role")=="host"?"房主":"客机")<<" · 第 "<<j.at("day")<<" 天   金币 +"<<j.at("gold")
     <<"   食物 +"<<j.at("food")<<"\r\n";
    for (const auto& c:j.at("cats"))
        s<<"  #"<<c.at("key")<<" "<<c.at("name").get<Text>()<<"   "<<c.at("class").get<Text>()
         <<" Lv."<<c.at("level")<<"   已退役\r\n";
    s<<"新增物品  ";
    for (const auto& n:j.at("items")) s<<n.get<Text>()<<"  ";
    s<<"\r\n";
    if (j.at("overflow")!=0)
        s<<"仓库空间不足。请先从垃圾箱取出 "<<j.at("overflow")<<" 件新物品，取出前不要结束当天！\r\n";
    s<<"章节、解锁等记录共 "<<j.at("progress").size()<<" 项。未识别的 NPC 和个人任务保持原样。\r\n";
    if (j.at("bonus_bird")==true) s<<"本次冒险额外击杀鸟类计数 +1。\r\n";
    return s.str();
}
void recover(const Path& input,const Path* destination) {
    const auto i=load(input);
    Recovery r;
    valid(recover_adventure(i.host,i.guest,i.departure,i.late,i.returned,i.trace.coins,i.trace.food,r));
    Json reports[2];
    for (int side=0;side<2;++side) {
        const auto& original=side?i.guest:i.host;
        reports[side]=receipt(original,r.sides[side].updated,side!=0);
        std::printf("%s",summary(reports[side]).c_str());
    }
    std::printf("Partial journal merge host=%d guest=%d. Feeding adjustment %u. Both outputs audited.\n",
                r.sides[0].permanent.partial,r.sides[1].permanent.partial,r.overnight_food);
    if (!destination) return;
    create(*destination);
    for (int side=0;side<2;++side) {
        const auto folder=*destination/(side?L"guest":L"host");
        create(folder);
        const auto& j=reports[side];
        put(folder/kSlot,r.sides[side].updated);
        put_text(folder/L"recovery.json",j.dump(2)+"\n");
        Text help="\xef\xbb\xbf";
        help+="MGMP · 独立补结算存档\r\n\r\n"+summary(j);
        help+="\r\n1. 先退出游戏，保持本人 Steam 账号登录。完整解压文件夹。\r\n"
              "2. 双击 mgmp_recover.exe，核对摘要并确认。工具只会新增空的 2 号位，1 号位必须和提交的原档完全一致。"
              "如果已经有 2 号位或原档发生变化，工具会停止。不要手动覆盖任何存档。\r\n"
              "3. 启动原版游戏，选择 2 号位查看。在 MGMP 测试模式下看不到这个槽位。"
              "如有云冲突请先退出并保留两份本地文件。原来的 1 号档可照常使用。\r\n"
              "4. 这是从本局最后一份战斗备份和过夜后的临时住宅恢复的副本。"
              "物品按最后的穿戴记录核对，金币与食物取回家前双方一致的日志。未还原原生界面的操作。\r\n"
              "5. 存档及清单属于私人数据，请勿公开分享。\r\n\r\n本机进度清单\r\n";
        for (const auto& e:j.at("progress")) help+="  "+e.get<Text>()+"\r\n";
        put_text(folder/L"恢复说明.txt",help);
    }
}

struct Bundle {
    Bytes original,restored;
    Json report;
};
Bundle check_package(const Path& base,const Path& dir) {
    Bundle b;
    b.original=slot(base);
    b.restored=slot(dir/kSlot);
    const auto data=read_bytes(dir/L"recovery.json",128*1024);
    const auto j=Json::parse(data.begin(),data.end(),nullptr,false);
    ensure(j.is_object() && j.contains("source_sha256") && j.contains("result_sha256") &&
           j.contains("role") && j.at("result_sha256")==sha(b.restored),"补结算文件损坏或缺失，请重新解压。");
    ensure(j.at("source_sha256")==sha(b.original),"本机 1 号档与提交的原档不同，请先核对账号和进度。");
    b.report=receipt(b.original,b.restored,j.at("role")=="guest");
    ensure(j==b.report,"补结算审核结果不一致。");
    return b;
}
Path system_path(REFKNOWNFOLDERID id) {
    PWSTR data=nullptr;
    ensure(SUCCEEDED(SHGetKnownFolderPath(id,0,nullptr,&data)),"无法读取本机用户目录。");
    Path p(data);CoTaskMemFree(data);
    return p;
}
Path account_dir() {
    DWORD user=0,n=sizeof(user);
    ensure(RegGetValueW(HKEY_CURRENT_USER,L"Software\\Valve\\Steam\\ActiveProcess",L"ActiveUser",
             RRF_RT_REG_DWORD,nullptr,&user,&n)==ERROR_SUCCESS && user,"请先登录本人的 Steam 账号。");
    const auto root=system_path(FOLDERID_RoamingAppData)/L"Glaiel Games"/L"Mewgenics";
    auto active=root/std::to_wstring(76561197960265728ULL+user);
    ordinary(root);ordinary(active);ordinary(active/L"saves");
    return active/L"saves";
}
void closed() {
    File processes(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0));
    PROCESSENTRY32W p{sizeof(p)};
    ensure(processes.h!=INVALID_HANDLE_VALUE && Process32FirstW(processes.h,&p),"无法检查游戏是否已退出。");
    do {
        ensure(_wcsicmp(p.szExeFile,L"Mewgenics.exe")!=0,"请先完全退出 Mewgenics。");
    } while (Process32NextW(processes.h,&p));
    ensure(GetLastError()==ERROR_NO_MORE_FILES,"无法确认游戏是否已退出。");
}
void check_empty(const Path& saves) {
    ordinary(saves);
    for (auto name:{kSlot,L"campaign02.sav"}) {
        auto p=saves/name;absent(p);clean(p);
    }
}
// All writes use CREATE_NEW. A failed rename leaves at most a staging file
// with a .tmp suffix, never a partial .sav. No code path replaces a slot.
template<class VerifyEnvironment>
void install(const Bundle& b,const Path& saves,const Path& backups,VerifyEnvironment verify_environment) {
    verify_environment();check_empty(saves);
    auto base=saves/kBase;
    File guard(CreateFileW(base.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                           FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    ensure(guard.h!=INVALID_HANDLE_VALUE && slot(base)==b.original,"原档被占用或发生了变化。");
    ensure(sha(b.restored)==b.report.at("result_sha256") && sha(b.original)==b.report.at("source_sha256"),
           "回读摘要不一致。");
    fs::create_directories(backups);ordinary(backups);
    // A collision test and its retry can occur inside one Windows timer tick.
    static volatile LONG attempt=0;
    const auto unique=std::to_string(GetCurrentProcessId())+"-"+std::to_string(GetTickCount64())+
                      "-"+std::to_string(InterlockedIncrement(&attempt));
    const auto folder=backups/fs::path(sha(b.original).substr(0,16)+"-"+unique);
    create(folder);put(folder/kBase,b.original);
    ensure(slot(folder/kBase)==b.original,"备份校验失败。");
    const auto staged=saves/("mgmp-slot2-"+unique+".tmp");
    put(staged,b.restored);
    verify_environment();check_empty(saves);
    ensure(slot(base)==b.original && read_bytes(staged)==b.restored,"写入前复核失败。");
    ensure(MoveFileExW(staged.c_str(),(saves/kSlot).c_str(),MOVEFILE_WRITE_THROUGH)!=0,
           "无法新增空的 2 号位。请核对目录权限和槽位。");
    ensure(slot(base)==b.original && slot(saves/kSlot)==b.restored,"2 号位已创建，但回读异常。请勿继续游戏。");
}
void install_account(const Path& dir,bool prompt,bool dry) {
    closed();
    const auto saves=account_dir();
    check_empty(saves);
    const auto b=check_package(saves/kBase,dir);
    auto question=summary(b.report);
    std::printf("%s",question.c_str());
    if (dry) { std::puts("Verified. Slot 2 is empty. No writes.");return; }
    question+="\r\n已核对本机 1 号原档。要备份它并把恢复副本放入空的 2 号位吗？\r\n1 号存档保持原样。";
    if (prompt && MessageBoxW(nullptr,wide(question).c_str(),kCaption,MB_ICONQUESTION|MB_YESNO|MB_DEFBUTTON2)!=IDYES)
        return;
    install(b,saves,system_path(FOLDERID_LocalAppData)/L"mgmp-lab"/L"recovery",[&] {
        closed();
        ensure(account_dir()==saves,"当前账号已改变。");
    });
    std::puts("Slot 2 verified. Slot 1 unchanged. Backup verified.");
    if (prompt) MessageBoxW(nullptr,L"已新增并核对 2 号档，1 号档未变。请启动原版游戏查看 2 号位，先处理垃圾箱内的新物品。",kCaption,MB_ICONINFORMATION);
}
} // namespace
#ifndef MGMP_RECOVERY_TEST
int wmain(int argc,wchar_t** argv) {
    SetConsoleOutputCP(CP_UTF8);
    try {
        if (argc==1) {
            wchar_t exe[32768]{};
            const auto n=GetModuleFileNameW(nullptr,exe,32768);
            ensure(n && n<32768,"无法定位程序目录。");
            install_account(Path(exe).parent_path(),true,false);
        } else if (argc==3 && !wcscmp(argv[1],L"--preview")) recover(argv[2],nullptr);
        else if (argc==4 && !wcscmp(argv[1],L"--export")) {
            Path dir=argv[3];recover(argv[2],&dir);
        } else if (argc==4 && !wcscmp(argv[1],L"--check")) {
            const auto b=check_package(argv[2],argv[3]);
            std::printf("%s",summary(b.report).c_str());
        } else if (argc==3 && !wcscmp(argv[1],L"--check-local")) install_account(argv[2],false,true);
        else if (argc==3 && !wcscmp(argv[1],L"--install-new")) install_account(argv[2],false,false);
        else {
            std::puts("mgmp_recover --preview INPUTS | --export INPUTS NEW_DIR | --check ORIGINAL PACKAGE | --check-local PACKAGE | --install-new PACKAGE");
            return 2;
        }
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr,"STOP: %s\n",e.what());
        if (argc==1) MessageBoxW(nullptr,wide(e.what()).c_str(),kCaption,MB_ICONWARNING);
        return 1;
    }
}
#endif
