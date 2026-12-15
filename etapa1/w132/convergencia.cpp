#define main original_130
#include "../w130/series_test.cpp"
#undef main
int main(){
  auto a=std::make_unique<PcMachine>(32u<<20),b=std::make_unique<PcMachine>(32u<<20);
  boot(*a);boot(*b);
  Cpu &c=a->cpu,&r=b->cpu;
  std::mt19937_64 rnd(132475);
  const auto& e=c.evolution_stats();
  Bytes p={0x41,0x8b,0x0b,0x49,0x83,0xc3,0x04,0x48,0x89,0xc8,0x48,0x0f,0xaf,0xc6,0x48,0x01,0xc2,0x48,0xc1,0xea,0x20,0x48,0x01,0xca,0x48,0x83,0xeb,0x01,0x75,0};
  p.back()=std::uint8_t(0-p.size());
  unsigned hits=0;
  for(unsigned i=0;i<2400;i++){
    ++cases;
    const auto count=18+rnd()%237,grant=16+rnd()%280;
    std::array<std::uint8_t,1024> x;
    for(auto& v:x)v=rnd();
    const U mult=i%7?rnd():0xffffffffU;
    const U carry=rnd();
    if(i%7==0)x.fill(0xff);
    for(auto cpu:{&c,&r}) {
      load(*cpu,p);
      cpu->memory.write_block(data0,x.data(),x.size());
      cpu->regs.fill(0);
      cpu->regs[11]=data0;cpu->regs[3]=count;cpu->regs[2]=carry;cpu->regs[6]=mult;cpu->eflags=2;
      for(unsigned j=0;j<9;j++)scalar(*cpu);
    }
    auto old=e.convergence_steps;
    auto n=c.try_memory_law_batch(grant*9);
    check(n && n<=grant*9,"wrong grant");
    if(e.convergence_steps>old) {
      ++hits;
      check(e.convergence_steps-old==n-5*9,"incorrect credit");
    }
    for(unsigned j=0;j<n;j++)scalar(r);
    check(c.regs==r.regs && c.eflags==r.eflags && c.eip==r.eip,"state");
  }
  // A known word that is odd never erases the initial accumulator in
  // a product recurrence. It is not a valid convergence certificate.
  Bytes product={0x48,0x0f,0xaf,0x06,0x48,0x83,0xc6,8,0x48,0x83,0xe9,1,0x75,0xf2};
  U direct=e.convergence_steps;
  for(auto cpu:{&c,&r}) {
    load(*cpu,product);cpu->regs.fill(0);cpu->regs[0]=3;cpu->regs[1]=60;cpu->regs[6]=data0;
    cpu->eflags=2;
    for(unsigned j=0;j<60;j++)cpu->write64(data0+j*8,1);
    for(unsigned j=0;j<4;j++)scalar(*cpu);
  }
  const auto n=c.try_memory_law_batch(240);
  for(unsigned j=0;j<n;j++)scalar(r);
  check(e.convergence_steps==direct && c.regs==r.regs && c.eflags==r.eflags && c.eip==r.eip,"false convergence");
  std::cout<<"CONVERGENCE_PASS checks="<<checks<<" cases="<<cases<<" hits="<<hits
           <<" direct="<<e.convergence_steps<<" visited="<<e.convergence_suffix<<" trials="<<e.convergence_trials<<std::endl;
  check(hits>=2000,"too few exact proofs");
}
