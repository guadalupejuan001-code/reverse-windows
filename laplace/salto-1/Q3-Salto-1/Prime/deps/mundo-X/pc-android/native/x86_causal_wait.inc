// Causal wait: what a processor that just executed PAUSE is waiting for.
//
// Nothing is observed over time here. Ether already has the meaning of the
// instructions that follow the PAUSE; this reads that description once and
// answers a question about it: is this a cycle that comes back to the same
// PAUSE, stores nothing, and reads only cells fixed by unchanged state or by earlier reads?
// If so the processor cannot leave the cycle until one of those cells changes
// or an interrupt arrives, and the cells are its causal dependencies. The
// machine may then stop giving it turns until one of them changes: a
// processor that is not scheduled between two instructions is an ordinary,
// legal order of events, and no register, flag or counter is touched.

inline std::optional<Cpu::CausalWait> Cpu::describe_wait() {
  using ether_arm64::Block;
  using ether_arm64::Instruction;
  using ether_arm64::Operand;
  const auto reject = [&](WaitReject why) -> std::optional<CausalWait> {
    ++wait_stats_.rejected[static_cast<std::size_t>(why)];
    return std::nullopt;
  };
  if (!last_step_was_pause() || !is_long_mode() || !(cr0 & 0x80000000U) || fault || halted || transaction_ ||
      interrupt_shadow_ || (eflags & (TF | 0x20000U)) || (dr7_ & 0xffU) || step_trace_hook || irq_trace_hook ||
      !canonical(eip) || eip < 2)
    return reject(WaitReject::State);
  const auto pause = eip - 2;
  try {
    // A turn can also be handed over after a translated block, with an older
    // PAUSE still in the decoder's buffer. The bytes before RIP decide.
    const auto before = counted_loop_ram_address(CS, pause, 2, Access::Execute);
    std::array<std::uint8_t, 2> bytes{};
    if (!before) return reject(WaitReject::Code);
    memory.read_block(*before, bytes.data(), 2);
    if (bytes[0] != 0xf3 || bytes[1] != 0x90) return reject(WaitReject::State);
  } catch (const std::exception&) {
    return reject(WaitReject::Code);
  }

  constexpr unsigned kMaxPath = 24, kMaxDepth = 3;
  struct Path {
    std::array<Instruction, kMaxPath> op;
    unsigned count = 0;
  };
  WaitReject problem = WaitReject::Leaves;
  // How many ways lead from `at` back to the PAUSE without leaving the
  // described subset (0, 1, or 2 for "more than one"). `path` is the way.
  const std::function<unsigned(std::uint64_t, unsigned, Path&)> walk =
      [&](std::uint64_t at, unsigned depth, Path& path) -> unsigned {
    for (;;) {
      if (at == pause) return 1;
      std::array<std::uint8_t, Block::kMaxBytes> code{};
      const auto room = static_cast<unsigned>(std::min<std::uint64_t>(code.size(),
          MemoryFabric::kPageSize - at % MemoryFabric::kPageSize));
      const auto physical = counted_loop_ram_address(CS, at, room, Access::Execute);
      if (!physical) { problem = WaitReject::Code; return 0; }
      memory.read_block(*physical, code.data(), room);
      const auto block = ether_arm64::decode(code.data(), room, at, true, true);
      if (!block.count) { problem = WaitReject::Leaves; return 0; }
      for (unsigned i = 0; i < block.count; ++i) {
        const auto& op = block.instructions[i];
        if (at + op.begin == pause) return 1;
        if (path.count == kMaxPath) { problem = WaitReject::TooLong; return 0; }
        path.op[path.count++] = op;
      }
      const auto& last = block.instructions[block.count - 1];
      const auto next = at + block.size;
      if (last.kind == Instruction::Jump) { at = block.target; continue; }
      if (last.kind != Instruction::Conditional) {
        // Cut at sixteen instructions, or at one Ether does not describe.
        if (next == pause) return 1;
        if (block.count == Block::kMaxInstructions) { at = next; continue; }
        problem = WaitReject::Leaves;
        return 0;
      }
      // One side of a branch stays in the cycle; the other leaves it.
      if (block.target == pause || next == pause) return 1;
      if (!depth) { problem = WaitReject::TooLong; return 0; }
      Path taken = path, fallthrough = path;
      const auto by_target = walk(block.target, depth - 1, taken);
      const auto by_next = walk(next, depth - 1, fallthrough);
      if (by_target + by_next != 1) {
        if (by_target + by_next > 1) problem = WaitReject::Ambiguous;
        return by_target + by_next;
      }
      path = by_target ? taken : fallthrough;
      return 1;
    }
  };

  Path path;
  try {
    if (walk(eip, kMaxDepth, path) != 1) return reject(problem);

    unsigned written = 0;
    for (unsigned i = 0; i < path.count; ++i)
      if (path.op[i].writes_register()) written |= 1U << (path.op[i].lhs.reg & 15U);

    CausalWait wait;
    wait.pause_rip = pause;
    wait.cycle_steps = path.count + 1;
    auto values = regs;
    // Unchanged registers are available at entry. A full pointer read can
    // also supply an address later in the same round. Its source and the
    // pointed-to cell are both dependencies of the wait.
    unsigned known = ~written;
    const auto add_read = [&](const Operand& operand, unsigned width, std::uint64_t& value) {
      std::uint64_t offset = operand.immediate_value;
      if (operand.reg != Operand::kRipBase) {
        if ((operand.reg < 16 && !(known >> operand.reg & 1U)) ||
            (operand.index < 16 && !(known >> operand.index & 1U)))
          return WaitReject::MovingAddress;
        offset = (operand.reg < 16 ? values[operand.reg] : 0) +
            static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(operand.displacement)));
        if (operand.index < 16) offset += values[operand.index] << operand.scale_shift;
      }
      const auto segment = operand.segment_prefix == 0x64 ? FS : operand.segment_prefix == 0x65 ? GS : DS;
      const auto physical = counted_loop_ram_address(segment, offset, width, Access::Read);
      if (!physical || memory.intersects_quantum_bytes(*physical, width)) return WaitReject::NotRam;
      for (unsigned i = 0; i < wait.cells; ++i) {
        const auto& cell = wait.cell[i];
        if (cell.address == *physical && cell.width == width) {
          value = cell.value;
          return WaitReject::Count;
        }
      }
      if (wait.cells == wait.cell.size()) return WaitReject::TooManyCells;
      auto& cell = wait.cell[wait.cells++];
      cell.address = *physical;
      cell.width = width;
      std::array<std::uint8_t, 8> bytes{};
      memory.read_block(*physical, bytes.data(), width);
      value = cell.value = little_endian_word(bytes.data(), width);
      return WaitReject::Count;
    };

    for (unsigned i = 0; i < path.count; ++i) {
      const auto& op = path.op[i];
      if (op.kind == Instruction::Unsupported || !op.width || op.width > 8) {
        if (op.kind == Instruction::Conditional || op.kind == Instruction::Jump || op.kind == Instruction::Nop)
          continue;
        return reject(WaitReject::Leaves);
      }
      if (op.lhs.stack || op.rhs.stack) return reject(WaitReject::Stack);
      const bool compares = op.kind == Instruction::Compare || op.kind == Instruction::Test;
      if (op.writes_ram() || (op.lhs.memory && !compares)) return reject(WaitReject::Stores);
      std::uint64_t value = 0;
      if (op.lhs.memory) {
        const auto result = add_read(op.lhs, op.width, value);
        if (result != WaitReject::Count) return reject(result);
      }
      if (op.rhs.memory && op.kind != Instruction::Lea) {
        auto width = op.width;
        if (op.kind == Instruction::MoveZeroExtend || op.kind == Instruction::MoveSignExtend) {
          switch (op.opcode) {
            case 0x0fb6: case 0x0fbe: width = 1; break;
            case 0x0fb7: case 0x0fbf: width = 2; break;
            case 0x63: width = 4; break;
            default: return reject(WaitReject::Leaves);
          }
        }
        const auto result = add_read(op.rhs, width, value);
        if (result != WaitReject::Count) return reject(result);
      }
      if (op.writes_register()) {
        const auto index = op.lhs.reg & 15U;
        known &= ~(1U << index);
        if (op.kind == Instruction::Move && op.width == 8 && op.rhs.memory) {
          values[index] = value;
          known |= 1U << index;
        }
      }
    }
    if (!wait.cells) return reject(WaitReject::NoCell);
    ++wait_stats_.described;
    return wait;
  } catch (const std::exception&) {
    return reject(WaitReject::Code);
  }
}

// Every cell still holds the value it held when the wait was described.
inline bool Cpu::wait_holds(const CausalWait& wait) {
  try {
    for (unsigned i = 0; i < wait.cells; ++i) {
      std::array<std::uint8_t, 8> bytes{};
      const auto& cell = wait.cell[i];
      memory.read_block(cell.address, bytes.data(), cell.width);
      if (little_endian_word(bytes.data(), cell.width) != cell.value) return false;
    }
    return true;
  } catch (const std::exception&) {
    return false;
  }
}
