// Exclusive board epoch. Laplace may select a subset of the verified links.
// Unlike the affine path, neither code bytes nor RIP have to agree. Only
// effects proved independent can cross the common publication boundary.
inline Cpu::JointResult Cpu::try_joint_frontier(Cpu* const* lanes, unsigned count, unsigned budget,
                                                 EtherLoopWork::Clock::time_point deadline) {
  using Clock = EtherLoopWork::Clock;
  using Block = ether_arm64::Block;
  using I = ether_arm64::Instruction;
  using O = ether_arm64::Operand;
  constexpr unsigned N = mundo_x::laplace::AffineLanes::width;
  JointResult out{};
  const auto failed = [&](JointStop reason) { out.stop = reason; return out; };
  const auto expired = [&] {return deadline != Clock::time_point::max() && Clock::now() >= deadline;};
  if (!lanes || count < 2 || count > N || budget < 2) return failed(JointStop::Width);
  if (expired()) return failed(JointStop::Deadline);
  unsigned seen=0;
  for (unsigned j=0; j<count; ++j) {
    auto* c=lanes[j];
    if (!c || !c->joint_candidate() || c->apic_id()>=32 ||
        (seen & (1u<<c->apic_id())) || &c->memory != &lanes[0]->memory)
      return failed(JointStop::State);
    seen |= 1u<<c->apic_id();
  }
  const bool fill=lanes[0]->joint_fill_hint();
  struct Job {
    Cpu* cpu;
    struct Piece { std::uint64_t offset; unsigned size; };
    std::array<Piece,2> pieces;
    unsigned used, length;
    bool stream;
    std::uint64_t code, value;
    unsigned bytes, rounds, cap;
    std::array<std::uint8_t,Block::kMaxBytes> data;
    Block block;
  };
  // Do not initialize a full array of decoded blocks for a two-link probe.
  std::array<std::optional<Job>, N> jobs;
  unsigned width=0;
  JointStop last=JointStop::Width;
  for (unsigned j=0; j<count; ++j) {
    auto& c=*lanes[j];
    if (fill!=c.joint_fill_hint()) continue;
    auto& job=jobs[width].emplace();
    job.cpu=&c;
    const auto length=unsigned(c.cursor_-c.eip);
    if (!length || length>job.data.size() || !canonical(c.cursor_)) { last=JointStop::Layout; continue; }
    try {
      last=JointStop::Code;
      auto code=c.counted_loop_ram_address(CS,c.eip,length,Access::Execute);
      if (!code) continue;
      job.code=c.bus_address(*code);
      if (c.memory.intersects_quantum_bytes(job.code,length)) continue;
      c.memory.read_block(job.code,job.data.data(),length);
      if (j==0) out.first_byte=job.data[0];
      if (fill) {
        // Both signatures are shared with try_long_mode_fill_loop.
        // A non-temporal store is published to the same fabric as its
        // scalar counterpart. The following fence is never consumed.
        last=JointStop::Layout;
        job.length=length;
        job.stream=length==kStreamingFillLoopBytes;
        if (!c.can_cache_translations() || !(c.cr0&0x80000000u) || (c.regs[ECX]&15u)) continue;
        auto bytes=job.data;
        unsigned source=0;
        if (job.stream) {
          constexpr unsigned operands[]={3,7,12,17,25,30,38,43};
          source=(bytes[3]>>3)&7u;
          bool uniform=true;
          for (auto k:operands) {
            const auto reg=(bytes[k]>>3)&7u;
            if (c.xmm[reg]!=c.xmm[source]) uniform=false;
            bytes[k]&=0xc7u;
          }
          if (!uniform || !std::equal(streaming_fill_signature_.begin(),
                                      streaming_fill_signature_.end(),bytes.begin())) continue;
        } else if (length!=kAlignedFillLoopBytes ||
                   !std::equal(aligned_fill_signature_.begin(),aligned_fill_signature_.end(),bytes.begin())) continue;
        if (c.wim_stop_ || c.codec_armed_) {
          bool stop=false;
          for (unsigned n=0; n<length; ++n) stop |= c.laplace_codec_stop(c.eip+n);
          if (stop) {last=JointStop::Observer; continue;}
        }
        c.require_sse_state();
        const auto& x=c.xmm[source];
        if (!std::equal(x.begin(),x.begin()+8,x.begin()+8)) continue;
        job.value=little_endian_word(x.data(),8);
        const auto dst=c.regs[ECX];
        const auto left=MemoryFabric::kPageSize-dst%MemoryFabric::kPageSize;
        // Bound a normal grant to its current page. If the next iteration
        // itself straddles the boundary, preflight BOTH physical fragments.
        job.rounds=unsigned(std::min<std::uint64_t>({c.regs[job.stream?EDX:R9],budget/11,
          std::max<std::uint64_t>(1,left/kStreamingFillIterationBytes)}));
        job.bytes=job.rounds*kStreamingFillIterationBytes;
        if (!job.rounds || dst>UINT64_MAX-job.bytes) {last=JointStop::Rounds; continue;}
        last=JointStop::Memory;
        job.used=0;
        unsigned offset=0;
        while (offset<job.bytes && job.used<job.pieces.size()) {
          const auto chunk=unsigned(std::min<std::uint64_t>(job.bytes-offset,offset?job.bytes:left));
          auto physical=c.counted_loop_ram_address(DS,dst+offset,chunk,Access::Write);
          if (!physical) break;
          const auto bus=c.bus_address(*physical);
          if (c.memory.may_touch_page_tables(bus,chunk) || c.memory.intersects_quantum_bytes(bus,chunk)) break;
          job.pieces[job.used++]={bus,chunk};
          offset+=chunk;
        }
        if (offset!=job.bytes) continue;
      } else {
        // Freeze at most one ordinary RAM operand
        // per link, only if its address is independent of preceding writes.
        // No repeated polling is invented, even for an invariant predicate.
        auto& b=job.block;
        b=ether_arm64::decode(job.data.data(),length,c.eip,true);
        last=JointStop::Decode;
        if (b.count<2 || b.count>budget || b.writes || b.reads_segment ||
            (b.instructions[b.count-1].kind!=I::Conditional && b.instructions[b.count-1].kind!=I::Jump) ||
            !canonical(c.eip+b.size) || !canonical(b.target)) continue;
        unsigned changed=0, address_regs=0, loads=0;
        bool safe=true;
        for (unsigned n=0; n<b.count; ++n) {
          auto& op=b.instructions[n];
          if (c.laplace_codec_stop(c.eip+op.begin)) {last=JointStop::Observer; safe=false; break;}
          if (n+1==b.count) break;
          if (op.stack_adjust || op.lhs.high_byte || op.rhs.high_byte ||
              op.lhs.segment_prefix || op.rhs.segment_prefix || op.writes_ram() ||
              (op.width!=1 && op.width!=2 && op.width!=4 && op.width!=8)) {safe=false; break;}
          switch (op.kind) {
            case I::Move: case I::MoveByte: case I::Lea: case I::Compare: case I::Test:
            case I::Add: case I::Subtract: case I::And: case I::Or: case I::Xor:
            case I::Increment: case I::Decrement: break;
            default: safe=false;
          }
          if (!safe || (op.lhs.memory && op.kind!=I::Compare && op.kind!=I::Test) ||
              (!op.lhs.memory && op.lhs.reg>=16) || (!op.rhs.memory && !op.rhs.immediate && op.rhs.reg>=16)) {
            safe=false; break;
          }
          if (op.lhs.memory || op.rhs.memory) {
            auto& src=op.lhs.memory?op.lhs:op.rhs;
            if (src.reg!=O::kRipBase &&
                ((src.reg<16 && (changed & (1u<<src.reg))) ||
                 (src.index<16 && (changed & (1u<<src.index))))) {safe=false; break;}
            if (src.reg<16) address_regs |= 1u<<src.reg;
            if (src.index<16) address_regs |= 1u<<src.index;
            const auto addr=src.reg==O::kRipBase ? src.immediate_value :
              (src.reg<16 ? c.regs[src.reg] : 0) + std::uint64_t(std::int64_t(std::int32_t(src.displacement))) +
              (src.index<16 ? c.regs[src.index]<<src.scale_shift : 0);
            std::uint64_t v=addr;
            if (op.kind!=I::Lea) {
              last=JointStop::Memory;
              if (loads++ || addr%op.width || !c.law_memory_load(addr,8*op.width,v)) {safe=false; break;}
            }
            src=O::literal(v);
          }
          if (op.writes_register()) changed |= 1u<<op.lhs.reg;
        }
        if (!safe) continue;
        const auto& tail=b.instructions[b.count-1];
        c.decoded_.reserve(tail.end-tail.begin);
        // Amortize fetch only for a bounded countdown with an invariant
        // effective address. Walk every condition. A poll gets one pass.
        job.cap=1;
        job.rounds=0;
        const auto& sub=b.instructions[b.count-2];
        if (b.target==c.eip && b.size==length && tail.kind==I::Conditional &&
            (tail.opcode&15)==5 && sub.kind==I::Subtract && sub.rhs.immediate &&
            sub.rhs.immediate_value==1 && !(changed&address_regs))
          job.cap=std::min(8u,budget/b.count);
      }
      ++width;
    } catch (const std::exception&) { /* The canonical instruction owns the fault. */ }
  }
  if (width<2) return failed(last);
  if (fill) {
    // Compare on the physical bus, not by virtual address or by CR3.
    // Recheck the page-table set after *all* operand translations.
    const auto overlap=[](std::uint64_t a,unsigned na,std::uint64_t b,unsigned nb) {
      return a<b+nb && b<a+na;
    };
    for (unsigned i=0;i<width;++i) {
      const auto& a=*jobs[i];
      for (unsigned x=0;x<a.used;++x) {
        const auto p=a.pieces[x];
        if (a.cpu->memory.may_touch_page_tables(p.offset,p.size)) return failed(JointStop::Memory);
        for (unsigned j=0;j<width;++j) {
          const auto& b=*jobs[j];
          if (overlap(p.offset,p.size,b.code,b.length)) return failed(JointStop::Alias);
          for (unsigned y=0;y<(j<i ? b.used : j==i ? x : 0u);++y) {
            const auto q=b.pieces[y];
            if (overlap(p.offset,p.size,q.offset,q.size)) return failed(JointStop::Alias);
          }
        }
      }
    }
    try {
      for (unsigned i=0;i<width;++i) {
        const auto& a=*jobs[i];
        for (unsigned j=0;j<a.used;++j)
          a.cpu->memory.prepare_write(a.pieces[j].offset,a.pieces[j].size);
      }
    } catch (const std::exception&) {return failed(JointStop::Memory);}
  }
  if (expired()) return failed(JointStop::Deadline);
  // From here no probe may decline or hand work back. All translations,
  // reads, storage reservations and observers have been checked. The board
  // retains the exclusive bus until retirement and its next device poll.
  if (!fill) {
    // Issue the columns of independent decoded instructions in lockstep.
    unsigned running=(1u<<width)-1;
    do {
      for (unsigned n=0; n<Block::kMaxInstructions; ++n) {
        bool any=false;
        for (auto m=running; m; m&=m-1) {
          const auto i=unsigned(__builtin_ctz(m));
          auto& a=*jobs[i];
          if (n+1>=a.block.count) continue;
          any=true;
          auto& c=*a.cpu;
          const auto& op=a.block.instructions[n];
          auto& dst=c.regs[op.lhs.reg];
          const auto bits=mask(op.width);
          const auto left=(op.lhs.immediate?op.lhs.immediate_value:dst)&bits;
          const auto right=op.rhs.immediate?op.rhs.immediate_value:c.regs[op.rhs.reg];
          std::uint64_t v=right;
          switch (op.kind) {
            case I::Move: case I::MoveByte: case I::Lea: break;
            case I::Compare: case I::Test: c.alu(op.kind==I::Test?4:7,left,right,op.width); continue;
            case I::Increment: case I::Decrement: {
              const bool carry=c.flag(CF);
              v=c.alu(op.kind==I::Increment?0:5,left,1,op.width);
              c.set_flag(CF,carry);
              break;
            }
            default:
              v=c.alu(op.kind==I::Add?0:op.kind==I::Subtract?5:op.kind==I::And?4:op.kind==I::Or?1:6,
                      left,right,op.width);
          }
          dst=(op.width<4?dst&~bits:0)|(v&bits);
        }
        if (!any) break;
      }
      for (auto m=running; m; m&=m-1) {
        const auto i=unsigned(__builtin_ctz(m));
        auto& a=*jobs[i];
        ++a.rounds;
        if (a.rounds>=a.cap || !a.cpu->condition(5)) running &= ~(1u<<i);
      }
    } while (running && !expired());
  }
  for (unsigned i=0; i<width; ++i) {
    auto& a=*jobs[i];
    auto& c=*a.cpu;
    const auto steps=(fill?11u:a.block.count)*a.rounds;
    if (fill) {
      for (unsigned j=0;j<a.used;++j) {
        const auto p=a.pieces[j];
        mundo_x::ether_next::repeat_ram_value(c.memory,p.offset,a.value,a.value?8u:1u,p.size);
      }
      const auto counter=a.stream?EDX:R9;
      c.regs[ECX]+=a.bytes;
      c.regs[counter]=c.alu(5,c.regs[counter]-a.rounds+1,1,8);
      c.set_flag(CF,false);
      c.ip_written_=c.regs[counter]!=0;
      if (!c.ip_written_) c.eip=c.cursor_;
      c.retire_guest_work(steps);
      c.batch_families_.note(RetireFamily::Simd,8*a.rounds);
      c.batch_families_.note(RetireFamily::Arithmetic,2*a.rounds);
      c.batch_families_.note(RetireFamily::Control,a.rounds);
      if (a.stream) {
        out.stream_steps+=steps;
        if (a.value) c.streaming_pattern_fill_bytes_+=a.bytes;
        else c.streaming_zero_loop_steps_+=steps;
      } else c.aligned_fill_loop_steps_+=steps;
      out.split_lanes+=a.used==2;
      out.single_lanes+=a.rounds==1;
      out.fill_steps+=steps;
      out.fill_bytes+=a.bytes;
      out.projected+=steps;
    } else {
      const auto& tail=a.block.instructions[a.block.count-1];
      const bool taken=tail.kind==I::Jump || c.condition(tail.opcode&15);
      c.retire_ether_decoded_block(a.block,a.data.data(),c.eip,taken,steps,kDecodedRetirement);
      c.note_batch_body(a.block,a.rounds);
      auto& stats=c.state_vector_interpreter_stats_;
      ++stats.blocks;
      stats.steps+=steps;
      stats.decoded_steps+=steps;
      stats.largest_decoded_batch_steps=std::max(stats.largest_decoded_batch_steps,steps);
      out.read_steps+=steps;
    }
    if (c.apic_id()==0) out.bsp=steps;
    out.steps+=steps;
    out.mask|=1u<<c.apic_id();
  }
  out.lanes=width;
  return out;
}
