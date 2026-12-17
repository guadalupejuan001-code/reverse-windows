// Laplace and a decoder function of a real PC. A ring-3 guest program calls
// its own XPRESS Huffman, LZX and LZMS decoders (tests/data/laplace_codec) on
// 24 chunks compressed by wimlib. Without Laplace every instruction runs. With
// Laplace the processor learns each function from four calls and answers the
// rest itself: same bytes, same return values, far fewer instructions.
#include "pc_machine.hpp"

#include <array>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using cosmic_pc::Cpu;
using cosmic_pc::PcMachine;
using cosmic_pc::StepResult;

void require(bool condition, const std::string& message) {
  if (!condition) throw std::runtime_error(message);
}
std::vector<std::uint8_t> file(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  require(bool(f), "missing " + path);
  return {std::istreambuf_iterator<char>(f), {}};
}
struct Case { std::uint32_t format; std::vector<std::uint8_t> out, in; };
constexpr std::uint64_t kInputs = 0x20000, kOutputs = 0x200000, kTable = 0x10000, kStatus = 0xf000;
constexpr std::uint64_t kMagic = 0x4c41504c41434521ULL;

struct Run { std::uint64_t steps = 0; Cpu::LaplaceCodecStats stats; };

Run run(bool laplace, const std::vector<std::uint8_t>& guest, const std::vector<Case>& once, unsigned repeat, bool lanes = false) {
  std::vector<Case> cases;
  for (unsigned r = 0; r < repeat; ++r) cases.insert(cases.end(), once.begin(), once.end());
  PcMachine pc(32U << 20);
  auto& cpu = pc.cpu;
  pc.boot_long_mode_demo();
  for (unsigned step = 0; step < 5000 && !cpu.is_long_mode(); ++step)
    require(cpu.step() != StepResult::Faulted, "x64 fixture faulted");
  require(cpu.is_long_mode() && cpu.cpl() == 0, "x64 fixture did not reach long mode");
  cpu.write64(0x1000, 0x2007);
  cpu.write64(0x2000, 0x3007);
  for (unsigned i = 0; i < 8; ++i)  // the first 16 MiB, identity mapped, user (heap at 6-14 MiB)
    cpu.write64(0x3000 + 8 * i, 0x87 + (std::uint64_t(i) << 21));
  // On an ARM64 host the translated blocks run too, as on the phone.
  const bool native = Cpu::ether_arm64_host();
  if (native) { cpu.enable_page_translation_cache(); cpu.enable_ether_arm64_blocks(); }
  cpu.enable_laplace_codecs(laplace);
  // Keep a fully sampled reference, but exercise real production sampling
  // for the 216 lane calls. A qualifying shape is only a hint to observe.
  if (!lanes) cpu.set_laplace_codec_sampling(1);
  cpu.memory.write_block(0x100000, guest.data(), guest.size());
  std::uint64_t in = kInputs, out = kOutputs;
  std::vector<std::uint64_t> where(cases.size());
  cpu.write64(kTable, cases.size());
  for (std::size_t i = 0; i < cases.size(); ++i) {
    const auto& c = cases[i];
    if (i >= once.size()) {  // a repeated chunk reads the same input again
      const auto first = kTable + 8 + (i % once.size()) * 40;
      where[i] = out;
      out += (c.out.size() + 4095) & ~std::uint64_t(4095);
      const std::uint64_t row[5] = {c.format, cpu.read64(first + 8), c.in.size(), where[i], c.out.size()};
      for (unsigned k = 0; k < 5; ++k) cpu.write64(kTable + 8 + i * 40 + k * 8, row[k]);
      continue;
    }
    cpu.memory.write_block(in, c.in.data(), c.in.size());
    where[i] = out;
    out += (c.out.size() + 4095) & ~std::uint64_t(4095);
    const std::uint64_t row[5] = {c.format, in, c.in.size(), where[i], c.out.size()};
    for (unsigned k = 0; k < 5; ++k) cpu.write64(kTable + 8 + i * 40 + k * 8, row[k]);
    in += (c.in.size() + 15) & ~std::uint64_t(15);
  }
  require(in <= 0xa0000 && out <= 0x600000 && cases.size() * 40 + 8 <= 0x4000 && cases.size() * 8 + 8 <= 0x1000,
          "guest layout");
  // Ring 0 returns to the guest's driver in ring 3.
  cpu.gdtr = {0x2f, 0x14000};
  cpu.write64(0x14018, 0x00af9b000000ffffULL);
  cpu.write64(0x14020, 0x00affb000000ffffULL);
  cpu.write64(0x14028, 0x00cff3000000ffffULL);
  const std::array<std::uint8_t, 18> iret{0x6a, 0x2b, 0x68, 0xf8, 0xff, 0x1e, 0x00, 0x6a, 0x02,
                                          0x6a, 0x23, 0x68, 0x00, 0x00, 0x10, 0x00, 0x48, 0xcf};
  cpu.memory.write_block(0xa000, iret.data(), iret.size());
  cpu.eip = 0xa000;
  for (unsigned step = 0; step < 6; ++step) require(cpu.step() == StepResult::Executed, "IRETQ to ring 3");
  require(cpu.cpl() == 3 && cpu.eip == 0x100000, "guest did not enter ring 3");
  if (lanes) {
    cpu.enable_page_translation_cache();
    // No data reads or learning on the lane. A different process, stack
    // or return address at the handoff must drop the pending sample.
    const auto sp = cpu.regs[Cpu::ESP], address_space = cpu.cr3;
    const auto saved = cpu.read64(sp);
    const auto saved_regs = cpu.regs;
    cpu.regs[Cpu::ECX] = kInputs; cpu.regs[Cpu::EDX] = 1024;
    cpu.regs[Cpu::R8] = kOutputs; cpu.regs[Cpu::R9] = 8192;
    require(cpu.codec_chunk_args(), "Win64 chunk not selected");
    cpu.regs[Cpu::R8] = kInputs + 8;
    require(!cpu.codec_chunk_args(), "overlapping buffers selected");
    cpu.regs[Cpu::R8] = kOutputs; cpu.regs[Cpu::R9] = 8191;
    require(!cpu.codec_chunk_args(), "non-chunk selected");
    cpu.regs[Cpu::R9] = (64ULL << 20) + 1;
    require(!cpu.codec_chunk_args(), "oversize chunk selected");
    cpu.regs[Cpu::R9] = 8192;
    for (unsigned changed = 0; changed < 3; ++changed) {
      {
        const Cpu::RamLane lane(cpu);
        cpu.laplace_codec_call(cpu.eip, saved);
      }
      require(cpu.laplace_codec_stop(cpu.eip) && !cpu.laplace_codec_stats().sampled, "early lane observation");
      if (changed == 0) cpu.cr3 ^= 0x1000;
      if (changed == 1) cpu.regs[Cpu::ESP] += 8;
      if (changed == 2) cpu.write64(sp, saved ^ 1);
      require(!cpu.laplace_codec_step() && !cpu.laplace_codec_stop(cpu.eip) &&
              !cpu.laplace_codec_stats().sampled, "stale sample accepted");
      cpu.cr3 = address_space; cpu.regs[Cpu::ESP] = sp;
    }
    cpu.write64(sp, saved);
    cpu.regs = saved_regs;
  }
  unsigned calls_on_lane = 0;
  const auto start = cpu.instructions;
  for (std::uint64_t n = 0; n < 400'000'000ULL && cpu.read64(kStatus) != kMagic; ++n) {
    // Execute the actual driver CALL on a lane. At decoder entry the
    // lane must ask for the bus without executing or undoing the CALL.
    if (lanes && cpu.eip >= 0x100000 && cpu.eip < 0x1000a0) {
      if (guest[cpu.eip - 0x100000] == 0xe8) {
        const auto sp = cpu.regs[Cpu::ESP], rip = cpu.eip, steps = cpu.instructions;
        require(cpu.memory.promote_lane_page((sp - 8) & ~0xfffULL), "driver stack not lane-writable");
        bool asked = false;
        {
          const Cpu::RamLane lane(cpu);
          require(cpu.step() == StepResult::Executed, "lane CALL failed");
          const auto entry = cpu.eip;
          try { (void)cpu.step(); } catch (const cosmic_pc::LaneEscalation&) { asked = true; }
          require(asked && cpu.eip == entry && cpu.instructions == steps + 1 &&
                  cpu.regs[Cpu::ESP] == sp - 8, "entry handoff lost or replayed CALL");
        }
        require(cpu.read64(sp - 8) == rip + 5, "corrupt return address");
        ++calls_on_lane;
      } else require(cpu.step() == StepResult::Executed, "driver fault");
      continue;
    }
    if (native && cpu.try_ether_arm64_block(4096)) continue;
    require(cpu.step() == StepResult::Executed, "guest stopped at RIP " + std::to_string(cpu.eip));
  }
  require(cpu.read64(kStatus) == kMagic, "guest did not finish");
  for (std::size_t i = 0; i < cases.size(); ++i) {
    std::vector<std::uint8_t> out(cases[i].out.size());
    cpu.memory.read_block(where[i], out.data(), out.size());
    require(out == cases[i].out, "wrong bytes in chunk " + std::to_string(i));
    require(cpu.read64(kStatus + 8 + 8 * i) == cases[i].out.size(), "wrong return value in chunk " + std::to_string(i));
  }
  if (lanes) require(calls_on_lane == cases.size(), "driver CALL not exercised on lane");
  return {cpu.instructions - start, cpu.laplace_codec_stats()};
}
}  // namespace

