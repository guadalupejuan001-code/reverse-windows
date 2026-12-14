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

// A two-exit table loop. The second comparison uses a temporary rather
// than the index. Every grant is checked against the original guest code.
static void two_exits() {
  constexpr std::uint64_t dest = 0x60000;
  const std::vector<std::uint8_t> body{
    0x66,0x45,0x89,0x0c,0x42, 0x48,0x83,0xc0,0x01, 0x4c,0x39,0xd8,
    0x73,0x09, 0x49,0x8d,0x14,0x00, 0x48,0x39,0xfa, 0x72,0xe9};
  ether_laws::EarlyExit proof;
  const auto decoded = [&](const auto& bytes) {
    return ether_laws::decode_loop(bytes.data(), bytes.size(), code, &proof).whole;
  };
  check(!ether_laws::decode_loop(body.data(), body.size(),code).whole, "unbounded client accepted interior exit");
  check(decoded(body) && proof.stride == 1 && proof.branch == 3, "no interior proof");
  for (unsigned cc : {2U,3U,6U,7U}) {
    auto bytes = body;
    bytes[12] = 0x70 + cc;
    if (cc == 2 || cc == 6) bytes[7] = 0xe8;  // sub rax, imm8
    for (unsigned stride : {1U,2U,7U,63U}) {
      bytes[8] = stride;
      check(decoded(bytes), "unsigned stride proof missing");
      std::array<std::uint64_t,16> regs{};
      for (auto start : {std::uint64_t(0), std::uint64_t(512), UINT64_MAX - 5, UINT64_MAX}) {
        for (auto end : {std::uint64_t(0), std::uint64_t(1), std::uint64_t(512), UINT64_MAX - 3, UINT64_MAX}) {
          regs[0] = start; regs[11] = end;
          unsigned safe = 0;
          auto x = start;
          for (; safe < 73; ++safe) {
            const auto y = cc == 2 || cc == 6 ? x - stride : x + stride;
            if ((cc == 2 || cc == 6) ? y > x : y < x) break;
            if (cc == 2 ? y < end : cc == 3 ? y >= end : cc == 6 ? y <= end : y > end) break;
            x = y;
          }
          check(proof.limit(regs.data(),73) == safe,"wrap, stride or equality error");
        }
      }
    }
  }
  for (unsigned i : {0U,1U,2U,3U,4U}) {
    auto bad = body;
    if (i == 0) bad[12] = 0x7d;     // signed comparison
    if (i == 1) bad[8] = 0;         // no progress
    if (i == 2) bad[16] = 0x04;     // LEA rewrites RAX
    if (i == 3) { bad[14] = 0x4d; bad[16] = 0x1c; } // LEA rewrites R11
    if (i == 4) bad[5] = 0x40;      // 32-bit update
    check(!decoded(bad), "unsafe proof accepted");
  }

  PcMachine pc, reference;
  boot(pc); boot(reference);
  auto& c=pc.cpu; auto& ref=reference.cpu;
  c.set_law_composer(true);
  c.set_evolution_law(true);
  std::array<std::uint8_t,8192> seed, a, b;
  for (unsigned i=0;i<seed.size();++i) seed[i]=std::uint8_t(i*31+7);
  std::uint64_t projected = 0, lane_bytes = 0;
  for (unsigned t=0;t<128;++t) {
    const bool lane = t & 1;
    const unsigned bound1 = 12 + (t*29)%213;
    const unsigned bound2 = t%8 == 0 ? bound1 : 12 + (t*47)%213;
    const unsigned grant = t%11 == 0 ? 19 : 97 + (t*127)%2100;
    const unsigned offset = t%5 == 0 ? 4056 : 0;
    for (auto* cpu : {&c,&ref}) {
      enter(*cpu,body);
      cpu->memory.write_block(dest,seed.data(),seed.size());
      cpu->regs[0]=0; cpu->regs[7]=17+bound2; cpu->regs[8]=17;
      cpu->regs[9]=0x98ab4587U+t; cpu->regs[10]=dest+offset; cpu->regs[11]=bound1;
      for (unsigned i=0;i<7;++i) one(*cpu);
    }
    if (lane) check(c.memory.promote_lane_page(dest),"could not prepare lane");
    const auto before = c.instructions;
    unsigned ran;
    if (lane) {
      Cpu::RamLane own(c);
      ran = c.try_memory_law_batch(grant);
    } else ran = c.try_memory_law_batch(grant);
    check(ran == c.instructions-before && ran <= grant && ran%7 == 0,"invalid grant");
    if (grant < 28) check(!ran,"projected short grant");
    else {
      check(ran >= 28 && ran/7 < bound1-1 && ran/7 <= bound2-1,"missed boundary");
      projected += ran-7;
      if (lane) {
        lane_bytes += 2*(ran/7-1);
        check(offset+2*c.regs[0] <= 4096,"lane crossed page");
      }
    }
    for (unsigned i=0;i<ran;++i) one(ref);
    same(c,ref);
    for (unsigned n=0;c.eip != code+body.size() && n<2048;++n) {one(c); one(ref);}
    check(c.eip == code+body.size() && c.regs[0] == std::min(bound1,bound2),"wrong final exit");
    same(c,ref);
    c.memory.read_block(dest,a.data(),a.size()); ref.memory.read_block(dest,b.data(),b.size());
    check(a == b,"fill differs or overran destination");
  }
  check(c.laplace_dispatch_stats().dual_limit_steps == projected && projected &&
        c.laplace_dispatch_stats().projected_law_steps == projected, "projected steps include tail");
  check(c.laplace_dispatch_stats().lane_fill_bytes == lane_bytes && lane_bytes,"lane bytes");
  enter(c,body); c.regs[0]=0; c.regs[7]=512; c.regs[11]=128;
  for (unsigned i=0;i<7;++i) one(c);
  const auto reject = [&] {
    const auto reg = c.regs; const auto before = c.instructions;
    c.memory.read_block(dest,a.data(),a.size());
    check(c.try_memory_law_batch(1000)==0 && c.instructions==before && c.regs==reg && c.eip==code,"unsafe retirement");
    c.memory.read_block(dest,b.data(),b.size()); check(a==b,"declined batch touched memory");
  };
  c.regs[11]=2; reject();  // same code, next round exits early
  c.regs[11]=128; c.set_laplace_cycle_mode(Mode::Observe); reject();
  c.set_laplace_cycle_mode(Mode::Act);
  c.write8(code+12,0x7d); reject();  // changed to signed JGE at same address
  std::cout << "LAPLACE_DUAL_PASS streams=128 projected=" << projected << " lane_bytes=" << lane_bytes << "\n";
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
    policy(); exact(); two_exits(); bench();
    std::cout << "LAPLACE_DISPATCH_PASS checks=" << checks << " streams=4096 counters=598\n";
    return 0;
  } catch(const std::exception& e) {
    std::cerr << "LAPLACE_DISPATCH_FAIL checks=" << checks << " " << e.what() << "\n";
    return 1;
  }
}
