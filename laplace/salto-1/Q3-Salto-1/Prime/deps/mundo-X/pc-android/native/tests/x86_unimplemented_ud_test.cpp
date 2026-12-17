// An encoding the processor lacks reaches the guest as #UD, the way a
// physical CPU answers it, instead of stopping the machine. UD0/UD1 are #UD by
// definition and INT1 (ICEBP) is a #DB trap after the instruction.
#include "../long_mode_guest.hpp"
#include "../x86_cpu.hpp"

#include <array>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
using cosmic_pc::Cpu;
using cosmic_pc::FaultCode;
using cosmic_pc::StepResult;

constexpr std::uint64_t kIdt = 0x20000, kUdHandler = 0x21000, kDbHandler = 0x21100;
constexpr std::uint32_t kEfer = 0xc0000080U;
constexpr std::uint32_t kApicBase = 0x1bU;
constexpr std::uint32_t kStar = 0xc0000081U;
constexpr std::uint32_t kLstar = 0xc0000082U;
constexpr std::uint32_t kCstar = 0xc0000083U;
constexpr std::uint32_t kFmask = 0xc0000084U;
constexpr std::uint32_t kGsBase = 0xc0000101U;
constexpr std::uint32_t kKernelGsBase = 0xc0000102U;
constexpr std::uint64_t kKernel = 0xa000, kUser = 0x11000, kStack = 0x1afe00;
constexpr std::uint64_t kUserGs = 0x18000, kKernelGs = 0x19000;
constexpr std::uint64_t kStarValue = (0x20ULL << 48) | (0x38ULL << 32);
constexpr std::uint64_t kNoncanonical = 0x0000800000000000ULL;
unsigned checks = 0;

void check(bool ok, const char* reason) {
  ++checks;
  if (!ok) throw std::runtime_error(reason);
}

void write(Cpu& cpu, std::uint64_t address, std::initializer_list<std::uint8_t> code) {
  cpu.memory.write_block(address, code.begin(), code.size());
}

void program(Cpu& cpu, std::initializer_list<std::uint8_t> code, std::uint64_t address = kKernel) {
  write(cpu, address, code);
  cpu.eip = address;
  cpu.halted = false;
  cpu.fault.reset();
}

void step(Cpu& cpu) {
  if (cpu.step() != StepResult::Executed)
    throw std::runtime_error(cpu.fault ? cpu.fault->describe() : "unexpected halt");
}

void fault(Cpu& cpu, FaultCode code, const char* reason) {
  const auto regs = cpu.regs;
  const auto segments = cpu.segments;
  const auto flags = cpu.eflags;
  const auto ip = cpu.eip;
  check(cpu.step() == StepResult::Faulted && cpu.fault && cpu.fault->code == code, reason);
  check(cpu.regs == regs && cpu.segments == segments && cpu.eflags == flags && cpu.eip == ip,
        "fault did not preserve architectural state");
}

void boot(Cpu& cpu, std::string_view desired = "long64") {
  const auto disk = cosmic_pc::long_mode_boot_disk();
  cpu.reset();
  cpu.memory.write_block(0x7c00, disk.data(), disk.size());
  cpu.interrupt_hook = [](Cpu& guest, std::uint8_t vector) {
    if (vector != 0x15 || guest.reg16(Cpu::EAX) != 0x2401)
      guest.fail("unexpected BIOS interrupt");
    guest.a20_enabled = true;
    guest.set_reg8(4, 0);
    guest.set_flag(Cpu::CF, false);
    return true;
  };
  for (unsigned i = 0; i < 4000; ++i) {
    if (cpu.mode_name() == desired && cpu.segments[Cpu::SS] == 0x10) {
      cpu.idtr = {0, 0}; // Report the original fault directly in negative cases.
      if (desired == "long64") {
        cpu.write64(0x1000, 0x2007);
        cpu.write64(0x2000, 0x3007);
        cpu.write64(0x3000, 0x0087);
      }
      return;
    }
    step(cpu);
  }
  throw std::runtime_error("did not reach requested mode");
}


