#include "c06_motherboard.hpp"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using cosmic_pc::Cpu;
using cosmic_pc::PcMachine;
using reverse_windows::AcpiC06;
using reverse_windows::PcMotherboardC06;

#if !defined(PRIME_R106_BASELINE) && !defined(PRIME_R105_BASELINE) && !defined(PRIME_R103_BASELINE) && !defined(PRIME_R102_BASELINE) && !defined(PRIME_R101_BASELINE)
#define PRIME_HAS_R107_GRANTS 1
#else
#define PRIME_HAS_R107_GRANTS 0
#endif

#if !defined(PRIME_R101_BASELINE) && !defined(PRIME_R102_BASELINE) && !defined(PRIME_R103_BASELINE) && \
    !defined(PRIME_R104_BASELINE) && !defined(PRIME_R105_BASELINE) && !defined(PRIME_R106_BASELINE) && \
    !defined(PRIME_R107_BASELINE)
#define PRIME_HAS_C06_READY_WAKE_TESTS 1
#else
#define PRIME_HAS_C06_READY_WAKE_TESTS 0
#endif

namespace {
constexpr auto kLapic = PcMotherboardC06::kLocalApic;
constexpr unsigned kProcessors = 16;
constexpr unsigned kSharedCounter = 0x3200;
constexpr std::uint8_t kStartupVector = 8;
constexpr unsigned kSmpEntry = (kStartupVector << 12) + 0x100;
constexpr unsigned kStartFlag = 0x4400, kJobs = 0x4500, kJobBytes = 32;

void require(bool condition, const std::string& problem) {
    if (!condition) throw std::runtime_error(problem);
}

std::uint64_t topology_leaf(Cpu& cpu, unsigned level) {
    cpu.reset(0, 0x7100);
    cpu.a20_enabled = true;
    cpu.write16(0x7100, 0xa20f);
    cpu.regs[Cpu::EAX] = 0x0b;
    cpu.regs[Cpu::ECX] = level;
    require(cpu.step() == cosmic_pc::StepResult::Executed, "CPUID on the boot CPU");
    return cpu.regs[Cpu::EAX] | (cpu.regs[Cpu::EBX] << 8) | (cpu.regs[Cpu::ECX] << 24);
}

void check_acpi(Cpu& cpu) {
    constexpr auto madt = AcpiC06::madt_address;
    const auto size = cpu.read32(madt + 4);
    require(size == AcpiC06::madt_bytes + 8 * (kProcessors - 1), "MADT has 16 processor records");
    unsigned sum = 0;
    for (unsigned i = 0; i < size; ++i) sum += cpu.read8(madt + i);
    require((sum & 255U) == 0, "MADT checksum");
    for (unsigned id = 0; id < kProcessors; ++id) {
        const auto record = madt + 44 + id * 8U;
        require(cpu.read8(record) == 0 && cpu.read8(record + 1) == 8 &&
                cpu.read8(record + 2) == id && cpu.read8(record + 3) == id &&
                cpu.read32(record + 4) == 1, "MADT enabled APIC ID " + std::to_string(id));
    }
    require(cpu.read8(madt + 44 + 8 * kProcessors + 2) == kProcessors, "unique I/O APIC ID");
    const auto dsdt = cpu.read32(AcpiC06::fadt_address + 40);
    require(dsdt == AcpiC06::smp_dsdt_address, "FADT points to the SMP DSDT");
    std::string aml;
    sum = 0;
    for (unsigned i = 0; i < cpu.read32(dsdt + 4); ++i) {
        const auto byte = cpu.read8(dsdt + i);
        aml += char(byte);
        sum += byte;
    }
    require((sum & 255U) == 0, "DSDT checksum");
    std::size_t cursor = 0;
    for (unsigned id = 0; id < kProcessors; ++id) {
        cursor = aml.find("ACPI0007", cursor);
        require(cursor != std::string::npos &&
                aml.substr(cursor + 10, 4) == "_UID" &&
                std::uint8_t(aml[cursor + 15]) == id, "DSDT device UID " + std::to_string(id));
        cursor += 16;
    }
}

void install_trampoline(Cpu& boot) {
    // Executed by all APs from the page selected by the startup IPI. Index the
    // result area by CPUID APIC ID and atomically increment one shared word.
    constexpr std::uint8_t startup[] = {
        0x66,0xb8,0x0b,0x00,0x00,0x00, 0x66,0x31,0xc9, 0x0f,0xa2, // CPUID.0B.0
        0x89,0xd6, 0xc1,0xe6,0x02,                               // SI = APIC ID * 4
        0x66,0x89,0x84,0x00,0x30, 0x66,0x89,0x9c,0x40,0x30,        // shift; SMT count
        0x66,0xb8,0x0b,0x00,0x00,0x00, 0x66,0xb9,0x01,0x00,0x00,0x00,0x0f,0xa2,
        0x66,0x89,0x84,0x80,0x30, 0x66,0x89,0x9c,0xc0,0x30,        // shift; package count
        0x66,0x89,0x94,0x00,0x31,                                 // APIC ID
        0x88,0xd0,0xe6,0xe9,                                       // OUT 0xE9, APIC ID.
        0x66,0xb9,0x1b,0x00,0x00,0x00, 0x0f,0x32,                 // RDMSR IA32_APIC_BASE
        0x66,0x89,0x84,0x40,0x31,
        0xf0,0x66,0xff,0x06,0x00,0x32,                             // LOCK INC [0x3200]
        0xfa,0xf4                                                  // CLI; HLT
    };
    boot.memory.write_block(std::uint32_t(kStartupVector) << 12, startup, sizeof(startup));
}

void test_sixteen_processors_seven_workers_guest_ipi(unsigned worker_limit = 7, bool directed = false,
                                                       bool seeded = false, bool serial_only = false) {
    constexpr unsigned handshake = 0xa200, ids = 0xa100, apic_bases = 0xa140;
    std::array<std::thread::id, kProcessors> hosts{};
    hosts[0] = std::this_thread::get_id();
    PcMachine pc(seeded ? PcMotherboardC06::kPrimeRamAddressSpaceBytes : 4U << 20, 64U << 20);
    if (seeded) {
        pc.cpu.memory.configure_seeded_field(0, 1ULL << 20, true);
        pc.reserve_pci_mmio(true);
    }
    pc.boot_long_mode_demo();
    pc.run(4000);
    require(pc.cpu.is_long_mode() && pc.cpu.halted && !pc.cpu.fault, "long64 guest IPI sender");
    constexpr std::uint64_t high_page = 32ULL << 30;
    std::array<std::uint8_t, 32> seed_before{};
    if (seeded) {
        require(pc.cpu.memory.seeded_field() && pc.cpu.memory.field_writes() &&
                pc.usable_ram_bytes() == 64ULL << 30 && cosmic_pc::MemoryFabric::kRamBusBytes == MUNDO_X_RAM_BUS_BITS / 8,
                "seeded 64 GiB QRAM with 256-bit transport must remain enabled");
        pc.cpu.memory.read_block(high_page, seed_before.data(), seed_before.size());
    }
    pc.cpu.out_hook = [&](std::uint16_t port, unsigned width, std::uint32_t value) {
        if (port != 0xe9 || width != 1 || !value || value >= kProcessors) return false;
        hosts[value] = std::this_thread::get_id();
        return true;
    };
    PcMotherboardC06 board(pc, nullptr, {}, 0, {}, nullptr, {8, 2});
    if (!serial_only) board.enable_threaded_smp(worker_limit);
    auto& cpu = pc.cpu;
    cpu.eip = 0x7200;
    cpu.halted = false;
    cpu.eflags = 2;
    cpu.a20_enabled = true;
    cpu.write64(0x2000 + 3 * 8, 0x6003);
    cpu.write64(0x6000 + ((kLapic >> 21) & 511) * 8, kLapic | 0x83);
    // Keep the AP handshakes clear of the long64 BSP's 1000h..3000h page tables.
    constexpr std::uint8_t startup[]{
        0x66,0xb8,0x0b,0,0,0,0x66,0x31,0xc9,0x0f,0xa2,
        0x89,0xd6,0xc1,0xe6,2,0x66,0x89,0x94,0,0xa1,
        0x88,0xd0,0xe6,0xe9,
        0x66,0xb9,0x1b,0,0,0,0x0f,0x32,0x66,0x89,0x84,0x40,0xa1,
        0xf0,0x66,0xff,0x06,0,0xa2,0xf3,0x90,0xeb,0xfc
    };
    cpu.memory.write_block(kStartupVector << 12, startup, sizeof(startup));
    // The long64 guest BSP issues all three xAPIC commands through mapped
    // MMIO. No host helper marks APs started or running.
    constexpr std::uint8_t sender[]{
        0xbb,0,0,0xe0,0xfe,
        0xc7,0x83,0,3,0,0,0,0xc5,0x0c,0,
        0xc7,0x83,0,3,0,0,0,0x85,0x0c,0,
        0xc7,0x83,0,3,0,0,8,0x06,0x0c,0,
        0xf3,0x90,0xeb,0xfc
    };
    if (!directed) cpu.memory.write_block(0x7200, sender, sizeof(sender));
    else {
        // Match the historical candidate's per-AP ICR totals: a directed
        // INIT assert/deassert, SIPI and duplicate SIPI for each AP. The
        // guest itself waits for the real LOCK INC handshake before proceeding.
        std::vector<std::uint8_t> program{0xbb,0,0,0xe0,0xfe};
        auto imm32 = [&](std::uint32_t v) {
            for (unsigned shift = 0; shift < 32; shift += 8) program.push_back(std::uint8_t(v >> shift));
        };
        auto icr = [&](unsigned offset, std::uint32_t value) {
            program.insert(program.end(), {0xc7,0x83}); imm32(offset); imm32(value);
        };
        for (unsigned id = 1; id < kProcessors; ++id) {
            icr(0x310, id << 24); icr(0x300, 0xc500); icr(0x300, 0x8500);
            icr(0x300, 0x600 | kStartupVector); icr(0x300, 0x600 | (kStartupVector + 1));
            // cmp dword [abs handshake], id; jne back to cmp.
            program.insert(program.end(), {0x83,0x3c,0x25}); imm32(handshake);
            program.push_back(std::uint8_t(id)); program.insert(program.end(), {0x75,0xf6});
        }
        program.insert(program.end(), {0xf3,0x90,0xeb,0xfc});
        cpu.memory.write_block(0x7200, program.data(), program.size());
    }
    const auto cold = board.infinite_core_smp_stats();
    require(cold.connected_mask == 0xffff && cold.ready_mask == 1 &&
                cold.superposition_verified_mask == 1 && cold.dispatched_mask == 0 &&
                cold.bsp_boot_links == 1 && cold.sipi_transfers == 0 && cold.pending_mask == 0,
            "all vCPU linked; only BSP activated, no fabricated AP startup or pre-board work");
    require(board.processors_started() == 1, "APs cannot run before the guest sends SIPIs");
    for (unsigned id = 1; id < kProcessors; ++id)
        require(std::string(board.processor_state(id)) == "wait_for_sipi" && !board.processor_steps(id),
                "an unstarted AP must have no retired handshake");
    for (unsigned turn = 0; turn < 256 && cpu.read32(handshake) != 15; ++turn) {
        const auto before = board.total_processor_steps();
        board.run(1025);
        require(board.total_processor_steps() - before <= 1025, "16/7 dispatch exceeded its shared budget");
        if (const auto* fault = board.faulted_cpu()) throw std::runtime_error(fault->fault->describe());
    }
    board.run(1025); // All APs must retire their post-handshake PAUSE loop as well.
    if (cpu.fault) throw std::runtime_error(cpu.fault->describe());
    require(!cpu.fault && !board.faulted_cpu() && cpu.read32(handshake) == 15,
            "each of the fifteen APs must execute exactly one atomic shared handshake");
    const auto ipis = board.startup_ipis();
    require(ipis.sipi_selected_mask == 0xfffe && ipis.sipi_queued_mask == 0xfffe &&
                ipis.sipi_applied_mask == 0xfffe && ipis.sipi_targets_applied == 15 &&
                board.processors_started() == 16, "all guest-directed SIPIs must reach the sixteen vCPUs");
    for (unsigned id = 0; id < kProcessors; ++id) {
        require(board.processor_steps(id) > 0 && std::string(board.processor_state(id)) == "running",
                "running state must follow actual guest retirement on vCPU " + std::to_string(id));
        if (!id) continue;
        require(hosts[id] != std::thread::id{} && cpu.read32(ids + 4 * id) == id &&
                    cpu.read32(apic_bases + 4 * id) == (kLapic | 0x800U),
                "high APIC IDs must publish their real identity through the shared RAM handshake");
    }
    const std::set<std::thread::id> distinct_hosts(hosts.begin(), hosts.end());
    require(board.worker_count() == worker_limit && distinct_hosts.size() <= worker_limit &&
                (worker_limit == 1 || distinct_hosts.size() > 1),
            "sixteen virtual processors must multiplex on the configured host lanes");
    const auto expected_links = 0xffffU;
    const auto links = board.infinite_core_smp_stats();
    require(links.connected_mask == expected_links && links.pending_mask == 0 &&
                links.ready_mask == expected_links && links.superposition_verified_mask == expected_links &&
                links.dispatched_mask == expected_links && links.core_revision > 0,
            "all sixteen vCPU must use their InfiniteCore Bell-parity route");
    require(links.bsp_boot_links == 1 && links.sipi_transfers == kProcessors - 1 &&
                links.sipi_links_loaded == links.sipi_transfers && links.init_links == links.sipi_transfers,
            "one InfiniteCore INIT/link transfer per AP, separate BSP activation");
    require(board.infinite_core_worker_lanes(0) != 0 &&
                (board.infinite_core_worker_lanes(0) >> worker_limit) == 0,
            "BSP must retire through its authorized InfiniteCore execution link");
    require(ipis.init_selected_mask == 0xfffe && ipis.init_queued_mask == 0xfffe &&
                ipis.init_applied_mask == 0xfffe, "all INITs must reach their executors");
    if (directed) require(ipis.init_icr_writes == 30 && ipis.sipi_icr_writes == 30,
                          "historical directed ICR pattern");
    for (unsigned id = 1; id < kProcessors; ++id) {
        const auto& trace = board.startup_trace(id);
        require(trace.init_queued == 1 && trace.init_applied == 1 && trace.sipi_queued == 1 &&
                trace.sipi_applied == 1 && trace.last_sipi_vector == kStartupVector &&
                trace.sipi_selected == (directed ? 2U : 1U) && board.processor_epoch_steps(id) > 0,
                "per-AP causal startup trace " + std::to_string(id));
        if (expected_links & (1U << id)) require(board.infinite_core_worker_lanes(id) != 0 &&
                    (board.infinite_core_worker_lanes(id) >> worker_limit) == 0,
                    "linked AP really retired on a valid host lane " + std::to_string(id));
    }
    if (seeded) {
        std::array<std::uint8_t, 32> observed{}, pattern{};
        pattern.fill(0xa5);
        cpu.memory.read_block(high_page, observed.data(), observed.size());
        require(observed == seed_before, "SMP changed an unrelated high seeded page");
        cpu.memory.write_block(high_page, pattern.data(), pattern.size());
        cpu.memory.read_block(high_page, observed.data(), observed.size());
        require(observed == pattern, "256-bit high QRAM read/write integrity");
        cpu.memory.write_block(high_page, seed_before.data(), seed_before.size());
        cpu.memory.read_block(high_page, observed.data(), observed.size());
        const auto metrics = cpu.memory.metrics();
        require(observed == seed_before && metrics.backing_bytes == 0 && metrics.backing_writes == 0 &&
                cpu.memory.allocated_bytes() <= cpu.memory.budget_bytes(), "seed restore or no-spill invariant");
        std::cout << "INFINITECORE_QRAM_PASS logical_bytes=" << pc.usable_ram_bytes()
                  << " bus_bytes=" << cosmic_pc::MemoryFabric::kRamBusBytes
                  << " resident_bytes=" << cpu.memory.allocated_bytes()
                  << " spilled_bytes=" << metrics.backing_bytes << '\n';
    }
    std::cout << "INFINITECORE_ROUTE_PASS connected=" << links.connected_mask
              << " ready=" << links.ready_mask << " dispatched=" << links.dispatched_mask
              << " transfers=" << links.sipi_transfers << " core_revision=" << links.core_revision
              << " directed=" << directed << " worker_limit=" << worker_limit << '\n';
    std::cout << "SMP_SIXTEEN_ON_SEVEN_PASS guest_sipi_mask=65534 applied_mask=65534"
                 " started=16 running=16 handshake=15 host_workers=" << worker_limit << " distinct_hosts="
              << distinct_hosts.size() << " linked_ids=0..15 serial_only=" << serial_only << '\n';
    for (const unsigned restart_id : {1U, 15U}) {
        const auto previous_links = board.infinite_core_smp_stats();
        const auto previous_handshake = cpu.read32(handshake);
        const auto before_restart = board.processor_steps(restart_id);
        cpu.write32(kLapic + 0x310, restart_id << 24);
        cpu.write32(kLapic + 0x300, 0x600 | (kStartupVector + 1));
        board.run(1025);
        require(cpu.read32(handshake) == previous_handshake && board.infinite_core_smp_stats().sipi_transfers == previous_links.sipi_transfers,
                "duplicate SIPI to online linked AP must not create another startup");
        cpu.write32(kLapic + 0x300, 0xc500);
        cpu.write32(kLapic + 0x300, 0x8500);
        board.run(1025);
        const auto waiting = board.infinite_core_smp_stats();
        require((waiting.ready_mask & (1U << restart_id)) == 0 &&
                (waiting.dispatched_mask & (1U << restart_id)) == 0 &&
                board.processor_epoch_steps(restart_id) == 0 &&
                board.infinite_core_worker_lanes(restart_id) == 0 &&
                cpu.read32(handshake) == previous_handshake,
                "INIT revokes authorization and no AP may execute until SIPI");
        cpu.write32(kLapic + 0x300, 0x600 | kStartupVector);
        cpu.write32(kLapic + 0x300, 0x600 | (kStartupVector + 1));
        for (unsigned turn = 0; turn < 128 && cpu.read32(handshake) != previous_handshake + 1; ++turn) board.run(1025);
        const auto again = board.infinite_core_smp_stats();
        const auto& restart = board.startup_trace(restart_id);
        require(!board.faulted_cpu() && cpu.read32(handshake) == previous_handshake + 1 &&
                    again.sipi_transfers == previous_links.sipi_transfers + 1 && again.ready_mask == expected_links &&
                    again.dispatched_mask == expected_links && board.processor_steps(restart_id) > before_restart &&
                    restart.init_applied == 2 && restart.sipi_applied == 2 && restart.last_sipi_vector == kStartupVector,
                "directed linked AP restart must retire a fresh guest handshake exactly once");
        std::cout << "INFINITECORE_RESTART_PASS ap=" << restart_id << " transfers=" << again.sipi_transfers << '\n';
    }
    if (serial_only) {
        // A later switch to workers must retain all AP activations and counters.
        board.enable_threaded_smp(7);
        const auto after_enable = board.infinite_core_smp_stats();
        require(after_enable.connected_mask == 0xffff && after_enable.ready_mask == 0xffff &&
                after_enable.dispatched_mask == 0xffff && after_enable.sipi_transfers == 17,
                "worker enable must preserve InfiniteCore state");
    }
    pc.reset();
    const auto reset_links = board.infinite_core_smp_stats();
    require(reset_links.connected_mask == 0xffff && reset_links.ready_mask == 1 &&
            reset_links.dispatched_mask == 0 && reset_links.pending_mask == 0 &&
            reset_links.bsp_boot_links == 1 && reset_links.sipi_transfers == 0 &&
            board.processors_started() == 1, "reset must start a fresh InfiniteCore epoch");
}

void test_eight_cores_sixteen_threads(bool threaded, unsigned worker_limit = kProcessors) {
    std::array<std::thread::id, kProcessors> hosts{};
    hosts[0] = std::this_thread::get_id();
    PcMachine pc(4U << 20);
    pc.boot_demo();
    pc.cpu.out_hook = [&](std::uint16_t port, unsigned width, std::uint32_t value) {
        if (port != 0xe9 || width != 1 || value == 0 || value >= kProcessors) return false;
        hosts[value] = std::this_thread::get_id();
        return true;
    };
    PcMotherboardC06 board(pc, nullptr, {}, 0, {}, nullptr, {8, 2});
    if (threaded) board.enable_threaded_smp(worker_limit);
    check_acpi(pc.cpu);
    require(topology_leaf(pc.cpu,0) == (1ULL | (2ULL << 8) | (0x100ULL << 24)), "SMT topology");
    require(topology_leaf(pc.cpu,1) == (4ULL | (16ULL << 8) | (0x201ULL << 24)), "package topology");
    require(topology_leaf(pc.cpu,2) == (2ULL << 24), "end of topology enumeration");

    pc.cpu.reset(0, 0x7200);
    pc.cpu.a20_enabled = true;
    pc.cpu.write16(0x7200, 0xfeeb);  // BSP runs a bounded spin until the test ends.
    install_trampoline(pc.cpu);
    board.run(32);
    require(board.processors_started() == 1 && pc.cpu.read32(kSharedCounter) == 0,
            "only BSP runs before INIT/SIPI");
    const auto initial_irqs = board.evidence().irq_delivered;
    pc.cpu.write32(kLapic + 0x300, 0x000cc500); // INIT asserted, all excluding BSP
    pc.cpu.write32(kLapic + 0x300, 0x000c8500); // INIT level deassert
    pc.cpu.write32(kLapic + 0x300, 0x000c0600 | kStartupVector);
    pc.cpu.write32(kLapic + 0x300, 0x000c0600 | (kStartupVector + 1)); // first SIPI wins
    const auto queued = board.startup_ipis();
    constexpr auto secondary_mask = ((1U << kProcessors) - 1U) & ~1U;
    require(queued.init_icr_writes == 2 && queued.init_targets_queued == kProcessors - 1 &&
                queued.sipi_icr_writes == 2 && queued.sipi_targets_queued == kProcessors - 1 &&
                queued.sipi_targets_applied == 0 && queued.sipi_applied_mask == 0 &&
                queued.sipi_selected_mask == secondary_mask && queued.sipi_queued_mask == secondary_mask,
            "startup counters separate ICR writes, queued targets, and AP starts");
    const auto start_steps = board.total_processor_steps();
    for (unsigned i = 0; i < 64; ++i) board.run(1);
    require(board.processors_started() == kProcessors, "small budgets do not starve any AP");
    board.run(640); // The workers contend for the same RAM word.
    require(board.total_processor_steps() <= start_steps + 704,
            "a VM step budget is shared by its processors");
    require(!board.faulted_cpu(), "all startup guest code must execute");
    require(board.processors_started() == kProcessors && pc.cpu.read32(kSharedCounter) == 15,
            "all 15 APs ran x86 LOCK INC on one shared RAM word");
    require(board.startup_ipis().sipi_targets_applied == kProcessors - 1 &&
                board.startup_ipis().sipi_applied_mask == secondary_mask &&
                board.evidence().irq_delivered == initial_irqs,
            "applied SIPIs count separately from delivered maskable IRQs");
    require(board.worker_count() >= 1 && board.worker_count() <= kProcessors, "bounded host worker count");
    for (unsigned id = 1; id < kProcessors; ++id) {
        const auto offset = id * 4;
        require(hosts[id] != std::thread::id{}, "each AP must reach the guest I/O probe");
        require(pc.cpu.read32(0x3000 + offset) == 1 && pc.cpu.read32(0x3040 + offset) == 2 &&
                pc.cpu.read32(0x3080 + offset) == 4 && pc.cpu.read32(0x30c0 + offset) == 16 &&
                pc.cpu.read32(0x3100 + offset) == id &&
                pc.cpu.read32(0x3140 + offset) == (kLapic | 0x800U) &&
                board.processor_steps(id) > 0, "independent CPU state and APIC ID " + std::to_string(id));
    }
    const std::set<std::thread::id> distinct_hosts(hosts.begin(), hosts.end());
    const auto& dispatch = board.threaded_smp_stats();
    if (threaded) {
        require(distinct_hosts.size() == worker_limit && board.worker_count() == worker_limit &&
                    dispatch.peak_workers == worker_limit && dispatch.dispatches && dispatch.guest_steps,
                "All 16 real-mode vCPUs must use the bounded host pool without cached ARM64 loops");
        std::cout << "SMP_THREADED_INTERPRETER_PASS workers=" << distinct_hosts.size()
                  << " shared_atomic_counter=" << pc.cpu.read32(kSharedCounter) << '\n';
    } else {
        require(distinct_hosts.size() == 1 && !dispatch.dispatches,
                "the default scheduler keeps the deterministic serial startup path");
    }

    const auto ap1_steps = board.processor_steps(1);
    pc.cpu.write32(kLapic + 0x310, 1U << 24);
    pc.cpu.write32(kLapic + 0x300, 0x600U | kStartupVector);
    board.run(64);
    require(pc.cpu.read32(kSharedCounter) == 15 && board.processor_steps(1) == ap1_steps,
            "repeat SIPI must not reboot a running AP");
    const auto duplicate = board.startup_ipis();
    require(duplicate.sipi_icr_writes == 3 && duplicate.sipi_targets_queued == kProcessors - 1 &&
                duplicate.sipi_targets_applied == kProcessors - 1,
            "SIPI to a running AP counts only as an ICR write");

    pc.cpu.write32(kLapic + 0x300, 0xc500U);
    pc.cpu.write32(kLapic + 0x300, 0x600U | kStartupVector);
    board.run(128);
    require(pc.cpu.read32(kSharedCounter) == 16 && board.processor_steps(1) > ap1_steps,
            "a directed INIT followed by SIPI restarts just the addressed AP");
    const auto restarted = board.startup_ipis();
    require(restarted.init_icr_writes == 3 && restarted.init_targets_queued == kProcessors &&
                restarted.sipi_icr_writes == 4 && restarted.sipi_targets_queued == kProcessors &&
                restarted.sipi_targets_applied == kProcessors,
            "one directed AP restart adds one queued and one applied SIPI");
    pc.reset();
    require(board.processors_started() == 1 && pc.cpu.read32(kSharedCounter) == 0,
            "machine reset clears AP execution and shared RAM");
    const auto reset = board.startup_ipis();
    require(reset.init_icr_writes == 0 && reset.sipi_icr_writes == 0 && reset.init_targets_queued == 0 &&
                reset.sipi_targets_queued == 0 && reset.sipi_targets_applied == 0,
            "a machine reset begins a new phase for the startup counters");
    require(!dispatch.dispatches && !dispatch.guest_steps && !dispatch.last_workers && !dispatch.peak_workers,
            "a machine reset clears per-phase thread evidence");
    check_acpi(pc.cpu);
}
// Enter the flat 32-bit code segment at 0008:9020 from a real-mode startup page.
void install_protected32_entry(Cpu& cpu, unsigned address) {
    cpu.write16(0x2800,23);
    cpu.write32(0x2802,0x2810);
    cpu.write64(0x2818,0x00cf9a000000ffffULL);
    cpu.write64(0x2820,0x00cf92000000ffffULL);
    constexpr std::uint8_t startup[] = {
        0xfa, 0x0f,0x01,0x16,0x00,0x28,               // CLI; LGDT [2800h]
        0x0f,0x20,0xc0, 0x0c,0x01, 0x0f,0x22,0xc0,   // Set CR0.PE.
        0x66,0xea,0x20,0x90,0x00,0x00,0x08,0x00};    // Far jump into code32.
    cpu.memory.write_block(address,startup,sizeof(startup));
}

#if PRIME_HAS_C06_READY_WAKE_TESTS
void test_windows_cpuid_topology(bool threaded) {
    constexpr unsigned snapshots = 0x5000;
    constexpr unsigned snapshot_bytes = 128;
    constexpr unsigned register_bytes = 16;
    constexpr unsigned protected_entry = 0x9020;
    constexpr std::array<std::array<std::uint8_t, 2>, 6> queries{{
        {1, 0}, {0x0b, 1}, {0x1f, 0}, {0x1f, 1}, {0x1f, 2}, {4, 2}
    }};

    PcMachine pc(4U << 20);
    pc.boot_demo();
    auto& cpu = pc.cpu;
    cpu.use_windows_x64_profile();
    PcMotherboardC06 board(pc, nullptr, {}, 0, {}, nullptr, {8, 2});
    if (threaded) board.enable_threaded_smp();
    cpu.reset(0, 0x7200);
    cpu.a20_enabled = true;
    install_protected32_entry(cpu, 0x7200);
    install_protected32_entry(cpu, unsigned(kStartupVector) << 12);

    // Each vCPU indexes its snapshot by the xAPIC MMIO ID independently of CPUID.
    std::vector<std::uint8_t> probe{
        0x66,0xb8,0x10,0x00,0x8e,0xd8,           // MOV DS,0010h through AX.
        0x8b,0x3d,0x20,0x00,0xe0,0xfe,           // MOV EDI,[FEE00020h].
        0xc1,0xef,0x18,0xc1,0xe7,0x07,           // EDI = (MMIO ID >> 24) * 128.
        0x81,0xc7,0x00,0x50,0x00,0x00,           // ADD EDI,5000h.
    };
    for (unsigned i = 0; i < queries.size(); ++i) {
        const auto [leaf, subleaf] = queries[i];
        const auto offset = std::uint8_t(i * register_bytes);
        const std::uint8_t code[] = {
            0xb8,leaf,0,0,0, 0xb9,subleaf,0,0,0, 0x0f,0xa2, // CPUID.
            0x89,0x47,offset,                               // MOV [EDI+offset],EAX.
            0x89,0x5f,std::uint8_t(offset+4),               // EBX.
            0x89,0x4f,std::uint8_t(offset+8),               // ECX.
            0x89,0x57,std::uint8_t(offset+12),               // EDX.
        };
        probe.insert(probe.end(), std::begin(code), std::end(code));
    }
    constexpr auto msr_offset = std::uint8_t(queries.size() * register_bytes);
    constexpr std::uint8_t end[] = {
        0xb9,0x1b,0,0,0,0x0f,0x32, // RDMSR IA32_APIC_BASE.
        0x89,0x47,msr_offset,0x89,0x57,msr_offset+4,0xfa,0xf4
    };
    probe.insert(probe.end(), std::begin(end), std::end(end));
    cpu.memory.write_block(protected_entry, probe.data(), probe.size());

    cpu.write32(kLapic + 0x300, 0x000cc500); // INIT all excluding BSP.
    cpu.write32(kLapic + 0x300, 0x000c0600 | kStartupVector);
    board.run(2048);
    require(!board.faulted_cpu() && board.processors_started() == kProcessors,
            "all Windows-profile CPUs must execute the topology probe");
    check_acpi(cpu);
    for (unsigned id = 0; id < kProcessors; ++id) {
        const auto base = snapshots + id * snapshot_bytes;
        const auto read = [&](unsigned query) {
            const auto offset = base + query * register_bytes;
            return std::array<std::uint32_t, 4>{cpu.read32(offset), cpu.read32(offset + 4),
                                              cpu.read32(offset + 8), cpu.read32(offset + 12)};
        };
        const auto version = read(0);
        const auto madt_id = cpu.read8(AcpiC06::madt_address + 44 + id * 8U + 3);
        require(version[1] >> 24 == madt_id && ((version[1] >> 16) & 0xff) == kProcessors &&
                !(version[2] & (1U << 21)) && (version[3] & (1U << 9)),
                "CPUID.1 must match MADT and MMIO xAPIC ID " + std::to_string(id));
        require(read(1) == std::array<std::uint32_t, 4>{4, kProcessors, 0x201, madt_id} &&
                read(2) == std::array<std::uint32_t, 4>{1, 2, 0x100, madt_id} &&
                read(3) == read(1) && read(4) == std::array<std::uint32_t, 4>{0, 0, 2, madt_id},
                "extended CPUID topology must match MADT and MMIO xAPIC ID " + std::to_string(id));
        require(read(5) == std::array<std::uint32_t, 4>{0x1c004143, 0x01c0003f, 511, 0},
                "CPUID.4 unified L2 must be shared by two threads per core");
        require(cpu.read64(base + msr_offset) == (kLapic | 0x800U | (id == 0 ? 0x100U : 0U)),
                "IA32_APIC_BASE must distinguish BSP and APs");
    }
    std::cout << "WINDOWS_SMP_CPUID_TOPOLOGY_PASS threaded=" << threaded
              << " logical_processors=" << kProcessors << '\n';
}
#endif

void test_secondary_interrupts(bool threaded, bool supervised = false) {
    PcMachine pc(4U << 20);
    pc.boot_demo();
    PcMotherboardC06 board(pc, nullptr, {}, 0, {}, nullptr, {2, 1});
    if (threaded) board.enable_threaded_smp();
    auto& cpu = pc.cpu;
    cpu.reset(0,0x7200);
    cpu.a20_enabled = true;
    cpu.write16(0x7200,0xfeeb);

    if (supervised) {
        board.enable_guest_supervisor();
        install_protected32_entry(cpu, 0x7200);
        cpu.write16(0x9020, 0xfeeb);
        board.run(32);
        require(board.guest_supervisor_stats().handoff_step.has_value(), "supervision starts after firmware");
        cpu.eip = 0x7200;
        cpu.write16(0x7200, 0xfeeb);
    }
    install_protected32_entry(cpu, 0x9000);
    cpu.write16(0x2806,0x07ff);
    cpu.write32(0x2808,0x1000);
    cpu.write64(0x1208,0x00008e0000089200ULL); // Fixed interprocessor IRQ.
    cpu.write64(0x1210,0x00008e0000089230ULL); // LAPIC timer IRQ.
    // Switch the AP to 32-bit mode, read its own LAPIC ID, configure its
    // timer and wait with IF set, then acknowledge IRQs and return via IRET.
    constexpr std::uint8_t protected_init[] = {
        0x66,0xb8,0x10,0x00,0x8e,0xd8,0x8e,0xd0,0xbc,0x00,0x62,0x00,
        0x00,0x0f,0x01,0x1d,0x06,0x28,0x00,0x00,0xa1,0x20,0x00,0xe0,
        0xfe,0xc1,0xe8,0x18,0xa3,0x00,0x34,0x00,0x00,0xc7,0x05,0xf0,
        0x00,0xe0,0xfe,0xff,0x01,0x00,0x00,0xc7,0x05,0x20,0x03,0xe0,
        0xfe,0x42,0x00,0x00,0x00,0xc7,0x05,0xe0,0x03,0xe0,0xfe,0x0b,
        0x00,0x00,0x00,0xc7,0x05,0x80,0x03,0xe0,0xfe,0x28,0x00,0x00,
        0x00,0xfb,0xf4,0xeb,0xfd
    };
    constexpr std::uint8_t ipi_handler[] = {
        0xff,0x05,0x04,0x34,0x00,0x00,0xc7,0x05,0xb0,0x00,0xe0,0xfe,
        0x00,0x00,0x00,0x00,0xcf
    };
    constexpr std::uint8_t timer_handler[] = {
        0xff,0x05,0x08,0x34,0x00,0x00,0xc7,0x05,0xb0,0x00,0xe0,0xfe,
        0x00,0x00,0x00,0x00,0xcf
    };
    cpu.memory.write_block(0x9020,protected_init,sizeof(protected_init));
    cpu.memory.write_block(0x9200,ipi_handler,sizeof(ipi_handler));
    cpu.memory.write_block(0x9230,timer_handler,sizeof(timer_handler));
    cpu.write32(kLapic + 0x310,1U << 24);
    cpu.write32(kLapic + 0x300,0x0609U);
    board.run(256);
    if (const auto* fault = board.faulted_cpu()) throw std::runtime_error(fault->fault->describe());
    require(cpu.read32(0x3400) == 1, "AP-specific MMIO LAPIC identity");
    require(cpu.read32(0x3408) == 1, "the AP's own timer interrupted HLT");
    cpu.write32(kLapic + 0x300,0x41U);
    if (supervised) {
        const auto before = board.total_processor_steps();
        const auto bsp_before = board.processor_steps(0);
        const auto priority_before = board.guest_supervisor_stats().priority_grants;
        board.run(1);
        const auto& stats = board.guest_supervisor_stats();
        require(cpu.read32(0x3404) == 1 && board.processor_steps(0) == bsp_before &&
                board.total_processor_steps() - before == 1 && stats.priority_grants == priority_before + 1,
                "pending IPI ran on its target before ordinary CPU work, within the shared budget");
    }
    board.run(64);
    if (const auto* fault = board.faulted_cpu()) throw std::runtime_error(fault->fault->describe());
    require(cpu.read32(0x3404) == 1 && cpu.read32(0x3408) == 1 &&
            board.evidence().apic_irqs == 2, "directed IPI, EOI, and independent AP timer");
    if (supervised) {
        require(board.lapic_vector_stats()[0x41].eois == 1 && board.guest_supervisor_stats().priority_steps > 0,
                "supervision preserves one interrupt and one EOI");
        std::cout << "QRAM_SUPERVISOR threaded=" << threaded << ' ';
        board.write_guest_supervisor(std::cout);
        std::cout << '\n';
    }
}

void test_nmi_ipi(bool threaded) {
    PcMachine pc(4U << 20);
    pc.boot_demo();
    PcMotherboardC06 board(pc, nullptr, {}, 0, {}, nullptr, {2, 1});
    board.enable_active_clock();
    if (threaded) board.enable_threaded_smp();
    auto& cpu = pc.cpu;
    cpu.reset(0,0x7200);
    cpu.a20_enabled = true;
    install_protected32_entry(cpu,0x7200);
    install_protected32_entry(cpu,0x9000);
    cpu.write16(0x2806,0x07ff);
    cpu.write32(0x2808,0x1000);
    cpu.write64(0x1010,0x00008e0000089200ULL); // IDT vector 2.
    constexpr std::uint8_t setup[] = {
        0x66,0xb8,0x10,0, 0x8e,0xd8, 0x8e,0xd0,        // Flat data and stack segments.
        0xa1,0x20,0x00,0xe0,0xfe, 0xc1,0xe8,0x18,      // EAX = local APIC ID.
        0xbc,0x00,0x70,0,0, 0x89,0xc1, 0xc1,0xe0,0x0a, 0x29,0xc4, // Per-CPU stack.
        0xba,0,0,0,1, 0xd3,0xe2,                        // EDX = 1 << (24 + APIC ID).
        0x89,0x15,0xd0,0x00,0xe0,0xfe,                   // Set the logical destination bit.
        0x0f,0x01,0x1d,0x06,0x28,0,0, 0xfa,0xf4,0xeb,0xfd // LIDT; CLI; HLT loop.
    };
    constexpr std::uint8_t handler[] = {
        0x50, 0xa1,0x20,0x00,0xe0,0xfe, 0xc1,0xe8,0x16, // EAX = APIC ID * 4.
        0xff,0x80,0x00,0x36,0,0,                         // Increment only this CPU's counter.
        0x80,0x3d,0x10,0x36,0,0,0, 0x74,0xf7,           // Wait for the host to release IRET.
        0x58,0xcf                                       // IRET, without APIC EOI.
    };
    constexpr std::uint8_t send[] = {0x89,0x90,0x00,0x03,0,0,0xf4,0xeb,0xfd}; // ICR write and HLT loop.
    cpu.memory.write_block(0x9020,setup,sizeof(setup));
    cpu.memory.write_block(0x9200,handler,sizeof(handler));
    cpu.memory.write_block(0x9400,send,sizeof(send));
    cpu.write32(kLapic + 0x310,1U << 24);
    cpu.write32(kLapic + 0x300,0x0609);
    for (unsigned i = 0; i < 4; ++i) board.run(64);
    require(board.processors_started() == 2 && cpu.halted && !board.faulted_cpu(), "NMI fixture starts both CPUs");

    cpu.write32(kLapic + 0x310,2U << 24);
    cpu.regs[Cpu::EAX] = kLapic;
    cpu.regs[Cpu::EDX] = 0x0c00;
    cpu.eip = 0x9400;
    cpu.halted = false;
    for (unsigned i = 0; i < 4; ++i) board.run(64);
    require(!board.faulted_cpu() && !cpu.read32(0x3600) && cpu.read32(0x3604) == 1,
            "Windows-pattern ICR write wakes only the logical destination with IF clear");
    cpu.write32(kLapic + 0x300,0x0c00);
    board.run(64);
    require(cpu.read32(0x3604) == 1, "A second NMI stays pending inside the handler");
    cpu.write8(0x3610,1);
    for (unsigned i = 0; i < 4; ++i) board.run(64);
    require(!board.faulted_cpu() && cpu.read32(0x3604) == 2, "IRET allows delivery of the pending NMI");

    cpu.write32(kLapic + 0x300,0x000404ab); // Self NMI, with an ignored ICR vector.
    for (unsigned i = 0; i < 4; ++i) board.run(64);
    require(!board.faulted_cpu() && cpu.read32(0x3600) == 1 && cpu.read32(0x3604) == 2,
            "NMI uses the self shorthand and fixed vector 2");
    cpu.write32(kLapic + 0x300,0x000c0400); // Everyone except the sender.
    for (unsigned i = 0; i < 4; ++i) board.run(64);
    if (const auto* fault = board.faulted_cpu()) throw std::runtime_error(fault->fault->describe());
    require(cpu.read32(0x3600) == 1 && cpu.read32(0x3604) == 3, "NMI supports all-excluding-self shorthand");
    cpu.write32(kLapic + 0x300,0x00080400);
    for (unsigned i = 0; i < 4; ++i) board.run(64);
    require(!board.faulted_cpu() && cpu.read32(0x3600) == 2 && cpu.read32(0x3604) == 4 &&
            !board.evidence().apic_irqs && !board.lapic_vector_stats()[2].eois,
            "NMI broadcasts without setting maskable IRQ or EOI state");
}

void test_bsp_irq_during_ap_rep() {
    PcMachine pc(4U << 20);
    pc.boot_demo();
    pc.enable_boot_acceleration();
    bool armed = false;
    pc.cpu.out_hook = [&](std::uint16_t port, unsigned width, std::uint32_t) {
        if (port != 0xe9 || width != 1) return false;
        armed = true;
        return true;
    };
    PcMotherboardC06 board(pc, nullptr, {}, 0, {}, nullptr, {2, 1});
    auto& cpu = pc.cpu;
    cpu.reset(0, 0x7200);
    cpu.a20_enabled = true;
    cpu.eflags = Cpu::IF | 2;
    cpu.regs[Cpu::ESP] = 0x7000;
    cpu.write16(0x7200, 0xfeeb);
    cpu.write32(0x51 * 4, 0x7400); // BSP real-mode IRQ vector and IRET.
    cpu.write8(0x7400, 0xcf);
    cpu.out_hook(0x21, 1, 0xff);
    cpu.out_hook(0xa1, 1, 0xff);
    cpu.write32(kLapic + 0xf0, 0x1ff);
    install_protected32_entry(cpu, 0x9000);
    constexpr std::uint8_t code[] = {
        0x66,0xb8,0x10,0,0x8e,0xd8,0x8e,0xc0,       // Flat data and extra segments.
        0xbb,0,0,0xe0,0xfe, 0xc7,0x83,0xf0,0,0,0,0xff,1,0,0,
        0xbe,0,0x50,0,0, 0xbf,0,0x51,0,0, 0xb9,16,0,0,0,
        0xfc,0xfb,0x90,0xe6,0xe9,                     // Mark entry to the measured grant.
        0xc7,0x83,0,3,0,0,0x51,0,0,0,                // Interrupt BSP; AP's IRR stays clear.
        0xf3,0xa4,0xfa,0xf4
    };
    cpu.memory.write_block(0x9020, code, sizeof(code));
    for (unsigned i = 0; i < 16; ++i) cpu.write8(0x5000 + i, std::uint8_t(0x71 + i));
    cpu.write32(kLapic + 0x310, 1U << 24);
    cpu.write32(kLapic + 0x300, 0x609);
    for (unsigned i = 0; !armed && i < 512; ++i) board.run(1);
    require(armed, "AP did not arm the directed-IRQ fixture");
    board.run(64);
    require(!board.faulted_cpu() && board.interrupt_state().pending == 0x51,
            "BSP IRQ must be pending throughout the AP's grant");
    for (unsigned i = 0; i < 16; ++i)
        require(cpu.read8(0x5100 + i) == 0x71 + i, "AP copy while BSP IRQ pending");
#ifdef PRIME_R101_BASELINE
    const auto elements = 0;
#else
    const auto elements = board.secondary_rep_elements();
#endif
#if !defined(PRIME_R101_BASELINE) && !defined(PRIME_R102_BASELINE)
    // The first scalar iteration decodes REP. The remaining 15 are eligible.
    require(elements == 15, "cross-vCPU REP batched " + std::to_string(elements) + " of 15 eligible elements");
#endif
    board.run(64);
    require(board.evidence().apic_irqs == 1 && !board.interrupt_state().pending,
            "the directed BSP interrupt was lost");
    std::cout << "PRIME_BSP_IRQ_AP_REP_PASS bytes=16 batched=" << elements << " delivered=1\n";
}

// Fifteen application processors enter HLT with interrupts enabled. The BSP
// stays in a deterministic real-mode JMP loop with external interrupts masked.
void measure_sleeping_siblings(bool threaded) {
    PcMachine pc(4U << 20);
    pc.boot_demo();
    auto& cpu = pc.cpu;
    PcMotherboardC06 board(pc, nullptr, {}, 0, {}, nullptr, {8, 2});
    if (threaded) board.enable_threaded_smp(8);
    cpu.reset(0, 0x7200);
    cpu.a20_enabled = true;
    cpu.write16(0x7200, 0xfeeb);
    constexpr std::uint8_t ap_code[] = {0xfb, 0x90, 0xf4}; // STI; NOP; HLT.
    cpu.memory.write_block(kStartupVector << 12, ap_code, sizeof(ap_code));
    cpu.write32(kLapic + 0x300, 0x000c0600 | kStartupVector);
    board.run(8192);
    require(board.processors_started() == 16 && !board.faulted_cpu(), "15 APs reached their SIPI code");
    const auto before = board.processor_steps(0);
    const auto total = board.total_processor_steps();
    constexpr unsigned budget = 32768;
    const auto start = PcMachine::RunClock::now();
    board.run(budget);
    const auto retired = board.processor_steps(0) - before;
    require(retired && board.total_processor_steps() - total == retired, "a sleeping AP executed guest code");
#if !defined(PRIME_R101_BASELINE) && !defined(PRIME_R102_BASELINE)
    require(retired == budget, "sleeping processors consumed the BSP's instruction budget");
    for (unsigned id = 1; id < 16; ++id)
        require(std::string(board.processor_state(id)) == "halted", "sleeping AP telemetry");
#endif
    unsigned slices = 1;
    while (board.processor_steps(0) - before < budget && slices < 32) { board.run(budget); ++slices; }
    require(board.processor_steps(0) - before == budget, "equal-work BSP comparison");
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(PcMachine::RunClock::now() - start).count();
    std::cout << "PRIME_IDLE_APS_PASS sleeping=15 threaded=" << threaded << " budget=" << budget
              << " retired=" << retired << " slices=" << slices << " equal_work_ns=" << ns << '\n';
}

void measure_sleeping_bsp(bool threaded) {
    PcMachine pc(4U << 20);
    pc.boot_demo();
    auto& cpu = pc.cpu;
    PcMotherboardC06 board(pc, nullptr, {}, 0, {}, nullptr, {2, 1});
    if (threaded) board.enable_threaded_smp(2);
    board.enable_active_clock([] { return PcMachine::RunClock::time_point{}; });
    cpu.reset(0, 0x7200);
    cpu.a20_enabled = true;
    cpu.regs[Cpu::ESP] = 0x7000;
    constexpr std::uint8_t sleep[] = {0xfb,0x90,0xf4,0xeb,0xfe};
    cpu.memory.write_block(0x7200, sleep, sizeof(sleep));
    cpu.write32(0x51*4,0x7400);
    cpu.write8(0x7400,0xcf); // IRET
    cpu.out_hook(0x21,1,0xff); cpu.out_hook(0xa1,1,0xff);
    cpu.write32(kLapic+0xf0,0x1ff);
    cpu.write16(kStartupVector << 12,0xfeeb);
    cpu.write32(kLapic+0x310,1U << 24);
    cpu.write32(kLapic+0x300,0x600 | kStartupVector);
    board.run(4096);
    require(cpu.halted && board.processors_started()==2, "BSP did not sleep beside a running AP");
    const auto before = board.processor_steps(1);
    constexpr unsigned budget = 32768;
    board.run(budget);
    const auto retired = board.processor_steps(1) - before;
#if !defined(PRIME_R103_BASELINE) && !defined(PRIME_R102_BASELINE) && !defined(PRIME_R101_BASELINE)
    require(retired == budget, "a sleeping BSP consumed the active AP's grant");
#endif
    const auto bsp_before = cpu.instructions;
    cpu.write32(kLapic+0x300,0x40051); // Fixed IPI to self, pending while halted.
    board.run(256);
    require(!cpu.fault && !cpu.halted && cpu.instructions>bsp_before && board.evidence().irq_delivered == 1,
            "BSP did not wake on exactly one pending IPI");
    std::cout << "PRIME_IDLE_BSP_PASS threaded=" << threaded << " grant=" << budget
              << " retired=" << retired << " wake_irq=1\n";
}

#if PRIME_HAS_C06_READY_WAKE_TESTS
// A halted BSP must not retain a third of a budget shared by two running APs.
// Keep device time fixed so this checks allocation, not host timing or IRQs.
void test_ready_budget_with_parked_bsp(bool threaded, unsigned active_aps) {
    PcMachine pc(4U << 20);
    const std::string ram_backend = pc.cpu.memory.backend_name();
    std::cout << "C06_READY_WAKE_BACKEND " << ram_backend << '\n';
    require(ram_backend == "ether-state-ram",
            "r110 CPU/IRQ regressions must execute with the integrated state RAM");
    pc.boot_demo();
    PcMotherboardC06 board(pc, nullptr, {}, 0, {}, nullptr, {3, 1}, false, {},
                           PcMotherboardC06::CpuClock::Experimental4_5THz);
    if (threaded) board.enable_threaded_smp(3);
    board.enable_active_clock([] { return PcMachine::RunClock::time_point{}; });
    auto& cpu = pc.cpu;
    cpu.reset(0, 0x7200);
    cpu.a20_enabled = true;
    cpu.out_hook(0x21, 1, 0xff);
    cpu.out_hook(0xa1, 1, 0xff);
    constexpr std::uint8_t sleep[]{0xfb, 0x90, 0xf4, 0xeb, 0xfd};
    cpu.memory.write_block(0x7200, sleep, sizeof(sleep));
    cpu.write16(kStartupVector << 12, 0xfeeb);
    for (unsigned id = 1; id <= active_aps; ++id) {
        cpu.write32(kLapic + 0x310, id << 24);
        cpu.write32(kLapic + 0x300, 0x600 | kStartupVector);
    }
    board.run(4096);
    require(cpu.halted && board.processors_started() == active_aps + 1 && !board.faulted_cpu(),
            "ready-budget fixture did not park the BSP beside its running APs");
    std::array<std::uint64_t, 3> before{};
    for (unsigned id = 0; id <= active_aps; ++id) before[id] = board.processor_steps(id);
    const auto total_before = board.total_processor_steps();
    constexpr unsigned budget = 96;
    board.run(budget);
    const auto retired = board.total_processor_steps() - total_before;
    std::cout << "C06_READY_BUDGET_SAMPLE threaded=" << threaded << " active_aps=" << active_aps
              << " budget=" << budget << " retired=" << retired;
    for (unsigned id = 1; id <= active_aps; ++id)
        std::cout << " ap" << id << '=' << board.processor_steps(id) - before[id];
    std::cout << '\n';
    require(!board.faulted_cpu() && cpu.halted && board.processor_steps(0) == before[0],
            "a parked BSP retired instructions without a wake event");
    require(retired <= budget, "ready processors exceeded the VM instruction budget");
    require(retired == budget, "a parked BSP left part of the ready processors' budget unused");
    for (unsigned id = 1; id <= active_aps; ++id)
        require(board.processor_steps(id) - before[id] == budget / active_aps,
                "ready APs did not receive equal shares of the complete 96-step budget");
}

void test_serial_deadline_rotates_ready_cpus() {
    using Clock = PcMachine::RunClock;
    PcMachine pc(4U << 20);
    pc.boot_demo();
    PcMotherboardC06 board(pc, nullptr, {}, 0, {}, nullptr, {2, 1});
    board.enable_active_clock([] { return Clock::time_point{}; });
    auto& cpu = pc.cpu;
    cpu.reset(0, 0x7200);
    cpu.write16(0x7200, 0xfeeb);
    cpu.write16(kStartupVector << 12, 0xfeeb);
    cpu.write32(kLapic + 0x310, 1U << 24);
    cpu.write32(kLapic + 0x300, 0x600 | kStartupVector);
    constexpr unsigned budget = 64;
    board.run(budget);
    require(board.processors_started() == 2, "deadline fixture did not start both CPUs");

    auto deadline = Clock::time_point::max();
    bool stall_bsp = false;
    cpu.step_trace_hook = [&](const auto&) {
        if (stall_bsp) {
            stall_bsp = false;
            std::this_thread::sleep_until(deadline);
        }
    };
    const auto run_with_stall = [&] {
        stall_bsp = true;
        deadline = Clock::now() + std::chrono::milliseconds(25);
        board.run(budget, deadline);
    };
    const auto ap_before = board.processor_steps(1);
    run_with_stall();
    require(!stall_bsp && board.processor_steps(1) == ap_before,
            "first deadline must interrupt the round before the AP receives its share");
    run_with_stall();
    const auto ap_retired = board.processor_steps(1) - ap_before;
    require(ap_retired == budget / 2 && !board.faulted_cpu(),
            "the next deadline must give the previously skipped AP its share");
    std::cout << "C06_SERIAL_DEADLINE_PASS ap_steps=" << ap_retired << '\n';
}

void test_sleeping_ap_irq_dispatches() {
    std::array<std::uint64_t, 2> dispatches{};
    for (const bool interrupts : {false, true}) {
        PcMachine pc(4U << 20);
        pc.boot_demo();
        PcMotherboardC06 board(pc, nullptr, {}, 0, {}, nullptr, {3, 1}, false, {},
                               PcMotherboardC06::CpuClock::Experimental4_5THz);
        board.enable_threaded_smp(2);
        board.enable_active_clock([] { return PcMachine::RunClock::time_point{}; });
        auto& cpu = pc.cpu;
        cpu.reset(0, 0x7200);
        cpu.a20_enabled = true;
        cpu.out_hook(0x21, 1, 0xff);
        cpu.out_hook(0xa1, 1, 0xff);
        constexpr std::uint8_t spin[]{0xfb, 0x90, 0xeb, 0xfe}; // Running peers keep IF set in both cases.
        const std::uint8_t sleep[]{std::uint8_t(interrupts ? 0xfb : 0xfa), 0x90, 0xf4};
        cpu.memory.write_block(0x7200, spin, sizeof(spin));
        cpu.memory.write_block(0x8000, spin, sizeof(spin));
        cpu.memory.write_block(0x9000, sleep, sizeof(sleep));
        cpu.write32(kLapic + 0x310, 1U << 24);
        cpu.write32(kLapic + 0x300, 0x608);
        cpu.write32(kLapic + 0x310, 2U << 24);
        cpu.write32(kLapic + 0x300, 0x609);
        board.run(1024);
        require(board.processors_started() == 3 && !board.faulted_cpu() &&
                std::string(board.processor_state(2)) == "halted", "idle-AP dispatch fixture");
        const auto total_before = board.total_processor_steps();
        const auto sleeping_before = board.processor_steps(2);
        const auto before = board.threaded_smp_stats().dispatches;
        constexpr unsigned work = 32768;
        board.run(work);
        dispatches[interrupts] = board.threaded_smp_stats().dispatches - before;
        const auto retired = board.total_processor_steps() - total_before;
        std::cout << "C06_IDLE_IRQ_DISPATCH_SAMPLE if=" << interrupts << " work=" << retired
                  << " dispatches=" << dispatches[interrupts] << " hz=" << board.guest_tsc_hz() << '\n';
        require(!board.faulted_cpu() && retired == work && board.processor_steps(2) == sleeping_before &&
                board.evidence().irq_delivered == 0 && board.active_clock_elapsed_ns() == 0,
                "idle-AP comparison must perform identical work with no elapsed time or IRQ");
    }
    require(dispatches[0] == 4, "the fixed-clock masked-IRQ reference must use four dispatches");
    require(dispatches[1] == dispatches[0],
            "enabling IRQs without an IRQ inflated dispatches from " + std::to_string(dispatches[0]) +
            " to " + std::to_string(dispatches[1]));
}

// The clock advances only after real guest RAM increments inside one run().
// A guest IRQ handler records how much peer work occurred before it entered,
// then issues EOI. This exposes wake latency instead of merely testing IRR.
void test_parked_timer_wake(bool threaded, unsigned parked_id, bool at_budget_end = false,
                           bool park_during_run = false) {
    PcMachine pc(4U << 20);
    pc.boot_demo();
    PcMotherboardC06 board(pc, nullptr, {}, 0, {}, nullptr, {3, 1}, false, {},
                           PcMotherboardC06::CpuClock::Experimental4_5THz);
    if (threaded) board.enable_threaded_smp(2);
    auto& cpu = pc.cpu;
    constexpr unsigned counters = 0x3400, observations = 0x3500, handler = 0x9400;
    constexpr std::uint8_t vector = 0x51;
    bool measuring = false, expired = false;
    std::uint32_t work_before = 0, work_at_expiry = 0;
    const auto work_done = [&] {
        return cpu.read32(counters) + cpu.read32(counters + 4) + cpu.read32(counters + 8);
    };
    board.enable_active_clock([&] {
        const auto work = work_done();
        const bool parked = std::string(board.processor_state(parked_id)) == "halted";
        if (measuring && !expired && work - work_before >= 64 && (!park_during_run || parked)) {
            expired = true;
            work_at_expiry = work;
        }
        return PcMachine::RunClock::time_point{} + std::chrono::milliseconds(expired ? 1 : 0);
    });
    cpu.reset(0, 0x9000);
    cpu.a20_enabled = true;
    cpu.out_hook(0x21, 1, 0xff);
    cpu.out_hook(0xa1, 1, 0xff);
    install_protected32_entry(cpu, 0x9000);
    cpu.write16(0x2806, 0x07ff);
    cpu.write32(0x2808, 0x1000);
    cpu.write64(0x1000 + vector * 8,
                (handler & 0xffffU) | (0x08ULL << 16) | (0x8eULL << 40));
    std::vector<std::uint8_t> program{
        0x66,0xb8,0x10,0,0x8e,0xd8,0x8e,0xc0,0x8e,0xd0, // Flat data segments.
        0xb8,0x0b,0,0,0,0x31,0xc9,0x0f,0xa2,             // EDX = APIC ID.
        0x89,0xd7,0xc1,0xe7,2,                            // EDI indexes one counter per CPU.
        0x89,0xd0,0xc1,0xe0,12,0xbc,0,0x60,0,0,0x01,0xc4, // Private stacks.
        0x0f,0x01,0x1d,0x06,0x28,0,0,                    // LIDT.
        0xc7,0x05,0xf0,0,0xe0,0xfe,0xff,1,0,0,           // Enable local APIC.
        0x83,0xfa,std::uint8_t(parked_id),0x75,0};
    const auto branch = program.size() - 1;
    const auto emit = [&](std::initializer_list<std::uint8_t> bytes) { program.insert(program.end(), bytes); };
    if (park_during_run) {
        // Remain runnable during setup. Opening the host-controlled gate
        // makes this CPU arm its timer and execute HLT inside the next grant.
        emit({0x80,0x3d,8,0x35,0,0,0,0x74,0xf7}); // CMP byte [3508h],0; JE back.
    }
    emit({0xc7,0x05,0x20,3,0xe0,0xfe,vector,0,0,0,          // One-shot timer.
          0xc7,0x05,0xe0,3,0xe0,0xfe,0x0b,0,0,0,          // Divide by one.
          0xc7,0x05,0x80,3,0xe0,0xfe,0xe8,3,0,0,          // 1000 peripheral ticks.
          0xfb,0x90,0xf4,0xeb,0xfd});                     // STI; NOP; HLT; repeat HLT.
    program[branch] = std::uint8_t(program.size() - branch - 1);
    emit({0xfb,0x90,0xff,0x87,0,0x34,0,0,0xeb,0xf8});     // INC [3400h+EDI]; JMP.
    cpu.memory.write_block(0x9020, program.data(), program.size());
    const std::uint8_t irq[]{
        0x50,0xa1,0,0x34,0,0,0x03,0x05,4,0x34,0,0,0x03,0x05,8,0x34,0,0,
        0xa3,4,0x35,0,0,                                  // Sample all active counters.
        0xff,0x05,0,0x35,0,0,                              // Count entries.
        0xc7,0x05,0xb0,0,0xe0,0xfe,0,0,0,0,0x58,0xcf};    // EOI; restore; IRET.
    cpu.memory.write_block(handler, irq, sizeof(irq));
    for (unsigned id = 1; id < 3; ++id) {
        cpu.write32(kLapic + 0x310, id << 24);
        cpu.write32(kLapic + 0x300, 0x609);
    }
    board.run(4096);
    if (const auto* fault = board.faulted_cpu()) throw std::runtime_error(fault->fault->describe());
    require(board.processors_started() == 3 &&
            std::string(board.processor_state(parked_id)) == (park_during_run ? "running" : "halted") &&
            cpu.read32(observations) == 0, "timer victim must reach the requested pre-measurement state");
    work_before = work_done();
    const auto total_before = board.total_processor_steps();
    if (park_during_run) cpu.write8(observations + 8, 1);
    measuring = true;
    constexpr unsigned budget = 32768;
    if (at_budget_end) {
        // The clock edge is discovered as the last active guest instruction
        // exhausts run(1). Its wake request must survive into the next call.
        for (unsigned calls = 0; !expired && calls < 512; ++calls) {
            const auto before = board.total_processor_steps();
            board.run(1);
            require(board.total_processor_steps() - before <= 1, "one-step run exceeded its global budget");
        }
        require(expired && std::string(board.processor_state(parked_id)) == "halted",
                "the boundary event must become pending before its parked CPU runs");
        const auto before = board.total_processor_steps();
        const auto victim_before = board.processor_steps(parked_id);
        board.run(1);
        const auto victim_work = board.processor_steps(parked_id) - victim_before;
        const auto total_work = board.total_processor_steps() - before;
        std::cout << "C06_PARKED_TIMER_BOUNDARY_SAMPLE threaded=" << threaded << " victim=" << parked_id
                  << " budget=1 retired=" << total_work << " victim_retired=" << victim_work << '\n';
        require(total_work == 1 && victim_work == 1,
                "the next one-step budget did not prioritize the pending parked-CPU wake");
        board.run(512);
    } else {
        board.run(budget);
    }
    if (const auto* fault = board.faulted_cpu()) throw std::runtime_error(fault->fault->describe());
    const auto observed = cpu.read32(observations + 4);
    const auto irq_stats = board.lapic_vector_stats()[vector];
    std::cout << "C06_PARKED_TIMER_SAMPLE threaded=" << threaded << " victim=" << parked_id
              << " boundary=" << at_budget_end << " park_during_run=" << park_during_run
              << " expiry_work=" << work_at_expiry << " observed_work=" << observed
              << " irq=" << irq_stats.deliveries << " eoi=" << irq_stats.eois << '\n';
    require(expired && board.active_clock_elapsed_ns() == 1'000'000 &&
            board.total_processor_steps() - total_before <= budget, "controlled timer and global instruction budget");
    require(cpu.read32(observations) == 1 && irq_stats.deliveries == 1 && irq_stats.eois == 1 &&
            std::string(board.processor_state(parked_id)) == "halted",
            "parked timer IRQ must enter its guest handler, EOI once, and return to HLT");
    require(observed >= work_at_expiry && observed - work_at_expiry <= 128,
            "parked timer handler observed " + std::to_string(observed - work_at_expiry) +
            " peer increments after expiry; bound is 128 two-instruction loop iterations");
    board.run(2048);
    require(cpu.read32(observations) == 1 && board.lapic_vector_stats()[vector].deliveries == 1 &&
            board.lapic_vector_stats()[vector].eois == 1, "a one-shot timer was delivered twice after EOI");
}

void test_tsc_deadline_on_parked_cpus(bool threaded) {
    using namespace std::chrono_literals;
    constexpr auto vector = 0x51U;
    constexpr auto handler = 0x9400U;
    constexpr auto records = 0x3500U;
    constexpr auto record_size = 16U;
    constexpr auto deadline_tsc = 26'000'000U;
    using Clock = PcMachine::RunClock;
    PcMachine pc(4U << 20);
    pc.boot_demo();
    auto& cpu = pc.cpu;
    cpu.use_windows_x64_profile();
    PcMotherboardC06 board(pc, nullptr, {}, 0, {}, nullptr, {2, 1}, false, {},
                           PcMotherboardC06::CpuClock::Prime6_5GHz);
    board.enable_tsc_deadline();
    if (threaded) board.enable_threaded_smp(2);
    auto now = Clock::time_point{};
    Clock::duration advance{};
    board.enable_active_clock([&] {
        const auto sample = now;
        now += std::exchange(advance, {});
        return sample;
    });

    cpu.reset(0, 0x9000);
    cpu.a20_enabled = true;
    cpu.out_hook(0x21, 1, 0xff);
    cpu.out_hook(0xa1, 1, 0xff);
    install_protected32_entry(cpu, 0x9000);
    cpu.write16(0x2806, 0x07ff);
    cpu.write32(0x2808, 0x1000);
    cpu.write64(0x1000 + vector * 8, handler | (0x08ULL << 16) | (0x8eULL << 40));

    constexpr std::uint8_t guest[]{
        0x66,0xb8,0x10,0,0x8e,0xd8,0x8e,0xc0,0x8e,0xd0, // Flat data segments.
        0x8b,0x3d,0x20,0,0xe0,0xfe,0xc1,0xef,0x18,      // EDI = local APIC ID.
        0x89,0xf8,0xc1,0xe0,12,0xbc,0,0x60,0,0,0x01,0xc4, // Private stacks.
        0x0f,0x01,0x1d,6,0x28,0,0,                     // LIDT.
        0xc7,0x05,0xf0,0,0xe0,0xfe,0xff,1,0,0,         // Enable local APIC.
        0x69,0xc7,0x40,0x5d,0xc6,0,                   // EAX = APIC ID * 13 000 000.
        0x31,0xd2,0xb9,0x10,0,0,0,0x0f,0x30,          // WRMSR IA32_TSC.
        0xc1,0xe7,4,                                   // EDI = APIC ID * 16.
        0xc7,0x05,0x20,3,0xe0,0xfe,vector,0,4,0,       // LVT timer in TSC Deadline mode.
        0xb8,0x80,0xba,0x8c,1,0xb9,0xe0,6,0,0,0x0f,0x30, // Deadline = 26 000 000 on both CPUs.
        0xfb,0x90,0xf4,0xeb,0xfd};                      // STI; NOP; HLT; repeat HLT.
    cpu.memory.write_block(0x9020, guest, sizeof(guest));
    constexpr std::uint8_t irq[]{
        0x50,0x52,0x51,                                // Save EAX, EDX and ECX.
        0x0f,0x31,0x89,0x87,4,0x35,0,0,               // Record TSC at the interrupt.
        0xb9,0xe0,6,0,0,0x0f,0x32,0x89,0x87,8,0x35,0,0, // Record reset deadline MSR.
        0xff,0x87,0,0x35,0,0,                         // Count handler entries.
        0xc7,0x05,0xb0,0,0xe0,0xfe,0,0,0,0,           // LAPIC EOI.
        0x59,0x5a,0x58,0xcf};
    cpu.memory.write_block(handler, irq, sizeof(irq));
    cpu.write32(records + 8, 1);
    cpu.write32(records + record_size + 8, 1);
    cpu.write32(kLapic + 0x310, 1U << 24);
    cpu.write32(kLapic + 0x300, 0x609);                  // Start AP1 at the shared trampoline.
    board.run(4096);
    if (const auto* fault = board.faulted_cpu()) throw std::runtime_error(fault->fault->describe());
    require(!cpu.fault && board.processors_started() == 2 && cpu.halted &&
            std::string(board.processor_state(1)) == "halted",
            "both CPUs must reach HLT with their own programmed deadline");
    const auto entries = [&](unsigned id) { return cpu.read32(records + id * record_size); };
    const auto completed = [&](unsigned id) {
        const auto record = records + id * record_size;
        return entries(id) == 1 && cpu.read32(record + 4) == deadline_tsc &&
               cpu.read32(record + 8) == 0 && std::string(board.processor_state(id)) == "halted";
    };

    advance = 1999us;
    board.run(1024);
    require(entries(0) == 0 && entries(1) == 0, "deadline interrupt fired early");
    advance = 1us;
    board.run(1024);
    require(entries(0) == 0 && completed(1),
            "only the AP with the advanced TSC must wake at the first deadline");
    advance = 2ms;
    board.run(1024);
    require(completed(0) && completed(1), "both local deadlines must expire on their own TSC");
    advance = 1ms;
    board.run(1024);
    const auto stats = board.lapic_vector_stats()[vector];
    require(completed(0) && completed(1) && stats.deliveries == 2 && stats.eois == 2,
            "deadline must disarm after one interrupt on each CPU");
    std::cout << "PRIME_SMP_TSC_DEADLINE_PASS threaded=" << threaded
              << " ap_wake_us=2000 bsp_wake_us=4000 vector=0x51 deliveries=2 eoi=2\n";
}

#endif

void test_ether_worker_block() {
    if (!Cpu::ether_arm64_host()) return;
    PcMachine pc(4U << 20);
    pc.boot_long_mode_demo();
    pc.run(4000);
    auto& cpu = pc.cpu;
    require(cpu.is_long_mode() && cpu.halted && !cpu.fault, "long-mode worker fixture");
    cpu.halted = false;
    cpu.enable_page_translation_cache();
    cpu.enable_ether_arm64_blocks();
    constexpr unsigned address = 0x7000;
    constexpr std::uint8_t block[] = {0x48,0x89,0xd8,0x48,0xff,0xc0,0xeb,0x00};
    cpu.memory.write_block(address,block,sizeof(block)); // MOV RAX,RBX; INC RAX; JMP.
    cpu.regs[Cpu::EBX] = 41;
    cosmic_pc::BusMutex bus;
    std::unique_lock<cosmic_pc::BusMutex> lock(bus);
    unsigned steps = 0;
    for (unsigned attempt = 0; attempt < 4 && !steps; ++attempt) {
        cpu.eip = address;
        steps = cpu.try_ether_arm64_block(3,&lock);
    }
    require(steps == 3 && cpu.regs[Cpu::EAX] == 42 && lock.owns_lock(),
            "the private ARM64 block retires and returns with the bus lock held");
    require(cpu.ether_arm64_stats().off_bus_register_steps == steps,
            "the retired register work must have run outside the bus lock");

    constexpr unsigned loop = address + 32;
    constexpr std::uint8_t loop_code[] = {
        0x48,0x83,0xc0,7, 0x48,0xff,0xc6, // ADD RAX,7; INC RSI.
        0x48,0xff,0xc2, 0x48,0xff,0xc2, 0x48,0xff,0xc2,
        0x48,0xff,0xc2, 0x48,0xff,0xc2, 0x48,0xff,0xc2,
        0x48,0xff,0xc2, 0x48,0xff,0xc2, 0x48,0xff,0xc2,
        0x48,0xff,0xc2, 0x48,0xff,0xc2, 0x48,0xff,0xc2, // 12 INC RDX.
        0x83,0xe9,1, 0x75,0xd0 // SUB ECX,1; JNZ.
    };
    constexpr unsigned rounds = 256, loop_steps = rounds * 16;
    cpu.memory.write_block(loop, loop_code, sizeof(loop_code));
    const auto prepare = [&](bool irq_enabled) {
        cpu.eip = loop;
        cpu.eflags = 2 | (irq_enabled ? Cpu::IF : 0);
        cpu.regs[Cpu::EAX] = 0;
        cpu.regs[Cpu::ECX] = rounds;
        cpu.regs[Cpu::EDX] = 0;
        cpu.regs[Cpu::ESI] = 0;
    };
    const auto before = cpu.ether_arm64_stats().private_loop_steps;
    steps = 0;
    for (unsigned attempt = 0; attempt < 4 && !steps; ++attempt) {
        prepare(false);
        steps = cpu.try_ether_arm64_block(loop_steps, &lock);
    }
    require(steps == loop_steps && cpu.regs[Cpu::EAX] == rounds * 7 && cpu.regs[Cpu::ECX] == 0 &&
            cpu.regs[Cpu::EDX] == rounds * 12 && cpu.regs[Cpu::ESI] == rounds &&
            cpu.eip == loop + sizeof(loop_code) && lock.owns_lock() &&
            cpu.ether_arm64_stats().private_loop_steps == before + steps,
            "the worker must retire 4096 private steps within one grant");

    const auto native_regs = cpu.regs;
    const auto native_flags = cpu.eflags;
    prepare(false);
    for (unsigned i = 0; i < steps; ++i)
        require(cpu.step() == cosmic_pc::StepResult::Executed, "scalar loop failed");
    require(cpu.regs == native_regs && cpu.eflags == native_flags && cpu.eip == loop + sizeof(loop_code),
            "the private rounds changed the scalar result");

    prepare(true);
    require(cpu.try_ether_arm64_block(loop_steps, &lock) == 16 && cpu.regs[Cpu::ECX] == rounds - 1 &&
            cpu.eip == loop && lock.owns_lock(), "the worker must return for IRQ polling with IF set");

    prepare(true);
    require(cpu.ether_arm64_register_loop_length() == 16 &&
            cpu.try_ether_arm64_register_loop(loop_steps, lock) == loop_steps && lock.owns_lock() &&
            cpu.regs == native_regs && cpu.eflags == (native_flags | Cpu::IF) &&
            cpu.eip == loop + sizeof(loop_code), "a motherboard-bounded register dispatch retires the whole budget");

    constexpr unsigned long_rounds = 8193, long_steps = long_rounds * 16;
    Cpu::EtherRegisterWork work;
    prepare(false);
    cpu.regs[Cpu::ECX] = long_rounds;
    require(cpu.prepare_ether_arm64_register_loop(long_steps, work), "prepare a continuous register loop");
    work.run(Cpu::EtherRegisterWork::Clock::now());
    require(cpu.retire_ether_arm64_register_loop(work) == 0 && cpu.regs[Cpu::ECX] == long_rounds,
            "an expired deadline retires nothing");
    require(cpu.prepare_ether_arm64_register_loop(long_steps, work), "prepare again after a deadline");
    work.run(Cpu::EtherRegisterWork::Clock::now() + std::chrono::seconds(5));
    require(cpu.retire_ether_arm64_register_loop(work) == long_steps && cpu.regs[Cpu::ECX] == 0 &&
            cpu.regs[Cpu::EAX] == long_rounds * 7 && cpu.regs[Cpu::EDX] == long_rounds * 12 &&
            cpu.regs[Cpu::ESI] == long_rounds && cpu.eip == loop + sizeof(loop_code) &&
            cpu.eflags == native_flags, "the worker finishes a long private loop with exact x86 state");
    require(work.instruction_at(16).ip == loop && work.instruction_at(16).bytes[0] == 0x48,
            "the compiled loop supplies exact hotspot sample addresses");

    prepare(false);
    constexpr unsigned shared_data = 0x9400;
    cpu.regs[Cpu::EAX] = shared_data;
    cpu.write64(shared_data, 42);
    require(cpu.prepare_ether_arm64_register_loop(32, work), "capture the guarded loop before a write");
    cpu.write8(loop + 2, 0x00); // Change the ADD destination from RAX to shared RAM at [RAX].
    const auto retired_before_edit = cpu.instructions;
    work.run();
    require(cpu.retire_ether_arm64_register_loop(work) == 0 &&
            !cpu.prepare_ether_arm64_register_loop(32, work) && lock.owns_lock() &&
            cpu.instructions == retired_before_edit && cpu.read64(shared_data) == 42,
            "a rewritten private loop cannot enter the parallel path");
    require(cpu.step() == cosmic_pc::StepResult::Executed && cpu.read64(shared_data) == 49,
            "the rewritten shared instruction remains executable on the scalar path");
    std::cout << "SMP_ETHER_PRIVATE_LOOP_PASS rounds=256 steps=4096 irq_enabled_steps=16\n";
}

void install_long_mode_smp_guest(Cpu& cpu, const std::uint8_t* guest, std::size_t bytes) {
    // APs enter long mode through the guest GDT and the BSP's page tables.
    constexpr std::uint8_t trampoline[] = {
        0xfa,0x31,0xc0,0x8e,0xd8,0x66,0x0f,0x01,0x16,0x00,0x51, // CLI; DS=0; LGDT [5100h].
        0x0f,0x20,0xc0,0x0c,0x01,0x0f,0x22,0xc0,0x66,0xea,0x1b,0x80,0,0,8,0,
        0x66,0xb8,0x10,0,0x8e,0xd8,0x8e,0xd0,                    // Load DS and SS.
        0xb8,0x20,0,0,0,0x0f,0x22,0xe0,0xb8,0,0x10,0,0,0x0f,0x22,0xd8, // CR4.PAE; CR3=1000h.
        0xb9,0x80,0,0,0xc0,0x0f,0x32,0x0d,0,1,0,0,0x0f,0x30,     // EFER.LME.
        0x0f,0x20,0xc0,0x0d,0,0,1,0x80,0x0f,0x22,0xc0,0xea,0,0x81,0,0,0x18,0,
    };
    cpu.write64(0x5008, 0x00cf9a000000ffffULL);
    cpu.write64(0x5010, 0x00cf92000000ffffULL);
    cpu.write64(0x5018, 0x00af9a000000ffffULL);
    cpu.write16(0x5100, 31);
    cpu.write32(0x5102, 0x5000);
    cpu.memory.write_block(kStartupVector << 12, trampoline, sizeof(trampoline));
    cpu.memory.write_block(kSmpEntry, guest, bytes);
    cpu.write32(kStartFlag, 0);
}

void start_long_mode_smp_guest(Cpu& cpu) {
    cpu.eip = kSmpEntry;
    cpu.eflags = 2;
    cpu.halted = false;
    cpu.write32(kLapic + 0x300, 0x000cc500);
    cpu.write32(kLapic + 0x300, 0x000c8500);
    cpu.write32(kLapic + 0x300, 0x000c0600 | kStartupVector);
}

#if PRIME_HAS_R107_GRANTS
enum class RamWork { Independent, Readers, Counter };

void measure_ram_views(RamWork work) {
    constexpr unsigned workers = 7, rounds = 12288, data = 0x30000;
    constexpr unsigned vector = 0xd1, handler = 0x18000;
    PcMachine pc(4U << 20);
    pc.boot_long_mode_demo();
    pc.run(4000);
    auto& cpu = pc.cpu;
    require(cpu.is_long_mode() && cpu.halted && !cpu.fault, "RAM view guest entry");
    PcMotherboardC06 board(pc, nullptr, {}, 0, {}, nullptr, {8,2}, true, {},
                           PcMotherboardC06::CpuClock::Experimental4_5THz);
    pc.enable_boot_acceleration();
    cpu.enable_page_translation_cache();
    cpu.enable_ether_arm64_blocks();
    board.enable_threaded_smp(workers);
    board.enable_active_clock();
    board.enable_execution_target();
    std::vector<std::uint8_t> guest{
        0xb8,1,0,0,0, 0x0f,0xa2, 0xc1,0xeb,0x18,                       // EBX = vCPU ID.
        0x89,0xdf, 0xc1,0xe7,3, 0x81,0xc7,0,0,3,0,                    // EDI = data + 8 * id.
        0xb9,0,0x30,0,0, 0x31,0xc0, 0x85,0xdb, 0x75,2, 0xfb,0x90      // 12288 rounds, BSP enables IRQs.
    };
    if (work == RamWork::Counter) {
        // LOCK, as on a real PC: x86 does not make a plain SUB [mem] atomic
        // between processors, and with RAM lanes two vCPUs run at once.
        guest.insert(guest.end(), {0xbf,0,0,3,0, 0xba,1,0,0,0,              // Same physical counter.
            0xf0,0x48,0x29,0x17, 0x83,0xe9,1, 0x75,0xf7});              // LOCK SUB [RDI],RDX; SUB ECX,1; JNZ.
    } else {
        if (work == RamWork::Readers) guest.insert(guest.end(), {0xbe,0,0,3,0});   // Shared source.
        else guest.insert(guest.end(), {0x89,0xfe});                              // Independent source.
        guest.insert(guest.end(), {0x03,0x06, 0x89,0x47,4, 0xff,0xc9, 0x75,0xf7}); // ADD, store, DEC, JNZ.
    }
    guest.insert(guest.end(), {0xfa,0xf4});
    install_long_mode_smp_guest(cpu, guest.data(), guest.size());
    cpu.write64(0x2000 + 3 * 8, 0x6003);
    cpu.write64(0x6000 + ((kLapic >> 21) & 511) * 8, kLapic | 0x83);
    cpu.idtr = {0x0fff, 0x15000};
    cpu.write64(cpu.idtr.base + vector * 16, (handler & 0xffffU) | (0x18ULL << 16) |
                                              (0x8eULL << 40) | (std::uint64_t(handler >> 16) << 48));
    cpu.write64(cpu.idtr.base + vector * 16 + 8, 0);
    cpu.regs[Cpu::ESP] = 0x1f0000;
    constexpr std::uint8_t isr[]{0x50,0xff,4,0x25,0x80,0,3,0, 0xb8,0xb0,0,0xe0,0xfe,
                                  0xc7,0,0,0,0,0, 0x58,0x48,0xcf}; // Count, EOI, IRETQ.
    cpu.memory.write_block(handler, isr, sizeof(isr));
    for (unsigned id = 0; id < workers; ++id) cpu.write32(data + 8 * id, id + 1);
    constexpr std::uint64_t initial = 1000000;
    if (work == RamWork::Counter) cpu.write64(data, initial);
    cpu.write32(kLapic + 0xf0, 0x1ff);
    cpu.eip = kSmpEntry;
    cpu.eflags = 2;
    cpu.halted = false;
    for (unsigned id = 1; id < workers; ++id) {
        cpu.write32(kLapic + 0x310, id << 24);
        cpu.write32(kLapic + 0x300, 0xc500);
        cpu.write32(kLapic + 0x300, 0x8500);
        cpu.write32(kLapic + 0x300, 0x0600 | kStartupVector);
    }
    using Clock = PcMachine::RunClock;
    const auto before = board.total_processor_steps();
    const auto start = Clock::now();
    bool sent = false;
    while (!cpu.fault && !board.faulted_cpu() && (!cpu.halted || board.secondary_can_run())) {
        const auto now = Clock::now();
        require(now - start < std::chrono::seconds(10), "RAM view guest timed out");
        board.run(sent ? UINT32_MAX : 2048U, now + std::chrono::milliseconds(8));
        if (!sent && (work == RamWork::Counter ? cpu.read64(data) < initial : cpu.read32(data + 4) > 0)) {
            require(!cpu.halted, "BSP must still be running when the test raises D1");
            cpu.write32(kLapic + 0x300, 0x40000 | vector);
            sent = true;
        }
    }
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
    require(!cpu.fault && !board.faulted_cpu() && board.processors_started() == workers, "RAM view CPU state");
    if (work == RamWork::Counter) {
        require(cpu.read64(data) == initial - workers * rounds, "shared counter lost a read-modify-write");
    } else {
        for (unsigned id = 0; id < workers; ++id)
            require(cpu.read32(data + 8 * id + 4) == (work == RamWork::Readers ? 1 : id + 1) * rounds,
                    "wrong accumulator on a shared page");
    }
    const auto& irq = board.lapic_vector_stats()[vector];
    require(sent && irq.deliveries == 1 && irq.eois == 1 && cpu.read32(data + 0x80) == 1, "D1 delivery and EOI");
    std::uint64_t off_bus = 0, conflicts = 0;
    unsigned participating = 0;
#if !defined(PRIME_R107_BASELINE)
    for (unsigned id = 0; id < workers; ++id) {
        const auto view = board.processor_ram_views(id);
        off_bus += view.steps;
        conflicts += view.conflicts;
        participating += view.steps != 0;
    }
    require(board.cpu_execution_totals().bus_samples > 0, "missing bus samples");
    // A LOCK'd counter takes the bus on every update: only plain RAM work
    // runs on private views.
    if (Cpu::ether_arm64_host() && work != RamWork::Counter)
        require(participating >= 2, "two vCPUs must execute private RAM views");
#endif
    std::cout << "RAM_VIEW_SAMPLE " << (work == RamWork::Counter ? "counter" :
                 work == RamWork::Readers ? "readers" : "independent") << " ns=" << ns
              << " steps=" << board.total_processor_steps() - before << " irq=1 eoi=1 vcpus=" << participating
              << " off_bus=" << off_bus << " conflicts=" << conflicts << '\n';
}
#endif

enum class SecondaryWork { Registers, Copy, Scan };

// A fixed IPI gives each version the same request, independent of host speed.
void measure_secondary_irq_work(SecondaryWork work, bool pending, unsigned grant = 8192, bool irq_during_scan = false) {
    const bool copy = work == SecondaryWork::Copy;
    const bool scan = work == SecondaryWork::Scan;
    constexpr unsigned vector = 0xd1, handler = 0x18000, idt = 0x15000;
    constexpr unsigned source = 0x100000, destination = 0x150000, bytes = 0x20000;
    constexpr unsigned scan_count = 0x10000 + 0x2ed8;
    constexpr unsigned iterations = 65536;
    PcMachine pc(4U << 20);
    pc.boot_long_mode_demo();
    pc.run(4000);
    auto& cpu = pc.cpu;
    require(cpu.is_long_mode() && cpu.halted && !cpu.fault, "long-mode SMP IRQ fixture");
    PcMotherboardC06 board(pc, nullptr, {}, 0, {}, nullptr, {2, 1}, true, {},
                           PcMotherboardC06::CpuClock::Experimental4_5THz);
    pc.enable_boot_acceleration();
    cpu.enable_page_translation_cache();
    cpu.enable_ether_arm64_blocks();
    board.enable_active_clock();
    board.enable_threaded_smp(2);
    board.enable_execution_target();
    cpu.write64(0x2000 + 3 * 8, 0x6003);
    cpu.write64(0x6000 + ((kLapic >> 21) & 511) * 8, kLapic | 0x83);
    cpu.write16(0x5180, 4095);
    cpu.write64(0x5182, idt);
    cpu.write64(idt + 16 * vector, (handler & 0xffffU) | (0x18ULL << 16) |
                                    (0x8eULL << 40) | (std::uint64_t(handler >> 16) << 48));
    cpu.write64(idt + 16 * vector + 8, 0);
    // The handler records the stage it interrupted, then issues EOI and IRETQ.
    constexpr std::uint8_t irq[] = {
        0x50, 0x8b,0x04,0x25,0,0x40,1,0, 0x89,0x04,0x25,4,0x40,1,0,
        0xc7,0x83,0xb0,0,0,0,0,0,0,0, 0x58,0x48,0xcf
    };
    if (irq_during_scan) {
        // Capture the AP's published scan count at interrupt entry and EOI.
        constexpr std::uint8_t observe[]{0x50,0x8b,0x04,0x25,0xd8,0x2e,1,0,
            0x89,0x04,0x25,0x1c,0x40,1,0,0xc7,0x83,0xb0,0,0,0,0,0,0,0,0x58,0x48,0xcf};
        cpu.memory.write_block(handler, observe, sizeof(observe));
    } else {
        cpu.memory.write_block(handler, irq, sizeof(irq));
    }
    std::vector<std::uint8_t> program{
        0xbc,0,0,0x1f,0,                         // MOV ESP,1F0000h.
        0x0f,0x01,0x1c,0x25,0x80,0x51,0,0,       // LIDT [5180h].
        0xbb,0,0,0xe0,0xfe,                      // EBX = LAPIC MMIO base.
        0xc7,0x83,0xf0,0,0,0,0xff,1,0,0,        // Enable the LAPIC.
        0xc7,0x83,0x80,0,0,0,std::uint8_t(irq_during_scan ? 0 : 0xf0),0,0,0  // AP interrupt priority.
    };
    const auto emit = [&](std::initializer_list<std::uint8_t> code) {
        program.insert(program.end(), code);
    };
    if (pending && !irq_during_scan) emit({0xc7,0x83,0,3,0,0,0xd1,0,4,0});  // Send D1h to self.
    emit({0xfb,0x90,0x31,0xd2});                           // STI; NOP; XOR EDX,EDX.
    std::uint32_t expected = 0;
    std::vector<std::uint8_t> pattern;
    if (copy) {
        emit({0xbe,0,0,0x10,0, 0xbf,0,0,0x15,0, 0xb9,0,0,2,0, 0xf3,0xa4});
        pattern.resize(bytes);
        for (unsigned i = 0; i < bytes; ++i) pattern[i] = std::uint8_t(i ^ (i >> 8));
        cpu.memory.write_block(source, pattern.data(), bytes);
        cpu.write8(destination - 1, 0xa6);
        cpu.write8(destination + bytes, 0x5b);
    } else if (scan) {
        emit({0xba,0xff,0xff,0x0f,0, 0x41,0xb9,0,0,1,0,    // RDX=source-1, R9=10000h.
              0x31,0xc0,0x31,0xc9,                          // Clear EAX and ECX.
              0x44,0x8d,0x40,1, 0x48,0xff,0xc2, 0x41,0x8b,0xc0,
              0x41,0x89,0x81,0xd8,0x2e,0,0, 0x80,0x3a,0xe8, 0x75,0xea,
              0x89,0x04,0x25,0x14,0x40,1,0,                 // Save EAX and R8D.
              0x44,0x89,0x04,0x25,0x18,0x40,1,0});
        expected = source + bytes - 1;
        cpu.memory.fill(source, 0x8c, bytes);
        cpu.write8(expected, 0xe8);
        cpu.write8(scan_count - 1, 0xa6);
        cpu.write8(scan_count + 4, 0x5b);
    } else {
        emit({0xb9,0,0,1,0,                               // ECX = 65536.
              0x01,0xca, 0x81,0xf2,0xdf,0x9b,0x57,0x13,  // ADD EDX,ECX; XOR EDX,13579BDFh.
              0xc1,0xc2,5, 0xff,0xc9, 0x75,0xf1});       // ROL EDX,5; DEC ECX; JNZ.
        for (unsigned n = iterations; n; --n) {
            expected = (expected + n) ^ 0x13579bdfU;
            expected = (expected << 5) | (expected >> 27);
        }
    }
    emit({0x9c,0x58, 0x89,0x04,0x25,8,0x40,1,0,       // Save flags, result and final ECX.
          0x89,0x14,0x25,12,0x40,1,0, 0x89,0x0c,0x25,16,0x40,1,0,
          0xc7,0x04,0x25,0,0x40,1,0,1,0,0,0,         // Stage = 1.
          0xc7,0x83,0x80,0,0,0,0,0,0,0,              // Unmask D1h.
          0xc7,0x04,0x25,0,0x40,1,0,2,0,0,0, 0xfa,0xf4}); // Stage = 2; CLI; HLT.
    install_long_mode_smp_guest(cpu, program.data(), program.size());
    start_long_mode_smp_guest(cpu);
    cpu.eip = 0x7000;
    if (irq_during_scan) {
        // Wait for at least 8192 bytes, then send a directed IPI from the BSP.
        constexpr std::uint8_t sender[]{
            0x81,0x3c,0x25,0xd8,0x2e,1,0,0,0x20,0,0,0x72,0xf3,0xbf,0,0,0xe0,0xfe,
            0xc7,0x87,0x10,3,0,0,0,0,0,1,0xc7,0x87,0,3,0,0,0xd1,0,0,0,0xf4};
        cpu.memory.write_block(0x7000, sender, sizeof(sender));
    } else if (scan) {
        // A fixed amount of register work keeps the BSP runnable alongside the AP.
        constexpr std::uint8_t bsp[]{0xb9,0,0,2,0, 0xff,0xc9,0x75,0xfc,0xf4};
        cpu.memory.write_block(0x7000, bsp, sizeof(bsp));
    } else {
        cpu.write8(0x7000, 0xf4);
    }
    const auto bsp_start = cpu.instructions;
    const auto begin = PcMachine::RunClock::now();
    const auto deadline = begin + std::chrono::seconds(15);
    unsigned calls = 0;
    while ((board.secondary_can_run() || (scan && !cpu.halted)) && PcMachine::RunClock::now() < deadline &&
           !board.faulted_cpu() && !cpu.fault) {
        ++calls;
        board.run(grant, std::min(deadline, PcMachine::RunClock::now() + std::chrono::milliseconds(8)));
    }
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
        PcMachine::RunClock::now() - begin).count();
    if (const auto* fault = board.faulted_cpu()) throw std::runtime_error(fault->fault->describe());
    const auto flags = cpu.read32(0x14008);
    bool dispatched = board.threaded_smp_stats().dispatches != 0;
#if PRIME_HAS_R107_GRANTS
    // A parked BSP has only its HLT to retire. The AP can run on the
    // calling lane after SIPI without waking a second physical worker.
    const bool single_active_ap = !scan && cpu.halted && !cpu.flag(Cpu::IF) &&
                                  cpu.instructions == bsp_start + 1 && board.startup_ipis().sipi_targets_applied == 1;
    dispatched = dispatched || (scan && board.paired_loop_blocks()) || single_active_ap;
#endif
    require(!cpu.fault && board.processors_started() == 2 && !board.secondary_can_run() &&
            dispatched && cpu.read32(0x14000) == 2 &&
            cpu.read32(0x14004) == unsigned(pending && !irq_during_scan) && board.evidence().apic_irqs == unsigned(pending) &&
            cpu.read32(0x1400c) == expected && cpu.read32(0x14010) == 0 &&
            (flags & (Cpu::IF | Cpu::ZF)) == (Cpu::IF | Cpu::ZF),
            "AP arithmetic, retirement boundary or deferred IPI changed");
    auto checksum = expected;
    if (copy) {
        std::vector<std::uint8_t> result(bytes);
        cpu.memory.read_block(destination, result.data(), bytes);
        require(result == pattern && cpu.read8(destination - 1) == 0xa6 &&
                cpu.read8(destination + bytes) == 0x5b, "REP changed guest bytes");
        checksum = 2166136261U;
        for (const auto byte : result) checksum = (checksum ^ byte) * 16777619U;
    }
    if (scan) {
        require(cpu.halted && (irq_during_scan || (cpu.regs[Cpu::ECX] == 0 && cpu.instructions - bsp_start == 2 * bytes + 2)) &&
                cpu.read32(scan_count) == bytes && cpu.read32(0x14014) == bytes &&
                cpu.read32(0x14018) == bytes && cpu.read8(scan_count - 1) == 0xa6 &&
                cpu.read8(scan_count + 4) == 0x5b, "secondary scan changed RAM or registers");
    }
    const auto native = board.processor_ether_arm64_steps(1);
    std::uint64_t rep = 0;
#ifndef PRIME_R101_BASELINE
    rep = board.secondary_rep_elements();
    require(board.lapic_vector_stats()[vector].eois == unsigned(pending) &&
            board.rtc_evidence().irq8_delivered == 0, "self IPI attribution");
    if (copy) require(rep > bytes / 2 && rep == board.secondary_rep_bytes(), "inactive AP REP route");
    if (work == SecondaryWork::Registers && Cpu::ether_arm64_host())
        require(native > iterations * 4, "inactive AP ARM64 route with IF set");
#endif
    if (irq_during_scan) {
        const auto sampled = cpu.read32(0x1401c);
        // The polling BSP gets its ordinary turn within the next 1024
        // scanned bytes, even when other pairs can use wider register grants.
        require(sampled >= 8192 && sampled <= 8192 + 1024, "IPI must observe the scan within its normal turn");
        std::cout << "SMP_SCAN_LIVE_IRQ_PASS bytes_at_entry=" << sampled << " total_bytes=" << bytes << " irq=1 eoi=1\n";
        return;
    }
    if (scan) {
        std::uint64_t grouped = 0;
#if !defined(PRIME_R105_BASELINE) && !defined(PRIME_R103_BASELINE) && !defined(PRIME_R102_BASELINE) && !defined(PRIME_R101_BASELINE)
        grouped = board.secondary_scan_steps();
        require(grouped > bytes * 3 && grouped <= bytes * 6, "secondary scan did not batch its guest work");
#endif
        std::uint64_t coop_blocks = 0, coop_steps = 0, block_ns = 0, block_steps = 0;
#if PRIME_HAS_R107_GRANTS
        coop_blocks = board.paired_loop_blocks();
        coop_steps = board.paired_loop_steps();
        block_ns = board.loop_timing().last_ns;
        block_steps = board.loop_timing().last_steps;
#endif
        std::cout << "AP_SCAN_SAMPLE pending=" << pending << " grouped=" << grouped
                  << " grant=" << grant << " calls=" << calls << " cooperative_blocks=" << coop_blocks
                  << " cooperative_steps=" << coop_steps << " worker_dispatches=" << board.threaded_smp_stats().dispatches
                  << " sampled_block_ns=" << block_ns << " sampled_block_steps=" << block_steps
                  << " bsp_steps=" << (cpu.instructions - bsp_start);
    } else {
        std::cout << "SMP_IRQ_SAMPLE work=" << (copy ? "rep" : "registers") << " pending=" << pending;
    }
    std::cout
              << " wall_ns=" << ns << " steps=" << board.processor_steps(1) << " native=" << native
              << " rep=" << rep << " checksum=" << checksum << " flags=" << flags
              << " deliveries=" << board.evidence().apic_irqs << '\n';
}

