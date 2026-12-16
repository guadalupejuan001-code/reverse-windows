#define LAPLACE_BOARD_FIXTURE_ONLY
#include "laplace_lanes/board.cpp"
using namespace joint_test;
int main() try {
  Fixture f(4);
  // Each read has its own stage. Cover in-register and memory operands,
  // next-address reads, RIP-relative LEA, and an early forward exit.
  std::vector<std::vector<B>> forms{
    {0x48,0x03,0x07,0x83,0xe9,1,0x75,0xf8,0xf4},
    {0x48,0x8b,0x17,0x48,0x01,0xd0,0x83,0xe9,1,0x75,0xf5,0xf4},
    {0x48,0x8b,0x17,0x48,0x83,0xc7,8,0x83,0xe9,1,0x75,0xf4,0xf4},
    {0x48,0x8d,0x05,0xcd,0x58,0,0,0x48,0x3b,0x85,0xe8,0,0,0,0x73,2,0xeb,0xee,0xf4},
    {0x48,0x39,0x17,0x75,0xfb,0xf4},
    {0x48,0x85,0x17,0x75,0xfb,0xf4},
    {0x48,0xff,0xcb,0x75,0xfb,0xf4},
    {0x8a,0x07,0x28,0xc3,0x83,0xe9,1,0x75,0xf7,0xf4},
    {0x66,0x8b,0x07,0x83,0xe9,1,0x75,0xf8,0xf4},
    {0x48,0x8d,0x44,0x57,0xf0,0x83,0xe9,1,0x75,0xf6,0xf4},
    {0x48,0x21,0xc3,0x48,0x0b,0x07,0x83,0xe9,1,0x75,0xf5,0xf4},
  };
  unsigned cases=0,trials=0,skipped=0;
  auto forever=Clock::time_point::max();
  for(unsigned form=0; form<forms.size(); ++form) for(unsigned r=0;r<18;++r){
    f.setup(add64,3+r,1,false);
    auto& code=forms[form];
    f.pc.cpu.memory.write_block(head,code.data(),code.size());
    for(unsigned i=0;i<N;++i){
      auto& c=*f.cpu[i];
      c.regs[Cpu::EDI]=0x18000+256*i;
      for(unsigned j=0;j<16;++j)c.write64(c.regs[Cpu::EDI]+8*j,0x8000000000000001ULL+7*i+r+11*j);
      c.regs[Cpu::EBP]=c.regs[Cpu::EDI]-0xe8;
      c.regs[Cpu::EBX]=5+i+r;
      c.regs[Cpu::EDX]=3;
      if(form==5)c.write64(c.regs[Cpu::EDI],1);
      for(unsigned n=0;n<8;++n){
        require(c.step()==cosmic_pc::StepResult::Executed,"setup instruction form="+std::to_string(form)+" cpu="+std::to_string(i)+" n="+std::to_string(n));
        if(c.eip==head)break;
      }
      require(c.eip==head,"no backedge "+std::to_string(form));
      if(form==3||form==4||form==5)if(i%2==0)c.write64(c.regs[Cpu::EDI],form==4?3:0);
    }
    auto snapshot=[&](unsigned i){return f.record(i);};
    std::array<Record,N> initial;
    for(unsigned i=0;i<N;++i)initial[i]=snapshot(i);
    auto a=Cpu::try_joint_frontier(f.cpu.data(),N,8+r,forever);
    if(!a.steps){if(!r)std::cerr<<"declined form="<<form<<" cause="<<unsigned(a.stop)<<std::endl;++skipped;continue;}
    require(a.lanes==16 && a.mask==65535 && a.projected==0 && a.steps==a.read_steps,"coverage");
    ++trials;
    U total=0;
    for(unsigned i=0;i<N;++i){
      auto& c=*f.cpu[i];
      const auto target=f.record(i); const auto& start=initial[i];
      const auto steps=target.steps-start.steps;
      require(steps>0 && steps<=8+r,"grant");
      c.regs=start.regs;c.eip=start.rip;c.eflags=start.flags;
      for(unsigned k=0;k<steps;++k)require(c.step()==cosmic_pc::StepResult::Executed,"scalar");
      require(c.regs==target.regs && c.eip==target.rip && c.eflags==target.flags && !c.fault,
        "mismatch form="+std::to_string(form)+" run="+std::to_string(r)+" cpu="+std::to_string(i));
      total+=steps;
      ++cases;
    }
    require(total==a.steps,"total");
  }
  std::cout<<"READ_PASS cases="<<cases<<" waves="<<trials<<" declined="<<skipped<<" differences=0\n";
  require(skipped==0,"decoded subset missed");
}catch(const std::exception& e){std::cerr<<e.what()<<std::endl;return 1;}
