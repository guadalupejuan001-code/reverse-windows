#define main original_130
#include "../w130/series_test.cpp"
#undef main
int main(){
  auto a=std::make_unique<PcMachine>(32u<<20),b=std::make_unique<PcMachine>(32u<<20);
  boot(*a,true);boot(*b);
  auto &c=a->cpu,&ref=b->cpu;
  c.set_law_composer(true);
  std::mt19937_64 rnd(0x132);
  unsigned matched=0,native=0;
  for(unsigned i=0;i<12000;++i) {
    ++cases;
    Bytes bytes;
    const bool wide=i&1;
    auto emit=[&](unsigned x){bytes.push_back(x);};
    auto prefix=[&](){if(wide)emit(0x48);};
    prefix();emit(0x89);emit(0xd8);
    prefix();emit(0x83);emit(0xc0);emit(rnd());
    unsigned length=2+rnd()%6;
    for(unsigned j=0;j<length;j++) {
      prefix();
      switch(rnd()%7){
        case 0:emit(0x8d);emit(0x44);emit(0x50);emit(rnd());break;
        case 1:emit(0x29);emit(0xc0|(rnd()%4)<<3);break;
        case 2:emit(0x01);emit(0xc0|(rnd()%4)<<3);break;
        case 3:emit(0x83);emit(0xe8);emit(rnd());break;
        case 4:emit(0x31);emit(0xc0);break;
        case 5:emit(0x89);emit(0xc2);break;
        case 6:emit(0x89);emit(0xd1);break;
      }
    }
    prefix();emit(0x39);emit(0xd0);
    emit(0x70|(rnd()%16));emit(8);
    auto block=ether_arm64::decode(bytes.data(),bytes.size(),code);
    ether_arm64::Substitution law;
    if(!law.compile(block))continue;
    ++matched;
    for(auto& x:c.regs)x=rnd();
    ref.regs=c.regs;c.eflags=ref.eflags=(rnd()&0x8d5)|2;
    load(c,bytes);load(ref,bytes);
    auto regs=c.regs;
    U left=0,right=0;
    law.apply(regs.data(),left,right);
    for(unsigned j=0;j<block.count;j++)scalar(ref);
    if(regs!=ref.regs)std::cerr<<"size "<<block.count<<std::endl;
    check(regs==ref.regs,"wrong substitution");
    if(block.count==length+4){
      check(left==(regs[0]&law.mask)&&right==(regs[2]&law.mask),"wrong flag inputs");
      if(Cpu::ether_arm64_host()) {
        auto n=c.try_ether_arm64_block(block.count);
        if(!n)continue;
        c.materialize_ether_flags();
        check(n==block.count && c.regs==ref.regs && c.eip==ref.eip && c.eflags==ref.eflags,"native frame");
        ++native;
      }
    }
  }
  check(matched>5000,"no laws");
  if(Cpu::ether_arm64_host())check(native && c.evolution_stats().substitution_steps,"no direct dispatches");
  std::cout<<"SUBSTITUTION_PASS matched="<<matched<<" arm64="<<native<<" direct="<<c.evolution_stats().substitution_steps<<std::endl;
}
