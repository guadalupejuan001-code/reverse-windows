// Called with exclusive ownership of the VM between two device polls.
// No guest state is changed until every code view and exit has been proved.
inline Cpu::JointResult Cpu::try_joint_law(Cpu* const* lanes, unsigned count, unsigned budget,
                                            EtherLoopWork::Clock::time_point deadline, bool partition) {
  using Clock = EtherLoopWork::Clock;
  using Block = ether_arm64::Block;
  using Plan = mundo_x::laplace::Plan;
  JointResult result{};
  const auto reject = [&](JointStop why) {result.stop = why; return result;};
  std::array<Cpu*, mundo_x::laplace::AffineLanes::width> active;
  if (count < 2 || count > mundo_x::laplace::AffineLanes::width || budget < 8 ||
      !lanes || !lanes[0] || !lanes[0]->joint_candidate()) return reject(JointStop::State);
  if(deadline!=Clock::time_point::max() && Clock::now()>=deadline)return reject(JointStop::Deadline);
  auto& first = *lanes[0];
  const auto length = unsigned(first.cursor_ - first.eip);
  std::array<std::uint8_t, Block::kMaxBytes> code, probe;
  Plan::Wave wave;
  unsigned seen = 0;
  for (unsigned j = 0; j < count; ++j) {
    if (!lanes[j]) return reject(JointStop::State);
    auto& c = *lanes[j];
    active[j] = &c;
    if (c.eip != first.eip || c.cursor_ != first.cursor_ || !c.joint_candidate() ||
        c.apic_id() >= 32 || (seen & (1u << c.apic_id()))) return reject(JointStop::Layout);
    seen |= 1u << c.apic_id();
    try {
      const auto physical = c.counted_loop_ram_address(CS, c.eip, length, Access::Execute);
      if (!physical || !c.bulk_ram_range(*physical, length)) return reject(JointStop::Code);
      c.memory.read_block(c.bus_address(*physical), probe.data(), length);
      if (!j) {std::copy_n(probe.begin(), length, code.begin()); result.first_byte=code[0];}
      else if (!std::equal(probe.begin(), probe.begin() + length, code.begin())) return reject(JointStop::DifferentBytes);
    } catch (const std::exception&) { return reject(JointStop::Code); }
    wave.states[j] = c.regs;
  }
  auto block = ether_arm64::decode(code.data(), length, first.eip, true);
  // A translator block ends before a shift with prior live flags. Compose
  // two register-only pieces locally when a full flag producer overwrites
  // those flags before their first use. Do not change the JIT's block or cache.
  bool joined = false;
  if (block.count && block.size && block.size < length && block.register_only &&
      block.count+3 <= Block::kMaxInstructions) {
    using I = ether_arm64::Instruction;
    for (unsigned i=0;i<block.count;++i)
      if (!I::logical(block.instructions[i].kind)) return reject(JointStop::Decode);
    const auto off = block.size;
    const auto tail = ether_arm64::decode(code.data()+off,length-off,first.eip+off,true);
    if (!tail.register_only || tail.size!=length-off || tail.count!=3 ||
        !I::shift(tail.instructions[0].kind) || !tail.instructions[0].rhs.immediate ||
        tail.instructions[1].kind!=I::Subtract || tail.instructions[2].kind!=I::Conditional ||
        tail.target!=first.eip) return reject(JointStop::Decode);
    for (unsigned i=0;i<tail.count;++i) {
      auto op=tail.instructions[i]; op.begin+=off; op.end+=off;
      block.instructions[block.count++]=op;
    }
    block.target=tail.target;block.size=length;joined=true;
  }
  if (!block.register_only) return reject(JointStop::Memory);
  if (block.size != length || block.count < 2) return reject(JointStop::Decode);
  if (block.target != first.eip ||
      block.instructions[block.count - 1].kind != ether_arm64::Instruction::Conditional) return reject(JointStop::Branch);
  // Preserve existing WIM and codec observation gates even when they
  // lie inside the loop rather than at its head.
  for (unsigned j = 0; j < count; ++j) {
    auto& c = *lanes[j];
    if (!c.wim_stop_ && !c.codec_armed_) continue;
    for (unsigned i = 0; i < block.count; ++i)
      if (c.laplace_codec_stop(c.eip + block.instructions[i].begin)) return reject(JointStop::Observer);
  }
  std::optional<Plan> joint_only;
  if (joined) joint_only.emplace(Plan::compile(ether_laws::block_law(block)));
  const auto& plan = joined ? *joint_only : first.composed_law(block, code.data(), length);
  Deduced::Work learned;
  quantum_x86::Stats quantum_work;
  bool quantum=false;
  if(!joined && first.quantum_x86_enabled_ && budget/block.count>=8) {
    bool allowed=true;
    for(unsigned i=0;i<count;++i) {
      const auto& c=*active[i];
      if(!c.quantum_x86_enabled_ || &c.memory!=&first.memory || c.oracle_before_step ||
         c.oracle_after_step || c.probe_user_retirement_ || c.step_trace_hook || c.irq_trace_hook)
        allowed=false;
    }
    ether_arm64::ReversibleLoop reversible;
    if(allowed && reversible.compile(block)) {
      quantum=reversible.resolve(wave.states.data(),count,budget/block.count,wave.rounds.data(),
                                 quantum_work,wave.squares,wave.levels);
      if(quantum)wave.mask=(1u<<count)-1u;
    }
  }
  const bool deduced=!quantum && !plan.resolvable();
  if(deduced) {
    if(joined || !first.deduce_loop(plan,wave,count,budget/block.count,learned))return reject(JointStop::Deduction);
  } else if(!quantum) {
    for (;;) {
      unsigned bad = count;
      if (plan.resolve_lanes(wave,count,budget/block.count,24,&bad)) break;
      if (bad == count) return reject(JointStop::Plan);
      if (!partition || count <= 2) return reject(JointStop::Rounds);
      for (unsigned k = bad + 1; k < count; ++k) {
        wave.states[k-1] = wave.states[k];
        active[k-1] = active[k];
      }
      ++result.detached;
      --count;
    }
  }
  if(wave.mask!=(1u<<count)-1u)return reject(JointStop::Plan);
  if (deadline != Clock::time_point::max() && Clock::now() >= deadline) return reject(JointStop::Deadline);
  if(quantum)first.quantum_stats_.add(quantum_work);
  if(deduced)first.note_deduction(learned);
  result.squares = wave.squares;
  result.reference = wave.independent_squares;
  result.levels = wave.levels;
  // As in try_state_vector_batch, materialize the last round separately
  // for flags, transient registers, the branch and retirement diagnostics.
  for (unsigned j = 0; j < count; ++j) {
    auto& c = *active[j];
    const auto before = c.instructions;
    const auto projected = (wave.rounds[j] - 1) * block.count;
    c.regs = wave.states[j];
    c.retire_guest_work(projected);
    c.note_batch_body(block, wave.rounds[j] - 1);
    ++c.evolution_stats_.composed_batches;
    c.evolution_stats_.composed_steps += projected;
    if(quantum)c.quantum_stats_.loop_steps+=projected;
    else if (plan.uses_binary_doubling()) c.evolution_stats_.binary_doubling_steps += projected;
    for (unsigned i = 0; i < block.count; ++i)
      if (c.step_observed(Fallback::CanonicalLawTail) != StepResult::Executed) break;
    const auto completed = unsigned(c.instructions - before);
    auto& stats = c.state_vector_interpreter_stats_;
    ++stats.blocks;
    stats.steps += completed;
    stats.projected_steps += projected;
    if (quantum || (deduced && !learned.cycles) || (!deduced && plan.bit_places())) stats.bitwise_projected_steps += projected;
    if (deduced) c.evolution_stats_.deduced_steps+=projected;
    result.steps += completed;
    result.projected += projected;
    result.mask |= 1u << c.apic_id();
    result.lanes++;
    if (!c.apic_id()) result.bsp = completed;
    if (completed != projected + block.count || c.halted || c.fault) break;
  }
  return result;
}

#include "x86_laplace_frontier.inc"
