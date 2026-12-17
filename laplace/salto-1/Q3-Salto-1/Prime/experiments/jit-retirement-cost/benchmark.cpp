// A lifetime is one guest block at each of 96 addresses. Timings include
// normal PcMachine dispatch and retirement. Guest setup and validation are outside.
#include "fixtures.hpp"
#include <algorithm>
#include <chrono>
#include <iostream>
#include <string>

namespace {
using namespace jit_cost;
enum class Mode { Scalar, Cold, Hot };
const char* name(Mode mode) {
  if (mode == Mode::Scalar) return "scalar";
  return mode == Mode::Cold ? "cold_jit" : "warm_jit";
}
struct Result {
  std::array<std::uint64_t, 16> regs{};
  std::uint64_t rip, flags, cycles, steps, word, stack_word;
};
struct Timed {
  Result state;
  std::uint64_t ns, compiles, compile_ns, hits, blocks, translated;
};

Timed measure(const Workload& w, unsigned reuse, Mode mode) {
  PcMachine pc{8ULL << 20};
  pc.cpu.memory.configure_seeded_field(0x5eed, 1 << 20, true);
  pc.boot_long_mode_demo();
  pc.run(4000);
  auto& cpu = pc.cpu;
  check(cpu.is_long_mode() && cpu.halted && !cpu.fault, "could not boot long64 fixture");
  cpu.halted = false;
  cpu.enable_page_translation_cache();
  cpu.set_law_composer(true);
  cpu.enable_ether_arm64_blocks(mode != Mode::Scalar);
  pc.enable_boot_acceleration(mode != Mode::Scalar);
  for (unsigned i = 0; i < sites; ++i) cpu.memory.write_block(code + 128*i, w.bytes.data(), w.bytes.size());
  const auto decoded = cosmic_pc::ether_arm64::decode_jit(w.bytes.data(), w.bytes.size(), code, true, true);
  check(w.single_native_block == decoded.can_translate() &&
        (!w.single_native_block || decoded.count == w.steps), "wrong fixture JIT shape");

  const auto prepare = [&] {
    cpu.regs.fill(0);
    cpu.regs[Cpu::EAX] = 17;
    cpu.regs[Cpu::EBX] = 123;
    cpu.regs[Cpu::ECX] = 0x5a5a5a5a;
    cpu.regs[Cpu::ESI] = data;
    cpu.regs[Cpu::ESP] = stack;
    cpu.eflags = 2;
    cpu.write64(data, 913);
    cpu.write64(stack - 8, 0);
  };
  const auto sweep = [&] {
    for (unsigned i = 0; i < sites; ++i) {
      cpu.eip = code + 128*i;
      pc.run(w.steps);
    }
  };
  prepare();
  if (mode == Mode::Hot) {
    sweep();
    cpu.materialize_ether_flags();
    prepare();
  }
  const auto stats = cpu.ether_arm64_stats();
  const auto at = cpu.instructions, clock = cpu.clock_cycles();
  const auto start = std::chrono::steady_clock::now();
  for (unsigned n = 0; n < reuse; ++n) sweep();
  const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count();
  cpu.materialize_ether_flags();
  check(!cpu.fault && !cpu.halted, "guest halted or faulted");
  const auto& after = cpu.ether_arm64_stats();
  Timed r{{cpu.regs, cpu.eip, cpu.eflags, cpu.clock_cycles()-clock, cpu.instructions-at,
           cpu.read64(data), cpu.read64(stack-8)}, static_cast<std::uint64_t>(ns),
          after.translated-stats.translated, after.native_compile_ns-stats.native_compile_ns,
          after.hits-stats.hits, after.blocks-stats.blocks, after.steps-stats.steps};
  check(r.state.cycles == r.state.steps && r.state.steps == std::uint64_t(sites)*reuse*w.steps, "guest clock mismatch");
  if (Cpu::ether_arm64_host() && mode != Mode::Scalar && w.single_native_block) {
    check(r.compiles == (mode == Mode::Cold ? sites : 0), "unexpected compiler generation count");
    check(r.blocks == std::uint64_t(sites)*reuse && r.hits+r.compiles == r.blocks &&
          r.translated == r.state.steps, "some expected ARM64 work did not execute in the JIT");
  } else {
    check(!r.compiles && !r.blocks && !r.translated, "unplanned JIT execution");
  }
  return r;
}
void print(const Workload& w, unsigned reuse, Mode mode, const Timed& r) {
  std::cout << "{\"fixture\":\"" << w.name << "\",\"reuse\":" << reuse
       << ",\"mode\":\"" << name(mode) << "\",\"sites\":" << sites << ",\"ns\":" << r.ns
       << ",\"compiles\":" << r.compiles << ",\"compile_ns\":" << r.compile_ns << ",\"hits\":" << r.hits
       << ",\"blocks\":" << r.blocks << ",\"translated\":" << r.translated << ",\"state\":[";
  for (auto v : r.state.regs) std::cout << v << ',';
  std::cout << r.state.rip << ',' << r.state.flags << ',' << r.state.cycles << ',' << r.state.steps << ','
       << r.state.word << ',' << r.state.stack_word << "]}\n";
}
}

int main(int argc, char** argv) {
  try {
    unsigned trial = argc > 1 ? static_cast<unsigned>(std::stoul(argv[1])) : 0;
    std::vector<unsigned> grid{1,2,4,8,16,32,100,1000};
    if (argc == 3 && std::string(argv[2]) == "--scalar-smoke") grid = {1,3};
    else check(Cpu::ether_arm64_host(), "native ARM64 Linux required");
    if (trial % 2) std::reverse(grid.begin(), grid.end());
    for (const auto* fixture : {&registers, &read_write, &boundaries}) {
      for (const unsigned n : grid) {
        if (!fixture->single_native_block && n != grid.front() && n != grid.back()) continue;
        for (unsigned order = 0; order < 3; ++order) {
          const auto mode = static_cast<Mode>((order + trial) % 3);
          print(*fixture, n, mode, measure(*fixture, n, mode));
        }
      }
    }
  } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
