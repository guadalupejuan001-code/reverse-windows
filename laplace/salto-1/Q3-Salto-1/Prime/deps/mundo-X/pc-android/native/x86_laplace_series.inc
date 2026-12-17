// Symbolic composition of register copies and XOR, over GF(2). Every
// bit position obeys the same equations. Never assume a value from a trace.
inline void Cpu::compose_series(SeriesPlan& p) noexcept {
  using O=SeriesOp;
  p.folded=false;
  if(p.count<2 || p.ops[0].width!=16) return;
  auto& e=p.expressions;
  for(unsigned r=0;r<16;++r) e[r]=std::uint16_t(1U<<r);
  p.extensions=0;
  const unsigned body=p.count-unsigned(p.terminal_store);
  for(unsigned i=0;i<body;++i) {
    const auto& q=p.ops[i];
    if(q.mem || q.family!=retirement::Family::Simd) return;
    if(q.kind==O::Vec) {
      if(q.opcode==0x0f28 && q.end-q.begin==3 && p.wire[q.begin+2]==0xc4) return;
      e[q.dst]=e[q.src];
    } else if((q.kind==O::LogicX && q.opcode==0x0f57) ||
              (q.kind==O::Bits && q.opcode==0x0fef)) {
      e[q.dst]^=e[q.src];
    } else return;
    p.extensions+=q.extended();
  }
  p.outputs=p.xor_count=0;
  for(unsigned r=0;r<16;++r) if(e[r]!=(1U<<r)) {
    p.outputs|=1U<<r;
    if(e[r]) p.xor_count+=unsigned(__builtin_popcount(e[r]))-1;
  }
  // Bound the cost even for a dense expression. Identities need no write.
  const auto cost=unsigned(__builtin_popcount(p.outputs))+p.xor_count;
  p.folded=p.terminal_store ? cost<=p.count : cost<p.count;
}