#if PRIME_HAS_R107_GRANTS
#if PRIME_HAS_C06_READY_WAKE_TESTS
void test_secondary_scan_short_grant() {
    using Clock = PcMachine::RunClock;
    constexpr unsigned source = 0x100000, count = 0x12ed8, loop = kSmpEntry + 13;
    constexpr std::uint8_t program[]{
        0xba,0xff,0xff,0x0f,0, 0x41,0xb9,0,0,1,0, 0x31,0xc0, // RDX = source - 1, R9 = 10000h, EAX = 0.
        0x44,0x8d,0x40,1, 0x48,0xff,0xc2, 0x41,0x8b,0xc0,
        0x41,0x89,0x81,0xd8,0x2e,0,0, 0x80,0x3a,0xe8, 0x75,0xea, 0xf4
    };
    PcMachine pc(4U << 20);
    pc.boot_long_mode_demo();
    pc.run(4000);
    auto& cpu = pc.cpu;
    PcMotherboardC06 board(pc, nullptr, {}, 0, {}, nullptr, {2, 1}, true);
    board.enable_active_clock([] { return Clock::time_point{}; });
    pc.enable_boot_acceleration();
    cpu.enable_page_translation_cache();
    cpu.memory.fill(source, 0x8c, 64);
    cpu.write8(source + 63, 0xe8);
    cpu.write32(count, 0);
    install_long_mode_smp_guest(cpu, program, sizeof(program));
    start_long_mode_smp_guest(cpu);
    cpu.write8(0x7000, 0xf4);
    cpu.eip = 0x7000;
    const auto deadline = Clock::now() + std::chrono::seconds(2);
    for (unsigned step = 0; step < 128 && board.processor_rip(1) != loop; ++step)
        board.run(1, deadline);
    require(!cpu.fault && !board.faulted_cpu() && cpu.halted && !cpu.flag(Cpu::IF) &&
                board.processor_rip(1) == loop && board.processor_steps(1) > 0,
            "short-grant fixture did not reach the scan entry with the BSP halted");

    constexpr unsigned opening = 6, grouped = 12, tail = 4;
    const auto total_before = board.total_processor_steps();
    const auto ap_before = board.processor_steps(1);
    const auto grouped_before = board.secondary_scan_steps();
    board.run(opening + grouped + tail, deadline);
    require(board.secondary_scan_steps() - grouped_before == grouped,
            "the AP scan must use its grouped path within the grant");
    require(board.processor_steps(1) - ap_before == opening + grouped + tail &&
                board.total_processor_steps() - total_before == opening + grouped + tail &&
                board.processor_rip(1) == loop + 17 && cpu.read32(count) == 4,
            "the short AP scan tail must retire in the same grant");
    std::cout << "SMP_SCAN_SHORT_GRANT_PASS grouped=" << grouped << " tail=" << tail << '\n';
}
#endif

