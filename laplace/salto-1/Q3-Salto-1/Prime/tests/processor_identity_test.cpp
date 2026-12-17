// The identity the processor shows Windows: what each level promises, that
// every processor and the firmware carry the same one, and that the board
// keeps the two promises about time whatever a processor is doing.
#include "c06_motherboard.hpp"
#include "processor_identity.hpp"
#include "qssd_uefi_entry.hpp"

#include <array>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using cosmic_pc::Cpu;
using cosmic_pc::PcMachine;
using reverse_windows::PcMotherboardC06;
using reverse_windows::ProcessorIdentity;
unsigned checks = 0;
constexpr std::uint64_t lapic = 0xfee00000ULL;

void require(bool ok, const std::string& reason) {
  ++checks;
  if (!ok) throw std::runtime_error(reason);
}

void levels() {
  static_assert(ProcessorIdentity::kHighest == 4 && ProcessorIdentity::clamp(99) == 4);
  const auto classic = ProcessorIdentity::declared(ProcessorIdentity::kClassic);
  const Cpu::Declared nothing;
  require(classic.signature == nothing.signature && classic.signature == 0x0001067aU &&
          !classic.invariant_timestamp && !classic.apic_timer_always_running && !classic.fast_strings &&
          !classic.no_transient_leaks, "the classic level declares nothing: it is the processor of every earlier build");
  // Each level keeps the promises below it and adds exactly its own.
  unsigned promises_before = 0;
  for (unsigned level = 0; level <= ProcessorIdentity::kHighest; ++level) {
    const auto d = ProcessorIdentity::declared(level);
    const unsigned promises = unsigned(d.no_transient_leaks) + unsigned(d.fast_strings) +
        unsigned(d.invariant_timestamp) + unsigned(d.apic_timer_always_running) +
        unsigned(d.signature != nothing.signature);
    require(promises >= promises_before, "a level dropped a promise of the level below");
    promises_before = promises;
    require(d.no_transient_leaks == (level >= 1) && d.fast_strings == (level >= 1) &&
            d.invariant_timestamp == (level >= 2) && d.apic_timer_always_running == (level >= 3) &&
            (d.signature == ProcessorIdentity::kBornTodaySignature) == (level >= 4),
            "level " + std::to_string(level) + " does not promise what its name says");
    Cpu cpu;
    cpu.declare(d);
    require(ProcessorIdentity::level_of(cpu) == level, "a level must be recognizable from what it declares");
    require(std::string(ProcessorIdentity::firmware_date(cpu)) == (level >= 4 ? "12/09/2026" : "12/03/2026"),
            "only the processor born today carries today's firmware date");
  }
  require(promises_before == 5, "the highest level makes every promise");
  Cpu odd;
  auto mixed = ProcessorIdentity::declared(0);
  mixed.invariant_timestamp = true;
  odd.declare(mixed);
  require(ProcessorIdentity::level_of(odd) == ProcessorIdentity::kHighest + 1, "a combination that is no level is reported as such");
  const auto top = ProcessorIdentity::kBornTodaySignature;
  require(((top >> 8) & 15U) == 6 && ((((top >> 16) & 15U) << 4) | ((top >> 4) & 15U)) == 0xc9 && (top & 15U) == 6 &&
          !((top >> 20) & 0xffU) && !((top >> 12) & 3U), "born today is family 6, model C9h, stepping 6, an ordinary processor");

  std::ostringstream json;
  Cpu::DeclaredUse use;
  use.timestamp_reads = 7; use.arch_capabilities_reads = 2; use.address_space_loads = 5;
  Cpu top_cpu;
  top_cpu.declare(ProcessorIdentity::declared(4));
  ProcessorIdentity::write_json(json, top_cpu, use);
  require(json.str() ==
      "{\"identity_level\":4,\"identity_name\":\"born-today\",\"identity_family\":6,\"identity_model\":201,"
      "\"identity_stepping\":6,\"identity_hypervisor_declared\":false,\"identity_invariant_timestamp\":true,"
      "\"identity_apic_timer_always_running\":true,\"identity_fast_strings\":true,"
      "\"identity_no_transient_leaks\":true,\"identity_firmware_date\":\"12/09/2026\","
      "\"identity_timestamp_reads\":7,\"identity_arch_capabilities_reads\":2,\"identity_address_space_loads\":5,"
      "\"identity_power_leaf_queries\":0,\"identity_advanced_power_leaf_queries\":0}",
      "the report changed: " + json.str());
}

