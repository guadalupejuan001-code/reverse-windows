// Run on both the host and native ARM64. All checks remain active with NDEBUG.
#include "pc_machine.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <iostream>
#include <random>
#include <stdexcept>
#include <vector>

using namespace cosmic_pc;
using D = LaplaceDispatch;
using Mode = Cpu::LaplaceCycleMode;
using Clock = std::chrono::steady_clock;
static unsigned checks;
static void check(bool ok, const char* why) { ++checks; if (!ok) throw std::runtime_error(why); }

static void policy() {
  D d;
  unsigned visits = 0, fast = 0;
  std::uint64_t ns = 0;
  const auto mask = D::bit(D::Native) | D::bit(D::Memory);
  const auto tag = D::key(0x4000, 0x2000, 0x23, 0x75, 11, D::Lane, 64);
  auto tick = [&] { return ns; };
  for (unsigned i = 0; i < 4096; ++i) {
    const auto expected = i < 2048 ? D::Native : D::Memory;
    auto result = d.run(tag, D::Lane, mask, true, [&](D::Route r) {
      ++visits;
      // Memory retires twice as much. Selection depends on ns per step.
      const unsigned count = r == D::Memory ? 64 : 32;
      ns += (r == expected ? 3 : 15) * count;
      return count;
    }, tick);
    check(visits == i + 1, "committed work replayed");
    if (i % 2048 >= 1536) fast += result.route == expected;
  }
  check(fast > 970 && d.stats.reranked && d.stats.trials, "did not adapt after a cost reversal");
  for (unsigned i = 0; i < 16; ++i)
    check(d.run(tag, D::Lane, mask, false, [](auto){ return 2; }, tick).route == D::Memory, "observe changed order");
  unsigned calls = 0;
  const auto another = D::key(0x4000, 0x3000, 0x23, 0x75, 11, D::Lane, 64);
  for (unsigned i = 0; i < 128; ++i)
    d.run(another, D::Lane, D::bit(D::Memory), true, [&](auto){ ++calls; return 0; }, tick);
  check(calls < 16 && calls > 5, "missing or unbounded retry");
  bool retry = false;
  for (unsigned i = 0; i < 64; ++i)
    retry |= d.run(another, D::Lane, D::bit(D::Memory), true, [](auto){ return 9; }, tick).steps == 9;
  check(retry, "a miss became permanent");
  for (unsigned i = 0; i < 20; ++i) {
    check(d.request_bus(tag, i), "short or interrupted bus request suppressed");
    d.finish_bus(tag, i + i % 2, i % 2 ? 128 : 8, false);
  }
  for (unsigned i = 0; i < 3; ++i) {
    check(d.request_bus(tag, i), "early handoff veto");
    d.finish_bus(tag, i, 64, false);
  }
  check(!d.request_bus(tag, 4) && d.request_bus(tag, 5), "handoff decay");
  d.accept_pending();
  d.scalar(2, 180, 0x8003, 0x3000, 0x23, 42);
  d.scalar(2, 1500, 0x8003, 0x3000, 0x23, 44);
  check(d.contains_slow(0x8000,0x8006,0x3000,0x23,48), "slow window not detected");
  check(!d.contains_slow(0x8000,0x8006,0x4000,0x23,48) &&
        !d.contains_slow(0x8000,0x8006,0x3000,0x33,48) &&
        !d.contains_slow(0x8000,0x8003,0x3000,0x23,48) &&
        !d.contains_slow(0x8000,0x8006,0x3000,0x23,4096), "stale slow window");
  d.note_decline(0x1234);
  d.clear_hints();
  check(!d.declined(0x1234) && d.request_bus(tag, 6), "hints survived reset");
}

