#define main original_130
#include "series_test.cpp"
#undef main
int main(){
  auto a=std::make_unique<PcMachine>(32u<<20),b=std::make_unique<PcMachine>(32u<<20);
  boot(*a,true);boot(*b);
  auto& c=a->cpu;auto& ref=b->cpu;
  c.set_law_composer(true);
  std::mt19937_64 rnd(13267);
  unsigned hits=0,wrapped=0,partial=0;
  const auto& stats=c.evolution_stats();
  for(unsigned reg:{2u,6u,8u})for(unsigned k=0;k<512;++k){
    ++cases;
    Bytes program={std::uint8_t(reg==8?0x4c:0x48),0x89,std::uint8_t(0xc0|((reg&7)<<3)),
                   0xff,0xc1,0x48,0xd3,0xe8,0x48,0x85,0xc0,0x75,0xf3};
    const unsigned length=k%64+1;
    U value=(U(1)<<(length-1))|(rnd()>>1 & ((U(1)<<(length-1))-1));
    auto state=c.regs;
    for(auto& x:state)x=rnd();
    state[reg]=value;
    state[1]=k%3==0?0xffffffffu:k%3==1?0:(rnd()&0xffffffff);
    const auto flags=2|(rnd()&0x8d5);
    for(auto* cpu:{&c,&ref}){
      load(*cpu,program);cpu->regs=state;cpu->eflags=flags;
      for(int i=0;i<5;++i)scalar(*cpu);
    }
    if(c.eip!=code)continue;
    const unsigned grant=k%4==1?12:8+rnd()%290;
    const auto old=stats.shift_steps;
    auto n=c.try_memory_law_batch(grant*5);
    check(n<=grant*5,"grant exceeded");
    if(stats.shift_steps!=old){
      ++hits;
      wrapped+=length==64;
      partial+=n==grant*5;
      check(n>=40 && stats.shift_steps-old==n-5,"projection count");
    }
    for(unsigned i=0;i<n;++i)scalar(ref);
    check(c.regs==ref.regs && c.eflags==ref.eflags && c.eip==ref.eip && !c.fault,"differential");
  }
  std::cout<<"SHIFT_PROOF cases="<<cases<<" checks="<<checks<<" accepted="<<hits
           <<" top_bit="<<wrapped<<" partial="<<partial<<" direct="<<stats.shift_steps<<std::endl;
  check(hits>500 && wrapped>8 && partial>40,"insufficient proofs");
}