void gate(Cpu& cpu, unsigned vector, std::uint64_t handler) {
  const auto at = kIdt + 16ULL * vector;
  const std::uint16_t cs = cpu.segments[Cpu::CS];
  std::array<std::uint8_t, 16> g{};
  g[0] = std::uint8_t(handler); g[1] = std::uint8_t(handler >> 8);
  g[2] = std::uint8_t(cs); g[3] = std::uint8_t(cs >> 8);
  g[5] = 0x8e;  // present, DPL 0, 64-bit interrupt gate
  g[6] = std::uint8_t(handler >> 16); g[7] = std::uint8_t(handler >> 24);
  for (unsigned i = 0; i < 4; ++i) g[8 + i] = std::uint8_t(handler >> (32 + 8 * i));
  cpu.memory.write_block(at, g.data(), g.size());
}

void delivered(Cpu& cpu, std::uint64_t handler, std::uint64_t stacked_rip, const char* what) {
  const auto rsp = cpu.regs[Cpu::ESP];
  const auto r = cpu.step();
  if (r != StepResult::Executed || cpu.fault) std::cerr << "step=" << int(r) << " " << (cpu.fault ? cpu.fault->describe() : std::string("no fault")) << " eip=" << std::hex << cpu.eip << std::dec << "\n"; if (cpu.fault) for (unsigned i = 0; i < cpu.fault->idt_attempt_count; ++i) std::cerr << " attempt v=" << int(cpu.fault->idt_attempts[i].vector) << " " << cpu.fault->idt_attempts[i].failure << "\n";
  check(r == StepResult::Executed && !cpu.fault, what);
  if (cpu.eip != handler || cpu.read64(cpu.regs[Cpu::ESP]) != stacked_rip) std::cerr << std::hex << "eip=" << cpu.eip << " stacked=" << cpu.read64(cpu.regs[Cpu::ESP]) << " rsp=" << cpu.regs[Cpu::ESP] << std::dec << "\n";
  check(cpu.eip == handler, what);
  check(cpu.regs[Cpu::ESP] == rsp - 40 && cpu.read64(cpu.regs[Cpu::ESP]) == stacked_rip, what);
}

void run() {
  Cpu cpu(4U << 20);
  boot(cpu);
  cpu.idtr = {16 * 32 - 1, kIdt};
  gate(cpu, 6, kUdHandler);
  gate(cpu, 1, kDbHandler);
  write(cpu, kUdHandler, {0xf4});
  write(cpu, kDbHandler, {0xf4});
  const auto fresh = [&](std::initializer_list<std::uint8_t> code) {
    program(cpu, code);
    cpu.regs[Cpu::ESP] = kStack;
  };
  // FEMMS (3DNow!, AMD only): no Intel processor has it.
  fresh({0x0f, 0x0e});
  delivered(cpu, kUdHandler, kKernel, "an unimplemented encoding must become #UD at the instruction");
  check(cpu.unimplemented_ud_total() == 1 && cpu.unimplemented_ud()[0].opcode == 0x0f0e &&
            cpu.unimplemented_ud()[0].count == 1 && cpu.unimplemented_ud()[0].rip == kKernel,
        "the diagnostic must name the encoding that became #UD");
  fresh({0x0f, 0x0e});
  delivered(cpu, kUdHandler, kKernel, "the same encoding again");
  check(cpu.unimplemented_ud_total() == 2 && cpu.unimplemented_ud()[0].count == 2 && !cpu.unimplemented_ud()[1].count,
        "one entry per distinct encoding, counted");
  fresh({0x0f, 0xb9, 0xc0});
  delivered(cpu, kUdHandler, kKernel, "UD1 is #UD");
  fresh({0x0f, 0xff, 0xc0});
  delivered(cpu, kUdHandler, kKernel, "UD0 is #UD");
  check(cpu.unimplemented_ud_total() == 2, "UD0/UD1 are architectural #UD, not unimplemented encodings");
  fresh({0xf1, 0x90});
  delivered(cpu, kDbHandler, kKernel + 1, "INT1 is a #DB trap after the instruction");
  std::cout << "X86_UNIMPLEMENTED_UD_PASS checks=" << checks << " femms_ud=1 ud0=1 ud1=1 int1_db=1\n";
}
}  // namespace

int main() {
  try {
    run();
  } catch (const std::exception& error) {
    std::cerr << "X86_UNIMPLEMENTED_UD_FAIL " << error.what() << '\n';
    return 1;
  }
}
