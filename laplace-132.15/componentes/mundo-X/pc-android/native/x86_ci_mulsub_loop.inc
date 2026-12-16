// ci!SymCryptFdefRawDivMod+0x19e .. +0x1d1 (CI.dll 10.0.19041, SHA-256
// 1f30a819...d1cd7af, RVA 0x190f6): the limb loop A -= q*M of the quotient
// correction. Every byte is matched before anything is counted; a loop that
// merely has the same length and backedge (memcmp+0x50..+0x81, for one) is foreign.
//
//   mov eax,[rdx+rbp]   M[i]              mov eax,r9d
//   mov ecx,[rdx]       A[i]              sub rcx,rax
//   imul rax,rbx        q*M[i]            shr r9,32      carry
//   add r9,rax          + carry           mov r8,rcx
//   mov eax,r8d                           mov [rdx],ecx  A[i]
//   sub rcx,rax         - borrow          shr r8,32
//   lea rdx,[rdx+4]     and r8d,1  borrow     sub r15,1     jne
namespace ci_mulsub32 {
inline constexpr std::array<std::uint8_t, 51> signature{
    0x8b,0x04,0x2a, 0x8b,0x0a, 0x48,0x0f,0xaf,0xc3, 0x4c,0x03,0xc8, 0x41,0x8b,0xc0,
    0x48,0x2b,0xc8, 0x41,0x8b,0xc1, 0x48,0x2b,0xc8, 0x49,0xc1,0xe9,0x20, 0x4c,0x8b,0xc1,
    0x89,0x0a, 0x49,0xc1,0xe8,0x20, 0x48,0x8d,0x52,0x04, 0x41,0x83,0xe0,0x01,
    0x49,0x83,0xef,0x01, 0x75,0xcd};
inline constexpr unsigned steps_per_limb = 16, limb_bytes = 4;
}

inline std::optional<bool> Cpu::verify_ci_mulsub32_loop(std::uint64_t start) {
  const auto physical = counted_loop_ram_address(CS, start, ci_mulsub32::signature.size(), Access::Execute);
  if (!physical) return std::nullopt;
  const auto version = memory.code_page_version(*physical);
  if (version && ci_mulsub32_code_.physical == *physical && ci_mulsub32_code_.version == version)
    return ci_mulsub32_code_.matches;
  std::array<std::uint8_t, ci_mulsub32::signature.size()> bytes{};
  memory.read_block(*physical, bytes.data(), bytes.size());
  const bool matches = bytes == ci_mulsub32::signature;
  ci_mulsub32_code_ = {*physical, memory.watch_code_page(*physical), matches};
  return matches;
}

