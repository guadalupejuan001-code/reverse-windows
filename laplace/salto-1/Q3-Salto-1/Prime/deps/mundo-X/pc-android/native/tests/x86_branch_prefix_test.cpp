// Near branches with 66h in 64-bit mode. Intel ignores the operand-size
// override there: the TLS general-dynamic sequence compilers emit
// (66 66 48 E8 call __tls_get_addr, or 66 48 FF 15 through the GOT with
// -fno-plt) must call with a 64-bit target and an 8-byte return address.
#include "../pc_machine.hpp"

#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <stdexcept>

namespace {
using cosmic_pc::Cpu;
using cosmic_pc::PcMachine;
using cosmic_pc::StepResult;

constexpr std::uint64_t entry = 0xa000;
constexpr std::uint64_t stack = 0xc000;

void check(bool ok, const char* description) {
    if (!ok) throw std::runtime_error(description);
}

void load(Cpu& cpu, std::initializer_list<std::uint8_t> code) {
    cpu.memory.write_block(entry, code.begin(), code.size());
    cpu.eip = entry;
    cpu.regs[Cpu::ESP] = stack;
    cpu.halted = false;
    cpu.fault.reset();
}

void one(Cpu& cpu) {
    if (cpu.step() != StepResult::Executed || cpu.fault)
        throw std::runtime_error(cpu.fault ? cpu.fault->describe() : "unexpected halt");
}

void enter_long(PcMachine& machine) {
    machine.boot_long_mode_demo();
    machine.run(4000);
    check(machine.cpu.is_long_mode() && machine.cpu.halted && !machine.cpu.fault,
          "failed to boot the x64 fixture");
}
}  // namespace

int main() {
    try {
        PcMachine machine(4U << 20);
        enter_long(machine);
        auto& c = machine.cpu;
        // A target whose upper bits a 16-bit branch would lose.
        constexpr std::uint64_t far_target = 0x12345678;

        // data16 rex.W call [rip+0x10]   (66 48 FF 15 disp32), 8 bytes long.
        load(c, {0x66, 0x48, 0xff, 0x15, 0x10, 0, 0, 0});
        c.write64(entry + 8 + 0x10, far_target);
        one(c);
        check(c.eip == far_target, "66 48 FF /2: target");
        check(c.regs[Cpu::ESP] == stack - 8, "66 48 FF /2: 8-byte push");
        check(c.read64(stack - 8) == entry + 8, "66 48 FF /2: return address");

        // data16 data16 rex.W call rel32 (66 66 48 E8 rel32), 8 bytes long.
        load(c, {0x66, 0x66, 0x48, 0xe8, 0x00, 0x01, 0x00, 0x00});
        one(c);
        check(c.eip == entry + 8 + 0x100, "66 66 48 E8: rel32 target");
        check(c.regs[Cpu::ESP] == stack - 8 && c.read64(stack - 8) == entry + 8, "66 66 48 E8: return");

        // data16 call [rip] without REX.W still calls with 64 bits (Intel).
        load(c, {0x66, 0xff, 0x15, 0x00, 0, 0, 0});
        c.write64(entry + 7, far_target);
        one(c);
        check(c.eip == far_target && c.regs[Cpu::ESP] == stack - 8, "66 FF /2 without REX.W");

        // data16 jmp [rip]: 64-bit target, no push.
        load(c, {0x66, 0xff, 0x25, 0x00, 0, 0, 0});
        c.write64(entry + 7, far_target);
        one(c);
        check(c.eip == far_target && c.regs[Cpu::ESP] == stack, "66 FF /4");

        // data16 ret: pops 8 bytes.
        load(c, {0x66, 0xc3});
        c.regs[Cpu::ESP] = stack - 8;
        c.write64(stack - 8, far_target);
        one(c);
        check(c.eip == far_target && c.regs[Cpu::ESP] == stack, "66 C3");
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << "\n";
        return 1;
    }
    std::cout << "X86_BRANCH_PREFIX_PASS 5\n";
    return 0;
}
