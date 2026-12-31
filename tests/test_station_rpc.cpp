#include "mgmp_ctl.h"
#include "mgmp_pair_client.h"
#include "mgmp_lab_trace.h"
#include "mgmp_lab_battle.h"
#include "mgmp_room.h"
#include <cstdio>
#include <iostream>

namespace {
constexpr lab_rpc::MapBoundary prior{100,3};
static_assert(prior.follows(100,4,100) && prior.follows(110,4,120));
static_assert(!prior.follows(100,3,100) && !prior.follows(110,3,120)); // stale
static_assert(!prior.follows(110,5,120) && !prior.follows(110,2,120)); // skipped or earlier
static_assert(!prior.follows(99,4,120) && !prior.follows(121,4,120)); // outside the window
static_assert(!lab_rpc::MapBoundary{}.follows(100,1,120));
static_assert(!lab_rpc::MapBoundary{100,UINT64_MAX}.follows(100,0,120));
}

int main(int argc,char** argv) {
    if (argc!=2) return 2;
    using namespace lab_rpc;
    std::string mode=argv[1];
    if (mode=="--filter-battle-input") {
        for (std::string line;std::getline(std::cin,line);)
            std::cout<<battle::input(Json::parse(line,nullptr,false)).dump()<<'\n';
        return 0;
    }
    lab_trace::Tail tail;
    tail.open(std::filesystem::current_path());
    if (mode=="--trace-summary") {
        // Test only. No game, network or station IPC. Read the same bounded
        // one-file tail the production station reads in its own directory.
        Station station(0,{101,102});
        station.follow(tail);
        for (unsigned i=0;i<256 && tail.json().at("backlog")==true;++i) tail.poll();
        std::cout<<station.diagnostics().at("trace").dump()<<'\n';
        return 0;
    }
    if (mode=="--host" || mode=="--guest" || mode=="--wrong") {
        unsigned pid=0;
        if (!(std::cin>>pid)) return 2;
        Station station(pid,{101,102});
        station.follow(tail);
        mgmp::pair::Access auth{mgmp::steam::room::kIndividual+501,{101,102},{}};
        if (mode!="--host") auth.guest={103,104};
        if (mode=="--wrong") auth.ticket[0]++;
        Cycle cycle;
        if (GetEnvironmentVariableA("MGMP_FIXTURE_CYCLE",nullptr,0)) {
            cycle.started=GetTickCount64();
            cycle.serial=7;
            cycle.kit_commit=std::string(40,'a');
            cycle.generation=1;
            auth.expires=cycle.started+Cycle::max_age;
            station.attach(cycle);
        }
        station.sample(ctl::observe(pid,"snapshot"));
        if (!start(pid,auth)) return 3;
        std::cout<<"ready\n"<<std::flush;
        DWORD n=0;
        bool announced=false;
        while (PeekNamedPipe(GetStdHandle(STD_INPUT_HANDLE),nullptr,0,nullptr,&n,nullptr) && !n) {
            if (service(pid,station)==State::Stopped) break;
            if (cycle.released && !announced) {
                std::cout<<"confirmed "<<cycle.target<<"\n"<<std::flush;
                announced=true;
            }
            Sleep(15);
        }
        return 0;
    }
    Station station(std::stoul(argv[1]));
    station.follow(tail);
    for (std::string line;std::getline(std::cin,line);) {
        Call q;
        Json r=parse(line,q)?station.invoke(q):failure(0,"invalid_request");
        std::cout<<r.dump()<<'\n'<<std::flush;
    }
    return 0;
}
