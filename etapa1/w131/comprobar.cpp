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

static U digest=0xcbf29ce484222325ULL;
static void mix(U v) {digest=(digest^v)*0x100000001b3ULL;}
static void mix_state(const Cpu& c) {
  for(auto v:c.regs) mix(v);
  for(const auto& x:c.xmm) for(auto v:x) mix(v);
  mix(c.eflags); mix(c.mxcsr); mix(c.eip); mix(c.cr2);
  for(auto v:c.last_decoded_bytes()) mix(v);
}
static void corpus(bool ring) {
  auto a=std::make_unique<PcMachine>(32U<<20);
  auto b=std::make_unique<PcMachine>(32U<<20);
  boot(*a); boot(*b);
  auto& c=a->cpu; auto& ref=b->cpu;
  if(ring) { user(c); user(ref); }
  // A warm scalar hint is enough to exercise all subsequent code replacements.
  load(c,{0x0f,0x28,0xc1}); scalar(c);
  std::mt19937_64 random(0x131+ring);
  const unsigned fp[]={0x58,0x59,0x51,0x5c,0x5d,0x5e,0x5f};
  const unsigned prefixes[]={0,0x66,0xf2,0xf3};
  constexpr unsigned trials=10000;
  U retired=0;
  for(unsigned j=0;j<trials;++j) {
    ++cases;
    const unsigned count=2+random()%15;
    const bool linear=j%3==0;
    Bytes stream;
    for(unsigned i=0;i<count;++i) {
      unsigned prefix=0,op=0;
      const bool mem=!linear && !(random()%4);
      const unsigned form=linear?random()%3:random()%10;
      switch(form) {
        case 0: op=0x57; break;
        case 1: op=0xef; prefix=0x66; break;
        case 2: op=0x28; break;
        case 3: op=0x54+random()%4; prefix=prefixes[random()%2]; break;
        case 4: op=0x2e + random()%2; prefix=prefixes[random()%2]; break;
        case 5: op=0x6e; prefix=0x66; break;
        case 6: op=0x10; prefix=prefixes[2+random()%2]; break;
        default: op=fp[random()%7]; prefix=prefixes[random()%4]; break;
      }
      if(prefix) stream.push_back(prefix);
      if(random()%2) stream.push_back(0x40|(random()&unsigned(mem?12:13)));
      stream.push_back(0x0f); stream.push_back(op);
      const unsigned reg=random()%8;
      if(mem) {
        stream.push_back(0x41|(reg<<3)); stream.push_back(16*(random()%6));
      } else stream.push_back(0xc0|(reg<<3)|(random()%8));
    }
    for(auto& v:c.regs) v=random();
    c.regs[Cpu::ECX]=data0;
    for(auto& x:c.xmm) for(auto& v:x) v=random();
    if(j%4==0) {
      const std::uint32_t values[]={0x7fc12345U,0x7f800001U,0x80000000U,0x00000001U};
      std::memcpy(c.xmm[0].data(),values,sizeof values);
      c.xmm[1].fill(0);
    }
    c.eflags=(random()&0x8d5)|2;
    c.mxcsr=0x1f80U|(random()&0xe07fU);
    ref.eflags=c.eflags; ref.mxcsr=c.mxcsr; ref.xmm=c.xmm; ref.regs=c.regs;
    std::array<std::uint8_t,128> input,after;
    for(auto& v:input) v=random();
    for(auto* x:{&c,&ref}) {load(*x,stream); x->memory.write_block(data0,input.data(),input.size());}
    const unsigned grant=j%2?count:2+random()%(count-1);
    auto before=c.instructions;
    const auto old=c.batch_families().retired, rold=ref.scalar_families();
    for(unsigned i=0;i<grant;++i) scalar(ref);
#ifdef SCALAR_130
    mix_state(ref);
#else
    const auto n=c.try_laplace_series(j%2?D::Boot:D::Secondary,grant);
    check(n==grant && c.instructions-before==n,"partial budget or count");
    c.memory.read_block(data0,after.data(),after.size());
    check(!c.fault && !c.halted && ref.regs==c.regs && ref.xmm==c.xmm &&
          ref.mxcsr==c.mxcsr && ref.eflags==c.eflags && ref.cr2==c.cr2 &&
          ref.eip==c.eip && ref.last_decoded_bytes()==c.last_decoded_bytes() &&
          ref.segments==c.segments && input==after,"incorrect SIMD effect");
    for(unsigned i=0;i<old.size();++i)
      check(c.batch_families().retired[i]-old[i]==ref.scalar_families()[i]-rold[i],"family");
    mix_state(c);
#endif
    retired+=grant;
  }
  std::cout<<"STATE cpl="<<c.cpl()<<" trials="<<trials<<" steps="<<retired<<" digest="<<std::hex<<digest<<std::dec<<std::endl;
#ifndef SCALAR_130
  const auto& t=c.laplace_dispatch_stats().control.series;
  check(t.rings[ring]==retired && t.vectors==retired && t.extended_steps && t.folds,"new paths");
  std::cout<<"COMPOSE_PASS folds="<<t.folds<<" represented="<<t.fold_steps
           <<" outputs="<<t.fold_outputs<<" xors="<<t.fold_xors<<" extended="<<t.extended_steps<<std::endl;
#endif
}

