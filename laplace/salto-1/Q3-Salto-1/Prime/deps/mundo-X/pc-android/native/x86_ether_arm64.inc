inline bool Cpu::ether_arm64_block_candidate() const noexcept {
#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
  if (!ether_arm64_blocks_enabled() || !a20_enabled) return false;
  if (is_long_mode())
    return page_translation_cache_enabled_ && (cr0 & 0x80000001U) == 0x80000001U && (cr4 & 0x20U);
  // Every branch target and fetch must be valid within the current CS.
  // DS and SS can have distinct bases, limits and permissions and are
  // checked separately by each translated memory access.
  const auto& code = cache_[CS];
  return (cr0 & 0x80000001U) == 1 && !(efer & 0x400U) && code.valid &&
         code.code && code.big && !code.expand_down && !code.base && code.limit == UINT32_MAX;
#else
  return false;
#endif
}

inline unsigned Cpu::execute_ether_arm64_block(unsigned budget, std::unique_lock<BusMutex>* bus,
                                           EtherLoopWork::Clock::time_point deadline, bool* yield_turn) {
  if (budget < 2) return decline_scalar(Fallback::InsufficientGrant);
#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
  if (!ether_arm64_dispatch_ready()) return decline_scalar(Fallback::DispatchState);
  if (laplace_mode_ != LaplaceCycleMode::Off) ++laplace_call_;
  last_director_steps_ = 0;
  // Only the bus and RAM lanes return to their caller on an unread form.
  // The serialized director already chains across these instructions.
  if (bus && dispatch_.declined(eip) && directing() && !laplace_codec_stop(eip)) {
    if (ether_arm64_known_decline(true)) {
      ++dispatch_.stats.cached_declines;
      return 0;
    }
    dispatch_.forget_decline(eip);
  }

  // Keep short chains for different RIPs. A guarded backedge can use more
  // of the caller's budget without looking up a second block.
  const auto limit = std::min(budget, ether_chain_steps());
  ether_arm64::ResidentReadPages resident;
  unsigned completed = 0;
  while (completed + 2 <= limit) {
    // A decoder Laplace answers, or the return of one it is checking, is
    // seen by the interpreter at its first instruction.
    if (laplace_codec_stop(eip)) return completed ? completed : decline_scalar(Fallback::DispatchState);
    if (!bus && ether_branch_mode_ == EtherBranchMode::Live &&
        ((opcode_ >= 0x70 && opcode_ <= 0x7f) || (opcode_ >= 0x0f80 && opcode_ <= 0x0f8f))) {
      const auto result = try_ether_superposed_paths(limit - completed, deadline, ether_branch_dispatch_);
      if (result.retired_steps) {
        ++ether_arm64_stats_.joint_live_groups;
        ether_arm64_stats_.joint_live_steps += result.retired_steps;
        completed += result.retired_steps;
        continue;
      }
    }
    const auto retired = retire_ether_arm64_block(limit - completed, budget - completed, bus, resident, false,
                                                  deadline);
    if (!retired) {
      // Laplace director: Éter read this instruction but cannot translate it
      // alone (a lone RET or jump, or the one good instruction before an
      // unsupported one). The interpreter runs it here and translated code
      // continues, instead of a return to the scheduler, its device poll and
      // its operator checks for one instruction. Only on the serialized
      // processor (no bus), and the run ends after anything the scheduler must
      // see at once: a device access, a change of IF, HLT, PAUSE or a fault.
      const auto reason = pending_fallback_.reason;
      // Level 2 (wide) also takes a form Éter cannot read, unless the
      // scheduler must handle it (director_plain_form).
      const auto level = laplace_director_level();
      const bool readable = reason == Fallback::SingleInstruction || reason == Fallback::RejectedSuffix;
      const bool plain = level >= 2 && reason == Fallback::UnreadForm && pending_fallback_.checked &&
          director_plain_form(pending_fallback_.bytes.data(), pending_fallback_.checked, is_long_mode());
      if (bus && (readable || plain) && pending_fallback_.version && directing())
        dispatch_.note_decline(eip);
      if (level && !bus && completed + 3 <= limit && pending_fallback_.rip == eip && (readable || plain) &&
          !oracle_before_step && !probe_user_retirement_) {
        const auto before = instructions;
        const auto touches = device_touches_;
        const bool interrupts = flag(IF);
        const auto result = step();
        resident = {};  // the instruction may have changed a page the next block would reuse
        const auto ran = unsigned(instructions - before);
        completed += ran;
        last_director_steps_ += ran;
        if (result == StepResult::Executed && ran == 1) {
          if (device_touches_ == touches && flag(IF) == interrupts && !halted && !fault &&
              !last_step_was_pause()) {
            ++(plain ? ether_arm64_stats_.director_wide_steps : ether_arm64_stats_.director_steps);
            // Let the scheduler offer the following register run to Laplace.
            if (laplace_packed_candidate() || laplace_short_counter()) break;
            continue;
          }
          ++(device_touches_ != touches ? ether_arm64_stats_.director_device_stops
                                        : ether_arm64_stats_.director_state_stops);
        }
        break;
      }
      // A chain which already retired work returns success to the scheduler.
      // Its terminal probe did not send the next instruction to the interpreter.
      if (completed) pending_fallback_.reason = Fallback::NoOrdinaryAttempt;
      break;
    }
    completed += retired;
    if (laplace_mode_ != LaplaceCycleMode::Off && laplace_observe_retire(retired) &&
        laplace_answer_cycle(budget, completed, bus!=nullptr, yield_turn)) break;
    // Once the grant is spent there is no successor to hand to a specialized loop.
    if (completed + 2 > limit) break;
    // Give a composable backedge back to the caller before chaining
    // past it. Peeking here must not spend a site retry or retire work.
    if (!bus && laplace_circuit_ && budget-completed>=16 && memory_law_candidate(false)) break;
    if (bus || scan_loop_batch_candidate() || forward_copy_loop_batch_candidate() ||
        wide_multiply_loop_batch_candidate() || rotate_xor_loop_batch_candidate() ||
        affine_ram_rotate_loop_candidate() || pe_checksum_loop_batch_candidate()) break;
#if defined(MUNDO_X_ETHER_CHAIN_CI_HANDOFF) && MUNDO_X_ETHER_CHAIN_CI_HANDOFF
    if (ci_mulsub32_loop_candidate()) break;
#else
    if (ci_laplace_head() || ci_power_candidate()) break;
#endif
  }
  return completed;
#else
  (void)bus;
  (void)deadline;
  (void)yield_turn;
  return decline_scalar(Fallback::HostUnavailable);
#endif
}

inline unsigned Cpu::execute_register_projection(unsigned budget, EtherLoopWork::Clock::time_point deadline) {
  if (deadline != EtherLoopWork::Clock::time_point::max() && EtherLoopWork::Clock::now() >= deadline) return 0;
#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
  if (ether_arm64_dispatch_ready()) {
    ether_arm64::ResidentReadPages resident;
    if (const auto retired = retire_ether_arm64_block(std::min(budget, 64U), budget, nullptr, resident, true))
      return retired;
  }
#endif
  return try_state_vector_batch(budget, deadline);
}

inline unsigned Cpu::ether_arm64_loop_length(EtherLoopAccess access) const noexcept {
#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
  if (const auto* entry = cached_ether_arm64_work(access, true, eip)) return entry->block().count;
#else
  (void)access;
#endif
  return 0;
}

inline unsigned Cpu::ether_arm64_resident_block_length(bool& reads_ram) const noexcept {
  reads_ram = false;
#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
  if (const auto* entry = cached_ether_arm64_work(EtherLoopAccess::ResidentRam, false, eip)) {
    if (entry->block().register_only || ether_arm64_resident_reads_) {
      reads_ram = !entry->block().register_only;
      return entry->block().count;
    }
  }
#endif
  return 0;
}

inline void Cpu::EtherLoopWork::run(Clock::time_point deadline) noexcept {
#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
  if (!owner_ || outcome_ == 1) return;
  // A resumed job receives a new read-only grant. Reacquire data pointers
  // after any intervening write, compaction or remap.
  frame_.resident = {};
  frame_.guest_regs = frame_.regs.data();
  const bool timed = deadline != Clock::time_point::max();
  const unsigned deadline_interval = reads_ram() ? 64U : 4096U;
  while (rounds_ < round_limit_) {
    if (timed && Clock::now() >= deadline) return;
    auto rounds = round_limit_ - rounds_;
    if (const auto outcome = entry_->run_state_vector(frame_, rounds, rounds_)) {
      outcome_ = outcome;
      rounds_ += rounds - frame_.loop_remaining;
      return;
    }
    // This deadline check only observes this worker's frame and host clock.
    if (timed) rounds = std::min(rounds, deadline_interval);
    frame_.loop_remaining = rounds;
    outcome_ = entry_->code.run(frame_);
    if (!outcome_) {
      rounds_ = 0;
      return;
    }
    rounds_ += entry_->block().repeats ? rounds - frame_.loop_remaining : 1;
    if (outcome_ == 1) return;
  }
#else
  (void)deadline;
#endif
}

inline Cpu::EtherLoopWork::InstructionView Cpu::EtherLoopWork::instruction_at(unsigned step) const noexcept {
#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
  if (entry_ && rounds_) {
    const auto& op = entry_->block().instructions[step % entry_->block().count];
    return {entry_->rip + op.begin, entry_->bytes.data() + op.begin, op.end - op.begin};
  }
#else
  (void)step;
#endif
  return {};
}

inline bool Cpu::prepare_ether_arm64_loop(unsigned budget, EtherLoopWork& work, EtherLoopAccess access) {
  return prepare_ether_arm64_work<false>(budget, work, access, eip);
}

inline bool Cpu::prepare_parallel_ether_arm64_register_block(unsigned budget, EtherLoopWork& work) {
  return prepare_ether_arm64_work<true>(budget, work, EtherLoopAccess::Registers, eip);
}

inline bool Cpu::prepare_parallel_ether_arm64_resident_block(unsigned budget, EtherLoopWork& work) {
  return prepare_ether_arm64_work<true>(budget, work, EtherLoopAccess::ResidentRam, eip);
}

