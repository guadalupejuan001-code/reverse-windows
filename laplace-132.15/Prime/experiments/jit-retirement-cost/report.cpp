// Sample complete measured generation lifetimes in one machine through PcMachine::run.
// The initial long64 bootstrap is outside the sample.
#include "fixtures.hpp"
#include <iostream>

using namespace jit_cost;

int main() {
  try {
    namespace rt = cosmic_pc::retirement;
    check(Cpu::ether_arm64_host(), "histogram example requires native ARM64");
    PcMachine pc{8ULL << 20};
    pc.cpu.memory.configure_seeded_field(0x5eed, 1 << 20, true);
    pc.boot_long_mode_demo();
    pc.run(4000);
    auto& cpu = pc.cpu;
    check(cpu.is_long_mode() && cpu.halted && !cpu.fault, "histogram long64 boot failed");
    cpu.halted = false;
    cpu.enable_page_translation_cache();
    cpu.enable_ether_arm64_blocks();
    pc.enable_boot_acceleration();
    cpu.regs[Cpu::ESP] = stack;
    const auto base = cpu.scalar_fallbacks();
    const auto start = cpu.instructions;
    const auto clock = cpu.clock_cycles();
    const auto stats = cpu.ether_arm64_stats();
    constexpr std::array<unsigned, 5> runs{1,4,16,256,1024};
    for (unsigned i = 0; i < runs.size(); ++i) {
      const auto addr = code + 128*i;
      cpu.memory.write_block(addr, registers.bytes.data(), registers.bytes.size());
      for (unsigned dispatch = 0; dispatch < runs[i]; ++dispatch) {
        cpu.eip = addr;
        pc.run(registers.steps);
      }
    }
    const auto call = code + 128*runs.size();
    cpu.memory.write_block(call, boundaries.bytes.data(), boundaries.bytes.size());
    for (unsigned i = 0; i < 32; ++i) {
      cpu.eip = call;
      pc.run(boundaries.steps);
    }
    const unsigned total = 1+4+16+256+1024;
    check(!cpu.fault && !cpu.halted && cpu.clock_cycles()-clock == total*registers.steps+64 &&
          cpu.instructions-start == total*registers.steps+64, "mixed workload retirement mismatch");
    const auto histogram = cpu.jit_generation_histogram();
    std::cout << "{\"guest_steps\":" << cpu.instructions-start << ",\"clock\":" << cpu.clock_cycles()-clock
              << ",\"generation_histogram\":[";
    std::uint64_t compile_ns = 0;
    constexpr std::array<const char*,6> labels{"0","1","2-9","10-99","100-999","1000+"};
    for (unsigned i = 0; i < histogram.bins.size(); ++i) {
      const auto& bin = histogram.bins[i];
      check(bin.generations == unsigned(i > 0) && bin.dispatches == (i ? runs[i-1] : 0) &&
            bin.guest_steps == bin.dispatches*registers.steps && bool(bin.code_bytes) == bool(i),
            "incorrect measured generation bin");
      std::cout << (i ? "," : "") << "{\"range\":\"" << labels[i] << "\",\"generations\":" << bin.generations
                << ",\"dispatches\":" << bin.dispatches << ",\"guest_steps\":" << bin.guest_steps
                << ",\"code_bytes\":" << bin.code_bytes << ",\"compile_ns\":" << bin.compile_ns << '}';
      compile_ns += bin.compile_ns;
    }
    check(compile_ns == cpu.ether_arm64_stats().native_compile_ns-stats.native_compile_ns,
          "compile time did not reconcile");
    std::cout << "],\"readable_scalar_causes\":{";
    std::uint64_t scalar = 0;
    const auto fallback = cpu.scalar_fallbacks();
    for (unsigned i = 0; i < rt::scalar_probe_families.size(); ++i) {
      std::cout << (i ? "," : "") << '"' << rt::ids[unsigned(rt::scalar_probe_families[i])] << "\":{";
      for (unsigned cause = 0; cause < rt::scalar_fallback_names.size(); ++cause) {
        const auto n = fallback.by_family[i][cause] - base.by_family[i][cause];
        std::cout << (cause ? "," : "") << '"' << rt::scalar_fallback_names[cause] << "\":" << n;
        scalar += n;
      }
      std::cout << '}';
    }
    check(scalar == 64, "exact CALL/RET workload lost readable scalar retirements");
    std::cout << "}}\n";
  } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