// One bounded straight-line program for ordinary x64 retirements. No
// embedded guest addresses, expected answers, bypasses or symbols.
inline void Cpu::decode_series(SeriesPlan& p, unsigned room) noexcept {
  using O = SeriesOp;
  const auto* b=p.wire.data();
  p.count=p.size=0;
  p.terminal_store=false;
  p.inspected=room;
  unsigned changed=0;
  bool writes=false;
  // Stop before a branch, unknown prefix, unsupported form or a dynamic
  // address dependent on an earlier write. No attempt to parse the suffix.
  while (p.count<p.capacity && room-p.size>=2) {
    O q{};
    unsigned i=q.begin=p.size;
    unsigned a=b[i++];
    if (a==0x66 || a==0xf3 || a==0xf2) { q.prefix=a; a=b[i++]; }
    if ((a&0xf0)==0x40) {
      if (i>=room) break;
      q.rex=a;
      a=b[i++];
    }
    const auto op=i-1;
    q.opcode=a;
    q.width=(q.rex&8)?8:4;
    bool reverse=false, immediate=false, store=false;
    // A forward conditional transfer ends a program. A backedge always
    // returns to the loop composer. Admission also checks the target page.
    const bool near_cc=a==0x0f && i<room && (b[i]&0xf0)==0x80;
    if(!q.prefix && !q.rex && ((a&0xf0)==0x70 || near_cc)) {
      const unsigned len=near_cc?4:1;
      if(!p.count || writes || room-i<len+unsigned(near_cc)) break;
      if(near_cc) q.opcode=0xf00|b[i++];
      q.disp=std::int32_t(signed_value(little_endian_word(b+i,len),len));
      if(q.disp<0) break;
      q.kind=O::Branch;
      q.family=retirement::Family::Control;
      q.end=p.size=i+len;
      p.ops[p.count++]=q;
      break;
    }
    if(!q.prefix && a>=0xb8 && a<=0xbf && q.width==4) {
      if(writes || room-i<4) break;
      q.kind=O::Literal;
      q.dst=(a&7)|((q.rex&1)<<3);
      q.disp=std::int32_t(little_endian_word(b+i,4));
      q.family=retirement::classify(a);
      q.end=p.size=i+4;
      changed|=1U<<q.dst;
      p.ops[p.count++]=q;
      continue;
    }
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
      const bool scalar=q.prefix==0xf2 || q.prefix==0xf3;
      if(!q.prefix && (s==0xb6 || s==0xb7 || s==0xbe || s==0xbf)) {
        q.kind=O::Extend;
        q.width=(q.rex&8)?8:4;
        q.aux=(s&1)?2:1;
        q.aligned=false;
      } else if(s==0x51 || s==0x58 || s==0x59 || (s>=0x5c && s<=0x5f)) {
        q.kind=O::FloatX;
        q.aligned=!scalar;
      } else if(s==0x10 && scalar) {
        q.kind=O::ScalarMove;
        q.aligned=false;
      } else if((s==0x12 || s==0x16) && !scalar) {
        if(q.prefix==0x66 && (b[i]>>6)==3) break;
        q.kind=O::HalfMove;
        q.aligned=false;
      } else if(q.prefix==0xf2) break;
      else if(s>=0x54 && s<=0x57 && !scalar) q.kind=O::LogicX;
      else if((s==0x2e || s==0x2f) && !scalar) {
        q.kind=O::CompareX;
        q.aligned=false;
      } else if(s==0x6e && q.prefix==0x66) {
        q.kind=O::FromWord;
        q.aligned=false;
      } else if(s==0x38 || s==0x3a) {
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
    } else if(!q.prefix && a==0x63) {
      q.kind=O::Extend; q.aux=4;
    } else if(!q.prefix && a==0x8d) {
      q.kind=O::Address;
    } else if(!q.prefix && (a==0x81 || a==0x83)) {
      q.kind=O::AluI;
    } else if(!q.prefix && (a==0xc1 || a==0xd1 || a==0xd3)) {
      q.kind=O::Shift;
    } else if(!q.prefix && a==0x85) {
      q.kind=O::Test;
    } else if(!q.prefix && (a==0x39 || a==0x3b)) {
      q.kind=O::Compare;
    } else if(a<0x38 && ((a&7)==1 || (a&7)==3) && !q.prefix) {
      q.kind=O::Alu;
      reverse=!(a&2);
    } else break;
    if(i==room) break;
    const unsigned m=b[i++],mod=m>>6,rm=m&7;
    q.dst=((m>>3)&7)|((q.rex&4)<<1);
    q.src=rm|((q.rex&1)<<3);
    q.mem=mod!=3;
    if(q.kind==O::AluI || q.kind==O::Shift) {
      if(q.mem) break;
      q.aux=(m>>3)&7;
      q.dst=q.src;
      if(q.kind==O::Shift) {
        if(q.aux<4) break;
        immediate=a==0xc1;
      } else {
        const unsigned len=a==0x83?1:4;
        if(room-i<len) break;
        q.disp=std::int32_t(signed_value(little_endian_word(b+i,len),len));
        i+=len;
      }
    }
    if(q.kind==O::Address && !q.mem) break;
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
      if((!mod && (q.base&7)==5) || (q.kind!=O::Address && ((changed>>q.base | changed>>q.index)&1))) break;
      const unsigned d=mod==1?1:mod==2?4:0;
      if(room-i<d) break;
      if(d) q.disp=std::int32_t(signed_value(little_endian_word(b+i,d),d));
      i+=d;
      if(q.kind==O::Address) q.mem=false;

    } else if(reverse) std::swap(q.dst,q.src);
    if(immediate) {
      if(i==room) break;
      q.imm=b[i++];
    }
    if(i-q.begin>15) break;
    // The single terminal store is retained only if composition proves
    // the whole prefix is a register-only linear expression.
    if(p.count && store!=writes) {
      if(!store || q.kind!=O::StoreX || (q.opcode!=0x0f11 && q.opcode!=0x0f29)) break;
      p.terminal_store=true;
    }
    if(store && p.count && !p.terminal_store) {
      const auto& prev=p.ops[p.count-1];
      if(prev.base!=q.base || prev.index!=q.index || prev.scale!=q.scale ||
          std::int64_t(prev.disp)+prev.width!=q.disp) break;
    }
    writes=store;
    if(!writes && q.width!=16 && q.kind!=O::Compare && q.kind!=O::Test && !(q.kind==O::AluI && q.aux==7)) {
      changed|=1U<<q.dst;
      if(q.kind==O::Mulx) changed|=1U<<q.aux;
    }
    const auto part=[&](unsigned n)->unsigned{return op+n<i?b[op+n]:256U;};
    q.family=retirement::classify(a,part(1),part(2),part(3),false,(q.prefix==0xf3 || q.prefix==0xf2)?q.prefix:0,true);
    q.end=p.size=i;
    p.ops[p.count++]=q;
    if(p.terminal_store) break;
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
  bool writing=false,fold=false;
  decltype(xmm) values;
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
      compose_series(p);
      if(p.terminal_store && !p.folded) {
        p.terminal_store=false;
        p.size=p.ops[--p.count].begin;
        compose_series(p);
      }
      ++t.compiled;
    }
    const unsigned limit=std::min(p.count,budget);
    while(n<limit && !laplace_codec_stop(eip+p.ops[n].begin)) ++n;
    if(n && p.ops[n-1].kind==O::Branch &&
       (eip&4095ULL)+p.ops[n-1].end+unsigned(p.ops[n-1].disp)>=4096) --n;
    if(n<2) return reject();
    fold=p.folded && n==p.count;
    if(fold && (!(cr4&0x200U) || (cr0&0xcU))) return reject();
    const bool terminal=fold && p.terminal_store;
    writing=terminal || p.ops[0].kind==O::Store || p.ops[0].kind==O::StoreX;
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
    // Evaluate into scratch. A failed write guard leaves all XMM registers intact.
    if(fold) {
      for(unsigned set=p.outputs;set;set&=set-1) {
        const unsigned r=unsigned(__builtin_ctz(set));
        unsigned mask=p.expressions[r];
        auto& v=values[r];
        if(!mask) { v.fill(0); continue; }
        v=xmm[unsigned(__builtin_ctz(mask))];
        while((mask&=mask-1)!=0) {
          const auto& in=xmm[unsigned(__builtin_ctz(mask))];
          for(unsigned j=0;j<16;++j) v[j]^=in[j];
        }
      }
    }
    for(unsigned i=fold?(terminal?n-1:n):0;i<n;++i) {
      const auto& q=p.ops[i];
      if(q.width==16 && (!(cr4&0x200U) || (cr0&0xcU))) return reject();
      // A possibly unmasked #XM/#UD must retire at its own boundary.
      if(q.floating() && (mxcsr&0x1f80U)!=0x1f80U) {
        ++t.fp_declines;
        return reject();
      }
      if(!q.mem) continue;
      const auto input=q.input_bytes();
      const auto address=regs[q.base]+std::uint64_t(q.disp)+(q.index==16?0:(regs[q.index]<<q.scale));
      if((q.aligned && (address&15)) || address>UINT64_MAX-input) return reject();
      if(used && (start+used!=address || ((address^start)&~std::uint64_t(4095)))) {
        if(writing || !flush()) return reject();
        used=0;
      }
      if(!used) { first=i; start=address; }
      offset[i]=bytes;
      if(q.kind==O::StoreX) {
        const auto& source=terminal && (p.outputs&(1U<<q.src))?values[q.src]:xmm[q.src];
        std::memcpy(data.data()+bytes,source.data(),16);
      }
      if(q.kind==O::Store) for(unsigned j=0;j<q.width;++j)
        data[bytes+j]=std::uint8_t(regs[q.src]>>(8*j));
      used+=input;
      bytes+=input;
    }
    if((on_ram_lane() && tls_lane_violation) || !flush() || (on_ram_lane() && tls_lane_violation))
      return reject();
  } catch(const LaneEscalation&) {throw;}
    catch(const std::exception&) {return reject();}

  // The only supported store program is one already committed, contiguous
  // one-page write. Arithmetic programs have no remaining faultable operands.
  if(writing) t.writes+=bytes; else t.reads+=bytes;
  materialize_ether_flags();
  if(fold) {
    for(unsigned set=p.outputs;set;set&=set-1) {
      const auto r=unsigned(__builtin_ctz(set));
      xmm[r]=values[r];
    }
    ++t.folds;
    t.fold_steps+=n;
    t.fold_outputs+=unsigned(__builtin_popcount(p.outputs));
    t.fold_xors+=p.xor_count;
    t.extended_steps+=p.extensions;
    t.vectors+=n;
    batch_families_.note(retirement::Family::Simd,n);
  } else for(unsigned i=0;i<n;++i) {
    const auto& q=p.ops[i];
    const unsigned w=q.width,d=q.dst,s=q.src;
    if(q.kind==O::Store) ++t.other;
    else if(q.kind==O::StoreX) {
      if(q.opcode==0xfe7) last_movntdq_end_ip_=eip+q.end;
      ++t.vectors;
    }
    else if(w!=16) {
      const auto input=q.input_bytes();
      const auto v=q.mem?little_endian_word(data.data()+offset[i],input):
          input==1 ? (!q.rex && s>=4 ? (regs[s-4]>>8)&255 : regs[s]&255) : get_reg(s,input);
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
        if(q.kind==O::Extend) {
          const bool sign=q.opcode==0x63 || (q.opcode&8);
          put_reg(d,w,sign?std::uint64_t(signed_value(v,input)):v);
        } else if(q.kind==O::Address)
          put_reg(d,w,regs[q.base]+std::uint64_t(q.disp)+(q.index==16?0:(regs[q.index]<<q.scale)));
        else if(q.kind==O::AluI) {
          const auto result=alu(q.aux,get_reg(d,w),std::uint64_t(q.disp),w);
          if(q.aux!=7) put_reg(d,w,result);
        } else if(q.kind==O::Compare) {
          const auto left=get_reg(d,w);
          if(q.opcode==0x39) (void)alu(7,v,left,w);
          else (void)alu(7,left,v,w);
        } else if(q.kind==O::Test) (void)alu(4,v,get_reg(d,w),w);
        else if(q.kind==O::Shift) {
          const auto count=q.opcode==0xc1?q.imm:q.opcode==0xd1?1U:unsigned(regs[ECX]);
          put_reg(d,w,shift_register_result(q.aux,w,count&(w==8?63U:31U),v));
        } else if(q.kind==O::Literal) put_reg(d,w,std::uint32_t(q.disp));
        else if(q.kind==O::Branch) { /* applied once after finalizing the cursor */ }
        else if(q.kind==O::Mov) put_reg(d,w,v);
        else if(q.kind==O::Alu) put_reg(d,w,alu(q.opcode>>3,get_reg(d,w),v,w));
        else if(condition(q.opcode&15)) put_reg(d,w,v);
        else if(w==4 && (efer&0x400U)) put_reg(d,w,get_reg(d,w));
        ++t.other;
      }
    } else {
      std::array<std::uint8_t,16> src{};
      if(q.mem) std::memcpy(src.data(),data.data()+offset[i],q.input_bytes());
      else if(q.kind!=O::FromWord) src=xmm[s];
      auto& dst=xmm[d];
      if(q.extended()) {
        ++t.extended_steps;
        ++t.vectors;
        const unsigned op=q.opcode&255, size=q.input_bytes();
        if(q.kind==O::FloatX) sse_float_value(op,q.prefix==0xf3 || q.prefix==0xf2,
                                             q.prefix==0xf3 || !q.prefix,d,src);
        else if(q.kind==O::CompareX) sse_compare_bits(op,size==8,d,packed_lane(src,0,size));
        else if(q.kind==O::FromWord) xmm_from_word(d,size,q.mem?packed_lane(src,0,size):get_reg(s,size));
        else if(q.kind==O::HalfMove) {
          const unsigned at=op==0x16?8:0;
          packed_set(dst,at,8,packed_lane(src,q.mem?0:8-at,8));
        } else if(q.kind==O::ScalarMove) {
          if(q.mem) dst.fill(0);
          packed_set(dst,0,size,packed_lane(src,0,size));
        } else sse_logic_value(op,d,src);
      } else if(q.kind==O::Sha) {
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
  repeat_=(tail.prefix==0xf3 || tail.prefix==0xf2)?tail.prefix:0;
  operand_override_=tail.prefix==0x66;
  op32_=!operand_override_;
  rex_=tail.rex;
  override_=-1;
  if(tail.kind==O::Branch && condition(tail.opcode&15)) {
    eip=cursor_+unsigned(tail.disp);
    ip_written_=true;
  }
  decoded_.assign(p.wire.begin()+tail.begin,p.wire.begin()+tail.end);
  eflags|=2;
  pending_fallback_.reason=retirement::ScalarFallback::NoOrdinaryAttempt;
  retire_guest_work(n);
  t.paths[path]+=n;
  t.rings[cpl()==3]+=n;
  return n;
}
