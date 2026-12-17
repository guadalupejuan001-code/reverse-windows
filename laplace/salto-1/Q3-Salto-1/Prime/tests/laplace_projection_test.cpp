// The x86-64 host uses the portable decoder, cache and real CPU commit path.
// Generated AArch64 code is never executed on the x86-64 test host.
#include <sys/mman.h>
#include <sys/syscall.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>
#include <cstring>
#include <exception>
#include <memory>
#include <new>
#include <optional>
#include <type_traits>
#include <utility>
#include <random>
#include <iostream>
#include <chrono>
#include <vector>
#if !defined(__aarch64__)
#define MUNDO_X_ETHER_ARM64_BLOCKS 1
#endif
#define MUNDO_X_LAPLACE_HOST_TEST 1
#include "pc_machine.hpp"
namespace cosmic_pc {
using U=std::uint64_t;
using Bytes=std::vector<std::uint8_t>;
namespace et=ether_arm64;
static constexpr U code=0x10000,base=0x24000;
void ensure(bool v,const char* msg){if(!v)throw std::runtime_error(msg);}
struct LaplaceHostTest {
  // Project a real x86 body and supply the final SUB inputs explicitly.
  // This exercises commit and accounting on a host without AArch64 execution.
  static void lazy_alu(Cpu& c,Cpu& ref) {
    using Flags=et::LazyFlags;
    c.enable_quantum_x86(true);ref.enable_quantum_x86(false);
    std::mt19937_64 random(0x514632);
    unsigned checks=0;
    for(unsigned width:{1u,2u,4u,8u})for(unsigned op=0;op<8;++op)
      for(unsigned t=0;t<512;++t) {
        const auto a=random(),b=random(),x=random(),y=random();
        const unsigned flags=(random()&Flags::kArithmetic)|Cpu::DF|2;
        for(auto* p:{&ref,&c}) {
          p->ether_lazy_flags_.clear();p->eflags=flags;
          p->ether_lazy_flags_.record(Flags::Operation::Add,x,y,width);
          if(t&1)p->ether_lazy_flags_.record(Flags::Operation::Xor,y,x,width);
          if(t&2)p->ether_lazy_flags_.discard(Cpu::CF);
        }
        const auto r=ref.alu(op,a,b,width),v=c.alu(op,a,b,width);
        ensure(r==v && c.ether_lazy_flags_.pending()==ref.ether_lazy_flags_.pending() &&
               c.eflags==ref.eflags,"lazy ALU producer or flags changed");
        ref.materialize_ether_flags();c.materialize_ether_flags();
        ensure(ref.eflags==c.eflags,"late flag evaluation");
        ++checks;
      }
    std::cout<<"QUANTUM_LAZY_FLAGS_PASS checks="<<checks<<" differences=0\n";
  }
  static void quantum_commit(Cpu& c) {
    const Bytes bytes{0x48,0x31,0xd8,0x48,0x83,0xe9,1,0x75,0xf7};
    et::Cache cache(1ULL<<30);
    et::Cache::Entry e;
    e.rip=code;
    std::copy(bytes.begin(),bytes.end(),e.bytes.begin());
    auto b=et::decode_jit(bytes.data(),bytes.size(),code);
    et::ReversibleLoop circuit;
    ensure(b.count==3 && circuit.compile(b),"frame block");
    cache.remember_decoded(e,b);
    ensure(bool(e.decoded),"frame decode");
    for(unsigned chain : {0u,1u}) {
      et::Frame f{};
      f.cpu=&c; f.regs=c.regs; f.guest_regs=f.regs.data();
      f.regs[Cpu::EAX]=37; f.regs[Cpu::EBX]=91; f.regs[Cpu::ECX]=33;
      quantum_x86::Stats staged;
      const unsigned n=circuit.project(f.regs.data(),33,f.regs,&staged);
      ensure(n==33 && f.regs[Cpu::EAX]==37 && f.regs[Cpu::ECX]==1,"frame projection");
      f.quantum_enabled=true;
      f.state_vector_rounds=f.composed_rounds=f.quantum_rounds=n-1;
      f.quantum_peak=unsigned(staged.peak_qubits);
      f.quantum_graphs=unsigned(staged.graphs);
      f.chain_blocks=chain;
      f.regs[Cpu::EAX]^=f.regs[Cpu::EBX];
      f.left=f.regs[Cpu::ECX]--; f.right=1;
      const auto prior=c.quantum_x86_stats();
      c.eip=code;
      ensure(!f.recorded_decline && c.commit_ether_arm64_result(e,f,n,1,false,false)==n*b.count,
             "frame commit");
      const auto& s=c.quantum_x86_stats();
      ensure(s.loop_batches==prior.loop_batches+!chain &&
             s.graphs==prior.graphs+(chain?0:staged.graphs) && s.peak_qubits==64 &&
             s.loop_steps==prior.loop_steps+(chain?0:(n-1)*b.count),"lost or duplicate graph");
    }
    std::cout<<"QUANTUM_FRAME_PASS first_attempt=1 projected=96 duplicate_credits=0 native_execution=0\n";
  }
  static bool run(Cpu& c,const et::Cache::Entry& e) {
    et::Frame f;
    f.cpu=&c; f.regs=c.regs; f.guest_regs=f.regs.data();
    f.read=&Cpu::ether_arm64_read<false>;
    unsigned outcome=0;
    if(!c.resolve_laplace_link(e,f,outcome) || !outcome)return false;
    if(!e.block().register_only && !c.retire_ether_memory_link(e,f,outcome))return false;
    return c.commit_ether_arm64_result(e,f,1,outcome,false,false)==e.block().count;
  }
  static void guest_cycle(Cpu& c,Cpu& ref) {
    // Real x86 instructions. Feed natural two-instruction retirements to
    // the very same observer/action used by the native dispatcher.
    const std::uint8_t body[]={0x83,0xf0,0x01,0xeb,0xfb};
    c.set_laplace_cycle_mode(Cpu::LaplaceCycleMode::Act);
    for(auto* p:{&c,&ref}){
      p->memory.write_block(code,body,sizeof(body));p->eip=code;
      p->materialize_ether_flags();p->eflags=2;
    }
    c.regs[0]=0;ref.regs=c.regs;
    c.ether_arm64_last_reads_=c.ether_arm64_last_writes_=false;
    const U before=c.instructions;
    unsigned completed=0;
    constexpr unsigned grant=1027;
    while(completed+2<=grant) {
      ensure(c.step()==StepResult::Executed && c.step()==StepResult::Executed,"guest period");
      completed+=2;
      if(c.laplace_observe_retire(2)) {
        ensure(c.laplace_period_==4 && c.laplace_answer_cycle(grant,completed,false,nullptr),"no jump");
        break;
      }
    }
    ensure(completed==1024 && c.instructions-before==completed,"partial cycle");
    for(unsigned j=0;j<completed;++j)ensure(ref.step()==StepResult::Executed,"cycle ref");
    ref.materialize_ether_flags();c.materialize_ether_flags();
    ensure(c.regs==ref.regs && c.eflags==ref.eflags && c.eip==ref.eip,"wrong closed state");
    std::cout<<"CYCLE_GUEST_PASS budget="<<grant<<" retired="<<completed
             <<" direct="<<c.laplace_stats_.jumped_steps<<" remainder="<<grant-completed<<"\n";
    c.set_laplace_cycle_mode(Cpu::LaplaceCycleMode::Off);
  }
  static void cycles(Cpu& c) {
    using Mode=Cpu::LaplaceCycleMode;
    const auto reset=[&](){
      c.set_laplace_cycle_mode(Mode::Act);c.eip=code;
      c.ether_arm64_last_writes_=c.ether_arm64_last_reads_=false;
      c.materialize_ether_flags();c.eflags=2;
    };
    auto retire=[&](U value,bool reads=false,bool writes=false){
      c.ether_arm64_last_reads_=reads;c.ether_arm64_last_writes_=writes;
      c.regs[0]=value;c.instructions+=3;
      return c.laplace_observe_retire(3);
    };
    for(unsigned period=1;period<=4;++period) {
      reset();ensure(!retire(0)&&!retire(0),"early snapshot");
      for(unsigned t=1;t<=period;++t)ensure(retire(t%period)==(t==period),"return period");
      ensure(c.laplace_period_==period*3 && c.laplace_proof_current_,"period cost");
    }
    reset();retire(0);retire(0);retire(1,true);++c.laplace_call_;
    ensure(retire(0) && !c.laplace_proof_current_,"read crossed grant");
    reset();retire(0);retire(0);retire(1);ensure(!retire(0,false,true),"write");
    reset();retire(0);retire(0);retire(1);++c.instructions;ensure(!retire(0),"gap");
    reset();retire(0);retire(0);c.eflags^=Cpu::CF;ensure(!retire(0),"flag");
    reset();for(unsigned i=0;i<8000;++i)ensure(!retire(i),"moving counter");
    std::cout<<"CYCLE_ANCHOR_PASS periodic=4 guards=5\n";
    c.set_laplace_cycle_mode(Mode::Off);
  }
};
std::unique_ptr<PcMachine> boot(){
  auto m=std::make_unique<PcMachine>();m->boot_long_mode_demo();m->run(4000);
  auto& c=m->cpu;
  ensure(c.halted&&c.is_long_mode()&&!c.fault,"long mode");c.halted=false;
  c.use_windows_x64_profile(); c.enable_page_translation_cache();
  c.enable_ether_arm64_blocks(false); c.set_law_composer(true);c.enable_laplace_circuit(true);
  return m;
}
int test(){
  auto a=boot(),b=boot();auto& c=a->cpu;auto& scalar=b->cpu;
  {auto frame=boot(),ref=boot();LaplaceHostTest::quantum_commit(frame->cpu);
   LaplaceHostTest::lazy_alu(frame->cpu,ref->cpu);}
  LaplaceHostTest::cycles(c);LaplaceHostTest::guest_cycle(c,scalar);
  et::Cache cache(1ULL<<30);cache.set_compose_laws(true);
  et::Cache::Entry e;e.rip=code;
  std::mt19937_64 rnd(0x13212);
  U steps=0,matched=0,reads=0,declined=0;
  auto decode=[&](const Bytes& v) {
    auto q=et::decode_jit(v.data(),v.size(),code);
    if(q.size!=v.size() || !q.count)return false;
    std::copy(v.begin(),v.end(),e.bytes.begin());
    cache.remember_decoded(e,q);
    return e.decoded && bool(e.decoded->boolean);
  };
  for(unsigned n=0;n<15000;n++) {
    Bytes v;
    auto add=[&](std::initializer_list<unsigned> l){for(auto x:l)v.push_back(x);};
    auto wide=[&](){if(rnd()&1)add({0x48});};
    wide();
    if(n%4==0)add({0x8b,0x46,0x08});
    else if(n%4==1)add({0x0f,0xb6,0x06});
    else add({0x89,0xd8});
    if(n&1){wide();add({0xc1,(n&2)?0xe0u:0xe8u,1u+unsigned(rnd()%30)});}
    wide();add({0x83,0xe0,unsigned(rnd())});
    unsigned length=1+rnd()%6;
    for(unsigned j=0;j<length;j++) {
      wide();
      switch(rnd()%8) {
        case 0:add({0x83,0xc8,unsigned(rnd())});break;
        case 1:add({0x83,0xf0,unsigned(rnd())});break;
        case 2:add({0x31,0xc8});break;
        case 3:add({0x21,0xc8});break;
        case 4:add({0x09,0xc8});break;
        case 5:add({0x89,0xc2});break;
        case 6:add({0x83,0xe0,unsigned(rnd())});break;
        case 7:add({0x31,0xc0});break;
      }
    }
    if(n%3){wide();add({n%3==1?0x85u:0x39u,0xd0});}
    add({0x70u+unsigned(rnd()%16),0x06});
    if(!decode(v)){++declined;continue;}
    ++matched;reads+=!e.block().register_only;
    for(unsigned rep=0;rep<3;++rep) {
      for(auto& x:c.regs)x=rnd();
      c.regs[Cpu::ESI]=base;
      const U word=rnd();
      scalar.regs=c.regs;
      c.materialize_ether_flags();scalar.materialize_ether_flags();
      c.eflags=scalar.eflags=2|(rnd()&0x8d5);
      c.eip=scalar.eip=code;
      for(auto cpu:{&c,&scalar}){
        cpu->memory.write_block(code,v.data(),v.size());
        cpu->memory.write_block(base,reinterpret_cast<const std::uint8_t*>(&word),8);
        cpu->memory.write_block(base+8,reinterpret_cast<const std::uint8_t*>(&word),8);
      }
      const auto before=c.instructions;
      ensure(LaplaceHostTest::run(c,e),"unanswered projection");
      for(unsigned k=0;k<e.block().count;k++)ensure(scalar.step()==StepResult::Executed,"step");
      steps+=e.block().count;
      c.materialize_ether_flags();scalar.materialize_ether_flags();
      if(c.regs!=scalar.regs||c.eflags!=scalar.eflags||c.eip!=scalar.eip||c.instructions-before!=e.block().count) {
        for(auto x:v)printf("%02x",x);
        printf(" flags %x/%x ip %lx/%lx rax %lx/%lx\n",c.eflags,scalar.eflags,c.eip,scalar.eip,c.regs[0],scalar.regs[0]);
        throw std::runtime_error("different state");
      }
    }
  }
  ensure(matched>10000 && reads>4000,"insufficient coverage");
  ensure(decode({0x8b,0x06,0x83,0xe0,0x7f,0x85,0xc0,0x75,0x02}),"read law");
  c.regs[Cpu::ESI]=0x800000000000ULL;
  const auto prior=c.regs;const auto before=c.instructions;
  ensure(!LaplaceHostTest::run(c,e)&&prior==c.regs&&before==c.instructions,"fault must decline");
  for(Bytes v:{Bytes{0x89,0xd8,0x21,0xc8,0x31,0xd0,0x75,0x0a},
               Bytes{0x8b,0x06,0x23,0x07,0x75,0x0a},
               Bytes{0x89,0xd8,0x89,0x06,0x75,0x0a},
               Bytes{0x89,0xd8,0xd3,0xe8,0x75,0x0a},
               Bytes{0x89,0xd8,0x89,0xc2,0x75,0x0a}})
    ensure(!decode(v),"invalid projection");
  cache.set_compose_laws(false);
  ensure(!decode({0x89,0xd8,0x83,0xe0,0x03,0x75,0x02}),"disabled");
  const auto& stats=c.evolution_stats();
  U hist=0; for(unsigned j=0;j<retirement::size;++j){ hist+=stats.boolean_by_family[j];if(stats.boolean_by_family[j])std::cout<<retirement::ids[j]<<"="<<stats.boolean_by_family[j]<<" ";} std::cout<<"\n";
  ensure(hist==steps,"family totals");
  ensure(stats.boolean_steps==steps && stats.substitution_steps==steps,"double count");
  std::cout<<"BOOLEAN_PASS compiled="<<matched<<" skipped="<<declined<<" read_blocks="<<reads
           <<" differential="<<3*matched<<" steps="<<steps<<" read_steps="<<stats.boolean_read_steps
           <<" guards=7 differences=0\n";
  return 0;
}
}
int main(){try{return cosmic_pc::test();}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