template <bool ParallelRead>
inline bool Cpu::prepare_ether_arm64_work(unsigned budget, EtherLoopWork& work, EtherLoopAccess access,
                                        std::uint64_t rip) {
#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
  work.owner_ = nullptr;
  work.entry_ = nullptr;
  work.rounds_ = work.outcome_ = 0;
  if (probe_user_retirement_ ||
      (await_user_probe_gate_ && user_probe_enabled_->load(std::memory_order_acquire))) return false;
  const bool resident_only = access == EtherLoopAccess::ResidentRam;
  const auto* entry = cached_ether_arm64_work(access, !ParallelRead, rip);
  if (!entry || budget < entry->block().count || entry->cr3 != cr3 || entry->cpl != cpl()) return false;
  if (resident_only && !entry->block().register_only && !ether_arm64_resident_reads_) return false;
  try {
    bool ordinary_page = false;
    const auto physical = resident_only ? translate_instruction<true, true>(rip, ordinary_page, true)
                                        : translate_instruction<ParallelRead>(rip, ordinary_page, true);
    const auto version = memory.code_page_version(physical);
    const auto epoch = memory.page_table_epoch();
    if (physical != entry->physical || !version || version != entry->code_version || !epoch ||
        (!ordinary_page && !bulk_ram_range(physical, entry->block().size))) return false;
    const auto& last = entry->block().instructions[entry->block().count - 1];
    decoded_.reserve(last.end - last.begin);
    work.frame_.regs = regs;
    work.frame_.cpu = this;
    if (entry->block().reads_segment) {
      work.frame_.fs_base = fs_base;
      work.frame_.gs_base = gs_base;
    }
    work.frame_.read = resident_only ? &Cpu::ether_arm64_read<true, true> : &Cpu::ether_arm64_read<true>;
    work.frame_.reuse_resident_reads = ether_arm64_resident_reads_ && !entry->block().register_only;
    work.frame_.resident_ram_unavailable = false;
    work.frame_.resident = {};
    work.frame_.resident_read_hits = work.frame_.resident_read_misses = work.frame_.ram_read_callbacks = 0;
    work.frame_.state_vector_rounds = 0;
    work.frame_.evolution_rounds = work.frame_.evolution_few_rounds = work.frame_.evolution_not_fixed = 0;
    work.frame_.evolution_law = evolution_law_;
    work.frame_.law_composer = law_composer_;
    work.frame_.bit_enabled=laplace_circuit_;
    work.frame_.quantum_enabled=quantum_x86_enabled_ && laplace_connected() && !wim_stop_ &&
        !codec_armed_ && !oracle_before_step && !oracle_after_step && !probe_user_retirement_ &&
        !step_trace_hook && !irq_trace_hook && !(dr7_&0xffU) && !(eflags&(TF|0x10000U));
    work.frame_.quantum_peak=work.frame_.quantum_graphs=work.frame_.quantum_rounds=0;
    work.frame_.bit_rounds=work.frame_.bit_trials=work.frame_.bit_answers=0;
    work.frame_.composer_first = composer_first_;
    work.frame_.composed_rounds = work.frame_.binary_doubling_rounds = 0;
    work.frame_.recorded_decline=false;
    work.frame_.composer_declined = {};
    work.frame_.short_guest_exits = {};
    work.round_limit_ = entry->block().repeats ? budget / entry->block().count : 1;
    work.code_version_ = version;
    work.page_epoch_ = epoch;
    work.entry_ = entry;
    work.owner_ = this;
    return true;
  } catch (const std::exception&) {
    return false;
  }
#else
  (void)budget;
  (void)work;
  (void)access;
  (void)rip;
  return false;
#endif
}

inline unsigned Cpu::retire_ether_arm64_loop(EtherLoopWork& work) {
#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
  if (work.owner_ != this) return 0;
  work.owner_ = nullptr;
  ether_arm64_stats_.resident_read_hits += work.frame_.resident_read_hits;
  ether_arm64_stats_.resident_read_misses += work.frame_.resident_read_misses;
  ether_arm64_stats_.ram_read_callbacks += work.frame_.ram_read_callbacks;
  if (!work.rounds_ || !work.outcome_) {
    if (work.frame_.ram_read_callbacks) ++ether_arm64_stats_.data_fallbacks;
    return 0;
  }
  const auto* entry = cached_ether_arm64_work(EtherLoopAccess::ReadOnlyRam, false, eip);
  if (!entry || entry != work.entry_ || cr3 != entry->cr3 || cpl() != entry->cpl ||
      memory.page_table_epoch() != work.page_epoch_ ||
      memory.code_page_version(entry->physical) != work.code_version_) {
    ++ether_arm64_stats_.invalidated;
    return 0;
  }
  ++ether_arm64_stats_.hits;
  ++ether_arm64_stats_.code_version_hits;
  return commit_ether_arm64_result(*entry, work.frame_, work.rounds_, work.outcome_, false, true);
#else
  (void)work;
  return 0;
#endif
}

template<class Dispatch>
inline Cpu::EtherSuperposedPaths Cpu::try_ether_superposed_paths(unsigned budget,
    EtherLoopWork::Clock::time_point deadline, Dispatch&& dispatch) {
#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
  using Clock = EtherLoopWork::Clock;
  using Core = mundo_x::InfiniteCore;
  using Joint = Core::JointRegister;
  using Registers = std::array<std::uint64_t, 16>;
  constexpr unsigned paths = 2;
  const auto expired = [&] { return deadline != Clock::time_point::max() && Clock::now() >= deadline; };
  if (budget < 2 || decoded_.empty() || !is_long_mode() || !ether_arm64_dispatch_ready() || expired()) return {};

  // The retired x86 branch supplies the selected RIP. The second candidate
  // uses the same architectural input and never changes that live RIP.
  const auto branch = ether_arm64::decode(decoded_.data(), static_cast<unsigned>(decoded_.size()), start_ip_);
  if (branch.count != 1 || branch.size != decoded_.size() ||
      branch.instructions[0].kind != ether_arm64::Instruction::Conditional) return {};
  const std::array<std::uint64_t, paths> rip{start_ip_ + branch.size, branch.target};
  const unsigned selected = ip_written_ ? 1 : 0;
  if (rip[0] == rip[1] || eip != rip[selected]) return {};

  std::array<EtherLoopWork, paths> work;
  std::array<bool, 16> modified{};
  for (unsigned i = 0; i < paths; ++i) {
    if (!prepare_ether_arm64_work<true>(budget, work[i], EtherLoopAccess::Registers, rip[i])) return {};
    const auto& block = work[i].entry_->block();
    const auto last = block.instructions[block.count - 1].kind;
    if (block.repeats || last == ether_arm64::Instruction::ConditionalMove ||
        last == ether_arm64::Instruction::SignedMultiply || last == ether_arm64::Instruction::SetCondition ||
        last == ether_arm64::Instruction::BitScan) return {};
    for (unsigned j = 0; j < block.count; ++j) {
      const auto& instruction = block.instructions[j];
      if (instruction.writes_register()) {
        if (instruction.lhs.reg >= modified.size()) return {};
        modified[instruction.lhs.reg] = true;
      }
    }
  }

  // A ket has space for a path label and fifteen GPRs. The common register
  // not written by either block remains part of the immutable input.
  const auto common = std::find(modified.begin(), modified.end(), false);
  if (common == modified.end()) return {};
  const auto omitted = static_cast<unsigned>(common - modified.begin());
  static_assert(Joint::Ket::accumulator_bytes + 15 * sizeof(std::uint64_t) == Joint::Ket::payload_bytes);
  const auto pack = [omitted](const Registers& registers, unsigned label) {
    Joint::Ket ket;
    ket.accumulator(label);
    auto* payload = ket.bits.data() + Joint::Ket::accumulator_bytes;
    for (unsigned i = 0; i < registers.size(); ++i) {
      if (i == omitted) continue;
      std::memcpy(payload, &registers[i], sizeof(registers[i]));
      payload += sizeof(registers[i]);
    }
    return ket;
  };
  const auto unpack = [omitted](const Joint::Ket& ket, Registers& registers) {
    const auto* payload = ket.bits.data() + Joint::Ket::accumulator_bytes;
    for (unsigned i = 0; i < registers.size(); ++i) {
      if (i == omitted) continue;
      std::memcpy(&registers[i], payload, sizeof(registers[i]));
      payload += sizeof(registers[i]);
    }
  };

  try {
    auto state = Core::make_joint_register({});
    constexpr double amplitude = 0.7071067811865475244;
    state.set_coherent({{pack(regs, 0), amplitude}, {pack(regs, 1), amplitude}});
    const auto& input = state.branches();
    std::vector<Joint::Branch> output(paths);
    const unsigned lanes = std::forward<Dispatch>(dispatch)([&](unsigned i) {
      auto& candidate = work[i];
      unpack(input[i].ket, candidate.frame_.regs);
      candidate.run(deadline);
      output[i] = {pack(candidate.frame_.regs, i), input[i].amplitude};
    });
    if (lanes != paths || expired()) return {};

    unsigned evaluated = 0;
    for (const auto& candidate : work) {
      if (!candidate.outcome_ || candidate.rounds_ != 1 || candidate.frame_.regs[omitted] != regs[omitted])
        return {};
      evaluated += candidate.entry_->block().count;
    }
    state.set_coherent(std::move(output));
    const auto& chosen = state.branches()[selected];
    const double probability = std::norm(chosen.amplitude);
    state.set_basis(chosen.ket);
    unpack(state.basis(), work[selected].frame_.regs);
    if (expired()) return {};
    const auto retired = retire_ether_arm64_loop(work[selected]);
    return {lanes, evaluated, retired, probability, selected != 0};
  } catch (const std::exception&) {
    return {};
  }
#else
  (void)budget;
  (void)deadline;
  (void)dispatch;
  return {};
#endif
}

template<class Dispatch>
inline Cpu::EtherJointCompile Cpu::prepare_ether_joint_add_blocks(unsigned budget, Dispatch&& dispatch) {
#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
  using ether_arm64::Instruction;
  if (budget < 2 || decoded_.empty() || !is_long_mode() || !ether_arm64_dispatch_ready()) return {};
  const auto branch = ether_arm64::decode(decoded_.data(), static_cast<unsigned>(decoded_.size()), start_ip_);
  if (branch.count != 1 || branch.size != decoded_.size() ||
      branch.instructions[0].kind != Instruction::Conditional) return {};
  const std::array<std::uint64_t, 2> successor{start_ip_ + branch.size, branch.target};
  if (successor[0] == successor[1] || eip != successor[ip_written_ ? 1 : 0]) return {};
  return compile_ether_joint_pair(successor, budget, std::forward<Dispatch>(dispatch));
#else
  (void)budget;
  (void)dispatch;
  return {};
#endif
}

