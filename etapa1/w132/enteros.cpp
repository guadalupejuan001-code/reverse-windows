// Same inputs in two independent builds. Baseline uses only the original scalar CPU.
#define main unused_130_suite
#include "../w130/series_test.cpp"
#undef main
static void user(Cpu& c) {
  c.write64(0x1000,0x2007); c.write64(0x2000,0x3007);
  for(unsigned i=0;i<8;++i) c.write64(0x3000+8*i,0x87+(U(i)<<21));
  c.gdtr = {0x2f, 0x14000};
  c.write64(0x14018, 0x00af9b000000ffffULL);
  c.write64(0x14020, 0x00affb000000ffffULL);
  c.write64(0x14028, 0x00cff3000000ffffULL);
  const std::array<std::uint8_t, 18> iret{0x6a, 0x2b, 0x68, 0xf8, 0xff, 0x1e, 0x00, 0x6a, 0x02,
                                          0x6a, 0x23, 0x68, 0x00, 0x00, 0x10, 0x00, 0x48, 0xcf};
  c.memory.write_block(0xa000,iret.data(),iret.size());
  c.eip=0xa000;
  for(unsigned i=0;i<6;++i)scalar(c);
  check(c.cpl()==3 && c.eip==0x100000,"CPL3");
}

static void verify(bool ring) {
  auto ca=std::make_unique<PcMachine>(32u<<20),cb=std::make_unique<PcMachine>(32u<<20);
  boot(*ca);boot(*cb);
  Cpu &c=ca->cpu,&r=cb->cpu;
  if(ring) {user(c);user(r);}
  load(c,{0x83,0xc0,0x02}); scalar(c);
  std::mt19937_64 rng(0xfc5147u+ring);
  unsigned executed=0, taken=0;
  for(unsigned it=0;it<18000;it++) {
    ++cases;
    Bytes p;
    auto emit=[&](unsigned x){p.push_back(std::uint8_t(x));};
    auto dword=[&](unsigned x){for(unsigned j=0;j<32;j+=8)emit(x>>j);};
    auto random=[&](){return unsigned(rng());};
    const unsigned count=2+random()%14;
    for(unsigned j=1;j<count;j++) {
      const auto rm=0xc0|(random()&63);
      unsigned o=random()%14;
      if(j==1 && it%3==0)o=12;
      const auto rex=random()%3?0x40|(random()&15):0;
      if(rex&&o!=12)emit(rex);
      switch(o) {
        case 0:case 1:case 2:emit(0x83);emit(rm);emit(random());break;
        case 3:emit(0x81);emit(rm);dword(random());break;
        case 4:emit(0x8d);emit(0x44|(rm&56));emit(random());emit(random());break;
        case 5:emit(0x63);emit(rm);break;
        case 6:emit(0x39);emit(rm);break;
        case 7:emit(0x3b);emit(rm);break;
        case 8:emit(0x85);emit(rm);break;
        case 9:emit(0xc1);emit(rm|32);emit(random());break;
        case 10:emit((it%2)?0xd1:0xd3);emit(rm|32);break;
        case 11:emit(0x0f);emit(0xb6|(random()&9));emit(rm);break;
        case 12:if(j==1) {emit(0x0f);emit(0xb6|(random()&9));emit(0x41|(rm&56));emit(random()%100);}
                else {emit(0xb8|(rm&7));dword(random());} break;
        case 13:emit((random()&0x38)|1|(random()&2));emit(rm);break;
      }
    }
    if(it&1){emit(0xf);emit(0x80|(random()&15));dword(5);}
    else {emit(0x70|(random()&15));emit(4);}
    for(auto& v:c.regs)v=rng();
    c.regs[1]=data0;c.eflags=(random()&0x8d5)|2;
    r.regs=c.regs;r.eflags=c.eflags;
    std::array<std::uint8_t,128> data,after;
    for(auto& b:data)b=random();
    for(auto cpu:{&c,&r}) {load(*cpu,p);cpu->memory.write_block(data0,data.data(),data.size());}
    unsigned n=it%4?count:2+random()%(count-1);
    const auto orig=c.batch_families().retired,other=r.scalar_families();
    for(unsigned j=0;j<n;j++)scalar(r);
    auto got=c.try_laplace_series(it&1?D::Secondary:D::Boot,n);
    if(got!=n || c.regs!=r.regs || c.eflags!=r.eflags || c.eip!=r.eip) {
      std::cerr<<"got "<<got<<" n "<<n<<" flags "<<c.eflags<<" vs "<<r.eflags<<" code";
      for(auto ch:p)std::cerr<<" "<<std::hex<<unsigned(ch);
      std::cerr<<std::dec<<std::endl;
      check(false,"integer state");
    }
    for(unsigned i=0;i<orig.size();i++)
      check(c.batch_families().retired[i]-orig[i]==r.scalar_families()[i]-other[i],"retirement");
    check(c.last_decoded_bytes()==r.last_decoded_bytes(),"last bytes");
    c.memory.read_block(data0,after.data(),after.size());
    check(after==data,"write from read-only block");
    executed+=n;
    taken+=c.eip>code+p.size();
  }
  load(c,{0x83,0xc0,1,0x75,0xfb});
  check(!c.try_laplace_series(D::Boot,2),"loop stolen");
  load(c,{0x83,0xc0,1,0x0f,0x85,1,0x10,0,0});
  check(!c.try_laplace_series(D::Boot,2),"cross page branch");
  load(c,{0x48,0x83,0xc0,1,0x8b,0x18});
  check(!c.try_laplace_series(D::Boot,2),"unsafe address feedback");
  std::cout<<"INT_PASS ring="<<ring<<" cases=18000 steps="<<executed<<" taken="<<taken<<std::endl;
}
int main(){verify(false);verify(true);}
