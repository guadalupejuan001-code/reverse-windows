#define main unused_130_suite
#include "../w130/series_test.cpp"
#undef main

// Exercise the production scheduler, including the last scalar boundary.
// A: no series. B: exact programs only. C: same programs with admission network.
static void loops(bool cancellation) {
  Bytes body;
  if(cancellation) {
    for(unsigned i=0;i<16;++i) body.insert(body.end(),{0x0f,0x57,0xc1});
  } else {
    for(unsigned i=0;i<3;++i)
      body.insert(body.end(),{0x66,0x0f,0x6e,0xc2,0x0f,0x57,0xc9,0x0f,0x58,0xc1,
                               0x0f,0x59,0xc2,0x0f,0x2f,0xc1});
  }
  constexpr unsigned rounds=5000;
  const auto guest=rounds*(2+(cancellation?16:15));
  body.insert(body.end(),{0x48,0xff,0xc9,0x75,std::uint8_t(-5-int(body.size()))});
  std::array<std::vector<U>,3> times;
  std::array<U,3> extended{},folds{};
  std::array<std::unique_ptr<PcMachine>,3> machines;
  for(unsigned mode=0;mode<3;++mode){
    machines[mode]=std::make_unique<PcMachine>(32U<<20);
    boot(*machines[mode],true);
    machines[mode]->cpu.enable_series_advisor(mode==2);
  }
  cosmic_pc::BusMutex mutex;
  std::unique_lock<cosmic_pc::BusMutex> lock(mutex);
  // One warm-up and all six permutations.
  for(unsigned mode:{0,1,2, 0,1,2, 1,2,0, 2,0,1, 0,2,1, 2,1,0, 1,0,2}) {
    auto& pc=*machines[mode]; auto& c=pc.cpu;
    PcMachine::set_disabled_batches(mode?0:PcMachine::kOffSeries);
    load(c,body); c.regs.fill(0); c.eflags=2;c.mxcsr=0x1f80;c.xmm={};
    c.regs[Cpu::ECX]=rounds;c.regs[Cpu::EDX]=0x3f800000U;
    c.xmm[1].fill(27); c.xmm[2][3]=0x40;
    const auto before=c.instructions;
    const auto start=D::now();
    for(unsigned i=0;i<guest/5000;++i) pc.run(5000,Clock::time_point::max(),false,&lock);
    const auto ns=D::now()-start;
    c.materialize_ether_flags();
    check(!c.fault && c.instructions-before==guest && c.eip==code+body.size() && !c.regs[Cpu::ECX],"guest loop");
    auto& ref=machines[0]->cpu;
    check(c.regs==ref.regs && c.eflags==ref.eflags && c.mxcsr==ref.mxcsr && c.xmm==ref.xmm,"timed result");
    const auto& s=c.laplace_dispatch_stats().control.series;
    extended[mode]=s.extended_steps;folds[mode]=s.folds;
    times[mode].push_back(ns);
  }
  PcMachine::set_disabled_batches(0);
  check(!extended[0] && extended[1] && extended[2] && (!cancellation || (folds[1] && folds[2])),"no automatic series");
  std::cout<<"LOOP_PASS kind="<<(cancellation?"xor":"mixed")<<" native="<<Cpu::ether_arm64_host()<<" steps="<<guest;
  for(auto& v:times) { std::sort(v.begin()+1,v.end()); std::cout<<" "<<(v[3]+v[4])/2; }
  std::cout<<" ns (off / exact / exact+net)\n";
}

struct Trial { U ns=0,attempts=0,hits=0,bad=0,deferred=0,updates=0,late=0; };
static Trial cold(bool enabled,bool swap) {
  auto a=std::make_unique<PcMachine>(32U<<20); boot(*a);
  auto& c=a->cpu; c.enable_series_advisor(enabled);
  constexpr unsigned sites=4096;
  std::vector<std::uint8_t> source(sites*32+256,0x90);
  for(unsigned i=0;i<sites;++i) {
    // Alternate a single valid instruction before a boundary and a valid pair.
    // After the halfway point the relationship can reverse.
    auto* bytes=source.data()+i*32;
    bytes[0]=0x0f; bytes[1]=i%2?0x57:0x58; bytes[2]=0xc1;
    if(bool(i%2)==(swap && i>=sites/2)) {
      bytes[3]=0x0f; bytes[4]=0x57; bytes[5]=0xc2;
    }
  }
  c.memory.write_block(code,source.data(),source.size());
  const auto start=D::now();
  for(unsigned i=0;i<sites;++i) {
    const auto ip=code+i*32;
    // All sites receive their first scalar observation. One in eight
    // recurs enough for forced exploration, including changed contexts.
    c.eip=ip; scalar(c);
    const unsigned visits=(i%16<2)?5:1;
    for(unsigned k=0;k<visits;++k) {
      c.eip=ip;
      const auto n=c.series_candidate()?c.try_laplace_series(D::Boot,2):0;
      if(!n){scalar(c);scalar(c);}
      check(c.eip==ip+(bool(i%2)==(swap && i>=sites/2)?6:4) && !c.fault,"cold state");
    }
  }
  const auto ns=D::now()-start;
  const auto& g=c.laplace_dispatch_stats().control;
  const auto& s=g.series;
  const auto& m=g.work[G::Series];
  check(!enabled || (s.predictions && s.trained && s.deferred_once),"no learning");
  return {ns,m.attempts,m.hits,m.attempts-m.hits,s.deferred_once,s.trained,s.recovered_delays};
}
static void prediction(bool swap) {
  std::array<std::vector<U>,2> times;
  Trial result[2];
  for(unsigned i=0;i<20;++i) {
    const bool on=(i+i/2)&1;
    result[on]=cold(on,swap);
    if(i>=2) times[on].push_back(result[on].ns);
  }
  check(result[1].bad<result[0].bad,"no failed probes saved");
  if(swap) check(result[1].late,"no forced recovery");
  for(unsigned on=0;on<2;++on) {
    auto& t=result[on]; auto& v=times[on]; std::sort(v.begin(),v.end());
    std::cout<<"NET_PASS swap="<<swap<<" network="<<on<<" hits="<<t.hits<<" failures="<<t.bad
             <<" deferred="<<t.deferred<<" updates="<<t.updates<<" recovered="<<t.late<<" ns="<<v[v.size()/2]<<std::endl;
  }
}
int main() {
  prediction(false);prediction(true);loops(false);loops(true);
}
