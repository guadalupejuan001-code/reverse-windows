#include <pc_machine.hpp>
#include <array>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
using cosmic_pc::Cpu;
using cosmic_pc::PcMachine;
using cosmic_pc::StepResult;
constexpr std::uint64_t code = 0x40000;
constexpr unsigned blocks = 8192, stride = 16;
void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}
void emit(Cpu& cpu, std::uint64_t address, std::initializer_list<std::uint8_t> bytes) {
    cpu.memory.write_block(address, bytes.begin(), bytes.size());
}
void boot(PcMachine& machine, bool native, bool long_mode) {
    if (long_mode) {
        machine.boot_long_mode_demo();
        machine.run(4000);
        require(machine.cpu.is_long_mode() && machine.cpu.halted && !machine.cpu.fault,
                "long-mode fixture failed");
        machine.cpu.halted = false;
    } else {
        machine.boot_demo();
        auto& cpu = machine.cpu;
        cpu.reset(0, 0x1000);
        cpu.a20_enabled = true;
        cpu.gdtr = {0x37, 0x3000};
        cpu.write64(0x3020, 0x00cf9a000000ffffULL);
        cpu.write64(0x3028, 0x00cf92010000ffffULL);
        cpu.write64(0x3030, 0x00cf92020000ffffULL);
        emit(cpu, 0x1000, {0xb8,0x11,0,0x0f,0x22,0xc0,0x66,0xea,0,0x20,0,0,0x20,0});
        emit(cpu, 0x2000, {0x66,0xb8,0x28,0,0x8e,0xd8,0x66,0xb8,0x30,0,0x8e,0xd0,0x90});
        for (unsigned i = 0; i < 8; ++i)
            require(cpu.step() == StepResult::Executed, "protected-mode fixture failed");
        require(std::string(cpu.mode_name()) == "protected32", "incorrect protected-mode descriptor");
    }
    auto& cpu = machine.cpu;
    cpu.eip = code;
    cpu.regs[Cpu::ESP] = 0x19000;
    cpu.eflags = 2;
    cpu.enable_page_translation_cache();
    cpu.enable_ether_arm64_blocks(native);
}
void same(const Cpu& native, const Cpu& scalar) {
    require(native.regs == scalar.regs && native.eflags == scalar.eflags &&
            native.eip == scalar.eip && native.instructions == scalar.instructions &&
            !native.fault && !scalar.fault && !native.halted && !scalar.halted,
            "cache transition changed guest registers, flags or retirement");
}
void run(bool long_mode) {
    PcMachine native(4U << 20), scalar(4U << 20);
    boot(native, true, long_mode);
    boot(scalar, false, long_mode);
    auto& cpu = native.cpu;
    auto& reference = scalar.cpu;
    std::vector<std::uint8_t> bytes(blocks * stride, 0x90);
    for (unsigned i = 0; i < blocks; ++i) {
        bytes[i * stride] = 0x0f;
        bytes[i * stride + 1] = 0xa2; // CPUID: known scalar boundary.
    }
    cpu.memory.write_block(code, bytes.data(), bytes.size());
    reference.memory.write_block(code, bytes.data(), bytes.size());
    for (unsigned round = 0; round < 2; ++round) {
        const auto before = cpu.ether_arm64_stats();
        for (unsigned i = 0; i < blocks; ++i) {
            cpu.eip = reference.eip = code + i * stride;
            cpu.regs[Cpu::EAX] = reference.regs[Cpu::EAX] = 0;
            const auto steps = cpu.instructions;
            require(cpu.try_ether_arm64_block(2) == 0 && cpu.instructions == steps,
                    "negative lookup retired guest work");
            require(cpu.step() == StepResult::Executed && reference.step() == StepResult::Executed,
                    "CPUID scalar fallback failed");
            same(cpu, reference);
        }
        const auto cache = cpu.ether_arm64_virtual_stats();
        require(cache.allocated_sets == 8192 && cache.decoded_block_payloads == 0 &&
                cache.decoded_block_payload_bytes == 0 && cache.cache_metadata_bytes < (16U << 20),
                "negative-only guest materialized decoded payloads");
        if (round)
            require(cpu.ether_arm64_stats().unsupported_block_fallbacks == before.unsupported_block_fallbacks &&
                    cpu.ether_arm64_stats().translated == before.translated,
                    "unchanged negative guest code was decoded or compiled again");
    }
    const auto execute_positive = [&](std::initializer_list<std::uint8_t> instructions) {
        emit(cpu, code, instructions);
        emit(reference, code, instructions);
        cpu.eip = reference.eip = code;
        cpu.regs[Cpu::ECX] = reference.regs[Cpu::ECX] = 0x12345678;
        require(cpu.try_ether_arm64_block(2) == 2, "negative-to-positive guest code did not become native");
        require(reference.step() == StepResult::Executed && reference.step() == StepResult::Executed,
                "positive scalar reference failed");
        same(cpu, reference);
        require(cpu.ether_arm64_virtual_stats().decoded_block_payloads == 1,
                "positive guest block has no payload or leaked the previous one");
    };
    execute_positive({0x8b,0xc1,0x8b,0xd0,0xf4});
    emit(cpu, code, {0x0f,0xa2,0xf4});
    emit(reference, code, {0x0f,0xa2,0xf4});
    cpu.eip = reference.eip = code;
    cpu.regs[Cpu::EAX] = reference.regs[Cpu::EAX] = 0;
    require(!cpu.try_ether_arm64_block(2) && cpu.ether_arm64_virtual_stats().decoded_block_payloads == 0,
            "positive-to-negative self modification retained its payload or executed stale code");
    require(cpu.step() == StepResult::Executed && reference.step() == StepResult::Executed,
            "modified CPUID fallback failed");
    same(cpu, reference);
    execute_positive({0x31,0xc0,0x8b,0xd1,0xf4});
    const auto before_clear = cpu.ether_arm64_virtual_stats();
    const auto released = cpu.trim_ether_arm64_cache();
    const auto after_clear = cpu.ether_arm64_virtual_stats();
    require(released == before_clear.cache_metadata_bytes - after_clear.cache_metadata_bytes &&
            !after_clear.allocated_sets && !after_clear.decoded_block_payloads,
            "trim released-byte accounting omitted decoded payloads");
    same(cpu, reference);
    execute_positive({0x8b,0xc1,0x8b,0xd0,0xf4});
    std::cout << "JIT_CACHE_LAZY_GUEST_PASS mode=" << (long_mode ? "long64" : "protected32")
              << " negative_blocks=8192 negative_replay=8192 selfmod_positive_negative=1"
                 " exact_registers=1 exact_flags=1 exact_retirement=1 trim_payload_accounting=1\n";
}
#endif
} // namespace
int main() {
#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
    try { run(true); run(false); }
    catch (const std::exception& error) { std::cerr << "JIT_CACHE_LAZY_GUEST_FAIL " << error.what() << '\n'; return 1; }
#else
    std::cout << "JIT_CACHE_LAZY_GUEST_SKIP requires_aarch64=1\n";
    return 77;
#endif
}