inline unsigned Cpu::execute_ci_mulsub32_loop_batch(unsigned budget) {
  using namespace ci_mulsub32;
  using Reject = CiMulSub32Stats::Reject;
  constexpr unsigned page_bytes = MemoryFabric::kPageSize;
  const bool entry = !ci_mulsub32_loop_shape();
  if (!ci_mulsub32_hook_enabled_ || (entry && !ci_laplace_head())) return 0;
  const bool laplace = laplace_arithmetic();
  const unsigned minimum = laplace ? 1 : 2;
  auto& m = ci_mulsub32_stats_;
  // Identity first. Nothing below this block runs for another loop.
  try {
    const auto code = verify_ci_mulsub32_loop(eip);
    if (!code) { if (entry) ci_verified_head_ = UINT64_MAX; ++m.code_unreadable; return 0; }
    if (!*code) {
      if (ci_verified_head_ == eip) ci_verified_head_ = UINT64_MAX;
      ++m.foreign_loops; return 0;
    }
  } catch (const std::exception&) { ++m.code_unreadable; return 0; }
  ++m.attempts;
  const auto reject = [&](Reject why) { ++m.rejects[unsigned(why)]; return 0U; };
  if (budget < minimum * steps_per_limb) {
    m.largest_rejected_budget = std::max(m.largest_rejected_budget, budget);
    return reject(Reject::Budget);
  }
  if (!can_cache_translations() || !(cr0 & 0x80000000U) || fault || halted || transaction_ ||
      interrupt_shadow_ || stack_segment_shadow_ || (dr7_ & 0xffU) ||
      (eflags & (TF | 0x10000U | 0x20000U)) || (cpl() != 0 && cpl() != 3) ||
      step_trace_hook || irq_trace_hook || oracle_before_step || oracle_after_step ||
      eip > UINT64_MAX - signature.size() || !canonical(eip + signature.size()))
    return reject(Reject::CpuState);
  // After any taken backedge the loop itself guarantees these ranges. A state
  // that reaches the loop head some other way belongs to the interpreter.
  if ((regs[EBX] >> 32) || (regs[R9] >> 32) || regs[R8] > 1) return reject(Reject::OperandRange);
  const auto remaining = regs[R15];
  if (remaining < minimum) return reject(Reject::CounterShort);
  const auto target = regs[EDX], source = target + regs[EBP];
  const auto room = std::min<std::uint64_t>((page_bytes - target % page_bytes) / limb_bytes,
                                            (page_bytes - source % page_bytes) / limb_bytes);
  if (room < minimum) return reject(Reject::PageEdge);
  const auto limbs = unsigned(std::min<std::uint64_t>({remaining, budget / steps_per_limb, room}));
  const unsigned bytes = limbs * limb_bytes;
  RamProbeReject why = RamProbeReject::BackendException;
  const auto memory_reject = [&](Reject kind) {
    ++m.memory_reasons[unsigned(why)];
    return reject(kind);
  };
  try {
    const auto code = counted_loop_ram_address(CS, eip, signature.size(), Access::Execute, &why);
    if (!code) return memory_reject(Reject::Memory);
    const auto from = counted_loop_ram_address(DS, source, bytes, Access::Read, &why);
    if (!from) return memory_reject(Reject::Memory);
    const auto to = counted_loop_ram_address(DS, target, bytes, Access::Write, &why);
    if (!to) return memory_reject(Reject::Memory);
    // The guest reads M[i] before it stores A[i]; any partial overlap, or a
    // store into the loop itself, changes later iterations.
    if ((*from != *to && *from < *to + bytes && *to < *from + bytes) ||
        (*to < *code + signature.size() && *code < *to + bytes))
      return reject(Reject::Alias);
    if (memory.may_touch_page_tables(*to, bytes)) return reject(Reject::PageTables);

    if (entry && decoded_.capacity() < 2) return reject(Reject::CpuState);
#if !defined(__BYTE_ORDER__) || __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
    std::array<std::uint8_t, page_bytes> wire;
#endif
    std::array<std::uint32_t, page_bytes / limb_bytes> a, mod;
    const auto load = [&](std::uint64_t physical, std::uint32_t* words) {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
      memory.read_block(physical, reinterpret_cast<std::uint8_t*>(words), bytes);
#else
      memory.read_block(physical, wire.data(), bytes);
      for (unsigned i = 0; i < limbs; ++i)
        words[i] = std::uint32_t(little_endian_word(wire.data() + i * limb_bytes, limb_bytes));
#endif
    };
    load(*from, mod.data());
    load(*to, a.data());  // also the M == A case: the row then sees M before its own stores

    const auto q = std::uint32_t(regs[EBX]);
    const mundo_x::laplace::MulSubChains incoming{std::uint32_t(regs[R9]), std::uint32_t(regs[R8])};
    mundo_x::laplace::MulSubRowResult row;
    if (laplace_arithmetic()) {
      row = mundo_x::laplace::resolve_mulsub32(a.data(), mod.data(), limbs, q, incoming);
    } else {
      if (!ci_mulsub32_joint_)
        ci_mulsub32_joint_.emplace(mundo_x::make_crypto_register(mundo_x::InfiniteCore::Limits{}));
      const auto joint = mundo_x::crypto_detail::mulsub32_row_joint(
          *ci_mulsub32_joint_, a.data(), mod.data(), limbs, q, incoming, m.joint);
      if (!joint) return reject(Reject::Joint);
      row = *joint;
    }
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    const auto* output = reinterpret_cast<const std::uint8_t*>(a.data());
#else
    for (unsigned i = 0; i < limbs; ++i)
      for (unsigned b = 0; b < limb_bytes; ++b)
        wire[i * limb_bytes + b] = std::uint8_t(a[i] >> (8 * b));
    const auto* output = wire.data();
#endif

    // Last faulting operation; architectural state changes only after it.
    {
      const auto pins = memory.pin_writes();
      memory.prepare_write(*to, bytes);
      memory.write_block(*to, output, bytes);
    }
    regs[EAX] = row.low;                 // mov eax,r9d of the last limb
    regs[ECX] = row.difference;          // 64-bit difference of the last limb
    regs[EDX] = target + bytes;
    regs[R8] = row.chains.borrow;
    regs[R9] = row.chains.carry;
    // SUB R15,1 of the last limb defines CF, PF, AF, ZF, SF and OF.
    regs[R15] = alu(5, remaining - limbs + 1, 1, 8);
    if (laplace) {
      m.first_entries += entry && ci_verified_head_ != eip;
      if constexpr (mundo_x::laplace::native::packed) m.sub_pairs += limbs/2;
      ci_verified_head_ = eip;
      if (entry) {
        // The previous instruction did not have to be the JNE. Publish the
        // actual final branch just as after a normally decoded iteration.
        start_cs_ = segments[CS]; cursor_ = eip + signature.size();
        start_ip_ = cursor_ - 2; opcode_ = 0x75;
        decoded_.resize(2); decoded_[0] = 0x75; decoded_[1] = 0xcd;
        ++m.entry_hits;
      }
      m.short_grants += budget < 2 * steps_per_limb;
      m.single_limbs += limbs == 1;
      m.row_ends += regs[R15] == 0;
    }
    ip_written_ = regs[R15] != 0;
    if (!ip_written_) eip = cursor_;
    const auto steps = limbs * steps_per_limb;
    retire_guest_work(steps);
    note_specialized_memory_family(ether_laws::AccumulatorOrList | ether_laws::ReadOperateWrite, steps);
    if (!laplace_arithmetic()) batch_families_.rsa_without_laplace += steps;
    if (laplace_arithmetic()) {
      ++m.laplace_rows;
      m.laplace_limbs += limbs;
    }
    ++m.hits;
    m.steps += steps;
    m.limbs += limbs;
    m.max_limbs = std::max(m.max_limbs, limbs);
    return steps;
  } catch (const std::exception&) {
    why = RamProbeReject::BackendException;
    return memory_reject(Reject::Memory);
  }
}

