#define main original_130
#include "../w130/series_test.cpp"
#undef main
int main(){
  auto a=std::make_unique<PcMachine>(32u<<20),b=std::make_unique<PcMachine>(32u<<20);
  boot(*a);boot(*b);
  Cpu &c=a->cpu,&r=b->cpu;
  std::mt19937_64 rnd(789);
  std::array<U,256> page;
  for(auto& v:page)v=rnd();
  for(auto cpu:{&c,&r})cpu->memory.write_block(data0,reinterpret_cast<const std::uint8_t*>(page.data()),sizeof page);
  const Bytes sum={0x48,0x89,0xc2,0x48,0x0f,0xaf,0xd0,0x48,0x01,0xd3,0x48,0xff,0xc0,0x48,0xff,0xc9,0x75,0xee};
  const Bytes read={0x48,0x33,0x06,0x48,0x83,0xc6,0x08,0x48,0xff,0xc9,0x75,0xf4};
  const auto& e=c.evolution_stats();
  auto test=[&](const Bytes& p,unsigned count,unsigned rounds,unsigned grant,U initial){
    ++cases;
    for(auto cpu:{&c,&r}) {
      load(*cpu,p);
      cpu->regs.fill(0);
      cpu->regs[0]=initial;cpu->regs[1]=rounds;cpu->regs[3]=23;
      cpu->regs[6]=data0;cpu->eflags=2;
      for(unsigned i=0;i<count;i++)scalar(*cpu);
    }
    const auto n=c.try_memory_law_batch(grant*count);
    if(!n)std::cerr<<"case "<<cases<<" declines="<<e.memory_batches<<" acquired="<<e.proof_recorded<<std::endl;
    check(n==std::min(rounds-1,grant)*count,"wrong horizon");
    for(unsigned i=0;i<n;i++)scalar(r);
    check(c.regs==r.regs && c.eflags==r.eflags && c.eip==r.eip,"state");
  };
  test(read,4,83,100,27);
  check(e.proof_recorded==1 && !e.proof_steps,"no initial proof");
  test(read,4,83,100,27);
  check(e.proof_steps==81*4,"no reuse");
  auto saved=e.proof_steps;
  for(auto cpu:{&c,&r})cpu->write64(data0+48,0xeeee);
  test(read,4,83,100,27);
  check(e.proof_steps==saved,"stale data");
  test(read,4,83,22,27);
  check(e.proof_steps==saved,"short grant");
  test(read,4,83,100,28);
  check(e.proof_steps==saved,"different input");
  auto replace=read;
  replace[1]=0x0b;
  test(replace,4,83,100,28);
  check(e.proof_steps==saved,"different code");
  for(unsigned i=0;i<500;i++)test(sum,6,18+rnd()%210,16+rnd()%239,rnd());
  check(e.induction_steps && e.induction_nonlinear && e.induction_degree==3,"no cubic induction");
  auto before=e.induction_steps;
  const Bytes dword={0x89,0xc2,0x0f,0xaf,0xd0,0x01,0xd3,0xff,0xc0,0xff,0xc9,0x75,0xf3};
  for(unsigned i=0;i<400;i++)test(dword,6,18+rnd()%210,16+rnd()%239,i%2?0xfffffffcU:rnd());
  check(e.induction_steps>before,"dword induction failed");
  std::cout<<"LOOPS_132_PASS checks="<<checks<<" induction="<<e.induction_steps<<" degree="<<e.induction_degree
           <<" replay="<<e.proof_steps<<" records="<<e.proof_recorded<<std::endl;
}