#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
template<class Dispatch>
inline Cpu::EtherJointCompile Cpu::compile_ether_joint_pair(
    const std::array<std::uint64_t, 2>& successor, unsigned budget, Dispatch&& dispatch) {
  using ether_arm64::Block;
  using ether_arm64::Instruction;
  using Core = mundo_x::InfiniteCore;
  using Joint = Core::JointRegister;
  constexpr unsigned paths = 2;
  struct Candidate {
    EtherLoopWork work;
    Block compact;
    std::vector<std::uint32_t> words;
    ether_arm64::NativeCode code;
    std::uint64_t rip = 0;
    std::uint64_t compile_ns = 0;
    ether_arm64::Cache::Entry* destination = nullptr;
  };
  const auto prepare_block = [](const Block& block, unsigned label, Block& compact, Joint::Ket& ket) {
    if (block.repeats || block.flag_op != Instruction::Add ||
        (block.flag_width != 4 && block.flag_width != 8) || block.flag_index >= block.count) return false;
    const auto& last_add = block.instructions[block.flag_index];
    if (!last_add.rhs.immediate) return false;

    // All earlier ADDs must update the same register. Copies may only
    // publish that register into one other GPR, with a final copy after ADD.
    unsigned copy_register = 16, final_copy = Block::kNoFlagSource, words = 0;
    std::uint64_t bias = 0 - std::uint64_t(label);
    static_assert(Block::kMaxInstructions < Joint::Ket::words);
    for (unsigned i = 0; i < block.count; ++i) {
      const auto& op = block.instructions[i];
      if (op.kind == Instruction::Nop) continue;
      if (op.width != last_add.width || op.lhs.memory || op.lhs.high_byte) return false;
      if (op.kind == Instruction::Move && !op.rhs.immediate && !op.rhs.memory &&
          !op.rhs.high_byte && op.rhs.reg == last_add.lhs.reg && op.lhs.reg != last_add.lhs.reg) {
        if (copy_register != 16 && copy_register != op.lhs.reg) return false;
        copy_register = op.lhs.reg;
        final_copy = i;
        continue;
      }
      if (op.kind != Instruction::Add || !op.rhs.immediate || op.lhs.reg != last_add.lhs.reg) return false;
      if (i == block.flag_index) continue;
      auto addend = op.rhs.immediate_value;
      if (op.width == 4) {
        addend = std::uint32_t(addend);
        if (addend & 0x80000000U) addend |= 0xffffffff00000000ULL;
      }
      const auto low = std::uint16_t(addend);
      constexpr auto radix = std::uint64_t{1} << 16;
      if (addend != low) {
        if (addend != std::uint64_t(low) - radix) return false;
        bias -= radix;
      }
      const auto offset = Joint::Ket::accumulator_bytes + 2 * words++;
      ket.bits[offset] = std::uint8_t(low);
      ket.bits[offset + 1] = std::uint8_t(low >> 8);
    }
    if (!words || (final_copy != Block::kNoFlagSource && final_copy <= block.flag_index)) return false;

    // The last word names the block even if alternatives have the same
    // addends. The accumulator bias cancels the tag and restores sign bits.
    ket.bits[Joint::Ket::payload_bytes - 2] = std::uint8_t(label);
    ket.accumulator(bias);

    // Retain the exact operands of the final ADD for x86 flag retirement.
    compact = block;
    for (unsigned i = 0; i < block.count; ++i)
      if (i != block.flag_index && i != final_copy) compact.instructions[i].kind = Instruction::Nop;
    return true;
  };

  try {
    std::array<std::deque<Candidate>, paths> candidates;
    std::vector<Joint::Branch> inputs;
    EtherJointCompile result;
    for (unsigned path = 0; path < paths; ++path) {
      auto rip = successor[path];
      // The existing native dispatcher retires at most 64 steps in a chain.
      unsigned remaining = std::min(budget, 64U);
      while (remaining >= 2) {
        if (path && std::any_of(candidates[0].begin(), candidates[0].end(),
            [rip](const Candidate& first) { return first.rip == rip; })) break;
        EtherLoopWork work;
        if (!prepare_ether_arm64_work<true>(remaining, work, EtherLoopAccess::Registers, rip)) break;
        const auto label = paths * static_cast<unsigned>(candidates[path].size()) + path;
        const auto& block = work.entry_->block();
        Block compact;
        Joint::Branch input;
        if (!prepare_block(block, label, compact, input.ket)) break;
        auto& candidate = candidates[path].emplace_back();
        candidate.rip = rip;
        candidate.work = work;
        candidate.compact = compact;
        inputs.push_back(input);
        remaining -= block.count;
        if (!block.chainable()) break;
        rip += block.size;
      }
      if (candidates[path].empty()) return {};
      result.blocks[path] = static_cast<unsigned>(candidates[path].size());
    }

    const auto amplitude = 1.0 / std::sqrt(double(inputs.size()));
    for (auto& input : inputs) input.amplitude = amplitude;
    auto state = Core::make_joint_register({});
    state.set_coherent(std::move(inputs));
    state.apply();
    for (const auto& alternative : state.branches()) {
      const auto label = alternative.ket.bits[Joint::Ket::payload_bytes - 2];
      const auto path = label % paths;
      auto& block = candidates[path][label / paths].compact;
      auto& prefix = block.instructions[block.flag_index - 1];
      const auto addend = alternative.ket.accumulator();
      result.prefixes[path] += addend;
      prefix = block.instructions[block.flag_index];
      prefix.rhs.immediate_value = addend;
    }

    const auto workers = std::forward<Dispatch>(dispatch)([&](unsigned path) {
      for (auto& candidate : candidates[path]) {
        const auto& original = candidate.work.entry_->block();
        const auto start = std::chrono::steady_clock::now();
        const ether_arm64::Emitter emitter(candidate.compact);
        const auto original_words = ether_arm64::Emitter(original).words().size();
        if (emitter.words().size() >= original_words) return;
        candidate.words.assign(emitter.words().begin(), emitter.words().end());
        candidate.compile_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - start).count();
        result.original_words[path] += static_cast<unsigned>(original_words);
        result.compiled_words[path] += static_cast<unsigned>(emitter.words().size());
      }
    });
    if (workers != paths) return {};

    for (auto& path : candidates) {
      for (auto& candidate : path) {
        if (candidate.words.empty()) return {};
        const auto& work = candidate.work;
        auto* entry = ether_arm64_cache_->find_compiled(candidate.rip);
        if (!entry || entry != work.entry_ || entry->cr3 != cr3 || entry->cpl != cpl() ||
            memory.page_table_epoch() != work.page_epoch_ ||
            memory.code_page_version(entry->physical) != work.code_version_) return {};
        candidate.destination = entry;
      }
    }
    // Only the vCPU owner changes arena permissions. Existing translations
    // include the active block that requested this optional optimization.
    auto& arena = ether_arm64_cache_->code_arena();
    auto position = arena.bytes_used();
    for (const auto& path : candidates) {
      for (const auto& candidate : path) {
        const auto next = arena.next_position(position, candidate.words.size());
        if (!next) return {};
        position = *next;
      }
    }
    for (auto& path : candidates) {
      for (auto& candidate : path) {
        const auto start = std::chrono::steady_clock::now();
        if (!candidate.code.build(arena, candidate.words.data(), candidate.words.size(), false)) return {};
        candidate.compile_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - start).count();
        ether_arm64_cache_->note_joint_publication(candidate.words.size() * sizeof(std::uint32_t), candidate.compile_ns);
      }
    }
    for (auto& path : candidates) {
      for (auto& candidate : path) {
        candidate.destination->code = std::move(candidate.code);
        ether_arm64_cache_->install_joint_generation(*candidate.destination->decoded,
            candidate.words.size() * sizeof(std::uint32_t), candidate.compile_ns);
      }
    }
    result.workers = workers;
    return result;
  } catch (const ether_arm64::CodeArenaError&) {
    throw;
  } catch (const std::exception&) {
    return {};
  }
}

inline bool Cpu::ether_joint_pair_ready(const ether_arm64::Cache::Entry& entry, unsigned budget) const noexcept {
  const auto& block = entry.block();
  if (entry.joint_checked || !block.long_mode || block.repeats || !block.register_only ||
      block.count + 2 > budget ||
      block.instructions[block.count - 1].kind != ether_arm64::Instruction::Conditional) return false;
  const auto fallthrough = entry.rip + block.size;
  if (fallthrough == block.target) return false;
  for (const auto rip : {fallthrough, block.target}) {
    const auto* next = ether_arm64_cache_->find_compiled(rip);
    if (!next || !next->block().register_only || next->block().repeats ||
        next->block().flag_op != ether_arm64::Instruction::Add || !next->block().long_mode ||
        next->block().count > budget - block.count || next->cr3 != cr3 || next->cpl != cpl() ||
        !next->code_version || memory.code_page_version(next->physical) != next->code_version) return false;
  }
  return true;
}
#endif

inline unsigned Cpu::try_ether_arm64_register_loop(unsigned budget, std::unique_lock<BusMutex>& bus) {
  if (!bus.owns_lock()) return 0;
  EtherRegisterWork work;
  const auto limit = std::min(budget, ether_arm64_register_loop_length() * 1024U);
  if (!prepare_ether_arm64_register_loop(limit, work)) return 0;
  bus.unlock();
  work.run();
  bus.lock();
  return retire_ether_arm64_register_loop(work);
}

#if !defined(MUNDO_X_ETHER_ARM64_BLOCKS)
inline bool Cpu::ether_arm64_known_decline(bool) noexcept { return false; }
#endif

#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
inline const ether_arm64::Cache::Entry* Cpu::cached_ether_arm64_work(EtherLoopAccess access,
                                                                  bool loop_only, std::uint64_t rip) const noexcept {
  if (!is_long_mode() || !ether_arm64_dispatch_ready()) return nullptr;
  const auto* found = ether_arm64_cache_->find_resident(rip);
  if (!found) return nullptr;
  const auto& entry = *found;
  if (entry.code &&
      (!loop_only || (entry.block().repeats && !entry.block().uses_add_rotate_zero_condition())) &&
      (entry.block().register_only || (access != EtherLoopAccess::Registers && !entry.block().writes))) return &entry;
  return nullptr;
}

inline bool Cpu::ether_arm64_known_decline(bool learned) noexcept {
  if ((!learned && !ether_known_declines_.load(std::memory_order_relaxed)) || !ether_arm64_cache_ ||
      !ether_arm64_dispatch_ready()) return false;
  const auto* entry = ether_arm64_cache_->find_hinted(eip);
  if (!entry || entry->has_block() || !entry->checked_bytes || !entry->code_version ||
      entry->cr3 != cr3 || entry->cpl != cpl() || entry->long_mode != is_long_mode() ||
      memory.code_page_version(entry->physical) != entry->code_version) return false;
  // Unchanged bytes at an unchanged physical page. A remapped RIP can only
  // lose a translation here: the interpreter runs it exactly either way.
  ++ether_arm64_stats_.code_version_hits;
  decline_scalar(entry->rejection, entry->bytes.data(), entry->checked_bytes, entry->physical, entry->code_version);
  return true;
}