// Three APs scan independent dense ranges across guest pages on two host
// lanes. Each publishes its first match and a count to its own RAM record.
void test_multi_ap_scans() {
    constexpr unsigned cores = 4, bytes = 65536, job_base = 0x40000;
    PcMachine pc(4U << 20);
    pc.boot_long_mode_demo();
    pc.run(4000);
    auto& cpu = pc.cpu;
    PcMotherboardC06 board(pc, nullptr, {}, 0, {}, nullptr, {cores, 1}, true);
    pc.enable_boot_acceleration();
    cpu.enable_page_translation_cache();
    cpu.enable_ether_arm64_blocks();
    board.enable_active_clock();
    board.enable_threaded_smp(2);
    board.enable_execution_target();
    constexpr std::uint8_t program[]{
        0xb8,1,0,0,0,0x0f,0xa2,0xc1,0xeb,0x18,              // CPUID -> APIC ID in EBX.
        0xc1,0xe3,4,0x8d,0xbb,0,0,4,0,                     // EDI = job_base + 16 * id.
        0x8b,0x17,0x44,0x8b,0x4f,4,0x31,0xc0,0x31,0xc9,    // Cursor, output base and count.
        0x44,0x8d,0x40,1,0x48,0xff,0xc2,0x41,0x8b,0xc0,
        0x41,0x89,0x81,0xd8,0x2e,0,0,0x80,0x3a,0xe8,0x75,0xea,
        0x89,0x57,8,0x44,0x89,0x47,12,0xfa,0xf4
    };
    install_long_mode_smp_guest(cpu, program, sizeof(program));
    for (unsigned id=1; id<cores; ++id) {
        const unsigned start = 0x80000 + id * 0x20000 + 4090;
        const unsigned match = bytes - 257 * id;
        const unsigned job = job_base + 16 * id;
        std::vector<std::uint8_t> data(bytes, 0);
        for (unsigned i=0; i<bytes; ++i) data[i] = std::uint8_t((i * 29 + id) & 127);
        data[match] = data[match + 1] = 0xe8;
        cpu.memory.write_block(start, data.data(), bytes);
        cpu.write32(job, start - 1);
        cpu.write32(job + 4, 0x60000 + 8 * id - 0x2ed8);
        cpu.write64(0x60000 + 8 * id, UINT64_MAX);
    }
    start_long_mode_smp_guest(cpu);
    cpu.write8(0x7000, 0xf4);
    cpu.eip = 0x7000;
    for (unsigned turn=0; turn<1000 && board.secondary_can_run(); ++turn)
        board.run(8192, PcMachine::RunClock::now() + std::chrono::milliseconds(8));
    require(!board.secondary_can_run() && !board.faulted_cpu() && !cpu.fault &&
            board.processors_started()==cores, "all dense scans must finish");
    for (unsigned id=1; id<cores; ++id) {
        const auto job = job_base + 16 * id;
        const unsigned match = bytes - 257 * id;
        require(cpu.read32(job + 8) == cpu.read32(job) + match + 1 &&
                cpu.read32(job + 12) == match + 1 && cpu.read32(0x60000 + 8 * id) == match + 1 &&
                cpu.read32(0x60004 + 8 * id) == UINT32_MAX, "first match, count or adjacent RAM changed");
    }
    require(board.worker_loop_blocks() && board.worker_loop_steps() > bytes &&
            board.threaded_smp_stats().peak_workers == 2 && board.loop_timing().samples &&
            board.loop_timing().last_steps, "checked scans must execute on the bounded workers");
    std::cout << "SMP_DENSE_SCAN_PASS aps=3 host_workers=2 first_match=1 worker_steps="
              << board.worker_loop_steps() << '\n';
}
#endif