#ifndef SCALAR_130
static void rejected() {
  auto a=std::make_unique<PcMachine>(32U<<20);boot(*a);
  auto& c=a->cpu;
  const Bytes test{0x0f,0x57,0xd2,0x0f,0x58,0xc1};
  load(c,test); scalar(c); c.eip=code;
  auto decline=[&](Bytes bytes) {
    load(c,bytes);
    const auto r=c.regs; const auto x=c.xmm; const auto flags=c.eflags, control=c.mxcsr;
    const U old=c.instructions, cr2=c.cr2;
    const auto last=c.last_decoded_bytes();
    check(!c.try_laplace_series(D::Boot,16),"unsafe plan");
    check(!c.fault && !c.halted && old==c.instructions && cr2==c.cr2 && x==c.xmm &&
          r==c.regs && flags==c.eflags && control==c.mxcsr && c.eip==code && last==c.last_decoded_bytes(),
          "decline changed state");
  };
  for(unsigned k=7;k<13;++k) { c.mxcsr=0x1f80U^(1U<<k); decline(test); }
  c.mxcsr=0x1f80;
  c.cr0|=8; decline(test); c.cr0&=~U(8);
  c.cr4&=~U(0x200); decline(test); c.cr4|=0x200;
  decline({0x0f,0x57,0xc1,0xf2,0x0f,0x57,0xd2});
  decline({0x0f,0x57,0xc1,0xf3,0x0f,0x2f,0xd2});
  decline({0x66,0x0f,0x6e,0xc1,0x0f,0x0b});
  for(U addr:{data0+1,data0+4095,U(0xfee00000),U(0x800000000000)}) {
    c.regs[Cpu::ECX]=addr;
    decline({0x0f,0x57,0xc1,0x0f,0x58,0x01});
  }
  // Exact-width read at the end of the mapped page.
  c.regs[Cpu::ECX]=data0+4092;
  load(c,{0x0f,0x57,0xc1,0xf3,0x0f,0x58,0x01});
  check(c.try_laplace_series(D::Secondary,2)==2,"4-byte access");
  const auto& t=c.laplace_dispatch_stats().control.series;
  check(t.fp_declines==6 && t.reads==4,"masked exceptions and widths");
  Bytes cancel;
  for(unsigned i=0;i<32;++i) cancel.insert(cancel.end(),{0x0f,0x57,0xc1});
  load(c,cancel); const auto before=c.xmm;
  check(c.try_laplace_series(D::Secondary,32)==32 && c.xmm==before && t.folds==1 &&
        !t.fold_xors && !t.fold_outputs && t.fold_steps==32,"symbolic identity");
  // A smaller budget cannot reuse the full result.
  c.eip=code; c.xmm[1].fill(0x35);
  check(c.try_laplace_series(D::Secondary,31)==31 && t.folds==1 &&
        c.xmm[0][0]==(before[0][0]^0x35),"partial identity");
  cancel[2]=0xc2;
  load(c,cancel); c.xmm[2].fill(0xa0);
  check(c.try_laplace_series(D::Secondary,32)==32 && c.xmm[0][0]==(before[0][0]^0xa0),"stale code");
  check(c.memory.promote_lane_page(code),"lane page");
  load(c,test);
  { Cpu::RamLane lane(c); check(c.try_laplace_series(D::Lane,2)==2,"lane"); }
  // Force a real unmasked division exception. Only the instruction before
  // DIVSS may retire. The flag survives and the destination stays unchanged.
  c.cr4|=0x400; c.mxcsr=0x1d80;
  c.xmm[0].fill(0); c.xmm[0][2]=0x80; c.xmm[0][3]=0x3f;
  c.xmm[1].fill(0); c.xmm[2].fill(0xa5);
  const auto saved=c.xmm[0];
  const auto old_count=c.instructions;
  decline({0x0f,0x57,0xd2,0xf3,0x0f,0x5e,0xc1});
  scalar(c);
  check(c.step()==StepResult::Faulted && c.fault &&
        c.fault->code==cosmic_pc::FaultCode::SimdFloatingPoint &&
        c.xmm[0]==saved && c.xmm[2][0]==0 && (c.mxcsr&4) &&
        c.eip==code+3 && c.instructions==old_count+1,"precise SIMD exception");
  std::cout<<"SAFE_PASS fp_declines="<<t.fp_declines<<" identity=32 prefix=31 changed=1 lane=1 exception=1"<<std::endl;
}

