// What the Intel-compatible profile declares about the processor, one promise
// at a time: each must change exactly its own CPUID bits and registers, and
// the baseline must stay the processor Windows has been booting on.
#include "../x86_cpu.hpp"

#include <array>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>

namespace {
using cosmic_pc::Cpu;
using cosmic_pc::FaultCode;
using cosmic_pc::StepResult;
using Registers = std::array<std::uint32_t, 4>;
using Leaf = std::pair<std::uint32_t, std::uint32_t>;
unsigned checks = 0;

void need(bool ok, const std::string& why) {
  ++checks;
  if (!ok) throw std::runtime_error(why);
}

Registers cpuid(Cpu& cpu, std::uint32_t leaf, std::uint32_t subleaf = 0) {
  cpu.reset(0, 0x1000);
  cpu.memory.write_block(0x1000, std::array<std::uint8_t, 2>{0x0f, 0xa2}.data(), 2);
  cpu.regs[Cpu::EAX] = leaf;
  cpu.regs[Cpu::ECX] = subleaf;
  if (cpu.step() != StepResult::Executed) throw std::runtime_error("CPUID did not execute");
  return {std::uint32_t(cpu.regs[Cpu::EAX]), std::uint32_t(cpu.regs[Cpu::EBX]),
          std::uint32_t(cpu.regs[Cpu::ECX]), std::uint32_t(cpu.regs[Cpu::EDX])};
}

// Every leaf the profile answers, and one past each end.
std::map<Leaf, Registers> sweep(Cpu& cpu) {
  std::map<Leaf, Registers> all;
  for (std::uint32_t leaf = 0; leaf <= 0x20; ++leaf)
    for (std::uint32_t subleaf = 0; subleaf < 3; ++subleaf) all[{leaf, subleaf}] = cpuid(cpu, leaf, subleaf);
  for (std::uint32_t leaf = 0x40000000U; leaf <= 0x40000006U; ++leaf) all[{leaf, 0}] = cpuid(cpu, leaf);
  for (std::uint32_t leaf = 0x80000000U; leaf <= 0x80000009U; ++leaf) all[{leaf, 0}] = cpuid(cpu, leaf);
  return all;
}

Cpu windows_cpu(const Cpu::Declared& declared = {}) {
  Cpu cpu;
  cpu.use_windows_x64_profile();
  cpu.configure_topology({8, 2}, 3);
  cpu.declare(declared);
  return cpu;
}

// The leaves that differ from the baseline, as (leaf, subleaf) -> xor of the four registers.
std::map<Leaf, Registers> difference(const Cpu::Declared& declared) {
  auto base_cpu = windows_cpu();
  auto cpu = windows_cpu(declared);
  const auto base = sweep(base_cpu), changed = sweep(cpu);
  std::map<Leaf, Registers> delta;
  for (const auto& [leaf, registers] : base) {
    const auto& now = changed.at(leaf);
    Registers bits{};
    bool any = false;
    for (unsigned i = 0; i < 4; ++i) any |= (bits[i] = registers[i] ^ now[i]) != 0;
    if (any) delta[leaf] = bits;
  }
  return delta;
}

struct MsrResult { StepResult step; std::uint64_t value; bool fault; FaultCode code; };

MsrResult msr(Cpu& cpu, std::uint32_t number, bool write, std::uint64_t value = 0) {
  cpu.reset(0, 0x1000);
  cpu.memory.write_block(0x1000, std::array<std::uint8_t, 2>{0x0f, std::uint8_t(write ? 0x30 : 0x32)}.data(), 2);
  cpu.regs[Cpu::ECX] = number;
  cpu.regs[Cpu::EAX] = std::uint32_t(value);
  cpu.regs[Cpu::EDX] = std::uint32_t(value >> 32);
  const auto step = cpu.step();
  MsrResult result{step, (cpu.regs[Cpu::EDX] << 32) | std::uint32_t(cpu.regs[Cpu::EAX]), cpu.fault.has_value(),
                   cpu.fault ? cpu.fault->code : FaultCode{}};
  cpu.fault.reset();
  return result;
}

void baseline() {
  auto cpu = windows_cpu();
  need(cpuid(cpu, 1)[0] == 0x0001067aU, "the baseline is family 6, model 23, stepping 10");
  need(cpuid(cpu, 6) == Registers{}, "the baseline declares no power management");
  const auto features = cpuid(cpu, 7);
  need(features[1] == 0x20080100U && features[3] == 0, "the baseline has BMI2, ADX and SHA only");
  need(cpuid(cpu, 0x80000007U) == Registers{}, "the baseline does not declare an invariant counter");
  need(!(cpuid(cpu, 1)[2] & (1U << 31)), "the processor never says it runs under a hypervisor");
  need(cpuid(cpu, 0x40000000U) == Registers{}, "the software range has no interface");
  const auto read = msr(cpu, Cpu::kArchCapabilitiesMsr, false);
  need(read.step != StepResult::Executed && read.fault && read.code == FaultCode::UnsupportedState,
       "a register CPUID does not enumerate stops the machine instead of inventing a value");
  need(difference({}).empty(), "declaring nothing changes nothing");
}

void each_promise() {
  Cpu::Declared declared;
  declared.invariant_timestamp = true;
  auto delta = difference(declared);
  need(delta.size() == 1 && delta.at({0x80000007U, 0}) == Registers{0, 0, 0, 1U << 8},
       "an invariant counter is CPUID.80000007H:EDX[8] and nothing else");

  declared = {};
  declared.apic_timer_always_running = true;
  delta = difference(declared);
  need(delta.size() == 3, "leaf 6 ignores its subleaf");
  for (std::uint32_t subleaf = 0; subleaf < 3; ++subleaf)
    need(delta.at({6, subleaf}) == Registers{1U << 2, 0, 0, 0}, "an always-running APIC timer is CPUID.06H:EAX[2]");

  declared = {};
  declared.fast_strings = true;
  delta = difference(declared);
  need(delta.size() == 1 && delta.at({7, 0}) == Registers{0, 1U << 9, 0, 1U << 4},
       "fast strings are ERMS and FSRM in leaf 7 subleaf 0 only");

  declared = {};
  declared.no_transient_leaks = true;
  delta = difference(declared);
  need(delta.size() == 1 && delta.at({7, 0}) == Registers{0, 0, 0, 1U << 29},
       "the capabilities register is enumerated by CPUID.07H:EDX[29]");

  declared = {};
  declared.signature = 0x000c0696U;
  delta = difference(declared);
  need(delta.size() == 3, "leaf 1 ignores its subleaf");
  for (std::uint32_t subleaf = 0; subleaf < 3; ++subleaf)
    need(delta.at({1, subleaf}) == Registers{0x0001067aU ^ 0x000c0696U, 0, 0, 0},
         "the signature is CPUID.01H:EAX and nothing else");
  auto cpu = windows_cpu(declared);
  const auto signature = cpuid(cpu, 1)[0];
  need(((signature >> 8) & 15U) == 6 && ((((signature >> 16) & 15U) << 4) | ((signature >> 4) & 15U)) == 0xc9 &&
       (signature & 15U) == 6, "the new signature reads as family 6, model C9h, stepping 6");
}

void capabilities_register() {
  Cpu::Declared declared;
  declared.no_transient_leaks = true;
  auto cpu = windows_cpu(declared);
  const auto read = msr(cpu, Cpu::kArchCapabilitiesMsr, false);
  need(read.step == StepResult::Executed && !read.fault && read.value == Cpu::kArchCapabilities,
       "the declared register reads its value");
  need((read.value & 1U) && (read.value & (1U << 4)) && (read.value & (1U << 5)) && !(read.value & (1U << 1)) &&
       !(read.value & (1U << 7)), "RDCL_NO, SSB_NO and MDS_NO without IBRS_ALL or TSX_CTRL");
  need(cpu.declared_use().arch_capabilities_reads == 1, "the read is counted");
  const auto write = msr(cpu, Cpu::kArchCapabilitiesMsr, true, 0);
  need(write.step != StepResult::Executed && write.fault && write.code == FaultCode::ProtectionFault,
       "the register is read-only: a write is #GP");
  need(cpu.declared_use().arch_capabilities_reads == 1, "a refused write is not a read");

  // Outside the Windows profile nothing is declared, whatever was asked.
  Cpu plain;
  plain.declare(declared);
  need(cpuid(plain, 7)[3] == 0 && cpuid(plain, 0x80000007U) == Registers{} && cpuid(plain, 1)[0] == 0x00000663U,
       "only the Intel-compatible profile declares");
  const auto absent = msr(plain, Cpu::kArchCapabilitiesMsr, false);
  need(absent.fault && absent.code == FaultCode::UnsupportedState, "and its register does not exist");
}

void evidence() {
  Cpu::Declared everything;
  everything.invariant_timestamp = everything.apic_timer_always_running = true;
  everything.fast_strings = everything.no_transient_leaks = true;
  auto cpu = windows_cpu(everything);
  cpuid(cpu, 6);
  cpuid(cpu, 6);
  cpuid(cpu, 0x80000007U);
  need(cpu.declared_use().power_leaf_queries == 2 && cpu.declared_use().advanced_power_leaf_queries == 1,
       "queries of the declaring leaves are counted");
  cpu.reset(0, 0x1000);
  // RDTSC, RDTSCP, MOV CR3,RAX.
  cpu.memory.write_block(0x1000, std::array<std::uint8_t, 8>{0x0f, 0x31, 0x0f, 0x01, 0xf9, 0x0f, 0x22, 0xd8}.data(), 8);
  cpu.regs[Cpu::EAX] = 0x5000;
  const auto before = cpu.declared_use();
  need(cpu.step() == StepResult::Executed, "RDTSC executes");
  cpu.regs[Cpu::EAX] = 0x5000;
  need(cpu.step() == StepResult::Executed, "RDTSCP executes");
  cpu.regs[Cpu::EAX] = 0x5000;
  need(cpu.step() == StepResult::Executed, "MOV CR3 executes");
  need(cpu.declared_use().timestamp_reads == before.timestamp_reads + 2 &&
       cpu.declared_use().address_space_loads == before.address_space_loads + 1 && cpu.cr3 == 0x5000,
       "counter reads and address-space loads are counted");
  // The promises themselves never change what an instruction does.
  auto plain = windows_cpu();
  plain.reset(0, 0x1000);
  plain.memory.write_block(0x1000, std::array<std::uint8_t, 2>{0x0f, 0x31}.data(), 2);
  cpu.reset(0, 0x1000);
  cpu.memory.write_block(0x1000, std::array<std::uint8_t, 2>{0x0f, 0x31}.data(), 2);
  plain.instructions = cpu.instructions = 1000;
  need(plain.step() == StepResult::Executed && cpu.step() == StepResult::Executed &&
       plain.regs[Cpu::EAX] == cpu.regs[Cpu::EAX] && plain.regs[Cpu::EDX] == cpu.regs[Cpu::EDX],
       "the counter reads the same whatever is declared");
}
}  // namespace

int main() {
  try {
    baseline();
    each_promise();
    capabilities_register();
    evidence();
    std::cout << "DECLARED_IDENTITY_PASS checks=" << checks << '\n';
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "DECLARED_IDENTITY_FAIL " << error.what() << '\n';
    return 1;
  }
}
