#pragma once
// The paired station follows one log in its own fresh deployment. No path,
// file content, message argument or stack frame can be requested by a peer.
#include "mgmp_lab_digest.h"
#include "mgmp_lab_return.h"
#include <windows.h>
#include <charconv>
#include <filesystem>
#include <string_view>

namespace lab_trace {
using lab_digest::Json;
using View=std::string_view;
inline bool take(View& source,View prefix) {
    if (source.substr(0,prefix.size())!=prefix) return false;
    source.remove_prefix(prefix.size());
    return true;
}
inline bool number(View& s,uint32_t& value) {
    if (s.empty()) return false;
    auto p=std::from_chars(s.data(),s.data()+s.size(),value);
    if (p.ec!=std::errc{} || p.ptr-s.data()>10) return false;
    s.remove_prefix(p.ptr-s.data());
    return true;
}
inline Json gear(View body) {
    if (!take(body,"gear reject cause=")) return nullptr;
    auto pos=body.find(' ');
    if (pos>9) return nullptr;
    Json g={{"cause",std::string(body.substr(0,pos))}};
    body.remove_prefix(pos);
    for (auto key:{"dest","slot","sources","remaining","diff","also","grants","used","fresh"}) {
        uint32_t n=0;
        if (!take(body," ") || !take(body,key) || !take(body,"=") || !number(body,n)) return nullptr;
        g[key]=n;
    }
    if (!body.empty()) {
        uint32_t from=0,to=0,same=0;
        if (!take(body," wear_from=") || !number(body,from) ||
            !take(body," wear_to=") || !number(body,to) ||
            !take(body," same_slot=") || !number(body,same) || same>1) return nullptr;
        g["wear_from"]=from;
        g["wear_to"]=to;
        g["same_slot"]=same==1;
    }
    if (!body.empty() || g["fresh"]>1) return nullptr;
    g["fresh"]=g["fresh"]==1;
    return lab_digest::gear_fault(g);
}

class Events {
    Json recent_=Json::array(),first_,gear_;
    std::string line_;
    uint32_t skipped_=0,evicted_=0,throws_=0;
    bool discarding_=false;
    BattleWindow window_;
    void parse(View line) {
        if (!line.empty() && line.back()=='\r') line.remove_suffix(1);
        if (line.find('\0')!=line.npos || line.find('\r')!=line.npos) return;
        uint32_t seq=0,turn=0;
        if (!number(line,seq) || !seq || !take(line," ") || !number(line,turn) || !take(line," ")) return;
        auto end=line.find(' ');
        if (end>12) return;
        const auto tag=line.substr(0,end);
        line.remove_prefix(end);
        while (take(line," ")) {}
        window_.record(tag,line);
        auto record=[&](const char* code,bool fault=false) {
            Json item={{"seq",seq},{"turn",turn},{"event",code}};
            if (fault && first_.is_null()) first_=item;
            if (recent_.size()==20) {recent_.erase(recent_.begin()); ++evicted_;}
            recent_.push_back(std::move(item));
        };
        auto begins=[&](View prefix) {return line.substr(0,prefix.size())==prefix;};
        if (tag=="SESSION") {
            if (begins("handshake complete")) record("handshake");
            else if (begins("!!")) record("session_warning");
        } else if (tag=="BOX") {
            if (begins("gear reject ")) {
                if (gear_.is_null()) gear_=gear(line);
                record("gear_rejected",true);
            } else if (begins("local gear check failed before publication:")) record("loadout_rejected",true);
            else if (begins("private start rejected ")) record("private_start_rejected",true);
            else if (begins("both maps loaded")) record("joint_map");
            else if (begins("ready")) record("box_ready");
        } else if (tag=="EXPEDITION") {
            if (begins("Partner cancelled")) record("partner_cancelled",true);
            else if (begins("Cannot verify departure gear")) record("departure_rejected",true);
            else if (begins("Chosen chapter differs")) record("wrong_chapter",true);
            else if (begins("Party verified")) record("party_verified");
            else if (begins("Return verified")) record("return_verified");
            else if (begins("Own house ready.")) record("home_ready");
            else if (begins("-> Loadout ")) record("loadout_sent");
            else if (begins("<- Loadout ")) record("loadout_received");
            else if (line.find("timed out")!=line.npos) record("expedition_timeout",true);
        } else if (tag=="ROUTE") {
            if (begins("agreed run=")) record("route_agreed");
            else if (begins("preview run=")) {
                if (line.find("stage=ClassChooser")!=line.npos) record("class_chooser");
                else if (line.find("stage=StorageItems")!=line.npos) record("storage");
                else if (line.find("stage=ActSelection")!=line.npos) record("act_selection");
            } else if (begins("before-start run=")) record("before_start");
            else if (begins("after-start run=")) record("after_start");
            else if (begins("verified run=")) record("route_verified");
        } else if (tag=="LOCKSTEP") {
            if (begins("!! HALT")) record("halt",true);
            else if (begins("!! MISMATCH")) record("mismatch",true);
            else if (begins("!! peer halted")) record("peer_halt",true);
            else if (begins("!! pending queue full")) record("queue_full",true);
            else if (begins("join barrier OPEN")) record("barrier_open");
            else if (begins("-> cat ")) record("action_sent");
            else if (begins("<- cat ")) record("action_received");
            else if (begins("done:")) record("lockstep_summary");
            else if (take(line,"turn ") && number(line,turn)) {
                if (begins(" hash rng=")) record("turn_hash");
                else if (begins(" AGREES with peer "))
                    record(line.find("(rng+queue+state)")!=line.npos?"full_agreement":"partial_agreement");
            }
        } else if (tag=="RESUME" && begins("!! opening mismatch")) {
            record("opening_mismatch",true);
        } else if (tag=="NODEHASH") {
            if (begins("!! MISMATCH")) record("node_mismatch",true);
            else if (begins("node ") && line.find(" AGREES with peer ")!=line.npos) record("node_agreement");
        } else if (tag=="NET" && begins("closed:")) record("network_closed");
        else if (tag=="CRASH" && (begins("==== unhandled exception") || begins("FATAL code ")))
            record("crash",true);
        else if (tag=="EXCEPTION") record("exception",true);
        else if (tag=="EXCEPT" && begins("first-chance throw")) {
            // Caught throws are common at teardown. Count them without
            // allowing repeated stack dumps to evict the preceding action.
            if (++throws_==1) record("first_chance_throw");
        }
    }
public:
    void append(View bytes) {
        for (char c:bytes) {
            if (c=='\n') {
                if (!discarding_) parse(line_);
                discarding_=false;
                line_.clear();
            } else if (!discarding_) {
                if (line_.size()<4096) line_.push_back(c);
                else {discarding_=true; line_.clear(); ++skipped_;}
            }
        }
    }
    const BattleWindow& window() const {return window_;}
    bool failed() const {return !first_.is_null();}
    Json json() const {
        return {{"recent",recent_},{"first_fault",first_},{"gear_rejection",gear_},
                {"evicted",evicted_},{"oversized",skipped_},{"partial",discarding_ || !line_.empty()},
                {"first_chance_throws",throws_}};
    }
};

class Tail {
    HANDLE file_=INVALID_HANDLE_VALUE;
    LONGLONG offset_=0;
    Events events_;
    bool backlog_=false;
    const char* state_="missing";
    void fail() {
        if (file_!=INVALID_HANDLE_VALUE) CloseHandle(file_);
        file_=INVALID_HANDLE_VALUE;
        state_="unavailable";
    }
    static bool stamped(const std::wstring& name) {
        constexpr std::wstring_view pattern=L"mgmp_trace_########-######.log";
        if (name.size()!=pattern.size()) return false;
        for (size_t i=0;i<name.size();++i)
            if (pattern[i]==L'#' ? (name[i]<L'0' || name[i]>L'9') : name[i]!=pattern[i]) return false;
        return true;
    }
    bool valid() const {
        BY_HANDLE_FILE_INFORMATION info{};
        return GetFileInformationByHandle(file_,&info) && info.nNumberOfLinks==1 &&
            !(info.dwFileAttributes&(FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DIRECTORY));
    }
public:
    Tail()=default;
    Tail(const Tail&)=delete;
    Tail& operator=(const Tail&)=delete;
    ~Tail() {if (file_!=INVALID_HANDLE_VALUE) CloseHandle(file_);}
    void open(const std::filesystem::path& dir) {
        if (file_!=INVALID_HANDLE_VALUE) return;
        try {
            const auto attr=GetFileAttributesW(dir.c_str());
            if (attr==INVALID_FILE_ATTRIBUTES || (attr&FILE_ATTRIBUTE_REPARSE_POINT)) return fail();
            std::filesystem::path path;
            for (const auto& it:std::filesystem::directory_iterator(dir)) {
                if (!stamped(it.path().filename().native())) continue;
                if (!path.empty()) return fail();
                path=it.path();
            }
            if (path.empty()) return;
            file_=CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,
                              FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_SEQUENTIAL_SCAN,nullptr);
            if (file_==INVALID_HANDLE_VALUE || GetFileType(file_)!=FILE_TYPE_DISK || !valid()) return fail();
            state_="open";
            poll();
        } catch (...) {fail();}
    }
    void poll() {
        if (file_==INVALID_HANDLE_VALUE) return;
        try {
            LARGE_INTEGER size{};
            if (!valid() || !GetFileSizeEx(file_,&size) || size.QuadPart<offset_) return fail();
            char block[8192];
            for (int i=0;i<8 && offset_<size.QuadPart;++i) {
                DWORD n=0;
                if (!ReadFile(file_,block,DWORD(sizeof block),&n,nullptr) || !n) return fail();
                offset_+=n;
                events_.append(View(block,n));
            }
            backlog_=offset_<size.QuadPart;
        } catch (...) {fail();}
    }
    const BattleWindow& window() const {return events_.window();}
    bool failed() const {return events_.failed();}
    Json json() const {
        auto result=events_.json();
        result["source"]=state_;
        result["backlog"]=backlog_;
        return result;
    }
};
} // namespace lab_trace
