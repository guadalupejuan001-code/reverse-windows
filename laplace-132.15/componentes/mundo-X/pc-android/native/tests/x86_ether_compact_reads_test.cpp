// The same source builds against unmodified alpha or the candidate selected
// with -I. No new read-probe API is used by this guest-level harness.
#include "pc_machine.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using cosmic_pc::Cpu;
using cosmic_pc::MemoryFabric;
using cosmic_pc::PcMachine;
using cosmic_pc::StepResult;
constexpr auto page = MemoryFabric::kPageSize;
constexpr std::uint64_t code = 0xa000, linear = 0x200000, table = 0x4000;
constexpr std::uint64_t first = 0x400000, second = first + page, remapped = 0x500000;
constexpr std::uint64_t ready = 0x63, seed = 0x9732504ab21f98ULL;
constexpr unsigned per_round = 6, loads_per_round = 4;
constexpr std::array<std::uint8_t, 22> plain_loop{{
    0x48,0x8b,0x06,             // MOV RAX,[RSI]
    0x8b,0x56,0x08,             // MOV EDX,[RSI+8]
    0x44,0x0f,0xb7,0x46,0x0c,  // MOVZX R8D,word [RSI+12]
    0x44,0x0f,0xb6,0x4e,0x0f,  // MOVZX R9D,byte [RSI+15]
    0x83,0xe9,0x01,0x75,0xeb,  // SUB ECX,1; JNZ
    0xf4}};
