// The same checks run on native ARM64 and x86-64 with or without NDEBUG.
#include "pc_machine.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <iostream>
#include <random>
#include <stdexcept>
#include <vector>

using namespace cosmic_pc;
using G = LaplaceGovernor;
using D = LaplaceDispatch;
using Mode = Cpu::LaplaceCycleMode;
using Clock = std::chrono::steady_clock;
static unsigned checks;
static void check(bool ok, const char* why) {
  ++checks;
  if (!ok) throw std::runtime_error(why);
}
static void reuse() {
  using Memo = LaplaceResults;
  using V = Memo::Bytes;
  D d;
  auto& memo = d.governor.results;
  const Memo::Key k{0x5000,0x7000,2,1024};
  V in(256,7), out(k.size,9);
  auto first = memo.lookup(k,in);
  check(!first.bytes && !first.admit && !memo.allocated(),"retained a one-off input");
  check(memo.lookup(k,in).admit, "failed admission");
  memo.remember(k,V(in),V(out));
  const auto result = memo.lookup(k,in);
  check(result.bytes && *result.bytes == out && !result.admit,"missing exact match");
  for (unsigned i = 0; i < in.size(); ++i) {
    in[i] ^= 1;
    check(!memo.lookup(k,in).bytes, "changed byte used old output");
    in[i] ^= 1;
  }
  for (auto other : std::array<Memo::Key,4>{{{1,k.target,2,1024}, {k.root,2,2,1024},
                                             {k.root,k.target,3,1024}, {k.root,k.target,2,512}}})
    check(!memo.lookup(other,in).bytes, "reused across a different call");
  auto large = k;
  large.size = Memo::capacity;
  check(!memo.lookup(large,in).admit, "oversize admission");
  large.size = 65536;
  for (unsigned i = 0; i < 256; ++i) {
    memo.remember(large,V(1024,std::uint8_t(i)),V(large.size,std::uint8_t(i)));
    check(memo.allocated() <= Memo::capacity, "memo exceeded limit");
  }
  check(!memo.lookup(k,in).bytes, "old entry not evicted");
  d.clear_hints();
  check(!memo.allocated() && !memo.lookup(large,V(1024,255)).bytes, "reset did not clear");
  std::cout << "LAPLACE_REUSE_PASS changes=256 boundaries=4 insertions=256 limit_bytes=" << Memo::capacity << "\n";
}

static void feedback() {
  D d;
  auto& t = d.stats.control;
  auto& g = d.governor;
  unsigned calls = 0;
  for (unsigned i = 0; i < 512; ++i)
    g.offer<G::Copy>(t, 91, 64, [&] { ++calls; return 0U; });
  check(calls < 45 && calls >= 32 && t.work[G::Copy].deferred + calls == 512, "site retry");
  check(g.offer<G::Copy>(t, 91, 128, [] { return 4U; }) == 4, "larger grant");
  for (unsigned i = 0; i < 256; ++i) {
    auto miss = [] { return 0U; };
    g.offer<G::Rep>(t, 9, 128, miss);
    g.offer<G::Zero>(t, 9, 128, miss);
    g.offer<G::NativeBlock>(t, 9, 128, miss);
    g.offer<G::CiRow>(t, 9, 128, miss);
    g.offer<G::Counted>(t, 9, 128, miss);
    g.offer<G::Copy>(t, 9, 31, miss);
  }
  for (auto k : {G::Rep,G::Zero,G::NativeBlock,G::CiRow,G::Counted})
    check(t.work[k].attempts == 256 && !t.work[k].deferred, "mandatory operator cooled");
  check(t.work[G::Copy].attempts == calls + 257, "short grant cooled");

  for (unsigned i = 0; i < 1024; ++i) {
    d.run(D::key(i, 11, 3, 0x75, 7, D::Lane, 256), D::Lane, D::bit(D::Registers), true,
          [](auto) { return 0U; }, D::now);
  }
  check(t.cold_skips > 800 && t.probes != 0, "cold class did not yield");
  bool recovered = false;
  for (unsigned i = 0; i < 8; ++i)
    recovered |= d.run(i+1, D::Lane, D::bit(D::Registers), true,
        [](auto) { return 9U; }, D::now).steps == 9;
  check(recovered && t.recovered == 1, "lost new register opportunities");
  for (unsigned i = 0; i < 8; ++i) g.lane_result(t, 16, true);
  check(g.bus_limit(t, 7) == 7 && g.bus_limit(t, 64) == 32 &&
        g.bus_limit(t, 64) == 64, "bus pressure or decay");
  for (unsigned i = 0; i < 8; ++i) g.lane_result(t, 0, true);
  check(g.bus_limit(t, 512) == 512, "unproductive lane favored");
  for (unsigned i = 0; i < 3; ++i) {
    g.io_result(t, 4, true);
    check(g.io_limit(t, 65536, 4) == (2048U >> i), "backlog response");
    check(g.io_limit(t, 13, 4) == 13 && !g.io_limit(t, 0, 1), "device deadline");
  }
  g.io_result(t, 0, true);
  check(g.io_limit(t, 10000, 1) == 10000 && t.io_stalls == 1, "stalled CQ");
  g.io_result(t, 4, false);
  check(g.io_limit(t, 10000, 1) == 10000, "queue drained");
  g.io_result(t, 3, true);
  d.clear_hints();
  check(g.io_limit(t, 10000, 1) == 10000 && t.io_commands == 19, "reset or accounting");
  g.window_result(t, 5000000, 8000000, 16000);
  check(g.window_limit(t, 100000) == 100000, "reacted to a single preemption");
  g.window_result(t, 5000000, 8000000, 16000);
  check(g.window_limit(t, 100000) == 5000 && g.window_limit(t, 31) == 31, "window estimate");
  g.window_result(t, 5000000, 5000000, 9500);
  check(g.window_limit(t, 100000) == 100000 && t.split_windows == 1, "window recovery");
  D::Stats total;
  total.add(d.stats); total.add(d.stats);
  check(total.control.io_commands == 38 && total.control.cold_skips == 2*t.cold_skips, "aggregation");
  std::cout << "LAPLACE_FEEDBACK_PASS cold_skips=" << t.cold_skips << " probes=" << t.probes
            << " copy_deferred=" << t.work[G::Copy].deferred << " io_limits=" << t.io_limits << "\n";
}

