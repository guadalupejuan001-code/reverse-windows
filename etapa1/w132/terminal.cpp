#define main original_130
#include "../w130/series_test.cpp"
#undef main
int main(){
  using Law=ether_arm64::Terminal;
  auto a=std::make_unique<PcMachine>(32u<<20),b=std::make_unique<PcMachine>(32u<<20);
  boot(*a,true);boot(*b);
  auto &c=a->cpu,&r=b->cpu;
  c.set_law_composer(true);
  std::mt19937_64 rnd(0x1324);
  const auto decode=[](const Bytes& x){return ether_arm64::decode(x.data(),x.size(),code);};
  for(const Bytes& x:std::vector<Bytes>{{0x48,0x89,0x03,0x48,0x85,0xc0,0x75,0x08},
      {0x48,0x8b,3,0x48,0x03,0x01,0x75,8},{0x50,0x48,0x85,0xc0,0x75,8},
      {0x48,0x89,0xd8,0x48,0xd1,0xc8,0x75,8}}) {
    Law m;
    check(!m.infer(decode(x)),"store, two loads, stack or rotate");
  }
  Law::Table table;
  unsigned native=0,accepted=0,registers=0,loaded=0,edits=0;
  for(unsigned i=0;i<240;++i) {
    ++cases;
    const bool read=i%3==1;
    Bytes bytes=read?Bytes{0x48,0x8b,0x03}:Bytes{0x48,0x89,0xd8};
    auto emit=[&](unsigned x){bytes.push_back(std::uint8_t(x));};
    // Deliberately vary both input and dead registers, partial writes,
    // ALU flags, branch predicates and the bytes present at the same RIP.
    for(unsigned j=0;j<1+i%4;++j) {
      switch(rnd()%6) {
        case 0:emit(0x48);emit(0x21);emit(0xd0);break;
        case 1:emit(0x48);emit(0x31);emit(0xd0);break;
        case 2:emit(0x48);emit(0x83);emit(0xe0);emit(rnd());break;
        case 3:emit(0x48);emit(0x09);emit(0xd0);break;
        case 4:emit(0x48);emit(0x8d);emit(0x44);emit(0x50);emit(rnd());break;
        default:emit(0x48);emit(0x29);emit(0xd0);
      }
    }
    emit(0x48);emit(0x39);emit(0xc8);emit(0x70|(i%16));emit(8);
    auto block=decode(bytes);Law m;
    if(!m.infer(block) || block.size!=bytes.size())continue;
    check(m.memory==read && (m.writes&1) && !(m.reads&1),"incorrect dependency graph");
    ++accepted;
    load(c,bytes);load(r,bytes);
    const U x=rnd(),y=rnd(),z=rnd();
    auto& p=table.at(code);
    p={};
    check(p.identify(code,bytes.data(),block),"site");
    U old_after=0;
    for(unsigned k=0;k<64;++k) {
      bool edit=k%23==0;
      if(edit){
        U v=rnd();c.write64(data0,v);r.write64(data0,v);
        if(k && read)++edits;
      }
      for(auto& reg:c.regs)reg=rnd();
      c.regs[3]=read?data0:x;c.regs[2]=y;c.regs[1]=z+(k/29);
      r.regs=c.regs;
      c.eflags=r.eflags=2|(rnd()&0x8d5);
      c.eip=r.eip=code;
      const auto before=c.regs;
      if(!k)p.begin(m.reads,before.data());
      for(unsigned j=0;j<block.count;j++)scalar(r);
      if(!k){old_after=r.regs[0];p.commit(m.writes,r.regs.data(),1,2);}
      if(!read && k<29) {
        check(p.matches(m.reads,before.data()),"unused inputs changed");
        auto q=before;U l=0,h=0;p.apply(m.writes,q.data(),l,h);
        check(q==r.regs && l==1 && h==2 && q[0]==old_after,"terminal substitution");
      }
      if(k>=29)check(!p.matches(m.reads,before.data()),"live register changed");
      if(!Cpu::ether_arm64_host())continue;
      const auto& ev=c.evolution_stats();
      U old=ev.terminal_steps;
      auto n=c.try_ether_arm64_block(block.count);
      check(n==block.count,"ARM64 did not retire complete block");
      c.materialize_ether_flags();
      check(c.regs==r.regs && c.eflags==r.eflags && c.eip==r.eip,"retirement");
      if(ev.terminal_steps!=old) {
        check((!read||!edit) && k%29 && ev.terminal_steps-old==n,"stale answer");
        if(read)++loaded;else ++registers;
      }
      ++native;
    }
    bytes[0]^=1;
    check(p.identify(code,bytes.data(),block) && !p.stored,"modified program");
  }
  check(accepted>100,"missing cases");
  if(Cpu::ether_arm64_host())check(loaded && registers,"terminal reuse not reached");
  std::cout<<"TERMINAL_PASS checks="<<checks<<" blocks="<<accepted<<" native="<<native
           <<" hits_register="<<registers<<" hits_read="<<loaded<<" edits="<<edits
           <<" direct="<<c.evolution_stats().terminal_steps<<"\n";
}