constexpr auto mixed_loop = [] {
  auto value = plain_loop;
  value[4] = 0x57;  // EDX uses RDI, a compact page following the dense page.
  value[14] = 0x4f; // R9D uses RDI; compact reads must clear the old dense grant.
  return value;
}();
using Page = std::array<std::uint8_t, page>;
unsigned checks = 0;
void require(bool condition, const char* message) {
  ++checks;
  if (!condition) throw std::runtime_error(message);
}
struct Hash {
  std::uint64_t value = 1469598103934665603ULL;
  void word(std::uint64_t input) {
    for (unsigned i = 0; i < 8; ++i) { value ^= std::uint8_t(input >> (8 * i)); value *= 1099511628211ULL; }
  }
};
std::uint64_t architectural_state(const Cpu& cpu) {
  Hash hash;
  for (auto value : cpu.regs) hash.word(value);
  for (auto value : cpu.segments) hash.word(value);
  for (auto value : {cpu.eip, cpu.cr2, cpu.cr3, cpu.efer, cpu.fs_base, cpu.gs_base}) hash.word(value);
  hash.word(cpu.eflags); hash.word(cpu.cr0); hash.word(cpu.cr4);
  hash.word(cpu.halted); hash.word(cpu.a20_enabled); hash.word(bool(cpu.fault));
  hash.word(cpu.mxcsr);
  for (const auto& reg : cpu.xmm) for (auto byte : reg) hash.word(byte);
  for (const auto& reg : cpu.x87) for (auto byte : reg) hash.word(byte);
  for (auto value : {cpu.fpu_control, cpu.fpu_status, cpu.fpu_tags, cpu.fpu_opcode,
                    cpu.fpu_cs, cpu.fpu_ds}) hash.word(value);
  hash.word(cpu.fpu_ip); hash.word(cpu.fpu_dp);
  hash.word(cpu.gdtr.base); hash.word(cpu.gdtr.limit);
  hash.word(cpu.idtr.base); hash.word(cpu.idtr.limit);
  for (const auto* reg : {&cpu.ldtr, &cpu.tr}) {
    hash.word(reg->selector); hash.word(reg->base); hash.word(reg->limit);
    hash.word(reg->valid); hash.word(reg->tss16);
  }
  return hash.value;
}
std::uint64_t memory_state(const MemoryFabric& memory) {
  Hash hash;
  for (const auto base : {first, second, remapped}) {
    Page bytes;
    memory.read_block(base, bytes.data(), bytes.size());
    for (auto byte : bytes) hash.word(byte);
  }
  return hash.value;
}
std::uint64_t scalar_word(const MemoryFabric& memory, std::uint64_t address, unsigned count) {
  std::uint64_t value = 0;
  for (unsigned i = 0; i < count; ++i) value |= std::uint64_t(memory.read_byte(address + i)) << (8 * i);
  return value;
}
void dense_page(MemoryFabric& memory, std::uint64_t at) {
  std::mt19937 random(911);
  Page bytes;
  for (auto& byte : bytes) byte = static_cast<std::uint8_t>(random());
  memory.write_block(at, bytes.data(), bytes.size());
  require(memory.resident_read_view(at, page).bytes != nullptr, "dense fixture is not resident");
}
struct Fixture {
  PcMachine machine{64ULL << 30};
  std::string kind;
  bool mixed, native;
  explicit Fixture(std::string representation, bool translated = true)
      : kind(std::move(representation)), mixed(kind == "mixed"), native(translated) {
    auto& cpu = machine.cpu;
    cpu.memory.configure_seeded_field(seed, kind == "zero_patched" ? 64ULL << 30 : 1ULL << 20, true);
    machine.boot_long_mode_demo();
    machine.run(4000);
    require(cpu.is_long_mode() && cpu.halted && !cpu.fault, "long-mode fixture failed");
    cpu.enable_page_translation_cache();
    cpu.enable_ether_arm64_blocks(translated);
    cpu.enable_ether_arm64_resident_reads(true);
    machine.enable_boot_acceleration();
    const auto& program = mixed ? mixed_loop : plain_loop;
    cpu.memory.write_block(code, program.data(), program.size());
    cpu.write64(0x3008, table | ready);
    cpu.write64(table, first | ready);
    cpu.write64(table + 8, second | ready);
    if (kind == "seeded_patched" || kind == "zero_patched" || mixed) {
      for (const auto base : {first, second, remapped})
        for (unsigned offset : {3U, 9U, 15U, 31U, 127U, 255U, 511U, 4095U})
          cpu.memory.write_byte(base + offset, cpu.memory.read_byte(base + offset) ^ 0xa9);
    }
    if (kind == "dense_seeded" || mixed) dense_page(cpu.memory, first);
    else require(!cpu.memory.resident_read_view(first, page).bytes,
                 "compact fixture accidentally materialized its data page");
  }
  void reset(unsigned offset, unsigned rounds) {
    auto& cpu = machine.cpu;
    for (unsigned reg = 0; reg < cpu.regs.size(); ++reg) cpu.regs[reg] = 0x71429f0800000000ULL + reg;
    cpu.regs[Cpu::ESI] = linear + offset;
    cpu.regs[Cpu::EDI] = linear + page + offset;
    cpu.regs[Cpu::ESP] = 0x90000;
    cpu.regs[Cpu::ECX] = rounds;
    cpu.eip = code;
    cpu.eflags = 2 | Cpu::IF | Cpu::DF | Cpu::CF | Cpu::OF | Cpu::AF;
    cpu.halted = false;
    cpu.fault.reset();
  }
};
struct Measurement {
  std::uint64_t elapsed, retired, native_steps, hits, misses, callbacks, state_digest, data_digest;
  unsigned run_grants, max_run_grant;
};
Measurement run(Fixture& fixture, unsigned offset, unsigned rounds, bool require_native) {
  auto& cpu = fixture.machine.cpu;
  const auto from_a = (cpu.read64(table) & ~0xfffULL) + offset;
  const auto from_b = fixture.mixed ? second + offset : from_a;
  const std::array<std::uint64_t, 4> values{{scalar_word(cpu.memory, from_a, 8),
      scalar_word(cpu.memory, from_b + 8, 4), scalar_word(cpu.memory, from_a + 12, 2),
      scalar_word(cpu.memory, from_b + 15, 1)}};
  fixture.reset(offset, rounds);
  auto expected = cpu.regs;
  expected[Cpu::EAX] = values[0]; expected[Cpu::EDX] = values[1];
  expected[Cpu::R8] = values[2]; expected[Cpu::R9] = values[3]; expected[Cpu::ECX] = 0;
  const auto data_before = memory_state(cpu.memory);
  const auto allocation_before = cpu.memory.metrics();
  const auto instructions_before = cpu.instructions;
  const auto before = cpu.ether_arm64_stats();
  const auto expected_retired = std::uint64_t(per_round) * rounds + 1;
  // Untimed PcMachine::run caps each call at kDefaultRunSteps. Keep each
  // nonfinal grant at a whole loop boundary so every requested data load
  // can still run through the JIT; reserve one step for the final HLT.
  constexpr auto rounds_per_grant = (PcMachine::kDefaultRunSteps - 1) / per_round;
  static_assert(rounds_per_grant != 0, "PcMachine grant must fit a whole guest loop");
  unsigned remaining = rounds, run_grants = 0, max_run_grant = 0;
  const auto start = std::chrono::steady_clock::now();
  while (remaining) {
    const auto batch = std::min(remaining, rounds_per_grant);
    const auto next_remaining = remaining - batch;
    const auto grant = per_round * batch + (next_remaining == 0);
    const auto grant_before = cpu.instructions;
    fixture.machine.run(grant);
    ++run_grants;
    max_run_grant = std::max(max_run_grant, grant);
    ++checks;
    if (cpu.instructions - grant_before != grant || cpu.fault ||
        (next_remaining && (cpu.halted || cpu.eip != code || cpu.regs[Cpu::ECX] != next_remaining))) {
      std::ostringstream why;
      why << "guest run grant diverged fixture=" << fixture.kind << " grant=" << run_grants
          << " expected_grant_retired=" << grant << " observed_grant_retired=" << cpu.instructions - grant_before
          << " expected_total_retired=" << expected_retired
          << " observed_total_retired=" << cpu.instructions - instructions_before
          << " expected_ecx=" << next_remaining << " observed_ecx=" << cpu.regs[Cpu::ECX]
          << " rip=0x" << std::hex << cpu.eip << " flags=0x" << cpu.eflags << std::dec
          << " halted=" << cpu.halted << " fault=" << bool(cpu.fault);
      if (cpu.fault) why << " fault_detail=" << cpu.fault->describe();
      throw std::runtime_error(why.str());
    }
    remaining = next_remaining;
  }
  const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::steady_clock::now() - start).count();
  const auto after = cpu.ether_arm64_stats();
  const auto data_after = memory_state(cpu.memory);
  const auto allocation_after = cpu.memory.metrics();
  constexpr auto expected_flags = 2 | Cpu::IF | Cpu::DF | Cpu::ZF | Cpu::PF;
  ++checks;
  if (!(cpu.halted && !cpu.fault && cpu.regs == expected && cpu.eip == code + plain_loop.size() &&
      cpu.eflags == expected_flags && cpu.instructions - instructions_before == expected_retired)) {
    std::ostringstream why;
    why << "guest architectural state or exact retirement diverged fixture=" << fixture.kind
        << " expected_retired=" << expected_retired << " observed_retired=" << cpu.instructions - instructions_before
        << " expected_halted=1 observed_halted=" << cpu.halted << " expected_fault=0 observed_fault=" << bool(cpu.fault)
        << " expected_rip=0x" << std::hex << code + plain_loop.size() << " observed_rip=0x" << cpu.eip
        << " expected_flags=0x" << expected_flags << " observed_flags=0x" << cpu.eflags;
    for (unsigned reg = 0; reg < expected.size(); ++reg)
      if (cpu.regs[reg] != expected[reg])
        why << " reg[" << std::dec << reg << "] expected=0x" << std::hex << expected[reg]
            << " observed=0x" << cpu.regs[reg];
    if (cpu.fault) why << " fault_detail=" << cpu.fault->describe();
    throw std::runtime_error(why.str());
  }
  require(data_before == data_after && allocation_before.allocated_pages == allocation_after.allocated_pages &&
      allocation_before.allocated_bytes == allocation_after.allocated_bytes &&
      allocation_before.backing_reads == allocation_after.backing_reads &&
      allocation_before.backing_writes == allocation_after.backing_writes &&
      allocation_before.spilled_pages == allocation_after.spilled_pages,
      "read-only guest changed data, materialized pages or consulted backing");
  Measurement m{std::uint64_t(elapsed), cpu.instructions - instructions_before,
      after.steps - before.steps, after.resident_read_hits - before.resident_read_hits,
      after.resident_read_misses - before.resident_read_misses,
      after.ram_read_callbacks - before.ram_read_callbacks, architectural_state(cpu), data_after,
      run_grants, max_run_grant};
  if (require_native) {
    ++checks;
    if (m.native_steps != std::uint64_t(per_round) * rounds ||
        m.hits + m.callbacks != std::uint64_t(loads_per_round) * rounds) {
      std::ostringstream why;
      why << "benchmark did not execute every requested load through the native JIT fixture=" << fixture.kind
          << " expected_native_steps=" << std::uint64_t(per_round) * rounds << " observed_native_steps=" << m.native_steps
          << " expected_loads=" << std::uint64_t(loads_per_round) * rounds
          << " observed_hits=" << m.hits << " observed_callbacks=" << m.callbacks << " observed_misses=" << m.misses;
      throw std::runtime_error(why.str());
    }
  }
  return m;
}
unsigned warm(Fixture& fixture, unsigned offset = 13) {
  auto& cpu = fixture.machine.cpu;
  for (unsigned attempt = 0; attempt < 8; ++attempt) {
    fixture.reset(offset, 8);
    const auto before = architectural_state(cpu), retired = cpu.instructions;
    const auto count = cpu.try_ether_arm64_block(48);
    if (count) return count;
    require(before == architectural_state(cpu) && retired == cpu.instructions,
            "zero-step compilation/fallback changed guest state");
  }
  throw std::runtime_error("native fixture did not compile");
}
void expect_fallback(Fixture& fixture, unsigned offset) {
  auto& cpu = fixture.machine.cpu;
  fixture.reset(offset, 1);
  const auto before = architectural_state(cpu), retired = cpu.instructions, data = memory_state(cpu.memory);
  require(cpu.try_ether_arm64_block(per_round) == 0 && before == architectural_state(cpu) &&
      retired == cpu.instructions && data == memory_state(cpu.memory),
      "rejected callback published a partial guest result");
}
void native_guards() {
  for (const auto* kind : {"seeded_plain", "seeded_patched", "zero_patched", "dense_seeded", "mixed"}) {
    Fixture native(kind), scalar(kind, false);
    warm(native);
    for (unsigned offset : {0U, 7U, 13U, unsigned(page - 16)}) {
      const auto n = run(native, offset, 8, true), s = run(scalar, offset, 8, false);
      require(n.state_digest == s.state_digest && n.data_digest == s.data_digest && n.retired == s.retired,
              "native and interpreter architectural states differ");
    }
    // Exercise more than one default run grant in the normal CTest gate.
    // Short guard cases cannot catch a benchmark that silently hits that cap.
    const auto n = run(native, 13, 10000, true), s = run(scalar, 13, 10000, false);
    require(n.run_grants > 1 && n.state_digest == s.state_digest && n.data_digest == s.data_digest &&
        n.retired == s.retired, "multi-grant native and interpreter states differ");
  }
  Fixture compact("seeded_patched");
  auto& cpu = compact.machine.cpu;
  warm(compact);
  compact.reset(13, 8);
  Cpu::EtherLoopWork work;
  require(cpu.prepare_parallel_ether_arm64_resident_block(48, work), "resident-only prepare failed");
  const auto unchanged = architectural_state(cpu), retired = cpu.instructions;
  work.run();
  require(cpu.retire_ether_arm64_loop(work) == 0 && architectural_state(cpu) == unchanged &&
      cpu.instructions == retired, "ResidentOnly worker accepted compact-only bytes");

  compact.reset(13, 8);
  const auto grant_state = architectural_state(cpu);
  require(cpu.try_ether_arm64_block(1) == 0 && architectural_state(cpu) == grant_state,
          "JIT exceeded a one-instruction grant");
  expect_fallback(compact, page - 3);
  const auto cross_expected = scalar_word(cpu.memory, first + page - 3, 8);
  require(cpu.step() == StepResult::Executed && cpu.regs[Cpu::EAX] == cross_expected,
          "cross-page architectural fallback did not preserve exact bytes");

  cpu.write64(table, remapped | ready);
  run(compact, 13, 8, true);
  cpu.write64(table, (first | ready) & ~0x20ULL);
  expect_fallback(compact, 13);
  require(!(cpu.read64(table) & 0x20) && cpu.step() == StepResult::Executed && (cpu.read64(table) & 0x20),
          "speculative read modified A bits or blocked the architectural update");
  cpu.write64(table, 0);
  expect_fallback(compact, 13);
  require(cpu.step() == StepResult::Faulted && cpu.fault, "unmapped read did not reach the architectural fault");

  Fixture permission("seeded_patched");
  auto& user = permission.machine.cpu;
  for (auto address : {0x1000U, 0x2000U, 0x3000U, 0x3008U, unsigned(table)})
    user.write64(address, user.read64(address) | 4);
  user.write64(table, first | (ready & ~2ULL) | 4); // CPL3 read-only page remains readable.
  user.segments[Cpu::CS] |= 3;
  warm(permission);
  require(user.cpl() == 3 && !(user.read64(table) & 2) &&
          user.regs[Cpu::EAX] == scalar_word(user.memory, first + 13, 8),
          "user read-only page was denied or changed");
  user.write64(table, first | ready); // Revoke user permission after a warm grant.
  expect_fallback(permission, 13);

  Fixture mixed("mixed");
  warm(mixed);
  auto& mixed_cpu = mixed.machine.cpu;
  unsigned device_reads = 0;
  const auto device = second + 13 + 8;
  mixed_cpu.mmio_claim_hook = [=](auto address) { return address >= device && address < device + 4; };
  mixed_cpu.mmio_range_claim_hook = [=](auto start, auto count) {
    return start < device + 4 && (start >= device || device - start < count);
  };
  mixed_cpu.mmio_read_hook = [&](auto address) -> std::optional<std::uint8_t> {
    if (address < device || address >= device + 4) return std::nullopt;
    ++device_reads; return 0xa0 + std::uint8_t(address - device);
  };
  expect_fallback(mixed, 13); // A prior dense load in the same block must not leak state.
  require(!device_reads, "speculative callback accessed MMIO");
}
struct Options {
  bool benchmark = false, validate_fixture = false;
  unsigned iterations = 50000, samples = 3;
  std::string fixture = "all";
};
Options options(int argc, char** argv) {
  Options result;
  for (int i = 1; i < argc; ++i) {
    const std::string key = argv[i];
    if (key == "--benchmark") result.benchmark = true;
    else if (key == "--validate-fixture") result.validate_fixture = true;
    else if ((key == "--iterations" || key == "--samples" || key == "--fixture") && i + 1 < argc) {
      const std::string value = argv[++i];
      if (key == "--iterations") result.iterations = std::stoul(value);
      else if (key == "--samples") result.samples = std::stoul(value);
      else result.fixture = value;
    } else throw std::invalid_argument("unknown or incomplete option");
  }
  require(result.iterations && result.iterations <= 10000000 && result.samples && result.samples <= 31,
          "invalid benchmark bounds");
  return result;
}
void measurements(const Options& option, bool native) {
  const std::vector<std::string> kinds{"seeded_plain", "seeded_patched", "zero_patched", "dense_seeded", "mixed"};
  require(option.fixture == "all" || std::find(kinds.begin(), kinds.end(), option.fixture) != kinds.end(),
          "unknown fixture");
  for (const auto& kind : kinds) {
    if (option.fixture != "all" && option.fixture != kind) continue;
    Fixture fixture(kind, native);
    if (native) warm(fixture);
    run(fixture, 13, 32, native);
    for (unsigned sample = 0; sample < option.samples; ++sample) {
      const auto m = run(fixture, 13, option.iterations, native);
#if defined(MUNDO_X_ETHER_UNIFIED_READ_PROBE)
      constexpr unsigned enabled = MUNDO_X_ETHER_UNIFIED_READ_PROBE;
#else
      constexpr unsigned enabled = 0;
#endif
      std::cout << "{\"status\":\"pass\",\"fixture\":\"" << kind << "\",\"sample\":" << sample
        << ",\"native_arm64\":" << (native ? "true" : "false")
        << ",\"unified_probe\":" << enabled << ",\"bus_bits\":" << MemoryFabric::kRamBusBits
        << ",\"widths\":[1,2,4,8],\"iterations\":" << option.iterations
        << ",\"total_loads\":" << std::uint64_t(loads_per_round) * option.iterations
        << ",\"requested_load_bytes\":" << std::uint64_t(15) * option.iterations
        << ",\"retired\":" << m.retired << ",\"native_steps\":" << m.native_steps
        << ",\"run_grants\":" << m.run_grants << ",\"max_run_grant\":" << m.max_run_grant
        << ",\"hits\":" << m.hits << ",\"misses\":" << m.misses
        << ",\"callbacks\":" << m.callbacks << ",\"elapsed_ns\":" << m.elapsed
        << ",\"state_digest\":\"" << std::hex << m.state_digest
        << "\",\"data_digest\":\"" << m.data_digest << std::dec
        << "\",\"new_retained_pages\":0,\"exact_retirement\":true}\n";
    }
  }
}
}

int main(int argc, char** argv) {
  try {
    const auto option = options(argc, argv);
    if (option.validate_fixture) { measurements(option, false); return 0; }
    if (!Cpu::ether_arm64_host()) return 77;
    if (option.benchmark) measurements(option, true);
    else {
      native_guards();
      std::cout << "ETHER_COMPACT_JIT_PASS checks=" << checks
                << " interpreter_equal=1 exact_grants=1 multi_grant=1 resident_only=1 remap=1 accessed=1 permissions=1 mmio=1\n";
    }
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "ETHER_COMPACT_JIT_FAIL " << error.what() << '\n';
    return 1;
  }
}