static constexpr std::uint64_t base = 0xa000;
static void boot(PcMachine& pc, bool native = false) {
  pc.boot_long_mode_demo();
  pc.run(4000);
  auto& c = pc.cpu;
  check(c.is_long_mode() && c.halted && !c.fault, "boot");
  c.halted = false;
  c.enable_page_translation_cache();
  c.cr4 |= 0x200;
  c.cr0 &= ~std::uint64_t(12);
  if (native && Cpu::ether_arm64_host()) c.enable_ether_arm64_blocks();
  c.set_laplace_cycle_mode(Mode::Act);
  pc.enable_boot_acceleration();
}
using Bytes = std::vector<std::uint8_t>;
static void load(Cpu& c, const Bytes& bytes) {
  c.memory.write_block(base, bytes.data(), bytes.size());
  c.eip = base;
  c.eflags = 0x803;
  c.halted = false;
}
static void step(Cpu& c) { check(c.step() == StepResult::Executed, "scalar fault"); }
static unsigned pack(Cpu& c, unsigned grant) {
  Cpu::RamLane lane(c);
  return c.try_directed_batch(D::Lane, grant, false, true, false, false, false, nullptr,
                              Clock::time_point::max()).steps;
}
static void simd() {
  using F = retirement::Family;
  for (unsigned tail : {0xfaU,0xfbU}) {
    check(retirement::classify(15, 30, tail, 256, false, 0xf3) == F::Registers, "landing pad");
    check(retirement::classify(15, 30, tail) == F::Unknown, "missing prefix");
  }
  check(retirement::classify(15,30,0xfc,256,false,0xf3) == F::Unknown, "foreign form");
  PcMachine pc, ref;
  boot(pc); boot(ref);
  auto& c = pc.cpu; auto& r = ref.cpu;
  std::mt19937 random(128);
  unsigned forms = 0, streams = 0;
  constexpr unsigned ops[] = {
    0x10,0x11,0x28,0x29,0x54,0x55,0x56,0x57,
    0x60,0x61,0x62,0x63,0x67,0x68,0x69,0x6a,0x6b,0x6c,0x6d,
    0xd1,0xd2,0xd3,0xd5,0xd8,0xd9,0xda,0xdc,0xdd,0xde,
    0xe0,0xe1,0xe2,0xe3,0xe4,0xe5,0xe8,0xe9,0xea,0xec,0xed,0xee,
    0xf1,0xf2,0xf3,0xf4,0xf5,0xf6
  };
  for (auto op : ops) for (unsigned prefix = op < 0x60 ? 0 : 1; prefix <= 1; ++prefix) {
    ++forms;
    for (unsigned k = 0; k < 64; ++k) {
      Bytes b{0x66,0x0f,0x6f,0xc0};
      for (unsigned j = 0; j < 8; ++j) {
        if (prefix) b.push_back(0x66);
        if (random() & 1) b.push_back(0x40 | (random() & 15));
        b.insert(b.end(), {0x0f, std::uint8_t(op), std::uint8_t(0xc0 | (random() & 63))});
      }
      b.push_back(0xf4);
      for (auto& x : c.xmm) for (auto& byte : x) byte = random();
      r.xmm = c.xmm; r.regs = c.regs;
      load(c,b); load(r,b); step(c); step(r);
      const auto before = c.instructions;
      const auto grant = 2 + (k % 7);
      const auto count = pack(c, grant);
      check(count == grant && c.instructions == before+count, "SIMD grant");
      for (unsigned i = 0; i < count; ++i) step(r);
      check(c.regs == r.regs && c.eflags == r.eflags && c.xmm == r.xmm && c.eip == r.eip &&
            c.mxcsr == r.mxcsr && c.last_decoded_bytes() == r.last_decoded_bytes(), "SIMD state");
      ++streams;
    }
  }
  for (const Bytes& bad : std::vector<Bytes>{{0xf3,15,0x10,0xc0},{15,0xd5,0xc1},
                                             {0x66,15,0xd5,0x00},{0xf2,15,0x54,0xc0},{15,0x11,0x04}}) {
    Bytes b{0x66,15,0x6f,0xc0, 15,0x57,0xd1};
    b.insert(b.end(),bad.begin(),bad.end());
    load(c,b); step(c); const auto ip=c.eip, start=c.instructions; const auto x=c.xmm;
    check(!pack(c,8) && c.eip == ip && c.instructions == start && c.xmm == x, "unsafe prefix");
  }
  std::cout << "LAPLACE_SIMD_EXT_PASS opcodes=" << std::size(ops)
            << " forms=" << forms << " streams=" << streams
            << " extra=" << c.laplace_dispatch_stats().control.simd_extra << "\n";
}
static void bench() {
  PcMachine pc;
  boot(pc,true);
  auto& c = pc.cpu;
  const std::vector<std::uint8_t> body{
    0x66,0x0f,0x6f,0xc1, 0x66,0x0f,0x60,0xc2, 0x66,0x0f,0xd5,0xc1, 0x66,0x0f,0xe0,0xca,
    0x66,0x0f,0x57,0xc8, 0x66,0x0f,0x63,0xd1, 0x66,0x0f,0xde,0xc1, 0x66,0x0f,0x56,0xd0,
    0x48,0xff,0xc9,0x75,0xdb,0xf4};
  constexpr unsigned rounds=20000, expected=rounds*10;
  std::array<std::vector<std::uint64_t>,2> times;
  std::array<std::uint64_t,16> regs{};
  decltype(c.xmm) xmm{};
  cosmic_pc::BusMutex mutex;
  std::unique_lock<cosmic_pc::BusMutex> held(mutex);
  for (unsigned t=0;t<12;++t) {
    const bool on = ((t + t/2)%2) != 0;
    PcMachine::set_disabled_batches(on ? 0 : PcMachine::kOffPacked);
    load(c,body);
    c.regs.fill(0); c.regs[Cpu::ECX]=rounds;
    for (unsigned i=0;i<16;++i) for (unsigned j=0;j<16;++j) c.xmm[i][j] = (19*i+7*j) & 255;
    auto start=c.instructions;
    const auto then=D::now();
    for (unsigned i=0; i<expected/10000; ++i) pc.run(10000, Clock::time_point::max(),false,&held);
    const auto elapsed=D::now()-then;
    check(c.instructions == start+expected && !c.fault && c.eip == base+body.size()-1 && c.regs[Cpu::ECX]==0,
          "end-to-end budget");
    if (!t) {regs=c.regs;xmm=c.xmm;}
    else check(regs==c.regs && xmm==c.xmm, "end-to-end data");
    if (t>=2) times[on].push_back(elapsed);
  }
  PcMachine::set_disabled_batches(0);
  for (auto& v:times) std::sort(v.begin(),v.end());
  const auto& stats=c.laplace_dispatch_stats();
  std::uint64_t samples = 0;
  for (const auto& row : stats.scalar) samples += row.samples;
  check(samples > 0 && samples < expected, "scalar cost sampling");
  check(stats.routes[D::Packed].steps>0 && stats.decisions[D::Boot]>0,"boot dispatch missing");
  std::cout << "LAPLACE_SIMD_EXT_AB native=" << Cpu::ether_arm64_host() << " guest_steps=" << expected
            << " off_ns=" << times[0][2] << " on_ns=" << times[1][2]
            << " packed_total=" << stats.routes[D::Packed].steps << " trials=" << stats.trials
            << " cached_declines=" << stats.cached_declines << "\n";
}
int main() {
  try {
    reuse();
    feedback();
    simd();
    bench();
    std::cout << "LAPLACE_CONTROL_PASS checks=" << checks << "\n";
  } catch (const std::exception& e) {
    std::cerr << "LAPLACE_CONTROL_FAIL " << e.what() << "\n";
    return 1;
  }
}
