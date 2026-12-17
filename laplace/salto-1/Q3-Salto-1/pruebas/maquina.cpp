// Test the normal PcMachine dispatcher against the *same* x86-64 loop
// running on the host, as well as against Q3 and a direct host formula.
// Linux x86-64, System V ABI, C++17, GCC or Clang.
#include "pc_machine.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <vector>

using cosmic_pc::Cpu;
using cosmic_pc::PcMachine;
using U = std::uint64_t;
using W = unsigned __int128;
using B = std::uint8_t;
using Clock = std::chrono::steady_clock;
using Values = std::array<U,6>;
using Regs = std::array<U,16>;
constexpr U entry=0x40000;
constexpr unsigned cost=6;
constexpr unsigned indexes[]={Cpu::EAX,Cpu::EDX,Cpu::R8,Cpu::R9,Cpu::R10,Cpu::R11};

extern "C" void native_loop(U*,U);
extern "C" const B loop_begin[],loop_end[];
asm(R"(
.text
.p2align 5
.globl native_loop
.type native_loop,@function
native_loop:
  movq 0(%rdi),%rax
  movq 8(%rdi),%rdx
  movq 16(%rdi),%r8
  movq 24(%rdi),%r9
  movq 32(%rdi),%r10
  movq 40(%rdi),%r11
  movq %rsi,%rcx
.p2align 5
.globl loop_begin
.hidden loop_begin
loop_begin:
  addq %r8,%rax
  adcq %r9,%rdx
  addq %r10,%r8
  adcq %r11,%r9
  subq $1,%rcx
  jnz loop_begin
.globl loop_end
.hidden loop_end
loop_end:
  pushfq
  popq %rsi
  movq %rax,0(%rdi)
  movq %rdx,8(%rdi)
  movq %r8,16(%rdi)
  movq %r9,24(%rdi)
  movq %r10,32(%rdi)
  movq %r11,40(%rdi)
  movq %rcx,48(%rdi)
  movq %rsi,56(%rdi)
  ret
.size native_loop,.-native_loop
)");

void need(bool b,const char* why) { if(!b)throw std::runtime_error(why); }
auto elapsed(Clock::time_point t) {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-t).count();
}
Values seed(unsigned j) {
  return {0xfefabcde4536495bULL+j,0x89cbb55c387de7a3ULL*(j+1),
          0xe17adbd175b6e081ULL^j,0xa919bb5d2875b489ULL-j,
          0xd0bcae4dbd7525a7ULL+j*2,0xfe55079b726b2af2ULL+j};
}
__attribute__((noinline)) void closed(U* r,U n) {
  const W a=W(r[1])<<64|r[0], b=W(r[3])<<64|r[2], d=W(r[5])<<64|r[4];
  const W end_a=a+n*b+(W(n)*(n-1)/2)*d,end_b=b+n*d;
  r[0]=U(end_a);r[1]=U(end_a>>64);r[2]=U(end_b);r[3]=U(end_b>>64);
  // Force each repetition to consume fresh memory and publish the result.
  asm volatile("" ::: "memory");
}
using Native=std::array<U,8>;
Native host(const Values& x,unsigned rounds,double& ns) {
  Native r{};
  std::copy(x.begin(),x.end(),r.begin());
  const auto t=Clock::now();
  native_loop(r.data(),rounds);
  ns=double(elapsed(t));
  need(!r[6] && (r[7]&0x8d5)==0x44,"native flags");
  return r;
}

std::unique_ptr<PcMachine> setup(const Values& x,unsigned rounds,bool jump) {
  auto m=std::make_unique<PcMachine>(4U<<20);
  auto& c=m->cpu;
  m->boot_long_mode_demo();
  m->run(4000);
  need(c.is_long_mode() && c.halted && !c.fault,"boot");
  c.enable_page_translation_cache();
  c.enable_ether_arm64_blocks(false);
  m->enable_boot_acceleration();
  c.set_law_composer(true); c.set_composer_first(true); c.enable_laplace_circuit(true);
  c.set_laplace_cycle_mode(Cpu::LaplaceCycleMode::Act);
  need(c.laplace_connected(),"Laplace inactive");
  c.enable_quantum_x86(true); c.enable_salto(jump);
  const auto length=std::uintptr_t(loop_end)-std::uintptr_t(loop_begin);
  need(length>=18 && length<=22,"loop layout");
  c.memory.write_block(entry,loop_begin,length);
  const B hlt=0xf4;
  c.memory.write_block(entry+length,&hlt,1);
  c.eip=entry;c.eflags=2;c.halted=false;
  c.regs[Cpu::ECX]=rounds;
  for(unsigned i=0;i<6;++i)c.regs[indexes[i]]=x[i];
  return m;
}

