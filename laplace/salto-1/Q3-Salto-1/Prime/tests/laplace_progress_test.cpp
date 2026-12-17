// Real backedges, same initial state and grant, first decoded then resolved
// by Cpu::try_memory_law_batch. No private hooks, no hand-constructed plan.
#include "pc_machine.hpp"
#include <iostream>
#include <numeric>
#include <random>
#include <chrono>
using namespace cosmic_pc;
using U=std::uint64_t;
using Bytes=std::vector<std::uint8_t>;
constexpr unsigned code=0x18000;
static void check(bool v,const char* msg){if(!v)throw std::runtime_error(msg);}
auto setup(){
  auto m=std::make_unique<PcMachine>();
  m->boot_long_mode_demo();m->run(4000);
  auto& c=m->cpu; check(c.halted&&!c.fault,"boot");
  c.halted=false;c.use_windows_x64_profile();c.enable_page_translation_cache();
  c.set_law_composer(true);c.enable_laplace_circuit(true);c.set_evolution_law(true);
  c.set_memory_law_examine_pace(0);
  m->enable_boot_acceleration();
  return m;
}
int main(int argc,char** argv) {
 try{
  const bool timed=argc==2;
  const bool dispatch=timed && std::string(argv[1])=="--guest";
  auto m=setup(),n=setup();auto& a=m->cpu;auto& b=n->cpu;
  std::mt19937_64 rand(1321202);
  U compared=0,progress=0,total=0,digest=0;
  if(dispatch)a.set_laplace_cycle_mode(Cpu::LaplaceCycleMode::Act);
  auto start=std::chrono::steady_clock::now();
  for(unsigned t=0;t<(dispatch?2048:timed?16000:1024);++t) {
    const bool wide=t&1;
    Bytes v;
    auto op=[&](unsigned x,unsigned y){if(wide)v.push_back(0x48);v.push_back(x);v.push_back(y);};
    op(0x31,0xd8);  // xor rax,rbx
    if(t&2) op(0x21,0xf0); // and rax,rsi
    if(t&4) op(0x09,0xf8); // or rax,rdi
    if(t&8) op(0x89,0xc2); // transient
    op(0xff,0xc9); // dec rcx
    v.push_back(0x75);v.push_back(std::uint8_t(-int(v.size()+1)));
    auto count=unsigned(3+bool(t&2)+bool(t&4)+bool(t&8));
    for(auto& x:a.regs)x=rand();
    a.regs[Cpu::ECX]=20+rand()%237;
    a.materialize_ether_flags();a.eflags=2|(rand()&0x8d5);
    a.eip=code;
    a.memory.write_block(code,v.data(),v.size());
    if(!timed){
      b.regs=a.regs;b.materialize_ether_flags();b.eflags=a.eflags;b.eip=code;
      b.memory.write_block(code,v.data(),v.size());
    }
    const auto before=a.instructions;
    if(dispatch) {
      const U length=a.regs[Cpu::ECX];
      const std::uint8_t halt=0xf4;
      a.memory.write_block(code+v.size(),&halt,1);
      a.halted=false;
      auto x=a.regs[0];auto last=a.regs[Cpu::EDX];
      for(U j=0;j<length;++j) {
        x^=a.regs[3];if(t&2)x&=a.regs[6];if(t&4)x|=a.regs[7];
        if(!wide)x&=0xffffffffU;
        if(t&8)last=x;
      }
      m->run(50000);
      a.materialize_ether_flags();
      check(a.halted && !a.fault && a.instructions-before==length*count+1 && a.eip==code+v.size()+1 &&
            a.regs[0]==x && !a.regs[1] && a.regs[2]==last,"scheduler result");
      ++progress;total+=a.instructions-before;
      digest=digest*131+a.regs[0]+a.regs[2]+a.eflags+a.eip;continue;
    }
    for(unsigned j=0;j<count;++j)check(a.step()==StepResult::Executed,"prefix");
    check(a.eip==code,"backedge");
    const unsigned grant=count*(timed?256:16+rand()%240);
    const auto full=std::min<U>(a.regs[Cpu::ECX]*count,grant);
    auto used=a.try_memory_law_batch(grant);
    check(used<=grant && a.instructions-before==count+used,"grant");
    if(used)++progress;
    // Keep the comparison honest on an older build that declines the job.
    // Always advance the same full interval, even on fallback.
    check(used<=full,"past exit");
    for(;used<full;++used)check(a.step()==StepResult::Executed,"fallback");
    total+=used+count;
    a.materialize_ether_flags();
    digest=digest*131+a.regs[0]+a.regs[1]+a.eflags+a.eip;
    if(!timed) {
      for(unsigned j=0;j<count+used;++j)check(b.step()==StepResult::Executed,"reference");
      b.materialize_ether_flags();
      check(a.eip==b.eip && a.regs==b.regs && a.eflags==b.eflags,"state");
      ++compared;
    }
  }
  auto ns=std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-start).count();
  auto& st=a.evolution_stats();
  std::cout<<"cases="<<progress<<" compared="<<compared<<" trials="<<st.induction_trials
      <<" induction="<<st.induction_steps<<" ordered="<<st.ordered_register_steps
      <<" total="<<total<<" digest="<<digest<<" ns="<<ns;
#ifndef PRIOR
  auto& f=st.bit_induction_by_family;
  std::cout<<" bit="<<st.induction_boolean_steps<<" proofs="<<st.induction_answers<<" fast_trials="<<st.bit_fast_trials<<" fast_answers="<<st.bit_fast_answers;
  for(unsigned j=0;j<retirement::size;++j)if(f[j])std::cout<<' '<<retirement::ids[j]<<'='<<f[j];
  std::cout<<std::endl;
  check(st.induction_boolean_steps==std::accumulate(f.begin(),f.end(),U(0)),"family totals");
  check(st.induction_answers+std::accumulate(st.induction_rejections.begin(),st.induction_rejections.end(),U(0))==st.induction_trials,"trials");
  check((dispatch || st.induction_boolean_steps>0) && progress>900,"missing proof");
#else
  std::cout<<std::endl;
#endif
 }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
