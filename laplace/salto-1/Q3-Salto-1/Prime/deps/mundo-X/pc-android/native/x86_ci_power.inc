// A low address match may neither execute work nor shorten a scheduler
// turn on its own. Recheck permissions and use a physical page/version
// or a fresh digest, including both sides of the cross-page square.
inline bool Cpu::ci_verify_power_page(unsigned i,std::uint64_t& physical) {
  if(i>=2)return false;
  const auto va=(eip&~std::uint64_t(65535))+0x5000+i*4096;
  const auto addr=counted_loop_ram_address(CS,va,4096,Access::Execute);
  if(!addr)return false;
  physical=*addr;
  auto& old=ci_power_pages_[i];
  const auto version=memory.code_page_version(physical);
  if(!version||old.physical!=physical||old.version!=version) {
    std::array<std::uint8_t,4096> page;
    memory.read_block(physical,page.data(),page.size());
    const bool ok=ci_power::digest(page.data())==ci_power::expected[i];
    old={physical,memory.watch_code_page(physical),ok};
  }
  return old.matches;
}

inline bool Cpu::ci_power_verified_entry() {
  if(!can_cache_translations()||!(cr0&0x80000000U)||fault||halted||transaction_||
     interrupt_shadow_||stack_segment_shadow_||(dr7_&0xffU)||
     (eflags&(TF|0x10000U|0x20000U))||step_trace_hook||irq_trace_hook||
     oracle_before_step||oracle_after_step)return false;
  try {
    std::uint64_t p;
    return ci_verify_power_page(unsigned((eip>>12)&15)-5,p)&&
           ((eip&65535U)!=0x5f69||ci_verify_power_page(1,p));
  }catch(const std::exception&){return false;}
}

