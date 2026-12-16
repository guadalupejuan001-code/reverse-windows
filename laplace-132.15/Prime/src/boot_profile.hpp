#pragma once

#include <sstream>
#include "c06_motherboard.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <iomanip>
#include <ios>
#include <ostream>
#include <stdexcept>

namespace reverse_windows {

inline void write_ether_arm64(std::ostream& out, const cosmic_pc::Cpu& cpu) {
  const auto& stats = cpu.ether_arm64_stats();
  const auto space = cpu.ether_arm64_virtual_stats();
  out << "{\"host_supported\":" << (cpu.ether_arm64_host() ? "true" : "false")
      << ",\"enabled\":" << (cpu.ether_arm64_blocks_enabled() ? "true" : "false")
      << ",\"translated\":" << stats.translated << ",\"cache_hits\":" << stats.hits
      << ",\"executed_blocks\":" << stats.blocks << ",\"guest_steps\":" << stats.steps
      << ",\"protected32_guest_steps\":" << stats.protected32_steps
      << ",\"invalidated\":" << stats.invalidated << ",\"data_fallbacks\":" << stats.data_fallbacks
      << ",\"compiled_evictions\":" << stats.compiled_evictions
      << ",\"native_compile_ns\":" << stats.native_compile_ns
      << ",\"lazy_flag_records\":" << stats.lazy_flag_records
      << ",\"lazy_flag_materializations\":" << stats.lazy_flag_materializations
      << ",\"lazy_flags_evaluated\":" << stats.lazy_flags_evaluated
      << ",\"lazy_flags_overwritten\":" << stats.lazy_flags_overwritten
      << ",\"fused_test_branches\":" << stats.fused_test_branches
      << ",\"fused_compare_branches\":" << stats.fused_compare_branches
      << ",\"chain_dispatches\":" << stats.chain_dispatches
      << ",\"chain_links\":" << stats.chain_links
      << ",\"chain_steps\":" << stats.chain_steps
      << ",\"chain_guard_exits\":" << stats.chain_guard_exits
      << ",\"unsupported_block_fallbacks\":" << stats.unsupported_block_fallbacks
      << ",\"prefix_blocks\":" << stats.prefix_blocks
      << ",\"prefix_steps\":" << stats.prefix_steps
      << ",\"director_steps\":" << stats.director_steps
      << ",\"director_device_stops\":" << stats.director_device_stops
      << ",\"director_state_stops\":" << stats.director_state_stops
      << ",\"director_wide_steps\":" << stats.director_wide_steps
      << ",\"code_version_hits\":" << stats.code_version_hits
      << ",\"code_byte_checks\":" << stats.code_byte_checks
      << ",\"mapping_adoptions\":" << stats.mapping_adoptions
      << ",\"code_bytes_read\":" << stats.code_bytes_read
      << ",\"staged_ram_blocks\":" << stats.staged_ram_blocks
      << ",\"staged_ram_steps\":" << stats.staged_ram_steps
      << ",\"coalesced_ram_writes\":" << stats.coalesced_ram_writes
      << ",\"ram_add_guest_steps\":" << stats.ram_add_steps
      << ",\"off_bus_register_steps\":" << stats.off_bus_register_steps
      << ",\"resident_read_hits\":" << stats.resident_read_hits
      << ",\"resident_read_misses\":" << stats.resident_read_misses
      << ",\"ram_read_callbacks\":" << stats.ram_read_callbacks
      << ",\"repeated_loop_dispatches\":" << stats.repeated_loop_dispatches
      << ",\"repeated_loop_steps\":" << stats.repeated_loop_steps
      << ",\"state_vector_dispatches\":" << stats.state_vector_dispatches
      << ",\"state_vector_steps\":" << stats.state_vector_steps
      << ",\"protected32_state_vector_steps\":" << stats.protected32_state_vector_steps
      << ",\"rotate_guest_steps\":" << stats.rotate_steps
      << ",\"variable_rotate_guest_steps\":" << stats.variable_rotate_steps
      << ",\"x86_virtual_space\":{\"logical_bytes\":" << space.logical_bytes
      << ",\"cache_metadata_bytes\":" << space.cache_metadata_bytes
      << ",\"cache_header_bytes\":" << space.cache_header_bytes
      << ",\"decoded_block_payload_bytes\":" << space.decoded_block_payload_bytes
      << ",\"decoded_block_payloads\":" << space.decoded_block_payloads
      << ",\"allocated_sets\":" << space.allocated_sets
      << ",\"cache_metadata_mappings\":" << space.cache_metadata_mappings
      << ",\"jit_arena_bytes_used\":" << space.jit_arena_bytes_used
      << ",\"jit_arena_capacity_bytes\":" << space.jit_arena_capacity_bytes
      << ",\"jit_arena_flushes\":" << space.jit_arena_flushes
      << ",\"translated_block_capacity\":" << space.translated_block_capacity << '}'
#if defined(REVERSE_MUNDO_X_SOURCE_SHA)
      << ",\"mundo_x_source_sha\":\"" REVERSE_MUNDO_X_SOURCE_SHA "\""
#endif
      << '}';
}

// The session owner calls reporters between runs, after its CPU workers have
// joined. This is an observational sum: it neither executes a CPU nor rewrites
// the existing retired-step accounting. INIT resets an individual CPU's stats,
// so explicitly describe these as the current lifetimes of started CPUs.
inline void write_ether_jit_totals(std::ostream& out, const PcMotherboardC06& board) {
  using Stats = cosmic_pc::Cpu::EtherArm64Stats;
  struct Field { const char* name; std::uint64_t Stats::* member; };
  static constexpr std::array<Field,30> fields{{
      {"cache_hits", &Stats::hits},
      {"code_version_hits", &Stats::code_version_hits},
      {"code_byte_checks", &Stats::code_byte_checks},
      {"mapping_adoptions", &Stats::mapping_adoptions},
      {"data_fallbacks", &Stats::data_fallbacks},
      {"invalidated", &Stats::invalidated},
      {"executed_blocks", &Stats::blocks},
      {"translated_blocks", &Stats::translated},
      {"native_compile_ns", &Stats::native_compile_ns},
      {"compiled_evictions", &Stats::compiled_evictions},
      {"lazy_flag_records", &Stats::lazy_flag_records},
      {"lazy_flag_materializations", &Stats::lazy_flag_materializations},
      {"lazy_flags_evaluated", &Stats::lazy_flags_evaluated},
      {"lazy_flags_overwritten", &Stats::lazy_flags_overwritten},
      {"fused_test_branches", &Stats::fused_test_branches},
      {"fused_compare_branches", &Stats::fused_compare_branches},
      {"chain_dispatches", &Stats::chain_dispatches},
      {"chain_links", &Stats::chain_links},
      {"chain_steps", &Stats::chain_steps},
      {"chain_guard_exits", &Stats::chain_guard_exits},
      {"unsupported_block_fallbacks", &Stats::unsupported_block_fallbacks},
      {"prefix_blocks", &Stats::prefix_blocks},
      {"prefix_steps", &Stats::prefix_steps},
      {"director_steps", &Stats::director_steps},
      {"director_device_stops", &Stats::director_device_stops},
      {"director_state_stops", &Stats::director_state_stops},
      {"director_wide_steps", &Stats::director_wide_steps},
      {"resident_read_hits", &Stats::resident_read_hits},
      {"resident_read_misses", &Stats::resident_read_misses},
      {"ram_read_callbacks", &Stats::ram_read_callbacks},
  }};
  cosmic_pc::ether_arm64::GenerationHistogram generations;
  std::uint64_t guest_steps = 0, translated_generations = 0, translation_ns = 0, executed_blocks = 0;
  std::array<std::uint64_t,fields.size()> totals{};
  std::uint64_t metadata_bytes = 0, governor_bytes = 0;
  std::uint64_t header_bytes = 0, payload_bytes = 0, payloads = 0;
  std::uint64_t arena_bytes_used = 0, arena_capacity = 0, arena_flushes = 0;
  unsigned metadata_mappings = 0, allocated_sets = 0;
  unsigned processors = 0;
  std::ostringstream per_processor;
  std::uint64_t processor_trims = 0, processor_cold_trims = 0;
  bool first_processor = true;
  board.inspect_started_processors_with_id([&](const cosmic_pc::Cpu& cpu, unsigned) {
    ++processors;
    const auto& stats = cpu.ether_arm64_stats();
    guest_steps += stats.steps;
    generations.add(cpu.jit_generation_histogram());
    translated_generations += stats.translated;
    translation_ns += stats.native_compile_ns;
    executed_blocks += stats.blocks;
    for (std::size_t i = 0; i < fields.size(); ++i) totals[i] += stats.*(fields[i].member);
    return false;
  });
  board.inspect_configured_processors([&](const cosmic_pc::Cpu& cpu) {
    const auto cache = cpu.ether_arm64_virtual_stats();
    per_processor << (first_processor ? "" : ",") << cache.cache_metadata_bytes;
    first_processor = false;
    processor_trims += cpu.ether_arm64_cache_trims();
    processor_cold_trims += cpu.ether_arm64_cache_cold_trims();
    metadata_bytes += cache.cache_metadata_bytes;
    governor_bytes += cpu.ether_arm64_governor_bytes();
    header_bytes += cache.cache_header_bytes;
    payload_bytes += cache.decoded_block_payload_bytes;
    payloads += cache.decoded_block_payloads;
    metadata_mappings += cache.cache_metadata_mappings;
    allocated_sets += cache.allocated_sets;
    arena_bytes_used += cache.jit_arena_bytes_used;
    arena_capacity += cache.jit_arena_capacity_bytes;
    arena_flushes += cache.jit_arena_flushes;
  });
  out << "{\"scope\":\"started_logical_processors_current_cpu_lifetimes\""
      << ",\"cache_scope\":\"configured_logical_processors\""
      << ",\"logical_processors_counted\":" << processors
      << ",\"cache_metadata_bytes\":" << metadata_bytes
      << ",\"cache_governor_metadata_bytes\":" << governor_bytes
      << ",\"profiling_cache_metadata_bytes\":" << metadata_bytes - governor_bytes
      << ",\"cache_header_bytes\":" << header_bytes
      << ",\"decoded_block_payload_bytes\":" << payload_bytes
      << ",\"decoded_block_payloads\":" << payloads
      << ",\"cache_metadata_mappings\":" << metadata_mappings
      << ",\"jit_arena_bytes_used\":" << arena_bytes_used
      << ",\"jit_arena_capacity_bytes\":" << arena_capacity
      << ",\"jit_arena_flushes\":" << arena_flushes
      << ",\"allocated_sets\":" << allocated_sets;
  const auto& governor = board.jit_cache_governor_stats();
  out << ",\"jit_cache_metadata_bytes_per_vcpu\":[" << per_processor.str() << ']'
      << ",\"cache_budget_bytes\":" << board.jit_cache_budget()
      << ",\"cache_governor_checks\":" << governor.checks
      << ",\"cache_governor_over_budget_checks\":" << governor.over_budget_checks
      << ",\"cache_trims\":" << governor.trims
      << ",\"cache_trimmed_bytes\":" << governor.trimmed_bytes
      << ",\"cache_trims_by_processors\":" << processor_trims
      << ",\"cache_cold_trims\":" << governor.cold_trims
      << ",\"cache_cold_trimmed_bytes\":" << governor.cold_trimmed_bytes
      << ",\"cache_cold_trims_by_processors\":" << processor_cold_trims
      << ",\"guest_steps\":" << guest_steps;
  for (std::size_t i = 0; i < fields.size(); ++i)
    out << ",\"" << fields[i].name << "\":" << totals[i];

  // A generation starts with successful publication of native code. Recompiling the same
  // address produces a new generation. Each committed block dispatch counts once, even
  // when it retires several loop rounds. Resident generations are included at capture.
  static constexpr std::array<const char*,6> intervals{"0","1","2-9","10-99","100-999","1000+"};
  using Bucket = cosmic_pc::ether_arm64::GenerationBucket;
  auto write_rows = [&](bool joint) {
    Bucket total;
    out << '{';
    for (std::size_t i = 0; i < intervals.size(); ++i) {
      const auto& all = generations.bins[i];
      const auto& part = generations.joint_bins[i];
      const Bucket b = joint ? part : Bucket{all.generations - part.generations, all.dispatches - part.dispatches,
          all.guest_steps - part.guest_steps, all.code_bytes - part.code_bytes, all.compile_ns - part.compile_ns};
      out << (i ? "," : "") << '"' << intervals[i] << "\":{\"generations\":" << b.generations
          << ",\"dispatches\":" << b.dispatches << ",\"guest_steps\":" << b.guest_steps
          << ",\"code_bytes\":" << b.code_bytes << ",\"compile_ns\":" << b.compile_ns << '}';
      total.add(b);
    }
    out << '}';
    return total;
  };
  out << ",\"generation_histogram\":{\"scope\":\"published_native_generations_including_resident\","
         "\"execution_unit\":\"committed_block_dispatch\",\"code_bytes_unit\":\"emitted_native_bytes\","
         "\"by_executions\":";
  const auto ordinary = write_rows(false);
  out << ",\"joint_by_executions\":";
  const auto joint = write_rows(true);
  out << ",\"published_generations\":" << ordinary.generations + joint.generations
      << ",\"emitted_code_bytes\":" << ordinary.code_bytes + joint.code_bytes
      << ",\"joint_generations\":" << generations.joint_generations
      << ",\"joint_compile_ns\":" << generations.joint_compile_ns
      << ",\"reconciles\":" << (ordinary.generations == translated_generations && ordinary.compile_ns == translation_ns &&
          joint.generations == generations.joint_generations && joint.compile_ns == generations.joint_compile_ns &&
          ordinary.dispatches + joint.dispatches == executed_blocks && ordinary.guest_steps + joint.guest_steps == guest_steps
          ? "true" : "false") << "}}";
}

// Compare the same logical guest progress across runs. CPU and board
// state at each boundary help detect execution paths that diverge.
class BootProfile {
 public:
  static constexpr std::uint64_t kDefaultCheckpointSteps = 50'000'000;
  static constexpr std::uint64_t kMinCheckpointSteps = 4096;

