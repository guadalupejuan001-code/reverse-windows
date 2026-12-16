// Page zeroing by one processor while its peers sleep or work
// (PcMotherboardC06::set_zero_fill_burst_pages).
//
// Processor 1 zeroes 16 MiB of seeded RAM with eight 2 MiB calls of the body
// of nt!KeZeroPages, as Windows zeroes its large pages. Three schedules must
// leave the same registers, flags, retired steps and memory:
//   reference: no loop operators at all,
//   one page:  the fill operator, one 4 KiB page per hold of the bus,
//   burst:     the fill operator, up to 64 pages per hold of the bus.
// The burst must also take the bus far fewer times than one page per hold.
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
using Clock = PcMachine::RunClock;
constexpr auto kLapic = PcMotherboardC06::kLocalApic;
constexpr std::uint8_t kStartupVector = 8;
constexpr unsigned kEntry = (kStartupVector << 12) + 0x100, kData = 0x30000;
constexpr unsigned kProcessors = 16, kHostWorkers = 8, kBurstPages = 64;
constexpr std::uint64_t kPage = 4096, kMiB = 1ULL << 20;
constexpr std::uint64_t kRamBytes = 32 * kMiB, kBase = 4 * kMiB, kCallBytes = 2 * kMiB, kCalls = 8;
constexpr std::uint64_t kBytes = kCalls * kCallBytes, kPages = kBytes / kPage;
// Eleven instructions fill 128 bytes.
constexpr std::uint64_t kLoopSteps = kBytes / 128 * 11;
constexpr std::uint8_t kGuest[] = {
#include "zero_fill_guest.inc"
};

void require(bool condition, const std::string& problem) {
    if (!condition) throw std::runtime_error(problem);
}

enum class Schedule { Reference, OnePage, Burst, Region };
const char* name(Schedule schedule) {
    return schedule == Schedule::Reference ? "reference" : schedule == Schedule::OnePage ? "one_page"
         : schedule == Schedule::Burst ? "burst" : "region";
}

struct Outcome {
    std::uint64_t rcx = 0, rdx = 0, flags = 0, flags_sum = 0, steps = 0;
    std::uint64_t holds = 0, pages = 0, fill_steps = 0, bus_grants = 0, promoted = 0, translated = 0;
    std::uint64_t extended = 0, sampled_ns = 0, sampled_pages = 0, regions = 0, region_pages = 0;
    unsigned largest = 0, largest_region = 0;
    double ms = 0;
    bool operator==(const Outcome& other) const {
        return rcx == other.rcx && rdx == other.rdx && flags == other.flags && flags_sum == other.flags_sum &&
               steps == other.steps;
    }
};

std::uint8_t sentinel(std::uint64_t address) { return std::uint8_t(0x5a ^ (address * 0x9e37U >> 4)); }

