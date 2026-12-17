// Reuse the board's GDT and AP startup fixture. No external image is needed.
#define main original_smp_test_main
#include "ci_mulsub32_smp_test.cpp"
#undef main
#include <ctime>
#include <random>
#include <cstring>
namespace joint_test {
using U = std::uint64_t;
using B = std::uint8_t;
using Clock = PcMachine::RunClock;
constexpr unsigned N = 16;
using Views = std::array<Cpu*, N>;
constexpr unsigned head = 0x9000;
constexpr B add64[] = {0x48,0x01,0xd0,0x48,0x01,0xc3,0x83,0xe9,1,0x75,0xf5,0xf4};
constexpr B add32[] = {0x01,0xd0,0x01,0xc3,0x83,0xe9,1,0x75,0xf7,0xf4};
constexpr B sub32[] = {0x29,0xd0,0x01,0xc3,0x83,0xe9,1,0x75,0xf7,0xf4};
constexpr B dbl64[] = {0x48,0x01,0xc0,0x48,0x01,0xd0,0x83,0xe9,1,0x75,0xf5,0xf4};
constexpr B store[] = {0x48,0x89,0x07,0x48,0x01,0xd0,0x83,0xe9,1,0x75,0xf5,0xf4};

struct Record {
  std::array<U,16> regs;
  U rip, flags, steps;
  bool halted;
};
struct Fixture {
  PcMachine pc{4U<<20};
  PcMotherboardC06* board;
  std::unique_ptr<PcMotherboardC06> owner;
  Views cpu{};
  std::array<U,N> start{};
  std::array<Record,N> truth{};
  explicit Fixture(unsigned hosts) {
    pc.boot_long_mode_demo(); pc.run(4000);
    auto& c=pc.cpu;
    require(c.is_long_mode()&&c.halted&&!c.fault,"demo");
    c.use_windows_x64_profile();
    owner.reset(new PcMotherboardC06(pc,nullptr,{},0,{},nullptr,{8,2},true,{},
                PcMotherboardC06::CpuClock::Experimental4_5THz));
    board=owner.get();
    board->set_law_composer(true,true);
    board->set_laplace_cycle_mode(Cpu::LaplaceCycleMode::Act);
    board->enable_laplace_circuit(true);
    board->enable_adaptive_bus(true,true);
    board->set_causal_wait(true);
    pc.enable_boot_acceleration();
    c.enable_page_translation_cache();
    c.memory.enable_code_page_versions(true);
    board->enable_threaded_smp(hosts);
    board->enable_active_clock();
    board->enable_execution_target();
    install_long_mode_smp_guest(c);
    c.write8(kSmpEntry,0xf4);
    c.write64(0x2018,0x6003);
    c.write64(0x6000+((kLapic>>21)&511)*8,kLapic|0x83);
    c.write32(kLapic+0xf0,0x1ff); c.eip=kSmpEntry; c.eflags=2; c.halted=false;
    for(unsigned id=1;id<N;++id){
      c.write32(kLapic+0x310,id<<24); c.write32(kLapic+0x300,0xc500);
      c.write32(kLapic+0x300,0x8500); c.write32(kLapic+0x300,0x0600|kStartupVector);
    }
    finish();
    const auto st=board->infinite_core_smp_stats();
    require(board->processors_started()==N && st.sipi_transfers==15 &&
        st.ready_mask==65535 && st.superposition_verified_mask==65535,"links");
    board->inspect_started_processors_with_id([&](const Cpu& p,unsigned i){
      cpu[i]=&const_cast<Cpu&>(p); return false;
    });
    for(auto p:cpu) require(p && p->halted && p->is_long_mode(),"trampoline");
  }
  void finish() {
    const auto end=Clock::now()+std::chrono::seconds(12);
    do {
      require(Clock::now()<end,"time limit");
      board->run(16384,std::min(end,Clock::now()+std::chrono::milliseconds(4)));
      require(!pc.cpu.fault && !board->faulted_cpu(),"processor fault");
    } while(!pc.cpu.halted || board->secondary_can_run());
  }
  template<size_t n> void setup(const B (&code)[n], unsigned count, unsigned varying=0, bool warm=true) {
    pc.cpu.memory.write_block(head,code,n);
    std::mt19937_64 rng(1928+count);
    for(unsigned j=0;j<N;++j) {
      auto& p=*cpu[j]; p.halted=false;p.eip=head;p.eflags=2|(j&1);
      for(auto& r:p.regs) r=rng();
      p.regs[Cpu::ECX]=count+j*varying;
      p.regs[Cpu::EDI]=0x12000u+64*j;
      start[j]=p.instructions;
      if(warm) for(unsigned k=0;k<4;++k)
          require(p.step()==cosmic_pc::StepResult::Executed,"first round");
    }
  }
  Record record(unsigned j) {
    const auto& c=*cpu[j];
    return {c.regs,c.eip,c.eflags,c.instructions-start[j],c.halted};
  }
  template<size_t n> void differential(const B (&code)[n],unsigned count,unsigned varying) {
    setup(code,count,varying,false);
    for(unsigned j=0;j<N;++j) {
      auto& c=*cpu[j];
      while(!c.halted && c.instructions-start[j]<4*(count+j*varying)+2) c.step();
      require(c.halted&&!c.fault,"reference");
      truth[j]=record(j);
    }
    setup(code,count,varying);
    finish();
    for(unsigned j=0;j<N;++j) {
      const auto r=record(j);
      const auto& e=truth[j];
      require(r.regs==e.regs && r.rip==e.rip && r.flags==e.flags && r.steps==e.steps &&
         r.halted==e.halted,"scalar mismatch, lane "+std::to_string(j));
    }
  }
  void mixed(unsigned first,unsigned second) {
    // Two different laws and an unrelated store have overlapping lifetimes.
    // A memory writer never receives permission to join the column calculus.
    const auto prepare=[&](bool warm) {
      setup(add64,1639,7,false);
      pc.cpu.memory.write_block(head+128,sub32,sizeof sub32);
      pc.cpu.memory.write_block(head+256,store,sizeof store);
      for(unsigned i=0;i<N;++i) {
        auto& c=*cpu[i];
        c.eip+=i<first?0:i<first+second?128:256;
        c.write64(c.regs[Cpu::EDI],0);
        if(warm) for(unsigned j=0;j<4;++j)require(c.step()==cosmic_pc::StepResult::Executed,"mixed entry");
      }
    };
    prepare(false);
    std::array<U,N> stored{};
    for(unsigned i=0;i<N;++i) {
      auto& c=*cpu[i];
      while(!c.halted && c.instructions-start[i]<7200)c.step();
      require(c.halted&&!c.fault,"mixed reference");
      stored[i]=c.read64(c.regs[Cpu::EDI]);
      truth[i]=record(i);
    }
    prepare(true);
#ifndef BASELINE
    const auto prev=board->threaded_smp_stats().joint_mixed;
#endif
    finish();
    for(unsigned i=0;i<N;++i) {
      const auto r=record(i);const auto& t=truth[i];
      require(r.rip==t.rip && r.flags==t.flags && r.regs==t.regs && r.steps==t.steps &&
          r.halted && cpu[i]->read64(r.regs[Cpu::EDI])==stored[i],"mixed mismatch");
    }
#ifndef BASELINE
    require(board->threaded_smp_stats().joint_mixed>prev,"mixed coverage");
#endif
  }
  void negative() {
#ifndef BASELINE
    auto check=[&](auto when,unsigned grant=4096) {
      std::array<Record,N> before;
      for(unsigned i=0;i<N;++i)before[i]=record(i);
      const auto answer=Cpu::try_joint_law(cpu.data(),N,grant,when);
      require(!answer.steps,"unsafe answer");
      for(unsigned j=0;j<N;++j) {
        auto r=record(j);auto& e=before[j];
        require(e.steps==r.steps && e.regs==r.regs && e.rip==r.rip && e.flags==r.flags,"partial publication");
      }
    };
    const auto forever=Clock::time_point::max();
    setup(add64,800);
    check(Clock::now()); check(forever,9);
    cpu[15]->eflags|=Cpu::TF; check(forever); cpu[15]->eflags&=~Cpu::TF;
    cpu[15]->regs[Cpu::ECX]=1; check(forever);
    setup(add64,800);
    ++cpu[7]->eip; check(forever); --cpu[7]->eip;
    cpu[2]->halted=true; check(forever); cpu[2]->halted=false;
    cpu[0]->memory.write_block(head,store,sizeof store); check(forever);
    setup(add64,800);
    board->set_laplace_cycle_mode(Cpu::LaplaceCycleMode::Observe);check(forever);
    board->set_laplace_cycle_mode(Cpu::LaplaceCycleMode::Act);
    auto save=cpu[1];cpu[1]=cpu[0];check(forever);cpu[1]=save;
    auto start_all=board->total_processor_steps();
    board->run(16*256,Clock::now());
    require(board->total_processor_steps()==start_all,"expired deadline");
    board->run(16*256,Clock::now()+std::chrono::seconds(1));
    require(board->total_processor_steps()-start_all<=16*256,"budget");
    finish();
#endif
  }
  void measure(unsigned count,unsigned runs,bool warm,unsigned hosts) {
    auto prev=board->threaded_smp_stats();
    U elapsed=0,spent=0,checksum=0,steps=0;
    for(unsigned k=0;k<runs;++k) {
      setup(add64,count,0,warm);
      std::array<decltype(pc.cpu.regs),N> input;
      for(unsigned j=0;j<N;++j)input[j]=cpu[j]->regs;
      const auto t=std::clock(); const auto a=Clock::now();
      const unsigned target=N*(4*(count-unsigned(warm))+1);
      const auto before=board->total_processor_steps();
      const auto deadline=a+std::chrono::seconds(3);
      // Never time a fixed host slice after HLT. Charge the exact instruction
      // budget up to and including each HLT, with the same deadline on A/B.
      while(board->total_processor_steps()-before<target) {
        const auto old=board->total_processor_steps();
        board->run(target-unsigned(old-before),deadline);
        require(board->total_processor_steps()>old && Clock::now()<deadline,"progress");
      }
      elapsed+=std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-a).count();
      spent+=U(std::clock()-t)*1000000000ULL/CLOCKS_PER_SEC;
      for(unsigned j=0;j<N;++j){
        auto r=record(j);
        U m=count-unsigned(warm), x=input[j][Cpu::EAX], d=input[j][Cpu::EDX], y=input[j][Cpu::EBX];
        auto expect=input[j];expect[Cpu::EAX]=x+d*m;expect[Cpu::EBX]=y+x*m+d*(m*(m+1)/2);
        expect[Cpu::ECX]=0;
        require(r.regs==expect && r.flags==0x46 && r.rip==head+sizeof add64 &&
                r.steps==4ULL*count+1 && r.halted,"independent formula");
        digest_word(checksum,r.regs[Cpu::EBX]);steps+=r.steps-4*unsigned(warm);
      }
    }
    auto s=board->threaded_smp_stats();
    std::cout<<"{\"hosts\":"<<hosts<<",\"warm\":"<<int(warm)<<",\"steps\":"<<steps
      <<",\"runs\":"<<runs<<",\"wall_ns\":"<<elapsed<<",\"cpu_ns\":"<<spent
      <<",\"digest\":"<<checksum<<",\"multi\":"<<s.multi_worker_guest_steps-prev.multi_worker_guest_steps
      <<",\"dispatches\":"<<s.dispatches-prev.dispatches
#ifndef BASELINE
      <<",\"attempts\":"<<s.joint_attempts-prev.joint_attempts<<",\"waves\":"<<s.joint_waves-prev.joint_waves
      <<",\"joint\":"<<s.joint_steps-prev.joint_steps<<",\"projected\":"<<s.joint_projected-prev.joint_projected
      <<",\"squares\":"<<s.joint_squares-prev.joint_squares<<",\"reference\":"<<s.joint_reference_squares-prev.joint_reference_squares
      <<",\"mask\":"<<s.joint_mask<<",\"peak\":"<<s.joint_peak
#endif
      <<"}"<<std::endl;
  }
};
}
#ifndef LAPLACE_BOARD_FIXTURE_ONLY
int main(int argc,char** argv) try {
  using namespace joint_test;
  const unsigned hosts=argc>1?std::stoul(argv[1]):4;
  Fixture f(hosts);
  if(argc==2) {
    f.negative();
    f.mixed(8,6);f.mixed(15,0);f.mixed(8,8);
    for(auto count:{73u,129u,823u,1081u,5087u}){
      f.differential(add64,count,3); f.differential(add32,count,5);
      f.differential(sub32,count,7); f.differential(dbl64,count,0);
    }
    f.differential(store,133,4);
#ifndef BASELINE
    const auto& st=f.board->threaded_smp_stats();
    std::cerr<<"checked=384 attempts="<<st.joint_attempts<<" waves="<<st.joint_waves<<" mask="<<st.joint_mask<<std::endl;
    require(st.joint_waves && st.joint_mask==65535 && st.joint_peak==16 && st.over_budget_steps==0,"coverage");
#endif
  }
  auto n=argc>2?std::stoul(argv[2]):1;
  f.measure(32769,n,true,hosts);f.measure(32769,n,false,hosts);
} catch (const std::exception& error) { std::cerr<<error.what()<<std::endl;return 1; }
#endif
