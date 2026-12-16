// The translated-block cache governor (PcMotherboardC06::govern_jit_caches).
//
// plan: which caches are dropped for a given budget and recent use.
// trim: the same guest program with and without a tiny budget must retire the
// same instructions and end in the same state. On an ARM64 host the governed
// run really drops and refills the cache many times; on other hosts there is
// no translated-block cache and both runs use the interpreter.
// hot: a loop that stays hot while a stream of one-shot blocks fills the
// cache. Over budget, the governor drops only the blocks a processor did not
// use since the previous check: the hot loop is not translated again.
#include "c06_motherboard.hpp"

#include <array>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using cosmic_pc::PcMachine;
using reverse_windows::PcMotherboardC06;

namespace {
using Board = PcMotherboardC06;
using Caches = std::array<Board::JitCacheSample, Board::kJitCacheProcessors>;
using Order = std::array<unsigned, Board::kJitCacheProcessors>;
constexpr std::uint64_t kMiB = std::uint64_t{1} << 20;

void require(bool condition, const std::string& problem) {
    if (!condition) throw std::runtime_error(problem);
}

void plan() {
    Caches caches{};
    Order order{};
    // The 2026-12-07 phone run: sixteen warm caches, three busy processors.
    for (unsigned id = 0; id < 16; ++id) caches[id] = {126 * kMiB, 40'000'000 + id};
    caches[0].recent_steps = 3'600'000'000;
    caches[2].recent_steps = 670'000'000;
    caches[6].recent_steps = 460'000'000;
    require(Board::plan_jit_cache_trims(caches, 16, 0, order) == 0, "a zero budget must not trim");
    require(Board::plan_jit_cache_trims(caches, 16, 16 * 126 * kMiB, order) == 0, "at budget must not trim");
    const auto planned = Board::plan_jit_cache_trims(caches, 16, 512 * kMiB, order);
    // 2016 MiB must fall to 384 MiB or less: thirteen caches go, the three busiest stay.
    require(planned == 13, "expected thirteen trims, planned " + std::to_string(planned));
    for (unsigned i = 0; i < planned; ++i)
        require(order[i] != 0 && order[i] != 2 && order[i] != 6, "a busy processor lost its cache");
    require(order[0] == 1, "the coldest processor must go first");

    // Caches under one MiB are not worth dropping, whatever the budget.
    Caches cold{};
    for (unsigned id = 0; id < 16; ++id) cold[id] = {kMiB - 1, 0};
    require(Board::plan_jit_cache_trims(cold, 16, kMiB, order) == 0, "a cold cache was planned for a trim");

    // Equal use: the larger cache goes first, and trimming stops at three quarters of the budget.
    Caches tie{};
    tie[0] = {10 * kMiB, 5};
    tie[1] = {40 * kMiB, 5};
    tie[2] = {30 * kMiB, 9};
    require(Board::plan_jit_cache_trims(tie, 3, 64 * kMiB, order) == 1 && order[0] == 1,
            "equal use must drop the larger cache and stop under three quarters of the budget");
    std::cout << "PRIME_JIT_CACHE_PLAN_PASS phone_case_trims=13\n";
}

struct Outcome {
    std::array<std::uint64_t, 4> regs{};
    std::uint64_t instructions = 0, trims = 0, processor_trims = 0, metadata_bytes = 0, peak_metadata_bytes = 0;
    std::uint64_t cold_trims = 0, processor_cold_trims = 0, translations = 0;
    std::uint64_t peak_header_bytes = 0, peak_payload_bytes = 0;
    bool translated = false;
};

void finish(Outcome& outcome, const Board& board, const cosmic_pc::Cpu& cpu, std::uint64_t start) {
    outcome.regs = {cpu.regs[0], cpu.regs[3], cpu.regs[2], cpu.regs[1]};
    outcome.instructions = cpu.instructions - start;
    outcome.trims = board.jit_cache_governor_stats().trims;
    outcome.processor_trims = cpu.ether_arm64_cache_trims();
    outcome.cold_trims = board.jit_cache_governor_stats().cold_trims;
    outcome.processor_cold_trims = cpu.ether_arm64_cache_cold_trims();
    outcome.metadata_bytes = cpu.ether_arm64_virtual_stats().cache_metadata_bytes;
    outcome.translations = cpu.ether_arm64_stats().translated;
    outcome.translated = cpu.ether_arm64_blocks_enabled() && cpu.ether_arm64_stats().steps != 0;
}

void sample(Outcome& outcome, const cosmic_pc::Cpu& cpu) {
    const auto cache = cpu.ether_arm64_virtual_stats();
    outcome.peak_metadata_bytes = std::max(outcome.peak_metadata_bytes, cache.cache_metadata_bytes);
    outcome.peak_header_bytes = std::max(outcome.peak_header_bytes, cache.cache_header_bytes);
    outcome.peak_payload_bytes = std::max(outcome.peak_payload_bytes, cache.decoded_block_payload_bytes);
}

Outcome run(std::uint64_t budget, std::uint64_t check_steps) {
    constexpr unsigned kBase = 0x40000, kBlocks = 4000, kLoops = 60;
    PcMachine pc(4U << 20);
    pc.boot_long_mode_demo();
    pc.run(4000);
    auto& cpu = pc.cpu;
    require(cpu.is_long_mode() && cpu.halted && !cpu.fault, "guest entry");
    Board board(pc);
    pc.enable_boot_acceleration();
    cpu.enable_page_translation_cache();
    cpu.enable_ether_arm64_blocks();
    board.set_jit_cache_budget(budget, check_steps);

    // Four thousand distinct basic blocks, each ending in a jump, walked sixty times.
    std::vector<std::uint8_t> code;
    for (unsigned i = 0; i < kBlocks; ++i) {
        const auto imm = std::uint32_t(i * 2654435761U) & 0x7fffffffU;
        const std::uint8_t block[16] = {
            0x48, 0x05, std::uint8_t(imm), std::uint8_t(imm >> 8), std::uint8_t(imm >> 16), std::uint8_t(imm >> 24),  // add rax, imm32
            0x48, 0x31, 0xc3,                                                                                        // xor rbx, rax
            0x48, 0x01, 0xda,                                                                                        // add rdx, rbx
            0xeb, 0x02, 0x90, 0x90,                                                                                  // jmp to the next block
        };
        code.insert(code.end(), std::begin(block), std::end(block));
    }
    const auto back = -std::int32_t(code.size() + 3 + 6);
    const std::uint8_t tail[] = {0x48, 0xff, 0xc9,                                                     // dec rcx
                                 0x0f, 0x85, std::uint8_t(back), std::uint8_t(back >> 8),
                                 std::uint8_t(back >> 16), std::uint8_t(back >> 24),                    // jnz first block
                                 0xf4};                                                                // hlt
    code.insert(code.end(), std::begin(tail), std::end(tail));
    cpu.memory.write_block(kBase, code.data(), code.size());
    cpu.regs[0] = 1;
    cpu.regs[3] = 2;
    cpu.regs[2] = 3;
    cpu.regs[1] = kLoops;
    cpu.eip = kBase;
    cpu.eflags = 2;
    cpu.halted = false;
    const auto start = cpu.instructions;
    Outcome outcome;
    for (unsigned guard = 0; guard < 16000 && !cpu.halted; ++guard) {
        require(!cpu.fault, "guest fault");
        board.run(1024);
        sample(outcome, cpu);
    }
    require(cpu.halted && !cpu.fault, "the program did not finish");
    finish(outcome, board, cpu, start);
    return outcome;
}

void trim() {
    const auto free_run = run(0, 0);
    // Use real positive blocks to exceed a small budget even when decoded
    // payloads are lazy. Do not require the obsolete eager-Block footprint.
    constexpr auto budget = 2 * kMiB;
    const auto governed = run(budget, 1'000);
    require(free_run.instructions == governed.instructions && free_run.instructions == 60ULL * (4000 * 4 + 2) + 1,
            "the governed run retired different instructions: " + std::to_string(governed.instructions));
    require(free_run.regs == governed.regs && free_run.regs[3] == 0, "the governed run ended in a different state");
    require(free_run.trims == 0 && free_run.processor_trims == 0 && free_run.cold_trims == 0,
            "a run without budget trimmed");
    if (free_run.translated) {
        require(free_run.peak_metadata_bytes > 2 * budget, "the program no longer creates cache pressure");
        require(governed.trims + governed.cold_trims > 4 && governed.processor_trims == governed.trims &&
                governed.processor_cold_trims == governed.cold_trims, "the governor never dropped the cache");
        require(governed.peak_metadata_bytes < free_run.peak_metadata_bytes / 2,
                "the governed cache grew as much as the free one: " + std::to_string(governed.peak_metadata_bytes) +
                " of " + std::to_string(free_run.peak_metadata_bytes) + " bytes, trims " + std::to_string(governed.trims));
    } else {
        require(governed.trims == 0 && governed.cold_trims == 0, "a trim was counted without a translated-block cache");
    }
    std::cout << "PRIME_JIT_CACHE_TRIM_PASS translated=" << free_run.translated << " instructions=" << free_run.instructions
              << " free_peak_bytes=" << free_run.peak_metadata_bytes << " governed_peak_bytes=" << governed.peak_metadata_bytes
              << " trims=" << governed.trims << " cold_trims=" << governed.cold_trims << '\n';
}

// A hot loop of 64 blocks runs four times between every run of 240 one-shot
// blocks: 25 cold regions, 6000 one-shot blocks in all. Each check interval
// covers several hot passes, so the hot loop is used in every interval.
Outcome hot_run(std::uint64_t budget, std::uint64_t check_steps) {
    constexpr unsigned kBase = 0x40000, kHot = 64, kRegions = 25, kCold = 240, kInner = 4;
    PcMachine pc(8U << 20);
    pc.boot_long_mode_demo();
    pc.run(4000);
    auto& cpu = pc.cpu;
    require(cpu.is_long_mode() && cpu.halted && !cpu.fault, "guest entry");
    Board board(pc);
    pc.enable_boot_acceleration();
    cpu.enable_page_translation_cache();
    cpu.enable_ether_arm64_blocks();
    board.set_jit_cache_budget(budget, check_steps);
    const auto block = [](std::vector<std::uint8_t>& code, unsigned salt) {
        const auto imm = std::uint32_t(salt * 2654435761U) & 0x7fffffffU;
        const std::uint8_t bytes[16] = {
            0x48, 0x05, std::uint8_t(imm), std::uint8_t(imm >> 8), std::uint8_t(imm >> 16), std::uint8_t(imm >> 24),  // add rax, imm32
            0x48, 0x31, 0xc3,                                                                                        // xor rbx, rax
            0x48, 0x01, 0xda,                                                                                        // add rdx, rbx
            0xeb, 0x02, 0x90, 0x90,                                                                                  // jmp to the next block
        };
        code.insert(code.end(), std::begin(bytes), std::end(bytes));
    };
    const auto rel32 = [](std::vector<std::uint8_t>& code, std::uint64_t from_end, std::uint64_t target) {
        const auto value = std::int32_t(std::int64_t(target) - std::int64_t(from_end));
        for (unsigned i = 0; i < 4; ++i) code.push_back(std::uint8_t(std::uint32_t(value) >> (8 * i)));
    };
    // Layout: outer: mov r8d, kInner; hot: 64 blocks; dec r8; jnz hot; cold region i ... jmp next region head.
    // Each region ends with dec rcx; jnz outer; hlt. RCX counts regions; R9 selects the region (r9 += stride).
    std::vector<std::uint8_t> code;
    const auto here = [&] { return kBase + code.size(); };
    // r9 = address of the first cold region (patched below); rcx = regions
    code.insert(code.end(), {0x49, 0xb9});  // mov r9, imm64
    const auto r9_patch = code.size();
    for (unsigned i = 0; i < 8; ++i) code.push_back(0);
    const auto outer = here();
    code.insert(code.end(), {0x41, 0xb8, kInner, 0, 0, 0});  // mov r8d, kInner
    const auto hot = here();
    for (unsigned i = 0; i < kHot; ++i) block(code, 100000 + i);
    code.insert(code.end(), {0x49, 0xff, 0xc8, 0x0f, 0x85});  // dec r8; jnz hot
    rel32(code, here() + 4, hot);
    code.insert(code.end(), {0x41, 0xff, 0xe1});  // jmp r9
    const auto first_region = here();
    std::uint64_t region_bytes = 0;
    for (unsigned r = 0; r < kRegions; ++r) {
        const auto start = code.size();
        for (unsigned i = 0; i < kCold; ++i) block(code, r * kCold + i);
        // add r9, region_bytes (patched); dec rcx; jnz outer; hlt
        code.insert(code.end(), {0x49, 0x81, 0xc1});
        const auto stride_patch = code.size();
        for (unsigned i = 0; i < 4; ++i) code.push_back(0);
        code.insert(code.end(), {0x48, 0xff, 0xc9, 0x0f, 0x85});
        rel32(code, here() + 4, outer);
        code.push_back(0xf4);
        region_bytes = code.size() - start;
        for (unsigned i = 0; i < 4; ++i) code[stride_patch + i] = std::uint8_t(std::uint32_t(region_bytes) >> (8 * i));
    }
    for (unsigned i = 0; i < 8; ++i) code[r9_patch + i] = std::uint8_t(first_region >> (8 * i));
    cpu.memory.write_block(kBase, code.data(), code.size());
    cpu.regs[0] = 1;
    cpu.regs[3] = 2;
    cpu.regs[2] = 3;
    cpu.regs[1] = kRegions;
    cpu.eip = kBase;
    cpu.eflags = 2;
    cpu.halted = false;
    const auto start = cpu.instructions;
    Outcome outcome;
    for (unsigned guard = 0; guard < 64000 && !cpu.halted; ++guard) {
        require(!cpu.fault, "guest fault");
        board.run(1024);
        sample(outcome, cpu);
    }
    require(cpu.halted && !cpu.fault, "the hot/cold program did not finish");
    finish(outcome, board, cpu, start);
    return outcome;
}

void hot() {
    const auto free_run = hot_run(0, 0);
    // mov r8d; four hot passes; jmp r9; the region; add r9, dec rcx, jnz. Plus mov r9 and the final hlt.
    constexpr std::uint64_t per_region = 1 + 4 * (64 * 4 + 2) + 240 * 4 + 4;
    require(free_run.instructions == 2 + 25 * per_region, "unexpected instruction count " +
            std::to_string(free_run.instructions));
    if (!free_run.translated) {
        const auto governed = hot_run(std::uint64_t{1} << 20, 5'000);
        require(governed.instructions == free_run.instructions && governed.regs == free_run.regs &&
                governed.trims == 0 && governed.cold_trims == 0, "interpreter-only hot run differed");
        std::cout << "PRIME_JIT_CACHE_HOT_PASS translated=0 instructions=" << free_run.instructions << '\n';
        return;
    }
    // Enough for the set headers this program touches and a third of its
    // decoded blocks: over budget without trims, under it if only the blocks
    // of the last interval stay.
    const auto budget = free_run.peak_header_bytes + free_run.peak_payload_bytes / 3;
    const auto governed = hot_run(budget, 5'000);
    require(governed.instructions == free_run.instructions && governed.regs == free_run.regs,
            "the governed hot/cold run retired different work or ended in a different state");
    require(free_run.peak_metadata_bytes > budget, "the hot/cold program no longer creates cache pressure");
    require(governed.cold_trims > 0 && governed.processor_cold_trims == governed.cold_trims,
            "the governor never dropped cold blocks");
    require(governed.trims == 0, "a whole cache was dropped although cold blocks were enough");
    require(governed.translations <= free_run.translations + free_run.translations / 10,
            "the hot loop was translated again: " + std::to_string(governed.translations) + " translations, " +
            std::to_string(free_run.translations) + " without a budget");
    require(governed.peak_metadata_bytes < free_run.peak_metadata_bytes,
            "dropping cold blocks did not lower the peak");
    std::cout << "PRIME_JIT_CACHE_HOT_PASS translated=1 instructions=" << free_run.instructions
              << " translations_free=" << free_run.translations << " translations_governed=" << governed.translations
              << " cold_trims=" << governed.cold_trims << " peak_free=" << free_run.peak_metadata_bytes
              << " peak_governed=" << governed.peak_metadata_bytes << " budget=" << budget << '\n';
}
}  // namespace

int main() {
    try {
        plan();
        trim();
        hot();
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
