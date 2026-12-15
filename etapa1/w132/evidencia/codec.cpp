// Same Win64 ring-3 driver and wimlib fixtures as laplace_codec_guest_test.
// Exercise the production PcMachine::run scheduler on both revisions.
// Sampling every call makes the codec comparison reproducible.
#include <chrono>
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

Run run(const std::vector<std::uint8_t>& guest, const std::vector<Case>& once, unsigned repeat) {
  std::vector<Case> cases;
  for (unsigned r = 0; r < repeat; ++r) cases.insert(cases.end(), once.begin(), once.end());
  PcMachine pc(32U << 20);
  if(std::getenv("NO_SERIES")) PcMachine::set_disabled_batches(PcMachine::kOffSeries);
  auto& cpu = pc.cpu;
  pc.boot_long_mode_demo();
#if REV >= 131
  if(std::getenv("WITHOUT_NET")) cpu.enable_series_advisor(false);
#endif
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
  cpu.enable_laplace_codecs(true);
  cpu.set_laplace_codec_sampling(1);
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
  cpu.set_laplace_cycle_mode(Cpu::LaplaceCycleMode::Act);
  cpu.set_law_composer(true);
  cpu.set_laplace_rsa_only(true);
  cpu.set_evolution_law(true);
  cpu.enable_page_translation_cache();
  pc.enable_boot_acceleration();
  const auto start = cpu.instructions;
  const auto then = std::chrono::steady_clock::now();
  for (unsigned i=0; i<30000 && cpu.read64(kStatus)!=kMagic; ++i) {
    pc.run(4096);
    require(!cpu.fault && !cpu.halted, "guest faulted");
  }
  const auto millis = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now() - then).count();
  require(cpu.read64(kStatus) == kMagic, "guest did not finish");
  for (std::size_t i = 0; i < cases.size(); ++i) {
    std::vector<std::uint8_t> out(cases[i].out.size());
    cpu.memory.read_block(where[i], out.data(), out.size());
    require(out == cases[i].out, "wrong bytes in chunk " + std::to_string(i));
    require(cpu.read64(kStatus + 8 + 8 * i) == cases[i].out.size(), "wrong return value in chunk " + std::to_string(i));
  }
  std::cout << "AB_WIM v=" << REV << " native=" << native << " elapsed_ms=" << millis;
#if REV >= 125
  const auto& d=cpu.laplace_dispatch_stats();
#if REV >= 128
  const auto &mtr=d.control.work[cosmic_pc::LaplaceGovernor::Series];
  const auto &q=d.control.series;
  std::cout<<" series="<<mtr.steps<<" learned="<<q.learned<<" attempts="<<mtr.attempts<<" hits="<<mtr.hits<<" compiled="<<q.compiled<<" reused="<<q.reused<<" guards="<<q.guards;
#if REV >= 131
  std::cout<<" predicted="<<q.predictions<<" updates="<<q.trained<<" deferred="<<q.deferred_once<<" extended="<<q.extended_steps<<" folds="<<q.folds;
#endif
  require(d.control.codec_priority > 0 && d.control.codec_decodes >= 12, "decoder feedback not exercised");
  require(d.control.reuse_hits > 0 && d.control.reuse_hits + d.control.reuse_stores <= 201,
          "verified block reuse not exercised");
  std::cout << " reuse=" << d.control.reuse_hits << " reuse_bytes=" << d.control.reuse_bytes
            << " stores=" << d.control.reuse_stores;
  std::cout << " priority=" << d.control.codec_priority << " decode_trials=" << d.control.codec_decodes
            << " cold_skips=" << d.control.cold_skips;
#endif
#if REV >= 126
  if (!native) require(d.dual_limit_steps > 0, "guest never projected a bounded loop");
  std::cout << " projected="<< d.projected_law_steps << " dual="<< d.dual_limit_steps;
#endif
  std::cout << " decisions="<<d.decisions[0]<<" reranked="<<d.reranked<<" trials="<<d.trials<<" early="<<d.early_laws
            <<" fallback="<<d.fallback<<" packed_steps="<<d.routes[cosmic_pc::LaplaceDispatch::Packed].steps
            <<" counter_steps="<<d.routes[cosmic_pc::LaplaceDispatch::Counter].steps
            <<" memory_steps="<<d.routes[cosmic_pc::LaplaceDispatch::Memory].steps
            <<" register_steps="<<d.routes[cosmic_pc::LaplaceDispatch::Registers].steps;
#endif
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
    require(cases.size() == 24, "wimlib corpus changed");
    const auto many = run(guest,cases,9);
    const auto& m=many.stats;
    require(m.gates==3 && m.verified==3 && !m.mismatches && m.takeovers==201, "guest decoder mismatch");
    std::cout << " calls=216 takeovers=" <<m.takeovers<<" verified="<<m.verified<<" mismatches="<<m.mismatches<<" steps="<<many.steps<<" PASS\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << "LAPLACE_CODEC_GUEST_FAIL " << e.what() << '\n';
    return 1;
  }
}
