// The guest work clock (PcMotherboardC06::enable_work_clock).
//
// contract: one CPU and a scripted host clock. Guest time is paid for with
// retired steps, never exceeds host time, follows the host while every
// processor is halted, and is released if a runnable processor retires nothing.
//
// broadcast: sixteen vCPUs, an HPET clock on the boot CPU and a clock IPI to
// the other fifteen, with the per-interrupt step costs measured in the v81
// Windows session, on a model host that retires one step every 427 ns
// (2.34 M steps/s, the v81 rate). This is a model of the host, not a boot.
#include "c06_motherboard.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>

using cosmic_pc::Cpu;
using cosmic_pc::PcMachine;
using reverse_windows::PcMotherboardC06;
using namespace std::chrono_literals;

namespace {
using Clock = PcMotherboardC06::Clock;
constexpr auto kLapic = PcMotherboardC06::kLocalApic;
constexpr std::uint8_t kStartupVector = 8;
constexpr unsigned kEntry = (kStartupVector << 12) + 0x100, kData = 0x30000;
constexpr std::uint8_t kGuest[] = {
#include "work_clock_guest.inc"
};

void require(bool condition, const std::string& problem) {
    if (!condition) throw std::runtime_error(problem);
}

void contract() {
    PcMachine pc(4U << 20);
    pc.boot_long_mode_demo();
    pc.run(4000);
    auto& cpu = pc.cpu;
    require(cpu.is_long_mode() && cpu.halted && !cpu.fault, "guest entry");
    PcMotherboardC06 board(pc);
    auto now = Clock::time_point{} + 1h;
    Clock::duration per_query{};
    board.enable_active_clock([&] {
        const auto observed = now;
        now += per_query;
        return observed;
    });
    constexpr std::uint8_t busy[] = {0x48, 0xff, 0xc0, 0xeb, 0xfb};  // inc rax; jmp -5
    constexpr std::uint8_t halt[] = {0xfa, 0xf4};                    // cli; hlt
    cpu.memory.write_block(0x9000, busy, sizeof(busy));
    cpu.memory.write_block(0x9100, halt, sizeof(halt));
    const auto start = [&](unsigned ip) { cpu.eip = ip; cpu.eflags = 2; cpu.halted = false; };
    const auto elapsed = [&] { return board.active_clock_elapsed_ns(); };

    // Disabled: host time is guest time, as before.
    start(0x9000);
    per_query = 1ms;
    auto before = elapsed();
    auto host_before = now;
    board.run(256);
    const auto host_ns = [&] {
        return std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(now - host_before).count());
    };
    // Every query but the one that starts the sample becomes guest time.
    require(elapsed() - before == host_ns() - 1'000'000 && board.work_clock_stats().host_ns == 0,
            "a disabled work clock changed the active clock");

    bool rejected = false;
    try { board.enable_work_clock(1'000'000); } catch (const std::invalid_argument&) { rejected = true; }
    require(rejected && !board.work_clock_steps_per_second(), "a rate below one board tick per step was accepted");

    // A slow host: far more host time than work. Guest time is exactly the work.
    board.enable_work_clock(4'000'000);  // 250 ns of guest time per step
    before = elapsed();
    auto steps_before = board.total_processor_steps();
    board.run(1000);
    auto steps = board.total_processor_steps() - steps_before;
    auto stats = board.work_clock_stats();
    require(steps == 1000 && elapsed() - before == steps * 250 && stats.granted_ns == steps * 250 &&
            stats.withheld_ns == stats.host_ns - stats.granted_ns && stats.idle_ns == 0 && stats.steps == steps,
            "guest time under a slow host is not the retired work: " + std::to_string(elapsed() - before));

    // Every processor halted: nothing to wait for, host time passes through.
    start(0x9100);
    board.run(2);
    require(cpu.halted, "halt fixture");
    before = elapsed();
    const auto idle_before = board.work_clock_stats();
    host_before = now;
    board.run(64);
    stats = board.work_clock_stats();
    require(elapsed() - before == host_ns() - 1'000'000 && stats.idle_ns - idle_before.idle_ns == elapsed() - before &&
            stats.withheld_ns == idle_before.withheld_ns,
            "host time did not pass through while every processor was halted");