struct Run {
  Regs regs;
  U rip,flags,steps,cycles,projected,batches,degree,carry,calls;
  double ns;
};
Run guest(const Values& x,unsigned rounds,unsigned grant,bool jump) {
  auto m=setup(x,rounds,jump);
  auto& c=m->cpu;
  const auto start=c.instructions,clock=c.clock_cycles();
  const auto prev=c.quantum_x86_stats();
  const auto before=c.state_vector_interpreter_stats().projected_steps;
  const unsigned steps=rounds*cost+1;
  const auto t=Clock::now();
  while(!c.fault && !c.halted && c.instructions-start<steps) {
    const auto n=c.instructions;
    const auto allowance=std::min(grant,steps-unsigned(n-start));
    m->run(allowance);
    need(c.instructions>n && c.instructions-n<=allowance,"grant");
  }
  const auto ns=elapsed(t);
  const auto s=c.quantum_x86_stats();
  need(!c.fault && c.halted && c.instructions-start==steps && c.eflags==0x46 &&
       c.eip==entry+(std::uintptr_t(loop_end)-std::uintptr_t(loop_begin))+1,"guest exit");
  const auto projected=s.salto_steps-prev.salto_steps, carry=s.carry_steps-prev.carry_steps;
  need(projected+carry<=steps && projected==c.state_vector_interpreter_stats().projected_steps-before,
       "double counting");
  need((jump && grant>=8*cost)==(projected>0),"unexpected Salto coverage");
  need(jump || carry,"Q3 not dispatched");
  return {c.regs,c.eip,c.eflags,c.instructions-start,c.clock_cycles()-clock,projected,
          s.salto_batches-prev.salto_batches,s.salto_max_degree,carry,s.alu_calls-prev.alu_calls,double(ns)};
}

void cuts() {
  // A changing outside input, at the first interruptible boundary. At each
  // cut, including cuts inside the instruction sequence, compare to step().
  unsigned cases=0;
  U accepted=0;
  for(unsigned grant:{1u,7u,64u,191u,192u,197u,198u,199u,200u,201u,202u,203u,204u,3071u,8192u}) {
    constexpr unsigned rounds=1367;
    auto m=setup(seed(grant),rounds,true),s=setup(seed(grant),rounds,false);
    auto& c=m->cpu;
    auto& d=s->cpu;
    d.enable_quantum_x86(false);
    bool mutate=true;
    while(!c.halted) {
      const auto start=c.instructions;
      m->run(grant);
      need(c.instructions>start && c.instructions-start<=grant,"cut steps");
      while(d.instructions<c.instructions) {
        const auto prior=d.instructions;
        d.step();
        need(d.instructions==prior+1,"reference progress");
      }
      need(c.regs==d.regs && c.eflags==d.eflags && c.eip==d.eip && c.halted==d.halted &&
           c.clock_cycles()==d.clock_cycles() && c.xmm==d.xmm && c.segments==d.segments &&
           !c.fault && !d.fault,"intermediate state");
      ++cases;
      if(mutate && !c.halted) {
        c.regs[Cpu::R10]^=0xda1129cbe7180931ULL;
        d.regs[Cpu::R10]^=0xda1129cbe7180931ULL;
        mutate=false;
      }
    }
    accepted+=c.quantum_x86_stats().salto_batches;
  }
  need(accepted,"partial projections");
  // The backedge was taken, but an observer, deadline or code edit must
  // prevent use of the earlier loop. Re-read the executable bytes.
  auto m=setup(seed(55),1500,true);
  auto& c=m->cpu;
  for(unsigned i=0;i<cost;++i)c.step();
  need(c.state_vector_batch_candidate(),"backedge");
  const auto input=c.regs;
  const auto prior=c.instructions;
  c.eflags|=Cpu::TF;
  need(!c.try_state_vector_batch(8192),"single-step");
  c.eflags&=~Cpu::TF;
  need(!c.try_state_vector_batch(8192,Clock::now()-std::chrono::seconds(1)),"expired deadline");
  const B nop=0x90; c.memory.write_block(entry,&nop,1);
  need(!c.try_state_vector_batch(8192) && input==c.regs && c.instructions==prior &&
       !c.quantum_x86_stats().salto_batches,"modified code");
  std::cerr<<"CUTS_PASS grants=15 boundaries="<<cases<<" batches="<<accepted
           <<" external_change=1 trap=1 deadline=1 code_edit=1 differences=0\n";
}