void test_secondary_streaming_stores(bool threaded) {
    constexpr unsigned source = 0xa000, destination = 0xb000, rounds = 16;
    // Enable OSFXSR, load two distinct XMM values, then write eight consecutive
    // 16-byte values per iteration. Only the secondary CPU runs this code.
    constexpr std::uint8_t guest[] = {
        0x0f,0x20,0xe0, 0x0d,0x00,0x02,0,0, 0x0f,0x22,0xe0,
        0xbe,0,0xa0,0,0, 0xbf,0,0xb0,0,0, 0xb9,rounds,0,0,0,
        0xf3,0x0f,0x6f,0x06, 0xf3,0x0f,0x6f,0x4e,0x10,
        0x66,0x0f,0xe7,0x07,      0x66,0x0f,0xe7,0x4f,0x10,
        0x66,0x0f,0xe7,0x47,0x20, 0x66,0x0f,0xe7,0x4f,0x30,
        0x66,0x0f,0xe7,0x47,0x40, 0x66,0x0f,0xe7,0x4f,0x50,
        0x66,0x0f,0xe7,0x47,0x60, 0x66,0x0f,0xe7,0x4f,0x70,
        0x81,0xc7,0x80,0,0,0, 0xff,0xc9, 0x75,0xcf, 0xf4,
    };
    std::uint64_t scalar_steps = 0;
    for (bool accelerated : {false, true}) {
        PcMachine pc(4U << 20);
        pc.boot_long_mode_demo();
        pc.run(4000);
        auto& cpu = pc.cpu;
        PcMotherboardC06 board(pc, nullptr, {}, 0, {}, nullptr, {2,1});
        if (threaded) board.enable_threaded_smp(2);
        if (accelerated) pc.enable_boot_acceleration();
        install_long_mode_smp_guest(cpu, guest, sizeof(guest));
        for (unsigned i = 0; i < 32; ++i) cpu.write8(source + i, std::uint8_t(0xa0 + i));
        cpu.write8(destination - 1, 0x71);
        cpu.write8(destination + 128 * rounds, 0x72);
        start_long_mode_smp_guest(cpu);
        cpu.write16(0x7000, 0xfeeb); // Park the BSP in a JMP to itself.
        cpu.eip = 0x7000;
        for (unsigned turn = 0; turn < 64 && board.secondary_can_run(); ++turn) {
            const unsigned budget = turn % 3 ? 128 : 7;
            const auto previous = board.total_processor_steps();
            board.run(budget);
            require(board.total_processor_steps() - previous <= budget, "AP streaming stores exceeded the grant");
        }
        require(board.processors_started() == 2 && !board.secondary_can_run() &&
                !board.faulted_cpu() && !cpu.fault, "secondary XMM stream must halt successfully");
        for (unsigned i = 0; i < 128 * rounds; ++i)
            require(cpu.read8(destination + i) == 0xa0 + i % 32, "AP XMM bytes diverged");
        require(cpu.read8(destination - 1) == 0x71 && cpu.read8(destination + 128 * rounds) == 0x72,
                "secondary XMM stream overwrote its boundaries");
        const auto batches = board.secondary_store_batches(), steps = board.secondary_store_steps();
        if (accelerated) {
            require(steps > 0 && steps >= 2 * batches && steps <= 8 * batches &&
                    board.processor_steps(1) == scalar_steps, "secondary stores must coalesce with exact retirement");
            std::cout << "SMP_MOVNTDQ_PASS threaded=" << threaded << " stores=" << steps
                      << " batches=" << batches << " guest_steps=" << scalar_steps << '\n';
        } else {
            require(!batches && !steps, "scalar secondary must skip XMM batches");
            scalar_steps = board.processor_steps(1);
        }
    }
}

