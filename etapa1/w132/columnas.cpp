#define main original_130
#include "../w130/series_test.cpp"
#undef main
int main(){
  auto a=std::make_unique<PcMachine>(32u<<20),b=std::make_unique<PcMachine>(32u<<20);
  boot(*a);boot(*b);
  Cpu &c=a->cpu,&r=b->cpu;
  std::mt19937_64 rnd(789);
  const auto& e=c.evolution_stats();
  Bytes p={0x41,0x8b,0x0c,0x11,0x41,0x8b,0xc2,0x49,0x0f,0xaf,0xcb,0x48,0x03,0xc8,0x89,0x0a,0x48,0x83,0xc2,0x04,0x49,0x89,0xca,0x49,0xc1,0xea,0x20,0x49,0x83,0xe8,0x01,0x75,0};
  p.back()=std::uint8_t(0-p.size());
  unsigned declines=0;
  for(unsigned i=0;i<2400;i++){
    ++cases;
    const auto count=12+rnd()%243,grant=8+rnd()%280;
    std::array<std::uint8_t,4096> x,y;
    for(auto& v:x)v=rnd();
    const auto which=i%8;
    const U delta=which==1?~U(3):which==2?0:which==3?4:0x800;
    const U mult=which==0?~U(0):which==4?0xffffffffU:which==5?0:rnd()&0xffffffffU;
    const U carry=rnd();
    for(auto cpu:{&c,&r}) {
      load(*cpu,p);
      cpu->memory.write_block(data0,x.data(),x.size());
      cpu->regs.fill(0);
      cpu->regs[2]=data0+16;cpu->regs[8]=count;cpu->regs[9]=delta;cpu->regs[10]=carry;
      cpu->regs[11]=mult;cpu->eflags=2;
      for(unsigned j=0;j<10;j++)scalar(*cpu);
    }
    auto old=e.column_steps;
    auto n=c.try_memory_law_batch(grant*10);
    check(n && n<=grant*10,"wrong grant");
    if(which<2){check(e.column_steps==old,"bad admission");++declines;}
    else check(e.column_steps>old,"no synthesis");
    for(unsigned j=0;j<n;j++)scalar(r);
    check(c.regs==r.regs && c.eflags==r.eflags && c.eip==r.eip,"state");
    c.memory.read_block(data0,x.data(),x.size());r.memory.read_block(data0,y.data(),y.size());
    check(x==y,"bytes");
  }
  std::cout<<"COLUMN_PASS checks="<<checks<<" cases="<<cases<<" rejected="<<declines
           <<" pairs="<<e.column_pairs<<" steps="<<e.column_steps<<std::endl;
}
