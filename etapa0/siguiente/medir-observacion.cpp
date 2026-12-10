// Benchmark the same public ARM64 step counter immediately after committed code
// in both APK source revisions. No family snapshot is taken inside the timing.
#include "pc_machine.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <numeric>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {
using cosmic_pc::Cpu;
using cosmic_pc::PcMachine;
using cosmic_pc::StepResult;
using Clock = std::chrono::steady_clock;
namespace arm64 = cosmic_pc::ether_arm64;

constexpr unsigned steps_per_block = 2;
constexpr unsigned warmup = 50;
constexpr unsigned samples = 501;
// ADD EAX,3; XOR EDX,EAX; HLT. The two-instruction grant stops before HLT.
constexpr std::array<std::uint8_t, 6> program{0x83, 0xc0, 3, 0x31, 0xc2, 0xf4};

void require(bool ok, const char* why) {
  if (!ok) throw std::runtime_error(why);
}

void boot(PcMachine& machine, bool translated) {
  machine.boot_long_mode_demo();
  machine.run(4000);
  auto& cpu = machine.cpu;
  require(cpu.halted && cpu.is_long_mode() && !cpu.fault, "x86-64 boot fixture");
  cpu.halted = false;
  cpu.set_laplace_cycle_mode(Cpu::LaplaceCycleMode::Off);
  cpu.set_law_composer(false);
  cpu.set_evolution_law(false);
  cpu.enable_page_translation_cache();
  cpu.enable_ether_arm64_blocks(translated);
}

std::vector<std::uint64_t> addresses(unsigned sets, unsigned blocks_per_set, std::uint64_t logical_bytes) {
  std::array<unsigned, arm64::kTranslationCacheSets> occupancies{};
  std::vector<std::uint64_t> out;
  // The boot fixture's 2 MiB identity map includes this region of ordinary RAM.
  for (std::uint64_t rip = 0x100000; rip < 0x200000 && out.size() < sets * blocks_per_set; rip += 16) {
    const auto index = arm64::translation_cache_set_index(rip, logical_bytes);
    if (index < sets && occupancies[index] < blocks_per_set) {
      ++occupancies[index];
      out.push_back(rip);
    }
  }
  require(out.size() == sets * blocks_per_set, "x86 code placement could not populate the requested cache");
  return out;
}

std::uint64_t nanos(Clock::duration duration) {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(duration).count();
}