static void six() {
  for(const auto& line:std::vector<std::pair<std::string,Bytes>>{
    {"movaps",{0x0f,0x28,0xc1}},{"xorps",{0x0f,0x57,0xc1}},{"addps",{0x0f,0x58,0xc1}},
    {"mulps",{0x0f,0x59,0xc1}},{"comiss",{0x0f,0x2f,0xc1}},{"movd",{0x66,0x0f,0x6e,0xc1}}}) {
    for(bool prefix:{false,true}) {
      auto a=std::make_unique<PcMachine>(32U<<20);boot(*a);
      auto& c=a->cpu;
      Bytes p;
      if(prefix) p={0x0f,0x28,0xc1,0x0f,0x28,0xca};
      for(int i=0;i<2;++i) p.insert(p.end(),line.second.begin(),line.second.end());
      load(c,p);
      for(unsigned it=0;it<1000;++it) { c.eip=code; for(int i=0;i<(prefix?4:2);++i) scalar(c); }
      c.eip=code;
      check(c.series_candidate() && c.try_laplace_series(D::Secondary,4)==(prefix?4U:2U),"missing series");
    }
    std::cout<<"FORM_PASS "<<line.first<<" repeats=1000"<<std::endl;
  }
}
#endif
// Instruction shapes from the Windows scalar profile, replayed with new
// register choices, displacements and data. No original bytes or addresses.
static void windows_shapes(bool ring) {
  auto a=std::make_unique<PcMachine>(32U<<20),b=std::make_unique<PcMachine>(32U<<20);
  boot(*a); boot(*b); auto& c=a->cpu; auto& ref=b->cpu;
  if(ring) { user(c); user(ref); }
  std::mt19937_64 random(0x1234+ring);
  load(c,{0x0f,0x57,0xc1}); scalar(c);
  for(unsigned i=0;i<4096;++i) {
    ++cases;
    const unsigned dst=random()%8, src=random()%8;
    const auto first=std::uint8_t(0xc0|(dst<<3)|src);
    const auto second=std::uint8_t(0xc0|(random()%64));
    const auto target=std::uint8_t(0x41|(dst<<3));
    const auto off=std::uint8_t(random()%108);
    Bytes p;
    switch(i%8) {
      case 0: p={0x66,0x48,0x0f,0x6e,first,0x0f,0x16,second};break;
      case 1: p={0x0f,0x57,first,0x0f,0x11,target,off};break;
      case 2: p={0x66,0x0f,0x6e,target,off,0x66,0x0f,0x70,second,std::uint8_t(random())};break;
      case 3: p={0x0f,0x12,first,0x0f,0x16,second};break;
      case 4: p={0x66,0x0f,0x16,target,off,0x0f,0x12,target,off};break;
      case 5: p={0x0f,0x57,first,0x0f,0x57,first,0x0f,0x11,target,off};break;
      case 6: p={0x0f,0x57,first,0x0f,0x29,target,16};break;
      default: p={0x0f,0x57,first,0x0f,0x57,first,0x0f,0x11,target,off};break;
    }
    const unsigned count=i%8==5?3:2; // case 7 tests a cut before the store
    for(auto& r:c.regs)r=random();
    c.regs[Cpu::ECX]=data0;
    for(auto& x:c.xmm)for(auto& v:x)v=random();
    ref.xmm=c.xmm;ref.regs=c.regs;ref.eflags=c.eflags;
    std::array<std::uint8_t,128> input,left,right;
    for(auto& v:input)v=random();
    for(auto* x:{&c,&ref}) {load(*x,p);x->memory.write_block(data0,input.data(),input.size());}
    const auto before=c.instructions;
    for(unsigned k=0;k<count;++k)scalar(ref);
    ref.memory.read_block(data0,right.data(),right.size());
#ifdef SCALAR_130
    mix_state(ref);
#else
    const auto n=c.try_laplace_series(D::Secondary,count);
    check(n==count && c.instructions-before==n,"profile count");
    c.memory.read_block(data0,left.data(),left.size());
    check(c.xmm==ref.xmm && c.regs==ref.regs && c.eflags==ref.eflags &&
          c.mxcsr==ref.mxcsr && c.eip==ref.eip && !c.fault && left==right &&
          c.last_decoded_bytes()==ref.last_decoded_bytes(),"profile state");
    mix_state(c);
#endif
    for(auto v:right)mix(v);
  }
  std::cout<<"STATE profile cpl="<<c.cpl()<<" trials=4096 digest="<<std::hex<<digest<<std::dec<<std::endl;
#ifndef SCALAR_130
  const auto& t=c.laplace_dispatch_stats().control.series;
  check(t.writes==3*512*16,"wrong store size");
  load(c,{0x0f,0x57,0xc0,0x0f,0x11,0x01});
  for(U addr:{data0+4090,code,U(0xfee00000),data0}) {
    c.regs[Cpu::ECX]=addr;
    const auto before=c.xmm;
    const auto retired=c.instructions;
    check(!c.try_laplace_series(addr==data0?D::Lane:D::Secondary,2) &&
          c.xmm==before && c.eip==code && c.instructions==retired && t.writes==3*512*16,"unsafe store");
  }
  load(c,{0x0f,0x58,0xc0,0x0f,0x11,0x01});
  check(!c.try_laplace_series(D::Secondary,2),"unproven store");
  load(c,{0x66,0x0f,0x16,0xc0,0x0f,0x57,0xc0});
  check(!c.try_laplace_series(D::Secondary,2),"invalid operand");
  std::cout<<"SHAPES_PASS writes="<<t.writes<<" refused=6"<<std::endl;
#endif
}

int main() {
  corpus(false);corpus(true);
  windows_shapes(false);windows_shapes(true);
#ifndef SCALAR_130
  six(); rejected();
  std::cout<<"SIMD_PASS checks="<<checks<<std::endl;
#endif
}
