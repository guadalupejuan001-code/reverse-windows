#include "c06_motherboard.hpp"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <vector>

using cosmic_pc::Cpu;
using cosmic_pc::PcMachine;
using reverse_windows::PcMotherboardC06;

namespace {
constexpr auto lapic = PcMotherboardC06::kLocalApic;
constexpr auto ioapic = PcMotherboardC06::kIoApic;
constexpr unsigned barrier = 0x4500, ready = 0x4504, foreground = 0x4508;
constexpr unsigned irq_count = 0x450c, done = 0x4600, handler = 0x18000;

void require(bool value, const char* message) {
  if (!value) throw std::runtime_error(message);
}
void append(std::vector<std::uint8_t>& out, std::initializer_list<std::uint8_t> bytes) {
  out.insert(out.end(), bytes);
}
void word(std::vector<std::uint8_t>& out, std::uint32_t value) {
  for (unsigned i = 0; i < 4; ++i) out.push_back(std::uint8_t(value >> (8 * i)));
}
void store(std::vector<std::uint8_t>& out, unsigned address, unsigned value) {
  append(out, {0xc7,0x04,0x25}); word(out,address); word(out,value);
}
void install(Cpu& cpu) {
  constexpr std::uint8_t trampoline[] = {
      0xfa,0x31,0xc0,0x8e,0xd8,0x66,0x0f,0x01,0x16,0x00,0x51,
      0x0f,0x20,0xc0,0x0c,0x01,0x0f,0x22,0xc0,0x66,0xea,0x1b,0x80,0,0,8,0,
      0x66,0xb8,0x10,0,0x8e,0xd8,0x8e,0xd0,
      0xb8,0x20,0,0,0,0x0f,0x22,0xe0,0xb8,0,0x10,0,0,0x0f,0x22,0xd8,
      0xb9,0x80,0,0,0xc0,0x0f,0x32,0x0d,0,1,0,0,0x0f,0x30,
      0x0f,0x20,0xc0,0x0d,0,0,1,0x80,0x0f,0x22,0xc0,0xea,0,0x81,0,0,0x18,0,
  };
  cpu.write64(0x5008, 0x00cf9a000000ffffULL);
  cpu.write64(0x5010, 0x00cf92000000ffffULL);
  cpu.write64(0x5018, 0x00af9a000000ffffULL);
  cpu.write16(0x5100,31); cpu.write32(0x5102,0x5000);
  cpu.write16(0x5180,4095); cpu.write64(0x5182,0x15000);
  cpu.write64(0x2000 + 3 * 8, 0x6003);
  cpu.write64(0x6000 + ((lapic >> 21) & 511) * 8, lapic | 0x83);
  cpu.write64(0x6000 + ((ioapic >> 21) & 511) * 8, ioapic | 0x83);
  cpu.memory.write_block(0x8000,trampoline,sizeof(trampoline));
  std::vector<std::uint8_t> ap{
    0xb8,0x0b,0,0,0,0x31,0xc9,0x0f,0xa2,0x89,0xd6,0x89,0xd0,0xc1,0xe0,12,
    0xbc,0,0,0x1e,0,0x48,0x29,0xc4,
    0x0f,0x01,0x1c,0x25,0x80,0x51,0,0,
    0xbb,0,0,0xe0,0xfe,
    0xc7,0x83,0xf0,0,0,0,0xff,1,0,0,
    0xb8,2,0,0,0,0x44,0x0f,0x22,0xc0,
    0xc7,0x83,0,3,0,0,0x2f,0,4,0,
    0xf0,0xff,0x04,0x25,4,0x45,0,0,0xfb,0x90,
  };
  const auto spin = ap.size();
  append(ap,{0x83,0x3c,0x25});word(ap,barrier);ap.push_back(0);
  append(ap,{0xf3,0x90,0x75});ap.push_back(std::uint8_t(int(spin)-int(ap.size()+1)));
  append(ap,{0xc7,0x04,0xb5});word(ap,done);word(ap,1);append(ap,{0xfa,0xf4});
  cpu.memory.write_block(0x8100,ap.data(),ap.size());
  cpu.write32(barrier,1);

  // Exactly 917 retired x86 instructions between interrupt entry and IRETQ.
  std::vector<std::uint8_t> isr{0x50,0xb0,0x0c,0xe6,0x70,0xe4,0x71};
  for(unsigned i=0;i<909;++i)append(isr,{0x83,0xc0,1});
  append(isr,{0xff,0x04,0x25});word(isr,irq_count);
  append(isr,{0xc7,0x83,0xb0,0,0,0,0,0,0,0,0x58,0x48,0xcf});
  cpu.memory.write_block(handler,isr.data(),isr.size());
  cpu.write64(0x15000+16*0xd1, (handler&0xffffU)|(0x18ULL<<16)|(0x8eULL<<40)|
      (std::uint64_t(handler>>16)<<48));
  cpu.write64(0x15000+16*0xd1+8,0);
}
void run(bool coordinator, unsigned foreground_target, unsigned milliseconds, bool verify=false) {
  PcMachine pc(4U<<20);
  pc.boot_long_mode_demo();pc.run(4000);
  auto& cpu=pc.cpu;
  require(cpu.is_long_mode()&&cpu.halted&&!cpu.fault,"long64 fixture");
  PcMotherboardC06 board(pc,nullptr,{},0,{},nullptr,{8,2},true,{},PcMotherboardC06::CpuClock::Prime6_5GHz);
  board.enable_threaded_smp(8);
  install(cpu);
  cpu.write16(0x7000,0xf4fa);cpu.eip=0x7000;cpu.eflags=2;cpu.halted=false;
  for(unsigned id=1;id<=6;++id){
    cpu.write32(lapic+0x310,id<<24);
    cpu.write32(lapic+0x300,0x0000c500);
    cpu.write32(lapic+0x300,0x00008500);
    cpu.write32(lapic+0x300,0x00000608);
  }
  for(unsigned i=0;i<1000&&cpu.read32(ready)!=6&&!board.faulted_cpu();++i)board.run(256);
  require(!board.faulted_cpu()&&cpu.read32(ready)==6,"six APs entered the wait loop");
  cpu.idtr={4095,0x15000};cpu.regs[Cpu::ESP]=0x1f0000;cpu.regs[Cpu::EBX]=lapic;
  cpu.write32(lapic+0xf0,0x1ff);cpu.write32(lapic+0x80,0x20);
  cpu.write32(ioapic,0x20);cpu.write32(ioapic+0x10,0xd1);
  cpu.write32(ioapic,0x21);cpu.write32(ioapic+0x10,0);
  auto out=[&](unsigned p,unsigned v){require(cpu.out_hook(p,1,v),"RTC setup");};
  out(0x70,0x0a);out(0x71,0x25);out(0x70,0x0b);out(0x71,0x42);
  out(0x70,0x0c);cpu.in_hook(0x71,1);
  std::vector<std::uint8_t> bsp{0xfb,0x90};
  const auto loop=bsp.size();
  append(bsp,{0xff,0x04,0x25});word(bsp,foreground);
  append(bsp,{0x81,0x3c,0x25});word(bsp,foreground);word(bsp,foreground_target);
  append(bsp,{0x75});bsp.push_back(std::uint8_t(int(loop)-int(bsp.size()+1)));
  store(bsp,barrier,0);append(bsp,{0xfa,0xf4});
  cpu.memory.write_block(0x7000,bsp.data(),bsp.size());cpu.eip=0x7000;cpu.eflags=2;cpu.halted=false;
  if (verify) {
    // Deterministic budget regression: one deliverable D2 interrupt must
    // preempt an AP, while the same-class 2F request stays in IRR.
    constexpr unsigned irq2=0x1a000;
    std::vector<std::uint8_t> isr2{0xff,0x04,0x25,0x10,0x45,0,0,
      0xc7,0x83,0xb0,0,0,0,0,0,0,0,0x48,0xcf};
    cpu.memory.write_block(irq2,isr2.data(),isr2.size());
    cpu.write64(0x15000+16*0xd2, (irq2&0xffffU)|(0x18ULL<<16)|(0x8eULL<<40)|
        (std::uint64_t(irq2>>16)<<48));
    cpu.write64(0x15000+16*0xd2+8,0);
    cpu.write32(lapic+0x310,6U<<24);cpu.write32(lapic+0x300,0xd2);
    board.enable_active_clock([] { return PcMotherboardC06::Clock::time_point{}; });
  } else board.enable_active_clock();
  const auto before=board.total_processor_steps();
  const auto start=PcMotherboardC06::Clock::now();
  const auto end=start+std::chrono::milliseconds(milliseconds);
  unsigned finished=0;
  while(PcMotherboardC06::Clock::now()<end&&!board.faulted_cpu()){
    if (verify) board.run(4096,PcMotherboardC06::Clock::time_point::max(),coordinator);
    else board.run(20'000'000,std::min(end,PcMotherboardC06::Clock::now()+std::chrono::milliseconds(5)),coordinator);
    finished=0;for(unsigned id=1;id<=6;++id)finished+=cpu.read32(done+4*id)==1;
    if(verify||(finished==6&&cpu.halted))break;
  }
  const auto ns=std::chrono::duration_cast<std::chrono::nanoseconds>(PcMotherboardC06::Clock::now()-start).count();
  const auto& stats=board.threaded_smp_stats();
  std::cout<<"mode="<<(coordinator?"coordinator":"threaded")<<" host_ns="<<ns
           <<" foreground="<<cpu.read32(foreground)<<" target="<<foreground_target
           <<" barrier="<<cpu.read32(barrier)<<" ap_done="<<finished
           <<" irq_handlers="<<cpu.read32(irq_count)<<" irq_delivered="<<board.evidence().irq_delivered
           <<" retired="<<board.total_processor_steps()-before<<" bsp_steps="<<board.processor_steps(0)
           <<" dispatches="<<stats.dispatches<<" coordinator_rounds="<<stats.coordinator_shared_bus_rounds
           <<" pause_yields="<<stats.pause_yields<<" irq47_deliveries="<<board.lapic_vector_stats()[47].deliveries
           <<" fault="<<bool(board.faulted_cpu())<<'\n';
  if(board.faulted_cpu())std::cerr<<board.faulted_cpu()->fault->describe()<<'\n';
  require(!board.faulted_cpu(),"guest fault");
  require(board.lapic_vector_stats()[47].deliveries==0,"CR8 priority must not be bypassed");
  for(unsigned id=1;id<=6;++id) {
    require(board.diagnostic_interrupt_snapshot(id).pending==47,"blocked IRQ must remain pending");
    require(board.diagnostic_lapic_timer_snapshot(id).priority==0x20,"AP priority must stay at CR8=2");
  }
  if(verify){
    require(board.total_processor_steps()-before<=4096,"shared retirement budget exceeded");
    require(cpu.read32(foreground)==foreground_target&&cpu.read32(barrier)==0&&finished==6,
            "PAUSE peers consumed unused grants instead of allowing the BSP to release the barrier");
    require(cpu.read32(0x4510)==1&&board.lapic_vector_stats()[0xd2].deliveries==1,
            "deliverable IRQ must preempt the PAUSE hint exactly once");
    require(stats.coordinator_shared_bus_rounds&&stats.pause_yields,"PAUSE-aware coordinator was not exercised");
  }
}
}
int main(int argc,char**argv){
  try{if(argc>1&&std::string(argv[1])=="--verify"){run(true,800,2000,true);return 0;}
      run(argc>1&&std::string(argv[1])=="coordinator",argc>2?std::stoul(argv[2]):50000,
          argc>3?std::stoul(argv[3]):2000);}
  catch(const std::exception&e){std::cerr<<e.what()<<'\n';return 1;}
}
