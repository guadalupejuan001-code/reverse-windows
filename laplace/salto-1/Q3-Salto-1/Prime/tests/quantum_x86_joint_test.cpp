#define LAPLACE_BOARD_FIXTURE_ONLY
#include "laplace_lanes/board.cpp"
#undef LAPLACE_BOARD_FIXTURE_ONLY

namespace quantum_joint {
using namespace joint_test;
using cosmic_pc::StepResult;
constexpr unsigned destinations = 12, body = destinations + 3;
constexpr unsigned grant = body * 512, width = N * destinations * 64;
static_assert(N == 16 && width == 12288);
constexpr B guest[] = {
    0x4c,0x31,0xe8,   // XOR RAX,R13
    0x48,0x31,0xc2,   // XOR RDX,RAX
    0x48,0x31,0xd3,   // XOR RBX,RDX
    0x48,0x31,0xdd,   // XOR RBP,RBX
    0x48,0x31,0xee,   // XOR RSI,RBP
    0x48,0x31,0xf7,   // XOR RDI,RSI
    0x49,0x31,0xf8,   // XOR R8,RDI
    0x4d,0x31,0xc1,   // XOR R9,R8
    0x4d,0x31,0xca,   // XOR R10,R9
    0x4d,0x31,0xd3,   // XOR R11,R10
    0x4d,0x31,0xdc,   // XOR R12,R11
    0x4d,0x31,0xe5,   // XOR R13,R12
    0x48,0xc1,0xc0,13,// ROL RAX,13
    0x48,0x83,0xe9,1, // SUB RCX,1
    0x75,0xd2,        // JNZ -46
    0xf4};            // Outside the block. Must remain unexecuted.
constexpr unsigned first = 8, stride = 33;
constexpr unsigned rounds(unsigned lane) { return first + stride * lane; }
static_assert(sizeof guest - 1 == 46 && body <= 16 && rounds(N - 1) <= grant / body);

void same(const Record& a, const Record& b, unsigned lane, const char* label) {
  require(a.regs == b.regs && a.rip == b.rip && a.flags == b.flags &&
          a.halted == b.halted && a.steps == b.steps,
          std::string(label) + " lane " + std::to_string(lane));
}

void step_round(Cpu& c) {
  for (unsigned i = 0; i < body; ++i)
    require(c.step() == StepResult::Executed && !c.fault, "scalar execution failed");
}

void test(Fixture& f) {
  // Keep one complete round outside the comparison on both machines so that
  // the actual interpreter supplies the back edge for try_joint_law.
  std::array<Record, N> reference{}, warm{};
  unsigned expected = 0;
  f.board->enable_quantum_x86(false);
  f.setup(guest, 1 + first, stride, false);
  for (unsigned j = 0; j < N; ++j) {
    auto& c = *f.cpu[j];
    require(!c.quantum_x86_enabled(), "reference must use the original ALU");
    step_round(c);
    warm[j] = f.record(j);
    require(c.eip == head && c.regs[Cpu::ECX] == rounds(j), "warmup mismatch");
    for (unsigned r = 0; r < rounds(j); ++r) step_round(c);
    reference[j] = f.record(j);
    require(reference[j].rip == head + sizeof guest - 1 && !c.halted &&
            c.regs[Cpu::ECX] == 0 && c.eflags == 0x46 &&
            reference[j].steps == (rounds(j) + 1) * body, "reference did not exit");
    expected += rounds(j) * body;
  }
  f.setup(guest, 1 + first, stride, false);
  for (unsigned j = 0; j < N; ++j) {
    step_round(*f.cpu[j]);
    same(warm[j], f.record(j), j, "non-reproducible input");
  }
  f.board->enable_quantum_x86(true);
  const auto before = f.board->quantum_x86_totals();
  require(before.loop_steps == 0 && before.peak_qubits == 0, "unexpected work before test");
  const auto expired = Cpu::try_joint_law(f.cpu.data(), N, grant, Clock::now());
  require(expired.stop == Cpu::JointStop::Deadline && !expired.mask && !expired.steps &&
          !expired.projected && !expired.lanes, "expired joint transaction");
  for (unsigned j = 0; j < N; ++j) {
    same(warm[j], f.record(j), j, "expiration altered architecture");
    require(!f.cpu[j]->fault && f.cpu[j]->quantum_x86_enabled(), "expired lane state");
  }
  const auto after = f.board->quantum_x86_totals();
  require(after.loop_steps == before.loop_steps && after.peak_qubits == before.peak_qubits &&
          after.alu_calls == before.alu_calls && after.fallbacks == before.fallbacks &&
          after.alu_input_sites == before.alu_input_sites && after.phase_flips == before.phase_flips,
          "expired transaction reported completed work");

  const auto result = Cpu::try_joint_law(f.cpu.data(), N, grant, Clock::time_point::max());
  require(result.stop == Cpu::JointStop::None && result.mask == 0xffff &&
          result.lanes == N && !result.detached && result.steps == expected &&
          result.projected == expected - body * N && result.bsp == rounds(0) * body,
          "joint mask, budget or projected work mismatch");
  for (unsigned j = 0; j < N; ++j) {
    require(!f.cpu[j]->fault, "faulted lane");
    same(reference[j], f.record(j), j, "joint result differs from scalar reference");
  }
  const auto stats = f.board->quantum_x86_totals();
  require(stats.peak_qubits == width && stats.loop_steps == result.projected &&
          stats.fallbacks == before.fallbacks, "incorrect joint quantum counters");
  std::cout << "QUANTUM_X86_JOINT_PASS lanes=" << result.lanes
            << " destinations=" << destinations << " mask=" << result.mask
            << " peak_qubits=" << stats.peak_qubits << " steps=" << result.steps
            << " projected=" << result.projected << " canonical=" << result.steps - result.projected
            << " min_rounds=" << first << " max_rounds=" << rounds(N - 1)
            << " expired_unchanged=1 differences=0\n";
}
// The board, including its normal bus arbitration, chooses the batches.
// Do not invoke try_joint_law or set the counters from the harness here.
void dispatch(Fixture& f) {
  constexpr unsigned base=2049, variation=9;
  std::array<Record,N> ref{};
  U expected=0;
  f.board->enable_quantum_x86(false);
  f.setup(guest,base,variation,false);
  for(unsigned j=0;j<N;++j) {
    auto& c=*f.cpu[j];
    const unsigned count=base+variation*j;
    for(unsigned r=0;r<count;++r)step_round(c);
    c.step();
    require(c.halted && !c.fault,"reference HLT");
    ref[j]=f.record(j);
    require(ref[j].steps==body*count+1,"reference steps");
    expected+=ref[j].steps;
  }
  f.board->enable_quantum_x86(true);
  f.setup(guest,base,variation,false);
  for(unsigned j=0;j<N;++j)step_round(*f.cpu[j]);
  const auto stats=f.board->threaded_smp_stats();
  const auto q=f.board->quantum_x86_totals();
  const auto initial=f.board->total_processor_steps();
  f.finish();
  for(unsigned j=0;j<N;++j)same(ref[j],f.record(j),j,"C06 dispatch");
  const auto t=f.board->threaded_smp_stats();
  const auto s=f.board->quantum_x86_totals();
  const auto via_board=f.board->total_processor_steps()-initial;
  require(via_board+N*body==expected && t.over_budget_steps==stats.over_budget_steps,
          "C06 retirement budget");
  require(t.joint_full>stats.joint_full && s.joint_graphs>q.joint_graphs &&
          s.loop_steps>q.loop_steps && s.loop_steps-q.loop_steps<=via_board &&
          s.peak_qubits==width && s.fallbacks==q.fallbacks,"C06 coverage");
  std::cout<<"QUANTUM_X86_C06_PASS hosts=4 lanes=16 peak_qubits="<<s.peak_qubits
           <<" steps="<<expected<<" warmup="<<N*body<<" board_steps="<<via_board
           <<" projected="<<s.loop_steps-q.loop_steps<<" full_groups="<<t.joint_full-stats.joint_full
           <<" joint_graphs="<<s.joint_graphs-q.joint_graphs<<" differences=0\n";
}
} // namespace quantum_joint

int main() {
  try {
    auto fixture = std::make_unique<joint_test::Fixture>(4);
    quantum_joint::test(*fixture);
    quantum_joint::dispatch(*fixture);
    return 0;
  } catch (const std::exception& e) {
    std::cerr << "QUANTUM_X86_JOINT_FAIL " << e.what() << '\n';
    return 1;
  }
}