#if PRIME_HAS_C06_READY_WAKE_TESTS
void test_page_fill_with_parked_bsp(unsigned active_aps, bool measure = false, bool accelerate = true) {
    using Clock = PcMachine::RunClock;
    constexpr unsigned destination = 0x40000, stride = 0x80000, bytes = 0x40000;
    constexpr unsigned observed = 0x3600, handler = 0x17000, idt = 0x15000;
    constexpr unsigned vector = 0x51;
    PcMachine pc(4U << 20);
    pc.cpu.memory.configure_qram_packed();
    pc.boot_long_mode_demo();
    pc.run(4000);
    auto& cpu = pc.cpu;
    require(cpu.is_long_mode() && cpu.halted && !cpu.fault, "long-mode page-fill fixture");
    PcMotherboardC06 board(pc, nullptr, {}, 0, {}, nullptr, {active_aps + 1, 1});
    board.enable_threaded_smp(active_aps);
    pc.enable_boot_acceleration(accelerate);
    board.enable_execution_target();
    std::uint64_t previous_fill_steps = 0, largest_parked_fill = 0;
    bool previously_parked = false;
    board.enable_active_clock([&] {
        // With the BSP asleep and interruptible, parked-CPU polling brackets
        // each page-fill grant. Ordinary grants retire at most 32 instructions.
        const bool parked = cpu.halted && cpu.flag(Cpu::IF);
        const auto filled = board.secondary_zero_steps();
        if (parked && previously_parked)
            largest_parked_fill = std::max(largest_parked_fill, filled - previous_fill_steps);
        previously_parked = parked;
        previous_fill_steps = filled;
        const bool first_page_done = cpu.read8(destination + 4095) == 0;
        return Clock::time_point{} + std::chrono::milliseconds(first_page_done ? 1 : 0);
    });

    constexpr std::uint8_t fill[]{
        0xb8,1,0,0,0, 0x0f,0xa2, 0xc1,0xeb,0x18, 0xff,0xcb, 0xc1,0xe3,0x13,
        0xb9,0,0,4,0, 0x01,0xd9,                  // RCX = destination + (APIC ID - 1) * stride.
        0x0f,0x20,0xe0, 0x0d,0,2,0,0, 0x0f,0x22,0xe0,
        0x66,0x0f,0xef,0xc0,                      // PXOR XMM0,XMM0.
        0xb8,0x80,0,0,0, 0xba,0,8,0,0,            // 2,048 rounds of 128 bytes.
        0x66,0x0f,0xe7,0x01, 0x66,0x0f,0xe7,0x41,0x10,
        0x66,0x0f,0xe7,0x41,0x20, 0x66,0x0f,0xe7,0x41,0x30,
        0x48,0x03,0xc8, 0x66,0x0f,0xe7,0x41,0xc0, 0x66,0x0f,0xe7,0x41,0xd0,
        0x48,0xff,0xca, 0x66,0x0f,0xe7,0x41,0xe0, 0x66,0x0f,0xe7,0x41,0xf0,
        0x75,0xd1, 0xfa,0xf4
    };
    install_long_mode_smp_guest(cpu, fill, sizeof(fill));
    for (unsigned ap = 0; ap < active_aps; ++ap)
        cpu.memory.fill(destination + ap * stride - 1, 0xa5, bytes + 2);

    cpu.write64(0x2000 + 3 * 8, 0x6003);
    cpu.write64(0x6000 + ((kLapic >> 21) & 511) * 8, kLapic | 0x83);
    cpu.idtr = {4095, idt};
    cpu.write64(idt + 16 * vector, (handler & 0xffffU) | (0x18ULL << 16) | (0x8eULL << 40) |
                                (std::uint64_t(handler >> 16) << 48));
    cpu.write64(idt + 16 * vector + 8, 0);
    constexpr std::uint8_t irq[]{
        0x50, 0x0f,0xb6,0x04,0x25,0xff,0xff,7,0, // Observe the last byte of the first AP's range.
        0x89,0x04,0x25,0,0x36,0,0,
        0xc7,0x83,0xb0,0,0,0,0,0,0,0, 0x58,0x48,0xcf  // EOI and IRETQ.
    };
    cpu.memory.write_block(handler, irq, sizeof(irq));
    start_long_mode_smp_guest(cpu);
    cpu.regs[Cpu::EBX] = kLapic;
    cpu.regs[Cpu::ESP] = 0x1e0000;
    cpu.out_hook(0x21, 1, 0xff);
    cpu.out_hook(0xa1, 1, 0xff);
    cpu.write32(kLapic + 0xf0, 0x1ff);
    cpu.write32(kLapic + 0x320, vector);
    cpu.write32(kLapic + 0x3e0, 0xb);
    cpu.write32(kLapic + 0x380, 3000);
    constexpr std::uint8_t sleep[]{0xf4,0xeb,0xfd}; // HLT; JMP back to HLT.
    cpu.memory.write_block(0x7000, sleep, sizeof(sleep));
    cpu.eip = 0x7000;
    cpu.eflags |= Cpu::IF;

    const auto start = Clock::now();
    const auto before = board.total_processor_steps();
    for (unsigned turn = 0; turn < 128 && board.secondary_can_run() && !board.faulted_cpu(); ++turn) {
        const auto previous = board.total_processor_steps();
        board.run(8192, Clock::now() + std::chrono::milliseconds(8));
        require(board.total_processor_steps() - previous <= 8192, "page fill exceeded its shared grant");
    }
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
    require(!board.faulted_cpu() && !cpu.fault && !board.secondary_can_run() &&
            board.processors_started() == active_aps + 1, "secondary page fills must complete");
    require(board.lapic_vector_stats()[vector].deliveries == 1 &&
            board.lapic_vector_stats()[vector].eois == 1 && cpu.read32(observed) == 0xa5,
            "the parked BSP must handle its timer before the AP finishes filling RAM");
    std::vector<std::uint8_t> result(bytes);
    for (unsigned ap = 0; ap < active_aps; ++ap) {
        const auto address = destination + ap * stride;
        cpu.memory.read_block(address, result.data(), result.size());
        require(std::all_of(result.begin(), result.end(), [](auto value) { return value == 0; }) &&
                cpu.read8(address - 1) == 0xa5 && cpu.read8(address + bytes) == 0xa5,
                "page fill changed bytes outside the requested range");
    }
    if (!measure && accelerate)
        require(largest_parked_fill > 32, "validated page fills must exceed one short grant");
    if (!accelerate)
        require(!largest_parked_fill && !board.secondary_zero_steps(), "scalar fills must retire no batched work");
    std::cout << "SMP_PARKED_PAGE_FILL_PASS aps=" << active_aps << " bytes=" << active_aps * bytes
              << " steps=" << board.total_processor_steps() - before << " ns=" << ns
              << " accelerated=" << accelerate << " largest_parked_fill=" << largest_parked_fill
              << " last_batch=" << board.loop_timing().last_steps << " irq=1 eoi=1\n";
}
#endif

