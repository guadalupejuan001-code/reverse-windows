#define main regression_long_mode
#include "tests/x86_long_mode_test.cpp"
#undef main

int main(){
  if(regression_long_mode(0,nullptr))return 1;
  using U=std::uint64_t;
  using Law=mundo_x::laplace::Exclusion<50,30>;
  auto law=std::make_unique<Law>();
  check(!law->select(0,0),"disabled watches");
  auto* s=law->select(0,1);
  s->observe(10,41);s->observe(110,43);
  check(!s->excludes(5,10,3),"gap");
  s->observe(60,42);s->observe(10,41);
  for(U x=41;x<=43;x++)check(!s->excludes(x,10,3),"field in covered interval");
  check(!s->excludes(5,11,2) && !s->excludes(5,10,4),"alignment and tail");
  check(s->excludes(5,10,3),"absent");
  auto* v=law->select(4096,1);
  check(!v->excludes(5,10,3) && !law->select(0,2)->excludes(5,10,3),"physical identity and write token");
  for(unsigned n=1;n<=81;++n)for(unsigned i=0;i<4150;++i){
    unsigned k=1;
    while(k<n && k*50<i)++k;
    check(k==Law::reachable(100,100+i,n),"count");
  }
  U seed=0xf8a890ffee12ULL;
  auto rnd=[&](){seed^=seed<<13;seed^=seed>>7;seed^=seed<<17;return seed;};
  U direct=0,hits=0,trials=0,cases=0,edits=0,scalar_steps=0;
  for(bool seeded:{false,true}){
    auto a=std::make_unique<Cpu>(8U<<20), b=std::make_unique<Cpu>(8U<<20);
    constexpr std::array<std::uint8_t,49> code{
        0x48,0x8b,0x41,0x1e,0x48,0x3b,0x02,0x75,0x18,0x48,0x8b,0x41,0x26,0x48,0x3b,0x42,0x08,0x75,0x0e,
        0x8b,0x41,0x2e,0x3b,0x42,0x10,0x75,0x06,0xf6,0x41,0x07,0x01,0x74,0x10,0x48,0x8d,0x41,0x32,
        0x48,0x3b,0x47,0x38,0x48,0x1b,0xc9,0x48,0x23,0xc8,0x75,0xcf};
    constexpr U data=0xe000, key=0xd000, end=0xd838;
    std::array<std::uint8_t,4096> page;
    for(auto& byte:page)byte=rnd();
    for(auto* c:{a.get(),b.get()}){
      boot(*c,seeded);
      c->set_law_composer(true);
      c->memory.enable_code_page_versions(true);
      c->enable_page_translation_cache();
      c->memory.write_block(scan_loop,code.data(),code.size());
      c->memory.write_block(data,page.data(),page.size());
    }
    for(unsigned i=0;i<2500;++i) {
      const U start=data+(i/250)%7;
      const unsigned limit=i%13==0?81:unsigned(5+rnd()%76);
      const unsigned budget=i%11==0?650:unsigned(16+rnd()%640);
      const U stop=start+50*limit-(i%8==0?1:0);
      std::array<std::uint8_t,20> query;
      for(auto& byte:query)byte=rnd();
      const unsigned target=1+rnd()%(limit-1);
      const bool edit=i%17==0;
      const bool watch=i%127!=0;
      for(auto* c:{a.get(),b.get()}){
        c->memory.enable_code_page_versions(watch);
        c->memory.write_block(key,query.data(),query.size());
        c->write64(end,stop);
        if(edit) {
          c->memory.write_block(start+50*target+30,query.data(),query.size());
          c->write8(start+50*target+7,0);
        }
        c->eip=scan_loop;c->halted=false;c->eflags=2|Cpu::DF|Cpu::AF;
        c->regs[Cpu::EAX]=~U(0);c->regs[Cpu::ECX]=start;
        c->regs[Cpu::EDX]=key;c->regs[Cpu::EDI]=end-0x38;
        for(int t=0;t<8;++t)one(*c);
      }
      const auto& ev=a->evolution_stats();
      const U old=ev.excluded_steps;
      unsigned n=a->try_scan_loop_batch(budget);
      check(n&&n<=budget,"budget");
      check(ev.excluded_steps==old || (ev.excluded_steps-old==n && n%8==0 && n>=16),"credit");
      if(edit||!watch)check(ev.excluded_steps==old,"invalidated");
      for(unsigned j=0;j<n;++j)one(*b);
      check(a->regs==b->regs&&a->eip==b->eip&&a->eflags==b->eflags&&a->instructions==b->instructions,"architectural state");
      ++cases;edits+=edit;scalar_steps+=n;
    }
    direct+=a->evolution_stats().excluded_steps;
    hits+=a->evolution_stats().excluded_ranges;
    trials+=a->evolution_stats().exclusion_trials;
  }
  check(hits>1500,"proof disconnected");
  std::cout<<"EXCLUSION_PASS checks="<<checks<<" cases="<<cases<<" direct="<<direct
           <<" scalar_steps="<<scalar_steps<<" writes="<<edits<<" trials="<<trials<<" hits="<<hits<<"\n";
}
