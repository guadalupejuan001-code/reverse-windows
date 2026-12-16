// Differential fuzzing of Laplace's 16 lanes (REVERSE Windows 132.15).
// Random x86-64 loops and random states on the 16 started vCPUs of the C06
// board. Every lane a joint path retires is replayed from its saved state by
// the Mundo X interpreter for exactly the same number of steps, and must end
// with the same registers, RIP, full RFLAGS, XMM, halt/fault state and the
// same RAM (all 4 MiB, page tables included). Lanes outside the mask must not
// change at all. Modes:
//   law       Cpu::try_joint_law (common RIP, common law, partitions)
//   frontier  Cpu::try_joint_frontier, register/read blocks, mixed RIPs
//   fill      Cpu::try_joint_frontier, MOVAPS/MOVNTDQ fills, random layouts
//   board     whole C06 board with Laplace on, against each vCPU run alone
// Usage: fuzz_lanes MODE SEED TRIALS
#define LAPLACE_BOARD_FIXTURE_ONLY
#include "laplace_lanes/board.cpp"

#include <sstream>
#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <map>

using namespace joint_test;

namespace {
constexpr U kRam = 4U << 20;
constexpr U kData = 0x12000;   // 16 x 256 bytes of readable data per lane

struct Full {
  std::array<U, 16> regs;
  U rip, flags, steps;
  bool halted, fault;
  std::array<std::array<B, 16>, 16> xmm;
  bool operator==(const Full& o) const {
    return regs == o.regs && rip == o.rip && flags == o.flags && steps == o.steps &&
           halted == o.halted && fault == o.fault && xmm == o.xmm;
  }
};

Full snap(Fixture& f, unsigned j) {
  const auto& c = *f.cpu[j];
  return {c.regs, c.eip, c.eflags, c.instructions, c.halted, bool(c.fault), c.xmm};
}
void restore(Fixture& f, unsigned j, const Full& s) {
  auto& c = *f.cpu[j];
  c.regs = s.regs; c.eip = s.rip; c.eflags = s.flags; c.halted = s.halted; c.xmm = s.xmm;
}
std::vector<B> ram(Fixture& f) {
  std::vector<B> bytes(kRam);
  f.pc.cpu.memory.read_block(0, bytes.data(), bytes.size());
  return bytes;
}
std::string hex(U v) { char b[32]; std::snprintf(b, sizeof b, "%llx", (unsigned long long)v); return b; }
std::string dump(const std::vector<B>& code) {
  std::string s;
  for (auto b : code) { char t[4]; std::snprintf(t, sizeof t, "%02x ", b); s += t; }
  return s;
}

// ---------------------------------------------------------------- generator
struct Gen {
  std::mt19937_64 r;
  bool simple = false;  // only forms the joint paths can express
  int force = -1;       // one instruction kind only (coverage probe)
  explicit Gen(U seed) : r(seed) {}
  unsigned below(unsigned n) { return unsigned(r() % n); }
  bool chance(unsigned percent) { return below(100) < percent; }
  // Any register but RSP (4), RCX (counter) and RDI (data base).
  unsigned reg() {
    static constexpr unsigned pool[] = {0, 2, 3, 5, 6, 8, 9, 10, 11, 12, 13, 14, 15};
    return pool[below(sizeof pool / sizeof *pool)];
  }
  unsigned width() { static constexpr unsigned w[] = {1, 2, 4, 8, 8, 4}; return w[below(6)]; }

