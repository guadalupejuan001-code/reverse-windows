#include "c06_motherboard.hpp"
#include "pc_machine.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {
using cosmic_pc::Cpu;
using cosmic_pc::PcMachine;
using reverse_windows::PcMotherboardC06;
using reverse_windows::AcpiC06;
std::uint64_t checks=0;
void need(bool ok,const std::string& reason){
  ++checks;if(!ok)throw std::runtime_error(reason);
}
void code(Cpu& cpu,std::uint32_t at,const std::vector<std::uint8_t>& bytes){
  cpu.memory.write_block(at,bytes.data(),bytes.size());
}
void code(Cpu& cpu,std::uint32_t at,std::initializer_list<std::uint8_t> bytes){
  code(cpu,at,std::vector<std::uint8_t>(bytes));
}
void boot32(PcMachine& pc){
  pc.boot_long_mode_demo();
  for(unsigned i=0;i<10000;++i){
    const auto r=pc.cpu.step();
    if(r==cosmic_pc::StepResult::Faulted)throw std::runtime_error(pc.cpu.fault->describe());
    if(std::string(pc.cpu.mode_name())=="protected32"&&pc.cpu.segments[Cpu::SS]==0x10)
      return;
  }
  throw std::runtime_error("C06 could not reach real protected32 guest");
}
void gate(Cpu& cpu,unsigned vector,std::uint32_t target){
  const auto base=cpu.idtr.base+vector*8;
  const std::uint64_t entry=(target&0xffffU)|(std::uint64_t(0x08)<<16)|
      (std::uint64_t(0x8e)<<40)|(std::uint64_t(target>>16)<<48);
  cpu.write64(base,entry);
}
void run(PcMachine& pc,unsigned steps=160){
  pc.run(steps);
  if(pc.cpu.fault)throw std::runtime_error(pc.cpu.fault->describe());
}
void emit(std::vector<std::uint8_t>& c,std::initializer_list<std::uint8_t> bytes){
  c.insert(c.end(),bytes.begin(),bytes.end());
}
using U=std::uint64_t;
using Board=PcMotherboardC06;
using Sample=std::array<U,13>;
std::vector<Sample> test(bool active,Board::CpuClock speed,unsigned period,int guard,U& credited) {
    PcMachine pc(16*1024*1024);
    boot32(pc);
    auto& c=pc.cpu;
    U ticks=0;
    if(guard==1)pc.device_step_hook=[&](){++ticks;};
    Board board(pc,nullptr,{},0,{},nullptr,{1,1},false,{},speed);
    pc.enable_boot_acceleration();
    board.set_law_composer(true,true);
    board.set_laplace_cycle_mode(Cpu::LaplaceCycleMode::Act);
    board.enable_laplace_circuit(active);
    if(guard==2)board.enable_post_firmware_clock_pacing();
    c.idtr={0x1000,0x15000};c.regs[Cpu::ESP]=0x190000;
    gate(c,0x20,0x13000);
    code(c,0x13000,{0xc7,0x05,0x00,0x90,0,0,0x78,0x56,0x34,0x12,
                    0xb0,0x20,0xe6,0x20,0xcf});
    std::vector<std::uint8_t> p{0xfa};
    auto out=[&](unsigned value,std::uint8_t port){emit(p,{0xb0,std::uint8_t(value),0xe6,port});};
    out(0x11,0x20);out(0x20,0x21);out(0x04,0x21);out(0x01,0x21);
    out(0xfe,0x21);
    out(0x34,0x43);out(period,0x40);out(period>>8,0x40);
    p.push_back(0xf4);
    code(c,0xa000,p);c.eip=0xa000;c.halted=false;c.eflags=2;
    std::vector<Sample> samples;
    auto sample=[&](unsigned grant) {
        run(pc,grant);
        const auto e=board.evidence();
        samples.push_back({c.instructions,c.clock_cycles(),c.sampled_tsc(),c.eip,c.eflags,e.ticks,
            e.irq_delivered,e.pit_irqs,e.pit_irq_signals,e.pit_irq_coalesced,ticks,c.halted,c.read32(0x9000)});
    };
    sample(18);
    for(unsigned repeat=0;repeat<3;++repeat)
        for(auto n:{1u,2u,3u,17u,31u,32u,33u,511u,1023u,4095u,4096u,4097u,16001u}) {
            sample(n);need(c.halted&&!board.evidence().irq_delivered,"masked interrupt");
        }
    auto idle=board.projected_idle_ticks();
    if(!active||guard)need(idle==0,"observer was skipped");
    else need(idle>0,"projection absent");
    credited+=idle;
    code(c,0xa100,{0xfb,0x90,0xf4,0xeb,0xfe});
    c.eip=0xa100;c.halted=false;
    sample(150);
    need(c.read32(0x9000)==0x12345678,"IRQ after STI");
    return samples;
}
}
int main() try {
    U n=0,credited=0;
    for(auto speed:{Board::CpuClock::Standard,Board::CpuClock::Double,Board::CpuClock::Twentyfold})
        for(auto period:{16u,233u,991u})for(int guard=0;guard<=2;++guard) {
            auto ref=test(false,speed,period,guard,credited);
            auto current=test(true,speed,period,guard,credited);
            need(current==ref,"time, latch or interrupt differs");
            n+=ref.size();
        }
    std::cout<<"ESPERA_PASS pairs=27 samples="<<n<<" observer_guards=18 ticks="<<credited
             <<" delayed_irq=27 mismatches=0\n";return 0;
}catch(const std::exception& e){std::cerr<<"ESPERA_FAIL "<<e.what()<<"\n";return 1;}
