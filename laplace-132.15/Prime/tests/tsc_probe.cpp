#include "c06_motherboard.hpp"

#include <chrono>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

using cosmic_pc::Cpu;
using cosmic_pc::PcMachine;
using reverse_windows::PcMotherboardC06;
using Clock = PcMachine::RunClock;
using namespace std::chrono;

namespace {
unsigned checks = 0;
std::ofstream raw_log;
unsigned raw_index = 0;
void require(bool ok, const std::string& why) {
  ++checks;
  if (!ok) throw std::runtime_error(why);
}
constexpr auto kLapic = PcMotherboardC06::kLocalApic;
#include "deadline_regression.inc"

constexpr std::uint64_t kHz = 6'500'000'000ULL;
constexpr std::uint64_t kCyclesHz = kHz / Cpu::kTscTicksPerCycle;
constexpr std::uint64_t kSecond = 1'000'000'000ULL;
constexpr std::uint64_t kProbe = 0x7300, kLoop = 0x7200;
std::uint64_t timestamp(const Cpu& cpu) {
  return (std::uint64_t(std::uint32_t(cpu.regs[Cpu::EDX])) << 32) |
      std::uint32_t(cpu.regs[Cpu::EAX]);
}
std::uint64_t expected_tsc(std::uint64_t ns) {
  return (static_cast<unsigned __int128>(ns) * kCyclesHz / kSecond) * 64;
}
std::uint64_t expected_ticks(std::uint64_t ns) {
  return static_cast<unsigned __int128>(ns) * PcMachine::kVirtualCyclesPerSecond / kSecond;
}

struct Observation {
  std::uint64_t wall_before = 0, wall_after = 0, active = 0, ticks = 0, tsc = 0, steps = 0;
  std::uint64_t shared_tsc = 0;
  std::uint32_t aux = 0;
};
struct Fixture {
  PcMachine pc{4U << 20};
  std::unique_ptr<PcMotherboardC06> board;
  Clock::time_point wall_origin = Clock::now();
  Observation observed;
  unsigned timestamp_hooks = 0;
  unsigned offset_epoch = 0;
  std::string fixture_name;
  std::string phase = "active";
  explicit Fixture(PcMotherboardC06::ClockSource source = {}, std::string name = "live")
      : fixture_name(std::move(name)) {
    pc.boot_long_mode_demo();
    pc.cpu.use_windows_x64_profile();
    board = std::make_unique<PcMotherboardC06>(pc, nullptr, reverse_windows::AtapiCdrom::Reader{},
        0, std::filesystem::path{}, nullptr, cosmic_pc::CpuTopology{1, 1}, false,
        std::shared_ptr<reverse_windows::SmpWorkers>{}, PcMotherboardC06::CpuClock::Prime6_5GHz);
    board->enable_active_clock(std::move(source));
    board->enable_tsc_deadline();
    board->run(8192);
    check_cpu();
    require(pc.cpu.is_long_mode(), "long64 fixture did not boot");
    pc.cpu.eflags = 2;
    pc.cpu.halted = false;
    const std::uint8_t loop[]{0xeb, 0xfe};
    pc.cpu.memory.write_block(kLoop, loop, sizeof(loop));
    const std::uint8_t probe[]{0x0f,0x31,0x0f,0x01,0xf9,0x0f,0x32,0x0f,0x30,0x0f,0xa2};
    pc.cpu.memory.write_block(kProbe, probe, sizeof(probe));
    auto prior = std::move(pc.cpu.before_timestamp_read_hook);
    pc.cpu.before_timestamp_read_hook = [this, prior = std::move(prior)] {
      const auto before = Clock::now();
      if (prior) prior();
      const auto after = Clock::now();
      observed.wall_before = duration_cast<nanoseconds>(before - wall_origin).count();
      observed.wall_after = duration_cast<nanoseconds>(after - wall_origin).count();
      observed.active = board->active_clock_elapsed_ns();
      observed.ticks = board->active_clock_ticks();
      observed.shared_tsc = pc.cpu.sampled_tsc();
      ++timestamp_hooks;
    };
  }
  void check_cpu() {
    if (const auto* cpu = board->faulted_cpu()) throw std::runtime_error(cpu->fault->describe());
    require(!pc.cpu.fault, "probe guest faulted");
  }
  void execute(std::uint64_t address, bool in_run = true) {
    pc.cpu.eip = address;
    pc.cpu.halted = false;
    const auto before = pc.cpu.instructions;
    if (in_run) board->run(1);
    else require(pc.cpu.step() == cosmic_pc::StepResult::Executed, "outside-run instruction failed");
    check_cpu();
    require(pc.cpu.instructions == before + 1, "probe must execute exactly one instruction");
  }
  Observation read(unsigned op, bool in_run = true) {
    if (op == 2) pc.cpu.regs[Cpu::ECX] = 0x10;
    const auto before = timestamp_hooks;
    execute(kProbe + (op == 0 ? 0 : op == 1 ? 2 : 5), in_run);
    require(timestamp_hooks == before + 1, "each timestamp instruction must synchronize once");
    observed.tsc = timestamp(pc.cpu);
    observed.aux = std::uint32_t(pc.cpu.regs[Cpu::ECX]);
    observed.steps = pc.cpu.instructions;
    require(observed.tsc == observed.shared_tsc, "architectural EDX:EAX differs from synchronized board counter");
    require(observed.ticks == expected_ticks(observed.active), "board oscillator differs from active ns");
    log(op == 0 ? "rdtsc" : op == 1 ? "rdtscp" : "rdmsr_ia32_tsc", true);
    return observed;
  }
  void log(const char* operation, bool has_result) {
    raw_log << raw_index++ << ',' << fixture_name << ',' << phase << ',' << operation << ','
      << pc.cpu.apic_id() << ',' << offset_epoch << ',' << observed.wall_before << ',' << observed.wall_after
      << ',' << observed.active << ',' << observed.ticks << ',' << observed.shared_tsc << ',';
    if (has_result) raw_log << observed.tsc;
    raw_log << ',' << (has_result ? observed.aux : 0) << '\n';
    raw_log.flush();
  }
  void write_msr(std::uint32_t number, std::uint64_t value) {
    pc.cpu.regs[Cpu::ECX] = number;
    pc.cpu.regs[Cpu::EAX] = std::uint32_t(value);
    pc.cpu.regs[Cpu::EDX] = value >> 32;
    execute(kProbe + 7);
    if (number == 0x10) {
      log("wrmsr_ia32_tsc_internal_read", false);
      ++offset_epoch;
    }
  }
  std::array<std::uint32_t, 4> cpuid(std::uint32_t leaf, std::uint32_t subleaf = 0) {
    pc.cpu.regs[Cpu::EAX] = leaf;
    pc.cpu.regs[Cpu::ECX] = subleaf;
    execute(kProbe + 9);
    return {std::uint32_t(pc.cpu.regs[Cpu::EAX]), std::uint32_t(pc.cpu.regs[Cpu::EBX]),
        std::uint32_t(pc.cpu.regs[Cpu::ECX]), std::uint32_t(pc.cpu.regs[Cpu::EDX])};
  }
  void idle_until(Clock::time_point until) {
    pc.cpu.eip = kLoop;
    pc.cpu.halted = false;
    while (Clock::now() < until) board->run(std::numeric_limits<unsigned>::max(), until);
    check_cpu();
  }
};

void deterministic() {
  Clock::time_point now{};
  nanoseconds advance{};
  Fixture f([&] {
    const auto sample = now;
    now += std::exchange(advance, nanoseconds{});
    return sample;
  }, "deterministic");
  const auto first = f.read(0);
  require(first.tsc == 0 && first.active == 0, "fixed fake clock must start at zero");
  std::uint64_t total_ns = 0;
  for (const auto ns : {1ULL, 1ULL, 3ULL, 7ULL, 17ULL, 31ULL, 1'000'003ULL, 999'999'937ULL,
                         59'000'000'000ULL}) {
    total_ns += ns;
    advance = nanoseconds(ns);
    const auto rdtsc = f.read(0), rdtscp = f.read(1), rdmsr = f.read(2);
    require(rdtsc.active == total_ns, "fake active interval lost");
    require(rdtsc.tsc == expected_tsc(total_ns), "fractional TSC remainder lost");
    require(rdtscp.tsc == rdtsc.tsc && rdmsr.tsc == rdtsc.tsc,
        "RDTSC/RDTSCP/RDMSR disagree with frozen active clock");
  }
  const auto before_pause = f.read(0);
  f.phase = "paused_outside_run";
  now += seconds(60);
  const auto after_pause = f.read(0);
  require(after_pause.tsc == before_pause.tsc && after_pause.active == before_pause.active,
      "outside-run elapsed time changed guest counter");
  f.phase = "active";
  const auto before_minute = f.read(0);
  advance = seconds(60);
  const auto after_minute = f.read(0);
  require(after_minute.tsc - before_minute.tsc == 390'000'000'000ULL,
      "60 active seconds must equal 390 billion TSC ticks");
  require(after_minute.ticks - before_minute.ticks == 214'772'700ULL,
      "60 active seconds must equal 214772700 peripheral ticks");
  const auto leaves = {0U, 1U, 0x15U, 0x16U, 0x80000001U, 0x80000007U};
  std::cout << "{\"kind\":\"cpuid\",\"leaves\":[";
  bool comma = false;
  for (const auto leaf : leaves) {
    const auto values = f.cpuid(leaf);
    if (comma) std::cout << ',';
    comma = true;
    std::cout << "{\"leaf\":" << leaf << ",\"eax\":" << values[0] << ",\"ebx\":" << values[1]
      << ",\"ecx\":" << values[2] << ",\"edx\":" << values[3] << '}';
    if (leaf == 1) require((values[3] & (1U << 4)) && (values[2] & (1U << 24)), "missing TSC/deadline CPUID");
    if (leaf == 0x80000001U) require(values[3] & (1U << 27), "missing RDTSCP CPUID");
  }
  std::cout << "]}\n";
  constexpr auto rebased = 0x12345678ffffffe0ULL;
  f.phase = "wrmsr_rebased";
  f.write_msr(0x10, rebased);
  f.write_msr(0xc0000103, 0xfedcba98);
  require(f.read(0).tsc == rebased && f.read(2).tsc == rebased, "WRMSR TSC did not preserve exact 64 bits");
  auto pair = f.read(1);
  require(pair.tsc == rebased && pair.aux == 0xfedcba98, "RDTSCP AUX mismatch");
  advance = seconds(1);
  require(f.read(0).tsc == rebased + kHz, "WRMSR offset changed active rate");
  std::cout << "{\"kind\":\"deterministic\",\"pass\":true,\"active_minute_tsc_delta\":390000000000,"
      "\"active_minute_board_ticks_delta\":214772700,\"paused_fake_seconds\":60,\"paused_tsc_delta\":0,"
      "\"fractional_samples\":9,\"long64\":true,\"wrmsr_offset_and_aux\":true}\n";
  test_tsc_deadline_on_parked_cpus(false);
  test_tsc_deadline_on_parked_cpus(true);
}

void live(unsigned duration_seconds, const std::string& path) {
  Fixture f;
  std::ofstream csv(path);
  require(csv.good(), "cannot open CSV log");
  csv << "index,phase,op,wall_before_ns,wall_after_ns,active_ns,board_ticks,tsc,steps,aux\n";
  unsigned index = 0;
  auto record = [&](const char* phase, unsigned op, bool in_run = true) {
    f.phase = phase;
    const auto o = f.read(op, in_run);
    require(o.tsc == expected_tsc(o.active), "live TSC differs from active time scaling");
    csv << index++ << ',' << phase << ',' << (op == 0 ? "rdtsc" : op == 1 ? "rdtscp" : "rdmsr_ia32_tsc")
        << ',' << o.wall_before << ',' << o.wall_after << ',' << o.active << ',' << o.ticks
        << ',' << o.tsc << ',' << o.steps << ',' << o.aux << '\n';
    csv.flush();
    return o;
  };
  const auto first = record("active", 0);
  record("active", 1); record("active", 2);
  const auto start = Clock::now();
  Observation last;
  for (unsigned second = 1; second <= duration_seconds; ++second) {
    f.idle_until(start + seconds(second));
    last = record("active", 0);
    record("active", 1); record("active", 2);
  }
  const auto active_delta = last.active - first.active;
  const auto wall_delta = last.wall_after - first.wall_after;
  const auto tsc_delta = last.tsc - first.tsc;
  const auto pause_tsc = f.pc.cpu.sampled_tsc();
  const auto pause_ns = f.board->active_clock_elapsed_ns();
  const auto pause_start = Clock::now();
  std::this_thread::sleep_for(seconds(5));
  const auto paused = record("paused_outside_run", 0, false);
  require(paused.tsc == pause_tsc && paused.active == pause_ns, "real pause must freeze guest TSC");
  const auto paused_wall = duration_cast<nanoseconds>(Clock::now() - pause_start).count();
  const auto resumed = record("resumed", 0);
  require(resumed.tsc >= paused.tsc, "resume moved TSC backwards");
  std::cout << std::setprecision(17)
      << "{\"kind\":\"live_summary\",\"pass\":true,\"requested_wall_seconds\":" << duration_seconds
      << ",\"rdtsc_first\":" << first.tsc << ",\"rdtsc_last\":" << last.tsc
      << ",\"tsc_delta\":" << tsc_delta << ",\"active_delta_ns\":" << active_delta
      << ",\"wall_delta_ns\":" << wall_delta << ",\"hz_per_active_second\":"
      << static_cast<double>(tsc_delta) * 1e9 / active_delta
      << ",\"hz_per_wall_second\":" << static_cast<double>(tsc_delta) * 1e9 / wall_delta
      << ",\"peripheral_ticks_delta\":" << last.ticks - first.ticks
      << ",\"pause_wall_ns\":" << paused_wall << ",\"pause_tsc_delta\":0,\"timestamp_rows\":" << index
      << ",\"host_arch\":\"x86_64\",\"emulated_guest_mode\":\"long64\",\"android_run\":false,"
      "\"windows_run\":false,\"arm64_jit_run\":false}\n";
}
} // namespace

int main(int argc, char** argv) {
  try {
    const unsigned seconds = argc > 1 ? std::stoul(argv[1]) : 60;
    const std::string path = argc > 2 ? argv[2] : "tsc-samples.csv";
    raw_log.open(path + ".all-reads.csv");
    require(raw_log.good(), "cannot open complete instruction log");
    raw_log << "index,fixture,phase,op,cpu_id,offset_epoch,wall_before_ns,wall_after_ns,active_ns,board_ticks,synchronized_tsc,edx_eax,aux\n";
    deterministic();
    if (seconds) live(seconds, path);
    std::cout << "{\"kind\":\"result\",\"pass\":true,\"checks\":" << checks << "}\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << "TSC_PROBE_FAIL " << e.what() << '\n';
    return 1;
  }
}