void test_signed_projection_with_smp_quantum(bool threaded) {
    if (!Cpu::ether_arm64_host()) return;
    constexpr unsigned loop = 0x7000;
    constexpr unsigned quantum = 32;
    constexpr std::uint8_t spin[] = {0xeb,0xfe}; // AP stays runnable.
    // The four instructions observed together in the Windows ISO trace.
    constexpr std::uint8_t code[] = {
        0x48,0x2b,0xc2, 0x48,0xff,0xc2, 0x48,0x3b,0xc2, 0x7f,0xf5
    };
    PcMachine pc(4U << 20);
    pc.boot_long_mode_demo();
    pc.run(4000);
    auto& cpu = pc.cpu;
    require(cpu.is_long_mode() && cpu.halted && !cpu.fault, "signed SMP loop fixture must boot in long mode");
    PcMotherboardC06 board(pc, nullptr, {}, 0, {}, nullptr, {2, 1});
    if (threaded) board.enable_threaded_smp();
    pc.enable_boot_acceleration();
    cpu.enable_page_translation_cache();
    cpu.enable_ether_arm64_blocks();
    install_long_mode_smp_guest(cpu, spin, sizeof(spin));
    start_long_mode_smp_guest(cpu);
    board.run(256);
    require(board.processors_started() == 2 && !board.faulted_cpu(), "signed SMP loop fixture must start its AP");
    cpu.memory.write_block(loop, code, sizeof(code));
    const auto reset_loop = [&] {
        cpu.eip = loop;
        cpu.eflags = 2 | Cpu::IF;
        cpu.regs[Cpu::EAX] = 100000;
        cpu.regs[Cpu::EDX] = 7;
    };
    for (unsigned attempt = 0; attempt < 4 && !cpu.ether_arm64_register_loop_length(); ++attempt) {
        reset_loop();
        cpu.try_ether_arm64_block(4);
    }
    require(cpu.ether_arm64_register_loop_length() == 4, "signed SMP loop must be ready in the ARM64 cache");
    reset_loop();
    const auto bsp_start = board.processor_steps(0);
    const auto ap_start = board.processor_steps(1);
    const auto projected_start = board.processor_state_vector_steps(0);
    const auto off_bus_start = cpu.ether_arm64_stats().off_bus_register_steps;
    board.run(2 * quantum);
    const auto projected = board.processor_state_vector_steps(0) - projected_start;
    require(!cpu.fault && !board.faulted_cpu() && cpu.flag(Cpu::IF) && cpu.eip == loop &&
                cpu.regs[Cpu::EAX] == 99916 && cpu.regs[Cpu::EDX] == 15,
            "projecting the short SMP loop changed the guest state");
    require(board.processor_steps(0) - bsp_start == quantum &&
                board.processor_steps(1) - ap_start == quantum &&
                board.cpu_execution_totals().projected_steps == projected,
            "both CPUs must receive exactly one quantum");
    if (threaded) {
        const auto off_bus = cpu.ether_arm64_stats().off_bus_register_steps - off_bus_start;
        require(board.worker_count() == 2 && board.threaded_smp_stats().peak_workers == 2 &&
                    off_bus == quantum && !projected,
                "the BSP must run native register blocks outside the bus while the scalar AP has a worker");
        std::cout << "SMP_THREADED_ARM64_PASS workers=2 off_bus_steps=" << off_bus << '\n';
    } else {
        require(board.worker_count() == 1 && projected == 28,
                "the serial 32-step SMP grant must project the signed loop");
        std::cout << "SMP_SIGNED_PROJECTION_PASS quantum=" << quantum << " projected=" << projected << '\n';
    }
}

void test_secondary_interpreter_projection() {
    if (Cpu::ether_arm64_host()) return;
    constexpr std::uint8_t guest[] = {
        0xb8,0x3f,0x15,0,0, 0xba,7,0,0,0,                  // MOV EAX,5439; MOV EDX,7.
        0x48,0x2b,0xc2, 0x48,0xff,0xc2, 0x48,0x3b,0xc2, 0x7f,0xf5, // SUB; INC; CMP; JG.
        0x89,0x04,0x25,0x00,0x44,0,0, 0xf4                  // Store the result at kStartFlag; HLT.
    };
    const auto run = [&](bool accelerate) {
        PcMachine pc(4U << 20);
        pc.boot_long_mode_demo();
        pc.run(4000);
        auto& cpu = pc.cpu;
        require(cpu.is_long_mode() && cpu.halted && !cpu.fault, "AP must start with the BSP's long-mode tables");
        PcMotherboardC06 board(pc, nullptr, {}, 0, {}, nullptr, {2, 1});
        pc.enable_boot_acceleration(accelerate);
        install_long_mode_smp_guest(cpu, guest, sizeof(guest));
        start_long_mode_smp_guest(cpu);
        cpu.eip = 0x7000;
        cpu.write16(0x7000, 0xfeeb); // Keep the BSP runnable without modifying the AP result.
        board.run(2048);
        const auto projected = board.processor_state_vector_steps(1);
        const auto vector_steps = board.processor_state_vector_interpreter_steps(1);
        require(board.processors_started() == 2 && !board.faulted_cpu() &&
                    cpu.read32(kStartFlag) == 104 &&
                    (projected != 0) == accelerate && (vector_steps != 0) == accelerate &&
                    board.cpu_execution_totals().state_vector_interpreter_steps == vector_steps &&
                    !board.processor_ether_arm64_steps(1),
                "the secondary vector interpreter changed the result or attribution");
        return board.processor_steps(1);
    };
    require(run(true) == run(false), "projected AP should retire the same guest instructions");
    std::cout << "SMP_STATE_VECTOR_INTERPRETER_PASS projected_ap=1 exact_steps=1\n";
}

enum class MixedRun { Original, Threaded, Paired };

void test_mixed_parallel_and_shared_writes(unsigned writer, bool read_ram, bool opt_in,
                                         MixedRun mode = MixedRun::Original) {
    if (!Cpu::ether_arm64_host()) return;
    const std::uint8_t readers[] = {
        0xb8,1,0,0,0,0x0f,0xa2,0xc1,0xeb,0x18,                 // CPUID.1 gives the APIC ID.
        0x83,0xfb,static_cast<std::uint8_t>(writer),0x74,0x21,   // One CPU uses the shared counter.
        0xb9,0,0xca,0x9a,0x3b,0x31,0xc0,0xbe,0,0,0x10,0,       // ECX=1e9, EAX=0, ESI=1 MiB.
        0x48,0x8b,0x16,0x48,0x01,0xd0,0x83,0xc6,8,             // Load and sum, then advance ESI.
        0x81,0xe6,0xff,0xff,0x13,0,0x83,0xe9,1,0x75,0xec,0xf4, // Wrap the pointer and repeat.
        0xf0,0xff,0x04,0x25,0,0x32,0,0,0xeb,0xf6,             // LOCK INC [3200h] in a loop.
    };
    const std::uint8_t registers[] = {
        0xb8,1,0,0,0,0x0f,0xa2,0xc1,0xeb,0x18,                 // CPUID.1; read APIC ID.
        0x83,0xfb,static_cast<std::uint8_t>(writer),0x74,0x11,   // One CPU uses the shared counter.
        0xb9,0,0xca,0x9a,0x3b,0x31,0xc0,                       // ECX=1e9; EAX=0.
        0x48,0x83,0xc0,7,0x83,0xe9,1,0x75,0xf7,0xf4,          // ADD; SUB; JNZ; HLT.
        0xf0,0xff,0x04,0x25,0,0x32,0,0,0xeb,0xf6,             // LOCK INC [3200h]; JMP.
    };
    PcMachine pc(4U << 20);
    pc.boot_long_mode_demo();
    pc.run(4000);
    auto& cpu = pc.cpu;
    require(cpu.is_long_mode() && cpu.halted && !cpu.fault && cpu.cr3 == 0x1000,
            "mixed SMP fixture must start in long mode");
    PcMotherboardC06 board(pc, nullptr, {}, 0, {}, nullptr, {3, 1}, opt_in);
    if (mode == MixedRun::Threaded) board.enable_threaded_smp(3);
    pc.enable_boot_acceleration();
    cpu.enable_page_translation_cache();
    cpu.enable_ether_arm64_blocks();
    if (read_ram) {
        install_long_mode_smp_guest(cpu, readers, sizeof(readers));
        std::vector<std::uint64_t> values(32768);
        for (unsigned i = 0; i < values.size(); ++i) values[i] = i + 1;
        cpu.memory.write_block(1U << 20, reinterpret_cast<const std::uint8_t*>(values.data()),
                               values.size() * sizeof(values[0]));
    } else {
        install_long_mode_smp_guest(cpu, registers, sizeof(registers));
    }
    start_long_mode_smp_guest(cpu);
    constexpr unsigned warmup = 2048;
    if (mode == MixedRun::Paired && !read_ram) {
        // Four 509-step grants and a 12-step tail visit different boundaries
        // of the three-instruction register loop, without changing the total.
        for (unsigned used = 0; used < warmup;) {
            const auto grant = std::min(509U, warmup - used);
            board.run(grant);
            used += grant;
        }
    } else {
        board.run(warmup);
        // The original startup leaves the two readers a slot apart. A final
        // two-step grant changes which lanes reach the six-op entry together.
        if (mode == MixedRun::Paired) board.run(2);
    }
    require(board.processors_started() == 3 && !board.faulted_cpu() && !cpu.fault,
            "both worker candidates and the shared writer must start");

    constexpr unsigned budget = 3 * 1024;
    const auto retired_before = board.total_processor_steps();
    const auto boot_before = board.processor_steps(0);
    const auto ticks_before = board.evidence().ticks;
    const auto count_before = cpu.read32(kSharedCounter);
    const auto batches_before = board.parallel_mixed_batches();
    board.run(budget, PcMachine::RunClock::now() - std::chrono::milliseconds(1));
    require(board.total_processor_steps() == retired_before && board.evidence().ticks == ticks_before,
            "an expired mixed dispatch may not advance the guest");
    pc.waiting_key = true;
    board.run(budget);
    require(board.total_processor_steps() == retired_before && board.evidence().ticks == ticks_before,
            "a BIOS wait must pause all mixed dispatches");
    pc.waiting_key = false;
    // Preserve all eight original grants, even if the two hot readers are
    // at different offsets of their loop whenever the scheduler looks.
    for (unsigned turn = 0; turn < 8; ++turn) {
        const auto previous = cpu.read32(kSharedCounter);
        board.run(budget);
        require(cpu.read32(kSharedCounter) > previous, "each turn must serve the excluded writer");
    }
    const auto batches = board.parallel_mixed_batches() - batches_before;
    require(!board.faulted_cpu() && !cpu.fault, "the mixed workload must complete without faulting");
    unsigned verified_readers = 0;
    board.inspect_started_processors_with_id([&](const Cpu& lane, unsigned id) {
        if (id == writer) return false;
        const auto iterations = 1000000000ULL - lane.regs[Cpu::ECX];
        require(iterations > 0 && iterations < 32768, "worker must retire a bounded part of its loop");
        if (read_ram) {
            // The value at element j is j+1. Account for an in-flight ADD,
            // pointer update or counter decrement at this instruction boundary.
            const auto pointer = lane.regs[Cpu::ESI];
            require(pointer >= (1U << 20) && pointer < (1U << 20) + (1U << 18) &&
                    (pointer & 7U) == 0, "read-only worker left its data window");
            const auto advanced = (pointer - (1U << 20)) / 8;
            const auto summed = advanced + (lane.eip == kSmpEntry + 0x21);
            const auto pending_decrement = lane.eip == kSmpEntry + 0x24 || lane.eip == kSmpEntry + 0x2a;
            require(lane.regs[Cpu::EAX] == summed * (summed + 1) / 2 &&
                    advanced == iterations + pending_decrement, "read-only worker sum or counter changed");
        } else {
            const auto summed = iterations + (lane.eip == kSmpEntry + 0x1a);
            require(lane.regs[Cpu::EAX] == 7 * summed, "register worker accumulator changed");
        }
        ++verified_readers;
        return false;
    });
    require(verified_readers == 2, "lost one of the two workers");
    if (mode == MixedRun::Threaded) {
        const auto& threaded = board.threaded_smp_stats();
        require(threaded.dispatches && threaded.peak_workers >= 2,
                "the threaded scheduler did not dispatch concurrent CPU workers");
    } else if (mode == MixedRun::Paired) {
        require(board.worker_count() >= 2 && batches &&
                (read_ram ? board.parallel_ram_batches() : board.parallel_register_batches()),
                "two eligible readers did not retire a mixed batch");
    } else if (!opt_in) {
        require(board.worker_count() == 1 && batches == 0, "a disabled mixed dispatch woke workers");
    }
    require(board.total_processor_steps() - retired_before <= 8 * budget &&
            board.evidence().ticks - ticks_before == board.processor_steps(0) - boot_before,
            "mixed dispatches must stay within the global step budget and preserve the device clock");
    std::cout << "SMP_MIXED_DISPATCH_PASS writer=" << writer << " read_ram=" << read_ram << " opt_in=" << opt_in
              << " mode=" << static_cast<unsigned>(mode) << " sums=" << verified_readers
              << " workers=" << board.worker_count() << " batches=" << batches
              << " shared_writes=" << cpu.read32(kSharedCounter) - count_before << '\n';
}