constexpr std::uint64_t code = 0xa000;
static void boot(PcMachine& pc, bool native = false) {
  pc.boot_long_mode_demo();
  pc.run(4000);
  auto& c = pc.cpu;
  check(c.is_long_mode() && c.halted && !c.fault, "long mode boot failed");
  c.halted = false;
  c.enable_page_translation_cache();
  c.cr4 |= 0x200;
  c.cr0 &= ~std::uint64_t(12);
  if (native && Cpu::ether_arm64_host()) c.enable_ether_arm64_blocks();
  c.set_laplace_cycle_mode(Mode::Act);
  pc.enable_boot_acceleration();
}
static void enter(Cpu& c, const std::vector<std::uint8_t>& b, std::uint64_t where = code) {
  c.memory.write_block(where, b.data(), b.size());
  c.eip = where; c.eflags = 0x803; c.halted = false;
}
static void one(Cpu& c) { check(c.step() == StepResult::Executed, "guest instruction failed"); }
static void same(Cpu& a, Cpu& b) {
  check(a.regs == b.regs && a.xmm == b.xmm && a.eflags == b.eflags && a.eip == b.eip &&
        a.halted == b.halted && !a.fault && !b.fault && a.mxcsr == b.mxcsr &&
        a.last_decoded_bytes() == b.last_decoded_bytes(), "architectural difference");
}
static D::Result packed(Cpu& cpu, unsigned grant, Clock::time_point deadline = Clock::time_point::max()) {
  Cpu::RamLane lane(cpu);
  return cpu.try_directed_batch(D::Lane, grant, false, true, false, false, false, nullptr, deadline);
}

static void exact() {
  PcMachine a,b;
  boot(a); boot(b);
  auto& c = a.cpu; auto& ref = b.cpu;
  std::mt19937 rng(91581);
  constexpr unsigned ops[] = {0x6f,0x7f,0x74,0x75,0x76,0x64,0x65,0x66,0xef,0xdb,0xdf,0xeb,0xd7,
                              0xf8,0xf9,0xfa,0xfb,0xfc,0xfd,0xfe,0xd4};
  for (unsigned n = 0; n < 4096; ++n) {
    std::vector<std::uint8_t> bytes{0x66,0x0f,0x6f,0xc0};
    for (unsigned j = 0; j < 8; ++j) {
      const auto op = ops[rng() % std::size(ops)];
      bytes.push_back((op == 0x6f || op == 0x7f) && rng() % 2 ? 0xf3 : 0x66);
      if (rng() % 2) bytes.push_back(0x40 | (rng() & 15));
      bytes.push_back(0x0f); bytes.push_back(op); bytes.push_back(0xc0 | (rng() & 63));
    }
    bytes.push_back(0xf4);
    for (auto& x : c.xmm) for (auto& byte : x) byte = rng();
    for (auto& x : c.regs) x = (std::uint64_t(rng()) << 32) | rng();
    ref.regs = c.regs; ref.xmm = c.xmm;
    enter(c,bytes); enter(ref,bytes);
    one(c); one(ref);
    const auto before = c.instructions;
    const unsigned grant = 2 + n % 9;
    const auto r = packed(c, grant);
    check(r.steps == std::min(8U,grant) && c.instructions == before+r.steps, "wrong SIMD retirement");
    for (unsigned j = 0; j < r.steps; ++j) one(ref);
    same(c,ref);
  }
  const std::vector<std::uint8_t> bytes{0x66,0x0f,0x6f,0xc0, 0x66,0x0f,0x74,0xc1,
                                         0x66,0x0f,0xd7,0xc0, 0xf4};
  enter(c,bytes); one(c);
  auto before = c.instructions;
  check(!packed(c,1).steps && !packed(c,8,Clock::time_point{}).steps,"grant or deadline escaped");
  c.eflags |= Cpu::TF;
  check(!packed(c,8).steps,"TF bypass");
  c.eflags &= ~Cpu::TF;
  c.cr0 |= 8;
  check(!packed(c,8).steps,"task switch bypass");
  c.cr0 &= ~std::uint64_t(8);
  check(c.instructions == before && c.eip == code+4,"guard changed state");
  c.set_laplace_cycle_mode(Mode::Observe);
  check(!c.laplace_packed_candidate(), "observe accelerated new route");
  c.set_laplace_cycle_mode(Mode::Off);
  check(!c.laplace_packed_candidate(), "off accelerated new route");
  c.set_laplace_cycle_mode(Mode::Act);
  check(packed(c,8).steps == 2 && c.eip == code+12,"did not stop before HLT");
  enter(c,bytes); one(c);
  c.write8(code+11,0x00);  // memory operand at the old second slot
  before = c.instructions;
  check(packed(c,8).steps == 0 && c.instructions == before,"stale/memory code accepted");
  enter(c,bytes,0xaff8); one(c);
  check(!packed(c,8).steps,"batch crossed page");
  ref.xmm = c.xmm; ref.regs = c.regs;
  for (unsigned n = 2; n < 600; ++n) {
    const std::vector<std::uint8_t> loop{0x48,0x83,0xc0,0x07, 0x48,0xff,0xc9,0x75,0xf7,0xf4};
    for (auto* x : {&c, &ref}) {
      enter(*x,loop);
      x->regs[Cpu::EAX] = ~std::uint64_t(n);
      x->regs[Cpu::ECX] = n + 1;
      one(*x); one(*x); one(*x);
    }
    check(c.laplace_short_counter(), "register counter not recognized");
    const auto grant = 6 + n % 181;
    const auto start = c.instructions;
    D::Result r;
    {
      Cpu::RamLane lane(c);
      r = c.try_directed_batch(D::Lane,grant,true,false,false,false,false,nullptr,Clock::time_point::max());
    }
    check(r.steps == 3 * std::min(n,grant / 3) && r.steps == c.instructions - start,"counter grant");
    for (unsigned i = 0; i < r.steps; ++i) one(ref);
    same(c,ref);
  }
  check(c.laplace_dispatch_stats().extra_counters > 0,"no lane counters");
}

