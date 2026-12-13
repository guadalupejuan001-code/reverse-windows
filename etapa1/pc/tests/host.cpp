#define PRIME_PC_COMPARE_SCHEDULERS
#include "prime_pc.hpp"
#include <iostream>
#include <fcntl.h>
#include <fstream>
#include <unistd.h>
using namespace reverse_windows;
using namespace reverse_windows::prime_pc;
int main(int argc,char**argv)try{
    if(argc!=4)throw std::runtime_error("folder media rounds");
    Path dir(argv[1]),iso(argv[2]);
    if(!std::filesystem::create_directory(dir))throw std::runtime_error("unsafe folder");
    auto profile=Session::terminal_ram_profile(6ULL<<30,300ULL<<20,false);
    const int rounds=std::stoi(argv[3]);
    for(int n=0;n<rounds;n++)for(int alt=0;alt<5;alt++) {
        int mode=(alt+n)%5;
        bool threaded=mode!=0;
        const auto tag=std::string(mode==0?"base":mode==1?"threads":mode==2?"adaptive":mode==3?"fixed":"circuit")+std::to_string(n);
        const int fd=::open(iso.c_str(),O_RDONLY|O_CLOEXEC);
        auto m=boot(dir,fd,std::filesystem::file_size(iso),profile,threaded);
        ::close(fd);
        m->enable_laplace_circuit(mode>=3);
        if(mode==3)m->learn_width(false);
        if(mode==1)m->enable_adaptive_bus(false);
        m->enable_network(UserNet::Options{});
        m->enable_sound(std::make_shared<AudioRing>());
        auto start=std::chrono::steady_clock::now();
        std::string serial;
        for (unsigned i=0;i<16000;i++){
            auto state=m->step_engine_window(std::chrono::milliseconds(5));
            std::uint8_t buf[256];
            while(auto k=m->kd_serial().drain(buf,256))serial.append((char*)buf,k);
            if(state==Session::Step::Fault||m->is_stopped()||serial.find("BAD_")!=std::string::npos)break;
        }
        auto elapsed=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-start).count();
        std::ofstream(dir/(tag+".json"))<<m->diagnostic(false,true)<<'\n';
        std::cout<<tag<<" limit="<<allowed_workers()<<" us="<<elapsed<<" steps="<<m->session_steps()<<" serial="<<serial<<std::endl;
        if(serial.find("PC_SMP_OK")==std::string::npos)return 2;
    }
}catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}