std::uint32_t cpuid_ecx(Cpu& cpu, std::uint32_t leaf) {
  const auto ip = cpu.eip;
  cpu.memory.write_block(0x6000, std::array<std::uint8_t, 2>{0x0f, 0xa2}.data(), 2);
  cpu.eip = 0x6000;
  cpu.regs[Cpu::EAX] = leaf;
  cpu.regs[Cpu::ECX] = 0;
  if (cpu.step() != cosmic_pc::StepResult::Executed) throw std::runtime_error("CPUID did not execute");
  cpu.eip = ip;
  return std::uint32_t(cpu.regs[Cpu::ECX]);
}

// Every processor of the board declares what the boot processor declares,
// and none of them, at any level, says it runs under a hypervisor.
void every_processor() {
  for (unsigned level = 0; level <= ProcessorIdentity::kHighest; ++level) {
    PcMachine pc(16U << 20);
    pc.cpu.use_windows_x64_profile();
    pc.cpu.declare(ProcessorIdentity::declared(level));
    PcMotherboardC06 board(pc, nullptr, {}, 0, {}, nullptr, {8, 2});
    unsigned seen = 0;
    board.inspect_configured_processors([&](const Cpu& cpu) {
      ++seen;
      require(cpu.windows_x64_profile() && ProcessorIdentity::level_of(cpu) == level,
              "a secondary processor declares something else than the boot processor");
    });
    require(seen == 16, "the board has sixteen logical processors");
    pc.cpu.reset(0, 0x7000);
    require(!(cpuid_ecx(pc.cpu, 1) & (1U << 31)), "the processor must present itself as physical");
  }
}

std::string firmware_tables(unsigned level, const std::filesystem::path& file) {
  PcMachine pc(PcMachine::high_ram_address_space(64ULL << 30, true));
  pc.cpu.configure_topology({8, 2}, 0);
  pc.cpu.use_windows_x64_profile();
  pc.cpu.declare(ProcessorIdentity::declared(level));
  reverse_windows::QssdUefiEntry firmware(pc, file);
  firmware.self_test();
  std::string tables(4096, '\0');
  pc.cpu.memory.read_block(reverse_windows::QssdUefiSmbios::entry,
                           reinterpret_cast<std::uint8_t*>(tables.data()), tables.size());
  return tables;
}

void firmware(const std::filesystem::path& directory) {
  const auto classic = firmware_tables(ProcessorIdentity::kClassic, directory / "classic.vars");
  const auto today = firmware_tables(ProcessorIdentity::kBornToday, directory / "today.vars");
  const auto has = [](const std::string& tables, const char* text) { return tables.find(text) != std::string::npos; };
  require(has(classic, "12/03/2026") && !has(classic, "12/09/2026"), "the classic firmware keeps its date");
  require(has(today, "12/09/2026") && !has(today, "12/03/2026"), "the processor born today has firmware dated today");
  require(has(classic, "GenuineIntel") && has(today, "GenuineIntel"), "the vendor stays the one Windows knows");
}

struct Fixture {
  PcMachine pc{16U << 20};
  std::unique_ptr<PcMotherboardC06> board;

  explicit Fixture(unsigned level) {
    pc.cpu.use_windows_x64_profile();
    pc.cpu.declare(ProcessorIdentity::declared(level));
    pc.boot_long_mode_demo();
    bool ready = false;
    for (unsigned i = 0; i < 10000 && !ready; ++i) {
      if (pc.cpu.step() == cosmic_pc::StepResult::Faulted) throw std::runtime_error("fixture boot faulted");
      ready = std::string(pc.cpu.mode_name()) == "protected32" && pc.cpu.segments[Cpu::SS] == 0x10;
    }
    if (!ready) throw std::runtime_error("fixture did not reach protected CPL0");
    board = std::make_unique<PcMotherboardC06>(pc, nullptr, reverse_windows::AtapiCdrom::Reader{}, 0,
        std::filesystem::path{}, nullptr, cosmic_pc::CpuTopology{2, 1});
    board->enable_tsc_deadline();
    pc.cpu.set_flag(Cpu::IF, false);
    pc.cpu.memory.write_block(0xa000, std::array<std::uint8_t, 4>{0x0f, 0x30, 0x0f, 0x32}.data(), 4);
  }
  void write(unsigned offset, std::uint32_t value) { pc.cpu.write32(lapic + offset, value); }
  void advance(unsigned ticks) { pc.device_batch_advance_hook(ticks); }
  void write_msr(unsigned msr, std::uint64_t value) {
    auto& cpu = pc.cpu;
    const bool halted = cpu.halted;
    cpu.eip = 0xa000;
    cpu.halted = false;
    cpu.regs[Cpu::ECX] = msr;
    cpu.regs[Cpu::EAX] = std::uint32_t(value);
    cpu.regs[Cpu::EDX] = value >> 32;
    if (cpu.step() != cosmic_pc::StepResult::Executed) throw std::runtime_error("WRMSR faulted");
    cpu.halted = halted;
  }
};

