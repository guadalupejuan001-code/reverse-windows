#define main original_130
#include "../w130/series_test.cpp"
#undef main
int main(){
  auto a=std::make_unique<PcMachine>(32u<<20),b=std::make_unique<PcMachine>(32u<<20);
  boot(*a);boot(*b);
  Cpu &c=a->cpu,&r=b->cpu;
  std::mt19937_64 rnd(789);
  const auto& e=c.evolution_stats();
  Bytes p={0x43,0x8b,0x4c,0x02,0x40,0x8b,0xc2,0x48,0x23,0xc8,0x41,0x8b,0x00,0x4c,0x03,0xc8,0x4c,0x03,0xc9,
    0x45,0x89,0x08,0x4d,0x8d,0x40,0x04,0x49,0xc1,0xe9,0x20,0x49,0x83,0xef,1,0x75,0};
  p.back()=std::uint8_t(0-p.size());
  unsigned declines=0;
  for(unsigned i=0;i<2400;i++){
    ++cases;
    const auto count=12+rnd()%243,grant=8+rnd()%280;
    std::array<std::uint8_t,4096> x,y;
    for(auto& v:x)v=rnd();
    const auto which=i%8;
    const U delta=which==1?~U(3):which==2?0:which==3?4:0x800;
    const U mult=which==0 || which==5?0:which==4?~U(0):rnd()|1;
    const U carry=which==0?~U(0):which==5?0:rnd()&1;
    for(auto cpu:{&c,&r}) {
      load(*cpu,p);
      cpu->memory.write_block(data0,x.data(),x.size());
      cpu->regs.fill(0);
      cpu->regs[8]=data0+16;cpu->regs[15]=count;cpu->regs[10]=delta-64;cpu->regs[9]=carry;
      cpu->regs[2]=mult;cpu->eflags=2;
      for(unsigned j=0;j<11;j++)scalar(*cpu);
    }
    auto old=e.column_steps,prior=e.column_identity;
    auto watched=c.memory.watch_code_page(data0);
    check(watched!=0,"page version");
    auto n=c.try_memory_law_batch(grant*11);
    check(n && n<=grant*11,"wrong grant");
    if(which==5) {
      check(e.column_identity-prior==n-11 && old==e.column_steps,"no identity");
      check(c.memory.code_page_version(data0)!=watched,"observer missed write");
    } else if(which<2){check(e.column_steps==old,"bad admission");++declines;}
    else check(e.column_steps>old,"no synthesis");
    for(unsigned j=0;j<n;j++)scalar(r);
    check(c.regs==r.regs && c.eflags==r.eflags && c.eip==r.eip,"state");
    c.memory.read_block(data0,x.data(),x.size());r.memory.read_block(data0,y.data(),y.size());
    check(x==y,"bytes");
  }
  std::cout<<"MASK_PASS checks="<<checks<<" cases="<<cases<<" rejected="<<declines
           <<" identity="<<e.column_identity<<" pairs="<<e.column_pairs<<" steps="<<e.column_steps<<std::endl;
}
