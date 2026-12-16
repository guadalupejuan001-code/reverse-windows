// Generic x64 little-endian 32-bit inner products and divisor add-backs.
// Only the positive multiple-of-four length in CMP is a parameter. The two
// branch destinations, all operands, shifts, strides and stores are fixed.
// No assumption about an RSA key, caller, verdict or code address.
inline unsigned Cpu::try_laplace_word_loop(unsigned budget) {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
  if (!laplace_word_loop_candidate() || !can_cache_translations() || !(cr0 & 0x80000000U) ||
      fault || halted || transaction_ || interrupt_shadow_ || stack_segment_shadow_ ||
      (dr7_ & 0xffU) || (eflags & (TF | 0x10000U | 0x20000U)) || (cpl() != 0 && cpl() != 3) ||
      step_trace_hook || irq_trace_hook || oracle_before_step || oracle_after_step ||
      !canonical(cursor_)) return 0;
  if (decoded_[1]==0xec) return execute_laplace_conversion(budget);
  constexpr std::uint8_t product_prefix[]{
    0x41,0x8b,0x14,0x01, 0x8b,0x3c,0x06, 0x49,0x0f,0xaf,0xd2, 0x48,0x01,0xfa,
    0x48,0x01,0xca, 0x89,0x14,0x06, 0x48,0x89,0xd1, 0x48,0x83,0xc0,0x04,
    0x48,0xc1,0xe9,0x20, 0x48,0x3d};
  constexpr std::uint8_t correction_prefix[]{
    0x41,0x8b,0x4c,0x05,0x00, 0x8b,0x34,0x03, 0x48,0x01,0xf1, 0x48,0x01,0xca,
    0x41,0x89,0x54,0x05,0x00, 0x48,0x83,0xc0,0x04, 0x48,0xc1,0xea,0x20, 0x48,0x3d};
  static_assert(sizeof(product_prefix) + 6 == 39 && sizeof(correction_prefix) + 6 == 35);
  const bool product = decoded_[1] == 0xd9;
  const unsigned cost = product ? 11 : 9;
  if (budget < cost * 2) return 0;
  const auto index = regs[EAX], carry = regs[product ? ECX : EDX];
  if ((index & 3) || (index >> 31) || (carry >> 32) || (product && regs[R10] >> 32)) return 0;
  const auto len = unsigned(cursor_ - eip);
  constexpr unsigned page = MemoryFabric::kPageSize;
  try {
    const auto code = counted_loop_ram_address(CS, eip, len, Access::Execute);
    if (!code) return 0;
    std::uint8_t body[39];
    memory.read_block(*code, body, len);
    if (std::memcmp(body, product ? product_prefix : correction_prefix, len - 6) ||
        body[len - 2] != 0x75 || body[len - 1] != decoded_[1]) return 0;
    const auto end = little_endian_word(body + len - 6, 4);
    if (end <= index || (end & 3) || (end >> 31)) return 0;
    const auto src = regs[product ? R9 : EBX] + index;
    const auto dst = regs[product ? ESI : R13] + index;
    const unsigned limbs = unsigned(std::min<std::uint64_t>({(end - index) / 4, budget / cost,
                           (page - src % page) / 4, (page - dst % page) / 4}));
    if (limbs < 2) return 0;
    const auto bytes = limbs * 4;
    const auto from = counted_loop_ram_address(DS, src, bytes, Access::Read);
    const auto to = counted_loop_ram_address(DS, dst, bytes, Access::Write);
    if (!from || !to || (*from < *to + bytes && *to < *from + bytes) ||
        (*to < *code + len && *code < *to + bytes) || memory.may_touch_page_tables(*to, bytes))
      return 0;
    std::array<std::uint32_t, page / 4> a, factor;
    memory.read_block(*from, reinterpret_cast<std::uint8_t*>(factor.data()), bytes);
    memory.read_block(*to, reinterpret_cast<std::uint8_t*>(a.data()), bytes);
    const auto old = a[limbs - 1], last = factor[limbs - 1];
    const auto sum = mundo_x::laplace::resolve_muladd32(a.data(), factor.data(), limbs,
          product ? std::uint32_t(regs[R10]) : 1U, std::uint32_t(carry));
    {
      const auto pins = memory.pin_writes();
      memory.prepare_write(*to, bytes);
      memory.write_block(*to, reinterpret_cast<const std::uint8_t*>(a.data()), bytes);
    }
    auto& stats = ci_mulsub32_stats_;
    if constexpr (mundo_x::laplace::native::packed) stats.add_pairs += limbs/2;
    if (product) {
      regs[EDI] = old; regs[EDX] = sum; regs[ECX] = sum >> 32;
      ++stats.products; stats.product_limbs += limbs;
    } else {
      regs[ESI] = last; regs[ECX] = std::uint64_t(old) + last; regs[EDX] = sum >> 32;
      ++stats.corrections; stats.correction_limbs += limbs;
    }
    regs[EAX] = index + bytes;
    (void)alu(7, regs[EAX], end, 8);  // CMP RAX, sign-extended positive imm32
    ip_written_ = regs[EAX] != end;
    if (!ip_written_) eip = cursor_;
    const auto steps = cost * limbs;
    retire_guest_work(steps);
    note_specialized_memory_family(ether_laws::AccumulatorOrList | ether_laws::ReadOperateWrite, steps);
    batch_families_.note(RetireFamily::Registers, (product ? 4 : 3) * limbs);
    batch_families_.note(RetireFamily::Arithmetic, (product ? 5 : 4) * limbs);
    batch_families_.note(RetireFamily::Bits, limbs);
    batch_families_.note(RetireFamily::Control, limbs);
    return steps;
  } catch (const std::exception&) {
    return 0;
  }
#else
  (void)budget;
  return 0;
#endif
}