  explicit BootProfile(std::uint64_t checkpoint_steps)
      : interval_(checkpoint_steps), next_(checkpoint_steps) {
    if (checkpoint_steps < kMinCheckpointSteps)
      throw std::invalid_argument("Boot profile checkpoint interval is below 4096 steps");
  }

  unsigned budget(unsigned requested, const cosmic_pc::PcMachine& pc) const noexcept {
    return pc.cpu.instructions < next_
        ? static_cast<unsigned>(std::min<std::uint64_t>(requested, next_ - pc.cpu.instructions))
        : 0;
  }

  void begin(const cosmic_pc::PcMachine& pc, const PcMotherboardC06& board) noexcept {
    initial_ = last_ = capture(pc, board);
    next_ = initial_.steps + interval_;
    count_ = 0;
    started_at_ = std::chrono::steady_clock::now();
    handoff_seen_ = false;
    handoff_count_ = 0;
  }

  void note_firmware_handoff(std::uint64_t bsp_steps) noexcept {
    if (handoff_seen_) return;
    handoff_seen_ = true;
    handoff_steps_ = bsp_steps;
    handoff_wall_ns_ = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - started_at_).count();
  }

  void after_run(const cosmic_pc::PcMachine& pc, const PcMotherboardC06& board) noexcept {
    if (pc.cpu.instructions != next_) return;
    const auto current = capture(pc, board);
    const auto scalar = current.steps - last_.steps - (current.batched - last_.batched);
    const Point point{current, last_.steps, scalar, current.timing.since(last_.timing)};
    points_[count_ % points_.size()] = point;
    if (handoff_seen_ && handoff_count_ < handoff_points_.size())
      handoff_points_[handoff_count_++] = point;
    last_ = current;
    ++count_;
    next_ += interval_;
  }

