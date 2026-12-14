  // Guest spans are acquired on the bus after CALL, never from a RAM lane.
  // Don't touch accessed/dirty bits while observing. Check the full range,
  // including physical aliases, before committing any response.
  struct WimSpan {
    struct Part { std::uint64_t physical; unsigned n; };
    std::array<Part,9> part{};
    unsigned count = 0;
    std::uint64_t address = 0;
    bool overlaps(const WimSpan& b) const noexcept {
      for(unsigned i=0;i<count;++i) for(unsigned j=0;j<b.count;++j) {
        const auto a0=part[i].physical, b0=b.part[j].physical;
        if(a0<b0+b.part[j].n && b0<a0+part[i].n)return true;
      }
      return false;
    }
    bool bind(Cpu& cpu, std::uint64_t at, unsigned bytes, Access access) {
      count=0;address=at;
      if(!bytes || bytes>32768 || at<65536 || at>UINT64_MAX-bytes ||
         !cpu.canonical(at) || !cpu.canonical(at+bytes-1) || cpu.on_ram_lane())return false;
      while(bytes) {
        unsigned n=std::min(bytes,4096U-unsigned(at&4095));
        bool plain=false;
        const auto pa=cpu.translate<true>(at,access,&plain);
        if(pa==UINT64_MAX || !plain || !cpu.bulk_ram_range(pa,n) ||
           cpu.memory.intersects_quantum_bytes(pa,n))return false;
        if(access==Access::Write) {
          for(unsigned j=0;j<count;++j)if((part[j].physical>>12)==(pa>>12))return false;
        }
        part[count++]={pa,n};
        at+=n;bytes-=n;
      }
      return true;
    }
    bool touch(Cpu& cpu,Access access) const {
      auto at=address;
      for(unsigned j=0;j<count;++j) {
        bool plain=false;
        if(cpu.translate(at,access,&plain)!=part[j].physical || !plain)return false;
        at+=part[j].n;
      }
      return true;
    }
    void read(Cpu& cpu,std::uint8_t* dst) const {
      for(unsigned j=0;j<count;++j) {
        cpu.memory.read_block(part[j].physical,dst,part[j].n);
        dst+=part[j].n;
      }
    }
    void write(Cpu& cpu,const std::uint8_t* src) const {
      for(unsigned j=0;j<count;++j) {
        cpu.memory.write_block(part[j].physical,src,part[j].n);
        src+=part[j].n;
      }
    }
  };
  // The LZX routines inside the decoder mutate a workspace. Observe only
  // the outer Windows WIM call for independent chunks up to 32 KiB. Its two
  // call sites have different stack frames. Never dispatch by address.
  using WimWord=std::uint64_t;
  using WimByte=std::uint8_t;
  static constexpr unsigned wim_chunk=32768;
  struct WimGate {
    WimWord root=0, target=0, caller=0, object=0, steps=0;
    // Validate complete blocks and shorter final blocks independently.
    bool partial=false;
    unsigned confirmations=0, since=0, sample_bytes=0;
    bool blocked=false;
  };
  struct WimWatch {
    WimWord root=0, sp=0, ret=0, input=0, output=0, object=0, start=0;
    unsigned slot=0, field=0, bytes=0;
    bool checking=false;
    std::array<WimByte,512> descriptor{};
    std::vector<WimByte> expected;
  };
  WimSource wim_source_;
  WimWord wim_stop_=0;
  WimWatch wim_watch_;
  std::array<WimGate,8> wim_gates_{};
  void clear_wim() noexcept {
    wim_stop_=0;
    wim_watch_={};
    wim_gates_={};
    dispatch_.governor.results.clear();
  }
  static WimWord wim_tag(const WimByte* bytes,unsigned n) noexcept {
    WimWord v=1469598103934665603ULL;
    while(n--)v=(v^*bytes++)*1099511628211ULL;
    return v;
  }
  static bool wim_profile(const WimByte* fn,const WimByte* caller,unsigned field) noexcept {
    // Fingerprints measured in both boot managers. Check the code at the
    // target AND the instructions on both sides of this specific CALL.
    const auto call=wim_tag(caller,64);
    if(call!=(field==0x90 ? 0xef1d4a5c551ad92fULL : 0x724d87748cd2fc50ULL))return false;
    const auto f=wim_tag(fn,64),g=wim_tag(fn,256),h=wim_tag(fn,1024);
    return (f==0xc3f1953e1ad76cceULL && g==0xe6f2d6f1148c4a98ULL && h==0x6e1483b2f02d4102ULL) ||
           (f==0x40a8de9837f3fb75ULL && g==0x4ca86af52a54bd92ULL && h==0xe815ffa8af5de8b5ULL);
  }
  void wim_call(WimWord target,WimWord ret) {
    // Runs at CALL retirement, including on a lane. Only collect registers.
    if(regs[R8]>wim_chunk || regs[R8]<=16 || target>=0x100000000ULL || target<=ret ||
       (target-ret!=0x8cc && target-ret!=0xf2) || !is_long_mode() || !directing())return;
    auto& w=wim_watch_;
    if(wim_stop_) {
      if(instructions-w.start<8000000)return;
      // A lost return cannot count as a fresh positive check. Revoke
      // the context before accepting more work, without touching RAM.
      if(w.checking) {
        wim_gates_[w.slot].blocked=true;
        dispatch_.governor.results.clear();
        ++codec_stats_.wim_invalidated;
      }
    }
    w.bytes=unsigned(regs[R8]);
    w.checking=false;
    w.field=target-ret==0x8cc ? 0x90 : 0xc8;
    w.sp=regs[ESP];w.root=cr3;w.ret=ret;w.input=regs[R9];
    w.output=regs[EDX];w.object=regs[ECX];w.start=instructions;
    wim_stop_=target;
    ++codec_stats_.wim_entries;
    if(on_ram_lane())++codec_stats_.wim_lane;
  }
  bool wim_ready() const {
    return wim_source_ && codec_enabled_ && directing() && cpl()==0 && is_long_mode() &&
           (cr0&0x80000000U) && (cr4&0x20U) && a20_enabled && !(eflags&(TF|DF|0x30000U)) &&
           !(dr7_&255U) && !supervisor_internal_ && !transaction_ && !step_trace_hook &&
           (!mmio_claim_hook || mmio_range_claim_hook) && cr3==wim_watch_.root;
  }
  bool wim_same() {
    auto& w=wim_watch_;
    if(!wim_ready() || regs[ESP]!=w.sp+8 || regs[EAX]!=0 || instructions-w.start>8000000)return false;
    WimSpan dst,ctx,size;
    if(!dst.bind(*this,w.output,w.bytes,Access::Read) ||
       !ctx.bind(*this,w.object,512,Access::Read) ||
       !size.bind(*this,w.sp+w.field,4,Access::Read))return false;
    std::array<WimByte,512> descriptor;
    ctx.read(*this,descriptor.data());
    std::array<WimByte,4> length;
    size.read(*this,length.data());
    if(descriptor!=w.descriptor || little_endian_word(length.data(),4)!=w.bytes)return false;
    std::array<WimByte,wim_chunk> actual;
    dst.read(*this,actual.data());
    return w.expected.size()==w.bytes && std::equal(w.expected.begin(),w.expected.end(),actual.begin());
  }
  bool wim_step() {
    // The lane restarts the same boundary on the board with the bus held.
    if(on_ram_lane())lane_board();
    auto& w=wim_watch_;
    auto& s=codec_stats_;
    wim_stop_=0;
    if(w.checking) {
      auto& gate=wim_gates_[w.slot];
      w.checking=false;
      bool same=false;
      try { same=wim_same(); } catch(const Trap&) {}
      if(!same) {
        gate.blocked=true;
        dispatch_.governor.results.clear();
        ++s.wim_invalidated;++s.mismatches;
      } else {
        gate.steps+=instructions-w.start;
        gate.sample_bytes+=w.bytes;
        if(gate.confirmations<4) {
          if(++gate.confirmations==4)++s.wim_confirmed;
        } else {
          ++s.wim_verified;
          gate.since=0;
        }
        // A bounded per-byte estimate for diagnostics only.
        if(gate.sample_bytes>=(1U<<24)) {
          gate.steps/=2;
          gate.sample_bytes/=2;
        }
      }
      return false;
    }
    auto decline=[&](){++s.wim_declined;return false;};
    if(!wim_ready() || regs[ESP]!=w.sp || regs[EDX]!=w.output || regs[ECX]!=w.object ||
       regs[R9]!=w.input || regs[R8]!=w.bytes || (w.sp&15)!=8 || w.ret<65568)return decline();
    WimSpan code,call,frame,ctx,src,dst,size;
    const bool partial=w.bytes!=wim_chunk;
    auto& memo=dispatch_.governor.results;
    // Same bounded Laplace cache as user-mode codecs, separate WIM namespace.
    const LaplaceResults::Key key{cr3,eip,0x102U,w.bytes};
    LaplaceResults::Probe reuse{};
    LaplaceResults::Bytes input;
    try {
      if(!code.bind(*this,eip,1024,Access::Execute) || !call.bind(*this,w.ret-32,64,Access::Execute) ||
         !frame.bind(*this,w.sp,w.field+8,Access::Read))return decline();
      std::array<WimByte,1024> fn;
      std::array<WimByte,64> caller;
      code.read(*this,fn.data());call.read(*this,caller.data());
      if(!wim_profile(fn.data(),caller.data(),w.field)) { ++s.wim_code_misses;return decline(); }
      std::array<WimByte,0xd0> stack;
      frame.read(*this,stack.data());
      const unsigned n=unsigned(little_endian_word(stack.data()+0x28,4));
      if(n<16 || n>=w.bytes || little_endian_word(stack.data(),8)!=w.ret ||
         little_endian_word(stack.data()+0x30,8)!=w.sp+w.field ||
         little_endian_word(stack.data()+w.field,4)!=w.bytes)return decline();
      if(!ctx.bind(*this,w.object,512,Access::Read) || !src.bind(*this,w.input,n,Access::Read) ||
         !dst.bind(*this,w.output,w.bytes,Access::Write) ||
         !size.bind(*this,w.sp+w.field,4,Access::Write) ||
         dst.overlaps(src) || dst.overlaps(ctx) || dst.overlaps(frame) ||
         dst.overlaps(code) || dst.overlaps(call) || size.overlaps(ctx) ||
         size.overlaps(src) || size.overlaps(code) || size.overlaps(call))return decline();
      unsigned slot=0;
      while(slot<wim_gates_.size()) {
        auto& g=wim_gates_[slot];
        if(!g.target || (g.root==cr3 && g.target==eip && g.caller==w.ret && g.object==w.object && g.partial==partial))break;
        ++slot;
      }
      if(slot==wim_gates_.size() || wim_gates_[slot].blocked)return decline();
      input.resize(n);
      src.read(*this,input.data());
      // Check the original medium even for an exact memo hit.
      if(!wim_source_(input.data(),n,w.bytes)) { ++s.wim_misses;return decline(); }
      auto& gate=wim_gates_[slot];
      const bool observe=gate.confirmations<4 || gate.since>=63;
      // An observation ALWAYS compares a new decode with the guest result.
      if(!observe)reuse=memo.lookup(key,input);
      if(!reuse.bytes) {
        w.expected.resize(w.bytes);
        ++dispatch_.stats.control.codec_decodes;
        if(!laplace_codecs::lzx_wim_decode(input.data(),n,w.expected.data(),w.bytes))return decline();
      }
      if(!gate.target)gate={cr3,eip,w.ret,w.object,0,partial};
      if(observe) {
        ctx.read(*this,w.descriptor.data());
        w.slot=slot;w.checking=true;wim_stop_=w.ret;
        ++s.wim_observed;
        return false;
      }
      // All checks precede any payload write. Only a confirmed call sets A/D.
      if(!code.touch(*this,Access::Execute) || !call.touch(*this,Access::Execute) ||
         !frame.touch(*this,Access::Read) || !ctx.touch(*this,Access::Read) ||
         !src.touch(*this,Access::Read) || !dst.touch(*this,Access::Write) ||
         !size.touch(*this,Access::Write))return decline();
      w.slot=slot;
    } catch(const Trap&) { return decline(); }
      catch(const std::bad_alloc&) { return decline(); }
    dst.write(*this,reuse.bytes?reuse.bytes->data():w.expected.data());
    const WimByte length[4]={WimByte(w.bytes),WimByte(w.bytes>>8),0,0};
    size.write(*this,length);
    regs[EAX]=0;regs[ESP]+=8;eip=w.ret;ip_written_=true;
    ++instructions;
    auto& gate=wim_gates_[w.slot];
    ++gate.since;
    auto& control=dispatch_.stats.control;
    if(reuse.bytes) {
      ++control.reuse_hits;control.reuse_bytes+=w.bytes;
      ++s.wim_reused;s.wim_reused_bytes+=w.bytes;
    } else if(reuse.admit && memo.remember(key,std::move(input),std::move(w.expected))) {
      ++control.reuse_stores;++s.wim_stores;
    }
    const auto estimate=(gate.steps*w.bytes)/gate.sample_bytes;
    if(partial) { ++s.wim_partial_blocks;s.wim_partial_bytes+=w.bytes; }
    ++s.wim_blocks;s.wim_bytes+=w.bytes;s.wim_saved_steps+=estimate;
    ++s.takeovers;s.takeover_bytes+=w.bytes;s.saved_steps+=estimate;
    return true;
  }
