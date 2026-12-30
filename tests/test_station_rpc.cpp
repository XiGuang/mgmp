#include "mgmp_lab_rpc.h"
#include <cstdio>
#include <iostream>

int main(int argc,char** argv) {
    if (argc!=2) return 2;
    using namespace lab_rpc;
    Station station(std::stoul(argv[1]));
    for (std::string line;std::getline(std::cin,line);) {
        Call q;
        Json r=parse(line,q)?station.invoke(q):failure(0,"invalid_request");
        std::cout<<r.dump()<<'\n'<<std::flush;
    }
    return 0;
}