  void write_json(std::ostream& out, const cosmic_pc::PcMachine& pc, const PcMotherboardC06& board) const {
    out << "{\"checkpoint_interval_steps\":" << interval_ << ",\"checkpoints_seen\":" << count_
        << ",\"start\":";
    write(out, initial_);
    out << ",\"current\":";
    write(out, capture(pc, board));
    out << ",\"checkpoints\":[";
    const auto first = count_ > points_.size() ? count_ - points_.size() : 0;
    for (auto i = first; i < count_; ++i) {
      if (i != first) out << ',';
      write(out, points_[i % points_.size()]);
    }
    out << ']';
    if (handoff_seen_) {
      out << ",\"exit_boot_services\":{\"bsp_steps_at_event\":" << handoff_steps_
          << ",\"wall_ns_since_profile_start\":" << handoff_wall_ns_
          << ",\"first_checkpoints_through_and_after_handoff\":[";
      for (std::size_t i = 0; i < handoff_count_; ++i) {
        if (i) out << ',';
        write(out, handoff_points_[i]);
      }
      out << "]}";
    }
    out << '}';
  }

 private:
  struct State {
    std::uint64_t steps = 0, ip = 0, cr3 = 0, ticks = 0, irq = 0;
    std::uint64_t machine_steps = 0, work_clock_host_ns = 0, work_clock_withheld_ns = 0;
    std::uint64_t coordinator_rounds = 0, threaded_steps = 0, pause_yields = 0, zero_region_steps = 0;
    std::uint64_t disk_reads = 0, ata_commands = 0, atapi_packets = 0;
    std::uint64_t page_walks = 0, page_hits = 0, instruction_page_hits = 0, batched = 0;
    std::uint64_t instruction_page_reuses = 0;
    std::uint64_t resident_bytes = 0, spill_reads = 0, spill_writes = 0, neon_steps = 0;
    std::uint64_t mode_changes = 0;
    std::uint32_t flags = 0;
    std::uint16_t cs = 0;
    const char* mode = "unknown";
    std::array<std::uint64_t,16> regs{};
    cosmic_pc::BootTiming::Counters timing;
  };
  struct Point {
    State state{};
    std::uint64_t from = 0, scalar = 0;
    cosmic_pc::BootTiming::Counters timing;
  };

