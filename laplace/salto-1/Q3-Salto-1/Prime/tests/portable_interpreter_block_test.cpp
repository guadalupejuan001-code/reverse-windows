#include "c06_motherboard.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {

using cosmic_pc::Cpu;
using cosmic_pc::PcMachine;
using cosmic_pc::StepResult;
using Clock = std::chrono::steady_clock;

constexpr std::uint64_t entry = 0xa000;

void require(bool condition, const char* reason) {
    if (!condition) throw std::runtime_error(reason);
}

struct Loop {
    std::vector<std::uint8_t> code;
    unsigned round_steps;
    bool bitwise;
};

Loop make_loop(bool bitwise, bool narrow_mask = false) {
    Loop loop;
    if (bitwise) {
        loop = {{0x48,0x35,0xa5,0x43,0x65,0x87,  // XOR RAX, sign-extended imm32.
                 0x48,0x25,0xf7,0xff,0xff,0xff,  // AND RAX, -9.
                 0x48,0x0d,0x08,0x00,0x00,0x00}, // OR RAX, 8.
                5, true};
    } else {
        loop = {{0x48,0x01,0xc8,                  // ADD RAX, RCX.
                 0x48,0x35,0xa5,0x43,0x65,0x87}, // XOR RAX, sign-extended imm32.
                4, false};
    }
    if (narrow_mask) loop.code.erase(loop.code.begin() + 6); // AND EAX zero-extends its result.
    loop.code.insert(loop.code.end(), {0x48,0xff,0xc9,0x75}); // DEC RCX; JNZ rel8.
    loop.code.push_back(static_cast<std::uint8_t>(0U - loop.code.size() - 1));
    loop.code.push_back(0xf4);                   // HLT.
    return loop;
}

void prepare(PcMachine& machine, const Loop& loop, unsigned rounds, bool batched) {
    machine.boot_long_mode_demo();
    machine.run(4096);
    auto& cpu = machine.cpu;
    require(cpu.is_long_mode() && cpu.halted && !cpu.fault, "could not boot guest into long mode");
    cpu.memory.write_block(entry, loop.code.data(), loop.code.size());
    cpu.eip = entry;
    cpu.halted = false;
    cpu.eflags = 2 | Cpu::CF | Cpu::DF | Cpu::OF;
    cpu.regs[Cpu::EAX] = 0x1020'3040'a1b2'c3d4ULL;
    cpu.regs[Cpu::ECX] = rounds;
    cpu.enable_page_translation_cache();
    cpu.enable_ether_arm64_blocks(false);
    if (batched) machine.enable_boot_acceleration();
}

void compare_state(const Cpu& scalar, const Cpu& batched) {
    require(scalar.regs == batched.regs && scalar.eflags == batched.eflags &&
                scalar.eip == batched.eip && scalar.instructions == batched.instructions &&
                scalar.halted == batched.halted && scalar.clock_cycles() == batched.clock_cycles() &&
                scalar.last_decoded_bytes() == batched.last_decoded_bytes(),
            "portable block altered registers, flags, RIP, clock or instruction retirement");
}

void scalar_steps(Cpu& cpu, unsigned steps) {
    for (unsigned i = 0; i < steps; ++i)
        require(cpu.step() != StepResult::Faulted, "scalar reference faulted");
}

struct Sample {
    std::int64_t elapsed_ns;
    std::uint64_t retired;
};

Sample run(PcMachine& machine, const Loop& loop, unsigned rounds) {
    auto& cpu = machine.cpu;
    const auto before = cpu.instructions;
    const auto expected = std::uint64_t(loop.round_steps) * rounds + 1;
    const auto begin = Clock::now();
    while (!cpu.halted && !cpu.fault && cpu.instructions - before < expected) {
        const auto remaining = static_cast<unsigned>(std::min<std::uint64_t>(
            expected - (cpu.instructions - before), 4096));
        const auto previous = cpu.instructions;
        machine.run(remaining);
        require(cpu.instructions > previous, "guest stopped before completing its block");
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - begin);
    require(!cpu.fault && cpu.halted && cpu.eip == entry + loop.code.size() &&
                cpu.instructions - before == expected && cpu.regs[Cpu::ECX] == 0 && cpu.flag(Cpu::ZF),
            "guest retired an incorrect loop, branch or final state");
    return {elapsed.count(), expected};
}

void compare_loop(const Loop& loop, unsigned rounds, bool benchmark) {
    PcMachine scalar(4U << 20), portable(4U << 20);
    prepare(scalar, loop, rounds, false);
    prepare(portable, loop, rounds, true);
    const auto scalar_sample = run(scalar, loop, rounds);
    const auto portable_sample = run(portable, loop, rounds);
    compare_state(scalar.cpu, portable.cpu);

    const auto& stats = portable.cpu.state_vector_interpreter_stats();
    require(portable.cpu.ether_arm64_stats().steps == 0 && stats.blocks > 0 &&
                stats.steps > 0 && stats.steps <= portable_sample.retired,
            "normal machine dispatch never used the portable interpreter");
    if (loop.bitwise) {
        require(stats.bitwise_projected_steps >= portable_sample.retired / 2 &&
                    stats.bitwise_projected_steps <= stats.projected_steps,
                "bitwise recurrence failed to project a majority of the loop");
    } else {
        require(stats.decoded_steps >= portable_sample.retired / 2 && stats.projected_steps == 0,
                "mixed loop failed to use decoded blocks without a projection");
    }

    std::cout << (benchmark ? "PORTABLE_INTERPRETER_SAMPLE" : "PORTABLE_INTERPRETER_PASS")
              << " workload=" << (loop.bitwise ? "bitwise" : "mixed")
              << " retired=" << portable_sample.retired << " blocks=" << stats.blocks
              << " decoded=" << stats.decoded_steps << " projected=" << stats.projected_steps
              << " scalar_ns=" << scalar_sample.elapsed_ns << " portable_ns=" << portable_sample.elapsed_ns << '\n';
}

