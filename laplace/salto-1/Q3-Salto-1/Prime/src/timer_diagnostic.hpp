#pragma once

#include "c06_motherboard.hpp"

#include <array>
#include <cstdint>
#include <iomanip>
#include <ostream>

namespace reverse_windows {

// Use only from the existing diagnostic capture, between board.run() calls.
// Keep uint64 TSC values as hex strings: Android/JS JSON numbers cannot always
// represent them exactly. No guest reads, clock polling, or device service here.
inline void write_timer_diagnostic(std::ostream& out, const PcMotherboardC06& board) {
  using Snapshot = PcMotherboardC06::LapicTimerSnapshot;
  std::array<Snapshot, cosmic_pc::CpuTopology::kMaxLogical> cpus{};
  unsigned count = 0;
  std::uint32_t started = 0, global = 0, software = 0, masked = 0;
  std::uint32_t countdown = 0, deadline = 0, pending = 0, in_service = 0;
  PcMotherboardC06::LapicTimerCounters totals;
  for (unsigned id = 0; id < cpus.size(); ++id) {
    const auto sample = board.diagnostic_lapic_timer_snapshot(id);
    if (!sample.valid) break;
    cpus[count++] = sample;
    const auto bit = std::uint32_t{1} << id;
    if (sample.started) started |= bit;
    if (sample.global_enabled) global |= bit;
    if (sample.software_enabled) software |= bit;
    if (sample.masked) masked |= bit;
    if (sample.current_count && sample.mode != 2) countdown |= bit;
    if (sample.tsc_deadline && sample.mode == 2) deadline |= bit;
    if (sample.pending) pending |= bit;
    if (sample.in_service) in_service |= bit;
    const auto& c = sample.counters;
    totals.countdown_expirations += c.countdown_expirations;
    totals.countdown_signals += c.countdown_signals;
    totals.countdown_irr_latches += c.countdown_irr_latches;
    totals.deadline_expirations += c.deadline_expirations;
    totals.deadline_signals += c.deadline_signals;
    totals.deadline_irr_latches += c.deadline_irr_latches;
  }
  const auto hex64 = [&out](std::uint64_t value) {
    const auto flags = out.flags();
    const auto fill = out.fill();
    out << '"' << std::hex << std::setfill('0') << std::setw(16) << value << '"';
    out.flags(flags);
    out.fill(fill);
  };
  const auto boolean = [](bool value) { return value ? "true" : "false"; };
  out << "{\"schema\":\"reverse-windows-timers-v1\""
      << ",\"sample_scope\":\"frozen-between-vm-runs\""
      << ",\"counter_scope\":\"current-local-apic-lifetimes\""
      << ",\"legacy_irq_scope\":\"bsp\""
      << ",\"clock_source\":\"" << (board.active_clock_enabled() ? "host-active-monotonic" : "guest-cycles")
      << "\",\"active_clock_elapsed_ns\":" << board.active_clock_elapsed_ns()
      << ",\"active_clock_ticks\":" << board.active_clock_ticks()
      << ",\"board_clock_hz\":" << PcMotherboardC06::kBoardClockHz
      << ",\"board_clock_ticks\":" << board.board_clock_cycles()
      << ",\"configured_tsc_hz\":" << board.guest_tsc_hz()
      << ",\"countdown_clock_hz\":" << cosmic_pc::PcMachine::kVirtualCyclesPerSecond
      << ",\"shared_tsc_hex\":";
  if (count && cpus[0].shared_clock_attached) hex64(cpus[0].shared_tsc_ticks);
  else out << "null";
  out << ",\"logical_processors\":" << count
      << ",\"started_mask\":" << started
      << ",\"global_enabled_mask\":" << global
      << ",\"software_enabled_mask\":" << software
      << ",\"masked_mask\":" << masked
      << ",\"countdown_armed_mask\":" << countdown
      << ",\"deadline_armed_mask\":" << deadline
      << ",\"pending_irq_mask\":" << pending
      << ",\"in_service_irq_mask\":" << in_service
      << ",\"countdown_expirations\":" << totals.countdown_expirations
      << ",\"countdown_signals\":" << totals.countdown_signals
      << ",\"countdown_irr_latches\":" << totals.countdown_irr_latches
      << ",\"deadline_expirations\":" << totals.deadline_expirations
      << ",\"deadline_signals\":" << totals.deadline_signals
      << ",\"deadline_irr_latches\":" << totals.deadline_irr_latches
      << ",\"cpus\":[";
  for (unsigned id = 0; id < count; ++id) {
    const auto& s = cpus[id];
    const auto& c = s.counters;
    out << (id ? "," : "") << "{\"id\":" << id
        << ",\"state\":\"" << board.processor_state(id) << '"'
        << ",\"apic_base_hex\":";
    hex64(s.apic_base);
    out << ",\"svr\":" << s.svr << ",\"lvt_timer\":" << s.lvt_timer
        << ",\"divide_config\":" << s.divide_config << ",\"divisor\":" << s.divisor
        << ",\"mode\":" << s.mode << ",\"initial_count\":" << s.initial_count
        << ",\"current_count\":" << s.current_count
        << ",\"global_enabled\":" << boolean(s.global_enabled)
        << ",\"software_enabled\":" << boolean(s.software_enabled)
        << ",\"masked\":" << boolean(s.masked)
        << ",\"if\":" << boolean(s.interrupt_flag)
        << ",\"tpr\":" << s.task_priority << ",\"cr8\":" << (s.task_priority >> 4)
        << ",\"priority\":" << s.priority << ",\"pending_vector\":" << s.pending
        << ",\"in_service_vector\":" << s.in_service
        << ",\"last_irq_vector\":" << s.last_irq_vector
        << ",\"last_irq_interrupted_rip_hex\":";
    if (s.last_irq_vector) hex64(s.last_irq_interrupted_rip); else out << "null";
    out << ",\"in_service_interrupted_rip_hex\":";
    if (s.in_service) hex64(s.in_service_interrupted_rip); else out << "null";
    out
        << ",\"board_tick\":" << s.board_tick
        << ",\"timer_sample_tick\":" << s.timer_sample_tick
        << ",\"timer_sample_age_ticks\":" << s.timer_sample_age_ticks
        << ",\"sampled_tsc_hex\":";
    hex64(s.sampled_tsc);
    out << ",\"tsc_offset_hex\":";
    if (s.shared_clock_attached) hex64(s.tsc_offset_ticks); else out << "null";
    out << ",\"tsc_deadline_hex\":";
    hex64(s.tsc_deadline);
    out << ",\"svr_writes\":" << c.svr_writes
        << ",\"lvt_timer_writes\":" << c.lvt_timer_writes
        << ",\"initial_count_writes\":" << c.initial_count_writes
        << ",\"divide_config_writes\":" << c.divide_config_writes
        << ",\"countdown_expirations\":" << c.countdown_expirations
        << ",\"countdown_signals\":" << c.countdown_signals
        << ",\"countdown_irr_latches\":" << c.countdown_irr_latches
        << ",\"deadline_writes\":" << c.deadline_writes
        << ",\"deadline_expirations\":" << c.deadline_expirations
        << ",\"deadline_signals\":" << c.deadline_signals
        << ",\"deadline_irr_latches\":" << c.deadline_irr_latches << '}';
  }
  out << "]}";
}

}  // namespace reverse_windows