  static void write(std::ostream& out, const Point& p) {
    out << "{\"from_steps\":" << p.from << ",\"scalar_steps_in_interval\":" << p.scalar
        << ",\"state\":";
    write(out, p.state);
    out << ",\"timing_in_interval\":";
    p.timing.write_json(out);
    const auto& s = p.state;
    out << ",\"scheduler_at_checkpoint\":{\"machine_steps\":" << s.machine_steps
        << ",\"work_clock_host_ns\":" << s.work_clock_host_ns
        << ",\"work_clock_withheld_ns\":" << s.work_clock_withheld_ns
        << ",\"coordinator_shared_bus_rounds\":" << s.coordinator_rounds
        << ",\"threaded_guest_steps\":" << s.threaded_steps
        << ",\"pause_yields\":" << s.pause_yields
        << ",\"zero_region_steps\":" << s.zero_region_steps << "}}";
  }

  static State capture(const cosmic_pc::PcMachine& pc, const PcMotherboardC06& board) noexcept {
    const auto& cpu = pc.cpu;
    const auto board_state = board.evidence();
    const auto& work = pc.boot_acceleration();
    State out;
    out.steps = cpu.instructions;
    const auto& clock = board.work_clock_stats();
    const auto& dispatch = board.threaded_smp_stats();
    out.machine_steps = board.total_processor_steps();
    out.work_clock_host_ns = clock.host_ns;
    out.work_clock_withheld_ns = clock.withheld_ns;
    out.coordinator_rounds = dispatch.coordinator_shared_bus_rounds;
    out.threaded_steps = dispatch.guest_steps;
    out.pause_yields = dispatch.pause_yields;
    out.zero_region_steps = board.zero_fill_stats().region_steps;
    out.ip = cpu.eip;
    out.cr3 = cpu.cr3;
    out.cs = cpu.segments[cosmic_pc::Cpu::CS];
    out.mode = cpu.mode_name();
    out.flags = cpu.eflags;
    out.regs = cpu.regs;
    out.ticks = board_state.ticks;
    out.irq = board_state.irq_delivered;
    out.disk_reads = pc.disk_reads;
    if (const auto* ata = board.attached_ata()) out.ata_commands = ata->counters().commands;
    if (const auto* optical = board.attached_atapi()) out.atapi_packets = optical->activity().packets;
    out.page_walks = cpu.page_walks;
    out.page_hits = cpu.page_translation_hits;
    out.instruction_page_hits = cpu.instruction_page_hits;
    out.instruction_page_reuses = cpu.instruction_page_reuses;
    const auto memory = cpu.memory.metrics();
    out.resident_bytes = memory.allocated_bytes;
    out.spill_reads = memory.backing_reads;
    out.spill_writes = memory.backing_writes;
    out.batched = work.rep_elements + work.shift_loop_steps + work.zero_loop_steps +
        work.scan_loop_steps + work.forward_copy_loop_steps + work.arm64_block_steps + work.counter_loop_steps +
        work.affine_ram_rotate_steps + work.movntdq_store_steps + cpu.state_vector_interpreter_stats().steps +
        cpu.laplace_cycle_stats().jumped_steps;  // cycles Laplace retired in closed form
    out.mode_changes = pc.boot_mode_progress().changes;
#if defined(MUNDO_X_PC_ETHER_NEXT)
    out.neon_steps = cpu.ether_next_stats().native_instructions;
#endif
    if (const auto& timing = pc.boot_timing()) out.timing = timing->counters();
    return out;
  }