  // Register-to-register ModRM with the right prefixes for this width.
  void rr(std::vector<B>& o, unsigned width, B op8, B op, unsigned rd, unsigned rs, bool twobyte = false,
          bool high_bytes = false) {
    if (width == 2) o.push_back(0x66);
    B rex = (width == 8 ? 8 : 0) | (rs >= 8 ? 4 : 0) | (rd >= 8 ? 1 : 0);
    // A byte register 4..7 without REX is AH..BH; with REX it is SPL..DIL.
    if (width == 1 && !high_bytes && ((rd & 7) >= 4 || (rs & 7) >= 4)) rex |= 0x40;
    if (high_bytes) rex = 0;
    if (rex) o.push_back(0x40 | rex);
    if (twobyte) o.push_back(0x0f);
    o.push_back(width == 1 ? op8 : op);
    o.push_back(B(0xc0 | ((rs & 7) << 3) | (rd & 7)));
  }
  void imm(std::vector<B>& o, unsigned bytes) {
    U v = r();
    if (chance(30)) v = below(8);
    if (chance(15)) v = ~U(below(8));
    for (unsigned i = 0; i < bytes; ++i) o.push_back(B(v >> (8 * i)));
  }
  void instruction(std::vector<B>& o, bool load_allowed, bool& loaded) {
    const auto w = width();
    const auto a = reg(), b = reg();
    static constexpr unsigned easy[] = {0, 1, 2, 3, 4, 5, 5, 6, 7, 9, 17, 20, 21, 23, 8, 15};
    switch (force >= 0 ? unsigned(force) : simple ? easy[below(sizeof easy / sizeof *easy)] : below(24)) {
      case 0: case 1: case 2: {  // ADD OR ADC SBB AND SUB XOR CMP r/m,r
        const B base = B(8 * below(8));
        rr(o, w, base, B(base + 1), a, b, false, w == 1 && chance(10));
        break;
      }
      case 3: rr(o, w, 0x84, 0x85, a, b); break;                       // TEST
      case 4: rr(o, w, 0x88, 0x89, a, b, false, w == 1 && chance(10)); break;  // MOV
      case 5: {  // group 1 immediate
        const unsigned n = below(8);
        if (w == 2) o.push_back(0x66);
        B rex = (w == 8 ? 8 : 0) | (a >= 8 ? 1 : 0);
        if (w == 1 && (a & 7) >= 4) rex |= 0x40;
        if (rex) o.push_back(0x40 | rex);
        const bool short_imm = w == 1 || chance(60);
        o.push_back(w == 1 ? 0x80 : short_imm ? 0x83 : 0x81);
        o.push_back(B(0xc0 | (n << 3) | (a & 7)));
        imm(o, short_imm ? 1 : (w == 2 ? 2 : 4));
        break;
      }
      case 6: {  // shifts and rotates
        static constexpr unsigned kinds[] = {0, 1, 2, 3, 4, 5, 7};
        const unsigned n = kinds[below(7)];
        if (w == 2) o.push_back(0x66);
        B rex = (w == 8 ? 8 : 0) | (a >= 8 ? 1 : 0);
        if (w == 1 && (a & 7) >= 4) rex |= 0x40;
        if (rex) o.push_back(0x40 | rex);
        const unsigned form = below(3);
        o.push_back(form == 0 ? (w == 1 ? 0xc0 : 0xc1) : form == 1 ? (w == 1 ? 0xd0 : 0xd1) : (w == 1 ? 0xd2 : 0xd3));
        o.push_back(B(0xc0 | (n << 3) | (a & 7)));
        if (!form) o.push_back(B(chance(20) ? below(80) : below(9)));
        break;
      }
      case 7: {  // NOT NEG INC DEC
        const unsigned n = below(4);
        if (w == 2) o.push_back(0x66);
        B rex = (w == 8 ? 8 : 0) | (a >= 8 ? 1 : 0);
        if (w == 1 && (a & 7) >= 4) rex |= 0x40;
        if (rex) o.push_back(0x40 | rex);
        if (n < 2) { o.push_back(w == 1 ? 0xf6 : 0xf7); o.push_back(B(0xc0 | ((2 + n) << 3) | (a & 7))); }
        else { o.push_back(w == 1 ? 0xfe : 0xff); o.push_back(B(0xc0 | ((n - 2) << 3) | (a & 7))); }
        break;
      }
      case 8: rr(o, w == 1 ? 4 : w, 0, 0xaf, b, a, true); break;  // IMUL r,r/m (operands swapped)
      case 9: {  // LEA r,[base+index*scale+disp]
        const unsigned ww = w == 1 ? 8 : w;
        if (ww == 2) o.push_back(0x66);
        const unsigned base = reg(), index = reg();
        if (chance(15)) {  // RIP-relative
          o.push_back(B(0x40 | (ww == 8 ? 8 : 0) | (a >= 8 ? 4 : 0)));
          o.push_back(0x8d); o.push_back(B(0x05 | ((a & 7) << 3))); imm(o, 4);
          break;
        }
        o.push_back(B(0x40 | (ww == 8 ? 8 : 0) | (a >= 8 ? 4 : 0) | (index >= 8 ? 2 : 0) | (base >= 8 ? 1 : 0)));
        o.push_back(0x8d);
        o.push_back(B(0x44 | ((a & 7) << 3)));
        o.push_back(B((below(4) << 6) | ((index & 7) << 3) | (base & 7)));
        o.push_back(B(r()));
        break;
      }
      case 10: {  // MOVZX MOVSX
        const B op = B(0xb6 + (chance(50) ? 8 : 0) + below(2));
        const unsigned dw = w < 4 ? 4 : w;
        B rex = (dw == 8 ? 8 : 0) | (a >= 8 ? 4 : 0) | (b >= 8 ? 1 : 0);
        if ((op & 1) == 0 && (b & 7) >= 4) rex |= 0x40;
        if (rex) o.push_back(0x40 | rex);
        o.push_back(0x0f); o.push_back(op); o.push_back(B(0xc0 | ((a & 7) << 3) | (b & 7)));
        break;
      }
      case 11: {  // MOVSXD
        o.push_back(B(0x48 | (a >= 8 ? 4 : 0) | (b >= 8 ? 1 : 0)));
        o.push_back(0x63); o.push_back(B(0xc0 | ((a & 7) << 3) | (b & 7)));
        break;
      }
      case 12: rr(o, w == 1 ? 4 : w, 0, B(0x40 + below(16)), b, a, true); break;  // CMOVcc
      case 13: {  // SETcc
        B rex = (a >= 8 ? 1 : 0);
        if ((a & 7) >= 4) rex |= 0x40;
        if (rex) o.push_back(0x40 | rex);
        o.push_back(0x0f); o.push_back(B(0x90 + below(16))); o.push_back(B(0xc0 | (a & 7)));
        break;
      }
      case 14: {  // BSWAP
        if (w == 8 || a >= 8) o.push_back(B(0x40 | (w == 8 ? 8 : 0) | (a >= 8 ? 1 : 0)));
        o.push_back(0x0f); o.push_back(B(0xc8 + (a & 7)));
        break;
      }
      case 15: rr(o, w, 0x86, 0x87, a, b); break;  // XCHG
      case 16: rr(o, w == 1 ? 4 : w, 0, B(0xa3 + 8 * below(4)), a, b, true); break;  // BT BTS BTR BTC
      case 17: {  // MOV r, imm
        if (w == 8 && chance(50)) {
          o.push_back(B(0x48 | (a >= 8 ? 1 : 0))); o.push_back(B(0xb8 + (a & 7))); imm(o, 8);
        } else {
          if (a >= 8) o.push_back(0x41);
          o.push_back(B(0xb8 + (a & 7))); imm(o, 4);
        }
        break;
      }
      case 18: o.push_back(0x48); o.push_back(chance(50) ? 0x98 : 0x99); break;  // CDQE CQO
      case 19: rr(o, w == 1 ? 4 : w, 0, B(0xbc + below(2)), b, a, true); break;  // BSF BSR
      case 20: case 21: {  // one load from the lane's data, aligned or not
        if (!load_allowed || (loaded && chance(80))) { o.push_back(0x90); break; }
        loaded = true;
        static constexpr B ops[] = {0x8b, 0x03, 0x2b, 0x23, 0x0b, 0x33, 0x3b, 0x39, 0x85, 0x13, 0x1b};
        const unsigned lw = w;
        const B op = B(ops[below(sizeof ops)] - (lw == 1 ? 1 : 0));  // byte forms: 8a 02 2a ...
        if (lw == 2) o.push_back(0x66);
        B rex = (lw == 8 ? 8 : 0) | (a >= 8 ? 4 : 0);
        if (lw == 1 && (a & 7) >= 4) rex |= 0x40;
        if (rex) o.push_back(0x40 | rex);
        o.push_back(op);
        o.push_back(B(0x47 | ((a & 7) << 3)));  // [rdi+disp8]
        o.push_back(B(chance(85) ? lw * below(16) : below(120)));
        break;
      }
      case 22: o.push_back(0x90); break;
      default: {  // ADD/SUB with an immediate on the accumulator, short forms
        if (w == 8) o.push_back(0x48);
        if (w == 2) o.push_back(0x66);
        o.push_back(B((w == 1 ? 0x04 : 0x05) + 8 * below(8)));
        imm(o, w == 1 ? 1 : w == 2 ? 2 : 4);
      }
    }
  }
  // A loop at head: body, counter, backedge to head, then HLT.
  std::vector<B> loop(bool load_allowed, unsigned max_body) {
    std::vector<B> o;
    bool loaded = false;
    const unsigned n = 1 + below(max_body);
    std::size_t exit_patch = SIZE_MAX;
    for (unsigned i = 0; i < n; ++i) {
      instruction(o, load_allowed, loaded);
      if (force < 0 && exit_patch == SIZE_MAX && chance(8)) {  // an early forward exit
        o.push_back(B(0x70 + below(16)));
        exit_patch = o.size();
        o.push_back(0);
      }
    }
    switch (below(5)) {
      case 0: o.insert(o.end(), {0x83, 0xe9, 0x01}); break;        // sub ecx,1
      case 1: o.insert(o.end(), {0x48, 0x83, 0xe9, 0x01}); break;  // sub rcx,1
      case 2: o.insert(o.end(), {0xff, 0xc9}); break;              // dec ecx
      case 3: o.insert(o.end(), {0x48, 0xff, 0xc9}); break;        // dec rcx
      default: o.insert(o.end(), {0x83, 0xe9, 0x01}); break;
    }
    const int back = -int(o.size() + 2);
    if (back < -128) return {};
    o.push_back(0x75); o.push_back(B(back));
    if (exit_patch != SIZE_MAX) o[exit_patch] = B(o.size() - exit_patch - 1);
    o.push_back(0xf4);
    return o;
  }
};

unsigned failures = 0;
std::map<std::string, U> tally;
void fail(const std::string& what, const std::vector<B>& code, U seed, unsigned trial) {
  ++failures;
  if (failures <= 20)
    std::cerr << "DIFF " << what << " seed=" << seed << " trial=" << trial << " code: " << dump(code) << "\n";
}

// Random register state and lane data; one warm iteration back to head.
bool prepare(Fixture& f, Gen& g, const std::vector<B>& code, unsigned at, unsigned lanes_at_code,
             std::array<unsigned, N>& entry) {
  for (unsigned j = 0; j < N; ++j) {
    auto& c = *f.cpu[j];
    c.halted = false;
    c.eip = entry[j];
    for (auto& r : c.regs) r = g.chance(20) ? g.below(4) : g.r();
    c.regs[Cpu::ECX] = 2 + g.below(g.chance(20) ? 3000 : 40);
    c.regs[Cpu::EDI] = kData + 256 * j;
    c.regs[Cpu::ESP] = 0x7f000 - 0x1000 * j;
    c.eflags = 2 | (g.r() & 0x8d5);
    for (unsigned k = 0; k < 32; ++k) c.write64(kData + 256 * j + 8 * k, g.chance(10) ? g.below(3) : g.r());
    f.start[j] = c.instructions;
    // Run up to the backedge: the joint candidate needs the loop just taken.
    const auto saved = snap(f, j);
    bool back = false, ok = true;
    for (unsigned n = 0; n < 64 && !back && ok; ++n) {
      const auto before = c.eip;
      try {
        ok = c.step() == cosmic_pc::StepResult::Executed && !c.fault && !c.halted;
      } catch (...) { ok = false; }
      back = ok && c.eip == entry[j] && before != entry[j];
    }
    if (!back) { restore(f, j, saved); c.fault = {}; c.halted = true; ++tally["lane_parked"]; }
  }
  (void)code; (void)at; (void)lanes_at_code;
  return true;
}

// Replay one lane from its saved state for the steps it retired.
bool replay(Fixture& f, unsigned j, const Full& from, U steps) {
  restore(f, j, from);
  auto& c = *f.cpu[j];
  for (U k = 0; k < steps; ++k) {
    try {
      if (c.step() != cosmic_pc::StepResult::Executed) return false;
    } catch (...) { return false; }
    if (c.fault) return false;
  }
  return true;
}

void register_trial(Fixture& f, Gen& g, U seed, unsigned trial, bool frontier) {
  // Up to three programs at different addresses for the frontier.
  const unsigned programs = frontier ? 1 + g.below(3) : 1;
  std::array<std::vector<B>, 3> code;
  std::array<unsigned, N> entry{};
  for (unsigned p = 0; p < programs; ++p) {
    do code[p] = g.loop(true, frontier ? 4 : 7); while (code[p].empty());
    f.pc.cpu.memory.write_block(head + 256 * p, code[p].data(), code[p].size());
  }
  for (unsigned j = 0; j < N; ++j) entry[j] = head + 256 * (programs == 1 ? 0 : g.below(programs));
  if (!prepare(f, g, code[0], head, N, entry)) { ++tally["prepare_skipped"]; return; }
  std::array<Full, N> before;
  for (unsigned j = 0; j < N; ++j) { before[j] = snap(f, j); before[j].steps = f.cpu[j]->instructions; }
  const auto memory = ram(f);
  const unsigned budget = 8 + g.below(g.chance(30) ? 4096 : 200);
  const auto forever = Clock::time_point::max();
  // The board offers the lanes that are runnable; law lanes share one RIP.
  std::array<Cpu*, N> active{};
  unsigned width = 0;
  for (unsigned j = 0; j < N; ++j)
    if (!f.cpu[j]->halted && (frontier || f.cpu[j]->eip == head)) active[width++] = f.cpu[j];
  if (width < 2) { ++tally["too_few_lanes"]; return; }
  const auto answer = frontier ? Cpu::try_joint_frontier(active.data(), width, budget, forever)
                               : Cpu::try_joint_law(active.data(), width, budget, forever, g.chance(50));
  ++tally[std::string(frontier ? "frontier" : "law") + "_stop_" + std::to_string(unsigned(answer.stop))];
  if (!answer.steps) {
    for (unsigned j = 0; j < N; ++j)
      if (!(snap(f, j) == before[j])) fail("declined but changed lane " + std::to_string(j), code[0], seed, trial);
    if (ram(f) != memory) fail("declined but changed RAM", code[0], seed, trial);
    return;
  }
  ++tally[frontier ? "frontier_accepted" : "law_accepted"];
  tally[frontier ? "frontier_steps" : "law_steps"] += answer.steps;
  std::array<Full, N> after;
  U total = 0;
  for (unsigned j = 0; j < N; ++j) after[j] = snap(f, j);
  if (ram(f) != memory) fail("register path wrote RAM", code[0], seed, trial);
  for (unsigned j = 0; j < N; ++j) {
    const auto id = f.cpu[j]->apic_id();
    const U steps = after[j].steps - before[j].steps;
    total += steps;
    if (!(answer.mask & (1u << id))) {
      if (!(after[j] == before[j])) fail("lane outside the mask changed " + std::to_string(j), code[0], seed, trial);
      continue;
    }
    if (!steps) { fail("lane in the mask retired nothing " + std::to_string(j), code[0], seed, trial); continue; }
    if (steps > budget) fail("lane exceeded the budget " + std::to_string(j), code[0], seed, trial);
    if (!replay(f, j, before[j], steps)) { fail("scalar replay faulted lane " + std::to_string(j), code[0], seed, trial); continue; }
    auto scalar = snap(f, j);
    scalar.steps = f.cpu[j]->instructions - before[j].steps + before[j].steps;
    auto joint = after[j];
    if (!(scalar.regs == joint.regs) || scalar.rip != joint.rip || scalar.flags != joint.flags ||
        scalar.halted != joint.halted || scalar.xmm != joint.xmm) {
      std::string what = "state lane " + std::to_string(j) + " steps=" + std::to_string(steps);
      for (unsigned r = 0; r < 16; ++r)
        if (scalar.regs[r] != joint.regs[r]) what += " r" + std::to_string(r) + " joint=" + hex(joint.regs[r]) + " scalar=" + hex(scalar.regs[r]);
      if (scalar.rip != joint.rip) what += " rip joint=" + hex(joint.rip) + " scalar=" + hex(scalar.rip);
      if (scalar.flags != joint.flags) what += " flags joint=" + hex(joint.flags) + " scalar=" + hex(scalar.flags);
      fail(what, code[programs == 1 ? 0 : (joint.rip - head) / 256 < 3 ? (before[j].rip - head) / 256 : 0], seed, trial);
    }
    // Leave the lane in the joint state for the next trial's bookkeeping.
    restore(f, j, after[j]);
  }
  if (total != answer.steps) fail("step total " + std::to_string(total) + " != " + std::to_string(answer.steps), code[0], seed, trial);
}

// MOVAPS / MOVNTDQ fills with random layouts, patterns and counts.
constexpr B nt[] = {
   0x66,0x0f,0xe7,0x01, 0x66,0x0f,0xe7,0x49,0x10, 0x66,0x0f,0xe7,0x41,0x20, 0x66,0x0f,0xe7,0x41,0x30,
   0x48,0x03,0xc8, 0x66,0x0f,0xe7,0x41,0xc0, 0x66,0x0f,0xe7,0x41,0xd0,
   0x48,0xff,0xca, 0x66,0x0f,0xe7,0x41,0xe0, 0x66,0x0f,0xe7,0x41,0xf0, 0x75,0xd1,0x0f,0xae,0xf8,0xf4};
constexpr B ap[] = {0x0f,0x29,0x01,0x0f,0x29,0x41,0x10,0x48,0x81,0xc1,0x80,0,0,0,
   0x0f,0x29,0x41,0xa0,0x0f,0x29,0x41,0xb0,0x49,0xff,0xc9,0x0f,0x29,0x41,0xc0,
   0x0f,0x29,0x41,0xd0,0x0f,0x29,0x41,0xe0,0x0f,0x29,0x41,0xf0,0x75,0xd5,0x0f,0xae,0xf8,0xf4};

void fill_trial(Fixture& f, Gen& g, U seed, unsigned trial) {
  const unsigned kind = g.below(3);  // 0 MOVAPS, 1 MOVNTDQ, 2 mixed
  f.pc.cpu.memory.write_block(head, ap, sizeof ap);
  f.pc.cpu.memory.write_block(head + 128, nt, sizeof nt);
  std::array<unsigned, N> entry{};
  const U shared_pattern = g.r();
  // One or two lanes get an unusual destination; the rest are private.
  const unsigned odd_a = g.below(N), odd_b = g.chance(30) ? g.below(N) : N;
  for (unsigned j = 0; j < N; ++j) {
    auto& c = *f.cpu[j];
    const bool stream = kind == 2 ? g.chance(50) : kind == 1;
    entry[j] = head + (stream ? 128 : 0);
    c.halted = false; c.eip = entry[j]; c.eflags = 2 | (g.r() & 0x8d5);
    c.cr4 |= 0x200;
    for (auto& r : c.regs) r = g.r();
    const unsigned count = 1 + g.below(g.chance(20) ? 64 : 6);
    c.regs[Cpu::EAX] = g.chance(95) ? 128 : 64;
    c.regs[Cpu::EDX] = count; c.regs[Cpu::R9] = count;
    // Destinations: mostly private and 16-aligned, sometimes shared, crossing,
    // touching code, page tables, the end of the 2 MiB map, or misaligned.
    U dst = 0x30000 + 0x3000 * j + 16 * g.below(256);
    switch (j == odd_a || j == odd_b ? g.below(7) : 6) {
      case 0: dst = 0x30000 + 16 * g.below(256); break;            // may overlap lane 0
      case 1: dst = head - 16 * g.below(16); break;                // over the code
      case 2: dst = 0x1000 + 16 * g.below(256); break;             // page tables
      case 3: dst = 0x200000 - 16 * (1 + g.below(16)); break;      // end of the mapped 2 MiB
      case 4: dst += 1 + g.below(15); break;                        // misaligned
      case 5: dst = 0x30000 + 0x3000 * j + 4096 - 16 * (1 + g.below(8)); break;  // page edge
      default: break;
    }
    c.regs[Cpu::ECX] = dst;
    std::array<B, 16> x;
    const U low = g.chance(70) ? shared_pattern : g.r();
    for (unsigned k = 0; k < 8; ++k) x[k] = x[k + 8] = B(low >> (8 * k));
    if (g.chance(10)) x[15] ^= 1;                // halves differ
    if (g.chance(15)) for (auto& v : x) v = 0;   // zero
    c.xmm[0] = x; c.xmm[1] = x;
    if (stream && g.chance(10)) c.xmm[1][3] ^= 0x40;   // unequal sources
    f.start[j] = c.instructions;
  }
  // Bring each lane through one iteration (11 steps) back to its head. A
  // lane whose first iteration faults (misaligned, unmapped) is parked on HLT.
  for (unsigned j = 0; j < N; ++j) {
    auto& c = *f.cpu[j];
    const auto saved = snap(f, j);
    bool ok = true;
    for (unsigned n = 0; n < 11 && ok; ++n) {
      try {
        ok = c.step() == cosmic_pc::StepResult::Executed && !c.fault && !c.halted;
      } catch (...) { ok = false; }
    }
    if (!ok) {
      ++tally["fill_lane_parked"];
      restore(f, j, saved);
      c.fault = {};
      c.halted = true;
    }
    if (c.eip != entry[j] && !c.halted) {
      // The count ran out in the first iteration: the lane left the loop.
    }
  }
  std::array<Full, N> before;
  for (unsigned j = 0; j < N; ++j) { before[j] = snap(f, j); before[j].steps = f.cpu[j]->instructions; }
  const auto memory = ram(f);
  const unsigned budget = 11 + g.below(g.chance(30) ? 4096 : 300);
  std::array<Cpu*, N> active{};
  unsigned width = 0;
  for (unsigned j = 0; j < N; ++j)
    if (!f.cpu[j]->halted && f.cpu[j]->eip == entry[j]) active[width++] = f.cpu[j];
  if (width < 2) { ++tally["fill_too_few"]; return; }
  const auto answer = Cpu::try_joint_frontier(active.data(), width, budget, Clock::time_point::max());
  ++tally["fill_stop_" + std::to_string(unsigned(answer.stop))];
  std::vector<B> code(ap, ap + sizeof ap);
  if (!answer.steps) {
    for (unsigned j = 0; j < N; ++j)
      if (!(snap(f, j) == before[j])) fail("fill declined but changed lane " + std::to_string(j), code, seed, trial);
    if (ram(f) != memory) fail("fill declined but changed RAM", code, seed, trial);
    return;
  }
  ++tally["fill_accepted"];
  tally["fill_steps"] += answer.steps;
  std::array<Full, N> after;
  for (unsigned j = 0; j < N; ++j) after[j] = snap(f, j);
  const auto joint_ram = ram(f);
  // Scalar replay from the same RAM, lane after lane.
  f.pc.cpu.memory.write_block(0, memory.data(), memory.size());
  for (unsigned j = 0; j < N; ++j) {
    const auto id = f.cpu[j]->apic_id();
    const U steps = after[j].steps - before[j].steps;
    if (!(answer.mask & (1u << id))) {
      if (!(after[j] == before[j])) fail("fill lane outside the mask changed " + std::to_string(j), code, seed, trial);
      continue;
    }
    if (steps > budget) fail("fill lane exceeded the budget " + std::to_string(j), code, seed, trial);
    if (!replay(f, j, before[j], steps)) { fail("fill scalar replay faulted lane " + std::to_string(j), code, seed, trial); continue; }
    auto scalar = snap(f, j);
    if (!(scalar.regs == after[j].regs) || scalar.rip != after[j].rip || scalar.flags != after[j].flags || scalar.xmm != after[j].xmm) {
      std::string what = "fill state lane " + std::to_string(j);
      for (unsigned r = 0; r < 16; ++r)
        if (scalar.regs[r] != after[j].regs[r]) what += " r" + std::to_string(r) + " joint=" + hex(after[j].regs[r]) + " scalar=" + hex(scalar.regs[r]);
      if (scalar.flags != after[j].flags) what += " flags joint=" + hex(after[j].flags) + " scalar=" + hex(scalar.flags);
      if (scalar.rip != after[j].rip) what += " rip joint=" + hex(after[j].rip) + " scalar=" + hex(scalar.rip);
      fail(what, code, seed, trial);
    }
  }
  const auto scalar_ram = ram(f);
  if (scalar_ram != joint_ram) {
    U first = 0, count = 0;
    for (U i = 0; i < kRam; ++i) if (scalar_ram[i] != joint_ram[i]) { if (!count) first = i; ++count; }
    fail("fill RAM differs at " + hex(first) + " bytes=" + std::to_string(count) +
         " joint=" + hex(joint_ram[first]) + " scalar=" + hex(scalar_ram[first]), code, seed, trial);
  }
  // Continue from the joint machine state.
  f.pc.cpu.memory.write_block(0, joint_ram.data(), joint_ram.size());
  for (unsigned j = 0; j < N; ++j) restore(f, j, after[j]);
}

// The whole board: Laplace on, threads, budgets. Each vCPU has its own data
// and stores only to it; the reference runs every vCPU alone to HLT.
void board_trial(Fixture& f, Gen& g, U seed, unsigned trial) {
  std::vector<B> code;
  do code = g.loop(true, 6); while (code.empty());
  // Half of the programs also store to the lane's own data.
  if (g.chance(50)) {
    std::vector<B> store = {0x48, 0x89, B(0x47 | (8 * g.below(4))), B(8 * g.below(16))};  // mov [rdi+d],r
    const int back = int(int8_t(code[code.size() - 2])) - int(store.size());
    if (back < -128) return;
    code.insert(code.begin(), store.begin(), store.end());
    code[code.size() - 2] = B(back);
  }
  f.pc.cpu.memory.write_block(head, code.data(), code.size());
  std::array<unsigned, N> entry; entry.fill(head);
  const U state_seed = g.r();
  auto start = [&](Gen& h) {
    for (unsigned j = 0; j < N; ++j) {
      auto& c = *f.cpu[j];
      c.halted = false; c.eip = head; c.eflags = 2 | (h.r() & 0x8d5);
      for (auto& r : c.regs) r = h.chance(20) ? h.below(4) : h.r();
      c.regs[Cpu::ECX] = 2 + h.below(h.chance(30) ? 5000 : 300);
      c.regs[Cpu::EDI] = kData + 256 * j;
      c.regs[Cpu::ESP] = 0x7f000 - 0x1000 * j;
      for (unsigned k = 0; k < 32; ++k) c.write64(kData + 256 * j + 8 * k, h.r());
      f.start[j] = c.instructions;
    }
  };
  Gen h(state_seed);
  start(h);
  std::array<Full, N> truth;
  std::array<std::array<B, 256>, N> data;
  for (unsigned j = 0; j < N; ++j) {
    auto& c = *f.cpu[j];
    U n = 0;
    try {
      while (!c.halted && n < 400000) { if (c.step() != cosmic_pc::StepResult::Executed || c.fault) break; ++n; }
    } catch (...) { ++tally["board_reference_fault"]; return; }
    if (!c.halted || c.fault) { ++tally["board_reference_unfinished"]; return; }
    truth[j] = snap(f, j); truth[j].steps = c.instructions - f.start[j];
    c.memory.read_block(kData + 256 * j, data[j].data(), 256);
  }
  Gen h2(state_seed);
  start(h2);
  const auto prev = f.board->threaded_smp_stats();
  const auto native = [&] { U n = 0; for (unsigned j = 0; j < N; ++j) n += f.cpu[j]->ether_arm64_stats().steps; return n; };
  const auto native_before = native();
  const auto lane_before = f.board->ram_lane_stats();
  const auto began = std::chrono::steady_clock::now();
  // The fixture allows 12 s; FUZZ_BOARD_SECONDS extends it to tell a slow run from one that never ends.
  static const long allowed = std::getenv("FUZZ_BOARD_SECONDS") ? std::atol(std::getenv("FUZZ_BOARD_SECONDS")) : 0;
  const auto finish = [&] {
    if (!allowed) { f.finish(); return; }
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(allowed);
    do {
      if (std::chrono::steady_clock::now() >= end) throw std::runtime_error("time limit");
      f.board->run(16384, std::min(end, std::chrono::steady_clock::now() + std::chrono::milliseconds(4)));
      if (f.pc.cpu.fault || f.board->faulted_cpu()) throw std::runtime_error("processor fault");
    } while (!f.pc.cpu.halted || f.board->secondary_can_run());
  };
  const auto took = [&] { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count(); };
  try { finish(); } catch (const std::exception& e) { fail(std::string("board run: ") + e.what(), code, seed, trial); return; }
  const auto& st = f.board->threaded_smp_stats();
  tally["board_joint_steps"] += st.joint_steps - prev.joint_steps;
  tally["board_joint_waves"] += st.joint_waves - prev.joint_waves;
  tally["board_native_steps"] += native() - native_before;
  if (took() > 3000) {
    ++tally["board_slow_trials"];
    U total = 0; for (unsigned j = 0; j < N; ++j) total += truth[j].steps;
    const auto lane = f.board->ram_lane_stats();
    std::cerr << "SLOW trial=" << trial << " ms=" << took() << " steps=" << total << " native=" << native() - native_before
              << " escalations=" << lane.escalations - lane_before.escalations << " lane_steps=" << lane.steps - lane_before.steps << " code:";
    for (auto b : code) { char two[4]; std::snprintf(two, sizeof two, "%02x", unsigned(b)); std::cerr << ' ' << two; }
    std::cerr << "\n";
  }
  ++tally["board_trials"];
  for (unsigned j = 0; j < N; ++j) {
    auto now = snap(f, j); now.steps = f.cpu[j]->instructions - f.start[j];
    std::array<B, 256> bytes;
    f.cpu[j]->memory.read_block(kData + 256 * j, bytes.data(), 256);
    if (!(now == truth[j]) || bytes != data[j]) {
      std::string what = "board lane " + std::to_string(j);
      for (unsigned r = 0; r < 16; ++r)
        if (now.regs[r] != truth[j].regs[r]) what += " r" + std::to_string(r) + " board=" + hex(now.regs[r]) + " alone=" + hex(truth[j].regs[r]);
      if (now.flags != truth[j].flags) what += " flags board=" + hex(now.flags) + " alone=" + hex(truth[j].flags);
      if (now.steps != truth[j].steps) what += " steps board=" + std::to_string(now.steps) + " alone=" + std::to_string(truth[j].steps);
      if (bytes != data[j]) what += " data differs";
      fail(what, code, seed, trial);
    }
  }
  if (st.over_budget_steps) fail("over budget steps " + std::to_string(st.over_budget_steps), code, seed, trial);
}
}  // namespace

