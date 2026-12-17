// Exact structural-code reuse for the existing MULX/ADCX/ADOX batch.
// --benchmark measures the same dispatcher with positive reuse OFF and ON.
// Guest operands remain live in both modes; neither run changes retirement.
#include "pc_machine.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using cosmic_pc::Cpu;
using cosmic_pc::PcMachine;
using cosmic_pc::StepResult;

namespace {
constexpr unsigned kCode = 0x20000, kData = 0x40000, kOtherCode = 0x50000, kOtherData = 0x60000;
constexpr unsigned kStride = 256;
constexpr std::array<unsigned, 8> kAcc{Cpu::ESI, Cpu::EBP, Cpu::R10, Cpu::R11,
                                      Cpu::R12, Cpu::R13, Cpu::R14, Cpu::R15};
unsigned checks = 0;
void require(bool yes, const char* why) {
    ++checks;
    if (!yes) throw std::runtime_error(why);
}

std::vector<std::uint8_t> row(unsigned rotation) {
    std::vector<std::uint8_t> out{0xc4, 0xe2, 0xfb, 0xf6, 0x19};
    for (unsigned i = 0; i < 7; ++i) {
        if (i) out.insert(out.end(), {0xc4, 0xe2, 0xfb, 0xf6, 0x59, std::uint8_t(8 * i)});
        for (unsigned high = 0; high != 2; ++high) {
            const unsigned dst = kAcc[(rotation + i + high) & 7];
            out.insert(out.end(), {std::uint8_t(high ? 0xf3 : 0x66),
                std::uint8_t(0x48 | ((dst >> 3) << 2)), 0x0f, 0x38, 0xf6,
                std::uint8_t(0xc0 | ((dst & 7) << 3) | (high ? 3 : 0))});
        }
    }
    return out;
}

void initialize(PcMachine& machine, unsigned sites = 1) {
    machine.boot_long_mode_demo();
    machine.run(4000);
    auto& c = machine.cpu;
    c.use_windows_x64_profile();
    c.enable_page_translation_cache();
    machine.enable_boot_acceleration();
    // These tests isolate the exact batch from the independent ARM64 block JIT.
    // On a single-vCPU ARM64 host disabling the JIT also disables its shared
    // code-page tracking, so enable the batch's tracking after that operation.
    c.enable_ether_arm64_blocks(false);
    c.memory.enable_code_page_versions(true);
    for (unsigned site = 0; site < sites; ++site) {
        const auto bytes = row(site & 7);
        c.memory.write_block(kCode + site * kStride, bytes.data(), bytes.size());
    }
    require(c.memory.watch_code_page(kCode) != 0, "fixture did not enable code-page versions");
}

void enter(Cpu& c, unsigned site = 0, unsigned flags = 0, std::uint64_t seed = 1) {
    for (unsigned i = 0; i < c.regs.size(); ++i)
        c.regs[i] = (0x9e3779b97f4a7c15ULL * (i + 1)) ^ (seed * 0x85ebca6bULL);
    c.regs[Cpu::ECX] = kData;
    for (unsigned i = 0; i < 7; ++i)
        c.write64(kData + 8 * i, (0xfedcba9876543210ULL * (i + 1)) ^ (seed * (i + 3)));
    c.eflags = 2 | Cpu::PF | Cpu::ZF | Cpu::DF | flags;
    c.eip = kCode + site * kStride;
    c.halted = false;
    require(!c.fault && c.step() == StepResult::Executed && c.mulx_adx_chain_candidate(), "MULX head");
}

void scalar_tail(Cpu& c) {
    for (unsigned i = 0; i < Cpu::kMulxAdxChainSteps; ++i)
        require(c.step() == StepResult::Executed, "scalar tail");
}

void same(const Cpu& a, const Cpu& b) {
    require(a.regs == b.regs && a.eflags == b.eflags && a.eip == b.eip &&
            a.instructions == b.instructions && a.clock_cycles() == b.clock_cycles() &&
            a.last_decoded_bytes() == b.last_decoded_bytes() && a.halted == b.halted &&
            a.fault.has_value() == b.fault.has_value(), "architectural state differs from scalar");
    if (a.fault) {
        require(a.fault->code == b.fault->code && a.fault->eip == b.fault->eip &&
                a.fault->linear_address == b.fault->linear_address &&
                a.fault->error_code == b.fault->error_code && a.fault->bytes == b.fault->bytes &&
                a.cr2 == b.cr2, "guest fault differs from scalar");
    }
    std::array<std::uint8_t, 64> left{}, right{};
    a.memory.read_block(kData, left.data(), left.size());
    b.memory.read_block(kData, right.data(), right.size());
    require(left == right, "RAM changed during a read-only chain");
}

void refused(Cpu& c, unsigned budget = 20) {
    const auto regs = c.regs;
    const auto ip = c.eip, steps = c.instructions, ticks = c.clock_cycles();
    const auto flags = c.eflags;
    const auto last = c.last_decoded_bytes();
    require(c.try_mulx_adx_chain(budget) == 0 && regs == c.regs && ip == c.eip &&
            steps == c.instructions && ticks == c.clock_cycles() && flags == c.eflags &&
            last == c.last_decoded_bytes() && !c.fault, "rejection committed guest state");
}

void warm(PcMachine& machine) {
    enter(machine.cpu);
    require(machine.cpu.try_mulx_adx_chain(20) == 20, "positive warm-up");
}

// Identity 4-KiB mappings, with independently selectable physical code/data.
void page_tables(Cpu& c, unsigned root, std::uint64_t code = kCode | 0x23,
                 std::uint64_t data = kData | 0x23) {
    c.write64(root, (root + 0x1000) | 0x23);
    c.write64(root + 0x1000, (root + 0x2000) | 0x23);
    c.write64(root + 0x2000, (root + 0x3000) | 0x23);
    for (unsigned i = 0; i < 512; ++i) c.write64(root + 0x3000 + i * 8, i * 4096ULL | 0x23);
    c.write64(root + 0x3000 + (kCode / 4096) * 8, code);
    c.write64(root + 0x3000 + (kData / 4096) * 8, data);
    c.cr3 = root;
    c.memory.invalidate_page_tables();
}

void differential_and_multisite() {
    PcMachine cached, scalar, uncached;
    for (auto* m : {&cached, &scalar, &uncached}) initialize(*m, 16);
    uncached.cpu.enable_mulx_adx_code_cache(false);
    for (unsigned turn = 0; turn < 8; ++turn) {
        for (unsigned site = 0; site < 16; ++site) {
            const auto flags = ((turn & 1) ? Cpu::CF : 0) | ((turn & 2) ? Cpu::OF : 0);
            for (auto* m : {&cached, &scalar, &uncached}) enter(m->cpu, site, flags, 31 * turn + site + 1);
            // Future input is changed after the first MULX; a code hit cannot reuse data.
            for (auto* m : {&cached, &scalar, &uncached}) m->cpu.write64(kData + 24, 0x8000000000000001ULL + turn);
            require(cached.cpu.try_mulx_adx_chain(20) == 20 && uncached.cpu.try_mulx_adx_chain(20) == 20,
                    "valid rotated chain was not admitted");
            scalar_tail(scalar.cpu);
            same(cached.cpu, scalar.cpu);
            same(uncached.cpu, scalar.cpu);
        }
    }
    const auto structural_checks = cached.cpu.mulx_adx_code_checks();
    const auto structural_hits = cached.cpu.mulx_adx_code_cache_hits();
    const auto decoding_error = "sixteen sites did not retain exact structural decoding: checks=" +
        std::to_string(structural_checks) + " expected=16 hits=" + std::to_string(structural_hits) +
        " expected=112 code_version=" + std::to_string(cached.cpu.memory.code_page_version(kCode));
    require(structural_checks == 16 && structural_hits == 112, decoding_error.c_str());
    require(uncached.cpu.mulx_adx_code_checks() == 128 && !uncached.cpu.mulx_adx_code_cache_hits(),
            "uncached control skipped structural checks");
}

void invalidation_and_guards() {
    PcMachine m;
    initialize(m);
    warm(m);
    auto& c = m.cpu;
    enter(c);
    refused(c, 19);
    c.set_flag(Cpu::TF, true); refused(c); c.set_flag(Cpu::TF, false);
    c.step_trace_hook = [](const auto&) {}; refused(c); c.step_trace_hook = {};
    c.irq_trace_hook = [](const auto&) {}; refused(c); c.irq_trace_hook = {};
    c.write8(kCode + 11, 0x66);  // ADOX -> ADCX after a positive lookup was populated.
    refused(c);
    const auto bytes = row(3);
    c.memory.write_block(kCode, bytes.data(), bytes.size());
    require(c.try_mulx_adx_chain(20) == 20 && c.mulx_adx_code_checks() == 3,
            "self-modification did not invalidate positive decoding");
    enter(c);
    c.memory.enable_code_page_versions(false);
    require(c.try_mulx_adx_chain(20) == 20, "disabled versions lost exact byte path");
    const auto before = c.mulx_adx_code_checks();
    enter(c);
    c.memory.enable_code_page_versions(true);
    require(c.try_mulx_adx_chain(20) == 20 && c.mulx_adx_code_checks() == before + 1,
            "version reinitialization reused an old identity");

    enter(c);
    c.regs[Cpu::ECX] = kData + 4096 - 16;
    refused(c);  // Positive code identity does not waive an input page boundary.
    enter(c);
    unsigned reads = 0;
    c.mmio_claim_hook = [](std::uint64_t p) { return p >= kData + 8 && p < kData + 16; };
    c.mmio_range_claim_hook = [](std::uint64_t p, std::size_t n) {
        return p < kData + 16 && p + n > kData + 8;
    };
    c.mmio_read64_hook = [&](std::uint64_t p) -> std::optional<std::uint64_t> {
        if (p != kData + 8) return {};
        ++reads; return 0x123456789abcdef0ULL;
    };
    refused(c);
    require(!reads, "positive code probe performed speculative MMIO");
    m.run(20);
    require(reads == 1 && !c.fault, "scalar fallback did not perform the MMIO read");
}

void mapping_and_fault_guards() {
    // CR3 and physical remapping after a cached positive result: same virtual RIP,
    // a different valid rotation, and different input bytes.
    PcMachine fast, reference;
    for (auto* m : {&fast, &reference}) {
        initialize(*m); warm(*m); enter(m->cpu);
        const auto bytes = row(5);
        m->cpu.memory.write_block(kOtherCode, bytes.data(), bytes.size());
        for (unsigned i = 0; i < 7; ++i) m->cpu.write64(kOtherData + 8 * i, ~std::uint64_t(17 * i));
        page_tables(m->cpu, 0x10000, kOtherCode | 0x23, kOtherData | 0x23);
    }
    require(fast.cpu.try_mulx_adx_chain(20) == 20, "new CR3 mapping was not admitted");
    scalar_tail(reference.cpu);
    same(fast.cpu, reference.cpu);
    require(fast.cpu.mulx_adx_code_checks() == 2, "remapped code reused physical identity");

    // Keep CR3 and virtual RIP unchanged while restoring their original physical
    // code/data mappings. The prior rotation must not survive this remap.
    for (auto* m : {&fast, &reference}) {
        enter(m->cpu, 0, Cpu::OF, 781);
        page_tables(m->cpu, 0x10000);
    }
    const auto before_remap_checks = fast.cpu.mulx_adx_code_checks();
    require(fast.cpu.try_mulx_adx_chain(20) == 20, "same-CR3 remapping was not admitted");
    scalar_tail(reference.cpu);
    same(fast.cpu, reference.cpu);
    require(fast.cpu.mulx_adx_code_checks() == before_remap_checks,
            "valid original physical structure could not be reused after remapping");

    // Changing only permissions must invalidate admission even though the
    // code bytes and their watched physical version are unchanged.
    PcMachine nx, missing, nx_scalar, missing_scalar, code_cross;
    for (auto* m : {&nx, &missing, &nx_scalar, &missing_scalar, &code_cross}) {
        initialize(*m); warm(*m); enter(m->cpu);
    }
    for (auto* m : {&nx, &nx_scalar}) {
        m->cpu.efer |= 0x800;
        page_tables(m->cpu, 0x10000, (1ULL << 63) | kCode | 0x23);
    }
    refused(nx.cpu);
    for (auto* m : {&missing, &missing_scalar}) page_tables(m->cpu, 0x10000, kCode | 0x23, 0);
    refused(missing.cpu);
    nx.run(20);
    missing.run(20);
    for (auto* m : {&nx_scalar, &missing_scalar}) {
        for (unsigned i = 0; i < 5 && !m->cpu.fault; ++i) m->cpu.step();
        require(m->cpu.fault.has_value(), "exact fallback did not deliver the guest page fault");
    }
    same(nx.cpu, nx_scalar.cpu);
    same(missing.cpu, missing_scalar.cpu);
    const auto bytes = row(0);
    const auto across = kCode + 4096 - 48;
    code_cross.cpu.memory.write_block(across, bytes.data(), bytes.size());
    code_cross.cpu.eip = across;
    require(code_cross.cpu.step() == StepResult::Executed, "cross-page head");
    refused(code_cross.cpu);
}

void eviction_reset_and_device_grants() {
    PcMachine m;
    initialize(m, 32);
    for (unsigned site = 0; site < 32; ++site) {
        enter(m.cpu, site);
        require(m.cpu.try_mulx_adx_chain(20) == 20, "cache eviction changed admission");
    }
    const auto checks_before = m.cpu.mulx_adx_code_checks();
    enter(m.cpu);
    require(m.cpu.try_mulx_adx_chain(20) == 20 && m.cpu.mulx_adx_code_checks() == checks_before + 1,
            "bounded cache did not evict old sites");
    initialize(m);
    require(!m.cpu.mulx_adx_code_checks() && !m.cpu.mulx_adx_code_cache_hits(), "CPU reset retained code state");
    for (unsigned grant : {19U, 20U}) {
        PcMachine gated;
        initialize(gated); warm(gated); enter(gated.cpu);
        unsigned ticks = 0, jumped = 0;
        gated.device_step_hook = [&] { ++ticks; };
        gated.device_batch_limit_hook = [=](unsigned requested) { return std::min(grant, requested); };
        gated.device_batch_advance_hook = [&](unsigned n) { jumped += n; ticks += n; };
        const auto before = gated.cpu.mulx_adx_chain_batches();
        gated.run(20);
        require(ticks == 20 && (grant == 20 ? jumped == 19 && gated.cpu.mulx_adx_chain_batches() == before + 1
                                         : jumped == 0 && gated.cpu.mulx_adx_chain_batches() == before),
                "cached chain crossed a device observation boundary");
    }
}

struct Measurement {
    double ns = 0;
    std::uint64_t digest = 0, steps = 0, checks = 0, hits = 0;
};

Measurement measure(bool cached, unsigned sites, unsigned iterations) {
    PcMachine m;
    initialize(m, sites);
    m.cpu.enable_mulx_adx_code_cache(cached);
    for (unsigned i = 0; i < 256; ++i) {
        enter(m.cpu, i % sites, 0, i + 1);
        require(m.cpu.try_mulx_adx_chain(20) == 20, "benchmark warm-up");
    }
    auto& c = m.cpu;
    const auto start_steps = c.instructions, start_checks = c.mulx_adx_code_checks();
    const auto start_hits = c.mulx_adx_code_cache_hits();
    std::uint64_t digest = 0;
    const auto start = std::chrono::steady_clock::now();
    for (unsigned i = 0; i < iterations; ++i) {
        c.eip = kCode + (i % sites) * kStride;
        c.regs[Cpu::ECX] = kData;
        c.regs[Cpu::EDX] = 0x8000000000000001ULL + i;
        c.eflags = 2 | ((i & 1) ? Cpu::CF : 0) | ((i & 2) ? Cpu::OF : 0);
        // Input changes remain part of both measured workloads.
        c.write64(kData + 8, 0xfedcba9876543210ULL ^ i);
        if (c.step() != StepResult::Executed || c.try_mulx_adx_chain(20) != 20)
            throw std::runtime_error("benchmark did not retire the exact chain");
        digest ^= c.regs[kAcc[i & 7]] + c.regs[Cpu::EAX] + c.regs[Cpu::EBX] + c.eflags;
    }
    const auto elapsed = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count();
    return {elapsed / iterations, digest, c.instructions - start_steps,
            c.mulx_adx_code_checks() - start_checks, c.mulx_adx_code_cache_hits() - start_hits};
}

void benchmark(unsigned iterations) {
#if defined(__aarch64__) || defined(_M_ARM64)
    constexpr auto arch = "arm64";
#elif defined(__x86_64__) || defined(_M_X64)
    constexpr auto arch = "x86_64";
#else
    constexpr auto arch = "other";
#endif
    for (unsigned sites : {1U, 8U, 16U}) {
        std::array<std::vector<double>, 2> times;
        for (unsigned repeat = 0; repeat < 7; ++repeat) {
            std::array<Measurement, 2> result;
            // Alternate the order to reduce a systematic warm-host bias.
            for (unsigned pass = 0; pass < 2; ++pass) {
                const unsigned mode = pass ^ (repeat & 1U);
                result[mode] = measure(mode != 0, sites, iterations);
                times[mode].push_back(result[mode].ns);
                const auto& r = result[mode];
                std::cout << std::setprecision(12) << "{\"schema\":\"prime-mulx-cache-benchmark-v1\",\"arch\":\"" << arch
                          << "\",\"cached\":" << (mode ? "true" : "false") << ",\"sites\":" << sites
                          << ",\"repeat\":" << repeat << ",\"iterations\":" << iterations << ",\"ns_per_chain\":" << r.ns
                          << ",\"guest_steps\":" << r.steps << ",\"code_checks\":" << r.checks
                          << ",\"code_hits\":" << r.hits << ",\"digest\":" << r.digest << "}\n";
            }
            require(result[0].digest == result[1].digest && result[0].steps == result[1].steps &&
                    result[0].steps == std::uint64_t(iterations) * 21, "A/B benchmark changed guest work");
            require(result[0].checks == iterations && result[1].checks == 0 && result[1].hits == iterations,
                    "A/B benchmark did not isolate positive structural reuse");
        }
        for (auto& values : times) std::sort(values.begin(), values.end());
        std::cout << "{\"schema\":\"prime-mulx-cache-median-v1\",\"arch\":\"" << arch << "\",\"sites\":" << sites
                  << ",\"uncached_ns\":" << times[0][3] << ",\"cached_ns\":" << times[1][3]
                  << ",\"ratio\":" << times[0][3] / times[1][3] << "}\n";
    }
}
} // namespace

int main(int argc, char** argv) {
    try {
        if (argc > 1 && std::string(argv[1]) == "--benchmark") {
            const auto iterations = argc > 2 ? std::stoul(argv[2]) : 50000UL;
            if (!iterations || iterations > 10000000UL) throw std::invalid_argument("benchmark iteration count");
            benchmark(static_cast<unsigned>(iterations));
        } else if (argc == 1) {
            differential_and_multisite();
            invalidation_and_guards();
            mapping_and_fault_guards();
            eviction_reset_and_device_grants();
        } else throw std::invalid_argument("Usage: mulx_adx_cache_test [--benchmark [iterations]]");
        std::cout << "PRIME_MULX_ADX_CACHE_PASS checks=" << checks << '\n';
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "mulx_adx_cache_test: " << e.what() << '\n';
        return 1;
    }
}
