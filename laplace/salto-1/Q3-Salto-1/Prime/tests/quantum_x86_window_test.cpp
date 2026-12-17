// Guest VM differential test. One real backedge precedes the grant. Check the
// exact prefix at handoff, then finish both machines instruction by instruction.
#include "pc_machine.hpp"
#include <chrono>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <vector>

namespace {
using cosmic_pc::Cpu;
using cosmic_pc::PcMachine;
using cosmic_pc::StepResult;
using U = std::uint64_t;
using Byte = std::uint8_t;
using Bytes = std::vector<Byte>;
constexpr U ip = 0x40000, data = 0x50000, src = 0x50123, dst = 0x54086;
constexpr unsigned page = cosmic_pc::MemoryFabric::kPageSize;
constexpr Byte pattern[] = {0x70,0x91,0xff,0x00,0xae,0x03,0xe4,0xd5};
static_assert(page == 4096);

enum class Op { Copy, CopyR12, Fill, WrongTemp };
enum class Mode { Normal, Off, User, Oracle, Trace, Expired, Repeating, Near };
struct Case {
  const char* name;
  Op op;
  unsigned remaining, window;  // Complete rounds after warmup, expected grant via ByteWindow.
  Mode mode = Mode::Normal;
  U from = src, to = dst, index = 17;
  Byte fill = 0;
  unsigned grant = 0;          // Zero requests more than the remaining work.
};

void check(bool ok, const char* why) {
  if (!ok) throw std::runtime_error(why);
}

Bytes program(const Case& test) {
  Bytes code;
  if (test.op == Op::Fill)
    code = {0xc6,0x04,0x0b,test.fill, 0x48,0x83,0xc1,1, 0x4c,0x39,0xe9, 0x72,0xf3};
  else if (test.op == Op::CopyR12)
    code = {0x44,0x0f,0xb6,0x24,0x0f, 0x44,0x88,0x24,0x0e,
            0x48,0x83,0xc1,1, 0x4c,0x39,0xd1, 0x72,0xee};
  else {
    code = {0x41,0x0f,0xb6,0x34,0x0b, 0x40,0x88,0x34,0x0b,
            0x48,0x83,0xc1,1, 0x48,0x39,0xf9, 0x72,0xee};
    if (test.op == Op::WrongTemp) code[7] = 0x04; // Store AL instead of SIL.
  }
  if (test.mode == Mode::Near) {
    const auto rel = Byte(256 - code.size() - 4);
    code.resize(code.size() - 2);
    code.insert(code.end(), {0x0f,0x82,rel,0xff,0xff,0xff});
  }
  return code;
}

void step(Cpu& c, unsigned count) {
  for (unsigned i=0; i<count; ++i)
    check(c.step()==StepResult::Executed && !c.fault && !c.halted, "scalar instruction failed");
}

void boot(PcMachine& m, const Case& t, const Bytes& code, const Bytes& initial) {
  auto& c = m.cpu;
  c.enable_quantum_x86(false);
  c.memory.configure_seeded_field(0, 1U<<20, true);
  m.boot_long_mode_demo();
  m.run(4000);
  check(c.is_long_mode() && c.halted && !c.fault, "long-mode startup");
  c.halted = false;
  c.use_windows_x64_profile();
  m.enable_boot_acceleration();
  c.enable_page_translation_cache();
  c.enable_ether_arm64_blocks(false);
  c.set_law_composer(true);
  c.set_composer_first(true);
  c.enable_laplace_circuit(true);
  c.set_laplace_cycle_mode(Cpu::LaplaceCycleMode::Act);
  c.set_memory_law_examine_pace(0);
  c.memory.write_block(ip, code.data(), code.size());
  c.memory.write_block(data, initial.data(), initial.size());
  if (t.mode==Mode::Repeating) {
    // The source starts mid-pattern. Its phase must survive transfer to
    // a destination whose low address bits differ.
    const auto rule = cosmic_pc::quantum_x86::Rule::pattern(pattern,sizeof pattern,page);
    check(c.memory.assign_ram(data,rule), "cannot seed repeating source");
  }
  // The oracle observes ring 3 only. Enter through a real IRETQ and run
  // the identical user-mode case without hooks as a positive control.
  if (t.mode==Mode::Oracle || t.mode==Mode::User) {
    c.write64(0x1000,0x2007);
    c.write64(0x2000,0x3007);
    c.write64(0x3000,0x87);
    c.gdtr = {0x2f,0x14000};
    c.write64(0x14018,0x00af9b000000ffffULL);
    c.write64(0x14020,0x00affb000000ffffULL);
    c.write64(0x14028,0x00cff3000000ffffULL);
    constexpr Byte enter[] = {
        0x6a,0x2b,0x68,0,0,0x1a,0,0x6a,2,0x6a,0x23,0x68,0,0,4,0,0x48,0xcf};
    c.memory.write_block(0xa000,enter,sizeof enter);
    c.eip = 0xa000;
    c.regs[Cpu::ESP] = 0x18000;
    step(c,6);
    check(c.cpl()==3 && c.eip==ip, "IRETQ");
  }
  c.eip = ip;
  c.eflags = 2 | Cpu::OF | Cpu::CF | Cpu::AF;
  auto& r = c.regs;
  const U stop = t.index + t.remaining + 1;
  r[Cpu::EAX] = 0xabcdef0123456789ULL;
  r[Cpu::ECX] = t.index;
  r[Cpu::ESI] = r[Cpu::R12] = ~U(0);
  if (t.op==Op::CopyR12) {
    r[Cpu::EDI] = t.from - t.index;
    r[Cpu::ESI] = t.to - t.index;
    r[Cpu::R10] = stop;
  } else {
    r[Cpu::R11] = t.from - t.index;
    r[Cpu::EBX] = t.to - t.index;
    r[t.op==Op::Fill ? Cpu::R13 : Cpu::EDI] = stop;
  }
}

void compare(const Cpu& ref, const Cpu& q, const Bytes& expected) {
  check(!ref.halted && !q.halted && !ref.fault && !q.fault && ref.eip==q.eip &&
        ref.regs==q.regs && ref.eflags==q.eflags && ref.instructions==q.instructions &&
        ref.clock_cycles()==q.clock_cycles(), "registers, flags, RIP or retirement differ");
  Bytes actual(expected.size());
  for (const Cpu* c : {&ref,&q}) {
    c->memory.read_block(data,actual.data(),actual.size());
    check(actual==expected, "memory or guard bytes differ");
  }
}

void run(const Case& t) {
  const bool copy = t.op!=Op::Fill;
  const unsigned cost = copy ? 5 : 4, left = t.remaining*cost;
  const auto code = program(t);
  Bytes expected(8*page);
  for (unsigned i=0; i<expected.size(); ++i)
    expected[i] = Byte(0x55 + 37*i + (i>>8)*13 + i*i);
  auto a = std::make_unique<PcMachine>(4U<<20), b = std::make_unique<PcMachine>(4U<<20);
  boot(*a,t,code,expected);
  boot(*b,t,code,expected);
  if (t.mode==Mode::Repeating)
    for (unsigned i=0; i<page; ++i) expected[i] = pattern[i%sizeof pattern];
  auto& ref = a->cpu;
  auto& q = b->cpu;
  step(ref,cost);
  step(q,cost);
  q.enable_quantum_x86(t.mode!=Mode::Off);
  check(q.eip==ip && q.memory_law_candidate(false), "missing initial backedge");

  unsigned entered=0, exited=0, traced=0;
  if (t.mode==Mode::Oracle) {
    q.oracle_before_step = [&](Cpu&) { ++entered; };
    q.oracle_after_step = [&](Cpu&) { ++exited; };
  }
  if (t.mode==Mode::Trace) q.step_trace_hook = [&](const Cpu::StepTrace&) { ++traced; };
  const auto before = q.quantum_x86_stats();
  const auto evo = q.evolution_stats();
  const U projected = q.laplace_dispatch_stats().projected_law_steps;
  const U start = q.instructions;
  const unsigned grant = t.grant ? t.grant : left+87;
  const unsigned n = t.mode==Mode::Expired
      ? q.try_memory_law_batch(grant,nullptr,std::chrono::steady_clock::now()-std::chrono::seconds(1))
      : q.try_memory_law_batch(grant);

  check(n<=grant && n<=left && n%cost==0 && q.instructions==start+n, "grant or retirement");
  if (t.mode==Mode::Oracle || t.mode==Mode::Trace || t.mode==Mode::Expired)
    check(!n && !entered && !exited && !traced, "observation or time boundary skipped");
  step(ref,n);

  // Sequential writes also model forward overlap, where memmove would be wrong.
  unsigned written = 0;
  auto verify = [&](unsigned total) {
    for (; written<total; ++written)
      expected.at(t.to-data+written) = !copy ? t.fill : t.op==Op::WrongTemp
          ? Byte(0x89) : expected.at(t.from-data+written);
    compare(ref,q,expected);
    check(q.regs[Cpu::ECX]==t.index+total &&
          q.eip==(total==t.remaining+1 ? ip+code.size() : ip), "wrong branch or loop bound");
  };
  verify(1+n/cost);

  const auto work = q.quantum_x86_stats();
  const auto& after = q.evolution_stats();
  const unsigned bytes = t.window ? t.window-1 : 0, steps = bytes*cost;
  check(work.window_batches-before.window_batches==unsigned(t.window!=0) &&
        work.window_steps-before.window_steps==steps &&
        work.window_copy_bytes-before.window_copy_bytes==(copy ? bytes : 0) &&
        work.window_fill_bytes-before.window_fill_bytes==(copy ? 0 : bytes), "window accounting");
  if (t.window) {
    check(n==t.window*cost && after.memory_batches-evo.memory_batches==1 &&
          after.memory_regions-evo.memory_regions==1 && after.memory_steps-evo.memory_steps==steps &&
          after.memory_copy_bytes-evo.memory_copy_bytes==(copy ? bytes : 0) &&
          after.memory_fill_bytes-evo.memory_fill_bytes==(copy ? 0 : bytes) &&
          q.laplace_dispatch_stats().projected_law_steps-projected==steps &&
          work.loop_steps==before.loop_steps, "duplicate projection or canonical tail");
    if (t.mode==Mode::Repeating || (!copy && bytes>=64))
      check(work.qrams==before.qrams+1 && work.peak_rule_qubits>=8ULL*bytes,
            "missing compact RAM rule");
  }
  step(ref,left-n);
  step(q,left-n);
  verify(t.remaining+1);
  check(entered==(t.mode==Mode::Oracle ? left : 0) && exited==entered &&
        traced==(t.mode==Mode::Trace ? left : 0), "missing scalar observations");
}
} // namespace

