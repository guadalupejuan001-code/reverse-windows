#include "timer_diagnostic.hpp"
#include "diagnostic_snapshot.hpp"

#include <iostream>
#include <sstream>
#include <stdexcept>

int main() {
  using namespace reverse_windows;
  cosmic_pc::PcMachine pc{4U << 20};
  PcMotherboardC06 board(pc, nullptr, AtapiCdrom::Reader{}, 0, {}, nullptr,
                        cosmic_pc::CpuTopology{8, 2}, false, {},
                        PcMotherboardC06::CpuClock::Prime6_5GHz);
  board.enable_active_clock([] { return PcMotherboardC06::Clock::time_point{}; });
  board.enable_tsc_deadline();
  pc.cpu.write32(PcMotherboardC06::kLocalApic + 0xf0, 0x1ff);
  pc.cpu.write32(PcMotherboardC06::kLocalApic + 0x3e0, 0x0b);
  pc.cpu.write32(PcMotherboardC06::kLocalApic + 0x320, 0x20042);
  pc.cpu.write32(PcMotherboardC06::kLocalApic + 0x380, 1000);
  const auto before = board.diagnostic_lapic_timer_snapshot(0);
  const auto steps = pc.cpu.instructions;
  std::ostringstream direct;
  write_timer_diagnostic(direct, board);
  DiagnosticCaptureStream capture;
  write_timer_diagnostic(capture, board);
  const auto frozen = capture.take();
  for (unsigned i = 0; i < 100; ++i) {
    if (frozen.serialize() != direct.str()) throw std::runtime_error("timer snapshot serialization differs");
    std::ostringstream repeat;
    write_timer_diagnostic(repeat, board);
    if (repeat.str() != direct.str()) throw std::runtime_error("timer diagnostic changed frozen state");
  }
  const auto after = board.diagnostic_lapic_timer_snapshot(0);
  if (pc.cpu.instructions != steps || before.sampled_tsc != after.sampled_tsc ||
      before.current_count != after.current_count || before.pending != after.pending ||
      before.counters.countdown_expirations != after.counters.countdown_expirations)
    throw std::runtime_error("timer diagnostic advanced guest state");
  if (direct.str().find("\"logical_processors\":16") == std::string::npos ||
      direct.str().find("\"legacy_irq_scope\":\"bsp\"") == std::string::npos ||
      direct.str().find("\"shared_tsc_hex\":\"0000000000000000\"") == std::string::npos ||
      direct.str().find("\"configured_tsc_hz\":6500000000") == std::string::npos)
    throw std::runtime_error("timer diagnostics lost scope, precision, or units");
  // The existing capture buffer reserves 2048 Number records up front.
  // Account for that fixed reserve, rather than mistaking it for timer growth.
  DiagnosticCaptureStream empty_capture;
  const auto reserve_bytes = empty_capture.take().storage_bytes();
  if (frozen.scalar_count() < 300 || frozen.storage_bytes() > reserve_bytes + 64 * 1024)
    throw std::runtime_error("timer capture must defer numeric formatting and remain bounded");
  pc.cpu.write32(PcMotherboardC06::kLocalApic + 0x380, 17);
  if (board.diagnostic_lapic_timer_snapshot(0).current_count != 17 ||
      frozen.serialize() != direct.str())
    throw std::runtime_error("timer capture retained live device references");
  std::cout << direct.str() << '\n';
  std::cout << "TIMER_DIAGNOSTIC_PASS cpus=16 repeated=100 guest_mutations=0 bytes="
            << direct.str().size() << " capture_bytes=" << frozen.storage_bytes() << '\n';
}