// A verified taken JNE precedes every call. The original branch metadata
// remains the last decoded instruction, including on the not-taken exit.
inline unsigned Cpu::execute_laplace_conversion(unsigned budget) {
  constexpr unsigned cost=7, page=MemoryFabric::kPageSize;
  if (budget<2*cost) return 0;
  constexpr std::array<std::uint8_t,20> first{
    0x8b,0x08,0x48,0x83,0xc2,4,0x48,0x83,0xe8,4,0x0f,0xc9,0x89,0x4a,0xfc,0x49,0x39,0xd6,0x75,0xec};
  constexpr std::array<std::uint8_t,20> second{
    0x8b,0x11,0x48,0x83,0xc0,4,0x48,0x83,0xe9,4,0x0f,0xca,0x89,0x50,0xfc,0x48,0x39,0xc3,0x75,0xec};
  try {
    const auto code=counted_loop_ram_address(CS,eip,first.size(),Access::Execute);
    if (!code) return 0;
    std::array<std::uint8_t,20> live;
    memory.read_block(*code,live.data(),live.size());
    const bool left=live==first;
    if (!left && live!=second) return 0;
    const auto si=left?EAX:ECX, di=left?EDX:EAX, last=left?ECX:EDX;
    const auto src=regs[si],dst=regs[di],end=regs[left?R14:EBX];
    if (end<=dst || end-dst>256 || (end-dst)%4 || src%page>page-4) return 0;
    const auto count=unsigned(std::min<std::uint64_t>({(end-dst)/4,budget/cost,
        (src%page)/4+1,(page-dst%page)/4}));
    if (count<2 || instructions>UINT64_MAX-count*cost) return 0;
    const unsigned bytes=count*4;
    const auto from=counted_loop_ram_address(DS,src-(bytes-4),bytes,Access::Read);
    const auto to=counted_loop_ram_address(DS,dst,bytes,Access::Write);
    if (!from || !to || (*from<*to+bytes && *to<*from+bytes) ||
        (*to<*code+live.size() && *code<*to+bytes) || memory.may_touch_page_tables(*to,bytes))
      return 0;
    std::array<std::uint8_t,256> input,output;
    memory.read_block(*from,input.data(),bytes);
    mundo_x::laplace::native::reverse({output.data(),input.data(),bytes});
    {
      const auto pins=memory.pin_writes();
      memory.prepare_write(*to,bytes);
      memory.write_block(*to,output.data(),bytes);
    }
    regs[si]=src-bytes; regs[di]=dst+bytes;
    regs[last]=little_endian_word(output.data()+bytes-4,4);
    (void)alu(7,end,regs[di],8);
    ip_written_=regs[di]!=end;
    if (!ip_written_) eip=cursor_;
    const unsigned steps=count*cost;
    retire_guest_work(steps);
    note_specialized_memory_family(ether_laws::AccumulatorOrList,steps);
    batch_families_.note(RetireFamily::Registers,2*count);
    batch_families_.note(RetireFamily::Arithmetic,3*count);
    batch_families_.note(RetireFamily::Bits,count);
    batch_families_.note(RetireFamily::Control,count);
    ++ci_mulsub32_stats_.conversions;
    ci_mulsub32_stats_.converted_words+=count;
    return steps;
  } catch (const std::exception&) { return 0; }
}