int main() {
  const Case tests[] = {
    {"copy SIL",Op::Copy,257,257},
    {"copy R12B",Op::CopyR12,101,101},
    {"zero",Op::Fill,255,255},
    {"fill FF",Op::Fill,64,64,Mode::Normal,src,dst,0,0xff},
    {"fill AD",Op::Fill,1023,1023,Mode::Normal,src,dst,9,0xad},
    {"repeating source",Op::CopyR12,129,129,Mode::Repeating},
    {"near JB",Op::Copy,93,93,Mode::Near},
    {"seven left",Op::Fill,7,0},
    {"eight left",Op::CopyR12,8,8},
    {"grant below eight",Op::Copy,53,0,Mode::Normal,src,dst,0,0,39},
    {"grant eight",Op::Fill,52,8,Mode::Normal,src,dst,1,0x80,32},
    {"partial grant",Op::Copy,82,15,Mode::Normal,src,dst,2,0,79},
    {"source edge",Op::Copy,48,16,Mode::Normal,0x50fef},
    {"destination edge",Op::CopyR12,48,24,Mode::Normal,src,0x54fe7},
    {"short page",Op::Fill,48,0,Mode::Normal,src,0x54ff8},
    {"full page",Op::Fill,4097,4096,Mode::Normal,src,0x54fff,0,0x78},
    {"forward overlap",Op::Copy,137,0,Mode::Normal,src,src+3},
    {"backward overlap",Op::CopyR12,137,0,Mode::Normal,src,src-1},
    {"alias",Op::Copy,32,0,Mode::Normal,src,src},
    {"adjacent",Op::Copy,76,76,Mode::Normal,src,src+76},
    {"wrong temporary",Op::WrongTemp,45,0},
    {"disabled",Op::CopyR12,95,0,Mode::Off},
    {"user",Op::Copy,36,36,Mode::User},
    {"oracle",Op::Copy,36,0,Mode::Oracle},
    {"trace",Op::Fill,35,0,Mode::Trace},
    {"expired",Op::CopyR12,49,0,Mode::Expired},
  };
  unsigned failed=0, windows=0, steps=0;
  for (const auto& t : tests) {
    try { run(t); }
    catch (const std::exception& e) {
      ++failed;
      std::cerr << "WINDOW_FAIL " << t.name << " " << e.what() << '\n';
    }
    windows += t.window!=0;
    steps += (t.remaining+1)*(t.op==Op::Fill ? 4 : 5);
  }
  if (failed) return 1;
  std::cout << "QUANTUM_X86_WINDOW_PASS cases=" << std::size(tests)
            << " windows=" << windows << " guest_steps=" << steps << " differences=0\n";
}