  static void write(std::ostream& out, const State& s) {
    out << "{\"steps\":" << s.steps << ",\"mode\":\"" << s.mode << "\",\"cs\":" << s.cs
        << ",\"ip_hex\":\"" << std::hex << std::setw(16) << std::setfill('0') << s.ip
        << "\",\"cr3_hex\":\"" << std::setw(16) << s.cr3
        << std::dec << std::setfill(' ') << "\",\"flags\":" << s.flags
        << ",\"board_ticks\":" << s.ticks << ",\"irq_delivered\":" << s.irq
        << ",\"bios_disk_reads\":" << s.disk_reads << ",\"ata_commands\":" << s.ata_commands
        << ",\"atapi_packets\":" << s.atapi_packets << ",\"page_walks\":" << s.page_walks
        << ",\"page_translation_hits\":" << s.page_hits
        << ",\"instruction_page_hits\":" << s.instruction_page_hits
        << ",\"instruction_page_reuses\":" << s.instruction_page_reuses
        << ",\"ram_resident_bytes\":" << s.resident_bytes << ",\"spill_reads\":" << s.spill_reads
        << ",\"spill_writes\":" << s.spill_writes << ",\"batched_steps\":" << s.batched
        << ",\"neon_steps\":" << s.neon_steps
        << ",\"mode_changes\":" << s.mode_changes
        << ",\"run_ns\":" << s.timing.ns(cosmic_pc::BootTimePart::Run)
        << ",\"sampled_iterations\":" << s.timing.iterations << ",\"registers\":[";
    for (std::size_t i = 0; i < s.regs.size(); ++i) {
      if (i) out << ',';
      out << '"' << std::hex << s.regs[i] << std::dec << '"';
    }
    out << "]}";
  }

  const std::uint64_t interval_;
  std::uint64_t next_, count_ = 0;
  State initial_{}, last_{};
  std::array<Point,8> points_{};
  // Keep the first 3.2 billion BSP steps around the handoff at the default
  // cadence, so exports from Windows userspace still contain early timings.
  std::array<Point,64> handoff_points_{};
  std::chrono::steady_clock::time_point started_at_{};
  std::uint64_t handoff_steps_ = 0, handoff_wall_ns_ = 0;
  std::size_t handoff_count_ = 0;
  bool handoff_seen_ = false;
};

} // namespace reverse_windows
