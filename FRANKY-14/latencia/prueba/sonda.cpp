#include "pc_machine.hpp"
#include <array>
#include <chrono>
#include <iostream>
#include <memory>
#include <random>
#include <stdexcept>
#include <vector>
using namespace cosmic_pc;
using namespace std;
using Code=vector<uint8_t>;
constexpr unsigned addr=0xa000;
static void check(bool ok){ if(!ok) throw runtime_error("estado inesperado"); }
auto init(const Code& program, bool mx){
    auto m=make_unique<PcMachine>(4U<<20);
    auto& c=m->cpu;
    m->boot_long_mode_demo();
    m->enable_boot_acceleration(false);
    c.enable_ether_arm64_blocks(false); c.set_mundo_x(false);
    m->run(4096); check(c.is_long_mode() && c.halted && !c.fault);
    c.enable_page_translation_cache();
    c.memory.write_block(addr,program.data(),program.size());
    c.eip=addr; c.halted=false; c.eflags=3;
    c.regs[Cpu::EAX]=0x10000001; c.regs[Cpu::ECX]=0x7fffffffu;
    c.regs[Cpu::EDX]=1234;
    c.set_laplace_cycle_mode(mx?Cpu::LaplaceCycleMode::Act:Cpu::LaplaceCycleMode::Off);
    c.set_mundo_x(mx);
    return m;
}
static unsigned grant(Cpu& c,unsigned budget){
    unsigned scalar=0;
    while(budget){
        unsigned n=c.try_mundo_x_block(budget);
        check(n<=budget && !c.fault && !c.halted);
        if(!n){ check(c.step()!=StepResult::Faulted); n=1; ++scalar; }
        budget-=n;
    }
    return scalar;
}
int main(int argc,char**argv){
    const vector<pair<string,Code>> programs={
        {"fijo", {0x89,0xc1,0x85,0xc0,0x75,0xfa}},
        {"cuenta", {0xff,0xc9,0x75,0xfc}},
        {"acumulador", {0x01,0xd0,0x83,0xc2,0x03,0x89,0xc3,0xff,0xc9,0x75,0xf5}}
    };
    mt19937 rng(20261222);
    for(const auto& item:programs){
        auto machine=init(item.second,true),reference=init(item.second,false);
        auto& c=machine->cpu; auto& s=reference->cpu;
        // Oráculo escalar al límite de cada concesión, incluidas vueltas incompletas.
        unsigned rounds=1024;
        for(unsigned r=0;r<rounds;r++){
            unsigned count=1+rng()%512;
            grant(c,count);
            for(unsigned i=0;i<count;i++) check(s.step()!=StepResult::Faulted);
            check(s.instructions==c.instructions && s.eip==c.eip && c.regs==s.regs &&
                   c.eflags==s.eflags && c.clock_cycles()==s.clock_cycles() &&
                   c.halted==s.halted && !c.fault && !s.fault);
        }
        auto m=init(item.second,true); auto& u=m->cpu;
        for(int i=0;i<256;i++)grant(u,512);
        auto a=u.mundo_x_stats(); auto v=u.laplace_cycle_stats();
        auto start=u.instructions;
        unsigned scalar=0;constexpr unsigned N=4096;
        auto t=chrono::steady_clock::now();
        for(unsigned i=0;i<N;i++)scalar+=grant(u,512);
        auto ns=chrono::duration_cast<chrono::nanoseconds>(chrono::steady_clock::now()-t).count();
        auto b=u.mundo_x_stats(); auto w=u.laplace_cycle_stats();
        uint64_t proj=0;
#ifdef CUBO
        proj=w.projected_steps-v.projected_steps;
#endif
        auto omitted=w.jumped_steps-v.jumped_steps;
        check(u.instructions-start==N*512 && b.steps-a.steps+omitted+proj+scalar==N*512);
        cout << argv[1] << ',' <<item.first<<','<<rounds<<','<<N*512<<','<<b.steps-a.steps<<','<<scalar<<','<<omitted<<','<<proj<<','<<b.blocks-a.blocks<<','<<b.hits-a.hits<<','<<ns<<','<<u.eip<<','<<u.eflags;
        for(auto reg:u.regs)cout<<','<<reg;
        cout<<endl;
    }
}
