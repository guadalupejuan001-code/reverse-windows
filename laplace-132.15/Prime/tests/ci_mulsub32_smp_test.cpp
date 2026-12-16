// The CI.dll RawDivMod limb loop on a boot CPU and six secondaries that share
// pages. Each vCPU runs 200 rows of 96 limbs on its own number against one
// shared divisor; the result must equal the scalar definition in every build.
// Default tests exercise the joint register. REVERSE_TEST_LAPLACE_CI
// selects the Android arithmetic path. OFF must yield zero dispatches.
// --benchmark [repetitions] emits JSONL from this same guest and oracle. Build
// it twice with MUNDO_X_ETHER_CHAIN_CI_HANDOFF unset/1 for the native ARM64 A/B.
#include "c06_motherboard.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using cosmic_pc::Cpu;
using cosmic_pc::PcMachine;
using reverse_windows::PcMotherboardC06;

namespace {
constexpr auto kLapic = PcMotherboardC06::kLocalApic;
constexpr std::uint8_t kStartupVector = 8;
constexpr unsigned kSmpEntry = (kStartupVector << 12) + 0x100, kStartFlag = 0x4400;
constexpr unsigned kWorkers = 7, kRows = 200, kLimbs = 96;
constexpr unsigned kNumber = 0x40f80, kNumberStride = 0x2000, kDivisor = 0x38fc0, kResults = 0x3a000;

void require(bool condition, const std::string& problem) {
    if (!condition) throw std::runtime_error(problem);
}

// Assembled from the listing in this comment; the 51 loop bytes are CI.dll's.
//   mov eax,1; cpuid; shr ebx,24; mov esi,ebx; mov r14d,200
// outer: mov edx,esi; shl edx,13; add edx,0x40f80; mov ebp,0x38fc0; sub rbp,rdx
//   imul ebx,r14d,0x01000193; add ebx,esi; or ebx,1; xor r9d,r9d; xor r8d,r8d; mov r15d,96
//   <ci!SymCryptFdefRawDivMod+0x19e>
//   mov edi,esi; shl edi,5; add edi,0x3a000
//   add [rdi],r9; add [rdi+8],r8; add [rdi+16],rax; add [rdi+24],rcx
//   sub r14d,1; jnz outer; cli; hlt
constexpr std::uint8_t kGuest[] = {
    0xb8,0x01,0x00,0x00,0x00,0x0f,0xa2,0xc1,0xeb,0x18,0x89,0xde,0x41,0xbe,0xc8,0x00,0x00,0x00,0x89,0xf2,0xc1,0xe2,
    0x0d,0x81,0xc2,0x80,0x0f,0x04,0x00,0xbd,0xc0,0x8f,0x03,0x00,0x48,0x29,0xd5,0x41,0x69,0xde,0x93,0x01,0x00,0x01,
    0x01,0xf3,0x83,0xcb,0x01,0x45,0x31,0xc9,0x45,0x31,0xc0,0x41,0xbf,0x60,0x00,0x00,0x00,0x8b,0x04,0x2a,0x8b,0x0a,
    0x48,0x0f,0xaf,0xc3,0x4c,0x03,0xc8,0x41,0x8b,0xc0,0x48,0x2b,0xc8,0x41,0x8b,0xc1,0x48,0x2b,0xc8,0x49,0xc1,0xe9,
    0x20,0x4c,0x8b,0xc1,0x89,0x0a,0x49,0xc1,0xe8,0x20,0x48,0x8d,0x52,0x04,0x41,0x83,0xe0,0x01,0x49,0x83,0xef,0x01,
    0x75,0xcd,0x89,0xf7,0xc1,0xe7,0x05,0x81,0xc7,0x00,0xa0,0x03,0x00,0x4c,0x01,0x0f,0x4c,0x01,0x47,0x08,0x48,0x01,
    0x47,0x10,0x48,0x01,0x4f,0x18,0x41,0x83,0xee,0x01,0x75,0x82,0xfa,0xf4};

// The same program with only CPU 1 at work. Every other processor, the boot
// CPU included, executes  sti; hlt; jmp -4  right after "mov esi,ebx": parked
// with interrupts enabled, as an idle Windows processor is. CPU 1 sets a flag
// before its final  cli; hlt.
constexpr unsigned kCommonPrefix = 12, kDoneFlag = 0x4408;
constexpr std::uint8_t kSleepUnlessWorker[] = {0x83,0xfe,0x01,0x74,0x04,0xfb,0xf4,0xeb,0xfc};
constexpr std::uint8_t kMarkDone[] = {0xc7,0x04,0x25,0x08,0x44,0x00,0x00,0x01,0x00,0x00,0x00,0xfa,0xf4};

void install_long_mode_smp_guest(Cpu& cpu, bool sleeping_peers = false) {
    // Same trampoline as smp_guest_test: APs enter long mode through the
    // guest GDT and the boot CPU's page tables.
    constexpr std::uint8_t trampoline[] = {
        0xfa,0x31,0xc0,0x8e,0xd8,0x66,0x0f,0x01,0x16,0x00,0x51,
        0x0f,0x20,0xc0,0x0c,0x01,0x0f,0x22,0xc0,0x66,0xea,0x1b,0x80,0,0,8,0,
        0x66,0xb8,0x10,0,0x8e,0xd8,0x8e,0xd0,
        0xb8,0x20,0,0,0,0x0f,0x22,0xe0,0xb8,0,0x10,0,0,0x0f,0x22,0xd8,
        0xb9,0x80,0,0,0xc0,0x0f,0x32,0x0d,0,1,0,0,0x0f,0x30,
        0x0f,0x20,0xc0,0x0d,0,0,1,0x80,0x0f,0x22,0xc0,0xea,0,0x81,0,0,0x18,0,
    };
    cpu.write64(0x5008, 0x00cf9a000000ffffULL);
    cpu.write64(0x5010, 0x00cf92000000ffffULL);
    cpu.write64(0x5018, 0x00af9a000000ffffULL);
    cpu.write16(0x5100, 31);
    cpu.write32(0x5102, 0x5000);
    cpu.memory.write_block(kStartupVector << 12, trampoline, sizeof(trampoline));
    if (sleeping_peers) {
        std::vector<std::uint8_t> guest(kGuest, kGuest + kCommonPrefix);
        guest.insert(guest.end(), std::begin(kSleepUnlessWorker), std::end(kSleepUnlessWorker));
        guest.insert(guest.end(), kGuest + kCommonPrefix, std::end(kGuest) - 2);
        guest.insert(guest.end(), std::begin(kMarkDone), std::end(kMarkDone));
        cpu.memory.write_block(kSmpEntry, guest.data(), guest.size());
    } else {
        cpu.memory.write_block(kSmpEntry, kGuest, sizeof(kGuest));
    }
    cpu.write32(kStartFlag, 0);
    cpu.write32(kDoneFlag, 0);
}

std::uint32_t number_limb(unsigned id, unsigned i) { return 0x9e3779b9U * (i + 1) ^ (id * 0x01010101U); }
std::uint32_t divisor_limb(unsigned i) {
    return i % 11 == 3 ? 0xffffffffU : i % 13 == 5 ? 0 : 0x85ebca6bU * (i + 7) + 0xc2b2ae35U;
}

// The host timer covers only the dispatch loop. Guest construction, the scalar
// oracle, final-state hashing and console output are outside the measured span.
struct Totals {
    std::uint64_t steps = 0, boot_hits = 0, secondary_hits = 0, host_ns = 0;
    std::uint64_t joint_limbs = 0, joint_steps = 0, joint_host_ns = 0, translated_steps = 0;
    std::uint64_t sleeping_rows = 0, sleeping_steps = 0, threaded_dispatches = 0, threaded_steps = 0;
    std::uint64_t state_digest = 14695981039346656037ULL;
};

void digest_word(std::uint64_t& digest, std::uint64_t value) noexcept {
    for (unsigned byte = 0; byte < 8; ++byte) {
        digest ^= std::uint8_t(value >> (8 * byte));
        digest *= 1099511628211ULL;
    }
}

Totals run(bool threaded, bool sleeping_peers = false, bool verbose = true) {
    PcMachine pc(4U << 20);
    pc.boot_long_mode_demo();
    pc.run(4000);
    auto& cpu = pc.cpu;
    require(cpu.is_long_mode() && cpu.halted && !cpu.fault, "guest entry");
    PcMotherboardC06 board(pc, nullptr, {}, 0, {}, nullptr, {8,2}, true, {},
                           PcMotherboardC06::CpuClock::Experimental4_5THz);
#ifdef REVERSE_TEST_LAPLACE_CI
    board.set_law_composer(true, true);
#endif
    pc.enable_boot_acceleration();
    cpu.enable_page_translation_cache();
    cpu.enable_ether_arm64_blocks();
    if (threaded) board.enable_threaded_smp(kWorkers);
    board.enable_active_clock();
    board.enable_execution_target();
    install_long_mode_smp_guest(cpu, sleeping_peers);
    cpu.write64(0x2000 + 3 * 8, 0x6003);
    cpu.write64(0x6000 + ((kLapic >> 21) & 511) * 8, kLapic | 0x83);
    for (unsigned i = 0; i < kLimbs; ++i) cpu.write32(kDivisor + 4 * i, divisor_limb(i));
    for (unsigned id = 0; id < kWorkers; ++id) {
        for (unsigned i = 0; i < kLimbs; ++i) cpu.write32(kNumber + kNumberStride * id + 4 * i, number_limb(id, i));
        for (unsigned i = 0; i < 4; ++i) cpu.write64(kResults + 32 * id + 8 * i, 0);
    }
    cpu.write32(kLapic + 0xf0, 0x1ff);
    cpu.eip = kSmpEntry;
    cpu.eflags = 2;
    cpu.halted = false;
    for (unsigned id = 1; id < kWorkers; ++id) {
        cpu.write32(kLapic + 0x310, id << 24);
        cpu.write32(kLapic + 0x300, 0xc500);
        cpu.write32(kLapic + 0x300, 0x8500);
        cpu.write32(kLapic + 0x300, 0x0600 | kStartupVector);
    }
    using Clock = PcMachine::RunClock;
    const auto before = board.total_processor_steps();
    const auto working = [&] {
        return sleeping_peers ? cpu.read32(kDoneFlag) == 0 : !cpu.halted || board.secondary_can_run();
    };
    const auto start = Clock::now();
    while (!cpu.fault && !board.faulted_cpu() && working()) {
        const auto now = Clock::now();
        require(now - start < std::chrono::seconds(60), "guest timed out");
        board.run(UINT32_MAX, now + std::chrono::milliseconds(8));
    }
    const auto finish = Clock::now();
    Totals totals;
    totals.host_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(finish - start).count();
    totals.steps = board.total_processor_steps() - before;
    require(!cpu.fault && !board.faulted_cpu() && board.processors_started() == kWorkers, "CPU state");

    using mundo_x::crypto_detail::mulsub32_step;
    for (unsigned id = 0; id < kWorkers; ++id) {
        std::array<std::uint32_t, kLimbs> a;
        for (unsigned i = 0; i < kLimbs; ++i) a[i] = number_limb(id, i);
        std::array<std::uint64_t, 4> sums{};
        for (unsigned row = sleeping_peers && id != 1 ? 0 : kRows; row; --row) {
            const std::uint32_t q = (row * 0x01000193U + id) | 1U;
            std::uint32_t carry = 0, borrow = 0;
            mundo_x::crypto_detail::MulSubStep last{};
            for (unsigned i = 0; i < kLimbs; ++i) {
                last = mulsub32_step(a[i], q, divisor_limb(i), carry, borrow);
                a[i] = last.result; carry = last.carry; borrow = last.borrow;
            }
            sums[0] += carry; sums[1] += borrow; sums[2] += last.low; sums[3] += last.difference;
        }
        for (unsigned i = 0; i < kLimbs; ++i) {
            const auto observed = cpu.read32(kNumber + kNumberStride * id + 4 * i);
            require(observed == a[i],
                    "vCPU " + std::to_string(id) + " limb " + std::to_string(i) + " differs from the scalar definition");
            digest_word(totals.state_digest, observed);
        }
        for (unsigned i = 0; i < 4; ++i) {
            const auto observed = cpu.read64(kResults + 32 * id + 8 * i);
            require(observed == sums[i],
                    "vCPU " + std::to_string(id) + " chain total " + std::to_string(i) + " differs");
            digest_word(totals.state_digest, observed);
        }
    }
    for (unsigned i = 0; i < kLimbs; ++i) {
        const auto observed = cpu.read32(kDivisor + 4 * i);
        require(observed == divisor_limb(i), "the divisor changed");
        digest_word(totals.state_digest, observed);
    }
    board.inspect_started_processors_with_id([&](const Cpu& processor, unsigned id) {
        digest_word(totals.state_digest, id);
        for (const auto reg : processor.regs) digest_word(totals.state_digest, reg);
        digest_word(totals.state_digest, processor.eip);
        digest_word(totals.state_digest, processor.eflags);
        digest_word(totals.state_digest, processor.halted);
        return false;
    });
    board.inspect_configured_processors(
        [&](const Cpu& processor) { totals.translated_steps += processor.ether_arm64_stats().steps; });

    const auto& boot = cpu.ci_mulsub32_stats();
    const auto secondary = board.secondary_crypto_work().ci_mulsub32;
    for (const auto* s : {&boot, &secondary}) {
        std::uint64_t rejected = 0;
        for (const auto count : s->rejects) rejected += count;
        require(s->attempts == s->hits + rejected, "every attempt is a hit or a named reject");
        require(s->foreign_loops == 0 && s->code_unreadable == 0, "only the CI loop has this shape here");
    }
    const auto describe = [](const Cpu::CiMulSub32Stats& s) {
        std::string text = "attempts=" + std::to_string(s.attempts) + " hits=" + std::to_string(s.hits);
        for (unsigned i = 0; i < s.rejects.size(); ++i)
            if (s.rejects[i]) text += std::string(" ") + Cpu::CiMulSub32Stats::reject_names[i] + "=" + std::to_string(s.rejects[i]);
        if (s.rejects[0]) text += " largest_rejected_budget=" + std::to_string(s.largest_rejected_budget);
        for (unsigned i = 0; i < s.memory_reasons.size(); ++i)
            if (s.memory_reasons[i]) text += std::string(" memory:") + Cpu::ram_reject_names[i] + "=" + std::to_string(s.memory_reasons[i]);
        return text;
    };
#ifdef REVERSE_TEST_LAPLACE_CI
    if (Cpu::kCiMulSub32HookCompiled) {
#ifdef REVERSE_TEST_PREVIOUS_CI
        // 132.11 can spend every AP turn below its minimum of 32.
        require((sleeping_peers || boot.hits > 0) && secondary.attempts > 0, "missing control attempts");
        require(!sleeping_peers || secondary.hits > 0, "missing parked control hits");
#else
        require((sleeping_peers || boot.hits > 0) && secondary.hits > 0, "Laplace did not run");
#endif
        for (const auto* stats : {&boot, &secondary}) {
            require(stats->joint.ops == 0 && stats->hits == stats->laplace_rows &&
                    stats->limbs == stats->laplace_limbs && stats->steps == stats->limbs * 16
#ifndef REVERSE_TEST_PREVIOUS_CI
                    && stats->short_grants <= stats->single_limbs && stats->single_limbs <= stats->hits
#endif
                    ,
                    "wrong Laplace row accounting");
        }
#ifndef REVERSE_TEST_PREVIOUS_CI
        if (verbose) std::cout << "LAPLACE_CI_SMP entries=" << boot.entry_hits + secondary.entry_hits
            << " short_grants=" << boot.short_grants + secondary.short_grants
            << " row_ends=" << boot.row_ends + secondary.row_ends
            << " prefixes=" << boot.prefixes + secondary.prefixes << " suffixes=" << boot.suffixes + secondary.suffixes
            << " split_steps=" << boot.piece_steps + secondary.piece_steps << " digest=" << totals.state_digest << '\n';
#endif
    } else require(boot.hits + secondary.hits == 0, "disabled acceleration");
#else
    if (Cpu::kCiMulSub32HookCompiled && sleeping_peers) {
        // One worker, six processors parked with IF set. Its turns are 32
        // steps unless the scheduler admits the verified row as it admits the
        // page fill; then whole 96-limb rows must reach the joint register.
        require(boot.attempts == 0, "the parked boot CPU dispatched the CI loop");
        // With translated blocks (ARM64 hosts) the block cache also runs this
        // loop and keeps it once a limb straddles a page; the first native
        // ARM64 run sent 4,750 of 19,200 limbs through the joint row. The
        // result is checked above either way. Without translated blocks the
        // joint row must take every row.
        // With worker threads a row can also start in an ordinary turn,
        // before the peers have parked or when a host deadline ends a
        // dispatch mid-row: a loaded host gave 606 and 654 hits for 600 rows
        // through the sleeping-peers path. Those are hits of the same row.
        require(board.sleeping_peer_ci_rows() > 0 && board.sleeping_peer_ci_rows() <= secondary.hits &&
                (threaded || board.sleeping_peer_ci_rows() == secondary.hits) &&
                (totals.translated_steps || (secondary.hits >= kRows && secondary.limbs >= std::uint64_t(kRows) * (kLimbs - 2))),
                "the joint row did not run while its peers slept: " + describe(secondary) +
                " limbs=" + std::to_string(secondary.limbs) +
                " sleeping_rows=" + std::to_string(board.sleeping_peer_ci_rows()));
        if (verbose) {
            std::cout << "CI_MULSUB32_SLEEPING_PEERS_COVERAGE translated_steps=" << totals.translated_steps << " joint_limbs="
                      << secondary.limbs << " of " << kRows * kLimbs << '\n';
            std::cout << "CI_MULSUB32_SLEEPING_PEERS threaded=" << threaded << " rows=" << board.sleeping_peer_ci_rows()
                      << " steps=" << board.sleeping_peer_ci_steps() << " limbs=" << secondary.limbs
                      << " secondary: " << describe(secondary) << '\n';
        }
    } else if (Cpu::kCiMulSub32HookCompiled) {
        require(boot.hits > 0, "the boot CPU must use the joint row: " + describe(boot));
        // A secondary's grant is the scheduler's decision. With 32-step turns
        // and this 16-instruction loop, a turn that begins mid-iteration never
        // has two whole limbs left at a backedge; those are budget rejects.
        using Reject = Cpu::CiMulSub32Stats::Reject;
        require(secondary.attempts > 0 &&
                (secondary.hits > 0 || secondary.rejects[unsigned(Reject::Budget)] + secondary.rejects[unsigned(Reject::CounterShort)] == secondary.attempts),
                "secondary CPUs must reach the joint row or name a grant that was too small: " + describe(secondary));
        require(boot.joint.active_qubits <= 1024 && secondary.joint.ops == secondary.hits, "joint accounting");
    } else {
        require(boot.attempts == 0 && secondary.attempts == 0, "a default build must not dispatch the CI loop");
    }
#endif
    totals.boot_hits = boot.hits;
    totals.secondary_hits = secondary.hits;
    totals.joint_limbs = boot.limbs + secondary.limbs;
    totals.joint_steps = boot.steps + secondary.steps;
    totals.joint_host_ns = boot.joint.host_ns + secondary.joint.host_ns;
    totals.sleeping_rows = board.sleeping_peer_ci_rows();
    totals.sleeping_steps = board.sleeping_peer_ci_steps();
    totals.threaded_dispatches = board.threaded_smp_stats().dispatches;
    totals.threaded_steps = board.threaded_smp_stats().guest_steps;
    if (verbose)
        std::cout << "CI_MULSUB32_SMP_PASS threaded=" << threaded << " hook_compiled=" << Cpu::kCiMulSub32HookCompiled
                  << " vcpus=" << kWorkers << " guest_steps=" << totals.steps
                  << " boot_hits=" << boot.hits << " boot_misses=" << boot.misses()
                  << " secondary_hits=" << secondary.hits << " secondary_misses=" << secondary.misses()
                  << " secondary_limbs=" << secondary.limbs << " secondary: " << describe(secondary) << '\n';
    return totals;
}

void require_same_guest_work(const Totals& a, const Totals& b, const char* problem) {
    require(a.steps == b.steps && a.state_digest == b.state_digest, problem);
}

void benchmark(unsigned repetitions) {
#if defined(__aarch64__)
    constexpr auto arch = "aarch64";
#elif defined(__x86_64__)
    constexpr auto arch = "x86_64";
#else
    constexpr auto arch = "other";
#endif
#if defined(MUNDO_X_ETHER_CHAIN_CI_HANDOFF) && MUNDO_X_ETHER_CHAIN_CI_HANDOFF
    constexpr bool handoff = true;
#else
    constexpr bool handoff = false;
#endif
    std::array<Totals, 4> first{};
    for (unsigned repetition = 0; repetition < repetitions; ++repetition) {
        std::array<Totals, 4> samples{};
        // Reverse the case order on alternate repetitions; every sample starts
        // with a fresh guest and includes its own native translation costs.
        for (unsigned position = 0; position < samples.size(); ++position) {
            const auto index = repetition & 1U ? unsigned(samples.size()) - 1 - position : position;
            const bool threaded = index & 1U, sleeping = index & 2U;
            auto& result = samples[index];
            result = run(threaded, sleeping, false);
            if (!repetition) first[index] = result;
            else require_same_guest_work(result, first[index], "benchmark repetitions changed guest work");
            std::cout << std::boolalpha
                      << "{\"schema\":\"prime-ci-smp-handoff-benchmark-v1\",\"host_arch\":\"" << arch
                      << "\",\"native_arm64\":" << Cpu::ether_arm64_host()
                      << ",\"handoff_compiled\":" << handoff << ",\"hook_compiled\":" << Cpu::kCiMulSub32HookCompiled
                      << ",\"repetition\":" << repetition << ",\"threaded\":" << threaded
                      << ",\"sleeping\":" << sleeping << ",\"vcpus\":" << kWorkers
                      << ",\"rows_per_worker\":" << kRows << ",\"limbs_per_row\":" << kLimbs
                      << ",\"host_ns\":" << result.host_ns << ",\"guest_steps\":" << result.steps
                      << ",\"joint_limbs\":" << result.joint_limbs << ",\"joint_steps\":" << result.joint_steps
                      << ",\"joint_host_ns\":" << result.joint_host_ns
                      << ",\"translated_steps\":" << result.translated_steps
                      << ",\"boot_hits\":" << result.boot_hits << ",\"secondary_hits\":" << result.secondary_hits
                      << ",\"sleeping_rows\":" << result.sleeping_rows << ",\"sleeping_steps\":" << result.sleeping_steps
                      << ",\"threaded_dispatches\":" << result.threaded_dispatches
                      << ",\"threaded_steps\":" << result.threaded_steps
                      << ",\"state_digest\":" << result.state_digest << "}\n";
        }
        require_same_guest_work(samples[0], samples[1], "benchmark: serial and threaded guest work differ");
        require_same_guest_work(samples[2], samples[3], "benchmark: sleeping serial and threaded guest work differ");
    }
}
}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc > 1) {
            if (std::string(argv[1]) != "--benchmark" || argc > 3)
                throw std::invalid_argument("Usage: ci_mulsub32_smp_test [--benchmark [repetitions]]");
            std::size_t consumed = 0;
            const std::string count = argc == 3 ? argv[2] : "5";
            const auto repetitions = std::stoul(count, &consumed);
            if (consumed != count.size() || !repetitions || repetitions > 25)
                throw std::invalid_argument("benchmark repetitions must be in 1..25");
            benchmark(static_cast<unsigned>(repetitions));
            return 0;
        }
        const auto serial = run(false);
        const auto threaded = run(true);
        require_same_guest_work(serial, threaded, "serial and threaded schedules must retire the same guest work");
        const auto sleeping = run(false, true);
        const auto sleeping_threaded = run(true, true);
        require_same_guest_work(sleeping, sleeping_threaded, "sleeping peers: serial and threaded work differ");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "ci_mulsub32_smp_test: " << error.what() << '\n';
        return 1;
    }
}
