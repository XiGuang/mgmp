#pragma once
// Private stdin/stdout pipes to children created by this test runner.
// No command port or test commands on the game's multiplayer connection.
#include <windows.h>
#include "json.hpp"
#include <sstream>
#include <stdexcept>
#include <vector>

namespace ctl {
using Json=nlohmann::json;
using Words=std::vector<std::string>;
inline Words split(const std::string& text) {
    Words out;
    std::istringstream stream(text);
    for (std::string s;stream>>s;) out.push_back(s);
    return out;
}
inline bool profile(const std::string& p) {
    return p=="default" || p=="mixed" || p=="direct" || p=="all";
}
inline bool send_line(HANDLE pipe,std::string s) {
    s+='\n';
    DWORD written=0;
    return WriteFile(pipe,s.data(),DWORD(s.size()),&written,nullptr) && written==s.size();
}
// Exactly one outstanding request per child. Keep polling the simulation
// even when the operator waits between commands.
struct Reader {
    std::string partial;
    bool poll(HANDLE pipe,std::string& line) {
        DWORD count=0;
        if (!PeekNamedPipe(pipe,nullptr,0,nullptr,&count,nullptr))
            throw std::runtime_error("peer pipe closed");
        if (!count) return false;
        char buf[4096];
        if (!ReadFile(pipe,buf,(std::min)(DWORD(sizeof buf),count),&count,nullptr) || !count)
            throw std::runtime_error("peer read failed");
        partial.append(buf,count);
        if (partial.size()>65536) throw std::runtime_error("peer frame too large");
        if (partial.back()!='\n') return false;
        partial.pop_back();
        line=std::move(partial);
        partial.clear();
        return true;
    }
};
int peer(bool guest,const std::string& fixture,unsigned port);
inline constexpr const char* live_help=
    "mgmp_ctl --live [--pid N] [--json] [--batch] [--watch COUNT] [query]\n"
    "Watch 1..2400 samples, 250ms apart. Default query: status.\n"
    "Read-only lab queries: status | game status | snapshot | route status | cats list | cat inspect ID | party inspect | "
    "prep inspect | map inspect | level inspect | battle status | battle actors | battle actions | quit";
Json observe(unsigned pid,const std::string& line);
Json control_request(unsigned pid,const std::string& line,uint64_t deadline=0);
int pair_cli(int argc,char** argv);
int control_cli(int argc,char** argv);
}
