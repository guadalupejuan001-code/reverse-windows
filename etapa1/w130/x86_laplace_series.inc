// One bounded straight-line program for ordinary x64 retirements. No
// embedded guest addresses, expected answers, bypasses or symbols.
inline void Cpu::decode_series(SeriesPlan& p, unsigned room) noexcept {
  using O = SeriesOp;
  const auto* b=p.wire.data();
  p.count=p.size=0;
  p.inspected=room;
  unsigned changed=0;
  bool writes=false;
  // Stop before a branch, unknown prefix, unsupported form or a dynamic
  // address dependent on an earlier write. No attempt to parse the suffix.
  while (p.count<p.capacity && room-p.size>=2) {
    O q{};
    unsigned i=q.begin=p.size;
    unsigned a=b[i++];
    if (a==0x66 || a==0xf3) { q.prefix=a; a=b[i++]; }
    if ((a&0xf0)==0x40) {
      if (i>=room) break;
      q.rex=a;
      a=b[i++];
    }
    const auto op=i-1;
    q.opcode=a;
    q.width=(q.rex&8)?8:4;
    bool reverse=false, immediate=false, store=false;
    if (a==0xc4) {
      if (q.rex || q.prefix || room-i<4 || (b[i]&31)!=2 ||
          (b[i+1]&7)!=3 || b[i+2]!=0xf6) break;
      q.kind=O::Mulx;
      q.rex=((~unsigned(b[i]))>>5)&7;
      q.width=(b[i+1]&128)?8:4;
      q.aux=((~unsigned(b[i+1]))>>3)&15;
      i+=3;
    } else if (a==0x0f) {
      if (room-i<2) break;
      const unsigned s=b[i++];
      q.opcode=0xf00|s;
      q.width=16;
      q.aligned=true;
      if(s==0x38 || s==0x3a) {
        if(room-i<2) break;
        q.ext=b[i++];
        if(s==0x38 && q.ext==0xf6 && q.prefix) {
          q.kind=q.prefix==0x66?O::Adcx:O::Adox;
          q.width=(q.rex&8)?8:4;
          q.aligned=false;
        } else if(s==0x38 && q.ext>=0xcb && q.ext<=0xcd && !q.prefix) q.kind=O::Sha;
        else if(s==0x38 && q.ext==0 && q.prefix==0x66) q.kind=O::Swap;
        else if(s==0x3a && q.ext==0xf && q.prefix==0x66) {q.kind=O::Align; immediate=true;}
        else break;
      } else if(s>=0x40 && s<=0x4f && q.prefix!=0xf3) {
        q.kind=O::Cmov;
        q.width=(q.rex&8)?8:q.prefix?2:4;
        q.aligned=false;
      } else if(((s==0x10 || s==0x11 || s==0x28 || s==0x29) && q.prefix!=0xf3) ||
                ((s==0x6f || s==0x7f) && q.prefix)) {
        q.kind=O::Vec;
        q.aligned=s!=0x10 && s!=0x11 && q.prefix!=0xf3;
        reverse=s==0x11 || s==0x29 || s==0x7f;
      } else if(s==0xe7 && q.prefix==0x66 && (b[i]>>6)!=3) {
        q.kind=O::Vec;
        reverse=true;
      } else if(s==0x70 && q.prefix==0x66) {
        q.kind=O::Shuffle;
        immediate=true;
      } else if(q.prefix==0x66 && (s==0xfe || s==0xef || s==0xdb || s==0xdf ||
                                  s==0xeb || s==0xd4 || s==0xfa || s==0xfb)) q.kind=O::Bits;
      else break;
    } else if((a==0x89 || a==0x8b) && !q.prefix) {
      q.kind=O::Mov;
      reverse=a==0x89;
    } else if(a<0x38 && ((a&7)==1 || (a&7)==3) && !q.prefix) {
      q.kind=O::Alu;
      reverse=!(a&2);
    } else break;
    if(i==room) break;
    const unsigned m=b[i++],mod=m>>6,rm=m&7;
    q.dst=((m>>3)&7)|((q.rex&4)<<1);
    q.src=rm|((q.rex&1)<<3);
    q.mem=mod!=3;
    if(q.mem) {
      if(reverse) {
        if(q.kind==O::Alu) break;
        q.kind=q.width==16?O::StoreX:O::Store;
        q.src=q.dst;
        store=true;
      }
      q.index=16;
      q.base=rm|((q.rex&1)<<3);
      if(rm==4) {
        if(i==room) break;
        const unsigned sib=b[i++];
        q.scale=sib>>6;
        const unsigned index=((sib>>3)&7)|((q.rex&2)<<2);
        if(index!=4) q.index=index;
        q.base=(sib&7)|((q.rex&1)<<3);
      }
      if((!mod && (q.base&7)==5) || ((changed>>q.base)&1) || ((changed>>q.index)&1)) break;
      const unsigned d=mod==1?1:mod==2?4:0;
      if(room-i<d) break;
      if(d) q.disp=std::int32_t(signed_value(little_endian_word(b+i,d),d));
      i+=d;
    } else if(reverse) std::swap(q.dst,q.src);
    if(immediate) {
      if(i==room) break;
      q.imm=b[i++];
    }
    if(i-q.begin>15 || (p.count && store!=writes)) break;
    if(store && p.count) {
      const auto& prev=p.ops[p.count-1];
      if(prev.base!=q.base || prev.index!=q.index || prev.scale!=q.scale ||
          std::int64_t(prev.disp)+prev.width!=q.disp) break;
    }
    writes=store;
    if(!writes && q.width!=16) {
      changed|=1U<<q.dst;
      if(q.kind==O::Mulx) changed|=1U<<q.aux;
    }
    const auto part=[&](unsigned n)->unsigned{return op+n<i?b[op+n]:256U;};
    q.family=retirement::classify(a,part(1),part(2),part(3),false,q.prefix==0xf3?0xf3:0,true);
    q.end=p.size=i;
    p.ops[p.count++]=q;
  }
}

