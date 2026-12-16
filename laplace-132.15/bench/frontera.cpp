// Differential test against Cpu::step(), using the real INIT/SIPI and C06.
#define LAPLACE_BOARD_FIXTURE_ONLY
#include "laplace_lanes/board.cpp"
using namespace joint_test;
constexpr B readloop[]={0x48,0x8b,0x17,0x48,0x01,0xd0,0x83,0xe9,1,0x75,0xf5,0xf4};
constexpr B testloop[]={0x48,0x3b,0x07,0x48,0x11,0xd0,0x83,0xe9,1,0x75,0xf5,0xf4};
constexpr B fillloop[]={0x0f,0x29,0x01,0x0f,0x29,0x41,0x10,0x48,0x81,0xc1,0x80,0,0,0,
   0x0f,0x29,0x41,0xa0,0x0f,0x29,0x41,0xb0,0x49,0xff,0xc9,0x0f,0x29,0x41,0xc0,
   0x0f,0x29,0x41,0xd0,0x0f,0x29,0x41,0xe0,0x0f,0x29,0x41,0xf0,0x75,0xd5,0xf4};
bool same(const Record& a,const Record& b) {
  return a.regs==b.regs && a.flags==b.flags && a.rip==b.rip && a.steps==b.steps && a.halted==b.halted;
}
struct Bench : Fixture {
  using Fixture::Fixture;
  static unsigned dst(unsigned i) {return 0x40000+i*4096;}
  void prep(unsigned kind,unsigned seed,bool warm) {
    setup(add64,197+seed%16,1,false);
    for(unsigned i=0;i<N;++i){
      auto& c=*cpu[i];
      c.cr4 |= 0x200;
      unsigned n=4;
      const unsigned at=head+(kind==1?i*64:0);
      c.eip=at;
      if(kind==0 || kind==1){
        c.memory.write_block(at,(i%2 && kind==1)?add64:readloop,sizeof readloop);
        c.regs[Cpu::ECX]=3+(seed+i)%5;
        c.write64(c.regs[Cpu::EDI],0xf0901000ULL*seed+i);
      } else if(kind==2) {
        if (i==7) c.regs[Cpu::ECX]=2;
      } else {
        c.memory.write_block(at,fillloop,sizeof fillloop);
        c.regs[Cpu::ECX]=dst(i);
        c.regs[Cpu::R9]=32-(seed+i)%5;
        c.memory.fill(dst(i),0x5a,4096);
        for(unsigned k=0;k<16;++k)c.xmm[0][k]=B(i?(seed+i+(k%8)):0);
        n=11;
      }
      if(warm) for(unsigned k=0;k<n;++k)
        require(c.step()==cosmic_pc::StepResult::Executed,"warm kind="+std::to_string(kind));
    }
  }
  void scalar(unsigned kind,unsigned seed) {
    prep(kind,seed,false);
    for(unsigned i=0;i<N;++i) {
      auto& c=*cpu[i];
      while(!c.halted && c.instructions-start[i]<1500)
        require(c.step()==cosmic_pc::StepResult::Executed || c.halted,"scalar fault");
      require(c.halted && !c.fault,"scalar did not halt");
      truth[i]=record(i);
    }
  }
  void compare(unsigned kind,unsigned runs) {
    const auto initial=board->threaded_smp_stats();
    U ns=0, cpu_ns=0, checksum=0,steps=0;
    for(unsigned r=0;r<runs;++r){
      scalar(kind,r+443);
      std::array<std::array<B,4096>,N> bytes;
      if(kind==3)for(unsigned i=0;i<N;++i) pc.cpu.memory.read_block(dst(i),bytes[i].data(),4096);
      prep(kind,r+443,true);
      const auto t=Clock::now(); const auto cost=std::clock();
      finish();
      cpu_ns+=U(std::clock()-cost)*1000000000ULL/CLOCKS_PER_SEC;
      ns+=std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-t).count();
      for(unsigned i=0;i<N;++i) {
        auto actual=record(i);
        require(same(actual,truth[i]),"scalar differential kind="+std::to_string(kind)+" cpu="+std::to_string(i));
        if(kind==3) {
          std::array<B,4096> result;
          pc.cpu.memory.read_block(dst(i),result.data(),4096);
          require(result==bytes[i],"RAM mismatch");
          require(cpu[i]->xmm[0][0]==B(i?(r+443+i):0),"clobbered XMM");
        }
        for(auto v:actual.regs) digest_word(checksum,v);
        digest_word(checksum,actual.flags);
        steps+=actual.steps-(kind==3?11:4);
      }
    }
    const auto s=board->threaded_smp_stats();
    std::cout<<"{\"kind\":"<<kind<<",\"states\":"<<N*runs<<",\"ns\":"<<ns<<",\"cpu_ns\":"<<cpu_ns
      <<",\"steps\":"<<steps<<",\"digest\":"<<checksum<<",\"attempts\":"<<s.joint_attempts-initial.joint_attempts
      <<",\"waves\":"<<s.joint_waves-initial.joint_waves<<",\"projected\":"<<s.joint_projected-initial.joint_projected
#ifndef CONTROL
      <<",\"full16\":"<<s.joint_full-initial.joint_full<<",\"partial\":"<<s.joint_detached-initial.joint_detached
      <<",\"decoded\":"<<s.joint_decoded_steps-initial.joint_decoded_steps<<",\"bytes\":"<<s.joint_fill_bytes-initial.joint_fill_bytes
      <<",\"common\":"<<s.joint_common_attempts-initial.joint_common_attempts
#endif
      <<"}"<<std::endl;
#ifndef CONTROL
    require(s.over_budget_steps==0 && s.joint_steps>=s.joint_projected,"accounting");
    require(s.joint_common_attempts+s.joint_frontier_attempts==s.joint_attempts &&
          s.joint_common[0]+s.joint_frontier[0]==s.joint_waves,"attempt reconciliation");
    if (kind==2) require(s.joint_detached>initial.joint_detached,"short lane blocked other links");
    else require(s.joint_frontier_full>initial.joint_frontier_full,"missing full wave "+std::to_string(kind));
    if (kind==3) require(s.joint_fill_bytes>initial.joint_fill_bytes,"no stores");
    else if (kind<2) require(s.joint_decoded_steps>initial.joint_decoded_steps,"no reads");
#endif
  }
