#include "mgmp_ctl.h"
#include "mgmp_pair_client.h"
#include "mgmp_lab_trace.h"
#include "mgmp_room.h"
#include <cstdio>
#include <iostream>

int main(int argc,char** argv) {
    if (argc!=2) return 2;
    using namespace lab_rpc;
    std::string mode=argv[1];
    lab_trace::Tail tail;
    tail.open(std::filesystem::current_path());
    if (mode=="--host" || mode=="--guest" || mode=="--wrong") {
        unsigned pid=0;
        if (!(std::cin>>pid)) return 2;
        Station station(pid,{101,102});
        station.follow(tail);
        mgmp::pair::Access auth{mgmp::steam::room::kIndividual+501,{101,102},{}};
        if (mode!="--host") auth.guest={103,104};
        if (mode=="--wrong") auth.ticket[0]++;
        station.sample(ctl::observe(pid,"snapshot"));
        if (!start(pid,auth)) return 3;
        std::cout<<"ready\n"<<std::flush;
        DWORD n=0;
        while (PeekNamedPipe(GetStdHandle(STD_INPUT_HANDLE),nullptr,0,nullptr,&n,nullptr) && !n) {
            if (service(pid,station)==State::Stopped) break;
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