inline unsigned Cpu::apply_series(LaplaceDispatch::Path path,unsigned budget) {
  using O=SeriesOp;
  auto& t=dispatch_.stats.control.series;
  const auto reject=[&]()->unsigned{++t.guards;return 0;};
  if(!ram_lane_capable() || transaction_ || interrupt_shadow_ || stack_segment_shadow_ ||
      (eflags&(TF|0x10000U|0x20000U)) || (dr7_&0xffU) || (cpl()!=0 && cpl()!=3) ||
      !a20_enabled || !can_cache_translations() || !is_long_mode() || supervisor_internal_ ||
      !(cr0&0x80000000U) || !(cr4&0x20U)) return reject();
  const unsigned room=std::min(SeriesPlan::bytes,4096U-unsigned(eip&4095U));
  if(room<4 || eip>UINT64_MAX-room) return reject();
  if(!series_cache_) series_cache_.reset(new(std::nothrow) SeriesCache);
  if(!series_cache_) return reject();
  auto& p=series_cache_->plans[series_index(eip)%series_cache_->plans.size()];
  unsigned n=0,bytes=0;
  bool writing=false;
  std::array<std::uint8_t,SeriesPlan::capacity*16> data;
  unsigned offset[SeriesPlan::capacity];
  try {
    const auto code=counted_loop_ram_address(CS,eip,room,Access::Execute);
    if(!code || memory.intersects_quantum_bytes(*code,room)) return reject();
    // Even a watched translation must pass byte comparison. On a parallel
    // lane this sees the current overlay and participates in its read set.
    std::array<std::uint8_t,SeriesPlan::bytes> live;
    if(!memory.try_read_present_ram_block(*code,live.data(),room)) return reject();
    ++t.rechecked;
    if(p.inspected==room && p.physical==*code && !std::memcmp(p.wire.data(),live.data(),room)) {
      ++t.reused;
    } else {
      std::memcpy(p.wire.data(),live.data(),room);
      p.physical=*code;
      decode_series(p,room);
      ++t.compiled;
    }
    const unsigned limit=std::min(p.count,budget);
    while(n<limit && !laplace_codec_stop(eip+p.ops[n].begin)) ++n;
    if(n<2) return reject();
    writing=p.ops[0].kind==O::Store || p.ops[0].kind==O::StoreX;
    if(writing && (on_ram_lane() || path==LaplaceDispatch::Lane || tls_ram_lane)) return reject();
    decoded_.reserve(15);
    // Independent contiguous operands share one read, even with intervening
    // register ops. No register, flag or guest byte changes during validation.
    unsigned first=0,used=0;
    std::uint64_t start=0;
    const auto flush=[&] {
      if(!used) return true;
      const auto base=p.ops[first].base&7;
      const auto target=counted_loop_ram_address(base==EBP || base==ESP?SS:DS,
                                      start,used,writing?Access::Write:Access::Read);
      if(!target || memory.intersects_quantum_bytes(*target,used)) return false;
      if(writing) {
        if(memory.may_touch_page_tables(*target,used) || (*code>>12)==(*target>>12)) return false;
        const auto pins=memory.pin_writes();
        memory.write_block(*target,data.data(),used);
        return true;
      }
      return memory.try_read_present_ram_block(*target,data.data()+bytes-used,used);
    };
    for(unsigned i=0;i<n;++i) {
      const auto& q=p.ops[i];
      if(q.width==16 && (!(cr4&0x200U) || (cr0&0xcU))) return reject();
      if(!q.mem) continue;
      const auto address=regs[q.base]+std::uint64_t(q.disp)+(q.index==16?0:(regs[q.index]<<q.scale));
      if((q.aligned && (address&15)) || address>UINT64_MAX-q.width) return reject();
      if(used && (start+used!=address || ((address^start)&~std::uint64_t(4095)))) {
        if(writing || !flush()) return reject();
        used=0;
      }
      if(!used) { first=i; start=address; }
      offset[i]=bytes;
      if(q.kind==O::StoreX) std::memcpy(data.data()+bytes,xmm[q.src].data(),16);
      if(q.kind==O::Store) for(unsigned j=0;j<q.width;++j)
        data[bytes+j]=std::uint8_t(regs[q.src]>>(8*j));
      used+=q.width;
      bytes+=q.width;
    }
    if((on_ram_lane() && tls_lane_violation) || !flush() || (on_ram_lane() && tls_lane_violation))
      return reject();
  } catch(const LaneEscalation&) {throw;}
    catch(const std::exception&) {return reject();}

  // The only supported store program is one already committed, contiguous
  // one-page write. Arithmetic programs have no remaining faultable operands.
  if(writing) t.writes+=bytes; else t.reads+=bytes;
  materialize_ether_flags();
  for(unsigned i=0;i<n;++i) {
    const auto& q=p.ops[i];
    const unsigned w=q.width,d=q.dst,s=q.src;
    if(q.kind==O::Store) ++t.other;
    else if(q.kind==O::StoreX) {
      if(q.opcode==0xfe7) last_movntdq_end_ip_=eip+q.end;
      ++t.vectors;
    }
    else if(w!=16) {
      const auto v=q.mem?little_endian_word(data.data()+offset[i],w):get_reg(s,w);
      if(q.kind==O::Mulx) {
        const auto prod=resolve_wide_product(v,get_reg(EDX,w));
        put_reg(q.aux,w,prod.low);
        put_reg(d,w,w==8?prod.high:prod.low>>32);
        ++t.products;
      } else if(q.kind==O::Adcx || q.kind==O::Adox) {
        const auto bit=q.kind==O::Adcx?CF:OF;
        const auto sum=mundo_x::laplace::resolve_word_carry<false>(get_reg(d,w),v,flag(bit),w*8);
        put_reg(d,w,sum.value);
        set_flag(bit,sum.carry);
        ++laplace_carry_words_;
        ++t.adx;
      } else {
        if(q.kind==O::Mov) put_reg(d,w,v);
        else if(q.kind==O::Alu) put_reg(d,w,alu(q.opcode>>3,get_reg(d,w),v,w));
        else if(condition(q.opcode&15)) put_reg(d,w,v);
        else if(w==4 && (efer&0x400U)) put_reg(d,w,get_reg(d,w));
        ++t.other;
      }
    } else {
      std::array<std::uint8_t,16> src;
      if(q.mem) std::memcpy(src.data(),data.data()+offset[i],16); else src=xmm[s];
      auto& dst=xmm[d];
      if(q.kind==O::Sha) {
        sha_words(q.ext,0,false,dst,src);
        ++t.sha;
      } else {
        ++t.vectors;
        if(q.kind==O::Vec) {
          dst=src;
          if(q.opcode==0x0f28 && q.end-q.begin==3 && p.wire[q.begin+2]==0xc4)
            last_xmm_copy_end_ip_=eip+q.end;
        } else if(q.kind==O::Bits) dst=packed_integer_result<16>(q.opcode&255,dst,src);
        else if(q.kind==O::Swap) dst=ssse3_integer(0,16,dst,src);
        else if(q.kind==O::Shuffle) {
          for(unsigned k=0;k<4;++k) packed_set(dst,4*k,4,packed_lane(src,4*((q.imm>>(2*k))&3),4));
        } else {
          const auto old=dst;
          for(unsigned j=0;j<16;++j) {
            const unsigned k=j+q.imm;
            dst[j]=k<16?src[k]:k<32?old[k-16]:0;
          }
        }
      }
    }
    batch_families_.note(q.family,1);
    if(q.opcode==0x0f38 || q.opcode==0x0f3a) ++retired_escapes_.bins[q.opcode==0x0f3a][q.ext];
  }
  const auto& tail=p.ops[n-1];
  start_ip_=eip+tail.begin;
  start_cs_=segments[CS];
  cursor_=eip+=tail.end;
  opcode_=tail.opcode;
  ip_written_=address_override_=lock_prefix_=addr32_=false;
  repeat_=tail.prefix==0xf3?0xf3:0;
  operand_override_=tail.prefix==0x66;
  op32_=!operand_override_;
  rex_=tail.rex;
  override_=-1;
  decoded_.assign(p.wire.begin()+tail.begin,p.wire.begin()+tail.end);
  eflags|=2;
  pending_fallback_.reason=retirement::ScalarFallback::NoOrdinaryAttempt;
  retire_guest_work(n);
  t.paths[path]+=n;
  t.rings[cpl()==3]+=n;
  return n;
}