Outcome run(Schedule schedule, bool threaded, bool busy_peer) {
    PcMachine pc(kRamBytes);
    // The session's RAM: seeded field with field writes and a zero first MiB.
    pc.cpu.memory.configure_seeded_field(0x5eed2026, kMiB, true);
    pc.boot_long_mode_demo();
    pc.run(4000);
    auto& cpu = pc.cpu;
    require(cpu.is_long_mode() && cpu.halted && !cpu.fault, "guest entry");
    PcMotherboardC06 board(pc, nullptr, {}, 0, {}, nullptr, {8, 2}, true, {},
                           PcMotherboardC06::CpuClock::Prime6_5GHz);
    if (schedule != Schedule::Reference) pc.enable_boot_acceleration();
    cpu.enable_page_translation_cache();
    cpu.enable_ether_arm64_blocks();
    if (threaded) board.enable_threaded_smp(kHostWorkers);
    board.enable_active_clock();
    board.enable_execution_target();
    board.enable_work_clock(32'000'000);
    board.set_zero_fill_burst_pages(schedule == Schedule::Burst || schedule == Schedule::Region ? kBurstPages : 1);
    board.set_zero_fill_region(schedule == Schedule::Region);

    // Same trampoline as ci_mulsub32_smp_test: APs enter long mode through
    // the guest GDT and the boot CPU's page tables.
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
    cpu.memory.write_block(kEntry, kGuest, sizeof(kGuest));
    // Identity 2 MiB pages for all RAM, and the local APIC.
    for (std::uint64_t i = 1; i < kRamBytes >> 21; ++i) cpu.write64(0x3000 + 8 * i, (i << 21) | 0x83);
    cpu.write64(0x2000 + 3 * 8, 0x6003);
    cpu.write64(0x6000 + ((kLapic >> 21) & 511) * 8, kLapic | 0x83);

    for (unsigned offset = 0; offset < 0x60; offset += 8) cpu.write64(kData + offset, 0);
    cpu.write64(kData + 0x00, kCalls);
    cpu.write64(kData + 0x08, kCallBytes);
    cpu.write64(kData + 0x10, kBase);
    cpu.write32(kData + 0x48, busy_peer);

    // The range starts as seeded content. Give some pages other histories: a
    // dense page, a few changed bytes, and a page that is already a zero rule.
    std::vector<std::uint8_t> block(kPage, 0xa5);
    cpu.memory.write_block(kBase + 3 * kPage, block.data(), block.size());
    cpu.memory.write_block(kBase + 700 * kPage + 100, block.data(), 16);
    cpu.memory.fill(kBase + 900 * kPage, 0, kPage);
    // Two pages on each side must keep their bytes.
    const std::array<std::uint64_t, 2> fences{kBase - 2 * kPage, kBase + kBytes};
    for (const auto fence : fences) {
        for (std::uint64_t page = 0; page < 2; ++page) {
            for (std::uint64_t i = 0; i < kPage; ++i) block[i] = sentinel(fence + page * kPage + i);
            cpu.memory.write_block(fence + page * kPage, block.data(), kPage);
        }
    }

    cpu.write32(kLapic + 0xf0, 0x1ff);
    cpu.eip = kEntry;
    cpu.eflags = 2;
    cpu.halted = false;
    for (unsigned id = 1; id < kProcessors; ++id) {
        cpu.write32(kLapic + 0x310, id << 24);
        cpu.write32(kLapic + 0x300, 0xc500);
        cpu.write32(kLapic + 0x300, 0x8500);
        cpu.write32(kLapic + 0x300, 0x0600 | kStartupVector);
    }
    const auto start = Clock::now();
    const auto finished = [&] {
        // The worker publishes "done" before retiring CLI and HLT. A host
        // deadline can land between them; compare all schedules at HLT.
        return cpu.read32(kData + 0x18) != 0 &&
            board.inspect_started_processors_with_id([](const Cpu& worker, unsigned id) {
                return id == 1 && worker.halted;
            });
    };
    while (!cpu.fault && !board.faulted_cpu() && !finished()) {
        const auto now = Clock::now();
        require(now - start < std::chrono::seconds(120), std::string("guest timed out: ") + name(schedule));
        board.run(UINT32_MAX, now + std::chrono::milliseconds(8));
    }
    Outcome out;
    out.ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    require(!cpu.fault && !board.faulted_cpu() && cpu.read64(kData + 0x50) == kProcessors,
            std::string("CPU state: ") + name(schedule));

    out.rcx = cpu.read64(kData + 0x20);
    out.rdx = cpu.read64(kData + 0x28);
    out.flags = cpu.read64(kData + 0x30);
    out.flags_sum = cpu.read64(kData + 0x58);
    out.steps = board.processor_steps(1);
    require(out.rcx == kBase + kBytes && out.rdx == 0, "the fill ended at another address or count");
    // ZF and PF from the last DEC, no carry from the last ADD.
    require((out.flags & 0x8d5) == 0x44, "the last DEC and ADD left other flags");

    std::vector<std::uint8_t> bytes(kPage);
    for (std::uint64_t page = 0; page < kPages; ++page) {
        cpu.memory.read_block(kBase + page * kPage, bytes.data(), kPage);
        for (const auto byte : bytes)
            require(byte == 0, std::string(name(schedule)) + ": page " + std::to_string(page) + " is not zero");
    }
    for (const auto fence : fences) {
        for (std::uint64_t page = 0; page < 2; ++page) {
            cpu.memory.read_block(fence + page * kPage, bytes.data(), kPage);
            for (std::uint64_t i = 0; i < kPage; ++i)
                require(bytes[i] == sentinel(fence + page * kPage + i),
                        std::string(name(schedule)) + ": a byte outside the range changed");
        }
    }

    const auto& fill = board.zero_fill_stats();
    out.holds = fill.bursts;
    out.pages = fill.pages;
    out.fill_steps = fill.steps;
    out.largest = fill.largest_burst_pages;
    out.extended = fill.extended_bursts;
    out.sampled_ns = fill.sampled_ns;
    out.sampled_pages = fill.sampled_pages;
    out.regions = fill.regions;
    out.region_pages = fill.region_pages;
    out.largest_region = fill.largest_region_pages;
    out.bus_grants = board.processor_bus_wait(1).grants;
    out.promoted = cpu.memory.range_rule_stats().uniform_pages_promoted;
    board.inspect_configured_processors([&](const Cpu& processor) { out.translated += processor.ether_arm64_stats().steps; });
    require(fill.steps == board.secondary_zero_steps() && fill.steps <= kLoopSteps, "page-fill accounting");
    std::cout << "ZERO_FILL schedule=" << name(schedule) << " threaded=" << threaded << " busy_peer=" << busy_peer
              << " pages=" << kPages << " cpu1_steps=" << out.steps << " fill_steps=" << out.fill_steps << " of "
              << kLoopSteps << " holds=" << out.holds << " operator_pages=" << out.pages << " largest_burst="
              << out.largest << " extended_bursts=" << out.extended << " cpu1_bus_grants=" << out.bus_grants
              << " uniform_pages_promoted=" << out.promoted << " translated_steps=" << out.translated
              << " regions=" << out.regions << " region_pages=" << out.region_pages << " largest_region="
              << out.largest_region
              << " sampled_ns_per_page=" << (out.sampled_pages ? out.sampled_ns / out.sampled_pages : 0)
              << " host_ms=" << out.ms << '\n';
    return out;
}