void test_parallel_register_continuations(bool allow_mixed, unsigned worker_limit) {
    if (!Cpu::ether_arm64_host()) return;
    // Warm both backedges and the two-instruction bridge before the go
    // signal. Each vCPU publishes its private results after both loops.
    constexpr std::uint8_t guest[] = {
        0xb8,1,0,0,0,0x0f,0xa2,0xc1,0xeb,0x18,0x89,0xdf,       // CPUID; get vCPU ID.
        0xc1,0xe7,5,0x81,0xc7,0,0x45,0,0,                      // EDI = jobs + id * 32.
        0x41,0xb8,4,0,0,0,                                     // Four warm-up passes.
        0xb9,64,0,0,0,0xbe,64,0,0,0,                            // 64 rounds for each warm-up loop.
        0x31,0xc0,0x31,0xd2,                                   // Reset results before either pass.
        0x48,0x83,0xc0,7,0x83,0xe9,1,0x75,0xf7,                // ADD RAX,7; SUB ECX,1; JNZ.
        0x48,0x83,0xc0,5,0xeb,0,                               // ADD RAX,5; JMP to next loop.
        0x48,0x83,0xc2,11,0x83,0xee,1,0x75,0xf7,               // ADD RDX,11; SUB ESI,1; JNZ.
        0x83,0x3c,0x25,0,0x44,0,0,0,0x75,0x1d,                // Publish only after the measured pass.
        0x41,0xff,0xc8,0x75,0xcb,                              // Repeat the remaining warm-up passes.
        0xc7,0x47,0x18,1,0,0,0,                                // Mark all three blocks warm.
        0x83,0x3c,0x25,0,0x44,0,0,0,0x74,0xf6,                // Wait for the start flag.
        0x8b,0x0f,0x8b,0x77,4,0xeb,0xbd,                       // Load measured counts and go to the loops.
        0x48,0x89,0x47,8,0x48,0x89,0x57,16,                     // Publish both sums.
        0xc7,0x47,0x18,2,0,0,0,0xf4,                            // Mark completion, then halt.
    };
    constexpr unsigned boot_rounds = 65536, secondary_rounds = 8192, second_rounds = 4096;
    const auto first_rounds = [=](unsigned id) { return id ? secondary_rounds + 512 * id : boot_rounds; };
    PcMachine pc(4U << 20);
    pc.boot_long_mode_demo();
    pc.run(4000);
    auto& cpu = pc.cpu;
    require(cpu.is_long_mode() && cpu.halted && !cpu.fault && cpu.cr3 == 0x1000,
            "BSP must provide the APs' long-mode page tables");
    PcMotherboardC06 board(pc, nullptr, {}, 0, {}, nullptr, {8, 2}, allow_mixed);
    if (worker_limit < kProcessors) board.enable_threaded_smp(worker_limit);
    pc.enable_boot_acceleration();
    pc.enable_boot_hotspots(true, false);
    cpu.enable_page_translation_cache();
    cpu.enable_ether_arm64_blocks();
    install_long_mode_smp_guest(cpu, guest, sizeof(guest));
    for (unsigned id = 0; id < kProcessors; ++id) {
        const auto job = kJobs + id * kJobBytes;
        cpu.write32(job, first_rounds(id));
        cpu.write32(job + 4, second_rounds);
        cpu.write32(job + 24, 0);
    }
    start_long_mode_smp_guest(cpu);
    const auto run_until = [&](unsigned state, unsigned budget) {
        const auto reached = [&] {
            for (unsigned id = 0; id < kProcessors; ++id)
                if (cpu.read32(kJobs + id * kJobBytes + 24) != state) return false;
            return true;
        };
        const auto deadline = PcMachine::RunClock::now() + std::chrono::seconds(10);
        for (unsigned attempt = 0; attempt < 64 && !reached() && PcMachine::RunClock::now() < deadline; ++attempt) {
            board.run(budget, deadline);
            if (const auto* fault = board.faulted_cpu()) throw std::runtime_error(fault->fault->describe());
            if (cpu.fault) throw std::runtime_error(cpu.fault->describe());
            require(pc.host_error.empty(), pc.host_error);
        }
        require(reached(), "the register-loop guest must reach phase " + std::to_string(state));
    };
    run_until(1, 2048);
    require(board.processors_started() == kProcessors, "all vCPUs must warm both register loops");
    const auto before = board.parallel_register_continuations();
    std::array<std::uint64_t, kProcessors> before_steps{};
    for (unsigned id = 0; id < kProcessors; ++id) before_steps[id] = board.processor_steps(id);
    cpu.write32(kStartFlag, 1);
    run_until(2, 3 * kProcessors * (boot_rounds + second_rounds) + 8192);
    const auto continuations = board.parallel_register_continuations() - before;
    // A restricted board waits for *all* runnable CPUs to have a cached entry.
    // The production policy may dispatch each eligible subset while the others
    // execute their setup. Each vCPU can then continue into both warm blocks.
    if (allow_mixed)
        require(board.worker_count() == worker_limit && continuations == 2 * kProcessors,
                "the mixed scheduler must continue through both cached blocks on all virtual CPUs");
    const auto totals = board.cpu_execution_totals();
    require(totals.guest_steps == board.total_processor_steps() &&
                totals.ether_steps > board.processor_ether_arm64_steps(0) &&
                totals.projected_steps > board.processor_state_vector_steps(0) &&
                totals.projected_steps <= totals.ether_steps && totals.ether_steps <= totals.guest_steps &&
                totals.processors_with_projected_steps == kProcessors,
            "phase telemetry must count native and projected work on all vCPUs");
    for (unsigned id = 0; id < kProcessors; ++id) {
        const auto job = kJobs + id * kJobBytes;
        require(cpu.read64(job + 8) == 7ULL * first_rounds(id) + 5 &&
                    cpu.read64(job + 16) == 11ULL * second_rounds,
                "continuing independently changed the register result for vCPU " + std::to_string(id));
        const auto compute_steps = 3 * (first_rounds(id) + second_rounds) + 2;
        const auto retired = board.processor_steps(id) - before_steps[id];
        require(retired >= compute_steps && retired <= compute_steps + 16,
                "continuing independently changed the retired steps for vCPU " + std::to_string(id));
    }
    std::cout << "SMP_REGISTER_CONTINUATIONS_PASS workers=" << board.worker_count()
              << " mixed=" << allow_mixed << " worker_limit=" << worker_limit
              << " continuations=" << continuations << '\n';
}

void test_parallel_ram_vectors(bool shared, unsigned worker_limit = kProcessors, bool masked_cascade = false,
                               bool allow_mixed_readers = true) {
    if (!Cpu::ether_arm64_host()) return;
    constexpr unsigned words = 8192, logical_bytes = 40U << 20;
    constexpr auto vector_bytes = cosmic_pc::SparseRam::kPagesPerTable * cosmic_pc::SparseRam::kPageSize;
    constexpr std::uint8_t guest[] = {
        0xb8,1,0,0,0,0x0f,0xa2,0xc1,0xeb,0x18,0x89,0xdf,         // CPUID; get the vCPU ID.
        0xc1,0xe7,5,0x81,0xc7,0,0x45,0,0,                        // EDI = jobs + id * 32.
        0x48,0x8b,0x37,0x8b,0x4f,8,0xc7,0x47,0x18,1,0,0,0,     // Load job and mark ready.
        0x83,0x3c,0x25,0,0x44,0,0,0,0x74,0xf6,0x31,0xc0,        // Wait for start_flag; zero EAX.
        0x48,0x8b,0x16,0x48,0x01,0xd0,0x48,0x83,0xc6,8,          // Read and sum one word.
        0x83,0xe9,1,0x75,0xf1,                                   // SUB ECX,1; JNZ.
        0x48,0x89,0x47,0x10,0xc7,0x47,0x18,2,0,0,0,0xf4,        // Publish sum and halt.
    };
    PcMachine pc(logical_bytes);
    pc.boot_long_mode_demo();
    pc.run(4000);
    auto& cpu = pc.cpu;
    require(cpu.is_long_mode() && cpu.halted && !cpu.fault && cpu.cr3 == 0x1000,
            "BSP must provide the APs' long-mode page tables");
    PcMotherboardC06 board(pc, nullptr, {}, 0, {}, nullptr, {8, 2}, allow_mixed_readers);
    if (worker_limit < kProcessors) board.enable_threaded_smp(worker_limit);
    pc.enable_boot_acceleration();
    cpu.enable_page_translation_cache();
    cpu.enable_ether_arm64_blocks();
    for (unsigned i = 1; i < logical_bytes / vector_bytes; ++i)
        cpu.write64(0x3000 + i * 8, (i * vector_bytes) | 0x83U);
    install_long_mode_smp_guest(cpu, guest, sizeof(guest));
    for (unsigned id = 0; id < kProcessors; ++id) {
        const auto range = shared ? 0 : id;
        const auto address = (range + 1) * vector_bytes;
        if (!shared || !id) {
            std::vector<std::uint64_t> values(words);
            for (unsigned i = 0; i < words; ++i) values[i] = i + range;
            cpu.memory.write_block(address, reinterpret_cast<const std::uint8_t*>(values.data()),
                                   values.size() * sizeof(values[0]));
        }
        const auto job = kJobs + id * kJobBytes;
        cpu.write64(job, address);
        cpu.write32(job + 8, words);
        cpu.write32(job + 24, 0);
    }
    start_long_mode_smp_guest(cpu);
    const auto reached = [&](unsigned marker) {
        for (unsigned id = 0; id < kProcessors; ++id)
            if (cpu.read32(kJobs + id * kJobBytes + 24) != marker) return false;
        return true;
    };
    const auto check_guest = [&] {
        if (const auto* fault = board.faulted_cpu()) throw std::runtime_error(fault->fault->describe());
        if (cpu.fault) throw std::runtime_error(cpu.fault->describe());
        require(pc.host_error.empty(), pc.host_error);
    };
    for (unsigned turn = 0; turn < 64 && !reached(1); ++turn) {
        board.run(1024);
        check_guest();
    }
    require(reached(1) && board.processors_started() == kProcessors, "All readers must be ready");
    if (shared) {
        // Latch IRQ8 with either LINT0 disconnected or the master PIC cascade masked.
        cpu.write32(kLapic + 0xf0, 0x1ff);
        if (masked_cascade) cpu.write32(kLapic + 0x350, 0x700);
        cpu.out_hook(0x21, 1, masked_cascade ? 0xff : 0xfb);
        cpu.out_hook(0xa1, 1, 0xfe);
        cpu.out_hook(0x70, 1, 0x0b);
        cpu.out_hook(0x71, 1, 0x42);
        for (unsigned i = 0; i < 4096 && !board.rtc_evidence().irq8_assertions; ++i) board.advance_one();
        cpu.out_hook(0x71, 1, 0x02);
        cpu.set_flag(Cpu::IF, true);
        require(cpu.in_hook(0xa0, 1).value_or(0) & 1U, "IRQ8 must remain latched in PIC IRR");
    }
    const auto before = board.parallel_ram_steps();
    cpu.write32(kStartFlag, 1);
    const auto deadline = PcMachine::RunClock::now() + std::chrono::seconds(10);
    for (unsigned turn = 0; turn < 64 && !reached(2) && PcMachine::RunClock::now() < deadline; ++turn) {
        board.run(kProcessors * words * 5 + 8192, deadline);
        check_guest();
    }
    require(reached(2), "each vCPU must publish its result");
    if (allow_mixed_readers)
        require(board.worker_count() == worker_limit, "the bounded reader pool did not reach its configured lanes");
    if (worker_limit < kProcessors)
        require(board.threaded_smp_stats().peak_workers == worker_limit,
                "Parallel dispatch telemetry must count lanes instead of vCPUs");
    const auto parallel = board.parallel_ram_steps() - before;
    require(cpu.memory.metrics().page_state_vectors >= (shared ? 2U : kProcessors + 1),
            "RAM did not allocate the required page-state vectors");
    if (allow_mixed_readers)
        require(parallel >= std::uint64_t(kProcessors) * words * 4,
                "the dispatch did not process enough of the vector through parallel RAM");
    if (shared) require(!board.evidence().irq_delivered && (cpu.in_hook(0xa0, 1).value_or(0) & 1U),
                        "inactive PIC route must preserve IRR throughout parallel execution");
    for (unsigned id = 0; id < kProcessors; ++id) {
        const auto expected = std::uint64_t(words) * (words - 1) / 2 + (shared ? 0 : id * words);
        require(cpu.read64(kJobs + id * kJobBytes + 16) == expected,
                "Parallel RAM loop changed the guest sum");
    }
    std::cout << "SMP_RAM_PASS workers=" << board.worker_count()
              << " vcpus=" << kProcessors << " shared=" << shared << " masked_cascade=" << masked_cascade
              << " mixed_readers=" << allow_mixed_readers << " parallel_steps=" << parallel << '\n';
}

#if PRIME_HAS_C06_READY_WAKE_TESTS && defined(MUNDO_X_PC_STATE_RAM) && MUNDO_X_PC_STATE_RAM
void test_parallel_qram_linear_reads() {
    // The two load blocks branch to one another. Each block ends at a branch
    // to a different address, so the repeating-block path cannot claim it.
    constexpr std::uint8_t guest[] = {
        0xb8,1,0,0,0,0x0f,0xa2,0xc1,0xeb,0x18,0x89,0xdf,       // CPUID; get vCPU ID.
        0xc1,0xe7,5,0x81,0xc7,0,0x45,0,0,                      // EDI = jobs + id * 32.
        0x48,0x8b,0x37,0x8b,0x4f,8,0x31,0xc0,                  // Load address/count and clear sum.
        0x48,0x8b,0x16,0x48,0x01,0xd0,0xeb,2,0x0f,0x0b,        // Sum first word; JMP over UD2.
        0x48,0x8b,0x56,8,0x48,0x01,0xd0,0x83,0xe9,1,0x75,0xea, // Sum second word; SUB ECX,1; JNZ.
        0x83,0x3c,0x25,0,0x44,0,0,0,0x75,0x15,                 // After the measured pass, finish.
        0xc7,0x47,0x18,1,0,0,0,                                // Mark warm.
        0xf3,0x90,0x83,0x3c,0x25,0,0x44,0,0,0,0x74,0xf4,        // PAUSE while waiting for start.
        0xeb,0xc3,                                             // Repeat with the warmed code cache.
        0x48,0x89,0x47,0x10,0xc7,0x47,0x18,2,0,0,0,0xfa,0xf4,  // Publish sum and halt.
    };
    constexpr unsigned processors = 2, warm_rounds = 2048, measured_rounds = 16384, budget = 512;
    PcMachine pc(4U << 20);
    auto& cpu = pc.cpu;
    cpu.memory.configure_qram_packed();
    pc.boot_long_mode_demo();
    pc.run(4000);
    require(cpu.is_long_mode() && cpu.halted && !cpu.fault && cpu.cr3 == 0x1000,
            "BSP must provide the AP's long-mode page tables");
    PcMotherboardC06 board(pc, nullptr, {}, 0, {}, nullptr, {processors, 1});
    pc.enable_boot_acceleration();
    cpu.enable_page_translation_cache();
    cpu.enable_ether_arm64_blocks();
    install_long_mode_smp_guest(cpu, guest, sizeof(guest));
    std::array<std::uint64_t, processors> sums{};
    for (unsigned id = 0; id < processors; ++id) {
        constexpr auto page_bytes = cosmic_pc::SparseRam::kPageSize;
        const auto address = 0x20000 + id * page_bytes;
        std::array<std::uint8_t, page_bytes> data{};
        std::uint32_t seed = id + 1;
        for (auto& byte : data) {
            seed ^= seed << 13;
            seed ^= seed >> 17;
            seed ^= seed << 5;
            byte = static_cast<std::uint8_t>(seed);
        }
        cpu.memory.write_block(address, data.data(), data.size());
        require(cpu.memory.resident_ram_span(address, 16), "QRAM read fixture must be dense and resident");
        sums[id] = measured_rounds * (cpu.read64(address) + cpu.read64(address + 8));
        const auto job = kJobs + id * kJobBytes;
        cpu.write64(job, address);
        cpu.write32(job + 8, warm_rounds);
        cpu.write32(job + 24, 0);
    }
    start_long_mode_smp_guest(cpu);
    const auto run_until = [&](unsigned phase) {
        for (unsigned turn = 0; turn < 512; ++turn) {
            if (cpu.read32(kJobs + 24) == phase && cpu.read32(kJobs + kJobBytes + 24) == phase) return;
            const auto before = board.total_processor_steps();
            board.run(budget);
            if (const auto* fault = board.faulted_cpu()) throw std::runtime_error(fault->fault->describe());
            require(!cpu.fault && pc.host_error.empty(), "QRAM linear read guest faulted");
            require(board.total_processor_steps() - before <= budget, "QRAM dispatch exceeded the guest budget");
        }
        throw std::runtime_error("QRAM linear read guest missed phase " + std::to_string(phase));
    };
    run_until(1);
    require(board.processors_started() == processors, "Both QRAM readers must reach the warm-up barrier");
    board.enable_threaded_smp(processors);
    const auto before = board.parallel_resident_ram_stats();
    for (unsigned id = 0; id < processors; ++id) cpu.write32(kJobs + id * kJobBytes + 8, measured_rounds);
    cpu.write32(kStartFlag, 1);
    run_until(2);
    const auto after = board.parallel_resident_ram_stats();
    const auto steps = after.steps - before.steps;
    const auto reads = after.reads - before.reads;
    const auto batches = after.batches - before.batches;
    if (Cpu::ether_arm64_host()) {
        const auto attempts = after.attempts - before.attempts;
        require(batches && reads >= 2 * batches && steps >= reads &&
                    steps <= 64 * processors * attempts &&
                    after.reads_by_processor[0] > before.reads_by_processor[0] &&
                    after.reads_by_processor[1] > before.reads_by_processor[1],
                "Both readers must share a bounded resident ARM64 batch");
    }
    for (unsigned id = 0; id < processors; ++id)
        require(cpu.read64(kJobs + id * kJobBytes + 16) == sums[id], "Parallel QRAM read changed the guest sum");
    std::cout << "SMP_QRAM_LINEAR_READ_PASS steps=" << steps << " reads=" << reads << " batches=" << batches << '\n';
}
#endif

void check_cpu_clock(PcMotherboardC06::CpuClock profile, unsigned ratio) {
    PcMachine pc(4U << 20);
    pc.boot_demo();
    PcMotherboardC06 board(pc, nullptr, {}, 0, {}, nullptr, {8, 2}, false, {}, profile);
    auto& cpu = pc.cpu;
    cpu.reset(0, 0x7200);
    const std::uint8_t loop[]{0x43,0xeb,0xfd}; // INC BX; JMP back to INC
    cpu.memory.write_block(0x7200, loop, sizeof(loop));
    const unsigned work = 512 * ratio;
    board.run(1);
    board.run(work - 1);
    require(board.evidence().ticks == 512 && board.total_processor_steps() == work &&
            cpu.regs[Cpu::EBX] == work / 2, "CPU work per peripheral tick");
    const auto read_tsc = [&] {
        cpu.eip = 0x7300;
        cpu.write16(0x7300, 0x310f);
        require(cpu.step() == cosmic_pc::StepResult::Executed, "Guest RDTSC");
        return (cpu.regs[Cpu::EDX] << 32) | cpu.regs[Cpu::EAX];
    };
    const auto firmware_rate = std::uint64_t(PcMachine::kVirtualCyclesPerSecond) * ratio;
    const auto hz = profile == PcMotherboardC06::CpuClock::Experimental4_5THz
        ? 4'500'000'000'000ULL : firmware_rate * Cpu::kTscTicksPerCycle;
    const auto firmware_tsc = [&](std::uint64_t steps) {
        return (steps * (hz / Cpu::kTscTicksPerCycle) / firmware_rate) * Cpu::kTscTicksPerCycle;
    };
    require(read_tsc() == firmware_tsc(work), "Firmware timestamp");
    // Mix the batch and scalar paths across a device edge, then switch clock
    // sources with a partial device tick still pending.
    const auto ticks = board.evidence().ticks;
    pc.device_batch_advance_hook(3 * ratio - 1);
    require(board.evidence().ticks == ticks + 2, "A partial device tick must not fire early");
    board.advance_one();
    require(board.evidence().ticks == ticks + 3, "The scalar step must consume the batch remainder");
    if (ratio > 1) board.advance_one();
    const auto before = read_tsc();
    const auto cycles = std::uint64_t(work) + 3 * ratio + (ratio > 1 ? 1 : 0);
    require(before == firmware_tsc(cycles), "Batched firmware timestamp");
    const auto ram_before = board.ram_clock_cycles();
    require(ram_before == cycles * 4'500'000'000'000ULL / firmware_rate,
            "Firmware RAM clock must retain a partial peripheral tick across batches");
    const auto origin = PcMachine::RunClock::time_point{};
    unsigned samples = 0;
    board.enable_active_clock([&] {
        return origin + std::chrono::milliseconds(samples++ ? 1000 : 0);
    });
    cpu.eip = 0x7200;
    board.run(64);
    require(board.active_clock_ticks() == PcMachine::kVirtualCyclesPerSecond &&
            read_tsc() - before == hz && board.guest_tsc_hz() == hz,
            "A guest second must preserve the ACPI oscillator and the requested TSC rate");
    require(board.ram_clock_cycles() - ram_before == 4'500'000'000'000ULL,
            "One active second must give 4.5 trillion RAM cycles in every CPU profile");
    std::cout << "PRIME_CPU_CLOCK_PASS guest_tsc_hz=" << hz << " peripheral_ticks=512 retired=" << work << '\n';
}