inline bool Cpu::ether_arm64_dispatch_ready() const noexcept {
  return ether_arm64_block_candidate() && !fault && !halted && !transaction_ && !interrupt_shadow_ &&
         !(eflags & (TF | 0x20000U)) && (cpl() == 0 || cpl() == 3) &&
         !step_trace_hook && !irq_trace_hook;
}

// The first round resolves permissions, addresses and original values under
// the motherboard bus. Subsequent rounds may only use this private view.
struct Cpu::EtherRamView {
  Cpu* capture;
  ether_arm64::RamView words;
  static constexpr unsigned kWrite = 128;

  const ether_arm64::RamView::Word* operand(std::uint64_t linear, unsigned spec) {
    if (const auto* cached = words.find(linear, spec)) return cached;
    if (!capture) return nullptr;
    const auto width = spec & (ether_arm64::kStackAccess - 1);
    const bool write = (spec & kWrite) != 0;
    const auto physical = capture->ether_arm64_ram_address(linear, width, spec & ether_arm64::kStackAccess,
                                                           write ? Access::Write : Access::Read);
    if (!physical || (write && capture->memory.may_touch_page_tables(*physical, width))) return nullptr;
    const bool input = !write || (spec & ether_arm64::kMemoryAluAccess);
    const auto original = input ? capture->read_ram_span(*physical, width) : 0;
    return words.add({linear, *physical, original, spec, width, input});
  }
  static unsigned read(ether_arm64::Frame* frame, std::uint64_t linear, unsigned spec) noexcept {
    ++frame->ram_read_callbacks;
    try {
      auto& view = *static_cast<EtherRamView*>(frame->cpu);
      const auto* word = view.operand(linear, spec);
      if (!word) return 0;
      frame->loaded = frame->pending->load(word->physical, word->width, [&] { return word->original; });
      return 1;
    } catch (const std::exception&) { return 0; }
  }
  static unsigned write(ether_arm64::Frame* frame, std::uint64_t linear, unsigned spec,
                        std::uint64_t value) noexcept {
    try {
      auto& view = *static_cast<EtherRamView*>(frame->cpu);
      const auto* word = view.operand(linear, spec | kWrite);
      if (!word) return 0;
      if (spec & ether_arm64::kMemoryAluAccess) {
        frame->left = frame->pending->load(word->physical, word->width, [&] { return word->original; });
        frame->right = value;
        value = spec & ether_arm64::kSubtractAccess ? frame->left - value : frame->left + value;
      }
      return frame->pending->stage(word->physical, word->width, value);
    } catch (const std::exception&) { return 0; }
  }
};

inline unsigned Cpu::run_ether_ram_view(const ether_arm64::Cache::Entry& entry, ether_arm64::Frame& frame,
                                        unsigned rounds, std::unique_lock<BusMutex>& bus, unsigned& off_bus_steps) {
  EtherRamView view;
  view.capture = this;
  frame.cpu = &view;
  frame.read = &EtherRamView::read;
  frame.write = &EtherRamView::write;
  frame.reuse_resident_reads = false;
  frame.resident = {}; // Generated loads must enter the private callbacks.
  frame.loop_remaining = 1;
  const auto first = entry.code.run(frame);
  frame.loop_remaining = rounds - 1;
  if (first != 2) return first;
  const auto epoch = memory.page_table_epoch();
  const auto version = entry.code_version;
  if (!epoch || !version) return 0;
  view.capture = nullptr;
  bus.unlock();
  const auto outcome = entry.code.run(frame);
  bus.lock();
  if (!outcome) return 0;
  if (!a20_enabled || memory.page_table_epoch() != epoch || memory.code_page_version(entry.physical) != version ||
      !view.words.inputs_unchanged([&](auto address, unsigned width) { return read_ram_span(address, width); })) {
    ++ether_arm64_stats_.ram_view_conflicts;
    return 0;
  }
  off_bus_steps = (rounds - 1 - frame.loop_remaining) * entry.block().count;
  return outcome;
}

// Only the owning processor enters here. A memory witness is captured
// during the real guarded read. The entry cannot outlive a changed mapping,
// lost permissions, version conflict, modified instruction or input.
inline bool Cpu::run_terminal(const ether_arm64::Cache::Entry& entry,ether_arm64::Frame& f,unsigned& outcome){
  const auto& law=entry.decoded->terminal;
  if(law.memory && (tls_ram_lane || on_ram_lane() || !a20_enabled))return false;
  if(!terminals_)terminals_.reset(new(std::nothrow) ether_arm64::Terminal::Table);
  if(!terminals_)return false;
  auto& p=terminals_->at(entry.rip);
  if(!p.identify(entry.rip,entry.bytes.data(),entry.block())) {
    if(f.chain_next)++evolution_stats_.terminal_chain_deferred;
    return false;
  }
  ++evolution_stats_.terminal_trials;
  bool ok=p.covers(law,f.guest_regs,f.extended_hit);
  if(ok && law.memory) {
    const auto& w=p.word;
    ok=w.version && memory.code_page_version(w.physical)==w.version;
    if(ok)try {
      const unsigned width=w.spec&(ether_arm64::kStackAccess-1);
      const auto bus=ether_arm64_ram_address(w.address,width,w.spec&ether_arm64::kStackAccess,Access::Read);
      ok=bus && *bus==w.physical && memory.has_writable_ram_representation(*bus,width) &&
         memory.code_page_version(*bus)==w.version;
    }catch(const std::exception&){ok=false;}
  }
  if(ok){
    p.apply(law.writes,f.guest_regs,f.left,f.right);
    f.terminal_hit=true;
    outcome=(entry.decoded->native_condition?p.taken:law.unconditional)?2u:1u;
    return true;
  }
  // Disable the edge only while capturing an actual miss. An ineligible
  // or backed-off site returns false, so the ordinary native chain runs
  // without a round trip through the single-block learning path.
  const auto next=f.chain_next;
  const auto read=f.read;
  f.chain_next=nullptr;
  p.begin(law.reads,f.guest_regs);
  if(law.memory){
    f.reuse_resident_reads=false;
    f.capture_word=&p.word;
    f.read=&Cpu::ether_arm64_read<false,false,true>;
  }
  const auto result=entry.code.run(f);
  f.chain_next=next;
  f.capture_word=nullptr;
  f.read=read;
  if(result && (!law.memory || (p.word.version && memory.code_page_version(p.word.physical)==p.word.version))){
    p.commit(law.writes,f.guest_regs,f.left,f.right,result==2);
    ++evolution_stats_.terminal_saved;
  }
  outcome=result;
  return true;
}

// The dispatcher and each already-validated edge use the same law. Run at
// most this one block on a miss. Otherwise its native callback could consume
// a later block before the first block's outputs are captured.
inline bool Cpu::resolve_laplace_link(const ether_arm64::Cache::Entry& e,
                                       ether_arm64::Frame& f,unsigned& outcome) {
  if(!laplace_circuit_ || !law_composer_ || probe_user_retirement_)return false;
  const auto& d=*e.decoded;
  if(d.substitution) {
    outcome=d.substitution->apply(f.guest_regs,f.left,f.right);
    f.substituted=true;
    return true;
  }
  if(d.boolean) {
    const auto& law=*d.boolean;
    std::uint64_t loaded=0;
    if(law.width) {
      if(tls_ram_lane || on_ram_lane() || !a20_enabled || !f.read || f.pending)return false;
      const unsigned spec=law.width|(law.address.stack?ether_arm64::kStackAccess:0);
      if(!f.read(&f,law.linear(f.guest_regs),spec)) {outcome=0;return true;}
      loaded=f.loaded;
    }
    outcome=law.apply(f.guest_regs,f.left,f.right,loaded);
    f.substituted=true;
    return true;
  }
  if(!d.can_reuse || d.committed_rounds<16)return false;
  return run_terminal(e,f,outcome);
}