// The two promises about time, kept by the board at the level that makes them
// and equally at the level that does not: declaring changes what Windows is
// told, never how the machine counts.
void time_promises() {
  for (const unsigned level : {unsigned(ProcessorIdentity::kClassic), unsigned(ProcessorIdentity::kBornToday)}) {
    Fixture f(level);
    auto& cpu = f.pc.cpu;
    // Steady counter: the same span of board time adds the same number of
    // counter ticks whether the processor is running or halted.
    const auto t0 = f.board->diagnostic_lapic_timer_snapshot(0).sampled_tsc;
    f.advance(4000);
    const auto t1 = f.board->diagnostic_lapic_timer_snapshot(0).sampled_tsc;
    cpu.halted = true;
    f.advance(4000);
    const auto t2 = f.board->diagnostic_lapic_timer_snapshot(0).sampled_tsc;
    f.advance(4000);
    const auto t3 = f.board->diagnostic_lapic_timer_snapshot(0).sampled_tsc;
    require(t1 > t0 && t2 - t1 == t1 - t0 && t3 - t2 == t1 - t0,
            "the counter must tick at one rate whether the processor is halted or not");
    // One counter for every processor.
    const auto bsp = f.board->diagnostic_lapic_timer_snapshot(0), ap = f.board->diagnostic_lapic_timer_snapshot(1);
    require(bsp.valid && ap.valid && bsp.shared_clock_attached && ap.shared_clock_attached &&
            bsp.shared_tsc_ticks == ap.shared_tsc_ticks && bsp.tsc_offset_ticks == 0 && ap.tsc_offset_ticks == 0 &&
            bsp.sampled_tsc == ap.sampled_tsc && bsp.tsc_hz == ap.tsc_hz && bsp.tsc_hz != 0,
            "every processor must read the same counter at the same rate");

    // Timers that do not sleep: a deadline armed by a processor that then
    // halts still expires, once, and leaves its interrupt pending.
    constexpr std::uint32_t deadline_mode = 2U << 17, vector = 0x51;
    cpu.halted = false;
    f.write(0xf0, 0x1ff);
    f.write(0x320, deadline_mode | vector);
    const auto now = f.board->diagnostic_lapic_timer_snapshot(0).sampled_tsc;
    const auto span = t1 - t0;
    f.write_msr(0x6e0, now + 2 * span);
    const auto armed = f.board->diagnostic_lapic_timer_snapshot(0);
    require(armed.tsc_deadline == now + 2 * span && armed.counters.deadline_expirations == 0 && armed.pending == 0,
            "the deadline must be armed and not yet due");
    cpu.halted = true;
    f.advance(4000);
    const auto waiting = f.board->diagnostic_lapic_timer_snapshot(0);
    require(waiting.counters.deadline_expirations == 0 && waiting.tsc_deadline == now + 2 * span,
            "the deadline must not expire early");
    f.advance(8000);
    const auto fired = f.board->diagnostic_lapic_timer_snapshot(0);
    require(fired.counters.deadline_expirations == 1 && fired.tsc_deadline == 0 && fired.pending == vector,
            "a deadline must expire while its processor is halted and leave its interrupt pending");
    f.advance(8000);
    require(f.board->diagnostic_lapic_timer_snapshot(0).counters.deadline_expirations == 1,
            "one deadline expires once");
  }
}
}  // namespace

int main() {
  try {
    auto prefix = (std::filesystem::temp_directory_path() / "prime-identity-XXXXXX").string();
    if (!::mkdtemp(prefix.data())) throw std::runtime_error("cannot create a test directory");
    const std::filesystem::path directory = prefix;
    struct Cleanup {
      std::filesystem::path directory;
      ~Cleanup() { std::error_code ignored; std::filesystem::remove_all(directory, ignored); }
    } cleanup{directory};
    levels();
    every_processor();
    firmware(directory);
    time_promises();
    std::cout << "PROCESSOR_IDENTITY_PASS checks=" << checks << " levels=" << ProcessorIdentity::kHighest + 1 << '\n';
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "PROCESSOR_IDENTITY_FAIL " << error.what() << '\n';
    return 1;
  }
}
