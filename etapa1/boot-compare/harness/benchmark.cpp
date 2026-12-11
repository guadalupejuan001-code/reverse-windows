// All paths enter through the ordinary machine dispatcher. No Windows image is required.
#include "../jit-retirement-cost/fixtures.hpp"
#include <algorithm>
#include <chrono>
#include <iostream>
#include <numeric>
#include <string>
#include <vector>

namespace {
using namespace jit_cost;
using Clock = std::chrono::steady_clock;
enum Kernel { Reg, Memory, Pause, Calls };
// The register and PAUSE loops are contiguous bytes present in the 112 physical report.
// Memory isolates the same load and compare with only its polling backedge.
const std::array<std::vector<std::uint8_t>,4> bodies{{
  {0x48,0x2b,0xc2,0x48,0xff,0xc2,0x48,0x3b,0xc2,0x7f,0xf5},
  {0x49,0x8b,0x1f,0x48,0x3b,0xdf,0x74,0xf8},
  {0xf3,0x90,0x49,0x8b,0x1f,0x48,0x3b,0xdf,0x74,0xf6},
  {0xe8,2,0,0,0,0xf4,0xf4,0xc3}
}};
constexpr unsigned quantum=48; // Whole rounds of all three native/polling bodies.
constexpr std::uint64_t addr(Kernel k) { return code+256*unsigned(k); }

void prepare(PcMachine& machine) {
  auto& cpu=machine.cpu;
  cpu.memory.configure_seeded_field(0x5eed,1<<20,true);
  machine.boot_long_mode_demo();
  machine.run(4000);
  check(cpu.is_long_mode() && cpu.halted && !cpu.fault,"long64 boot failed");
  cpu.halted=false;
  cpu.enable_page_translation_cache();
  cpu.enable_ether_arm64_blocks();
  cpu.set_law_composer(true);
  machine.enable_boot_acceleration();
  machine.enable_boot_hotspots();
  machine.enable_boot_timing();
  for(unsigned i=0;i<bodies.size();++i)
    cpu.memory.write_block(addr(Kernel(i)),bodies[i].data(),bodies[i].size());
  cpu.regs.fill(0);
  cpu.regs[Cpu::ESP]=stack;
  cpu.regs[15]=data;
  cpu.regs[Cpu::EDI]=17;
  cpu.write64(data,17);
  cpu.write64(stack-8,0);
  cpu.eflags=2;
}
void execute(PcMachine& m, Kernel body, unsigned grant) {
  auto& cpu=m.cpu;
  cpu.eip=addr(body);
  if(body==Reg) {
    cpu.regs[Cpu::EAX]=1000000000;
    cpu.regs[Cpu::EDX]=1;
  }
  m.run(grant);
}
std::uint64_t scalar(const Cpu& cpu) {
  const auto& families=cpu.scalar_families();
  return std::accumulate(families.begin(),families.end(),std::uint64_t{});
}
std::uint64_t ns(Clock::time_point start) {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-start).count();
}
void record(const char* name,int window,Kernel kernel, unsigned chunks,unsigned call_pairs,unsigned grant) {
  PcMachine machine{8ULL<<20};
  prepare(machine);
  execute(machine,kernel,grant);
  execute(machine,Calls,2);
  auto& cpu=machine.cpu;
  const auto clock=cpu.clock_cycles(), instructions=cpu.instructions, scalar_start=scalar(cpu);
  const auto stats=cpu.ether_arm64_stats();
  const auto start=Clock::now();
  // Spread scalar sites across the same timed stream as the repeated blocks.
  unsigned emitted=0;
  for(unsigned i=0;i<chunks;++i) {
    execute(machine,kernel,grant);
    const unsigned target=std::uint64_t(i+1)*call_pairs/chunks;
    for(;emitted<target;++emitted) execute(machine,Calls,2);
  }
  const auto elapsed=ns(start);
  const auto& end=cpu.ether_arm64_stats();
  cpu.materialize_ether_flags();
  const auto steps=std::uint64_t(chunks)*grant+2*call_pairs;
  check(!cpu.fault && !cpu.halted && cpu.instructions-instructions==steps && cpu.clock_cycles()-clock==steps,
        "guest retirement or clock differs");
  std::cout<<"{\"fixture\":\""<<name<<"\",\"window\":"<<window<<",\"ns\":"<<elapsed
    <<",\"steps\":"<<steps<<",\"scalar\":"<<scalar(cpu)-scalar_start<<",\"native\":"<<end.steps-stats.steps
    <<",\"hits\":"<<end.hits-stats.hits<<",\"native_blocks\":"<<end.blocks-stats.blocks
    <<",\"state\":[";
  for(auto r:cpu.regs) std::cout<<r<<',';
  std::cout<<cpu.eip<<','<<cpu.eflags<<','<<cpu.read64(data)<<','<<cpu.read64(stack-8)
    <<','<<cpu.instructions-instructions<<','<<cpu.clock_cycles()-clock<<"]}\n";
}
volatile std::uint64_t sink;
void snapshots(unsigned entries) {
  PcMachine m{8ULL<<20};
  prepare(m);
  auto& cpu=m.cpu;
  const std::uint64_t first=0x30000;
  const std::array<std::uint8_t,5> body{0x8b,0xc1,0x8b,0xd0,0xf4};
  // Only warmed sites are measured. Build the entire footprint before using it.
  for(unsigned i=0;i<entries;++i) cpu.memory.write_block(first+16*i,body.data(),body.size());
  for(unsigned i=0;i<entries;++i) { cpu.eip=first+16*i; m.run(2); }
  const auto start=Clock::now();
  const auto before=cpu.instructions;
  std::uint64_t retired=0;
  for(unsigned j=0;j<24;++j) {
    const auto totals=cpu.translated_families();
    retired=std::accumulate(totals.retired.begin(),totals.retired.end(),std::uint64_t{});
    sink=retired;
#if HAVE_GENERATIONS
    const auto lifetime=cpu.jit_generation_histogram();
    for(const auto& bin:lifetime.bins) sink=bin.dispatches;
#endif
  }
  const auto elapsed=ns(start);
  check(before==cpu.instructions && (!Cpu::ether_arm64_host() || retired!=0),"snapshot changed retirement or missed compiled sites");
  std::cout<<"{\"fixture\":\"snapshot\",\"window\":"<<entries<<",\"ns\":"<<elapsed
    <<",\"steps\":0,\"scalar\":0,\"native\":0,\"hits\":0,\"native_blocks\":0,\"state\":["
    <<cpu.instructions<<','<<cpu.clock_cycles()<<','<<cpu.eip<<','<<retired<<"]}\n";
}
}
int main(int argc,char** argv) {
  try {
    check(argc==11,"expected scale, trial and eight window scalar counts");
    const unsigned scale=std::stoul(argv[1]), trial=std::stoul(argv[2]);
    const unsigned slices=std::max(1u,1000000/scale);
    const auto scenarios=[&] {
      record("measured_register_loop",-1,Reg,slices,0,quantum);
      record("native_memory_repeated",-1,Memory,slices,0,quantum);
      record("measured_pause_load",-1,Pause,slices,0,quantum);
      record("scalar_call_ret",-1,Calls,slices*8,0,2);
      snapshots(64);
      snapshots(2048);
    };
    if(trial%2==0) scenarios();
    for(unsigned j=0;j<8;++j) {
      const auto w=trial%2 ? 7-j : j;
      const unsigned scalar_110=std::stoul(argv[3+w]);
      const auto chunks=std::max(1u,(50000000-scalar_110)/scale/quantum);
      const auto pairs=scalar_110/scale/2;
      record("window_register",w,Reg,chunks,pairs,quantum);
      record("window_memory",w,Memory,chunks,pairs,quantum);
    }
    if(trial%2!=0) scenarios();
  } catch(const std::exception& e) { std::cerr<<e.what()<<'\n';return 1; }
}