inline unsigned Cpu::retire_ether_arm64_block(unsigned budget, unsigned loop_budget,
                                             std::unique_lock<BusMutex>* bus,
                                             ether_arm64::ResidentReadPages& resident, bool projection_only,
                                             EtherLoopWork::Clock::time_point deadline) {
  const auto decline = [&](Fallback reason, const ether_arm64::Cache::Entry* evidence = nullptr) {
    if (projection_only) return 0U;
    if (!evidence) return decline_scalar(reason);
    return decline_scalar(reason, evidence->bytes.data(), evidence->checked_bytes, evidence->physical,
                          evidence->code_version);
  };
  constexpr unsigned page_bytes = MemoryFabric::kPageSize;
  const auto origin = eip;
  const bool long_mode = is_long_mode();
  const auto width = std::min(ether_arm64::Block::kMaxBytes, page_bytes - unsigned(eip % page_bytes));
  if (width < 2 || (long_mode
          ? eip > UINT64_MAX - width || !canonical(eip) || !canonical(eip + width - 1)
          : eip > UINT32_MAX)) return decline(Fallback::FetchBoundary);
  const auto found = ether_arm64_cache_->lookup(eip);
  if (!found) throw ether_arm64::CodeArenaError("No se pudo obtener el conjunto de caché JIT ARM64");
  const auto& lookup = *found;
  auto& entry = lookup.entry;
  // The decoded block lives in its own allocation and is read below, after
  // the instruction page and code version checks: start fetching it now.
  if (const auto* decoded = entry.decoded.get()) {
    __builtin_prefetch(&decoded->block.count);
    __builtin_prefetch(reinterpret_cast<const char*>(&decoded->block.count) + 64);
  }
  // An unpaged unsupported block only depends on the identity-mapped bytes.
  if (!long_mode && entry.checked_bytes && !entry.long_mode && !entry.has_block() &&
      entry.code_version && entry.code_version == memory.code_page_version(eip)) {
    ++ether_arm64_stats_.code_version_hits;
    return decline(entry.rejection, &entry);
  }

  auto* active = &entry;
  try {
    bool ordinary_page = false;
    const auto physical = long_mode ? translate_instruction(eip, ordinary_page, true) : eip;
    if (!ordinary_page && !bulk_ram_range(physical, width)) {
      if (entry.code) {
        ++ether_arm64_stats_.invalidated;
        entry.invalidate(eip);
      }
      return decline(Fallback::FetchGuard);
    }
    const auto privilege = cpl();
    // A translation depends on the RIP, the bytes and the privilege, never
    // on CR3: generated code reaches memory through linear addresses
    // translated at run time. The same kernel page reached from another
    // process (same RIP, same physical page, same bytes) keeps its native
    // code and only adopts the new CR3, which every chained edge still
    // checks, instead of being decoded and compiled again.
    const bool same_code = entry.checked_bytes && entry.physical == physical &&
                           entry.cpl == privilege && entry.long_mode == long_mode;
    const auto adopt_mapping = [&] {
      if (entry.cr3 == cr3) return;
      entry.cr3 = cr3;
      ++ether_arm64_stats_.mapping_adoptions;
    };
    const auto version = memory.code_page_version(physical);
    if (same_code && version && version == entry.code_version) {
      ++ether_arm64_stats_.code_version_hits;
      adopt_mapping();
    } else {
      ++ether_arm64_stats_.code_byte_checks;
      std::array<std::uint8_t, ether_arm64::Block::kMaxBytes> actual;
      const auto length = same_code ? entry.checked_bytes : width;
      memory.read_block(physical, actual.data(), length);
      ether_arm64_stats_.code_bytes_read += length;
      if (same_code && std::memcmp(actual.data(), entry.bytes.data(), length) == 0) {
        adopt_mapping();
      } else {
        if (entry.code) ++ether_arm64_stats_.invalidated;
        entry.invalidate(eip);
        if (length < width) {
          memory.read_block(physical + length, actual.data() + length, width - length);
          ether_arm64_stats_.code_bytes_read += width - length;
        }
        const auto decoded = ether_arm64::decode_jit(actual.data(), width, eip, long_mode, true);
        if (decoded.rejected) ++ether_arm64_stats_.unsupported_block_fallbacks;
        ether_arm64_cache_->remember_decoded(entry, decoded);
        entry.checked_bytes = decoded.can_translate() ? decoded.size : width;
        entry.physical = physical;
        entry.cr3 = cr3;
        entry.cpl = privilege;
        std::copy_n(actual.begin(), entry.checked_bytes, entry.bytes.begin());
      }
      entry.code_version = memory.watch_code_page(physical);
    }
    if (!entry.has_block()) return decline(entry.rejection, &entry);
    if (entry.block().count > budget) return decline(Fallback::BlockOverGrant, &entry);
    if (projection_only && entry.state_vector.counter == ether_arm64::RegisterStateVector::kRegisters) return 0;
    if (!entry.code) {
      const auto start = std::chrono::steady_clock::now();
      const auto bytes = entry.code.build_block(ether_arm64_cache_->code_arena(), entry.block(), ether_arm64_resident_reads_);
      const auto elapsed_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now() - start).count();
      ether_arm64_stats_.native_compile_ns += elapsed_ns;
      entry.decoded->start_generation(bytes, elapsed_ns);
      ++ether_arm64_stats_.translated;
    } else {
      ++ether_arm64_stats_.hits;
    }
    if (lookup.pending) {
      // A supported block can run from its probe while it establishes reuse.
      // This preserves hot ways without making admission a scalar slow path.
      if (auto* slot = ether_arm64_cache_->admission_slot(lookup)) {
        if (slot->code) ++ether_arm64_stats_.compiled_evictions;
        ether_arm64_cache_->admit(entry, *slot);
        active = slot;
      }
    }

    const auto& block = active->block();
    const auto& last = block.instructions[block.count - 1];
    // A chain starts only from a register-only block and links only
    // register-only blocks, so this covers every successful return below.
    ether_arm64_last_writes_ = block.writes != 0;
    ether_arm64_last_reads_ = !block.register_only;
    if (!bus && !projection_only && ether_branch_mode_ == EtherBranchMode::Prepare &&
        ether_joint_pair_ready(*active, budget) && EtherLoopWork::Clock::now() < deadline) {
      active->joint_checked = true;
      const auto result = compile_ether_joint_pair({origin + block.size, block.target},
                                                  budget - block.count, ether_branch_dispatch_);
      if (result.workers) {
        ++ether_arm64_stats_.joint_compile_groups;
        ether_arm64_stats_.joint_compile_blocks += result.blocks[0] + result.blocks[1];
      }
    }
    // Reuse the caller's IRQ/device grant. A private RAM slice additionally
    // has a 64-instruction ceiling even for callers offering a larger budget.
    // ADD/rotate repetition is restricted to the serialized CPU path.
    const bool can_repeat = block.repeats && (!bus || !block.uses_add_rotate_zero_condition());
    const unsigned view_rounds = std::min(64U, loop_budget) / block.count;
    const bool private_ram = !probe_user_retirement_ && bus && long_mode && can_repeat && !block.register_only &&
        view_rounds >= 4 && active->code_version && memory.page_table_epoch() &&
        ether_arm64::fixed_loop_addresses(block);
    const auto round_limit = private_ram ? view_rounds :
        can_repeat && (!bus || (!block.writes && !flag(IF))) ? loop_budget / block.count : 1U;
    auto repetitions = std::min(256U, round_limit);
    decoded_.reserve(last.end - last.begin);
    ether_arm64::PendingRamWrites pending;
    const bool staged = active->decoded->stages;
    if (staged || private_ram) {
      pending.code_first = physical;
      pending.code_end = physical + block.size;
      pending.count = 0;
    }
    // A register-only block on the serialized CPU cannot fail a memory
    // guard. It can update the guest register file directly. Blocks that
    // may fall back or release the bus keep a private working copy.
    // A chain holds the caller's bus grant for at most this dispatch's budget.
    // With worker lanes (a bus) no memory instruction enters it; on the
    // serialized processor memory blocks link too (Block::memory_chainable).
    // No generated target can outlive its cache slot between guard and branch.
    const bool serial = !bus;
    const bool memory_links = serial && ether_memory_chains();
    const auto links_here = [memory_links](const ether_arm64::Cache::DecodedBlock& candidate) {
      return candidate.link_register || (memory_links && candidate.link_memory);
    };
    const auto cached_successor = [&](std::uint64_t rip, unsigned edge) {
      auto*& next = active->links[edge];
      if (!next || !next->occupied || next->rip != rip || !next->code)
        next = ether_arm64_cache_->find_compiled(rip);
      return next && links_here(*next->decoded) && next->block().count <= budget - block.count &&
          next->cr3 == cr3 && next->cpl == privilege && next->block().long_mode == long_mode;
    };
    // Avoid a native-to-C++ edge callback when no possible successor can be
    // chained. Mixed pointer/RAM loops should keep their inexpensive exit.
    // A RET's successor is known only after it runs: it always asks.
    const bool branch=active->decoded->branch;
    const bool falls_through=active->decoded->falls_through;
    const auto fallthrough = long_mode ? origin + block.size : std::uint32_t(origin + block.size);
    const bool native_chain = !projection_only && links_here(*active->decoded) && (!bus || bus->owns_lock()) &&
        budget - block.count >= 2 && (last.kind == ether_arm64::Instruction::Return ||
        (branch && cached_successor(block.target, 1)) || (falls_through && cached_successor(fallthrough, 0)));
    EtherFlagScope flag_scope(*this, native_chain);
    const bool direct_regs = block.register_only && (!bus || native_chain);
    ether_arm64::Frame frame;
    if (!direct_regs) frame.regs = regs;
    frame.read = &Cpu::ether_arm64_read<false>;
    frame.write = &Cpu::ether_arm64_write;
    frame.cpu = this;
    frame.evolution_law = evolution_law_;
    frame.law_composer = law_composer_;
    frame.bit_enabled=laplace_circuit_;
    frame.quantum_enabled=quantum_x86_enabled_ && laplace_connected() && !wim_stop_ &&
        !codec_armed_ && !oracle_before_step && !oracle_after_step && !probe_user_retirement_ &&
        !step_trace_hook && !irq_trace_hook && !(dr7_&0xffU) && !(eflags&(TF|0x10000U));
    frame.composer_first = composer_first_;
    if (native_chain) {
      frame.chain_next = &Cpu::ether_arm64_chain_next;
      frame.chain_current = active;
      frame.chain_remaining = std::min(budget, ether_chain_steps());
      frame.chain_page_epoch = memory.page_table_epoch();
      frame.chain_serial = !bus;
      frame.chain_pending = &pending;
    }
    if (block.reads_segment) {
      frame.fs_base = fs_base;
      frame.gs_base = gs_base;
    }
    frame.pending = (staged || private_ram) ? &pending : nullptr;
    frame.loop_remaining = repetitions;
    frame.guest_regs = direct_regs ? regs.data() : frame.regs.data();
    // Seeded aliases are valid only inside one checked read-only grant.
    // Representation changes may replace an allocation even with identical
    // guest bytes. Never carry a coefficient pointer into another grant.
    const bool seeded = memory.field_writes();
    frame.reuse_resident_reads = ether_arm64_resident_reads_ && long_mode && !block.writes &&
        !block.register_only && (!seeded || (active->code_version && memory.page_table_epoch()));
    if (frame.reuse_resident_reads && !seeded) frame.resident = resident;
    if (block.writes || !long_mode || bus) resident = {};
    // Register-only code touches only the private frame. Validate its
    // instruction bytes and mapping again before publishing the result.
    const auto code_version = active->code_version;
    const auto mapping_epoch = bus && block.register_only && long_mode ? memory.page_table_epoch() : 0;
    const bool private_frame = !probe_user_retirement_ && !native_chain && bus && block.register_only && code_version &&
                               (!long_mode || mapping_epoch);
    unsigned off_bus_ram_steps = 0;
    if (private_frame) bus->unlock();
    // The cache builds both register projections and composed register plans
    // only for repeating register blocks. Skip this probe for every other shape.
    auto outcome = block.repeats && block.register_only ? active->run_state_vector(frame, round_limit) : 0U;
    if (outcome) repetitions = round_limit;
    else if (projection_only) return 0;
    else if (private_ram) outcome = run_ether_ram_view(*active, frame, repetitions, *bus, off_bus_ram_steps);
    else if(resolve_laplace_link(*active,frame,outcome)) {
      if(native_chain) {
        ++evolution_stats_.chain_consults;
        // Commit at the original branch boundary, including the RAM guard.
        // Only the validated successor, if any, may resume native execution.
        if(ether_arm64_chain_next(&frame,outcome)) {
          const auto* next=static_cast<const ether_arm64::Cache::Entry*>(frame.chain_current);
          outcome=next->code.run(frame);
        }
      }
    } else outcome = active->code.run(frame);
    if (private_frame) bus->lock();
    ether_arm64_stats_.resident_read_hits += frame.resident_read_hits;
    ether_arm64_stats_.resident_read_misses += frame.resident_read_misses;
    ether_arm64_stats_.ram_read_callbacks += frame.ram_read_callbacks;
    if (frame.chain_retired) {
      ++ether_arm64_stats_.chain_dispatches;
      resident = {};
      return frame.chain_retired;
    }
    // The chain guard found this first block's RAM guard failed (it counted
    // the fallback): nothing retired. Discard staged state, as below.
    if (frame.chain_failed) return decline(Fallback::DataGuard, active);
    if (private_frame && (!a20_enabled || memory.code_page_version(physical) != code_version ||
        (long_mode && memory.page_table_epoch() != mapping_epoch))) {
      ++ether_arm64_stats_.invalidated;
      active->invalidate(origin);
      return decline(Fallback::Invalidated);
    }
    if (!outcome) {
      ++ether_arm64_stats_.data_fallbacks;
      return decline(Fallback::DataGuard, active); // Discard staged state. The interpreter takes the exact fault.
    }
    // A RET to a non-canonical address faults (#GP) before RSP moves: the
    // interpreter repeats the block and takes that fault exactly.
    if (last.kind == ether_arm64::Instruction::Return && std::int64_t(frame.return_target << 16) >> 16 != std::int64_t(frame.return_target)) {
      ++ether_arm64_stats_.data_fallbacks;
      return decline(Fallback::DataGuard, active);
    }
    const auto rounds = block.repeats ? repetitions - frame.loop_remaining : 1U;
    const auto retired = rounds * block.count;
    if (private_frame) ether_arm64_stats_.off_bus_register_steps += retired;
    if (staged) {
      // A later speculative page walk may have discovered a new page table.
      for (unsigned i = 0; i < pending.count; ++i) {
        const auto& store = pending.stores[i];
        if (memory.may_touch_page_tables(store.physical, store.width) ||
            (!long_mode && !memory.has_writable_ram_representation(store.physical, store.width))) {
          ++ether_arm64_stats_.data_fallbacks;
          return decline(Fallback::DataGuard, active);
        }
      }
      try {
        if (pending.count == 1) {
          const auto& store = pending.stores[0];
          ether_arm64_commit_word(store.physical, store.width, store.value);
        } else {
          // Pin and reserve all destinations before changing guest bytes.
          const auto pins = memory.pin_writes();
          for (unsigned i = 0; i < pending.count; ++i)
            memory.prepare_write(pending.stores[i].physical, pending.stores[i].width);
          for (unsigned i = 0; i < pending.count; ++i) {
            const auto& store = pending.stores[i];
            ether_arm64_commit_word(store.physical, store.width, store.value);
          }
        }
      } catch (const std::exception&) {
        ++ether_arm64_stats_.data_fallbacks;
        return decline(Fallback::DataGuard, active);
      }
      ++ether_arm64_stats_.staged_ram_blocks;
      ether_arm64_stats_.staged_ram_steps += retired;
      ether_arm64_stats_.coalesced_ram_writes += block.writes * rounds - pending.count;
    }
    const auto completed = commit_ether_arm64_result(*active, frame, rounds, outcome, direct_regs, private_frame);
    if (off_bus_ram_steps) {
      ++ether_arm64_stats_.off_bus_ram_blocks;
      ether_arm64_stats_.off_bus_ram_steps += off_bus_ram_steps;
    }
    if (frame.reuse_resident_reads && !seeded && !bus) resident = frame.resident;
    return completed;
  } catch (const ether_arm64::CodeArenaError&) {
    throw;
  } catch (const std::exception&) {
    // Speculative walks never set A/D bits or access an I/O provider.
    // Preserve the original scalar path for the first architectural fault.
    if (active->code) {
      ++ether_arm64_stats_.invalidated;
      active->invalidate(origin);
    }
    return decline(Fallback::SpeculativeException);
  }
}