void check_modified_code() {
    const auto loop = make_loop(true);
    PcMachine scalar(4U << 20), portable(4U << 20);
    prepare(scalar, loop, 100, false);
    prepare(portable, loop, 100, false);
    scalar_steps(scalar.cpu, loop.round_steps);
    scalar_steps(portable.cpu, loop.round_steps);
    require(portable.cpu.eip == entry, "guest did not take the backedge");

    const auto budget = 5 * loop.round_steps + 1;
    require(portable.cpu.try_state_vector_batch(budget, Clock::now() - std::chrono::milliseconds(1)) == 0,
            "expired deadline allowed a block to begin");
    compare_state(scalar.cpu, portable.cpu);

    const auto compare_batch = [&] {
        const auto count = portable.cpu.try_state_vector_batch(budget);
        require(count == 5 * loop.round_steps && count <= budget,
                "portable block did not honor its exact step limit");
        scalar_steps(scalar.cpu, count);
        compare_state(scalar.cpu, portable.cpu);
    };
    compare_batch();
    scalar.cpu.write8(entry + 2, 0xa4);
    portable.cpu.write8(entry + 2, 0xa4); // Change XOR after the previous block and backedge.
    compare_batch();
    std::cout << "PORTABLE_INTERPRETER_CODE_REVALIDATION_PASS budget=" << budget << '\n';
}

void check_decoded_batch_limit() {
    constexpr unsigned limit = 32'768;
    const auto loop = make_loop(false);
    PcMachine scalar(4U << 20), portable(4U << 20);
    prepare(scalar, loop, 30'000, false);
    prepare(portable, loop, 30'000, false);
    for (auto* machine : {&scalar, &portable}) {
        scalar_steps(machine->cpu, loop.round_steps);
        require(machine->cpu.eip == entry, "mixed loop did not take the backedge");
    }

    const auto compare_batch = [&](unsigned budget, unsigned expected) {
        const auto before = portable.cpu.instructions;
        const auto stats_before = portable.cpu.state_vector_interpreter_stats();
        const auto retired = portable.cpu.try_state_vector_batch(budget);
        require(retired == expected && portable.cpu.instructions - before == expected &&
                    portable.cpu.eip == entry,
                "mixed loop retired the wrong number of steps for its decoded-block grant");
        const auto& stats = portable.cpu.state_vector_interpreter_stats();
        require(stats.blocks == stats_before.blocks + 1 &&
                    stats.decoded_steps - stats_before.decoded_steps == expected &&
                    stats.steps - stats_before.steps == expected &&
                    stats.largest_decoded_batch_steps == std::max(stats_before.largest_decoded_batch_steps, expected) &&
                    stats.projected_steps == 0 &&
                    portable.cpu.ether_arm64_stats().steps == 0,
                "decoded block was not credited entirely to the portable interpreter");
        scalar_steps(scalar.cpu, expected);
        compare_state(scalar.cpu, portable.cpu);
    };
    compare_batch(limit, limit);
    compare_batch(2 * limit, limit);
    compare_batch(171, 168);
    std::cout << "PORTABLE_INTERPRETER_BATCH_LIMIT_PASS steps=" << limit
              << " larger_budget=" << 2 * limit << " restricted_budget=171 restricted_steps=168\n";
}

void check_motherboard_dispatch() {
    constexpr unsigned limit = 32'768;
    const auto loop = make_loop(false);
    PcMachine scalar(4U << 20), portable(4U << 20);
    prepare(scalar, loop, 10'000, false);
    prepare(portable, loop, 10'000, true);
    for (auto* machine : {&scalar, &portable}) {
        scalar_steps(machine->cpu, loop.round_steps);
        require(machine->cpu.eip == entry, "mixed loop did not take the backedge");
    }
    reverse_windows::PcMotherboardC06 scalar_board(scalar), portable_board(portable);
    for (auto* board : {&scalar_board, &portable_board}) {
        board->enable_active_clock([] { return Clock::time_point{}; });
        board->enable_execution_target();
        board->run(limit, Clock::now() + std::chrono::seconds(2));
    }
    compare_state(scalar.cpu, portable.cpu);
    const auto& stats = portable.cpu.state_vector_interpreter_stats();
    require(stats.blocks == 1 && stats.decoded_steps == limit && stats.steps == limit &&
                stats.largest_decoded_batch_steps == limit && stats.projected_steps == 0 &&
                portable.cpu.ether_arm64_stats().steps == 0 && portable.cpu.eip == entry,
            "motherboard did not execute one full portable decoded batch");
    std::cout << "PORTABLE_INTERPRETER_MOTHERBOARD_GRANT_PASS steps=" << limit << '\n';
}

} // namespace

int main(int argc, char** argv) {
    try {
        const bool benchmark = argc == 2 && std::string_view(argv[1]) == "--benchmark";
        if (argc != 1 && !benchmark) return 2;
        const auto rounds = benchmark ? 250'000U : 2001U;
        for (bool bitwise : {false, true}) compare_loop(make_loop(bitwise), rounds, benchmark);
        if (!benchmark) compare_loop(make_loop(true, true), rounds, false);
        check_modified_code();
        check_decoded_batch_limit();
        check_motherboard_dispatch();
    } catch (const std::exception& error) {
        std::cerr << "PORTABLE_INTERPRETER_FAIL " << error.what() << '\n';
        return 1;
    }
}
