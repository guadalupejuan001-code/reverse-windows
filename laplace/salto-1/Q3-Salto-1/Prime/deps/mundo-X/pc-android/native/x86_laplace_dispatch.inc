inline LaplaceDispatch::Result Cpu::try_directed_batch(LaplaceDispatch::Path path, unsigned grant,
    bool counter, bool packed, bool memory_law, bool arm64, bool registers, std::unique_lock<BusMutex>* bus,
    EtherLoopWork::Clock::time_point deadline, bool* yield_turn) {
  using D = LaplaceDispatch;
  if (grant < 2 || oracle_before_step || oracle_after_step || probe_user_retirement_ ||
      (eflags & (TF | 0x30000U)) || (dr7_ & 0xffU) || laplace_codec_stop(eip) ||
      (deadline != EtherLoopWork::Clock::time_point::max() && EtherLoopWork::Clock::now() >= deadline)) return {};
  const auto mask = (counter ? D::bit(D::Counter) : 0) | (packed ? D::bit(D::Packed) : 0) |
      (memory_law ? D::bit(D::Memory) : 0) | (arm64 ? D::bit(D::Native) : 0) |
      (registers ? D::bit(D::Registers) : 0);
  const auto tag = D::key(eip, cr3, segments[CS], opcode_, unsigned(cursor_ - eip), path, grant);
  const auto run = [&](D::Route r) -> unsigned {
    switch (r) {
      case D::Counter: return unsigned(try_counter_loop_batch(grant));
      case D::Packed: return try_packed_registers(grant);
      case D::Memory:
        if (!memory_law_site(eip) && instructions - memory_law_examined_ < memory_law_examine_pace_)
          ++dispatch_.stats.early_laws;
        return try_memory_law_batch(grant, bus, deadline);
      case D::Native: return try_ether_arm64_block(grant, bus, deadline, yield_turn);
      case D::Registers: return try_state_vector_batch(grant, deadline);
      default: return 0;
    }
  };
  return dispatch_.run(tag, path, mask, directing(), run, D::now);
}

// Fuse a run of independent or dependent register operations through Mundo X's
// existing SSE2 semantics. No memory operands, control transfer or flag writes.
// Decode the complete prefix on ONE executable page before modifying state.
// Stop before the first unknown byte, watchpoint, codec boundary or device edge.
inline unsigned Cpu::try_packed_registers(unsigned budget) {
  if (budget < 2 || !laplace_packed_candidate() || fault || halted || transaction_ || interrupt_shadow_ ||
      (eflags & (TF | 0x20000U)) || (cpl() != 0 && cpl() != 3) || step_trace_hook || irq_trace_hook ||
      oracle_before_step || oracle_after_step || probe_user_retirement_ || (dr7_ & 0xffU) ||
      !a20_enabled || !can_cache_translations() || !(cr0 & 0x80000000U) || !(cr4 & 0x200U) ||
      (cr0 & 0xcU) || !is_long_mode()) return 0;
  constexpr unsigned max_ops = 8, page = MemoryFabric::kPageSize;
  const auto limit = std::min(max_ops, budget);
  const auto room = std::min(limit * 5, page - unsigned(eip % page));
  if (room < 6 || eip > UINT64_MAX - room) return 0;
  std::array<std::uint8_t, max_ops * 5> bytes;
  try {
    const auto code = counted_loop_ram_address(CS, eip, room, Access::Execute);
    if (!code || memory.intersects_quantum_bytes(*code, room)) return 0;
    memory.read_block(*code, bytes.data(), room);
  } catch (const std::exception&) { return 0; }
  struct Op { unsigned op, dst, src, offset, prefix; };
  std::array<Op, max_ops> program;
  unsigned n = 0, pos = 0;
  while (n < limit && room - pos >= 3 && !laplace_codec_stop(eip + pos)) {
    auto next = pos;
    const unsigned prefix = (bytes[next] == 0x66 || bytes[next] == 0xf3) ? bytes[next++] : 0;
    const unsigned rex = (bytes[next] & 0xf0) == 0x40 ? bytes[next++] : 0;
    if (room - next < 3 || bytes[next++] != 0x0f) break;
    const unsigned op = bytes[next++], m = bytes[next++];
    if ((m & 0xc0) != 0xc0 || (prefix == 0xf3 && op != 0x6f && op != 0x7f)) break;
    // Packed PS/PD moves and bitwise operations use identical bit
    // semantics. F2/F3 scalar floating-point forms are never accepted.
    const bool packed_fp = op == 0x10 || op == 0x11 || op == 0x28 || op == 0x29 ||
                           (op >= 0x54 && op <= 0x57);
    if (!prefix && !packed_fp) break; // MMX uses a different register bank
    const bool move = op == 0x6f || op == 0x7f;
    const bool logic = op == 0xef || op == 0xdb || op == 0xdf || op == 0xeb;
    const bool compare = (op >= 0x74 && op <= 0x76) || (op >= 0x64 && op <= 0x66);
    const bool arithmetic = (op >= 0xf8 && op <= 0xfe) || op == 0xd4;
    if (!laplace_integer_extra(op) && !packed_fp && !move && !logic && !compare && !arithmetic && op != 0xd7) break;
    const unsigned reg = ((m >> 3) & 7U) | ((rex & 4U) << 1);
    const unsigned rm = (m & 7U) | ((rex & 1U) << 3);
    const bool store = op == 0x7f || op == 0x11 || op == 0x29;
    program[n++] = {op, store ? rm : reg, store ? reg : rm, pos, prefix};
    pos = next;
  }
  if (n < 2) return 0;
  const auto& tail = program[n - 1];
  decoded_.reserve(pos - tail.offset);
  // The whitelist above contains only total operations. Nothing below this
  // point can fault, touch memory, call back to a device or decline.
  for (unsigned i = 0; i < n; ++i) {
    const auto& a = program[i];
    if (a.op == 0xd7) regs[a.dst] = packed_sign_mask(xmm[a.src]);
    else if (a.op < 0x60) {
      ++dispatch_.stats.control.simd_extra;
      if (a.op < 0x54) {
        xmm[a.dst] = xmm[a.src];
        if (a.op == 0x28 && !a.prefix && bytes[a.offset] == 0x0f && bytes[a.offset+2] == 0xc4)
          last_xmm_copy_end_ip_ = eip + a.offset + 3;
      } else {
        constexpr unsigned map[] = {0xdb, 0xdf, 0xeb, 0xef};
        xmm[a.dst] = packed_integer_result<16>(map[a.op - 0x54], xmm[a.dst], xmm[a.src]);
      }
    } else if (a.op == 0x6f || a.op == 0x7f) xmm[a.dst] = xmm[a.src];
    else {
      if (laplace_integer_extra(a.op)) ++dispatch_.stats.control.simd_extra;
      xmm[a.dst] = packed_integer_result<16>(a.op, xmm[a.dst], xmm[a.src]);
    }
  }
  start_ip_ = eip + tail.offset;
  start_cs_ = segments[CS];
  cursor_ = eip += pos;
  ip_written_ = false;
  opcode_ = 0x0f00U | tail.op;
  repeat_ = tail.prefix == 0xf3 ? 0xf3 : 0;
  operand_override_ = tail.prefix == 0x66;
  decoded_.assign(bytes.begin() + tail.offset, bytes.begin() + pos);
  retire_guest_work(n);
  batch_families_.note(RetireFamily::Simd, n);
  return n;
}