inline const void* Cpu::ether_arm64_chain_next(ether_arm64::Frame* frame, unsigned outcome) noexcept {
  auto& cpu = *static_cast<Cpu*>(frame->cpu);
  auto* current = static_cast<ether_arm64::Cache::Entry*>(frame->chain_current);
  // This callback runs only after a translated basic block: register-only,
  // or (serialized processor) a memory block, whose RAM guard may have failed.
  // No decode, eviction or unlock between links. Validated Laplace answers
  // continue here iteratively and consume the same grant as native links.
  try {
   for(;;) {
    const bool memory_link = !current->block().register_only;
    if (memory_link && !cpu.retire_ether_memory_link(*current, *frame, outcome)) {
      frame->chain_failed = true;  // nothing of this block is retired
      return nullptr;
    }
    const auto retired = cpu.commit_ether_arm64_result(*current, *frame, 1, outcome, !memory_link, false);
    if(frame->substituted || frame->terminal_hit) {
      cpu.evolution_stats_.chain_answers+=retired;
      if(frame->chain_blocks)cpu.evolution_stats_.chain_inside+=retired;
    }
    frame->substituted=frame->terminal_hit=frame->extended_hit=false;
    frame->chain_retired += retired;
    frame->chain_remaining -= retired;
    ++frame->chain_blocks;
    if (frame->chain_blocks > 1) {
      ++cpu.ether_arm64_stats_.chain_links;
      cpu.ether_arm64_stats_.chain_steps += retired;
    }
    if (frame->chain_remaining < 2 || !cpu.ether_arm64_dispatch_ready()) return nullptr;
    // Laplace watches one head RIP: a chain ends there, so the scheduler sees
    // the state at the head between dispatches (a proof needs that boundary).
    if (cpu.laplace_mode_ != LaplaceCycleMode::Off && cpu.laplace_stage_ != LaplaceStage::None &&
        cpu.eip == cpu.laplace_rip_) return nullptr;
#if defined(MUNDO_X_ETHER_CHAIN_CI_HANDOFF) && MUNDO_X_ETHER_CHAIN_CI_HANDOFF
    // A/B-only dispatch experiment. Retire this block normally, then let the
    // existing exact CI loop recognizer inspect the next RIP outside a chain.
    // The default build keeps the previous chaining behavior.
    if (cpu.ci_mulsub32_loop_candidate()) return nullptr;
#else
    // A power entry is a handoff hint. The dispatcher checks the bytes
    // and mappings under this vCPU's current grant before any effect.
    if (cpu.ci_laplace_head() || cpu.ci_power_candidate()) return nullptr;
#endif
    if (frame->chain_serial && cpu.ether_branch_mode_ == EtherBranchMode::Live &&
        current->block().long_mode &&
        current->block().instructions[current->block().count - 1].kind == ether_arm64::Instruction::Conditional)
      return nullptr;

    // Validate the cached edge's identity even when its slot has been reused.
    // Targets are acquired only from existing compiled entries, never probes.
    if (cpu.laplace_codec_stop(cpu.eip)) return nullptr;
    auto& link = current->links[cpu.ip_written_ ? 1 : 0];
    if (!link || !link->occupied || link->rip != cpu.eip || !link->code)
      link = cpu.ether_arm64_cache_->find_compiled(cpu.eip);
    if (!link || !(link->decoded->link_register ||
                   (frame->chain_serial && ether_memory_chains() && link->decoded->link_memory)) ||
        link->block().count > frame->chain_remaining) return nullptr;
    if (link->cr3 != cpu.cr3 || link->cpl != cpu.cpl() ||
        link->block().long_mode != cpu.is_long_mode() || !link->code_version ||
        cpu.memory.code_page_version(link->physical) != link->code_version) {
      ++cpu.ether_arm64_stats_.chain_guard_exits;
      return nullptr;
    }
    constexpr auto offset_mask = std::uint64_t(MemoryFabric::kPageSize - 1);
    bool ordinary_page = false;
    auto physical = cpu.eip;
    if (link->block().long_mode) {
      // Register-only links retain the bus grant. For the same virtual page,
      // the current block's validated mapping is still usable at this epoch.
      if ((link->rip & ~offset_mask) == (current->rip & ~offset_mask) &&
          frame->chain_page_epoch && frame->chain_page_epoch == cpu.memory.page_table_epoch()) {
        physical = (current->physical & ~offset_mask) | (cpu.eip & offset_mask);
      } else {
        physical = cpu.translate_instruction(cpu.eip, ordinary_page, true);
        frame->chain_page_epoch = cpu.memory.page_table_epoch();
      }
    }
    if (physical != link->physical ||
        (!ordinary_page && !cpu.bulk_ram_range(physical, link->block().size))) {
      ++cpu.ether_arm64_stats_.chain_guard_exits;
      return nullptr;
    }
    // Finish this chain before preparing a new pair of executable mappings.
    if (frame->chain_serial && cpu.ether_branch_mode_ == EtherBranchMode::Prepare &&
        cpu.ether_joint_pair_ready(*link, frame->chain_remaining)) return nullptr;
    // Prepare retirement storage before native execution. Allocation failure
    // therefore cannot expose partially retired guest registers.
    const auto& last = link->block().instructions[link->block().count - 1];
    cpu.decoded_.reserve(last.end - last.begin);
    cpu.ether_arm64_cache_->touch(*link);
    ++cpu.ether_arm64_stats_.hits;
    ++cpu.ether_arm64_stats_.code_version_hits;
    // The registers each kind of block runs on: register-only code on the
    // guest file itself, memory code on the frame's private copy.
    const auto& next = link->block();
    if (next.register_only) {
      frame->guest_regs = cpu.regs.data();
      frame->pending = nullptr;
    } else {
      frame->regs = cpu.regs;
      frame->guest_regs = frame->regs.data();
      const bool stages = link->decoded->stages;
      frame->pending = stages ? frame->chain_pending : nullptr;
      if (stages) {
        frame->chain_pending->code_first = link->physical;
        frame->chain_pending->code_end = link->physical + next.size;
        frame->chain_pending->count = 0;
      }
      frame->fs_base = cpu.fs_base;
      frame->gs_base = cpu.gs_base;
      // Resident pages are captured anew by each memory link (see retire).
      const bool seeded = cpu.memory.field_writes();
      frame->reuse_resident_reads = cpu.ether_arm64_resident_reads_ && !next.writes &&
          (!seeded || (link->code_version && cpu.memory.page_table_epoch()));
      frame->resident = {};
      frame->return_target = 0;
      cpu.ether_arm64_last_writes_ |= next.writes != 0;
      cpu.ether_arm64_last_reads_ = true;
    }
    frame->chain_current = link;
    frame->loop_remaining = 1;
    if(!cpu.resolve_laplace_link(*link,*frame,outcome))
      return link->code.entry_point();
    ++cpu.evolution_stats_.chain_consults;
    current=link;
   }
  } catch (const std::exception&) {
    ++cpu.ether_arm64_stats_.chain_guard_exits;
    return nullptr;
  }
}