int main(int argc, char** argv) {
  try {
    require(argc == 3, "usage: guest.bin casos.bin");
    const auto guest = file(argv[1]);
    const auto raw = file(argv[2]);
    std::vector<Case> cases;
    std::uint32_t count;
    std::memcpy(&count, raw.data(), 4);
    std::size_t p = 4;
    for (std::uint32_t i = 0; i < count; ++i) {
      std::uint32_t f, ol, il;
      std::memcpy(&f, &raw[p], 4); std::memcpy(&ol, &raw[p + 4], 4); std::memcpy(&il, &raw[p + 8], 4);
      p += 12;
      Case c{f, {raw.begin() + p, raw.begin() + p + ol}, {}};
      p += ol;
      c.in.assign(raw.begin() + p, raw.begin() + p + il);
      p += il;
      cases.push_back(std::move(c));
    }
    const auto plain = run(false, guest, cases, 1);
    const auto learned = run(true, guest, cases, 1);
    const auto& s = learned.stats;
    require(plain.stats.takeovers == 0, "Laplace answered while switched off");
    require(s.gates == 3 && s.xpress == 1 && s.lzx == 1 && s.lzms == 1, "Laplace did not learn the three decoders");
    require(s.takeovers == 12 && s.mismatches == 0 && s.unsafe == 0, "Laplace did not answer the last four calls of each");
    require(learned.steps * 2 < plain.steps, "answering half the calls must save more than half the steps");
    // 216 calls, 72 per decoder: every 64th answered call runs the guest's
    // own code again and must agree. Every output buffer is a fresh one.
    const auto many = run(true, guest, cases, 9);
    const auto& m = many.stats;
    require(m.gates == 3 && m.verified == 3 && m.mismatches == 0 && m.released == 0 &&
            m.takeovers == 3 * (72 - 4 - 1), "Laplace must keep agreeing with the guest's own code: gates=" +
            std::to_string(m.gates) + " verified=" + std::to_string(m.verified) + " mismatches=" +
            std::to_string(m.mismatches) + " released=" + std::to_string(m.released) + " takeovers=" +
            std::to_string(m.takeovers) + " declined=" + std::to_string(m.declined));
    const auto lane = run(true, guest, cases, 9, true);
    const auto& a = lane.stats;
    require(a.lane_samples == 12 && a.gates == 3 && a.verified == 3 && !a.mismatches &&
            !a.declined && !a.released && a.takeovers == m.takeovers && a.takeover_bytes == m.takeover_bytes,
            "learning on RAM lanes differs from the control bus");
    std::cout << "LAPLACE_CODEC_LANE_PASS default_sampling=1 calls=216 samples=" << a.lane_samples << " gates=" << a.gates
              << " takeovers=" << a.takeovers << " bytes=" << a.takeover_bytes << " verified=" << a.verified
              << " mismatches=" << a.mismatches << " steps=" << lane.steps << '\n';
    std::cout << "LAPLACE_CODEC_GUEST_PASS native=" << Cpu::ether_arm64_host() << " calls_216_steps=" << many.steps
              << " verified=" << m.verified << " saved_steps=" << m.saved_steps << "  chunks=" << cases.size() << " steps_guest=" << plain.steps
              << " steps_laplace=" << learned.steps << " gates=" << s.gates << " takeovers=" << s.takeovers
              << " bytes=" << s.takeover_bytes << " evaluated=" << s.evaluated << " matched=" << s.matched << '\n';
    return 0;
  } catch (const std::exception& e) {
    std::cerr << "LAPLACE_CODEC_GUEST_FAIL " << e.what() << '\n';
    return 1;
  }
}