#ifndef CONTROL
  void guards(){
    auto forever=Clock::time_point::max();
    auto check=[&](unsigned budget,bool late=false){
      std::array<Record,N> before;
      std::array<std::array<B,4096>,N> bytes;
      for(unsigned i=0;i<N;++i){before[i]=record(i);pc.cpu.memory.read_block(dst(i),bytes[i].data(),4096);}
      const auto answer=Cpu::try_joint_frontier(cpu.data(),N,budget,late?Clock::now():forever);
      require(!answer.steps && !answer.mask,"should reject");
      for(unsigned i=0;i<N;++i){
        require(same(before[i],record(i)),"guard published");
        std::array<B,4096> after;
        pc.cpu.memory.read_block(dst(i),after.data(),4096);
        require(bytes[i]==after,"guard changed memory");
      }
      return answer.stop;
    };
    prep(3,12,true);
    check(10);check(500,true);
    cpu[15]->regs[Cpu::ECX]=cpu[0]->regs[Cpu::ECX];
    require(check(500)==Cpu::JointStop::Alias,"physical write overlap");
    cpu[15]->regs[Cpu::ECX]=head;
    require(check(500)==Cpu::JointStop::Alias,"code overlap");
    prep(0,12,true);
    check(3);check(100,true);
    cpu[15]->eflags|=Cpu::TF;check(512);cpu[15]->eflags&=~Cpu::TF;
    auto save=cpu[13];cpu[13]=cpu[0];check(512);cpu[13]=save;
    for(auto c:cpu)c->regs[Cpu::EDI]=kLapic;
    check(512);
    for(auto c:cpu)c->regs[Cpu::EDI]=0x12fff;
    check(512);
    for(auto c:cpu)c->regs[Cpu::EDI]=0x0000800000000000ULL;
    check(512);
    for(auto code:{B(0xf0),B(0xf3),B(0xfa),B(0xfb),B(0xf4)}) {
      prep(0,9,true);cpu[0]->write8(head,code);check(512);
    }
    prep(0,9,true);cpu[0]->memory.write_block(head,store,sizeof store);check(512);
    prep(0,9,true);cpu[0]->memory.write_block(head,testloop,sizeof testloop);check(512);
    prep(0,9,true);board->set_laplace_cycle_mode(Cpu::LaplaceCycleMode::Observe);check(512);
    board->set_laplace_cycle_mode(Cpu::LaplaceCycleMode::Act);
    std::cerr<<"FRONTIER_GUARDS_PASS"<<std::endl;
  }
#endif
};
int main(int argc,char**argv)try{
  Bench b(4);
  for(unsigned k=0;k<4;++k)b.compare(k,argc>1?std::stoul(argv[1]):4);
#ifndef CONTROL
  b.guards();
#endif
}catch(const std::exception& e){std::cerr<<e.what()<<std::endl;return 1;}