inline unsigned Cpu::commit_ether_arm64_result(const ether_arm64::Cache::Entry& entry,
                                             const ether_arm64::Frame& frame, unsigned rounds,
                                             unsigned outcome, bool direct_regs, bool private_frame) {
  const auto& block = entry.block();
  const auto& last = block.instructions[block.count - 1];
  const auto origin = entry.rip;
  const auto long_mode = block.long_mode;
  const auto retired = rounds * block.count;
  if (!direct_regs) regs = frame.regs;
  using FlagOperation = ether_arm64::LazyFlags::Operation;
  switch (block.flag_op) {
    case ether_arm64::Instruction::SignedMultiply:
      materialize_ether_flags();
      multiply_signed(last.lhs.reg, frame.left, frame.right, block.flag_width);
      break;
    case ether_arm64::Instruction::Add:
      record_ether_alu_flags(FlagOperation::Add, frame.left, frame.right, block.flag_width);
      break;
    case ether_arm64::Instruction::Subtract:
    case ether_arm64::Instruction::Compare:
      record_ether_alu_flags(FlagOperation::Subtract, frame.left, frame.right, block.flag_width);
      break;
    case ether_arm64::Instruction::Test:
    case ether_arm64::Instruction::And:
      record_ether_alu_flags(FlagOperation::And, frame.left, frame.right, block.flag_width);
      break;
    case ether_arm64::Instruction::Or:
      record_ether_alu_flags(FlagOperation::Or, frame.left, frame.right, block.flag_width);
      break;
    case ether_arm64::Instruction::Xor:
      record_ether_alu_flags(FlagOperation::Xor, frame.left, frame.right, block.flag_width);
      break;
    case ether_arm64::Instruction::ShiftLeft:
    case ether_arm64::Instruction::ShiftRight:
    case ether_arm64::Instruction::ShiftArithmetic:
      materialize_ether_flags();
      shift_register_result(block.flag_op == ether_arm64::Instruction::ShiftLeft ? 4
          : block.flag_op == ether_arm64::Instruction::ShiftRight ? 5 : 7,
          block.flag_width, unsigned(frame.right), frame.left);
      break;
    case ether_arm64::Instruction::Increment:
    case ether_arm64::Instruction::Decrement: {
      if (block.decrement_carry_index != ether_arm64::Block::kNoFlagSource) {
        const auto& source = block.instructions[block.decrement_carry_index];
        if (ether_arm64::Instruction::logical(source.kind)) {
          set_flag(CF, false);
        } else if (ether_arm64::Instruction::rotate(source.kind)) {
          const auto bit = source.kind == ether_arm64::Instruction::RotateLeft ? 1 : sign_bit(source.width);
          set_flag(CF, (frame.carry_left & bit) != 0);
        } else {
          record_ether_alu_flags(source.kind == ether_arm64::Instruction::Add
              ? FlagOperation::Add : FlagOperation::Subtract,
              frame.carry_left, frame.carry_right, source.width, CF);
        }
      }
      // Retain the previous CF producer rather than materializing it just to
      // save/restore carry around INC/DEC. Only a later reader resolves it.
      record_ether_alu_flags(block.flag_op == ether_arm64::Instruction::Increment
          ? FlagOperation::Add : FlagOperation::Subtract,
          frame.left, 1, block.flag_width, ether_arm64::LazyFlags::kArithmetic & ~CF);
      break;
    }
    default: break;
  }
  if (block.auxiliary_index != ether_arm64::Block::kNoFlagSource &&
      block.auxiliary_index != block.flag_index) {
    const auto kind = block.instructions[block.auxiliary_index].kind;
    const auto left = frame.auxiliary_left;
    const auto right = kind == ether_arm64::Instruction::Increment ||
        kind == ether_arm64::Instruction::Decrement ? 1 : frame.auxiliary_right;
    record_ether_alu_flags(kind == ether_arm64::Instruction::Add ||
        kind == ether_arm64::Instruction::Increment ? FlagOperation::Add : FlagOperation::Subtract,
        left, right, block.instructions[block.auxiliary_index].width, AF);
  }
  if (block.rotate_carry_index != ether_arm64::Block::kNoFlagSource) {
    const auto& op = block.instructions[block.rotate_carry_index];
    if (op.rhs.immediate || (frame.rotate_count & (op.width * 8 - 1))) {
      const auto carry = op.kind == ether_arm64::Instruction::RotateLeft ? 1 : sign_bit(op.width);
      set_flag(CF, (frame.rotate_carry_result & carry) != 0);
    }
  }
  if (block.rotate_overflow_index != ether_arm64::Block::kNoFlagSource) {
    const auto& op = block.instructions[block.rotate_overflow_index];
    if (op.rhs.immediate || (frame.rotate_count & (op.width * 8 - 1)) == 1) {
      const auto value = block.rotate_overflow_index == block.rotate_carry_index
          ? frame.rotate_carry_result : frame.rotate_overflow_result;
      const auto sign = sign_bit(op.width);
      const auto low = op.kind == ether_arm64::Instruction::RotateLeft ? 1 : sign >> 1;
      set_flag(OF, bool(value & sign) != bool(value & low));
    }
  }
  if (last.kind == ether_arm64::Instruction::ConditionalMove) {
    if (condition(last.opcode & 15)) put_reg(last.lhs.reg, last.width, frame.conditional_source);
    else if (last.width == 4 && (efer & 0x400U))
      put_reg(last.lhs.reg, last.width, get_reg(last.lhs.reg, last.width));
  }
  if (last.kind == ether_arm64::Instruction::BitScan) {
    const auto count = frame.conditional_source;
    const unsigned bits = last.width * 8;
    // Match this processor's zero-input convention, including the upper
    // half of the 32-bit destination. Only ZF replaces an inherited flag.
    set_flag(ZF, count == bits);
    if (count < bits)
      put_reg(last.lhs.reg, last.width, last.opcode == 0x0fbc ? count : bits - 1 - count);
  }
  if (last.kind == ether_arm64::Instruction::SetCondition)  // a low byte register (decode refuses AH-BH)
    regs[last.lhs.reg] = (regs[last.lhs.reg] & ~std::uint64_t{0xff}) | std::uint64_t(condition(last.opcode & 15));
  // Parity and conditions with inherited flags use the x86 condition.
  const bool taken = last.kind == ether_arm64::Instruction::Conditional &&
      (frame.substituted || !entry.decoded->native_condition)
      ? condition(last.opcode & 15) : outcome == 2;
  // Only the first block of a native chain owns the composer's attempt.
  const bool first_in_frame = !frame.chain_blocks && frame.recorded_decline;
  if (first_in_frame && frame.composer_declined[std::size_t(mundo_x::laplace::Plan::Decline::FewRounds)]) {
    static_assert(ether_arm64::RegisterStateVector::kMinRounds == 32);
    auto& stats = evolution_stats_.short_loops[0];
    for (unsigned i = 1; i < frame.short_guest_exits.size(); ++i)
      if (frame.short_guest_exits[i]) stats.record(i, 0, block.count, frame.short_guest_exits[i]);
    mark_few_rounds_loop(entry.bytes.data(), block.size, false, frame.staged_before_short_exit * block.count);
  }
  retire_ether_decoded_block(block, entry.bytes.data(), origin, taken, retired, entry.decoded->memory_family_mask,
                             last.kind == ether_arm64::Instruction::Return ? frame.return_target : kBlockTarget);
  if (last.kind == ether_arm64::Instruction::Call) {
    // What the interpreter's near_call() records: the last relative CALL's
    // return address (a loop batch looks for it) and, for kernel-half calls,
    // the recent-call evidence of a boot fault.
    const auto return_ip = origin + last.end;
    last_relative_call_return_ip_ = return_ip;
    if (codec_enabled_ && cpl() == 3) laplace_codec_call(eip, return_ip);
    else if (wim_source_ && codec_enabled_ && cpl()==0) wim_call(eip,return_ip);
    if (((origin + last.begin) >> 63) && cpl() == 0)
      record_near_call({origin + last.begin, eip, return_ip, regs[ESP], {regs[ECX], regs[EDX], regs[R8], regs[R9]}});
  }
  ++ether_arm64_stats_.blocks;
  ether_arm64_stats_.steps += retired;
  entry.decoded->committed_rounds += rounds;
  if(frame.terminal_hit) {
    evolution_stats_.terminal_steps+=retired;
    evolution_stats_.terminal_native_exits+=entry.decoded->native_condition;
    if(frame.extended_hit)evolution_stats_.terminal_extended+=retired;
    if(block.count==2)evolution_stats_.terminal_short+=retired;
    if(!block.register_only)evolution_stats_.terminal_read_steps+=retired;
    ++entry.decoded->closed_rounds;
  }
  if(frame.substituted) {
    evolution_stats_.substitution_steps+=retired;
    if(const auto& b=entry.decoded->boolean) {
      evolution_stats_.boolean_steps+=retired;
      for(unsigned i=0;i<retirement::size;++i)
        evolution_stats_.boolean_by_family[i]+=std::uint64_t(rounds)*entry.decoded->histogram[i];
      if(b->width)evolution_stats_.boolean_read_steps+=retired;
      evolution_stats_.substitution_outputs+=b->count;
    } else evolution_stats_.substitution_outputs+=entry.decoded->substitution->count;
    ++entry.decoded->closed_rounds;
  }
  if (block.prefix) {
    ++ether_arm64_stats_.prefix_blocks;
    ether_arm64_stats_.prefix_steps += retired;
  }
  if (entry.decoded->fusion == ether_arm64::Block::BranchFusion::TestZero)
    ether_arm64_stats_.fused_test_branches += rounds;
  else if (entry.decoded->fusion == ether_arm64::Block::BranchFusion::CompareImmediate)
    ether_arm64_stats_.fused_compare_branches += rounds;
  if (block.ram_adds) ether_arm64_stats_.ram_add_steps += std::uint64_t(rounds) * block.ram_adds;
  if (frame.state_vector_rounds) {
    ++ether_arm64_stats_.state_vector_dispatches;
    const auto projected = std::uint64_t(frame.state_vector_rounds) * block.count;
    ether_arm64_stats_.state_vector_steps += projected;
    entry.decoded->closed_rounds += frame.state_vector_rounds;
    if (!long_mode) ether_arm64_stats_.protected32_state_vector_steps += projected;
  }
  if (frame.evolution_rounds) {
    ++evolution_stats_.compare_exit_batches;
    evolution_stats_.compare_exit_steps += std::uint64_t(frame.evolution_rounds) * block.count;
  }
  if(frame.evolution_few_rounds || frame.evolution_not_fixed) {
    evolution_stats_.few_rounds += frame.evolution_few_rounds;
    evolution_stats_.not_fixed_step += frame.evolution_not_fixed;
  }
  // Successful projection does not require a previous composer decline.
  if(!frame.chain_blocks && frame.quantum_rounds) {
    quantum_stats_.graph(frame.quantum_peak);
    quantum_stats_.graphs+=frame.quantum_graphs-1;
    ++quantum_stats_.loop_batches;
    quantum_stats_.loop_steps+=std::uint64_t(frame.quantum_rounds)*block.count;
  }
  if(!frame.chain_blocks && frame.bit_trials) {
    evolution_stats_.bit_fast_trials+=frame.bit_trials;
    evolution_stats_.bit_fast_answers+=frame.bit_answers;
    evolution_stats_.induction_boolean_steps+=std::uint64_t(frame.bit_rounds)*block.count;
    evolution_stats_.induction_steps+=std::uint64_t(frame.bit_rounds)*block.count;
    for(unsigned i=0;i<retirement::size;++i)
      evolution_stats_.bit_induction_by_family[i]+=std::uint64_t(frame.bit_rounds)*entry.decoded->histogram[i];
  }
  if (frame.composed_rounds) {
    ++evolution_stats_.composed_batches;
    evolution_stats_.composed_steps += std::uint64_t(frame.composed_rounds) * block.count;
    evolution_stats_.binary_doubling_steps += std::uint64_t(frame.binary_doubling_rounds) * block.count;
  }
  if (first_in_frame)
    for (std::size_t i = 0; i < frame.composer_declined.size(); ++i)
      evolution_stats_.composer_declined[i] += frame.composer_declined[i];
  if (block.rotates) ether_arm64_stats_.rotate_steps += rounds * block.rotates;
  if (block.variable_rotates) ether_arm64_stats_.variable_rotate_steps += rounds * block.variable_rotates;
  if (block.last_wide_rotate_offset != ether_arm64::Block::kMaxBytes)
    last_immediate_rotate_ip_ = origin + block.last_wide_rotate_offset;
  if (block.last_variable_rotate_offset != ether_arm64::Block::kMaxBytes)
    last_variable_rotate_ip_ = origin + block.last_variable_rotate_offset;
  if (!long_mode) ether_arm64_stats_.protected32_steps += retired;
  if (rounds > 1) {
    // Single-round dispatches already have their exact count in committed_rounds.
    entry.decoded->generation_extra_rounds += rounds - 1;
    ++ether_arm64_stats_.repeated_loop_dispatches;
    ether_arm64_stats_.repeated_loop_steps += retired;
    if (private_frame) ether_arm64_stats_.private_loop_steps += retired;
  }
  return retired;
}