// Exact interruptible transitions at guest instructions 4 and 8. Each call
// starts from the live machine, including a return from an interrupt. The
// only remembered value is the candidate code address, never a RAM snapshot,
// an operand, a pending store or a reservation of a future scheduler slice.
inline unsigned Cpu::execute_ci_piece(unsigned budget,unsigned offset) {
  using namespace ci_mulsub32;
  using U=std::uint64_t;
  using W=std::uint32_t;
  const unsigned steps=offset ? (offset==12 ? 12U : 8U) : (budget>=8 ? 8U : 4U);
  if (budget<steps || !kCiMulSub32HookCompiled || !ci_mulsub32_hook_enabled_ ||
      !laplace_arithmetic() || !is_long_mode() || !can_cache_translations() ||
      !(cr0 & 0x80000000U) || fault || halted || transaction_ || interrupt_shadow_ ||
      stack_segment_shadow_ || (dr7_&0xffU) || (eflags&(TF|0x10000U|0x20000U)) ||
      (cpl()!=0 && cpl()!=3) || step_trace_hook || irq_trace_hook || oracle_before_step ||
      oracle_after_step || !regs[R15] || decoded_.capacity()<3 || eip<offset ||
      instructions>UINT64_MAX-steps) return 0;
  const U base=eip-offset;
  if (base>UINT64_MAX-signature.size() || !canonical(base+signature.size()) ||
      (!offset && !ci_mulsub32_loop_shape() && !ci_laplace_head())) return 0;
  const U target=regs[EDX];
  auto& m=ci_mulsub32_stats_;
  try {
    if (!verify_ci_mulsub32_loop(base).value_or(false)) return 0;
    if (!offset) {
      if ((regs[EBX]>>32) || (regs[R9]>>32) || regs[R8]>1) return 0;
      const auto src=counted_loop_ram_address(DS,target+regs[EBP],4,Access::Read);
      const auto dst=counted_loop_ram_address(DS,target,4,Access::Read);
      if (!src || !dst) return 0;
      std::uint8_t x[4],y[4];
      memory.read_block(*src,x,4);
      memory.read_block(*dst,y,4);
      const U factor=little_endian_word(x,4);
      const U a=little_endian_word(y,4);
      const U p=factor*regs[EBX];
      const U last=steps==4 ? 9 : 21;
      // ADD at byte 9, or the second SUB at byte 21, defines all six flags.
      if (steps==4) {
        regs[EAX]=p; regs[ECX]=a; regs[R9]=alu(0,regs[R9],p,8);
      } else {
        regs[R9]+=p; regs[EAX]=W(regs[R9]);
        regs[ECX]=alu(5,a-W(regs[R8]),regs[EAX],8);
      }
      start_ip_=base+last; cursor_=eip=start_ip_+3;
      opcode_=signature[last+1]; ip_written_=false;
      decoded_.resize(3);
      std::copy_n(signature.data()+last,3,decoded_.begin());
      ci_verified_head_=base;
      ++m.prefixes;
    } else {
      // No source read is permitted here. MOVs at the head already ran.
      // The suffix must work even after an interrupt changed the operands.
      const auto code=counted_loop_ram_address(CS,base,signature.size(),Access::Execute);
      const auto dst=counted_loop_ram_address(DS,target,4,Access::Write);
      if (!code || !dst || (*dst<*code+signature.size() && *code<*dst+4) ||
          memory.may_touch_page_tables(*dst,4)) return 0;
      const U diff=offset==12 ? regs[ECX]-W(regs[R8])-W(regs[R9]) : regs[ECX];
      std::uint8_t wire[4];
      for (unsigned j=0;j<4;++j) wire[j]=std::uint8_t(diff>>(j*8));
      {
        const auto pins=memory.pin_writes();
        memory.prepare_write(*dst,4);
        memory.write_block(*dst,wire,4);
      }
      if (offset==12) regs[EAX]=W(regs[R9]);
      regs[ECX]=diff; regs[R9]>>=32; regs[R8]=(diff>>32)&1U;
      regs[EDX]=target+4; regs[R15]=alu(5,regs[R15],1,8);
      cursor_=base+signature.size(); start_ip_=cursor_-2; opcode_=0x75;
      decoded_.resize(2); decoded_[0]=0x75; decoded_[1]=0xcd;
      ip_written_=regs[R15]!=0; eip=ip_written_ ? base : cursor_;
      ++m.suffixes;
    }
  } catch (const std::exception&) { return 0; }
  start_cs_=segments[CS];
  retire_guest_work(steps);
  note_specialized_memory_family(ether_laws::AccumulatorOrList | ether_laws::ReadOperateWrite,steps);
  m.piece_steps+=steps;
  return steps;
}
