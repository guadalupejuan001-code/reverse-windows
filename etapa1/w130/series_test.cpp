// Run exactly the same guest programs with scalar retirement and Laplace.
// No Windows bytes or addresses are needed for these tests.
#include "pc_machine.hpp"
#include <iostream>
#include <random>
#include <stdexcept>
#include <vector>
using namespace cosmic_pc;
using D=LaplaceDispatch;
using G=LaplaceGovernor;
using U=std::uint64_t;
using Bytes=std::vector<std::uint8_t>;
using Clock=std::chrono::steady_clock;
constexpr U code=0x20000, data0=0x21000;
static unsigned checks=0, cases=0, steps=0;
static void check(bool ok,const char* why) {
  ++checks;
  if(!ok) {std::cerr<<"case "<<cases<<" check "<<checks<<" ";throw std::runtime_error(why);}
}
static void boot(PcMachine& pc,bool native=false) {
  pc.boot_long_mode_demo();
  pc.run(4000);
  auto& c=pc.cpu;
  check(c.halted && !c.fault && c.is_long_mode(),"boot");
  c.use_windows_x64_profile(); c.halted=false;
  c.enable_page_translation_cache();
  c.memory.enable_code_page_versions(true);
  c.cr4|=0x200; c.cr0&=~U(12);
  c.set_laplace_cycle_mode(Cpu::LaplaceCycleMode::Act);
  if(native && Cpu::ether_arm64_host()) c.enable_ether_arm64_blocks();
  pc.enable_boot_acceleration();
  check(c.directing(),"director disabled");
}
static void load(Cpu& c,const Bytes& bytes) {
  c.memory.write_block(code,bytes.data(),bytes.size());
  const std::uint8_t hlt=0xf4; c.memory.write_block(code+bytes.size(),&hlt,1);
  c.eip=code; c.halted=false;
}
static void scalar(Cpu& c) { check(c.step()==StepResult::Executed,"scalar failed"); }
static void pairs() {
  auto a=std::make_unique<PcMachine>(),b=std::make_unique<PcMachine>();
  boot(*a); boot(*b);
  auto& c=a->cpu; auto& ref=b->cpu;
  std::mt19937_64 rng(130);
  struct Program {unsigned count; Bytes bytes; bool write=false;};
  std::vector<Program> programs={
    {6,{0xc4,0xe2,0xfb,0xf6,0x19,0x66,0x48,0x0f,0x38,0xf6,0xf0,0xf3,0x48,0x0f,0x38,0xf6,0xeb,
         0xc4,0xe2,0xfb,0xf6,0x59,8,0x66,0x4c,0x0f,0x38,0xf6,0xd0,0xf3,0x4c,0x0f,0x38,0xf6,0xdb}},
    {5,{0xc4,0xe2,0x7b,0xf6,0xc2,0x66,0x0f,0x38,0xf6,0x41,4,0xf3,0x0f,0x38,0xf6,0xc8,
        0x48,0x13,0xc3,0x45,0x19,0xd3}},
    {5,{0x4c,0x8b,0x44,0x54,0xe0,0x49,0x89,0xc1,0x4d,0x31,0xd2,0x45,0x0f,0x44,0xc8,0x66,0x0f,0x45,0xc3}},
    {6,{0x0f,0x38,0xcb,0xd1,0x66,0x0f,0x70,0xc0,0x0e,0x0f,0x38,0xcc,0x19,
        0x66,0x0f,0x3a,0x0f,0xc3,4,0x0f,0x38,0xcd,0xe3,0x66,0x0f,0xfe,0xc4}},
    {6,{0xf3,0x44,0x0f,0x6f,0x41,1,0x66,0x44,0x0f,0x38,0x00,0xc2,0x66,0x0f,0xef,0xf1,
        0x66,0x0f,0x3a,0x0f,0xc0,35,0x0f,0x28,0xc4,0x66,0x44,0x0f,0x7f,0xc2}},
    {4,{0x0f,0x10,0x01,0x0f,0x10,0x49,16,0x0f,0x10,0x51,32,0x0f,0x10,0x59,48}},
    {4,{0x0f,0x29,0x01,0x0f,0x29,0x49,16,0x0f,0x29,0x51,32,0x0f,0x29,0x59,48},true},
    {3,{0x66,0x0f,0xe7,0x01,0x66,0x0f,0xe7,0x49,16,0x66,0x0f,0xe7,0x51,32},true},
    {3,{0x48,0x89,0x01,0x48,0x89,0x59,8,0x48,0x89,0x51,16},true},
    {3,{0x0f,0x11,0x41,1,0x0f,0x11,0x49,17,0x0f,0x11,0x51,33},true},
    {5,{0x48,0x8b,0x01,0x48,0x8b,0x59,8,0x4c,0x8b,0x81,16,0,0,0,0x48,0x03,0xc3,0x48,0x2b,0xd8}},
    {3,{0xf3,0x48,0x0f,0x38,0xf6,0x01,0x66,0x48,0x0f,0x38,0xf6,0x59,8,0x0f,0x42,0xd0}}
  };
  for(auto& sample:programs) {
    load(c,sample.bytes); load(ref,sample.bytes);
    c.regs[Cpu::ECX]=data0; c.regs[Cpu::ESP]=data0+32; c.regs[Cpu::EDX]=0;
    scalar(c);
    for(unsigned it=0;it<256;++it) {
      ++cases;
      for(auto& v:c.regs) v=it==0?~U(0):rng();
      for(auto& x:c.xmm) for(auto& k:x) k=rng();
      c.regs[Cpu::ECX]=data0;
      if(sample.count==5 && sample.bytes[0]==0x4c) {c.regs[Cpu::ESP]=data0+32;c.regs[Cpu::EDX]=8;}
      c.eflags=(rng()&0x8d5)|2;
      c.eip=ref.eip=code; ref.regs=c.regs; ref.xmm=c.xmm; ref.eflags=c.eflags;
      std::array<std::uint8_t,128> left,right;
      for(auto& v:left) v=rng();
      for(auto cpu:{&c,&ref}) cpu->memory.write_block(data0,left.data(),left.size());
      const auto grant=2+it%(sample.count-1);
      const U then=c.instructions;
      const auto totals=c.batch_families().retired, ordinary=ref.scalar_families();
      const auto e=c.retired_escapes(), f=ref.retired_escapes();
      check(c.series_candidate(),"missing learned site");
      auto n=c.try_laplace_series(it&1?D::Secondary:D::Boot,grant);
      check(n==grant && c.instructions==then+n,"grant");
      steps+=n;
      for(unsigned i=0;i<n;++i) scalar(ref);
      check(c.regs==ref.regs && c.xmm==ref.xmm && c.eflags==ref.eflags && c.eip==ref.eip &&
        c.last_decoded_bytes()==ref.last_decoded_bytes() && !c.fault && !c.halted &&
        c.mxcsr==ref.mxcsr && c.segments==ref.segments,"architectural difference");
      for(unsigned i=0;i<totals.size();++i)
        check(c.batch_families().retired[i]-totals[i]==ref.scalar_families()[i]-ordinary[i],"family mismatch");
      for(unsigned j=0;j<2;++j) for(unsigned i=0;i<256;++i)
        check(c.retired_escapes().bins[j][i]-e.bins[j][i]==ref.retired_escapes().bins[j][i]-f.bins[j][i],"escape mismatch");
      c.memory.read_block(data0,left.data(),left.size()); ref.memory.read_block(data0,right.data(),right.size());
      check(left==right,"changed bytes");
    }
  }
  auto& control=c.laplace_dispatch_stats().control;
  const auto& s=control.series;
  check(s.products && s.adx && s.sha && s.vectors && s.other && s.reads && s.writes && s.reused,"coverage");
  check(s.products+s.adx+s.sha+s.vectors+s.other==steps && control.work[G::Series].steps==steps &&
        s.paths[0]+s.paths[1]+s.paths[2]==steps && s.rings[0]+s.rings[1]==steps,"double count");
  std::cout<<"SERIES_EQUIVALENCE_PASS cases="<<cases<<" steps="<<steps<<" checks="<<checks
           <<" plans="<<s.compiled<<" reused="<<s.reused<<" read="<<s.reads<<" written="<<s.writes<<std::endl;
}
static void guards() {
  auto machine=std::make_unique<PcMachine>(); boot(*machine);
  auto& c=machine->cpu;
  const Bytes adx{0x66,0x48,0x0f,0x38,0xf6,0xc3,0xf3,0x48,0x0f,0x38,0xf6,0xf7};
  load(c,adx);
  check(c.try_laplace_series(D::Boot,20)==0,"cold site");
  scalar(c); c.eip=code;
  const auto decline=[&](D::Path path=D::Boot,unsigned grant=16,Clock::time_point time=Clock::time_point::max()){
    const auto regs=c.regs;
    const auto xmm=c.xmm;
    const auto flags=c.eflags;
    const auto start=c.instructions;
    const auto ip=c.eip;
    const auto cr2=c.cr2;
    const auto decoded=c.last_decoded_bytes();
    std::array<std::uint8_t,256> a,b;
    c.memory.read_block(data0,a.data(),a.size());
    check(!c.try_laplace_series(path,grant,time),"should decline");
    c.memory.read_block(data0,b.data(),b.size());
    check(!c.fault && !c.halted && ip==c.eip && start==c.instructions && c.regs==regs && c.xmm==xmm &&
      c.eflags==flags && c.cr2==cr2 && c.last_decoded_bytes()==decoded && a==b,"decline changed guest");
  };
  decline(D::Boot,1); decline(D::Boot,16,Clock::now());
  c.eflags|=Cpu::TF; decline(); c.eflags&=~Cpu::TF;
  c.oracle_before_step=[](Cpu&){}; decline(); c.oracle_before_step={};
  check(c.try_laplace_series(D::Boot,2)==2,"valid pair");
  load(c,{0x0f,0x0b}); decline();
  load(c,{0xf0,0x48,0x01,0x01,0x48,0x01,0xd1}); decline();
  load(c,{0x48,0x8b,0x09,0x48,0x8b,0x01}); decline();
  load(c,{0x48,0x8b,0x09,0x90}); decline();
  load(c,{0x0f,0x29,0x01,0x0f,0x29,0x49,16});
  for(U addr:{data0+1,data0+4096-16,code,U(0xfee00000),U(0x800000000000),U(0x44000000)}) {
    c.regs[Cpu::ECX]=addr; decline();
  }
  c.regs[Cpu::ECX]=data0; decline(D::Lane);
  c.cr0|=8; decline(); c.cr0&=~U(8);
  load(c,{0x48,0x8b,0x01,0x48,0x8b,0x1e});
  c.regs[Cpu::ESI]=0x44000000; decline();
  load(c,adx);
  check(c.memory.promote_lane_page(code),"lane prep");
  {
    Cpu::RamLane own(c);
    check(c.try_laplace_series(D::Lane,2)==2,"register lane");
  }
  c.set_laplace_cycle_mode(Cpu::LaplaceCycleMode::Observe); load(c,adx); scalar(c); c.eip=code;
  check(!c.series_candidate(),"observe training"); decline();
  c.set_laplace_cycle_mode(Cpu::LaplaceCycleMode::Act); decline();
  scalar(c); c.eip=code;
  unsigned time=0,advances=0;
  machine->device_step_hook=[&]{++time;};
  machine->device_batch_limit_hook=[](unsigned n){return std::min(n,2U);};
  machine->device_batch_advance_hook=[&](unsigned extra){check(extra<=1,"grant overflow"); time+=extra; ++advances;};
  const U before=c.instructions;
  machine->run(2);
  check(c.instructions==before+2 && time==2 && advances==1,"device accounting");
  std::cout<<"SERIES_GUARDS_PASS checks="<<checks<<" guards="<<c.laplace_dispatch_stats().control.series.guards
           <<" lane="<<c.laplace_dispatch_stats().control.series.paths[D::Lane]<<std::endl;
}
static void timing() {
  auto machine=std::make_unique<PcMachine>(); boot(*machine,true);
  auto& c=machine->cpu;
  Bytes b;
  for(unsigned i=0;i<4;++i) {
    b.insert(b.end(),{0xc4,0xe2,0xfb,0xf6,0x5e,std::uint8_t(i*8),0x66,0x4c,0x0f,0x38,0xf6,
        std::uint8_t(0xc0+8*i),0xf3,0x4c,0x0f,0x38,0xf6,std::uint8_t(0xe3+8*i)});
  }
  b.insert(b.end(),{0x48,0xff,0xc9,0x75,std::uint8_t(-5-int(b.size()))});
  std::array<std::uint8_t,32> input;
  for(unsigned i=0;i<input.size();++i) input[i]=37*i;
  c.memory.write_block(data0,input.data(),input.size());
  cosmic_pc::BusMutex mutex; std::unique_lock<cosmic_pc::BusMutex> lock(mutex);
  std::array<std::vector<U>,2> times;
  decltype(c.regs) regs{};
  unsigned flags=0;
  constexpr unsigned rounds=10000, expected=rounds*14;
  for(unsigned t=0;t<12;++t) {
    const bool on=(t+t/2)&1;
    PcMachine::set_disabled_batches(on?0:PcMachine::kOffSeries);
    load(c,b); c.eflags=2; c.regs.fill(0);
    c.regs[Cpu::EDX]=0xf123456789abcdefULL; c.regs[Cpu::ESI]=data0; c.regs[Cpu::ECX]=rounds;
    const auto before=c.instructions;
    const auto start=D::now();
    for(unsigned i=0;i<expected/10000;++i) machine->run(10000,Clock::time_point::max(),false,&lock);
    const auto ns=D::now()-start;
    check(!c.fault && c.instructions-before==expected && c.eip==code+b.size() && !c.regs[Cpu::ECX],"loop");
    c.materialize_ether_flags();
    if(!t) {regs=c.regs;flags=c.eflags;}
    else check(c.regs==regs && c.eflags==flags,"loop result");
    if(t>=2) times[on].push_back(ns);
  }
  PcMachine::set_disabled_batches(0);
  const auto& m=c.laplace_dispatch_stats().control.work[G::Series];
  check(m.hits && m.steps>=rounds*10,"no automatic dispatch");
  for(auto& v:times)std::sort(v.begin(),v.end());
  std::cout<<"SERIES_AB_PASS native="<<Cpu::ether_arm64_host()<<" guest_steps="<<expected<<" repeats=5 off_ns="
    <<times[0][2]<<" on_ns="<<times[1][2]<<" hits="<<m.hits<<" series_steps="<<m.steps<<" checks="<<checks<<std::endl;
}
int main(){pairs();guards();timing();}