int main(int argc, char** argv) try {
  const std::string mode = argc > 1 ? argv[1] : "law";
  const U seed = argc > 2 ? std::stoull(argv[2]) : 1;
  const unsigned trials = argc > 3 ? std::stoul(argv[3]) : 200;
  Fixture f(4);
  // boardjit: every processor, the first included, runs translated blocks
  // on an ARM64 host, as the app does. Elsewhere it equals board.
  const bool jit = mode.rfind("boardjit", 0) == 0;
  if (jit) f.board->set_ether_blocks(true);
  Gen g(seed);
  g.simple = mode.back() == '2';
  // One loop on the 16 lanes: the board against each lane alone, with time and counters.
  struct Replay { double ms = 0; U steps = 0, escalations = 0, lane_steps = 0; unsigned wrong = 0; std::string text; };
  const auto replay = [&](U count, const std::vector<B>& code) {
    f.pc.cpu.memory.write_block(head, code.data(), code.size());
    const auto start = [&] {
      for (unsigned j = 0; j < N; ++j) {
        auto& c = *f.cpu[j];
        c.halted = false; c.eip = head; c.eflags = 2;
        for (unsigned r = 0; r < 16; ++r) c.regs[r] = 0x1111111111111111ULL * (r + 1) + j;
        c.regs[Cpu::ECX] = count; c.regs[Cpu::EDI] = kData + 256 * j; c.regs[Cpu::ESP] = 0x7f000 - 0x1000 * j;
        for (unsigned k = 0; k < 32; ++k) c.write64(kData + 256 * j + 8 * k, 0x0101010101010101ULL * k);
        f.start[j] = c.instructions;
      }
    };
    start();
    std::array<Full, N> truth;
    std::array<std::array<B, 256>, N> data;
    for (unsigned j = 0; j < N; ++j) {
      auto& c = *f.cpu[j];
      while (!c.halted) if (c.step() != cosmic_pc::StepResult::Executed || c.fault) break;
      truth[j] = snap(f, j); truth[j].steps = c.instructions - f.start[j];
      c.memory.read_block(kData + 256 * j, data[j].data(), 256);
    }
    start();
    const auto native = [&] {
      cosmic_pc::Cpu::EtherArm64Stats t{};
      for (unsigned j = 0; j < N; ++j) { const auto& a = f.cpu[j]->ether_arm64_stats(); t.steps += a.steps; t.blocks += a.blocks; }
      return t;
    };
    const auto smp0 = f.board->threaded_smp_stats();
    const auto lane0 = f.board->ram_lane_stats();
    const auto a0 = native();
    const auto began = std::chrono::steady_clock::now();
    const auto end = began + std::chrono::seconds(300);
    do {
      if (std::chrono::steady_clock::now() >= end) throw std::runtime_error("time limit");
      f.board->run(16384, std::min(end, std::chrono::steady_clock::now() + std::chrono::milliseconds(4)));
    } while (!f.pc.cpu.halted || f.board->secondary_can_run());
    Replay r;
    r.ms = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - began).count() / 1000.0;
    for (unsigned j = 0; j < N; ++j) {
      auto now = snap(f, j); now.steps = f.cpu[j]->instructions - f.start[j];
      std::array<B, 256> bytes;
      f.cpu[j]->memory.read_block(kData + 256 * j, bytes.data(), 256);
      r.steps += now.steps; r.wrong += !(now == truth[j]) || bytes != data[j];
    }
    const auto smp = f.board->threaded_smp_stats();
    const auto lane = f.board->ram_lane_stats();
    const auto a1 = native();
    r.escalations = lane.escalations - lane0.escalations; r.lane_steps = lane.steps - lane0.steps;
    std::ostringstream out;
    out << "ms=" << r.ms << " steps=" << r.steps << " wrong_lanes=" << r.wrong
        << " dispatches=" << smp.dispatches - smp0.dispatches << " joint=" << smp.joint_steps - smp0.joint_steps
        << " lane_runs=" << lane.runs - lane0.runs << " lane_steps=" << r.lane_steps
        << " escalations=" << r.escalations << " bus_requests=" << lane.bus_requests - lane0.bus_requests
        << " state_stops=" << lane.state_stops - lane0.state_stops << " entry_waits=" << lane.entry_waits - lane0.entry_waits
        << " native_steps=" << a1.steps - a0.steps << " native_blocks=" << a1.blocks - a0.blocks;
    r.text = out.str();
    return r;
  };
  if (mode == "replay" || mode == "replayjit") {
    // replay COUNT HEX...
    const U count = argc > 2 ? std::stoull(argv[2]) : 1000;
    std::vector<B> code;
    for (int i = 3; i < argc; ++i) code.push_back(B(std::stoul(argv[i], nullptr, 16)));
    const auto r = replay(count, code);
    std::cout << "REPLAY " << r.text << "\n";
    return r.wrong ? 1 : 0;
  }
  if (mode == "xchg" || mode == "xchgjit") {
    // XCHG between registers touches nothing shared and stays on the RAM lane.
    // XCHG with memory is an implicit LOCK and goes to the control bus each time.
    const U count = 2000;
    const auto reg = replay(count, {0x48,0x89,0x4f,0x78, 0x41,0xb9,0xc9,0xed,0x85,0x1e, 0xb8,2,0,0,0, 0x87,0xdb,
                                    0x49,0xff,0xca, 0x48,0xff,0xc9, 0x75,0xe7, 0xf4});
    const auto wide = replay(count, {0x4d,0x87,0xd9, 0x66,0x44,0x87,0xd5, 0x86,0xe0, 0x48,0xff,0xc9, 0x75,0xf2, 0xf4});
    const auto mem = replay(count, {0x48,0x87,0x47,0x40, 0x49,0xff,0xca, 0x48,0xff,0xc9, 0x75,0xf4, 0xf4});
    std::cout << "XCHG reg " << reg.text << "\nXCHG reg8/16/64 " << wide.text << "\nXCHG mem " << mem.text << "\n";
    const bool lanes = reg.lane_steps != 0;   // a board that runs no lanes has nothing to keep there
    const bool ok = !reg.wrong && !wide.wrong && !mem.wrong &&
        (!lanes || (reg.escalations < count / 4 && wide.escalations < count / 4 && mem.escalations >= count));
    std::cout << (ok ? "XCHG_LANE_PASS" : "XCHG_LANE_FAIL") << " register_escalations=" << reg.escalations + wide.escalations
              << " memory_escalations=" << mem.escalations << " loops=" << count << "x16\n";
    return ok ? 0 : 1;
  }
  if (mode == "probe") {
    // Which instruction kinds can each joint path take, alone in a loop?
    for (int kind = 0; kind < 24; ++kind) {
      g.force = kind;
      tally.clear();
      for (unsigned t = 0; t < trials; ++t) { register_trial(f, g, seed, t, false); register_trial(f, g, seed, t, true); }
      std::cout << "PROBE kind=" << kind << " law=" << tally["law_accepted"] << " frontier=" << tally["frontier_accepted"]
                << " law_decode=" << tally["law_stop_5"] << " law_memory=" << tally["law_stop_6"]
                << " law_rounds=" << tally["law_stop_11"] << " law_plan=" << tally["law_stop_10"]
                << " frontier_decode=" << tally["frontier_stop_5"] << " failures=" << failures << std::endl;
    }
    return failures ? 1 : 0;
  }
  for (unsigned t = 0; t < trials; ++t) {
    if (mode == "law" || mode == "law2") register_trial(f, g, seed, t, false);
    else if (mode == "frontier" || mode == "frontier2") register_trial(f, g, seed, t, true);
    else if (mode == "fill") fill_trial(f, g, seed, t);
    else if (mode == "board" || mode == "board2" || jit) board_trial(f, g, seed, t);
    else throw std::runtime_error("mode");
  }
  std::cout << "FUZZ_LANES mode=" << mode << " seed=" << seed << " trials=" << trials << " failures=" << failures;
  for (const auto& [k, v] : tally) std::cout << " " << k << "=" << v;
  std::cout << "\n";
  return failures ? 1 : 0;
} catch (const std::exception& e) { std::cerr << "FUZZ_ERROR " << e.what() << "\n"; return 2; }