void check_all_smp_timestamps() {
    PcMachine pc(4U << 20);
    pc.boot_demo();
    PcMotherboardC06 board(pc, nullptr, {}, 0, {}, nullptr, {8,2}, true, {},
                           PcMotherboardC06::CpuClock::Twentyfold);
    board.enable_threaded_smp(8);
    auto& cpu = pc.cpu;
    cpu.reset(0,0x7200);
    cpu.a20_enabled = true;
    const std::uint8_t guest[]{
        0x66,0xb8,0x0b,0,0,0, 0x66,0x31,0xc9, 0x0f,0xa2, // CPUID: EDX = APIC ID
        0x89,0xd7,0xc1,0xe7,3,                         // DI = APIC ID * 8
        0x80,0x3e,0,0x44,0, 0x74,0xf9,                  // wait for the common sample gate
        0x0f,0x31,                                     // RDTSC
        0x66,0x89,0x85,0,0x36, 0x66,0x89,0x95,4,0x36, // store both halves
        0xeb,0xfe};
    cpu.memory.write_block(0x7200, guest, sizeof(guest));
    cpu.memory.write_block(kStartupVector << 12, guest, sizeof(guest));
    bool sampling = false;
    unsigned samples = 0;
    board.enable_active_clock([&] {
        const bool advanced = sampling && ++samples >= 2;
        return PcMachine::RunClock::time_point{} + std::chrono::seconds(advanced ? 1 : 0);
    });
    cpu.write32(kLapic + 0x300, 0x000cc500);
    cpu.write32(kLapic + 0x300, 0x000c8500);
    cpu.write32(kLapic + 0x300, 0x000c0600 | kStartupVector);
    board.run(8192);
    require(board.processors_started() == kProcessors, "All vCPUs must start");
    cpu.write8(kStartFlag, 1);
    sampling = true;
    board.run(8192);
    for (unsigned id = 0; id < kProcessors; ++id)
        require(cpu.read64(0x3600 + id * 8) == 4'581'817'600ULL,
                "64-bit timestamp on vCPU " + std::to_string(id));
    require(board.active_clock_ticks() == PcMachine::kVirtualCyclesPerSecond, "Peripheral oscillator rate");
    std::cout << "PRIME_SMP_TSC_PASS vcpus=" << kProcessors << " guest_hz=" << board.guest_tsc_hz() << '\n';
}

void check_protected32_timestamps(PcMotherboardC06::CpuClock profile, std::uint64_t expected_hz) {
    PcMachine pc(4U << 20);
    pc.boot_demo();
    PcMotherboardC06 board(pc, nullptr, {}, 0, {}, nullptr, {8,2}, true, {}, profile);
    board.enable_threaded_smp(8);
    auto& cpu = pc.cpu;
    cpu.reset(0,0x7200);
    cpu.a20_enabled = true;
    constexpr std::uint8_t wait_for_aps[]{0x80,0x3e,0x01,0x44,0, 0x74,0xf9};
    cpu.memory.write_block(0x7200,wait_for_aps,sizeof(wait_for_aps));
    install_protected32_entry(cpu, 0x7200 + sizeof(wait_for_aps));
    install_protected32_entry(cpu, kStartupVector << 12);
    constexpr std::uint8_t guest[]{
        0x66,0xb8,0x10,0, 0x8e,0xd8,                      // Load flat DS.
        0xb8,0x0b,0,0,0, 0x31,0xc9, 0x0f,0xa2,            // CPUID.0B.0: EDX = APIC ID.
        0x89,0xd7, 0xc1,0xe7,4,                          // EDI = APIC ID * 16.
        0x0f,0x31, 0x89,0x87,0,0x36,0,0, 0x89,0x97,4,0x36,0,0,
        0x80,0x3d,0,0x44,0,0,0, 0x74,0xf7,               // Wait for the second sample.
        0x0f,0x31, 0x89,0x87,8,0x36,0,0, 0x89,0x97,12,0x36,0,0,
        0xeb,0xfe};
    cpu.memory.write_block(0x9020,guest,sizeof(guest));

    PcMachine::RunClock::time_point now{};
    bool measure = false;
    unsigned samples = 0;
    board.enable_active_clock([&] {
        if (measure && ++samples == 2) now += std::chrono::seconds(1);
        return now;
    }, PcMotherboardC06::ClockStart::Guest32Or64);
    cpu.write32(kLapic + 0x300,0x000cc500);
    cpu.write32(kLapic + 0x300,0x000c8500);
    cpu.write32(kLapic + 0x300,0x000c0600 | kStartupVector);
    board.run(8192);
    require(board.processors_started() == kProcessors && cpu.is_real_mode() && board.active_clock_enabled(),
            "A 32-bit AP must start the clock while the BSP is still in real mode");
    cpu.write8(kStartFlag + 1,1);
    board.run(8192);
    require(std::string(cpu.mode_name()) == "protected32", "BSP must join the 32-bit guest");

    now += std::chrono::seconds(10);  // Time between run calls is excluded.
    cpu.write8(kStartFlag,1);
    measure = true;
    board.run(8192);
    const auto initial = cpu.read64(0x3600);
    for (unsigned id = 0; id < kProcessors; ++id) {
        const auto record = 0x3600 + id * 16;
        require(cpu.read64(record) == initial && cpu.read64(record + 8) - initial == expected_hz,
                "Protected32 RDTSC delta on vCPU " + std::to_string(id));
    }
    require(board.active_clock_elapsed_ns() == 1'000'000'000 && board.guest_tsc_hz() == expected_hz &&
            board.active_clock_ticks() == PcMachine::kVirtualCyclesPerSecond, "Shared active second");
    std::cout << "PRIME_PROTECTED32_TSC_PASS vcpus=" << kProcessors << " active_ns=" << board.active_clock_elapsed_ns()
              << " rdtsc_delta=" << cpu.read64(0x3608) - initial << '\n';
}

void check_live_x64_clock_switch() {
    using namespace std::chrono;
    PcMachine pc(4U << 20);
    pc.boot_long_mode_demo();
    PcMotherboardC06 board(pc, nullptr, {}, 0, {}, nullptr, {8,2}, true, {},
                           PcMotherboardC06::CpuClock::Experimental4_5THz);
    PcMachine::RunClock::time_point now{};
    nanoseconds next_interval{};
    board.enable_active_clock([&] {
        const auto sample = now;
        now += next_interval;
        next_interval = nanoseconds::zero();
        return sample;
    }, PcMotherboardC06::ClockStart::Guest32Or64);
    board.run(8192);
    auto& cpu = pc.cpu;
    require(cpu.is_long_mode() && !cpu.fault && board.active_clock_enabled(), "Long64 clock guest boot");
    const std::uint8_t probe[]{0x0f,0x31,0xeb,0xfc};  // RDTSC; repeat.
    cpu.memory.write_block(0x7200, probe, sizeof(probe));
    cpu.halted = false;
    cpu.eip = 0x7200;
    const auto read_after = [&](nanoseconds active) {
        next_interval = active;
        board.run(64);
        require(!cpu.fault && cpu.is_long_mode(), "Long64 timestamp loop");
        return (cpu.regs[Cpu::EDX] << 32) | cpu.regs[Cpu::EAX];
    };
    const auto first = read_after(nanoseconds::zero());
    const auto ram_first = board.ram_clock_cycles();
    auto latest = first;
    for (unsigned i = 0; i < 16; ++i) latest = read_after(nanoseconds(1));
    require(latest - first == 72'000, "Accumulate fractional cycles before a peripheral tick");
    require(board.ram_clock_cycles() - ram_first == 72'000, "RAM clock advances below one peripheral tick");
    board.set_experimental_tsc(false);
    now += hours(1);  // Elapsed outside the VM.
    require(read_after(nanoseconds::zero()) == latest, "Switch down without a timestamp jump");
    const auto ram_resumed = board.ram_clock_cycles();
    require(ram_resumed == ram_first + 72'000, "A paused hour must not advance RAM time");
    const auto reference = read_after(seconds(1));
    require(reference - latest == 4'581'817'600ULL, "Reference rate in the same long64 session");
    require(board.ram_clock_cycles() - ram_resumed == 4'500'000'000'000ULL,
            "Changing the live TSC rate must leave the RAM oscillator independent");
    board.set_experimental_tsc(true);
    require(read_after(nanoseconds::zero()) == reference, "Switch up without a timestamp jump");
    const auto fast = read_after(seconds(1));
    require(fast - reference == 4'500'000'000'000ULL, "Long64 RDTSC at 4.5 THz");
    require(read_after(seconds(30)) - fast == 30 * 4'500'000'000'000ULL,
            "Long active sample must not overflow intermediate arithmetic");
    require(board.active_clock_ticks() == std::uint64_t(PcMachine::kVirtualCyclesPerSecond) * 32,
            "Only the TSC changes frequency");
    std::cout << "PRIME_LIVE_X64_TSC_PASS reference_hz=" << reference - latest
              << " experimental_hz=" << fast - reference << " clock_continuous=1\n";
}

// Complete identical arithmetic on all 16 vCPUs. Count only the loop body,
// excluding setup, BSP polling and virtual timer ticks from the reported rate.
void measure_smp_clock(PcMotherboardC06::CpuClock profile) {
    constexpr unsigned iterations = 4096, result_address = 0x3600;
    constexpr std::uint16_t checksum = (std::uint64_t(iterations) * (iterations + 1) / 2) & 0xffff;
    PcMachine pc(4U << 20);
    pc.boot_demo();
    PcMotherboardC06 board(pc, nullptr, {}, 0, {}, nullptr, {8, 2}, true, {}, profile);
    board.enable_threaded_smp(8);
    auto& cpu = pc.cpu;
    cpu.reset(0,0x7200);
    cpu.a20_enabled = true;
    const std::uint8_t code[]{
        0x66,0xb8,0x0b,0,0,0, 0x66,0x31,0xc9, 0x0f,0xa2, // CPUID gives this vCPU's APIC ID
        0x89,0xd6,0xd1,0xe6, 0xb9,0,0x10, 0x31,0xdb,   // SI = ID*2; CX = 4096; BX = 0
        0x01,0xcb,0xe2,0xfc,                             // ADD BX,CX; LOOP
        0x89,0x9c,0,0x36, 0xfa,0xf4                     // publish checksum; CLI; HLT
    };
    cpu.memory.write_block(0x8000,code,sizeof(code));
    cpu.memory.write_block(0x7200,code,sizeof(code));
    cpu.write16(0x7200 + sizeof(code) - 2,0xfeeb); // BSP continues until all APs publish.
    cpu.write32(kLapic+0x300,0x000cc500);
    cpu.write32(kLapic+0x300,0x000c8500);
    cpu.write32(kLapic+0x300,0x000c0600 | kStartupVector);
    const auto start = PcMachine::RunClock::now();
    for (unsigned turn = 0; turn < 96; ++turn) {
        board.run(8192);
        bool complete = true;
        for (unsigned id = 0; id < kProcessors; ++id)
            complete &= cpu.read16(result_address+id*2) == checksum;
        if (complete) {
            const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(PcMachine::RunClock::now()-start).count();
            const auto work = std::uint64_t(kProcessors)*iterations*2;
            require(!board.faulted_cpu() && board.processors_started() == kProcessors, "All CPU checksums");
            std::cout << "PRIME_SMP_CLOCK_BENCH guest_tsc_hz=" << board.guest_tsc_hz()
                      << " vcpus=" << kProcessors << " useful_instructions=" << work
                      << " elapsed_ns=" << ns << " instructions_per_second=" << work*1000000000ULL/ns << '\n';
            return;
        }
    }
    throw std::runtime_error("The SMP CPU clock benchmark did not complete on every vCPU");
}
} // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string(argv[1]) == "--test-infinitecore-seeded") {
            for (const unsigned workers : {7U, 8U}) {
                test_sixteen_processors_seven_workers_guest_ipi(workers, false, true);
                test_sixteen_processors_seven_workers_guest_ipi(workers, true, true);
            }
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--test-infinitecore-matrix") {
            test_sixteen_processors_seven_workers_guest_ipi(1, true, false, true);
            for (const unsigned workers : {1U, 4U, 7U, 16U}) {
                test_sixteen_processors_seven_workers_guest_ipi(workers, false);
                test_sixteen_processors_seven_workers_guest_ipi(workers, true);
            }
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--test-sixteen-on-seven") {
            test_sixteen_processors_seven_workers_guest_ipi();
            return 0;
        }
#if PRIME_HAS_C06_READY_WAKE_TESTS
        if (argc == 2 && std::string(argv[1]) == "--test-tsc-deadline-smp") {
            for (const bool threaded : {false, true}) test_tsc_deadline_on_parked_cpus(threaded);
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--test-windows-cpuid-topology") {
            for (const bool threaded : {false, true}) test_windows_cpuid_topology(threaded);
            return 0;
        }
#endif
        if (argc == 2 && std::string(argv[1]) == "--test-qram-supervisor") {
            for (const bool threaded : {false, true}) test_secondary_interrupts(threaded, true);
            return 0;
        }
#if PRIME_HAS_C06_READY_WAKE_TESTS && defined(MUNDO_X_PC_STATE_RAM) && MUNDO_X_PC_STATE_RAM
        if (argc == 2 && std::string(argv[1]) == "--test-qram-linear-read") {
            test_parallel_qram_linear_reads();
            return 0;
        }
#endif
#if PRIME_HAS_R107_GRANTS
        if (argc == 2 && std::string(argv[1]) == "--measure-ram-views") {
            for (auto work : {RamWork::Independent, RamWork::Readers, RamWork::Counter}) measure_ram_views(work);
            return 0;
        }
#endif
        if (argc == 2 && std::string(argv[1]) == "--measure-irq-work") {
            measure_secondary_irq_work(SecondaryWork::Registers, false);
            measure_secondary_irq_work(SecondaryWork::Registers, true);
            measure_secondary_irq_work(SecondaryWork::Copy, true);
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--measure-ap-scan-grants") {
            for (const unsigned grant : {8192U, 0x7fffffffU}) {
                for (bool pending : {false, true}) measure_secondary_irq_work(SecondaryWork::Scan, pending, grant);
            }
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--measure-ap-scan") {
            measure_secondary_irq_work(SecondaryWork::Scan, false);
            measure_secondary_irq_work(SecondaryWork::Scan, true);
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--measure-idle-bsp") {
            measure_sleeping_bsp(false);
            measure_sleeping_bsp(true);
            return 0;
        }
#if PRIME_HAS_C06_READY_WAKE_TESTS
        if (argc == 2 && std::string(argv[1]) == "--test-ready-budget") {
            for (const bool threaded : {false, true})
                for (const unsigned active_aps : {1U, 2U}) test_ready_budget_with_parked_bsp(threaded, active_aps);
            test_serial_deadline_rotates_ready_cpus();
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--test-idle-irq-dispatch") {
            test_sleeping_ap_irq_dispatches();
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--test-parked-timer") {
            for (const bool threaded : {false, true})
                for (const unsigned parked_id : {0U, 2U}) test_parked_timer_wake(threaded, parked_id);
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--measure-parked-page-fill") {
            for (unsigned sample = 0; sample < 5; ++sample)
                for (const unsigned active_aps : {1U, 2U}) test_page_fill_with_parked_bsp(active_aps, true);
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--test-parked-timer-boundary") {
            for (const bool threaded : {false, true})
                for (const unsigned parked_id : {0U, 2U}) test_parked_timer_wake(threaded, parked_id, true);
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--test-parked-timer-transition") {
            for (const bool threaded : {false, true})
                for (const unsigned parked_id : {0U, 2U}) test_parked_timer_wake(threaded, parked_id, false, true);
            return 0;
        }
#endif
        using Profile = PcMotherboardC06::CpuClock;
        if (argc == 2 && std::string(argv[1]) == "--test-nmi-ipi") {
            for (const bool threaded : {false, true}) test_nmi_ipi(threaded);
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--measure-idle-aps") {
            test_bsp_irq_during_ap_rep();
            measure_sleeping_siblings(false);
            measure_sleeping_siblings(true);
            return 0;
        }
        test_bsp_irq_during_ap_rep();
        measure_sleeping_bsp(false);
        measure_sleeping_bsp(true);
        measure_sleeping_siblings(false);
        measure_sleeping_siblings(true);
#if PRIME_HAS_C06_READY_WAKE_TESTS
        for (const bool threaded : {false, true}) {
            for (const unsigned active_aps : {1U, 2U}) test_ready_budget_with_parked_bsp(threaded, active_aps);
            for (const unsigned parked_id : {0U, 2U}) {
                test_parked_timer_wake(threaded, parked_id);
                test_parked_timer_wake(threaded, parked_id, true);
                test_parked_timer_wake(threaded, parked_id, false, true);
            }
        }
        test_serial_deadline_rotates_ready_cpus();
        test_sleeping_ap_irq_dispatches();
        for (const unsigned active_aps : {1U, 2U}) test_page_fill_with_parked_bsp(active_aps);
        test_page_fill_with_parked_bsp(2, false, false);
        for (const bool threaded : {false, true}) test_tsc_deadline_on_parked_cpus(threaded);
#endif
        check_cpu_clock(Profile::Standard, 1);
        check_cpu_clock(Profile::Double, 2);
        check_cpu_clock(Profile::Twentyfold, 20);
        check_cpu_clock(Profile::Experimental4_5THz, 20);
        check_all_smp_timestamps();
        check_protected32_timestamps(Profile::Double, 458'181'760ULL);
        check_protected32_timestamps(Profile::Twentyfold, 4'581'817'600ULL);
        check_protected32_timestamps(Profile::Experimental4_5THz, 4'500'000'000'000ULL);
        check_live_x64_clock_switch();
        if (argc == 2 && std::string(argv[1]) == "--measure-cpu-clock") {
            for (unsigned trial = 0; trial < 4; ++trial) {
                measure_smp_clock(trial % 2 ? Profile::Twentyfold : Profile::Double);
                measure_smp_clock(trial % 2 ? Profile::Double : Profile::Twentyfold);
            }
            return 0;
        }
        test_eight_cores_sixteen_threads(false);
        measure_secondary_irq_work(SecondaryWork::Scan, true);
        test_eight_cores_sixteen_threads(true);
        test_eight_cores_sixteen_threads(true, 8);
        test_sixteen_processors_seven_workers_guest_ipi();
#if PRIME_HAS_C06_READY_WAKE_TESTS
        for (const bool threaded : {false, true}) test_windows_cpuid_topology(threaded);
#endif
        test_secondary_interrupts(false);
        test_secondary_interrupts(true);
        test_nmi_ipi(false);
        test_nmi_ipi(true);
        test_ether_worker_block();
        test_secondary_streaming_stores(false);
        test_secondary_streaming_stores(true);
        test_signed_projection_with_smp_quantum(false);
        test_signed_projection_with_smp_quantum(true);
        test_secondary_interpreter_projection();
        test_mixed_parallel_and_shared_writes(2, true, true);
        test_mixed_parallel_and_shared_writes(0, true, true);
        test_mixed_parallel_and_shared_writes(2, false, true);
        test_mixed_parallel_and_shared_writes(0, true, false);
        for (unsigned writer : {0U, 2U}) {
            test_mixed_parallel_and_shared_writes(writer, true, true, MixedRun::Threaded);
            test_mixed_parallel_and_shared_writes(writer, true, true, MixedRun::Paired);
        }
        test_mixed_parallel_and_shared_writes(2, false, true, MixedRun::Paired);
        test_parallel_register_continuations(false, kProcessors);
        test_parallel_register_continuations(true, kProcessors);
        test_parallel_register_continuations(true, 8);
#if PRIME_HAS_R107_GRANTS
        for (auto work : {RamWork::Independent, RamWork::Readers, RamWork::Counter}) measure_ram_views(work);
#if PRIME_HAS_C06_READY_WAKE_TESTS
        test_secondary_scan_short_grant();
#endif
        test_multi_ap_scans();
        measure_secondary_irq_work(SecondaryWork::Scan, true, 8192, true);
#endif
        // Keep the original strict all-ready policy as an architectural control.
        // With mixed readers enabled, the data path must also meet its parallel bound.
        test_parallel_ram_vectors(false, kProcessors, false, false);
        test_parallel_ram_vectors(true, kProcessors, false, false);
        test_parallel_ram_vectors(false);
        test_parallel_ram_vectors(true);
        test_parallel_ram_vectors(true, 8);
        test_parallel_ram_vectors(true, 8, true);
#if PRIME_HAS_C06_READY_WAKE_TESTS && defined(MUNDO_X_PC_STATE_RAM) && MUNDO_X_PC_STATE_RAM
        test_parallel_qram_linear_reads();
#endif
        std::cout << "SMP_PASS cores=8 logical_processors=16 aps_executed=15 atomic_shared_ram=1\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
