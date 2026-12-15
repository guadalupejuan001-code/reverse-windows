#define main original_130
#include "series_test.cpp"
#undef main

// Learn MOV RAX,[RBX] / CMP RAX,RCX / JNE +8 in CPL3. Keep RIP, code,
// operands and both physical data pages identical across all remappings.
// ARM64 executes the production Terminal entry. Other hosts exercise the
// same program via the portable series guard and report no native hits.
int main() {
  constexpr U frame_a=0x31000, frame_b=0x42000, offset=0x1f0;
  constexpr U address=0x221000+offset, directory=0x3008;
  constexpr U leaf=0x5000+8*((address>>12)&511);
  constexpr U user=0x27, supervisor=0x23, absent=0x26;
  constexpr U first=0x0102030405060708ULL, second=0xa1b2c3d4e5f60718ULL;
  const Bytes wire={0x48,0x8b,0x03,0x48,0x39,0xc8,0x75,0x08};
  auto block=ether_arm64::decode(wire.data(),wire.size(),code);
  ether_arm64::Terminal law;
  check(block.size==wire.size() && block.count==3 && law.infer(block) && law.memory,
        "a one-load Terminal is required");
  auto fast=std::make_unique<PcMachine>(32U<<20), slow=std::make_unique<PcMachine>(32U<<20);
  boot(*fast,true);boot(*slow);
  auto& c=fast->cpu;
  auto& r=slow->cpu;
  c.set_law_composer(true);
  const bool native=Cpu::ether_arm64_host();
  for(auto* v:{&c,&r}) {
    check(v->cr3==0x1000,"unexpected demo root");
    v->write64(0x1000,0x2000|user);
    v->write64(0x2000,0x3000|user);
    v->write64(0x3000,0x4000|user);
    v->write64(directory,0x5000|user);
    // Keep the demo IDT mapped. A nested missing IDT page would overwrite CR2.
    v->write64(0x4000,supervisor);
    v->write64(0x4000+8*(code>>12),code|user);
    v->write64(leaf,frame_a|user);
    v->write64(frame_a+offset,first);
    v->write64(frame_b+offset,second);
    load(*v,wire);
    v->segments[Cpu::CS]|=3;
    v->segments[Cpu::SS]|=3;
    check(v->cpl()==3,"CPL3");
  }
  const auto& ev=c.evolution_stats();
  unsigned hits=0,remaps=0,denials=0,native_runs=0,portable_runs=0;
  const auto start=[&] {
    ++cases;
    for(auto* v:{&c,&r}) {
      v->regs.fill(0);
      v->regs[Cpu::EAX]=~U(0);
      v->regs[Cpu::EBX]=address;
      v->regs[Cpu::ECX]=first;
      v->eip=code; v->eflags=0x8d7;
      v->cr2=0x1234; v->fault.reset(); v->halted=false;
    }
  };
  const auto compare=[&] {
    check(c.regs==r.regs && c.eflags==r.eflags && c.eip==r.eip &&
          c.cr2==r.cr2 && c.segments==r.segments && c.instructions==r.instructions,
          "architectural difference");
  };
  const auto run=[&] {
    return native?c.try_ether_arm64_block(block.count):c.try_laplace_series(D::Boot,block.count);
  };
  // The portable dispatcher learns the site at a scalar boundary.
  start();
  for(unsigned i=0;i<block.count;++i){scalar(c);scalar(r);}
  compare();
  auto valid=[&](U value,bool changed=false) {
    start();
    const auto old=ev.terminal_read_steps, trials=ev.terminal_trials;
    const auto n=run();
    check(n==block.count,"read did not retire a whole block");
    if(native) ++native_runs; else ++portable_runs;
    c.materialize_ether_flags();
    for(unsigned i=0;i<block.count;++i)scalar(r);
    compare();
    check(!c.fault && !c.halted && c.regs[Cpu::EAX]==value &&
          c.eip==code+wire.size()+(value!=first?8:0),"wrong data or branch");
    if(native && changed)
      check(ev.terminal_trials==trials+1 && ev.terminal_read_steps==old,
            "a changed mapping must miss the learned entry");
    if(ev.terminal_read_steps!=old){
      check(native && ev.terminal_read_steps==old+n,"incorrect read hit accounting");
      ++hits;
    }
  };
  auto warm=[&](U value) {
    for(unsigned i=0;i<32;++i)valid(value);
    const auto old=hits;
    valid(value);
    check(!native || hits==old+1,"no hot Terminal immediately before changing page tables");
  };
  auto edit=[&](U slot,U entry,U watched) {
    const auto version=c.memory.watch_code_page(watched);
    check(version!=0,"missing physical version");
    const auto epoch=c.memory.page_table_epoch();
    for(auto* v:{&c,&r})v->write64(slot,entry);
    check(c.memory.code_page_version(watched)==version,"data page changed during remapping");
    check(c.memory.page_table_epoch()!=epoch,"page-table write not observed");
  };
  auto denied=[&](unsigned error) {
    start();
    const auto old=ev.terminal_read_steps, trials=ev.terminal_trials;
    const auto initial=c.regs;
    check(run()==0,"denied read retired");
    c.materialize_ether_flags();
    compare();
    check(!c.fault && !c.halted && ev.terminal_read_steps==old &&
          (!native || ev.terminal_trials==trials+1),"denial must reach and reject Terminal");
    for(auto* v:{&c,&r}) {
      check(v->step()==StepResult::Faulted && v->fault && v->fault->code==FaultCode::PageFault,
            "expected scalar #PF");
      check(v->fault->error_code==error && v->fault->linear_address==address &&
            v->cr2==address && v->eip==code && v->fault->eip==code && v->regs==initial,
            "wrong page fault or incomplete rollback");
    }
    compare();
    ++denials;
  };

  warm(first);
  edit(leaf,frame_b|user,frame_a);
  valid(second,true);++remaps;
  warm(second);
  edit(leaf,frame_a|user,frame_b);
  valid(first,true);++remaps;
  for(unsigned i=0;i<3;++i) {
    warm(first);
    const U slot=i==2?directory:leaf;
    const U target=i==2?0x5000:frame_a;
    // Deny with U/S at the leaf, clear Present, then deny with U/S at the parent.
    edit(slot,target|(i==1?absent:supervisor),frame_a);
    denied(i==1?4:5);
    for(auto* v:{&c,&r})v->write64(slot,target|user);
    valid(first);
  }
  warm(first);
  std::cout<<"PAGING_PASS checks="<<checks<<" cases="<<cases<<" remaps="<<remaps
           <<" denied="<<denials<<" native="<<native_runs<<" portable="<<portable_runs
           <<" terminal_hits="<<hits<<" terminal_trials="<<ev.terminal_trials<<std::endl;
}
