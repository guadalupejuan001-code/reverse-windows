// Run real REP in seeded QRAM, with and without Laplace sizing the grant.
#include "pc_machine.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <vector>
using namespace cosmic_pc;
using Mode = Cpu::LaplaceCycleMode;
using Clock = std::chrono::steady_clock;
static constexpr unsigned base=0x60000, src=0x70000, code=0xa000, page=4096;
static unsigned checks;
static void check(bool v, const char* msg) { ++checks; if (!v) throw std::runtime_error(msg); }
static void setup(PcMachine& pc, bool field) {
  pc.cpu.memory.configure_seeded_field(0x9732504ab21f98ULL, 1U<<20, field);
  pc.boot_long_mode_demo();
  pc.run(4000);
  auto& c=pc.cpu;
  check(c.is_long_mode() && c.halted && !c.fault && c.memory.field_writes()==field, "boot or field");
  c.halted=false;
  c.enable_page_translation_cache();
  pc.enable_boot_acceleration();
}
struct Stats { std::uint64_t scalar=0, batched=0, rejects=0, ns=0, largest=0; };
static Stats exercise(Cpu& c, unsigned width, bool copy, bool backwards, bool overlap, unsigned bytes, unsigned grant, Mode mode, bool scalar) {
  std::vector<std::uint8_t> data(4*page);
  std::uint32_t seed=0x9e3779b9;
  for(auto& x:data) { seed=1664525U*seed+1013904223U; x=std::uint8_t(seed>>24); }
  c.set_laplace_cycle_mode(mode);
  c.halted=false;
  for (auto pos:{base,src}) {
    c.memory.write_block(pos,data.data(),data.size());
    for(unsigned i=0;i<4;++i)check(c.memory.promote_lane_page(pos+i*page),"prepare private pages");
  }
  std::vector<std::uint8_t> ins{0xf3};
  if(width==2)ins.push_back(0x66);
  if(width==8)ins.push_back(0x48);
  ins.push_back(std::uint8_t((copy ? 0xa4 : 0xaa)+(width>1)));
  c.memory.write_block(code,ins.data(),ins.size());
  c.eip=code; c.eflags=2; c.set_flag(Cpu::DF,backwards);
  c.regs[Cpu::EAX]=0xefa23481970284a1ULL;
  c.regs[Cpu::ECX]=bytes/width;
  const auto start=page+(backwards ? bytes-width : 0);
  c.regs[Cpu::EDI]=base+start;
  c.regs[Cpu::ESI]=overlap ? base+start+(backwards ? 2*int(width) : -2*int(width)) : src+start;
  const auto n=c.instructions;
  Stats stats;
  const auto sized=c.laplace_dispatch_stats().sized_rep_elements;
  const auto before=c.rep_refusals()[unsigned(Cpu::RepRefusal::Lane)];
  // One ordinary step warms paging and supplies the REP decode.
  check(c.step()==StepResult::Executed,"first element");
  const auto then=Clock::now();
  const auto run=[&] {
    while (c.regs[Cpu::ECX]) {
      if(!scalar && c.rep_batch_candidate()){
        if(auto done=c.try_rep_batch(grant)){
          check(done<=grant && done*width==c.last_rep_batch_bytes(),"grant or width");
          stats.batched+=done;
          stats.largest=std::max(stats.largest,std::uint64_t(done*width));
          continue;
        }
      }
      check(c.step()==StepResult::Executed,"ordinary element");
      ++stats.scalar;
    }
  };
  if(scalar)run();else{Cpu::RamLane lane(c);run();}
  stats.ns=std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-then).count();
  stats.rejects=c.rep_refusals()[unsigned(Cpu::RepRefusal::Lane)]-before;
  check(c.instructions-n==bytes/width && c.eip==code+ins.size() && !c.fault,"retirement");
  check(1+stats.batched+stats.scalar==bytes/width,"lost element");
  const auto count=c.laplace_dispatch_stats().sized_rep_elements-sized;
  check(count<=stats.batched && (!count || mode==Mode::Act),"sized elements double counted");
  if(mode==Mode::Act && c.memory.field_writes() && bytes==8192 && !backwards)
    check(count>0,"missing field limit telemetry");
  return stats;
}
static void same(Cpu& a, Cpu& b){
  check(a.regs==b.regs && a.eip==b.eip && a.eflags==b.eflags,"registers or flags");
  std::vector<std::uint8_t> x(4*page),y(x.size());
  for(auto pos:{base,src}){
    a.memory.read_block(pos,x.data(),x.size());
    b.memory.read_block(pos,y.data(),y.size());
    check(x==y,"bytes differ");
  }
}
int main(){
  try{
    unsigned cases=0;
    for(bool field:{true,false}){
      PcMachine machine,reference;
      setup(machine,field); setup(reference,field);
      auto& c=machine.cpu;auto& ref=reference.cpu;
      for(unsigned w:{1U,2U,4U,8U})for(unsigned op:{0U,1U,2U})for(bool back:{false,true})
        for(unsigned bytes:{1024U-w,1024U,1024U+w,4096U,8192U,8192U+32U}) {
          const auto grant=bytes==8192U+32U ? 127U : 16384U;
          exercise(ref,w,op>0,back,op==2,bytes,grant,Mode::Off,true);
          const auto live=exercise(c,w,op>0,back,op==2,bytes,grant,Mode::Act,false);
          same(c,ref);
          check(live.largest<(field?1024:page),"lane geometry");
          check(live.rejects==0 && live.scalar<=3,"unnecessary refusal");
          ++cases;
        }
      // Even with a large grant, watched pages must still reject without
      // changing the index, count, flags or the target memory.
      c.set_laplace_cycle_mode(Mode::Act);
      const std::array<std::uint8_t,2> ins{0xf3,0xaa};
      c.memory.write_block(code,ins.data(),ins.size());
      c.eip=code; c.eflags=2;
      c.regs[Cpu::ECX]=8192; c.regs[Cpu::EDI]=base+page-1;
      check(c.step()==StepResult::Executed && c.rep_batch_candidate(),"missing REP");
      c.memory.watch_page_table(base+page);
      const auto regs=c.regs; const auto flags=c.eflags; const auto before=c.instructions;
      const auto sized=c.laplace_dispatch_stats().sized_rep_elements;
      std::array<std::uint8_t,page> one,two;
      c.memory.read_block(base+page,one.data(),page);
      {
        Cpu::RamLane lane(c);
        check(!c.try_rep_batch(8192),"watched store accepted");
      }
      c.memory.read_block(base+page,two.data(),page);
      check(one==two && c.regs==regs && c.eflags==flags && c.eip==code && c.instructions==before &&
            c.laplace_dispatch_stats().sized_rep_elements==sized,"decline had effects");
      if(!field)continue;
      PcMachine timed;
      setup(timed,true);
      for(bool copy:{false,true}){
        std::array<std::vector<std::uint64_t>,2> timings;
        std::array<Stats,2> rows{};
        for(unsigned it=0;it<18;++it){
          const auto active=(it^(it>>1))&1U;
          auto& r=rows[active];
          r=exercise(timed.cpu,1,copy,false,false,8192,16384,active ? Mode::Act:Mode::Observe,false);
          if(it>1)timings[active].push_back(r.ns);
        }
        for(auto& a:timings){ std::sort(a.begin(),a.end());check(a.size()==8,"samples"); }
        std::cout<<"REP_QRAM op="<<(copy?"movsb":"stosb")<<" bytes=8192 old_ns="<<(timings[0][3]+timings[0][4])/2
          <<" new_ns="<<(timings[1][3]+timings[1][4])/2<<" old_refusals="<<rows[0].rejects
          <<" new_refusals="<<rows[1].rejects<<" batched_elements="<<rows[1].batched<<"\n";
        check(rows[0].rejects>5000 && !rows[1].rejects && rows[1].batched>=8188,"failed transfer");
      }
    }
    std::cout<<"REP_QRAM_PASS cases="<<cases<<" checks="<<checks<<"\n";
  }catch(const std::exception& e){std::cerr<<"REP_QRAM_FAIL "<<checks<<" "<<e.what()<<"\n";return 1;}
}