void flags_and_branch() {
  unsigned tests=0;
  // SUB with carry propagation, extended registers, short and near JNZ,
  // counter wrap of sign/low nibble, 32-bit zeroing and a possible CMP.
  for(unsigned cfg=0;cfg<16;++cfg) {
    const bool wide=cfg&1,wide_count=cfg&2,cmp=cfg&4,far=cfg&8;
    std::vector<B> code{B(wide?0x4c:0x44),0x29,0xc0,B(wide?0x4c:0x44),0x19,0xca};
    if(wide_count)code.push_back(0x48);
    code.insert(code.end(),{0x83,0xe9,1});
    if(cmp) {
      if(wide_count)code.push_back(0x48);
      code.insert(code.end(),{0x83,0xf9,0});
    }
    if(far)code.insert(code.end(),{0x0f,0x85,B(0u-unsigned(code.size())-6),255,255,255});
    else code.insert(code.end(),{0x75,B(0u-unsigned(code.size())-2)});
    const unsigned count=4+unsigned(cmp);
    const U sign=U(1)<<(wide_count?63:31);
    for(U left:{U(0),U(1),U(15),U(16),U(255),sign-1,sign}) {
      auto fast=setup(seed(cfg),64,true),ref=setup(seed(cfg),64,false);
      auto& c=fast->cpu; auto& d=ref->cpu;
      d.enable_quantum_x86(false);
      for(auto cpu:{&c,&d}) {
        cpu->memory.write_block(entry,code.data(),code.size());
        cpu->regs[Cpu::ECX]=(left+9)|(wide_count?0:0xa5a5a5a500000000ULL);
        cpu->eflags=2|Cpu::DF|Cpu::CF|Cpu::AF;
        for(unsigned i=0;i<count;++i)cpu->step();
      }
      const auto n=c.try_state_vector_batch(9*count-1);
      need(n==8*count && c.quantum_x86_stats().salto_steps==n,"full-round branch");
      for(unsigned i=0;i<n;++i)d.step();
      need(c.eip==d.eip && c.eflags==d.eflags && c.regs==d.regs &&
           c.clock_cycles()==d.clock_cycles() && c.instructions==d.instructions &&
           !c.fault && !d.fault && c.regs[Cpu::ECX]==left,"flags/exit");
      ++tests;
    }
  }
  std::cerr<<"FLAGS_PASS cases="<<tests<<" differences=0\n";
}

int main() try {
  flags_and_branch();
  cuts();
  constexpr unsigned samples=15;
  std::cout<<"grant,rounds,pair,first,steps,q3_ns,salto_ns,native_loop_ns,native_formula_mean_ns,salto_steps,batches,degree,q3_carry_steps,salto_carry_steps,q3_alu,salto_alu\n";
  for(unsigned grant:{64u,8190u,8192u,49152u}) {
    constexpr unsigned rounds=1048576;
    for(unsigned k=0;k<=samples;++k) {
      const auto x=seed(k);
      Run a{},b{}; Native r{}; double ns=0;
      // Rotate the three paths and reverse their order in alternating groups.
      unsigned first=0;
      for(unsigned i=0;i<3;++i) {
        unsigned mode=(k+(k/3%2 ? 2*i : i))%3;
        if(!i)first=mode;
        if(!mode)a=guest(x,rounds,grant,false);
        if(mode==1)b=guest(x,rounds,grant,true);
        if(mode==2)r=host(x,rounds,ns);
      }
      need(a.regs==b.regs && a.rip==b.rip && a.flags==b.flags && a.steps==b.steps &&
           a.cycles==b.cycles,"mode-dependent guest state");
      for(unsigned i=0;i<6;++i)need(r[i]==b.regs[indexes[i]],"native result");
      need(b.regs[Cpu::ECX]==r[6] && (b.flags&0x8d5)==(r[7]&0x8d5),"native flags");
      Values y;
      constexpr unsigned repeat=32768;
      auto t=Clock::now();
      for(unsigned i=0;i<repeat;++i) { y=x;closed(y.data(),rounds); }
      const auto formula=double(elapsed(t))/repeat;
      need(std::equal(y.begin(),y.end(),r.begin()),"native formula");
      if(!k)continue;
      std::cout<<std::setprecision(12)<<grant<<','<<rounds<<','<<k<<','<<first<<','<<a.steps
               <<','<<a.ns<<','<<b.ns<<','<<ns<<','<<formula<<','<<b.projected<<','<<b.batches
               <<','<<b.degree<<','<<a.carry<<','<<b.carry<<','<<a.calls<<','<<b.calls<<'\n'<<std::flush;
    }
  }
  std::cerr<<"MACHINE_PASS grants=4 samples="<<samples<<" native_bytes=";
  for(auto p=loop_begin;std::uintptr_t(p)<std::uintptr_t(loop_end);++p)
    std::cerr<<std::hex<<std::setw(2)<<std::setfill('0')<<unsigned(*p);
  std::cerr<<" differences=0\n";
} catch(const std::exception& e) { std::cerr<<"MACHINE_FAIL "<<e.what()<<'\n';return 1; }