void compare(bool threaded, bool busy_peer) {
    const auto reference = run(Schedule::Reference, threaded, busy_peer);
    const auto one = run(Schedule::OnePage, threaded, busy_peer);
    const auto burst = run(Schedule::Burst, threaded, busy_peer);
    // Laplace 10: the pages of a burst as one transformation of processor and memory.
    const auto region = run(Schedule::Region, threaded, busy_peer);
    require(reference.holds == 0, "the reference used the fill operator");
    require(region == reference, "the region differs from the reference in registers, flags or retired steps");
    require(region.largest <= kBurstPages && region.largest_region <= kBurstPages, "a region passed the burst limit");
    require(burst.regions == 0 && one.regions == 0, "a schedule without regions published one");
    require(one == reference, "one page per hold differs from the reference in registers, flags or retired steps");
    require(burst == reference, "the burst differs from the reference in registers, flags or retired steps");
    require(one.largest == 1 && one.holds == one.pages && one.extended == 0,
            "a burst limit of one page filled more than one page per hold");
    require(burst.largest <= kBurstPages, "a burst passed its page limit");
    // Translated blocks (ARM64 hosts) may run part of the loop themselves.
    // The equalities above hold either way; how much reaches the operator is
    // reported, and required only where nothing else can run the loop.
    const bool operator_only = !reference.translated && !one.translated && !burst.translated;
    if (operator_only) {
        // The first round of every call, and any turn that finds a peer with
        // a pending event, goes through the interpreter.
        require(one.fill_steps * 100 >= kLoopSteps * 95 && burst.fill_steps * 100 >= kLoopSteps * 95,
                "the operator left more than five percent of the loop to the interpreter");
        require(burst.holds * 8 <= burst.pages, "the burst averaged fewer than eight pages per hold");
        if (threaded && busy_peer)
            require(burst.bus_grants * 4 <= one.bus_grants,
                    "the burst did not take the bus at least four times less often");
        require(region.fill_steps * 100 >= kLoopSteps * 95, "the region left more than five percent to the interpreter");
        // Nearly every page reaches the memory inside a region, not as a call of its own.
        require(region.region_pages * 100 >= region.pages * 90 && region.regions * 8 <= region.region_pages,
                "the pages were not published by region");
    }
    std::cout << "ZERO_FILL_BURST_PASS threaded=" << threaded << " busy_peer=" << busy_peer
              << " operator_only=" << operator_only << " pages=" << kPages << " holds one_page=" << one.holds
              << " burst=" << burst.holds << " cpu1_bus_grants one_page=" << one.bus_grants << " burst="
              << burst.bus_grants << " host_ms reference=" << reference.ms << " one_page=" << one.ms
              << " burst=" << burst.ms << " region=" << region.ms << " regions=" << region.regions
              << " region_pages=" << region.region_pages << " sampled_ns_per_page burst="
              << (burst.sampled_pages ? burst.sampled_ns / burst.sampled_pages : 0) << " region="
              << (region.sampled_pages ? region.sampled_ns / region.sampled_pages : 0) << '\n';
}
}  // namespace

int main() {
    try {
        compare(false, false);
        compare(true, false);
        compare(true, true);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "zero_fill_burst_test: " << error.what() << '\n';
        return 1;
    }
}