// One or more complete native rows. No advance past a grant, no speculative
// store, no cached operand, and no optimization of a comparison or verdict.
inline unsigned Cpu::execute_ci_power(unsigned budget) {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
  using namespace mundo_x::laplace::montgomery;
  const unsigned tag=ci_power::hint(eip);
  if (!tag || !ci_power_candidate() || budget<ci_power::unit(tag) || !can_cache_translations() ||
      !(cr0&0x80000000U) || cpl()!=0 || fault || halted || transaction_ ||
      interrupt_shadow_ || stack_segment_shadow_ || (dr7_&0xffU) ||
      (eflags&(TF|0x10000U|0x20000U)) || step_trace_hook || irq_trace_hook ||
      oracle_before_step || oracle_after_step) return 0;
  const bool tri=tag>=33&&tag<=36,diag=tag>=37,block=tri||diag;
  const unsigned k=(tag-1)/8, start=block?0:(tag-1)%8;
  const unsigned n=std::min(8-start,budget/ci_power::cost);
  const unsigned part=block?(tag-33)%4:0;
  const bool partial=block&&(part||budget<(tri?115U:82U));
  constexpr unsigned first_word[]={1,2,5,6},word_count[]={1,3,1,2};
  const unsigned pos=tri?(partial?first_word[part]:1):diag?4*part:start;
  const unsigned steps=partial?ci_power::unit(tag):tri?115:diag?82:n*ci_power::cost;
  const unsigned bytes=tri?(partial?8*word_count[part]:56):diag?(partial?32:128):8*n;
  const unsigned end=partial?part+1:4;
  const U base=eip&~U(65535),next=base+(tri?ci_power::tri_ip[end]:
                 diag?ci_power::diag_ip[end]:ci_power::off[k][start+n]);
  if (!canonical(next) || instructions>UINT64_MAX-steps) return 0;
  const U a=regs[ECX],b=regs[k==Multiply?R8:EDI]+8*start;
  const U d=regs[k==Multiply?EDI:R8]+8*pos;
  const auto overlap=[](U x,unsigned m,U y,unsigned l){return x<y+l && y<x+m;};
  try {
    const unsigned first=unsigned((eip-base)>>12)-5,last=unsigned((next-1-base)>>12)-5;
    std::array<U,2> code{};
    for(unsigned i=first;i<=last;++i)if(!ci_verify_power_page(i,code[i]))return 0;
    const auto f=counted_loop_ram_address(DS,a,64,Access::Read);
    const auto to=counted_loop_ram_address(DS,d,bytes,Access::Write);
    if(!f||!to||overlap(*to,bytes,*f,64)||memory.may_touch_page_tables(*to,bytes))return 0;
    for(unsigned i=first;i<=last;++i)if(overlap(*to,bytes,code[i],4096))return 0;
    Block m,q{},out{};
    Wide wide{};
    memory.read_block(*f,reinterpret_cast<std::uint8_t*>(m.data()),64);
    constexpr unsigned dst[]={ESI,EBP,R10,R11,R12,R13,R14,R15};
    Registers r{};
    for(unsigned i=0;i<8;++i)r.column[i]=regs[dst[i]];
    r.carry=flag(CF);r.overflow=flag(OF);
    auto* data=reinterpret_cast<std::uint8_t*>(block?wide.data()+pos:out.data());
    r.high=regs[EBX];
    if(tri) {
      if(!part) {
        const auto from=counted_loop_ram_address(DS,d,56,Access::Read);
        if(!from||*from!=*to)return 0;
        memory.read_block(*from,data,56);
      }
      if(partial) triangle_part(part,m,wide,r);
      else triangle(m,wide,r);
    } else if(diag) {
      memory.read_block(*to,data,bytes);
      diagonal(m,wide,regs[ESI],regs[EDI],r,2*part,partial?2:8);
    }
    else {
      if(k!=Eliminate) {
        memory.read_block(*to,data,bytes);
        const auto g=counted_loop_ram_address(DS,b,bytes,Access::Read);
        if(!g||overlap(*g,bytes,*to,bytes))return 0;
        memory.read_block(*g,reinterpret_cast<std::uint8_t*>(q.data()),bytes);
      }
      if(!resolve({Kind(k),start,n,regs[EDI]},m,q,out,r))return 0;
    }
    std::array<std::uint8_t,6> tail{};
    const bool adcx=tri&&partial&&(part==1||part==2);
    const unsigned size=adcx?6:tri&&end==4?3:block?4:6;
    const auto ip=counted_loop_ram_address(CS,next-size,size,Access::Execute);
    if(!ip)return 0;
    memory.read_block(*ip,tail.data(),size);
    decoded_.reserve(tail.size());
    {
      const auto pins=memory.pin_writes();
      memory.prepare_write(*to,bytes);
      memory.write_block(*to,data,bytes);
    }
    for(unsigned i=0;i<8;++i)regs[dst[i]]=r.column[i];
    regs[EAX]=r.low;regs[EBX]=r.high;regs[EDX]=r.multiplier;
    if((tri&&(!part||end==4))||k==Eliminate) {set_flag(ZF,true);set_flag(SF,false);set_flag(PF,true);}
    set_flag(CF,r.carry);set_flag(OF,r.overflow);
    start_cs_=segments[CS];start_ip_=next-size;cursor_=eip=next;
    decoded_.assign(tail.begin(),tail.begin()+size);ip_written_=false;
    opcode_=block&&!adcx?tail[1]:0x0f38;repeat_=block?0:0xf3;
    rex_=tail[block&&!adcx?0:1];operand_override_=adcx;
    constexpr unsigned tri_adds[]={13,16,14,14};
    if(partial) ci_mulsub32_stats_.square_part_steps+=steps;
    else if(tri) ++ci_mulsub32_stats_.triangles;
    else if(diag) ++ci_mulsub32_stats_.diagonals;
    else ci_mulsub32_stats_.power_rows[k]+=n;
    const unsigned products=tri?(partial?7:28):diag?(partial?2:8):n*(8+(k==Eliminate));
    laplace_products_+=products;
    const unsigned carries=tri?(partial?tri_adds[part]:57):diag?(partial?(part?8:10):34):n*(17+(k!=Eliminate));
    laplace_carry_words_+=carries;
    retire_guest_work(steps);
    const unsigned arithmetic=products+carries+(tri?(partial?unsigned(!part||end==4):2):k==Eliminate?n:0);
    batch_families_.note(RetireFamily::Arithmetic,arithmetic);
    batch_families_.note(RetireFamily::Registers,steps-arithmetic);
    retired_escapes_.bins[0][0xf6]+=carries;
    return steps;
  } catch(const std::exception&) {return 0;}
#else
  (void)budget;
  return 0;
#endif
}