static void bench() {
  PcMachine pc;
  boot(pc,true);
  auto& c = pc.cpu;
  const std::vector<std::uint8_t> body{
    0x66,0x0f,0x6f,0xc1, 0x66,0x0f,0x74,0xc2, 0x66,0x0f,0xd7,0xc0, 0x66,0x0f,0xef,0xca,
    0x66,0x0f,0xfc,0xc8, 0x66,0x0f,0xf9,0xd1, 0x66,0x0f,0xeb,0xc1, 0x66,0x0f,0xdb,0xd0,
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
    enter(c,body);
    c.regs.fill(0); c.regs[Cpu::ECX]=rounds;
    for (unsigned i=0;i<16;++i) for (unsigned j=0;j<16;++j) c.xmm[i][j] = (19*i+7*j) & 255;
    auto start=c.instructions;
    const auto then=D::now();
    for (unsigned i=0; i<expected/10000; ++i) pc.run(10000, Clock::time_point::max(),false,&held);
    const auto elapsed=D::now()-then;
    check(c.instructions == start+expected && !c.fault && c.eip == code+body.size()-1 && c.regs[Cpu::ECX]==0,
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
  std::cout << "LAPLACE_PACKED_AB native=" << Cpu::ether_arm64_host() << " guest_steps=" << expected
            << " off_ns=" << times[0][2] << " on_ns=" << times[1][2]
            << " packed_total=" << stats.routes[D::Packed].steps << " trials=" << stats.trials
            << " cached_declines=" << stats.cached_declines << "\n";
}
int main() {
  try {
    policy(); exact(); bench();
    std::cout << "LAPLACE_DISPATCH_PASS checks=" << checks << " streams=4096 counters=598\n";
    return 0;
  } catch(const std::exception& e) {
    std::cerr << "LAPLACE_DISPATCH_FAIL checks=" << checks << " " << e.what() << "\n";
    return 1;
  }
}
