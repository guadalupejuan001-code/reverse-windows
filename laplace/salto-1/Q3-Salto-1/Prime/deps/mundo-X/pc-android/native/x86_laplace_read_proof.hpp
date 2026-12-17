// Included in Cpu. A proof lives in the same per-vCPU slot as the exact
// program bytes. Never retain translated pointers, RAM bytes or addresses
// across changes to the recipe. Only ordinary, read-only RAM is eligible.
struct ReadProof {
  using U=std::uint64_t;
  struct Page { U linear,bus,version; unsigned first,end; };
  struct Region {
    std::array<Page,6> pages;
    unsigned count=0;
    void note(U address,U bus,unsigned width) noexcept {
      if(count>pages.size())return;
      const unsigned offset=unsigned(address&4095);
      const auto page=address-offset;
      for(unsigned i=0;i<count;++i) {
        auto& p=pages[i];
        if(p.linear!=page)continue;
        if(p.bus+offset!=bus) {count=pages.size()+1;return;}
        p.first=std::min(p.first,offset);
        p.end=std::max(p.end,offset+width);
        return;
      }
      if(count==pages.size() || (bus&4095)!=offset) {count=pages.size()+1;return;}
      pages[count++]={page,bus-offset,0,offset,offset+width};
    }
    bool test(Cpu& cpu,bool record) noexcept {
      if(!count || count>pages.size() || !cpu.a20_enabled || tls_ram_lane || cpu.on_ram_lane())return false;
      for(unsigned i=0;i<count;++i) {
        auto& p=pages[i];
        auto physical=cpu.law_memory_piece(p.linear+p.first,p.end-p.first,false,0,0,nullptr);
        if(!physical || *physical!=p.bus+p.first)return false;
        if(record)p.version=cpu.memory.watch_code_page(p.bus);
        if(!p.version || p.version!=cpu.memory.code_page_version(p.bus))return false;
      }
      return true;
    }
  };
  struct Result {
    Region reads{};
    std::array<U,16> before{},after{};
    unsigned rounds=0;
  };
  std::array<Result,8> table{};
  unsigned in=0,out=0;
  explicit ReadProof(const mundo_x::laplace::Law& law) {
    using namespace mundo_x::laplace;
    for(Ref i=0;i<law.graph.size();++i)if(law.graph[i].op==Op::Input) {
      const auto r=Place::from_key(law.graph[i].imm);
      if(r.space==Space::Register && r.index<16) in|=1u<<r.index;
    }
    for(auto a:law.assigns)if(a.place.space==Space::Register && a.place.index<16) out|=1u<<a.place.index;
  }
  Result& select(const std::array<U,16>& r) noexcept {
    U hash=0;
    for(auto m=in;m;m&=m-1) hash=(hash^r[__builtin_ctz(m)])*0x9e3779b185ebca87ULL;
    return table[hash>>61];
  }
  unsigned replay(Cpu& cpu,std::array<U,16>& r,unsigned grant) noexcept {
    auto& t=select(r);
    if(!t.rounds || t.rounds>grant)return 0;
    for(auto m=in;m;m&=m-1) {
      const auto i=__builtin_ctz(m);
      if(t.before[i]!=r[i])return 0;
    }
    if(!t.reads.test(cpu,false)){t.rounds=0;return 0;}
    for(auto m=out;m;m&=m-1) {
      const auto i=__builtin_ctz(m);
      r[i]=t.after[i];
    }
    return t.rounds;
  }
  bool save(Cpu& cpu,Region& area,unsigned rounds,const std::array<U,16>& tail) noexcept {
    if(rounds<12 || !area.test(cpu,true))return false;
    select(cpu.regs)={area,cpu.regs,tail,rounds};
    return true;
  }
};