template <bool ParallelRead, bool ResidentOnly>
inline std::optional<std::uint64_t> Cpu::ether_arm64_ram_address(
    std::uint64_t address, unsigned width, bool stack, Access access) {
  constexpr unsigned page_bytes = MemoryFabric::kPageSize;
  address = segment_linear(stack ? SS : DS, address, width, access);
  if (address % page_bytes > page_bytes - width)
    return std::nullopt;
  const auto physical = translate<false, ParallelRead, ResidentOnly>(address, access, nullptr, true);
  if (!bulk_ram_range(physical, width)) return std::nullopt;
  return physical;
}

// A memory block of a native chain has run: publish it as the dispatcher
// publishes a single block (retire_ether_arm64_block), or report that it must
// not be retired at all. Its registers are still in the frame's private copy.
inline bool Cpu::retire_ether_memory_link(const ether_arm64::Cache::Entry& entry, ether_arm64::Frame& frame,
                                          unsigned outcome) noexcept {
  const auto& block = entry.block();
  const auto& last = block.instructions[block.count - 1];
  if (!outcome) {
    ++ether_arm64_stats_.data_fallbacks;  // the interpreter takes the exact fault
    return false;
  }
  // A RET to a non-canonical address faults (#GP) before RSP moves.
  if (last.kind == ether_arm64::Instruction::Return &&
      std::int64_t(frame.return_target << 16) >> 16 != std::int64_t(frame.return_target)) {
    ++ether_arm64_stats_.data_fallbacks;
    return false;
  }
  if (auto* pending = frame.pending) {
    // A later speculative page walk may have discovered a new page table.
    for (unsigned i = 0; i < pending->count; ++i) {
      if (memory.may_touch_page_tables(pending->stores[i].physical, pending->stores[i].width)) {
        ++ether_arm64_stats_.data_fallbacks;
        return false;
      }
    }
    try {
      if (pending->count == 1) {
        const auto& store = pending->stores[0];
        ether_arm64_commit_word(store.physical, store.width, store.value);
      } else if (pending->count) {
        // Pin and reserve all destinations before changing guest bytes.
        const auto pins = memory.pin_writes();
        for (unsigned i = 0; i < pending->count; ++i)
          memory.prepare_write(pending->stores[i].physical, pending->stores[i].width);
        for (unsigned i = 0; i < pending->count; ++i) {
          const auto& store = pending->stores[i];
          ether_arm64_commit_word(store.physical, store.width, store.value);
        }
      }
    } catch (const std::exception&) {
      ++ether_arm64_stats_.data_fallbacks;
      return false;
    }
    ++ether_arm64_stats_.staged_ram_blocks;
    ether_arm64_stats_.staged_ram_steps += block.count;
    ether_arm64_stats_.coalesced_ram_writes += block.writes - pending->count;
    pending->count = 0;
  }
  // A store may change a page's representation: no resident pointer survives it.
  if (block.writes) frame.resident = {};
  return true;
}

template <bool ParallelRead, bool ResidentOnly, bool Capture>
inline unsigned Cpu::ether_arm64_read(ether_arm64::Frame* frame, std::uint64_t address,
                                      unsigned spec) noexcept {
  auto& cpu = *static_cast<Cpu*>(frame->cpu);
  ++frame->ram_read_callbacks;
  frame->resident_read_misses += frame->reuse_resident_reads;
  try {
    const auto width = spec & (ether_arm64::kStackAccess - 1);
    const auto physical = cpu.ether_arm64_ram_address<ParallelRead, ResidentOnly>(
        address, width, spec & ether_arm64::kStackAccess, Access::Read);
    if (!physical) {
      frame->resident_ram_unavailable = ResidentOnly;
      return 0;
    }
    if constexpr (Capture) {
      // Capture the exact mapping that served this read. Do not translate
      // twice or ask the RAM provider for its mapping speculatively.
      auto& w=*frame->capture_word;
      if(w.spec)w.version=0;
      else {
        w.address=address;
        w.spec=spec;
        w.physical=*physical;
        if(cpu.memory.has_writable_ram_representation(*physical,width))
          w.version=cpu.memory.watch_code_page(*physical);
      }
    }
    if (frame->pending && !cpu.is_long_mode()) {
      // A failed protected32 chain must not resolve a cold backing read or
      // touch the quantum authority after an earlier speculative store.
      bool available = true;
      frame->loaded = frame->pending->load(*physical, width, [&]() -> std::uint64_t {
        std::array<std::uint8_t, 8> data;
        available = cpu.memory.try_read_present_ram_block<ParallelRead>(*physical, data.data(), width);
        return available ? little_endian_word(data.data(), width) : 0;
      });
      return available;
    }
    if (frame->reuse_resident_reads) {
      constexpr auto page_bytes = MemoryFabric::kPageSize;
      static_assert(page_bytes == ether_arm64::kResidentReadPageBytes);
      const auto offset = static_cast<unsigned>(address % page_bytes);
      const auto start = *physical - offset;
      if (cpu.bulk_ram_range(start, page_bytes)) {
        MemoryFabric::ResidentReadView view;
#if MUNDO_X_ETHER_UNIFIED_READ_PROBE
        if constexpr (!ResidentOnly) {
          if (!frame->pending) {
            std::array<std::uint8_t, 8> value;
            const auto resolved = cpu.memory.try_read_view_or_value<ParallelRead>(
                *physical, value.data(), width, view);
            if (resolved == MemoryFabric::ReadResolution::InlineValue) {
              // Preserve the old general-read invalidation. This resolution
              // cannot materialize a page, read backing/authority values, or run
              // a connector callback, and never retains a compact-rule pointer.
              frame->resident = {};
              frame->loaded = little_endian_word(value.data(), width);
              return 1;
            }
          } else view = cpu.memory.resident_read_view(start, page_bytes, !ParallelRead);
        } else view = cpu.memory.resident_read_view(start, page_bytes, !ParallelRead);
#else
        view = cpu.memory.resident_read_view(start, page_bytes, !ParallelRead);
#endif
        if (view.bytes) {
          frame->resident.previous = frame->resident.recent;
          frame->resident.recent = {view.bytes, address - offset, view.xor_base};
          frame->loaded = little_endian_word(view.bytes + offset, width);
          if (view.xor_base) frame->loaded ^= little_endian_word(view.xor_base + offset, width);
          return 1;
        }
      }
    }
    if constexpr (ResidentOnly) {
      frame->resident_ram_unavailable = true;
      return 0;
    }
    // A general read can consult the media, backing store or quantum
    // authority. Do not reuse a borrowed data view across that callback.
    frame->resident = {};
    if constexpr (ParallelRead) frame->loaded = cpu.read_ram_span<true>(*physical, width);
    else frame->loaded = cpu.ether_arm64_load_ram(*frame, *physical, width);
    return 1;
  } catch (const std::exception&) {
    frame->resident_ram_unavailable = ResidentOnly;
    return 0;
  }
}

inline std::uint64_t Cpu::ether_arm64_load_ram(const ether_arm64::Frame& frame, std::uint64_t physical,
                                               unsigned width) {
  if (!frame.pending) return read_ram_span(physical, width);
  return frame.pending->load(physical, width, [&] { return read_ram_span(physical, width); });
}

inline void Cpu::ether_arm64_commit_word(std::uint64_t physical, unsigned width, std::uint64_t value) {
  std::array<std::uint8_t, 8> data;
  for (unsigned i = 0; i < width; ++i) data[i] = std::uint8_t(value >> (8 * i));
  memory.write_block(physical, data.data(), width);
}

inline unsigned Cpu::ether_arm64_write(ether_arm64::Frame* frame, std::uint64_t address,
                                       unsigned spec, std::uint64_t value) noexcept {
  auto& cpu = *static_cast<Cpu*>(frame->cpu);
  try {
    const auto width = spec & (ether_arm64::kStackAccess - 1);
    const auto physical = cpu.ether_arm64_ram_address(
        address, width, spec & ether_arm64::kStackAccess, Access::Write);
    if (!physical || cpu.memory.may_touch_page_tables(*physical, width)) return 0;
    if (spec & ether_arm64::kMemoryAluAccess) {
      // This x64 RAM operand has no separate read permission from its validated write.
      frame->left = cpu.ether_arm64_load_ram(*frame, *physical, width);
      frame->right = value;
      value = spec & ether_arm64::kSubtractAccess ? frame->left - value : frame->left + value;
    }
    if (frame->pending) return frame->pending->stage(*physical, width, value);
    cpu.ether_arm64_commit_word(*physical, width, value);
    return 1;
  } catch (const std::exception&) {
    return 0;
  }
}
#endif