void measure(std::string_view scenario, unsigned sets, unsigned blocks_per_set) {
  PcMachine native, reference;
  boot(native, true);
  boot(reference, false);
  auto& cpu = native.cpu;
  auto& scalar = reference.cpu;
  const auto entries = addresses(sets, blocks_per_set, cpu.ether_arm64_virtual_stats().logical_bytes);
  for (const auto rip : entries) {
    cpu.memory.write_block(rip, program.data(), program.size());
    scalar.memory.write_block(rip, program.data(), program.size());
  }
  // Compile and retire at each address before starting the sample clock.
  for (const auto rip : entries) {
    unsigned done = 0;
    for (unsigned attempt = 0; attempt < 4 && !done; ++attempt) {
      cpu.eip = rip;
      done = cpu.try_ether_arm64_block(steps_per_block);
    }
    require(done == steps_per_block && cpu.eip == rip + program.size() - 1, "guest block warm-up");
  }
  const auto occupancy = cpu.ether_arm64_virtual_stats();
  require(occupancy.allocated_sets == sets && occupancy.decoded_block_payloads == entries.size() &&
          cpu.ether_arm64_stats().translated == entries.size(), "unexpected residency after cache warm-up");
  const auto initial_steps = std::uint64_t(cpu.ether_arm64_stats().steps);
  const auto initial_families = cpu.translated_families().retired;
  const auto start_native = cpu.instructions;
  const auto start_scalar = scalar.instructions;
  // The reference starts from the architecture after the native warm-up.
  cpu.materialize_ether_flags();
  scalar.regs = cpu.regs;
  scalar.eflags = cpu.eflags;

  std::array<std::uint64_t, samples> read_times{}, dispatch_times{}, combined_times{};
  std::uint64_t native_steps = initial_steps;
  for (unsigned i = 0; i < warmup + samples; ++i) {
    const auto rip = entries[(i * 5123U) % entries.size()];
    cpu.eip = scalar.eip = rip;
    const auto start = Clock::now();
    const auto done = cpu.try_ether_arm64_block(steps_per_block);
    const auto before_read = Clock::now();
    std::atomic_signal_fence(std::memory_order_acq_rel);
    native_steps = std::uint64_t(cpu.ether_arm64_stats().steps);
    std::atomic_signal_fence(std::memory_order_acq_rel);
    const auto after_read = Clock::now();
    require(done == steps_per_block && native_steps == initial_steps + steps_per_block * (i + 1),
            "legacy count diverged after a committed block");
    require(scalar.step() == StepResult::Executed && scalar.step() == StepResult::Executed,
            "reference interpreter faulted");
    cpu.materialize_ether_flags();
    require(cpu.regs == scalar.regs && cpu.eflags == scalar.eflags && cpu.eip == scalar.eip &&
            cpu.instructions - start_native == scalar.instructions - start_scalar,
            "ARM64 architectural state differs from scalar reference");
    if (i >= warmup) {
      read_times[i - warmup] = nanos(after_read - before_read);
      dispatch_times[i - warmup] = nanos(before_read - start);
      combined_times[i - warmup] = nanos(after_read - start);
    }
  }
  const auto counts = cpu.translated_families().retired;
  const auto arithmetic = unsigned(cosmic_pc::retirement::Family::Arithmetic);
  const auto logic = unsigned(cosmic_pc::retirement::Family::Logic);
  const auto arithmetic_delta = counts[arithmetic] - initial_families[arithmetic];
  const auto logic_delta = counts[logic] - initial_families[logic];
  const auto sum = [](const auto& families) { return std::accumulate(families.begin(), families.end(), std::uint64_t{}); };
  require(arithmetic_delta == warmup + samples && logic_delta == arithmetic_delta &&
          sum(counts) - sum(initial_families) == native_steps - initial_steps,
          "per-family and legacy counts diverged");
  const auto end_occupancy = cpu.ether_arm64_virtual_stats();
  require(end_occupancy.allocated_sets == occupancy.allocated_sets &&
          end_occupancy.decoded_block_payloads == occupancy.decoded_block_payloads &&
          cpu.ether_arm64_stats().translated == entries.size(), "cache changed during timed trials");
  for (auto* times : {&read_times, &dispatch_times, &combined_times}) std::sort(times->begin(), times->end());
  std::cout << scenario << ',' << sets << ',' << entries.size() << ',' << samples << ',' << warmup
            << ',' << initial_steps << ',' << native_steps << ',' << arithmetic_delta << ',' << logic_delta
            << ',' << (cpu.instructions - start_native) << ',' << cpu.eip
            << ',' << cpu.regs[Cpu::EAX] << ',' << cpu.regs[Cpu::EDX] << ',' << cpu.eflags
            << ',' << read_times[samples / 2] << ',' << read_times[samples * 95 / 100]
            << ',' << dispatch_times[samples / 2] << ',' << combined_times[samples / 2] << '\n';
}
}  // namespace

int main() {
  try {
    if (!Cpu::ether_arm64_host()) {
      std::cerr << "This benchmark requires Linux ARM64.\n";
      return 77;
    }
    std::cout << "scenario,sets,blocks,samples,warmup,translated_before,translated_after,arithmetic_delta,logic_delta,"
                 "guest_delta,rip,rax,rdx,flags,read_median_ns,read_p95_ns,dispatch_median_ns,combined_median_ns\n";
    measure("chica", 1, 1);
    measure("grande", arm64::kTranslationCacheSets, 2);
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "OBSERVATION_BENCHMARK_ERROR " << error.what() << '\n';
    return 1;
  }
}