    // A fast host: more work than host time. Guest time never runs ahead of the host.
    board.enable_work_clock(PcMotherboardC06::kMinWorkClockStepsPerSecond);
    start(0x9000);
    per_query = 1ns;
    before = elapsed();
    const auto fast_before = board.work_clock_stats();
    host_before = now;
    board.run(60'000);
    stats = board.work_clock_stats();
    require(elapsed() - before == host_ns() - 1 && stats.withheld_ns == fast_before.withheld_ns &&
            stats.discarded_credit_ns > 0 && board.work_clock_credit_ns() <= PcMotherboardC06::kWorkClockBankNs,
            "guest time ran ahead of host time, or surplus credit was kept without bound");

    // A runnable processor that retires nothing for 50 ms of host time is not working.
    board.enable_work_clock(4'000'000);
    per_query = 30ms;
    before = elapsed();
    const auto stall_before = board.work_clock_stats();
    board.run(0);
    require(elapsed() == before && board.work_clock_stats().stall_releases == stall_before.stall_releases,
            "30 ms without work was released as guest time");
    board.run(0);
    stats = board.work_clock_stats();
    require(elapsed() - before == 30'000'000 && stats.stall_releases == stall_before.stall_releases + 1 &&
            stats.stall_ns - stall_before.stall_ns == 30'000'000,
            "a stalled runnable processor froze guest time");
    require(stats.host_ns == stats.granted_ns + stats.withheld_ns + stats.idle_ns + stats.stall_ns,
            "host time is not fully accounted for");

    // The turn is a setting with bounds. It applies only while the clock is armed.
    require(board.work_clock_turn_steps() == 512, "the default turn is not 512 steps");
    board.set_work_clock_turn_steps(2048);
    require(board.work_clock_turn_steps() == 2048, "a 2048-step turn was not applied");
    for (const unsigned outside : {0U, 31U, 4097U}) {
        rejected = false;
        try { board.set_work_clock_turn_steps(outside); } catch (const std::invalid_argument&) { rejected = true; }
        require(rejected && board.work_clock_turn_steps() == 2048, "a turn outside 32 to 4096 steps was accepted");
    }
    board.set_work_clock_turn_steps(512);

    pc.reset();
    require(!board.work_clock_steps_per_second() && board.work_clock_stats().host_ns == 0 &&
                board.work_clock_turn_steps() == 32,
            "a warm reset must return to host time and its 32-step turns until the next firmware handoff");
    std::cout << "PRIME_WORK_CLOCK_CONTRACT_PASS slow_host=1 idle=1 fast_host=1 stall=1 disabled=1 reset=1 turn=1\n";
}

void install_broadcast_guest(Cpu& cpu) {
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
    cpu.write64(0x5102, 0x5000);
    cpu.write16(0x5200, 256 * 16 - 1);
    cpu.write64(0x5202, 0x20000);
    cpu.memory.write_block(kStartupVector << 12, trampoline, sizeof(trampoline));
    cpu.memory.write_block(kEntry, kGuest, sizeof(kGuest));
    const auto gate = [&](unsigned vector, std::uint64_t handler) {
        const auto at = 0x20000 + vector * 16;
        cpu.write32(at, std::uint32_t(handler & 0xffff) | (0x18U << 16));
        cpu.write32(at + 4, 0x8e00U | std::uint32_t(handler & 0xffff0000U));
        cpu.write32(at + 8, std::uint32_t(handler >> 32));
        cpu.write32(at + 12, 0);
    };
    gate(0xd1, kEntry + 0x100);
    gate(0xd2, kEntry + 0x180);
    // The I/O APIC and the HPET share one 2 MiB page; the local APIC has the next.
    cpu.write64(0x2000 + 3 * 8, 0x6003);
    cpu.write64(0x6000 + ((0xfec00000ULL >> 21) & 511) * 8, 0xfec00000ULL | 0x83);
    cpu.write64(0x6000 + ((kLapic >> 21) & 511) * 8, kLapic | 0x83);
    cpu.write32(kData + 0x100, 156250);  // HPET period: 15.625 ms in 100 ns units
    cpu.write32(kData + 0x108, 2900);    // Clock owner after each wake: 5800 steps
    cpu.write32(kData + 0x110, 1150);    // Idle processor after each wake: 2300 steps
    cpu.write32(kData + 0x120, 1325);    // Vector 0xd1, entry to EOI: 2650 steps (v81: 2651)
    cpu.write32(kData + 0x128, 250);     // Vector 0xd2, entry to EOI: 506 steps (v81: 511)
}

struct Broadcast {
    double host_s = 0, guest_s = 0, worker_share = 0, ticks_per_host_s = 0, ticks_per_guest_s = 0;
    double ipis_per_1e9_steps = 0, halted = 0;
    std::uint64_t steps_per_host_s = 0, work_per_host_s = 0;
    PcMotherboardC06::WorkClockStats clock{};
};

// threaded: the same guest on the real host clock with four worker threads.
Broadcast broadcast(std::uint64_t rate, unsigned worker_mask, double seconds, bool threaded = false) {
    constexpr unsigned processors = 16;
    constexpr std::uint64_t ns_per_step = 427, ns_per_query = 200;
    PcMachine pc(4U << 20);
    pc.boot_long_mode_demo();
    pc.run(4000);
    auto& cpu = pc.cpu;
    require(cpu.is_long_mode() && cpu.halted && !cpu.fault, "guest entry");
    PcMotherboardC06 board(pc, nullptr, {}, 0, {}, nullptr, {8, 2}, true, {},
                           PcMotherboardC06::CpuClock::Prime6_5GHz);
    pc.enable_boot_acceleration();
    cpu.enable_page_translation_cache();
    // The model host: constant cost per retired step, plus a fixed cost for
    // every look at the clock so that a fully halted machine still sees time pass.
    std::uint64_t queries = 0;
    const auto wall_start = std::chrono::steady_clock::now();
    const auto host_ns = [&]() -> std::uint64_t {
        if (threaded)
            return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - wall_start).count();
        return ns_per_step * board.total_processor_steps() + ns_per_query * queries;
    };
    if (threaded) {
        board.enable_threaded_smp(4);
        board.enable_active_clock();
    } else {
        board.enable_active_clock([&] {
            ++queries;
            return Clock::time_point{} + 1h + std::chrono::nanoseconds(host_ns());
        });
    }
    const auto run_slice = [&] {
        if (threaded) board.run(UINT32_MAX, std::chrono::steady_clock::now() + 8ms);
        else board.run(4096);
    };
    board.enable_post_firmware_clock_pacing();  // As the session does at ExitBootServices.
    install_broadcast_guest(cpu);
    cpu.write32(kData + 0x118, worker_mask);
    cpu.write32(kLapic + 0xf0, 0x1ff);
    cpu.eip = kEntry;
    cpu.eflags = 2;
    cpu.halted = false;
    for (unsigned id = 1; id < processors; ++id) {
        cpu.write32(kLapic + 0x310, id << 24);
        cpu.write32(kLapic + 0x300, 0xc500);
        cpu.write32(kLapic + 0x300, 0x8500);
        cpu.write32(kLapic + 0x300, 0x0600 | kStartupVector);
    }
    const auto run_until = [&](std::uint64_t until_ns) {
        while (host_ns() < until_ns) {
            require(!cpu.fault && !board.faulted_cpu(), "guest fault");
            run_slice();
        }
    };
    run_until(1'000'000'000);
    require(cpu.read64(kData + 8) == processors, "not every processor reached long mode");
    board.enable_work_clock(rate);
    run_until(3'000'000'000);

    struct Sample { std::uint64_t host, guest, steps, worker_steps, work, d1, d2; };
    const auto sample = [&] {
        Sample s{host_ns(), board.active_clock_elapsed_ns(), board.total_processor_steps(), 0, 0,
                 board.lapic_vector_stats()[0xd1].deliveries, board.lapic_vector_stats()[0xd2].deliveries};
        for (unsigned id = 0; id < processors; ++id) {
            s.work += cpu.read64(kData + 0x200 + 8 * id);
            if (worker_mask & (1U << id)) s.worker_steps += board.processor_steps(id);
        }
        return s;
    };
    const auto clock_before = board.work_clock_stats();
    const auto a = sample();
    std::uint64_t observations = 0, halted = 0;
    const auto end = a.host + std::uint64_t(seconds * 1e9);
    while (host_ns() < end) {
        require(!cpu.fault && !board.faulted_cpu(), "guest fault");
        run_slice();
        ++observations;
        for (unsigned id = 0; id < processors; ++id) halted += !std::strcmp(board.processor_state(id), "halted");
    }
    const auto b = sample();
    Broadcast r;
    r.host_s = (b.host - a.host) / 1e9;
    r.guest_s = (b.guest - a.guest) / 1e9;
    const auto steps = b.steps - a.steps;
    r.steps_per_host_s = std::uint64_t(steps / r.host_s);
    r.work_per_host_s = std::uint64_t((b.work - a.work) / r.host_s);
    r.worker_share = double(b.worker_steps - a.worker_steps) / steps;
    r.ticks_per_host_s = (b.d1 - a.d1) / r.host_s;
    r.ticks_per_guest_s = r.guest_s ? (b.d1 - a.d1) / r.guest_s : 0;
    r.ipis_per_1e9_steps = (b.d2 - a.d2) * 1e9 / steps;
    r.halted = double(halted) / (observations * processors);
    r.clock = board.work_clock_stats();
    r.clock.host_ns -= clock_before.host_ns;
    r.clock.granted_ns -= clock_before.granted_ns;
    r.clock.withheld_ns -= clock_before.withheld_ns;
    r.clock.idle_ns -= clock_before.idle_ns;
    std::cout << "{\"threaded\":" << (threaded ? "true" : "false") << ",\"turn_steps\":" << board.work_clock_turn_steps()
              << ",\"work_clock_steps_per_second\":" << rate << ",\"worker_mask\":" << worker_mask
              << ",\"host_s\":" << r.host_s << ",\"guest_s\":" << r.guest_s
              << ",\"steps_per_host_s\":" << r.steps_per_host_s
              << ",\"work_iterations_per_host_s\":" << r.work_per_host_s
              << ",\"worker_step_share\":" << r.worker_share
              << ",\"clock_interrupts_per_host_s\":" << r.ticks_per_host_s
              << ",\"clock_interrupts_per_guest_s\":" << r.ticks_per_guest_s
              << ",\"clock_ipis_per_1e9_steps\":" << r.ipis_per_1e9_steps
              << ",\"halted_fraction\":" << r.halted
              << ",\"granted_ns\":" << r.clock.granted_ns << ",\"withheld_ns\":" << r.clock.withheld_ns
              << ",\"idle_ns\":" << r.clock.idle_ns << ",\"stall_releases\":" << r.clock.stall_releases << "}\n";
    return r;
}

void clock_broadcast(std::uint64_t rate, double seconds) {
    // One busy processor (CPU 1) and fifteen that only take clock interrupts.
    const auto host = broadcast(0, 2, seconds);
    require(host.clock.host_ns == 0, "the host-clock run used the work clock");
    // The regime measured in v81 (42.8 clock interrupts and 613 clock IPIs per
    // host second at 2.34 M steps/s): the guest asks for 64 interrupts per
    // second and the processors cannot retire them in real time.
    require(host.ticks_per_host_s < 55 && host.worker_share < 0.30,
            "the host-clock model no longer reproduces the saturated clock of the v81 session");

    const auto work = broadcast(rate, 2, seconds);
    require(work.clock.stall_releases == 0 && work.clock.withheld_ns > 0 && work.clock.idle_ns == 0,
            "a busy guest should dilate time without stalls or idle passes");
    // A ten-second window holds about 42 guest clock periods at 32 M steps/s.
    require(work.ticks_per_guest_s > 56 && work.ticks_per_guest_s < 72,
            "the guest no longer receives its 64 Hz clock in guest time: " + std::to_string(work.ticks_per_guest_s));
    require(work.guest_s <= work.host_s, "guest time ran ahead of host time");
    if (rate >= 32'000'000)
        require(work.worker_share > 0.85 && work.work_per_host_s > 4 * host.work_per_host_s &&
                work.ipis_per_1e9_steps * 5 < host.ipis_per_1e9_steps,
                "the work clock did not return the step budget to the busy processor");

    // Nobody works: time must keep flowing, at the host's pace while all sleep.
    const auto idle = broadcast(rate, 0, seconds);
    require(idle.clock.idle_ns > 0 && idle.guest_s > 0 && idle.guest_s <= idle.host_s &&
            idle.ticks_per_guest_s > 56 && idle.ticks_per_guest_s < 72,
            "an idle guest lost its clock under the work clock");
    std::cout << "PRIME_WORK_CLOCK_BROADCAST_PASS model_ns_per_step=427 rate=" << rate
              << " work_ratio=" << double(work.work_per_host_s) / host.work_per_host_s
              << " host_clock_share=" << host.worker_share << " work_clock_share=" << work.worker_share << "\n";
}

// Real host clock and worker threads: the path the phone runs. Timing here is
// the host's, so this only checks that the guest keeps its clock and that the
// busy processor keeps the step budget with 512-step turns.
void threaded_broadcast(std::uint64_t rate, double seconds) {
    const auto work = broadcast(rate, 2, seconds, true);
    require(work.clock.withheld_ns + work.clock.granted_ns > 0 && work.guest_s > 0 && work.guest_s <= work.host_s * 1.001,
            "the threaded guest lost its clock or ran ahead of the host");
    require(work.ticks_per_guest_s > 50 && work.ticks_per_guest_s < 80,
            "threaded: the guest no longer receives its clock in guest time: " + std::to_string(work.ticks_per_guest_s));
    require(work.worker_share > 0.7, "threaded: the busy processor lost the step budget");
    std::cout << "PRIME_WORK_CLOCK_THREADED_PASS rate=" << rate << " steps_per_host_s=" << work.steps_per_host_s
              << " work_clock_share=" << work.worker_share << "\n";
}
}  // namespace

int main(int argc, char** argv) {
    try {
        const std::string mode = argc > 1 ? argv[1] : "--contract";
        if (mode == "--contract") contract();
        else if (mode == "--broadcast")
            clock_broadcast(argc > 2 ? std::stoull(argv[2]) : 32'000'000, argc > 3 ? std::stod(argv[3]) : 10);
        else if (mode == "--threaded")
            threaded_broadcast(argc > 2 ? std::stoull(argv[2]) : 32'000'000, argc > 3 ? std::stod(argv[3]) : 4);
        else throw std::invalid_argument("work_clock_test [--contract | --broadcast | --threaded] [steps_per_second [seconds]]");
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
