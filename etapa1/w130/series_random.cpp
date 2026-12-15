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

#include <iomanip>
static void user(Cpu& c) {
  c.write64(0x1000,0x2007); c.write64(0x2000,0x3007);
  for(unsigned i=0;i<8;++i) c.write64(0x3000+8*i,0x87+(U(i)<<21));
  c.gdtr = {0x2f, 0x14000};
  c.write64(0x14018, 0x00af9b000000ffffULL);
  c.write64(0x14020, 0x00affb000000ffffULL);
  c.write64(0x14028, 0x00cff3000000ffffULL);
  const std::array<std::uint8_t, 18> iret{0x6a, 0x2b, 0x68, 0xf8, 0xff, 0x1e, 0x00, 0x6a, 0x02,
                                          0x6a, 0x23, 0x68, 0x00, 0x00, 0x10, 0x00, 0x48, 0xcf};
  c.memory.write_block(0xa000,iret.data(),iret.size());
  c.eip=0xa000;
  for(unsigned i=0;i<6;++i)scalar(c);
  check(c.cpl()==3 && c.eip==0x100000,"CPL3");
}
static void fuzz(bool ring) {
  auto a=std::make_unique<PcMachine>(32U<<20),b=std::make_unique<PcMachine>(32U<<20);
  boot(*a);boot(*b);
  auto& c=a->cpu;auto& r=b->cpu;
  if(ring){user(c);user(r);}
  std::mt19937_64 rand(1302026+ring);
  constexpr unsigned trials=100000;
  U run=0;
  for(unsigned k=0;k<trials;++k) {
    cases++;
    Bytes v{0x66,0x48,0x0f,0x38,0xf6,0xc7};
    const unsigned length=2+rand()%31;
    for(unsigned j=1;j<length;++j){
      unsigned op=rand()%10;
      auto rex=std::uint8_t(64+(rand()&15));
      auto m=std::uint8_t(192+(rand()&63));
      const std::uint8_t p66=0x66,pf3=0xf3;
      if(op==0) v.insert(v.end(),{0xc4,std::uint8_t((rand()&0xe0)|2),std::uint8_t((rand()&0xf8)|3),0xf6,m});
      else if(op==1) v.insert(v.end(),{rand()%2?p66:pf3,rex,15,56,246,m});
      else if(op==2) {if(rand()&1)v.push_back(p66); v.insert(v.end(),{rex,15,std::uint8_t(64+(rand()&15)),m});}
      else if(op==3) v.insert(v.end(),{rex,std::uint8_t(8*(rand()%7)+1+(rand()&2)),m});
      else if(op==4) v.insert(v.end(),{rex,std::uint8_t(137+(rand()&2)),m});
      else if(op==5) v.insert(v.end(),{rex,15,56,std::uint8_t(203+rand()%3),m});
      else if(op==6) v.insert(v.end(),{p66,rex,15,58,15,m,std::uint8_t(rand())});
      else if(op==7) v.insert(v.end(),{p66,rex,15,112,m,std::uint8_t(rand())});
      else if(op==8) v.insert(v.end(),{p66,rex,15,56,0,m});
      else {constexpr std::uint8_t ops[]={0xfe,0xef,0xdb,0xdf,0xeb,0xd4,0xfa,0xfb,0x6f,0x7f,0x28,0x29,0x10,0x11};v.insert(v.end(),{p66,rex,15,ops[rand()%14],m});}
    }
    load(c,v);load(r,v);
    if(!k){scalar(c);c.eip=code;}
    for(auto& x:c.regs)x=rand();
    for(auto& y:c.xmm) for(auto& x:y)x=rand();
    c.eflags=(rand()&0x8d5)|2;
    r.regs=c.regs; r.xmm=c.xmm; r.eflags=c.eflags;
    unsigned grant=2+rand()%31;
    unsigned n=c.try_laplace_series(k%2?D::Boot:D::Secondary,grant);
    if(n!=std::min(length,grant)){std::cerr<<length<<" "<<n<<" "<<grant<<"\n";check(false,"count");}
    for(unsigned j=0;j<n;++j) scalar(r);
    run+=n;
    bool ok=c.eip==r.eip && c.xmm==r.xmm && c.regs==r.regs && c.eflags==r.eflags &&
      c.last_decoded_bytes()==r.last_decoded_bytes() && c.mxcsr==r.mxcsr && c.cpl()==r.cpl() && !c.fault && !r.fault;
    if(!ok){for(auto x:v)std::cerr<<std::hex<<std::setw(2)<<std::setfill('0')<<unsigned(x);std::cerr<<std::dec<<" grant="<<grant<<" n="<<n<<"\n";}
    check(ok,"differential");
  }
  const auto& s=c.laplace_dispatch_stats().control.series;
  check(s.rings[ring]==run && s.rings[!ring]==0 && s.compiled==trials,"totals");
  std::cout<<"RANDOM_SERIES_PASS cpl="<<c.cpl()<<" seed="<<1302026+ring<<" programs="<<trials<<" steps="<<run<<" mismatches=0"<<std::endl;
}
int main(){fuzz(false);fuzz(true);}
