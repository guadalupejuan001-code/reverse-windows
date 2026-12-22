#pragma once
#include <cstdlib>

#include "windows_boot_readiness.hpp"
#include "kd_serial.hpp"
// REVERSE Windows C06: one attached motherboard for the canonical PcMachine.
// PCI configuration / 8259 PIC / PIT channel0 / RTC CMOS / ACPI PM register
// model / a bounded LAPIC and IOAPIC register subset. Not a chipset clone.
#include "c06_acpi.hpp"
#include "prime_pci_ecam.hpp"
#include "c08_guest_gpu.hpp"
#include "c07_ata.hpp"
#include "atapi_cdrom.hpp"
#include "qssd_nvme_installer.hpp"
#include "qssd_ahci.hpp"
#include "qssd_usb3_installer.hpp"
#include "virtio_net.hpp"
#include "virtio_sound.hpp"
#include "virtio_balloon.hpp"
#include "puente/reverse_gpu.hpp"
#include "puente/motor_mundox.hpp"
#include "laplace_stream.hpp"
#include "ether_x86_sessions.hpp"
#include "hpet_c06.hpp"
#include "infinite_core_smp.hpp"
#include "pc_machine.hpp"
#include "pci_config_write_journal.hpp"
#include "ps2_keyboard.hpp"
#include "ps2_mouse.hpp"
#include "prime_pci_clock.h"
#include "smp_workers.hpp"
#include "x86_wide_integer.hpp"
#include <algorithm>
#include <array>
#include <bitset>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace reverse_windows {
class PcMotherboardC06 {
 public:
  using Clock = cosmic_pc::PcMachine::RunClock;
  using ClockSource = std::function<Clock::time_point()>;
  enum class CpuClock : unsigned { Standard = 1, Double = 2, Twentyfold = 20, Experimental4_5THz, Prime6_5GHz };
  enum class RtcClock : unsigned { Standard = 32'768, Extended = 524'288 };
  static constexpr std::uint64_t kExperimentalTscHz = RW_PRIME_COMPONENT_HZ;
  static constexpr std::uint64_t kPrimeTscHz = 6'500'000'000ULL;
  static_assert(kExperimentalTscHz % cosmic_pc::Cpu::kTscTicksPerCycle == 0);
  static_assert(kPrimeTscHz % cosmic_pc::Cpu::kTscTicksPerCycle == 0);
  static constexpr std::uint64_t kRamClockHz = RW_PRIME_COMPONENT_HZ;
  static constexpr std::uint64_t kPrimeRamBytes = 64ULL << 30;
  // reverseGPU's QRAM window is added to the logical space: the guest keeps its 64 GiB.
  static constexpr std::uint64_t kPrimeGpuWindowBytes = 8ULL << 30;
  static constexpr auto kPrimeRamAddressSpaceBytes =
      cosmic_pc::PcMachine::high_ram_address_space(kPrimeRamBytes + kPrimeGpuWindowBytes, true);
  static_assert(kRamClockHz % 1'000'000'000 == 0);
  static_assert(cosmic_pc::ether_arm64::kExecutionTargetHz == RW_PRIME_COMPONENT_HZ);
  static_assert(qssd::device_clock_hz == RW_PRIME_COMPONENT_HZ);
  enum class ClockStart { Immediate, Guest32Or64 };
  // Each processor owns its translated-block cache. Count both materialized
  // descriptors and lazily allocated decoded payloads; executable arena
  // capacity is reported separately. The governor samples at safe boundaries.
  static constexpr unsigned kJitCacheProcessors = cosmic_pc::CpuTopology::kMaxLogical;
  struct JitCacheSample {
    std::uint64_t bytes = 0;         // Metadata this processor's cache holds now.
    std::uint64_t recent_steps = 0;  // Guest steps it retired from translated blocks since the last check.
  };
  struct JitCacheGovernorStats {
    std::uint64_t checks = 0, over_budget_checks = 0, trims = 0, trimmed_bytes = 0;
    // Partial trims: blocks a processor did not use since the previous check.
    std::uint64_t cold_trims = 0, cold_trimmed_bytes = 0;
  };
  static constexpr std::uint64_t kJitCacheMinTrimBytes = std::uint64_t{1} << 20;
  // Which caches to drop when the total is over budget: coldest processors
  // first, until the total is at or below three quarters of the budget, so
  // that the next check does not trim again at once. Returns how many
  // entries of order are valid.
  static unsigned plan_jit_cache_trims(const std::array<JitCacheSample, kJitCacheProcessors>& caches, unsigned count,
                                       std::uint64_t budget, std::array<unsigned, kJitCacheProcessors>& order) noexcept {
    std::uint64_t total = 0;
    for (unsigned id = 0; id < count; ++id) total += caches[id].bytes;
    if (!budget || total <= budget) return 0;
    const auto target = budget - budget / 4;
    std::array<bool, kJitCacheProcessors> taken{};
    unsigned planned = 0;
    while (total > target) {
      unsigned pick = count;
      for (unsigned id = 0; id < count; ++id) {
        if (taken[id] || caches[id].bytes < kJitCacheMinTrimBytes) continue;
        if (pick == count || caches[id].recent_steps < caches[pick].recent_steps ||
            (caches[id].recent_steps == caches[pick].recent_steps && caches[id].bytes > caches[pick].bytes))
          pick = id;
      }
      if (pick == count) break;
      taken[pick] = true;
      order[planned++] = pick;
      total -= caches[pick].bytes;
    }
    return planned;
  }
  // Host nanoseconds seen by the active clock since the work clock started,
  // split by what happened to them. granted + withheld + idle + stall == host.
  struct WorkClockStats {
    std::uint64_t host_ns = 0;      // Offered by the host clock.
    std::uint64_t granted_ns = 0;   // Became guest time, paid for by retired guest steps.
    std::uint64_t withheld_ns = 0;  // Never became guest time: the guest had not retired the work.
    std::uint64_t idle_ns = 0;      // Passed through unchanged: every started processor was halted.
    std::uint64_t stall_ns = 0;     // Passed through unchanged: a runnable processor retired nothing.
    std::uint64_t stall_releases = 0;
    std::uint64_t discarded_credit_ns = 0; // Work retired faster than the host clock allows guest time to pass.
    std::uint64_t steps = 0;        // Guest steps that earned credit.
  };
  struct GuestSupervisorStats {
    std::optional<std::uint64_t> handoff_step;
    std::uint64_t run_calls = 0, priority_grants = 0, priority_steps = 0;
  };
  static constexpr std::uint64_t kLocalApic=cosmic_pc::PcMachine::kLocalApicAddress,
      kIoApic=cosmic_pc::PcMachine::kIoApicAddress;
  struct Evidence {
    std::uint64_t ticks,irq_delivered,pit_irqs,apic_irqs;
    bool pci_present,acpi_installed,powered_off;
    std::uint64_t ata_irqs=0,sci_irqs=0,atapi_irqs=0;
    std::uint64_t pit_irq_signals=0,pit_irq_coalesced=0;
  };
  struct InterruptState {
    bool global_enabled, software_enabled;
    unsigned pending, in_service, priority;
    std::uint32_t timer_count;
    std::uint32_t ioapic_select, ioapic_id;
    std::uint64_t in_service_delivery_id, in_service_since_tick;
  };
  struct LapicVectorStats {
    std::uint64_t deliveries = 0, eois = 0, entry_to_eoi_ticks = 0, entry_to_eoi_steps = 0;
  };
  struct TscDeadlineStats {
    std::uint64_t writes = 0, expirations = 0, signaled = 0;
  };
  // Counters reset with each APIC. Expirations count elapsed periods; signals
  // count eligible requests before IRR coalescing; irr_latches count new bits.
  struct LapicTimerCounters {
    std::uint64_t svr_writes = 0, lvt_timer_writes = 0, initial_count_writes = 0, divide_config_writes = 0;
    std::uint64_t countdown_expirations = 0, countdown_signals = 0, countdown_irr_latches = 0;
    std::uint64_t deadline_writes = 0, deadline_expirations = 0, deadline_signals = 0, deadline_irr_latches = 0;
  };
  struct LapicTimerSnapshot {
    bool valid = false, started = false, global_enabled = false, software_enabled = false;
    bool masked = true, interrupt_flag = false, shared_clock_attached = false;
    unsigned id = 0, mode = 0, divisor = 0, pending = 0, in_service = 0, priority = 0;
    unsigned task_priority = 0, last_irq_vector = 0;
    std::uint64_t last_irq_interrupted_rip = 0, in_service_interrupted_rip = 0;
    std::uint64_t apic_base = 0, board_tick = 0, timer_sample_tick = 0, timer_sample_age_ticks = 0;
    std::uint64_t countdown_clock_hz = 0, tsc_hz = 0, sampled_tsc = 0, tsc_deadline = 0;
    std::uint64_t shared_tsc_ticks = 0, tsc_offset_ticks = 0;
    std::uint32_t svr = 0, lvt_timer = 0, divide_config = 0, initial_count = 0, current_count = 0;
    LapicTimerCounters counters;
  };
  struct StartupIpis {
    std::uint64_t init_icr_writes = 0, sipi_icr_writes = 0;
    std::uint64_t init_targets_queued = 0, sipi_targets_queued = 0, sipi_targets_applied = 0;
    std::uint32_t sipi_selected_mask = 0, sipi_queued_mask = 0, sipi_applied_mask = 0;
    std::uint32_t init_selected_mask = 0, init_queued_mask = 0, init_applied_mask = 0;
  };
  struct StartupTrace {
    std::uint64_t init_queued = 0, init_applied = 0;
    std::uint64_t sipi_selected = 0, sipi_queued = 0, sipi_applied = 0;
    unsigned last_sipi_vector = 0;
  };
  struct PciConfigEvidence {
    std::uint64_t selector_writes = 0, data_reads = 0;
    std::uint64_t bus_scan_attempts = 0, ecam_reads = 0;
    std::uint64_t write_attempts = 0, writes_routed = 0, writes_rejected = 0;
    std::uint64_t ecam_write_attempts = 0, ecam_writes_routed = 0, ecam_writes_rejected = 0;
    std::uint64_t malformed = 0, selector_disabled = 0, absent_function = 0, read_only = 0;
    struct Access {
      std::uint32_t selector, value;
      unsigned port, width;
      std::uint64_t mmio_address = 0;
      unsigned register_offset = 0;
    };
    std::optional<Access> first_data_read, first_write_attempt, first_write_routed, first_write_rejected;
    std::optional<Access> first_ecam_read, first_ecam_write;
  };
  struct HalEvidence {
    std::uint64_t acpi_pm_timer_reads = 0;
    std::uint32_t lapic_lvt_timer_written_mask = 0;
    std::uint32_t lapic_initial_count_written_mask = 0;
  };
  struct RtcEvidence {
    unsigned selected_register, register_a, register_b, register_c;
    bool nmi_masked;
    std::uint64_t irq8_assertions, data_writes;
    std::uint64_t irq8_acknowledgements;
    std::uint32_t irq8_redirection_low;
    std::uint64_t irq8_delivered;
    unsigned periodic_base_hz, periodic_max_hz, periodic_hz;
    std::uint64_t register_c_reads, irq8_deassertions_without_ack;
  };
  struct LoopTiming {
    std::uint64_t samples = 0, last_ns = 0;
    unsigned last_steps = 0;
  };
  // Page fills retired by the secondary dispatchers. A burst is one hold of
  // the bus; a page is one operator call, whole or the rest of a started
  // page. One burst in sixty-four is timed on the host clock.
  struct ZeroFillStats {
    std::uint64_t bursts = 0, pages = 0, steps = 0, extended_bursts = 0;
    std::uint64_t coordinator_bursts = 0, coordinator_extra_steps = 0;
    std::uint64_t worker_bursts = 0, worker_extra_steps = 0;
    std::uint64_t sampled_bursts = 0, sampled_pages = 0, sampled_ns = 0;
    unsigned largest_burst_pages = 0;
    // Laplace 10: regions of more than one page published as one transformation, and their pages.
    std::uint64_t regions = 0, region_pages = 0, region_steps = 0;
    unsigned largest_region_pages = 0;
  };
  struct SecondaryCryptoWork {
    cosmic_pc::Cpu::Sha256LoopStats sha256{};
    std::array<cosmic_pc::Cpu::Sha256RejectSample,cosmic_pc::CpuTopology::kMaxLogical> first_sha256_reject{};
    std::uint64_t pe_checksum_steps = 0, mulx_adx_batches = 0, laplace_products = 0, laplace_carry_words = 0;
    std::uint64_t mulx_adx_code_checks = 0, mulx_adx_code_cache_hits = 0;
    cosmic_pc::Cpu::CiMulSub32Stats ci_mulsub32{};
    void add(const cosmic_pc::Cpu& cpu) noexcept {
      const auto& current = cpu.sha256_loop_stats();
      sha256.attempts += current.attempts;
      sha256.batches += current.batches;
      sha256.blocks += current.blocks;
      sha256.steps += current.steps;
      sha256.arm_sha2_blocks += current.arm_sha2_blocks;
      sha256.cross_page_blocks += current.cross_page_blocks;
      sha256.memory_rejects += current.memory_rejects;
      for (unsigned i=0;i<sha256.memory_reject_counts.size();++i)
        sha256.memory_reject_counts[i] += current.memory_reject_counts[i];
      auto& first=first_sha256_reject[cpu.apic_id()];
      if (!first.operand && current.first_memory_reject.operand) first=current.first_memory_reject;
      sha256.signature_rejects += current.signature_rejects;
      sha256.deadline_rejects += current.deadline_rejects;
      sha256.host_ns += current.host_ns;
      pe_checksum_steps += cpu.pe_checksum_stats().steps;
      mulx_adx_batches += cpu.mulx_adx_chain_batches();
      mulx_adx_code_checks += cpu.mulx_adx_code_checks();
      mulx_adx_code_cache_hits += cpu.mulx_adx_code_cache_hits();
      ci_mulsub32 += cpu.ci_mulsub32_stats();
      laplace_products += cpu.laplace_products();
      laplace_carry_words += cpu.laplace_carry_words();
    }
  };
  struct RamViewStats {
    std::uint64_t blocks = 0, steps = 0, conflicts = 0;
    void add(const RamViewStats& other) noexcept {
      blocks += other.blocks;
      steps += other.steps;
      conflicts += other.conflicts;
    }
  };
  struct alignas(64) BusWaitStats {
    std::uint64_t grants = 0, samples = 0, contended = 0, wait_ns = 0, max_ns = 0;
  };
  struct ThreadedSmpStats {
    std::uint64_t joint_attempts = 0, joint_waves = 0, joint_steps = 0, joint_projected = 0;
    std::uint64_t joint_mixed = 0;
    std::uint64_t joint_squares = 0, joint_reference_squares = 0, joint_levels = 0;
    unsigned joint_mask = 0, joint_peak = 0;
    using Stops=std::array<std::uint64_t,static_cast<unsigned>(cosmic_pc::Cpu::JointStop::Count)>;
    Stops joint_common{}, joint_frontier{};
    std::array<std::uint64_t,257> joint_common_bytes{};
    std::uint64_t joint_common_attempts=0, joint_frontier_attempts=0, joint_detached=0;
    std::uint64_t joint_fill_steps=0, joint_fill_bytes=0, joint_decoded_steps=0, joint_full=0;
    std::uint64_t joint_frontier_full=0;
    unsigned joint_last_mask=0;
    std::uint64_t joint_stream_steps=0, joint_split_lanes=0, joint_single_lanes=0;
    std::uint64_t dispatches = 0, guest_steps = 0, pause_yields = 0;
    std::uint64_t coordinator_shared_bus_rounds = 0;
    std::uint64_t multi_worker_dispatches = 0, multi_worker_guest_steps = 0;
    std::uint64_t over_budget_dispatches = 0, over_budget_steps = 0;
    std::uint64_t bus_backoffs = 0, bus_backoff_rounds = 0, worker_private_steps = 0;
    unsigned last_workers = 0, peak_workers = 0;
  };
  // RAM lanes (lane_bus.hpp): processors run without the control bus while
  // they touch only their registers and ordinary RAM pages.
  struct RamLaneStats {
    std::uint64_t runs = 0, steps = 0, escalations = 0, bus_requests = 0, state_stops = 0, refusals = 0;
    std::uint64_t bus_lane_waits = 0, promotions = 0, batch_handoffs = 0;
    std::uint64_t entry_waits = 0, rep_batches = 0, rep_elements = 0;
    std::uint64_t bus_forms = 0;
  };
  struct ParallelResidentRamStats {
    std::uint64_t attempts = 0, fewer_than_two_ready = 0, pending_events = 0;
    std::uint64_t short_windows = 0, insufficient_cached_readers = 0;
    std::uint64_t no_cached_candidate = 0, one_cached_candidate = 0, register_only_candidates = 0;
    std::uint64_t prepare_rejections = 0, data_rejections = 0, retirement_rejections = 0;
    std::uint64_t unavailable_workers = 0, batches = 0, steps = 0, reads = 0;
    std::array<std::uint64_t, cosmic_pc::CpuTopology::kMaxLogical> reads_by_processor{};
  };

 private:
  std::unique_ptr<KdSerial> kd_serial_;
  struct Pic {
    std::uint8_t vector=0x08, mask=0xff, irr=0, isr=0, stage=0;
    bool expect_icw4=false,read_isr=false;
    void command(std::uint8_t v){
      if(v&0x10){
        stage=2;expect_icw4=bool(v&1);irr=isr=0;mask=0;
      }else if((v&0x18)==0x08){
        if((v&3)==2)read_isr=false;
        else if((v&3)==3)read_isr=true;
      }else if(v&0x20) {
        if((v&0x60)==0x60)isr&=std::uint8_t(~(1u<<(v&7)));
        else if(isr) {
          for(unsigned n=0;n<8;++n)if(isr&(1u<<n)){
            isr&=std::uint8_t(~(1u<<n));break;
          }
        }
      }
    }
    void data(std::uint8_t v){
      if(stage==2) {vector=v&0xf8U;stage=3;}
      else if(stage==3)stage=expect_icw4?4:0;
      else if(stage==4)stage=0;
      else mask=v;
    }
    std::uint8_t status() const {return read_isr?isr:irr;}
    std::uint8_t pending() const { return pending(irr); }
    std::uint8_t pending(std::uint8_t requests) const {
      const auto candidates=unsigned(requests&~mask);
      if(!candidates)return 0;
      for(unsigned n=0;n<8;++n)if(candidates&(1u<<n)){
        // A currently serviced IRQ blocks requests at equal/lower priority.
        if(isr) {
          unsigned first=0;
          while(first<8&&!(isr&(1u<<first)))++first;
          if(n>=first)continue;
        }
        return std::uint8_t(n+1);
      }
      return 0;
    }
    void accepted(unsigned line) {
      irr&=std::uint8_t(~(1u<<line));isr|=std::uint8_t(1u<<line);
    }
  };
  struct Pit {
    std::uint32_t reload=0,counter=0;
    std::uint16_t latch=0,staging=0;
    unsigned access=3,mode=2,phase=0,read_phase=0;
    bool enabled=false,latch_valid=false;
    bool command(std::uint8_t v){
      if((v>>6)!=0)return false; // channel0 only
      if(((v>>4)&3)==0){latch=std::uint16_t(counter);latch_valid=true;read_phase=0;return true;}
      auto selected_mode=(v>>1)&7U;
      if(selected_mode>=6)selected_mode-=4;
      if((v&1)|| (selected_mode!=0&&selected_mode!=2&&selected_mode!=3))return false;
      access=(v>>4)&3;mode=selected_mode;
      enabled=false;phase=0;read_phase=0;latch_valid=false;return true;
    }
    void commit(std::uint16_t raw){reload=raw?raw:65536U;counter=reload;enabled=true;}
    void data(std::uint8_t value){
      if(access==1)commit(value);
      else if(access==2)commit(std::uint16_t(value)<<8);
      else if(phase++%2==0)staging=value;
      else commit(std::uint16_t(staging|(std::uint16_t(value)<<8)));
    }
    std::uint8_t read(){
      const auto value=std::uint16_t(latch_valid?latch:counter);
      if(access==2){latch_valid=false;return std::uint8_t(value>>8);}
      if(access==1){latch_valid=false;return std::uint8_t(value);}
      const auto result=read_phase++%2?std::uint8_t(value>>8):std::uint8_t(value);
      if(read_phase%2==0)latch_valid=false;
      return result;
    }
    bool tick(){
      if(counter) --counter;
      if(counter)return false;
      if(mode==0)enabled=false;
      else counter=reload;
      return true;
    }
    void advance_without_irq(std::uint64_t clocks){
      if(clocks<counter){
        counter-=static_cast<std::uint32_t>(clocks);
      }else if(mode==0){
        counter=0;
        enabled=false;
      }else{
        counter=reload-static_cast<std::uint32_t>((clocks-counter)%reload);
      }
    }
  };

  cosmic_pc::PcMachine& pc_;
  std::unique_ptr<TpmCrb> tpm_crb_;
  std::function<AcpiC06::TpmLog()> tpm_log_;
  const unsigned cpu_clock_ratio_;
  const std::uint64_t firmware_cycles_per_second_;
  std::uint64_t tsc_cycles_per_second_;
  unsigned cpu_cycle_phase_ = 0;
  std::uint64_t cpu_cycles_ = 0;
  std::uint64_t firmware_tsc_remainder_ = 0, active_tsc_remainder_ = 0;
  std::optional<Ps2Keyboard> keyboard_;
  Ps2Mouse mouse_;
  bool aux_command_ = false, aux_test_reply_ = false;
  // 0xD2/0xD3 place the next data byte in the output buffer as if the
  // keyboard (D2) or the auxiliary device (D3) had sent it. Linux uses D3 to
  // tell a PS/2 controller from an AT one and to test IRQ12 delivery.
  bool loop_command_ = false, loop_aux_ = false, loop_signaled_ = false;
  std::optional<std::uint8_t> loop_reply_;
  bool loop_irq() const {
    return keyboard_ && loop_reply_ && !loop_signaled_ &&
           (keyboard_->configuration() & (loop_aux_ ? 2U : 1U));
  }
  bool aux_ready() const {
    return keyboard_ && !(keyboard_->configuration() & 0x20) && mouse_.ready();
  }
  bool aux_irq() const {
    return aux_ready() && !keyboard_->has_data() && !aux_test_reply_ && !loop_reply_ &&
           (keyboard_->configuration() & 2) && mouse_.needs_irq();
  }
  std::function<std::optional<std::uint32_t>(std::uint16_t,unsigned)> prior_in_;
  std::function<bool(std::uint16_t,unsigned,std::uint32_t)> prior_out_;
  decltype(cosmic_pc::Cpu::pio_batch_limit_hook) prior_pio_batch_limit_;
  decltype(cosmic_pc::Cpu::pio_batch_transfer_hook) prior_pio_batch_transfer_;
  std::function<bool(std::uint64_t)> prior_mmio_claim_;
  std::function<bool(std::uint64_t,std::size_t)> prior_mmio_range_claim_;
  std::function<std::optional<std::uint8_t>(std::uint64_t)> prior_mmio_read_;
  std::function<bool(std::uint64_t,std::uint8_t)> prior_mmio_write_;
  decltype(cosmic_pc::Cpu::mmio_read32_hook) prior_mmio_read32_;
  decltype(cosmic_pc::Cpu::mmio_write32_hook) prior_mmio_write32_;
  decltype(cosmic_pc::Cpu::mmio_read64_hook) prior_mmio_read64_;
  decltype(cosmic_pc::Cpu::mmio_write64_hook) prior_mmio_write64_;
  std::function<void()> prior_tick_;
  std::function<unsigned(unsigned)> prior_batch_limit_;
  std::function<void(unsigned)> prior_batch_advance_;
  std::function<unsigned(unsigned)> prior_idle_advance_;
  std::function<void()> prior_reset_;
  AcpiC06::ResetReason reset_reason_=AcpiC06::ResetReason::ColdBoot;
  bool firmware_boot_seen_=false;
  std::function<void()> prior_timestamp_read_;
  decltype(cosmic_pc::Cpu::tsc_deadline_read_hook) prior_deadline_read_;
  decltype(cosmic_pc::Cpu::tsc_deadline_write_hook) prior_deadline_write_;
  decltype(cosmic_pc::Cpu::after_timestamp_write_hook) prior_timestamp_write_;
  bool deadline_hooks_attached_ = false;
  ClockSource clock_source_;
  Clock::time_point clock_sample_;
  std::uint64_t active_clock_ns_=0,active_clock_ticks_=0,clock_tick_remainder_=0;
  bool clock_pacing_enabled_ = false;
  std::uint64_t watchdog_check_tick_ = UINT64_MAX;
  std::uint64_t watchdog_rearm_tick_ = 0, watchdog_credit_ns_ = 0, watchdog_excluded_ns_ = 0;
  std::uint64_t watchdog_preventions_ = 0, clock_timeout_deliveries_ = 0;
  // Translated-block cache governor. Zero leaves every processor's cache alone.
  std::uint64_t jit_cache_budget_bytes_ = 0, jit_cache_check_steps_ = 0, jit_cache_check_interval_ = 32'000'000;
  JitCacheGovernorStats jit_cache_stats_{};
  std::array<std::uint64_t, kJitCacheProcessors> jit_cache_activity_{};
  // Guest work clock. Zero keeps host time as the only source of active time.
  std::uint64_t work_clock_steps_per_second_ = 0;
  unsigned work_clock_turn_steps_ = kWorkClockTurnSteps;
  std::uint64_t work_clock_steps_sample_ = 0, work_clock_credit_ns_ = 0, work_clock_credit_remainder_ = 0;
  std::uint64_t work_clock_stalled_ns_ = 0;
  WorkClockStats work_clock_stats_{};
  unsigned clock_polls_=0;
  bool active_clock_enabled_=false,active_clock_running_=false,clock_attached_=false;
  bool target_projection_hook_ = false;
  bool timestamp_hook_attached_=false;
  ClockStart clock_start_ = ClockStart::Immediate;
  bool waiting_for_guest_mode_ = false;
  bool guest_supervisor_enabled_ = false, supervisor_regular_grant_due_ = false;
  GuestSupervisorStats guest_supervisor_;
  Pic master_{},slave_{};
  std::unique_ptr<AtaC07> ata_;
  std::unique_ptr<AtaC07> data_ata_;
  std::unique_ptr<AtapiCdrom> optical_;
  std::unique_ptr<QssdNvmeInstaller> installer_nvme_;
  bool measure_linux_io_ = false;
  std::uint64_t nvme_service_ns_ = 0, nvme_service_peak_ns_ = 0;
  std::atomic<std::uint64_t> expired_bus_waits_{0};
  std::unique_ptr<QssdAhci> qssd_ahci_;
  PrimeStorageTrace storage_trace_;
  bool qssd_nvme_ = false;
  std::unique_ptr<QssdUsb3Installer> installer_usb3_;
  std::unique_ptr<VirtioNet> nic_;  // virtio-net with user-mode NAT, only when a session asks
  std::unique_ptr<VirtioSound> snd_;  // virtio-snd, only when a session asks
  std::unique_ptr<VirtioBalloon> bal_;  // informe de páginas libres hacia la QRAM
  // reverseGPU (puente gráfico, Vulkan por Venus): ranura PCI 4. BAR0 en la ventana PCI;
  // la memoria de la tarjeta (BAR2) es un tramo alto de la QRAM de la máquina.
  static constexpr unsigned kReverseGpuSlot = 4;
  static constexpr std::uint64_t kReverseGpuBar0 = 0xe1600000ULL;
  static constexpr std::uint64_t kReverseGpuBar2 = 0xe1c00000ULL;
  static constexpr std::uint64_t kReverseGpuHostmem = 4ULL * 1024 * 1024;
  std::unique_ptr<puente::ReverseGpu<cosmic_pc::MemoryFabric>> rgpu_;
  std::pair<std::uint64_t,std::uint64_t> prior_device_memory_{};
 public:
  // reverseGPU's QRAM window for an address space: a power of two, aligned, in high
  // RAM, up to 8 GiB. {0,0} without enough high RAM.
  static std::pair<std::uint64_t,std::uint64_t> reverse_gpu_window(std::uint64_t top) noexcept {
    constexpr auto legacy = cosmic_pc::PcMachine::kLegacyPhysicalLimit;
    if(top<=legacy+(256ULL<<20))return {0,0};
    std::uint64_t bytes=8ULL<<30;
    while(bytes>(64ULL<<20)&&(top-legacy)/4<bytes)bytes>>=1;
    const auto base=(top-bytes)/bytes*bytes;
    return base>=legacy?std::pair{base,bytes}:std::pair<std::uint64_t,std::uint64_t>{0,0};
  }
 private:
  bool pc_details_=false;  // see set_pc_details
  std::uint16_t pm_enable_mask() const noexcept {
    return AcpiC06::timer_event | (pc_details_ ? AcpiC06::power_event | AcpiC06::sleep_event : 0U);
  }
  std::uint64_t power_presses_=0, power_acks_=0, directed_eois_=0, level_releases_=0;
  std::uint64_t suppressed_eois_=0, level_resets_=0;
  std::unique_ptr<LaplaceDma> joint_dma_;
  std::unique_ptr<GuestGpuC08> gpu_;
  bool prior_pci_reservation_=false;
  std::array<std::uint8_t,256> ata_cfg_{};
  std::array<std::uint64_t, GuestGpuC08::pci_device + 1> pci_clock_samples_{};
  std::uint64_t ata_irq_delivered_=0;
  std::uint64_t atapi_irq_delivered_=0;
  HpetC06 hpet_;
  Pit pit_{},pit2_{};
  unsigned pit_phase_=0;
  std::uint8_t speaker_control_=0;
  std::uint32_t pci_selector_=0;
  PciConfigEvidence pci_config_evidence_{};
  PciConfigWriteJournal pci_config_write_journal_;
  HalEvidence hal_evidence_{};
  static constexpr unsigned kRtcLine = 8;
  static constexpr std::uint8_t kRtcPeriodic=0x40, kRtcIrq=0x80, kRtcSet=0x80;
  static constexpr std::array<std::uint8_t,8> kRtcCalendar{{0,2,4,6,7,8,9,0x32}};
  std::array<std::uint8_t,128> cmos_ram_{};
  std::uint8_t cmos_index_=0,rtc_a_=0x26,rtc_b_=0x02,rtc_c_=0;
  std::time_t rtc_utc_offset_=0;
  RtcClock rtc_clock_ = RtcClock::Standard;
  unsigned rtc_periodic_hz_ = 0;
  std::uint64_t rtc_periodic_epoch_ = 0, rtc_next_periodic_tick_ = UINT64_MAX;
  std::uint64_t rtc_irq8_assertions_=0,rtc_data_writes_=0;
  std::uint64_t rtc_irq8_acknowledgements_=0, rtc_irq8_delivered_=0;
  std::uint64_t rtc_c_reads_=0, rtc_irq8_deassertions_without_ack_=0;
  std::array<std::uint8_t,256> host_cfg_{},isa_cfg_{};
  std::uint16_t pm_control_=0x0001; // SCI_EN: firmware starts in ACPI mode.
  std::uint16_t pm_status_=0,pm_enable_=0;
  bool sci_active_=false;
  bool powered_off_=false;
  bool sleeping_=false;
  std::uint64_t sleep_presses_=0, sleep_entries_=0;
  bool ferr_was_asserted_=false;
  std::uint64_t ticks_=0,irq_delivered_=0,pit_irqs_=0,apic_irqs_=0,sci_irqs_=0;
  std::uint64_t pit_irq_signals_=0,pit_irq_coalesced_=0;
  static constexpr std::uint32_t kLvtMasked=1U<<16;
  static constexpr std::uint32_t kTimerModeMask=3U<<17, kTscDeadlineMode=2U<<17;
  static constexpr std::uint64_t kClockHz = cosmic_pc::PcMachine::kVirtualCyclesPerSecond;
  static constexpr std::uint64_t kClockMinTicks = (kClockHz * 10 + 999) / 1000;
  static constexpr std::uint64_t kClockMaxTicks = (kClockHz * 40 + 999) / 1000;
  static constexpr std::uint64_t kClockForegroundSteps = 4096;
  static constexpr std::uint64_t kWatchdogCreditNs = 5'000'000;
  static constexpr unsigned kTimer=0,kLint0=3,kLint1=4,kError=5;
  // Local state is private to one x86 logical processor. The I/O APIC,
  // devices, E820 map, and Ether-backed RAM belong to the whole machine.
  struct PendingWrite {
    std::uint64_t aligned = 0;
    std::uint32_t value = 0;
    std::uint8_t bytes = 0;
  };
  // IRR and ISR are read on every eligible CPU tick. Recompute the priority
  // only when an interrupt is queued or the current highest vector is removed.
  class ApicPriorityVectors {
   public:
    void set(unsigned vector) {
      bits_.set(vector);
      highest_ = std::max(highest_, vector);
    }
    void reset(unsigned vector) {
      bits_.reset(vector);
      if (vector != highest_) return;
      highest_ = 0;
      if (bits_.none()) return;
      while (vector > 16) {
        --vector;
        if (bits_[vector]) {
          highest_ = vector;
          return;
        }
      }
    }
    unsigned highest() const noexcept { return highest_; }
    const std::bitset<256>& bits() const noexcept { return bits_; }

   private:
    std::bitset<256> bits_;
    unsigned highest_ = 0;
  };
  struct LocalApic {
    explicit LocalApic(cosmic_pc::Cpu* processor = nullptr) : cpu(processor) {
      lvt.fill(kLvtMasked);
    }
    cosmic_pc::Cpu* cpu;
    bool started = false, init_pending = false, nmi_pending = false;
    std::optional<std::uint8_t> startup_vector;
    std::uint32_t svr = 0xff, ldr = 0, dfr = 0xffffffffU;
    std::uint32_t esr = 0, errors = 0, icr_low = 0, icr_high = 0;
    std::array<std::uint32_t,6> lvt{};
    std::uint32_t timer_reload = 0, divider = 0;
    std::uint64_t timer_cycles = 0, last_tick = 0;
    std::uint64_t tsc_deadline = 0;
    LapicTimerCounters timer_counters;
    ApicPriorityVectors pending, in_service;
    ApicPriorityVectors pending_clock;
    std::bitset<256> deferred_clock;
    bool clock_eoi_valid = false, watchdog_counted = false;
    std::uint64_t clock_eoi_tick = 0, clock_eoi_steps = 0;
    void queue_interrupt(unsigned vector, bool is_clock = false) {
      if (is_clock) {
        // When IRR coalesces different sources, an unrelated IRQ must stay eligible.
        if (!pending.bits().test(vector)) pending_clock.set(vector);
      } else {
        pending_clock.reset(vector);
        deferred_clock.reset(vector);
      }
      pending.set(vector);
    }
    // A nested interrupt must have a higher priority class than the interrupted one.
    struct Delivery { std::uint64_t id=0, tick=0, steps=0, interrupted_rip=0; bool clock=false; };
    std::array<Delivery,16> delivery_by_priority{};
    unsigned last_irq_vector = 0;
    std::uint64_t last_irq_interrupted_rip = 0;
    std::bitset<256> pending_level, in_service_level, pending_ata, pending_atapi, pending_sci, pending_rtc;
    PendingWrite mmio_pending;
  };
  static constexpr auto kMaxProcessors = cosmic_pc::CpuTopology::kMaxLogical;
  static_assert(kMaxProcessors <= 32);
  std::uint32_t armed_deadlines_ = 0;
  TscDeadlineStats deadline_stats_;
  static constexpr unsigned kMinParallelLoopSteps = 128;
  static constexpr unsigned kMixedParallelLoopSteps = 1024;
  static constexpr auto kParallelLoopAccess = cosmic_pc::Cpu::EtherLoopAccess::ReadOnlyRam;
  std::array<std::unique_ptr<cosmic_pc::Cpu>, kMaxProcessors> secondary_cpus_{};
  std::array<LocalApic, kMaxProcessors> apics_;
  std::atomic<bool> windows_probe_enabled_{false};
  WindowsBootReadiness userspace_before_init_;
  std::array<LapicVectorStats, 256> lapic_vectors_{};
  std::array<RamViewStats, kMaxProcessors> ram_views_before_init_{};
  std::array<BusWaitStats, kMaxProcessors> bus_wait_{};
  std::array<std::uint64_t, kMaxProcessors> retired_before_init_{};
  cosmic_pc::retirement::BlockTotals translated_families_before_init_{};
  std::array<std::uint64_t, kMaxProcessors> ether_steps_before_init_{};
  std::array<std::uint64_t, kMaxProcessors> state_vector_steps_before_init_{};
  std::array<cosmic_pc::Cpu::StateVectorInterpreterStats, kMaxProcessors> interpreter_before_init_{};
  SecondaryCryptoWork secondary_crypto_before_init_{};
  StartupIpis startup_ipis_{};
  std::array<StartupTrace, kMaxProcessors> startup_trace_{};
  InfiniteCoreSmp infinite_core_smp_{0};
  std::array<std::uint32_t, kMaxProcessors> infinite_core_worker_lanes_{};
  unsigned processor_count_ = 1;
  // Highest AP ever targeted by startup, plus one. The BSP is always in range.
  // Untouched APs have no work or pending startup. Keep every visited AP in
  // range, including after another INIT, to retain its retired step history.
  unsigned startup_extent_ = 1;
  const bool experimental_mixed_smp_;
  bool threaded_smp_enabled_ = false;
  bool ether_branches_attached_ = false;
  cosmic_pc::Cpu::LaplaceCycleMode laplace_cycle_mode_ = cosmic_pc::Cpu::LaplaceCycleMode::Off;
  bool evolution_law_ = true, evolution_law_attached_ = false, prior_evolution_law_ = true;
  bool prior_laplace_rsa_only_ = false;
  bool law_composer_ = false, law_composer_attached_ = false, prior_law_composer_ = false;
  bool rule_transfer_ = false;
  // Third chain: a processor waiting on a cause takes no turns until the
  // cause can have changed. See Cpu::describe_wait.
  enum class WaitEnd : unsigned char { Cell, Interrupt, Horizon, Run, Count };
  struct CausalPark {
    cosmic_pc::Cpu::CausalWait wait;
    std::optional<cosmic_pc::Cpu::CausalWait> candidate;
    std::uint64_t candidate_steps = 0;
    std::array<mundo_x::state::BridgeX::Id, cosmic_pc::Cpu::CausalWait::kMaxCells> dependency{};
    unsigned polls = 0;
    bool active = false, told = false;
    std::uint64_t parks = 0, polls_parked = 0, told_by_bridge = 0;
    std::array<std::uint64_t, static_cast<std::size_t>(WaitEnd::Count)> ended{};
  };
  std::array<CausalPark, kMaxProcessors> causal_park_{};
  bool causal_wait_enabled_ = false;
  // A parked processor is looked at again after this many polls whatever its
  // cells say: a bound on what a dependency nobody described could cost.
  static constexpr unsigned kCausalHorizonPolls = 1024;
  cosmic_pc::Cpu::LaplaceCycleMode prior_laplace_mode_ = cosmic_pc::Cpu::LaplaceCycleMode::Off;
  bool laplace_mode_attached_ = false;
  bool quantum_attached_ = false, prior_quantum_ = false;
  std::unique_ptr<LaplaceStream> laplace_stream_;
  mutable std::mutex laplace_stream_lock_;
  unsigned worker_limit_ = kMaxProcessors;
  unsigned next_serial_cpu_ = 0, next_native_job_ = 0, next_threaded_job_ = 0;
  std::array<std::uint64_t, kMaxProcessors> paused_at_steps_{};
  std::bitset<kMaxProcessors> parked_processors_, parked_irq_processors_, wake_pending_;
  std::array<unsigned, kMaxProcessors> wake_budget_{};
  std::optional<unsigned> faulted_processor_;
  std::shared_ptr<SmpWorkers> workers_;
  std::unique_ptr<EtherX86Sessions> ether_x86_sessions_;
  ThreadedSmpStats threaded_smp_stats_;
  struct alignas(64) RamLaneCounters {
    std::atomic<std::uint64_t> runs{0}, steps{0}, escalations{0}, bus_requests{0}, state_stops{0}, refusals{0};
    std::atomic<std::uint64_t> bus_forms{0};  // escalations the Mundo X plan saw coming (no exception)
    std::atomic<std::uint64_t> promotions{0}, batch_handoffs{0}, entry_waits{0};
    std::atomic<std::uint64_t> rep_batches{0}, rep_elements{0};
  };
  RamLaneCounters ram_lane_counters_;
  std::uint64_t ram_lane_bus_waits_ = 0;
  // Always on: every processor runs on its own RAM lane.
  bool ram_lanes_ = true;
  unsigned bus_only_streak_=0, bus_retry_rounds_=0;
  bool adaptive_bus_=false;
  // Android measures worker versus coordinator windows outside the board.
  // During a worker window keep the group available, even if few register
  // steps are private. IRQ, thermal and PAUSE handoffs still take precedence.
  bool session_selects_bus_=false;
  // Price only comparable CPU work. Every worker returns before this
  // state is read. There is no sampling of register contents or addresses.
  bool learn_width_=true;
  bool price_bus_=true, probe_bus_=true;
  std::uint64_t probe_dispatches_=0;
  struct Scale {
    unsigned extent=0, lanes=0, winner=0, samples=0, hold=0, last_winner=0;
    std::uint64_t trials[3]{}, best_ns=0, elections=0, reduced=0;
    unsigned request(unsigned cap) const {
      return extent==cap && lanes>=2 ? lanes : cap;
    }
    void clear() { extent=lanes=winner=samples=hold=0; }
    void record(unsigned cap,unsigned active,std::uint64_t steps,std::uint64_t ns) {
      if(cap<=2) return;
      if(extent!=cap) {
        clear();
        extent=cap;
        lanes=cap;
      }
      if(active<cap) ++reduced;
      if(hold) {
        if(!--hold) clear();
        return;
      }
      if(!steps || ns>10000000 || active<2) return;
      trials[samples++]=ns*65536/steps;
      if(samples!=3) return;
      samples=0;
      std::sort(std::begin(trials),std::end(trials));
      const auto cost=trials[1];
      if(!winner || cost<best_ns) {
        best_ns=cost;
        winner=lanes;
      }
      if(lanes>2) { lanes=std::max(2U,lanes/2);return; }
      lanes=last_winner=winner;
      ++elections;
      hold=48;
    }
  } host_scale_;
  std::uint64_t aligned_turns_=0, private_retries_=0;
  std::uint64_t parallel_register_batches_ = 0, parallel_register_steps_ = 0;
  std::uint64_t parallel_register_continuations_ = 0;
  std::uint64_t parallel_mixed_register_steps_ = 0;
  std::uint64_t parallel_ram_batches_ = 0, parallel_ram_steps_ = 0;
  ParallelResidentRamStats parallel_resident_ram_{};
  std::uint64_t parallel_mixed_batches_ = 0;
  std::uint64_t secondary_store_batches_ = 0, secondary_store_steps_ = 0;
  std::uint64_t secondary_rep_elements_ = 0, secondary_rep_bytes_ = 0;
  std::uint64_t secondary_scan_steps_ = 0;
  std::uint64_t secondary_shift_steps_ = 0, secondary_zero_steps_ = 0, secondary_multiply_steps_ = 0;
  std::uint64_t paired_loop_blocks_ = 0, paired_loop_steps_ = 0;
  std::uint64_t sleeping_peer_ci_rows_ = 0, sleeping_peer_ci_steps_ = 0;
  std::uint64_t worker_loop_blocks_ = 0, worker_loop_steps_ = 0;
  std::uint64_t loop_timing_attempts_ = 0;
  LoopTiming loop_timing_{};
  ZeroFillStats zero_fill_stats_{};
  unsigned zero_fill_burst_pages_ = 1;
  bool zero_fill_region_ = false;
  unsigned longest_parallel_register_slice_ = 0;
  bool prior_local_apic_=false;
  const std::uint64_t* prior_clock_ = nullptr;
  cosmic_pc::CpuTopology prior_topology_;
  unsigned prior_apic_id_ = 0;
  std::uint32_t ioapic_select_=0;
  std::uint8_t ioapic_id_=0;
  std::array<std::uint32_t,24> io_redir_low_{},io_redir_high_{};
  std::array<std::uint8_t,24> io_remote_vector_{};
  std::array<std::uint32_t,24> io_remote_targets_{};
  LocalApic& bsp() noexcept { return apics_[0]; }
  const LocalApic& bsp() const noexcept { return apics_[0]; }

  static std::uint32_t part_mask(unsigned width){
    return width==4?UINT32_MAX:(std::uint32_t(1)<<(width*8))-1;
  }
  static std::uint8_t bcd(unsigned n){return std::uint8_t((n/10)*16+(n%10));}
  static void config32(std::array<std::uint8_t,256>& bytes,unsigned at,std::uint32_t v){
    for(unsigned i=0;i<4;++i)bytes[at+i]=std::uint8_t(v>>(8*i));
  }
  static void build_config(std::array<std::uint8_t,256>& b,std::uint16_t device,
                           std::uint8_t type){
    b.fill(0);
    config32(b,0,(std::uint32_t(device)<<16)|0x1b36U); // synthetic vendor
    b[8]=1;b[10]=type;b[11]=0x06; // host/ISA bridge class
    b[0x0e]=0; // Single-function bridge.
  }
  void reset_devices(){
    if(kd_serial_)kd_serial_->reset();
    guest_supervisor_ = {};
    supervisor_regular_grant_due_ = false;
    if(keyboard_) keyboard_->reset();
    mouse_ = {}; aux_command_ = aux_test_reply_ = false;
    loop_command_ = loop_aux_ = loop_signaled_ = false; loop_reply_.reset();
    master_=Pic{};slave_=Pic{};slave_.vector=0x70;
    pit_=Pit{};pit2_=Pit{};pit_phase_=0;speaker_control_=0;pci_selector_=0;
    hpet_ = HpetC06{};
    pci_config_evidence_ = {};
    hal_evidence_ = {};
    rtc_c_reads_=rtc_irq8_deassertions_without_ack_=0;
    cmos_index_=rtc_c_=0;rtc_a_=0x26;rtc_b_=0x02;pm_control_=0x0001;powered_off_=false;
    pm_status_=pm_enable_=0;sci_active_=false;
    power_presses_=power_acks_=directed_eois_=level_releases_=suppressed_eois_=level_resets_=0;
    ferr_was_asserted_=false;pc_.cpu.set_x87_ignne(false);
    cpu_cycles_=ticks_=irq_delivered_=pit_irqs_=apic_irqs_=ata_irq_delivered_=atapi_irq_delivered_=sci_irqs_=0;
    pit_irq_signals_=pit_irq_coalesced_=0;
    cpu_cycle_phase_ = 0;
    firmware_tsc_remainder_ = active_tsc_remainder_ = 0;
    active_clock_enabled_=active_clock_running_=waiting_for_guest_mode_=false;
    active_clock_ns_=active_clock_ticks_=clock_tick_remainder_=0;
    clock_pacing_enabled_ = false;
    watchdog_check_tick_ = UINT64_MAX;
    watchdog_rearm_tick_ = watchdog_credit_ns_ = watchdog_excluded_ns_ = 0;
    watchdog_preventions_ = clock_timeout_deliveries_ = 0;
    jit_cache_check_steps_ = 0;
    jit_cache_activity_ = {};
    work_clock_steps_per_second_ = 0;
    work_clock_steps_sample_ = work_clock_credit_ns_ = work_clock_credit_remainder_ = 0;
    work_clock_stalled_ns_ = 0;
    work_clock_stats_ = {};
    clock_polls_=0;
    armed_deadlines_=0;
    deadline_stats_={};
    rtc_irq8_assertions_=rtc_irq8_acknowledgements_=rtc_irq8_delivered_=rtc_data_writes_=0;
    lapic_vectors_.fill({});
    rtc_schedule_periodic();
    if(ata_)ata_->reset();
    if(data_ata_)data_ata_->reset();
    if(optical_)optical_->reset();
    if(installer_nvme_)installer_nvme_->reset();
    if(qssd_ahci_)qssd_ahci_->reset();
    if(installer_usb3_)installer_usb3_->reset();
    if(nic_)nic_->reset();
    if(snd_)snd_->reset();
    if(bal_)bal_->reset();
    if(rgpu_){rgpu_->reset();rgpu_->place_bars(kReverseGpuBar0,rgpu_->machine_memory()?rgpu_->bar2():kReverseGpuBar2);}
    if(tpm_crb_)tpm_crb_->reset();
    if(gpu_)gpu_->reset(ticks_);
    pc_.cpu.set_apic_task_priority(0);
    bsp() = LocalApic{&pc_.cpu};
    bsp().started = true;
    for (unsigned id = 1; id < processor_count_; ++id) {
      secondary_cpus_[id]->reset_boot_family_counters();
      secondary_cpus_[id]->reset(0, 0);
      apics_[id] = LocalApic{secondary_cpus_[id].get()};
    }
    windows_probe_enabled_.store(false, std::memory_order_release);
    userspace_before_init_.reset();
    for (unsigned id = 0; id < processor_count_; ++id)
      apics_[id].cpu->configure_user_execution_probe(&WindowsBootReadiness::identify, &windows_probe_enabled_);
    ram_views_before_init_.fill({});
    bus_wait_.fill({});
    retired_before_init_.fill(0);
    ether_steps_before_init_.fill(0);
    translated_families_before_init_={};
    state_vector_steps_before_init_.fill(0);
    interpreter_before_init_.fill({});
    secondary_crypto_before_init_ = {};
    startup_ipis_ = {};
    startup_extent_ = 1;
    startup_trace_.fill({});
    // Full-topology authority, independent of worker count and serial fallback.
    const auto connected = static_cast<std::uint32_t>((std::uint64_t{1} << processor_count_) - 1);
    infinite_core_smp_ = InfiniteCoreSmp(connected);
    infinite_core_smp_.activate_bsp();
    infinite_core_worker_lanes_.fill(0);
    faulted_processor_.reset();
    next_serial_cpu_ = next_native_job_ = next_threaded_job_ = 0;
    parked_processors_.reset();
    parked_irq_processors_.reset();
    wake_pending_.reset();
    paused_at_steps_ = {};
    wake_budget_.fill(0);
    threaded_smp_stats_ = {};
    aligned_turns_=private_retries_=probe_dispatches_=0;
    probe_bus_=true;host_scale_={};
    bus_only_streak_=bus_retry_rounds_=0;
    parallel_register_batches_ = parallel_register_steps_ = 0;
    parallel_register_continuations_ = 0;
    parallel_mixed_register_steps_ = 0;
    parallel_ram_batches_ = parallel_ram_steps_ = 0;
    parallel_resident_ram_ = {};
    parallel_mixed_batches_ = 0;
    secondary_store_batches_ = secondary_store_steps_ = 0;
    secondary_rep_elements_ = secondary_rep_bytes_ = 0;
    secondary_scan_steps_ = 0;
    secondary_shift_steps_ = secondary_zero_steps_ = secondary_multiply_steps_ = 0;
    paired_loop_blocks_ = paired_loop_steps_ = worker_loop_blocks_ = worker_loop_steps_ = 0;
    sleeping_peer_ci_rows_ = sleeping_peer_ci_steps_ = 0;
    loop_timing_attempts_ = 0;
    loop_timing_ = {};
    zero_fill_stats_ = {};
    longest_parallel_register_slice_ = 0;
    ioapic_select_=0;
    ioapic_id_=std::uint8_t(AcpiC06::ioapic_id(processor_count_));
    io_redir_low_.fill(0x10000U);io_redir_high_.fill(0);
    io_remote_vector_.fill(0);
    io_remote_targets_.fill(0);
    build_config(host_cfg_,0x0001,0x00);
    pci_clock_samples_.fill(0);
    build_config(isa_cfg_,0x0002,0x01);
    if(ide_present()){
      ata_cfg_.fill(0);
      config32(ata_cfg_,0,(0xc071U<<16)|0x1b36U); // synthetic C07 PCI IDE
      ata_cfg_[4]=1; // PCI I/O space decode enabled
      ata_cfg_[8]=1; // revision
      ata_cfg_[9]=0; // both channels legacy compatibility, no bus mastering
      ata_cfg_[10]=0x01;ata_cfg_[11]=0x01; // PCI 0x0101 IDE controller
      // Legacy IDE decodes fixed ports and IRQ14/15, without PCI BARs or INTx.
      ata_cfg_[0x3c]=0xff;
    }
    // After a real PcMachine::reset, firmware RAM is new; republish the
    // same discovered tables and keep their E820-reserved addresses.
    install_firmware_input();
  }
  bool ide_present()const noexcept{return bool(ata_)||bool(optical_);}
  AtaC07* selected_ata() const noexcept {
    return data_ata_&&data_ata_->selected()?data_ata_.get():ata_.get();
  }
  static bool ide_port(std::uint16_t port) noexcept {
    return (port>=AcpiC06::primary_ide_ports&&port<AcpiC06::primary_ide_ports+8)||
           port==AcpiC06::primary_ide_control||AtapiCdrom::handles(port);
  }
  bool owned_port(std::uint16_t p) const {
    return (kd_serial_ && KdSerial::handles(p))||ide_port(p)||p==0x20||p==0x21||p==0xa0||p==0xa1||
           (p>=0x40&&p<=0x43)||p==0x61||(p>=0x70&&p<=0x71)||
           (p>=AcpiC06::pci_config_ports&&p<AcpiC06::pci_config_ports+8)||
           (p>=AcpiC06::pm_event_port&&p<AcpiC06::pm_timer_port+4);
  }
  bool pci_ecam_enabled() const noexcept {
    return gpu_ || installer_nvme_ || qssd_ahci_ || installer_usb3_ || nic_ || snd_ || bal_ || rgpu_;
  }
  static unsigned selected_pci_device(std::uint32_t selector) noexcept {
    if(!(selector & 0x80000000U) ||
       ((selector>>16)&255U)!=0 || ((selector>>8)&7U)!=0)
      return 32;
    return (selector>>11)&31;
  }
  std::array<std::uint8_t,256>* selected_pci(unsigned dev){
    if(dev==0)return &host_cfg_;
    if(dev==1)return &isa_cfg_;
    if(dev==2&&ide_present())return &ata_cfg_;
    return nullptr;
  }
  std::uint32_t pci_config_read(unsigned dev, unsigned offset, unsigned width) {
    if (offset + width > 256) {
      // A function with a PCI Express capability has the 4 KiB space; one with
      // no extended capability reads zero at 0x100. The others keep the
      // conventional 256 bytes, and nothing answers beyond them.
      const bool express = (installer_nvme_ && dev == QssdNvmeInstaller::pci_device) ||
                           (gpu_ && dev == GuestGpuC08::pci_device);
      return express ? 0 : part_mask(width);
    }
    if (qssd_ahci_ && dev == QssdAhci::pci_device)
      return qssd_ahci_->config(offset, width);
    if (installer_nvme_ && dev == QssdNvmeInstaller::pci_device)
      return installer_nvme_->config(static_cast<std::uint8_t>(offset), width);
    if (installer_usb3_ && dev == QssdUsb3Installer::pci_device)
      return installer_usb3_->config(static_cast<std::uint8_t>(offset), width);
    if (nic_ && dev == VirtioNet::pci_device)
      return nic_->config(static_cast<std::uint8_t>(offset), width);
    if (snd_ && dev == VirtioSound::pci_device)
      return snd_->config(static_cast<std::uint8_t>(offset), width);
    if (bal_ && dev == VirtioBalloon::pci_device)
      return bal_->config(static_cast<std::uint8_t>(offset), width);
    if (rgpu_ && dev == kReverseGpuSlot) {
      const auto value = rgpu_->config_word(unsigned(offset) & ~3U);
      const auto shift = (unsigned(offset) & 3U) * 8U;
      return width >= 4 ? value : (value >> shift) & ((1U << (8U * width)) - 1U);
    }
    if (offset >= RW_PRIME_PCI_CLOCK_HZ && offset < RW_PRIME_PCI_CLOCK_CYCLES + 8 &&
        (dev == 0 || (dev == 2 && ide_present()) || (dev == GuestGpuC08::pci_device && gpu_))) {
      if (offset == RW_PRIME_PCI_CLOCK_CYCLES) {
        sync_active_clock();
        pci_clock_samples_[dev] = device_clock_cycles(RW_PRIME_COMPONENT_HZ);
      }
      const auto value = offset < RW_PRIME_PCI_CLOCK_CYCLES ? RW_PRIME_COMPONENT_HZ : pci_clock_samples_[dev];
      return std::uint32_t(value >> ((offset & 7U) * 8)) & part_mask(width);
    }
    if (gpu_ && dev==GuestGpuC08::pci_device) return gpu_->config_read(offset,width);
    const auto config=selected_pci(dev);
    std::uint32_t value=0;
    for(unsigned i=0;i<width;++i)
      value|=std::uint32_t(config?(*config)[offset+i]:0xff)<<(i*8);
    return value;
  }
  std::uint32_t pci_read_data(PciConfigEvidence::Access access) {
    auto& stats = pci_config_evidence_;
    ++stats.data_reads;
    stats.ecam_reads += access.mmio_address != 0;
    // Each enabled, offset-zero read is a vendor-ID probe. Include absent
    // functions and secondary-bus probes, and exclude CF8 register traffic.
    stats.bus_scan_attempts += (access.selector >> 31) && access.register_offset == 0;
    const auto dev = selected_pci_device(access.selector);
    access.value = pci_config_read(dev, access.register_offset, access.width);
    if (!stats.first_data_read) stats.first_data_read = access;
    if (access.mmio_address && !stats.first_ecam_read) stats.first_ecam_read = access;
    return access.value;
  }
  bool pci_write_data(PciConfigEvidence::Access access) {
    auto& stats = pci_config_evidence_;
    const bool ecam = access.mmio_address != 0;
    const auto width = access.width, offset = access.register_offset;
    const auto value = access.value;
    const auto dev = selected_pci_device(access.selector);
    const auto target = dev == GuestGpuC08::pci_device ? PciWriteTarget::Gpu
        : dev == QssdNvmeInstaller::pci_device ? PciWriteTarget::Nvme
        : dev == QssdUsb3Installer::pci_device ? PciWriteTarget::Xhci : PciWriteTarget::Other;
    pci_config_write_journal_.record(target);
    ++stats.write_attempts;
    stats.ecam_write_attempts += ecam;
    if (!stats.first_write_attempt) stats.first_write_attempt = access;
    if (ecam && !stats.first_ecam_write) stats.first_ecam_write = access;
    const auto routed = [&] {
      ++stats.writes_routed;
      stats.ecam_writes_routed += ecam;
      if (!stats.first_write_routed) stats.first_write_routed = access;
    };
    const auto reject = [&](std::uint64_t& reason) {
      ++stats.writes_rejected;
      stats.ecam_writes_rejected += ecam;
      ++reason;
      if (!stats.first_write_rejected) stats.first_write_rejected = access;
    };
    if ((width != 1 && width != 2 && width != 4) || width > 4U - (offset & 3U)) {
      reject(stats.malformed);
      return ecam; // An invalid MMIO cycle is consumed, with no device update.
    }
    if (!(access.selector & 0x80000000U)) {
      reject(stats.selector_disabled);
      return true;
    }
    const auto config=selected_pci(dev);
    if (offset + width > 256) {
      if (config || (qssd_ahci_ && dev == QssdAhci::pci_device) ||
          (installer_nvme_ && dev == QssdNvmeInstaller::pci_device) ||
          (installer_usb3_ && dev == QssdUsb3Installer::pci_device) ||
          (nic_ && dev == VirtioNet::pci_device) ||
          (snd_ && dev == VirtioSound::pci_device) ||
          (bal_ && dev == VirtioBalloon::pci_device) ||
          (rgpu_ && dev == kReverseGpuSlot) ||
          (gpu_ && dev == GuestGpuC08::pci_device)) reject(stats.read_only);
      else reject(stats.absent_function);
      return true;
    }
    if (qssd_ahci_ && dev == QssdAhci::pci_device) {
      qssd_ahci_->set_config(offset, width, value);
      routed();
      pc_.cpu.memory.invalidate_page_tables();
      return true;
    }
    if (installer_nvme_ && dev == QssdNvmeInstaller::pci_device) {
      installer_nvme_->set_config(static_cast<std::uint8_t>(offset), width, value);
      routed();
      pc_.cpu.memory.invalidate_page_tables();
      return true;
    }
    if (installer_usb3_ && dev == QssdUsb3Installer::pci_device) {
      installer_usb3_->set_config(static_cast<std::uint8_t>(offset), width, value);
      routed();
      pc_.cpu.memory.invalidate_page_tables();
      return true;
    }
    if (nic_ && dev == VirtioNet::pci_device) {
      nic_->set_config(static_cast<std::uint8_t>(offset), width, value);
      routed();
      pc_.cpu.memory.invalidate_page_tables();
      return true;
    }
    if (snd_ && dev == VirtioSound::pci_device) {
      snd_->set_config(static_cast<std::uint8_t>(offset), width, value);
      routed();
      pc_.cpu.memory.invalidate_page_tables();
      return true;
    }
    if (rgpu_ && dev == kReverseGpuSlot) {
      if (rgpu_->config_write(unsigned(offset), width, value)) pc_.cpu.memory.invalidate_page_tables();
      routed();
      return true;
    }
    if (bal_ && dev == VirtioBalloon::pci_device) {
      bal_->set_config(static_cast<std::uint8_t>(offset), width, value);
      routed();
      pc_.cpu.memory.invalidate_page_tables();
      return true;
    }
    if(gpu_ && dev==GuestGpuC08::pci_device) {
      routed();
      if(gpu_->config_write(offset,width,value))pc_.cpu.memory.invalidate_page_tables();
      return true;
    }
    if (!config) {
      reject(stats.absent_function);
      return true;
    }
    // Fixed-function bridges implement only the low decode bits. IDE
    // has compatibility I/O ports and no memory BARs or bus mastering.
    if (offset > 4 || offset + width <= 4) {
      reject(stats.read_only);
      return true;
    }
    (*config)[4] = std::uint8_t(value >> (8 * (4 - offset))) & (config == &ata_cfg_ ? 1U : 3U);
    routed();
    return true;
  }
  std::optional<std::uint32_t> pci_read(std::uint16_t p,unsigned width){
    if(p==0xcf8&&width==4)return pci_selector_;
    if (p < 0xcfc || p >= 0xd00 || width > 0xd00U - p || (width != 1 && width != 2 && width != 4))
      return std::nullopt;
    return pci_read_data({pci_selector_,0,p,width,0,(pci_selector_&0xfcU)+(p-0xcfcU)});
  }
  bool pci_write(std::uint16_t p,unsigned width,std::uint32_t value){
    if (p == 0xcf8 && width == 4) {
      ++pci_config_evidence_.selector_writes;
      pci_selector_ = value;
      return true;
    }
    if (p < 0xcfc || p >= 0xd00) return false;
    return pci_write_data({pci_selector_,value,p,width,0,(pci_selector_&0xfcU)+(p-0xcfcU)});
  }
  static PciConfigEvidence::Access pci_ecam_access(std::uint64_t address, unsigned width,
                                                  std::uint32_t value = 0) {
    const auto offset = static_cast<std::uint32_t>(address - PrimePciEcam::base);
    const auto selector = 0x80000000U | ((offset >> 4) & 0x00ffff00U) | (offset & 0xfcU);
    return {selector, value, 0, width, address, offset & 0xfffU};
  }
  void rtc_schedule_periodic() {
    unsigned rate=rtc_a_&0x0fU;
    // Keep the CMOS divider table in both periodic clock profiles.
    if(rate && rate<3)rate+=7;
    rtc_periodic_epoch_ = ticks_;
    rtc_periodic_hz_ = (rtc_a_&0x70U)==0x20 && rate
        ? static_cast<unsigned>(rtc_clock_) >> (rate-1) : 0;
    rtc_next_periodic_tick_ = rtc_periodic_hz_ ? rtc_periodic_deadline() : UINT64_MAX;
  }
  std::uint64_t rtc_periodic_deadline() const {
    constexpr std::uint64_t ticks_per_second = cosmic_pc::PcMachine::kVirtualCyclesPerSecond;
    const auto phase = (ticks_ - rtc_periodic_epoch_) % ticks_per_second;
    const auto next_pulse = phase * rtc_periodic_hz_ / ticks_per_second + 1;
    // Round up each deadline individually to avoid accumulating rounding error.
    return ticks_ - phase + (next_pulse * ticks_per_second + rtc_periodic_hz_ - 1) / rtc_periodic_hz_;
  }
  void rtc_update_irq() {
    if(!(rtc_c_&rtc_b_&kRtcPeriodic)){
      if (rtc_c_ & kRtcIrq) ++rtc_irq8_deassertions_without_ack_;
      rtc_c_&=~kRtcIrq;
      return;
    }
    if(rtc_c_&kRtcIrq)return;
    rtc_c_|=kRtcIrq;
    ++rtc_irq8_assertions_;
    signal_isa_irq(kRtcLine);
  }
  void resample_rtc_level() {
    constexpr std::uint32_t level = 1U << 15, masked = 1U << 16;
    const auto route = io_redir_low_[kRtcLine];
    if ((rtc_c_ & kRtcIrq) && !io_remote_vector_[kRtcLine] &&
        (route & (level | masked)) == level && (route & 0xffU) >= 16)
      route_ioapic(kRtcLine);
  }
  void rtc_update_periodic() {
    if(!rtc_periodic_hz_||ticks_<rtc_next_periodic_tick_)return;
    rtc_next_periodic_tick_ = rtc_periodic_deadline();
    rtc_c_|=kRtcPeriodic;
    rtc_update_irq();
  }
  static bool rtc_calendar_index(unsigned index) {
    return std::find(kRtcCalendar.begin(),kRtcCalendar.end(),index)!=kRtcCalendar.end();
  }
  std::uint8_t rtc_calendar_byte(unsigned index,const std::tm& current) const {
    if(index==4 && !(rtc_b_&2U)){
      const unsigned hour=current.tm_hour%12 ? current.tm_hour%12 : 12;
      return ((rtc_b_&4U)?std::uint8_t(hour):bcd(hour)) | (current.tm_hour>=12 ? 0x80U : 0);
    }
    unsigned raw=0;
    switch(index){
      case 0x00:raw=current.tm_sec;break;
      case 0x02:raw=current.tm_min;break;
      case 0x04:raw=current.tm_hour;break;
      case 0x06:raw=current.tm_wday+1;break;
      case 0x07:raw=current.tm_mday;break;
      case 0x08:raw=current.tm_mon+1;break;
      case 0x09:raw=(current.tm_year+1900)%100;break;
      case 0x32:raw=(current.tm_year+1900)/100;break;
    }
    return (rtc_b_&4U)?std::uint8_t(raw):bcd(raw);
  }
  std::tm rtc_calendar_now() const {
    const auto now=std::time(nullptr)+rtc_utc_offset_;
    std::tm current{};
#if defined(_WIN32)
    gmtime_s(&current,&now);
#else
    gmtime_r(&now,&current);
#endif
    return current;
  }
  void rtc_latch_calendar() {
    const auto current=rtc_calendar_now();
    for(auto index:kRtcCalendar)cmos_ram_[index]=rtc_calendar_byte(index,current);
  }
  void rtc_apply_calendar() {
    const auto decode=[&](unsigned index,std::uint8_t mask=0xff) {
      const int value=cmos_ram_[index]&mask;
      return (rtc_b_&4U)?value:10*(value>>4)+(value&15);
    };
    std::tm current{};
    current.tm_sec=decode(0,0x7f);
    current.tm_min=decode(2);
    current.tm_hour=decode(4,0x7f);
    if(!(rtc_b_&2U))current.tm_hour=current.tm_hour%12+((cmos_ram_[4]&0x80)?12:0);
    current.tm_mday=decode(7);
    current.tm_mon=decode(8)-1;
    current.tm_year=100*decode(0x32)+decode(9)-1900;
#if defined(_WIN32)
    const auto target=_mkgmtime(&current);
#else
    const auto target=timegm(&current);
#endif
    if(target!=std::time_t(-1))rtc_utc_offset_=target-std::time(nullptr);
  }
  std::uint8_t cmos_read() {
    const unsigned index=cmos_index_&0x7fU;
    switch(index){
      case 0x0a:{
        if((rtc_b_&kRtcSet)||(rtc_a_&0x70U)!=0x20)return rtc_a_;
        using namespace std::chrono;
        const auto now=system_clock::now();
        const bool updating=now-floor<seconds>(now)>=microseconds(999756);
        return rtc_a_|(updating?0x80U:0);
      }
      case 0x0b:return rtc_b_;
      case 0x0c:{
        ++rtc_c_reads_;
        rtc_update_periodic();
        if (rtc_c_ & kRtcIrq) ++rtc_irq8_acknowledgements_;
        return std::exchange(rtc_c_,0);
      }
      case 0x0d:return 0x80;
    }
    if((rtc_b_&kRtcSet)||!rtc_calendar_index(index))return cmos_ram_[index];
    return rtc_calendar_byte(index,rtc_calendar_now());
  }
  void cmos_write(std::uint8_t value) {
    ++rtc_data_writes_;
    const unsigned index=cmos_index_&0x7fU;
    switch(index){
      case 0x0a:
        rtc_update_periodic();
        value&=0x7fU;
        if(rtc_a_!=value){
          rtc_a_=value;
          rtc_schedule_periodic();
        }
        return;
      case 0x0b:{
        rtc_update_periodic();
        const bool was_set=(rtc_b_&kRtcSet)!=0;
        if(was_set && !(value&kRtcSet))rtc_apply_calendar();
        rtc_b_=value;
        if(!was_set && (rtc_b_&kRtcSet))rtc_latch_calendar();
        rtc_update_irq();
        return;
      }
      case 0x0c:case 0x0d:return; // Status-only registers.
    }
    const bool running_calendar=rtc_calendar_index(index)&&!(rtc_b_&kRtcSet);
    if(running_calendar)rtc_latch_calendar();
    cmos_ram_[index]=index==0 ? value&0x7fU : value;
    if(running_calendar)rtc_apply_calendar();
  }
  std::optional<std::uint32_t> io_read(std::uint16_t p,unsigned width){
    if(kd_serial_ && KdSerial::handles(p))return kd_serial_->read(p,width);
    if(active_clock_running_&&timer_port(p))sync_active_clock();
    if(keyboard_&&width==1&&(p==0x60||p==0x64)){
      const auto status=prior_in_(0x64,1).value_or(0)|(pc_details_?0x10U:0U);
      if(p==0x64) {
        if (status & 1U) return status;
        if (loop_reply_) return status | (loop_aux_ ? 0x21U : 1U);
        if (aux_test_reply_ || keyboard_->has_data()) return status | 1U;
        return aux_ready() ? status | 0x21U : status;
      }
      if(status&1U)return prior_in_(p,width);
      if(loop_reply_){
        const auto value=*loop_reply_;
        loop_reply_.reset();loop_signaled_=false;
        return value;
      }
      if(aux_test_reply_){aux_test_reply_=false;return 0;}
      if(keyboard_->has_data())return keyboard_->read_data();
      return aux_ready() ? mouse_.read() : 0xffU;
    }
    if(ide_port(p)){
      if(ata_cfg_[4]&1U){
        if(ata_&&ata_->handles(p))return selected_ata()->input(p,width);
        if(optical_&&optical_->handles(p))return optical_->input(p,width);
      }
      return UINT32_MAX; // Inactive or empty channel: open bus.
    }
    if(p>=AcpiC06::pci_config_ports&&p<AcpiC06::pci_config_ports+8)return pci_read(p,width);
    if(p>=AcpiC06::pm_timer_port && p<AcpiC06::pm_timer_port+4 &&
       (width==1 || width==2 || width==4) && width<=AcpiC06::pm_timer_port+4-p){
      ++hal_evidence_.acpi_pm_timer_reads;
      const auto mask = width == 4 ? UINT32_MAX : (1U << (width*8U))-1;
      return (pm_timer() >> ((p-AcpiC06::pm_timer_port)*8U)) & mask;
    }
    if(p==AcpiC06::pm_control_port&&width==2)return pm_control_;
    if(p==AcpiC06::pm_event_port&&(width==2||width==4))
      return pm_status_|(width==4?std::uint32_t(pm_enable_)<<16:0);
    if(p==AcpiC06::pm_event_port+2&&width==2)return pm_enable_;
    if(width!=1)return std::nullopt;
    switch(p){
      case 0x20:return master_.status();
      case 0x21:return master_.mask;
      case 0xa0:return slave_.status();
      case 0xa1:return slave_.mask;
      case 0x40:return pit_.read();
      case 0x42:return pit2_.read();
      case 0x61:{
        const bool gate=(speaker_control_&1)!=0;
        const bool out=pit2_.mode==0 ? !pit2_.enabled :
            !gate||!pit2_.enabled||pit2_.counter>pit2_.reload/2;
        // The refresh divider changes state every 2^26 RAM cycles (~14.9 us).
        const bool refresh = (ram_clock_cycles() & (1ULL << 26)) != 0;
        return speaker_control_|(out?0x20U:0U)|(refresh?0x10U:0U);
      }
      case 0x70:return cmos_index_;
      case 0x71:return cmos_read();
      default:return std::nullopt;
    }
  }
  bool io_write(std::uint16_t p,unsigned width,std::uint32_t value){
    if(kd_serial_ && KdSerial::handles(p))return kd_serial_->write(p,width,value);
    if(active_clock_running_&&timer_port(p))sync_active_clock();
    if(keyboard_&&width==1&&(p==0x60||p==0x64)){
      const auto data=std::uint8_t(value);
      if(aux_command_){
        if(p!=0x60)return false;
        aux_command_=false;
        return mouse_.command(data);
      }
      if(loop_command_){
        if(p!=0x60)return false;
        loop_command_=false;loop_reply_=data;loop_signaled_=false;
        return true;
      }
      if(p==0x64 && !keyboard_->controller_expects_data()){
        if(data==0xd4){aux_command_=true;return true;}
        if(data==0xd2||data==0xd3){loop_command_=true;loop_aux_=data==0xd3;return true;}
        if(data==0xa9){aux_test_reply_=true;return true;}
        if(data==0xa8){
          const auto config=keyboard_->configuration() & ~0x20U;
          if(!prior_out_(0x64,1,0x60)||!prior_out_(0x60,1,config))return false;
          keyboard_->controller_command(data);return true;
        }
      }
      if(p==0x60&&!keyboard_->controller_expects_data())return keyboard_->command(data);
      if(!prior_out_(p,width,value))return false;
      if(p==0x64)keyboard_->controller_command(data);
      else keyboard_->controller_data(data);
      return true;
    }
    if(ide_port(p)){
      if(ata_cfg_[4]&1U){
        if(ata_&&ata_->handles(p)){
          if(data_ata_&&width==1&&(p==AtaC07::kDrive||p==AtaC07::kControl)){
            // IDE device selection and software reset are shared by both units.
            data_ata_->output(p,width,value);
            return ata_->output(p,width,value);
          }
          return selected_ata()->output(p,width,value);
        }
        if(optical_&&optical_->handles(p))return optical_->output(p,width,value);
      }
      return width==1||width==2||width==4; // No device receives the command.
    }
    if(p>=AcpiC06::pci_config_ports&&p<AcpiC06::pci_config_ports+8)return pci_write(p,width,value);
    if(p==AcpiC06::pm_control_port&&width==2){
      pm_control_=std::uint16_t((value&0x1c00U)|0x0001U); // SLP_TYP and read-only SCI_EN.
      if((value&0x2000)&&((value>>10)&7)==5){
        powered_off_=true;
        pc_.power_off();
      }
      if(pc_details_&&(value&0x2000)&&((value>>10)&7)==AcpiC06::s3_sleep_type){
        // S3: the guest has quiesced its devices and parked every other processor.
        // The session saves RAM and the FACS waking vector; execution stops here.
        sleeping_=powered_off_=true;
        ++sleep_entries_;
        pc_.power_off();
      }
      return true;
    }
    if(p==AcpiC06::pm_event_port&&(width==2||width==4)){
      // PM1_STS is W1C. Clearing the timer must preserve the power request.
      const auto clear=std::uint16_t(value & (pm_enable_mask() | 0x8000U)); // WAK_STS too
      if (pm_status_ & clear & AcpiC06::power_event) ++power_acks_;
      pm_status_ &= ~clear;
      if(width==4)pm_enable_=std::uint16_t((value>>16)&pm_enable_mask());
      update_sci();
      return true;
    }
    if(p==AcpiC06::pm_event_port+2&&width==2){
      pm_enable_=std::uint16_t(value&pm_enable_mask());
      update_sci();
      return true;
    }
    if(width!=1)return false;
    const auto b=std::uint8_t(value);
    switch(p){
      case 0xf0:
        // PC/AT coprocessor acknowledgement. A PIC edge already recorded in
        // IRR still follows normal acceptance/EOI. IGNNE# lasts until FERR# falls.
        pc_.cpu.set_x87_ignne(pc_.cpu.x87_ferr_asserted());
        return true;
      case 0x20:master_.command(b);return true;
      case 0x21:master_.data(b);return true;
      case 0xa0:slave_.command(b);update_sci();return true;
      case 0xa1:slave_.data(b);return true;
      case 0x40:pit_.data(b);return true;
      case 0x42:pit2_.data(b);return true;
      case 0x43:
        if((b>>6)==2) return pit2_.command(b&0x3fU);
        return pit_.command(b);
      case 0x61:
        if(!(speaker_control_&1)&&(b&1)&&pit2_.mode!=0&&pit2_.enabled)pit2_.counter=pit2_.reload;
        speaker_control_=b&3U;
        return true;
      case 0x70:cmos_index_=b;return true;
      case 0x71:cmos_write(b);return true;
      default:return false;
    }
  }
  bool mmio_claim(std::uint64_t a) const{
    return (a>=kLocalApic&&a<kLocalApic+4096)||
           (a>=kIoApic&&a<kIoApic+4096);
  }
  bool pci_mmio_claim(std::uint64_t start, std::size_t length = 1) const noexcept {
    using Pc = cosmic_pc::PcMachine;
    return pc_.pci_mmio_reserved() && length && start < Pc::kPciMmioBase + Pc::kPciMmioBytes &&
           (start >= Pc::kPciMmioBase || length > Pc::kPciMmioBase - start);
  }
  // Every device of this board decodes at or above the PCI aperture: the
  // fixed windows are there and every BAR is confined to the aperture. Plain
  // RAM below it is answered without asking each device in turn.
  static constexpr std::uint64_t kMmioClaimFloor=cosmic_pc::PcMachine::kPciMmioBase;
  // All BARs are PCI32 and all fixed device apertures end within 4 GiB.
  // A high-RAM span need not query PCI, APIC, timers or any of the devices.
  static constexpr std::uint64_t kMmioClaimCeiling=cosmic_pc::PcMachine::kLegacyPhysicalLimit;
  static_assert(PrimePciEcam::base+PrimePciEcam::bytes<=kMmioClaimCeiling &&
                GuestGpuC08::pci_window_end<=kMmioClaimCeiling &&
                kLocalApic+4096ULL<=kMmioClaimCeiling && kIoApic+4096ULL<=kMmioClaimCeiling &&
                HpetC06::base+HpetC06::aperture<=kMmioClaimCeiling &&
                TpmCrb::base+0x10000ULL<=kMmioClaimCeiling);
  bool outside_mmio_claims(std::uint64_t start,std::size_t length) const noexcept {
    return !prior_mmio_claim_ && ((start<kMmioClaimFloor && length<=kMmioClaimFloor-start) ||
           (start>=kMmioClaimCeiling && length<=UINT64_MAX-start));
  }
  bool mmio_range_claim(std::uint64_t start,std::size_t length) const {
    static_assert(kLocalApic>=kMmioClaimFloor && kIoApic>=kMmioClaimFloor &&
                  HpetC06::base>=kMmioClaimFloor && TpmCrb::base>=kMmioClaimFloor &&
                  PrimePciEcam::base>=kMmioClaimFloor &&
                  GuestGpuC08::pci_window_start>=kMmioClaimFloor);
    if(outside_mmio_claims(start,length))return false;
    const auto overlaps=[&](std::uint64_t base){
      return start<base+4096U && (start>=base || length>base-start);
    };
    return length && (overlaps(kLocalApic) || overlaps(kIoApic) ||
        HpetC06::claims(start,length) || pci_mmio_claim(start,length) ||
        (PrimePciEcam::claims(start,length) && pci_ecam_enabled()) ||
        (tpm_crb_ && TpmCrb::claims(start,length)) ||
        (installer_nvme_ && installer_nvme_->claims(start,length)) ||
        (qssd_ahci_ && qssd_ahci_->claims(start,length)) ||
        (installer_usb3_ && installer_usb3_->claims(start,length)) ||
        (nic_ && nic_->claims(start,length)) ||
        (snd_ && snd_->claims(start,length)) ||
        (bal_ && bal_->claims(start,length)) ||
        (rgpu_ && rgpu_->claims(start,length)) ||
        (gpu_ && gpu_->claims(start,length)) ||
        (prior_mmio_claim_ && (!prior_mmio_range_claim_ || prior_mmio_range_claim_(start,length))));
  }
  static std::uint32_t vector_register(const std::bitset<256>& vectors,unsigned offset) {
    const unsigned first=(offset&0x70U)*2;
    std::uint32_t result=0;
    for(unsigned i=0;i<32;++i)
      if(vectors[first+i])result|=1U<<i;
    return result;
  }
  static unsigned processor_priority(const LocalApic& apic) {
    const auto tpr=apic.cpu->apic_task_priority();
    const auto service=apic.in_service.highest()&0xf0U;
    return (tpr&0xf0U)>=service?tpr:service;
  }
  static unsigned timer_divisor(const LocalApic& apic) {
    const auto index=(apic.divider&3U)|((apic.divider&8U)>>1);
    return 1U<<((index+1)&7U);
  }
  static std::uint32_t timer_count(const LocalApic& apic) {
    const auto divisor=timer_divisor(apic);
    return std::uint32_t((apic.timer_cycles+divisor-1)/divisor);
  }
  static std::optional<unsigned> lvt_index(unsigned offset) {
    if(offset>=0x320&&offset<=0x370&&(offset&15U)==0)
      return (offset-0x320)/16;
    return std::nullopt;
  }
  std::uint32_t ioapic_redirection_low(unsigned line) const {
    return io_redir_low_[line] | (io_remote_vector_[line] ? 1U << 14 : 0);
  }
  std::optional<std::uint32_t> mmio_register(const LocalApic& apic, std::uint64_t base) const {
    if(base>=kLocalApic&&base<kLocalApic+4096) {
      if(!apic.cpu->apic_global_enabled())return std::nullopt;
      const auto r=unsigned(base-kLocalApic);
      if(r>=0x100&&r<=0x170&&(r&15U)==0)return vector_register(apic.in_service.bits(),r);
      if(r>=0x180&&r<=0x1f0&&(r&15U)==0)
        return vector_register(apic.pending_level|apic.in_service_level,r);
      if(r>=0x200&&r<=0x270&&(r&15U)==0)return vector_register(apic.pending.bits(),r);
      if(const auto lvt=lvt_index(r))return apic.lvt[*lvt];
      switch(r) {
        case 0x20:return apic.cpu->apic_id() << 24;
        case 0x30:return 0x00050014U | (pc_details_ ? 1U<<24 : 0U); // six LVTs, optional EOI suppression
        case 0x80:return apic.cpu->apic_task_priority();
        case 0xa0:return processor_priority(apic);
        case 0xb0:return 0; // EOI write-only
        case 0xd0:return apic.ldr;
        case 0xe0:return apic.dfr;
        case 0xf0:return apic.svr;
        case 0x280:return apic.esr;
        case 0x300:return apic.icr_low;
        case 0x310:return apic.icr_high;
        case 0x380:return apic.timer_reload;
        case 0x390:return timer_count(apic);
        case 0x3e0:return apic.divider;
        default:return std::nullopt;
      }
    }
    if(base>=kIoApic&&base<kIoApic+4096) {
      const auto r=unsigned(base-kIoApic);
      if(r==0)return ioapic_select_;
      if(r!=0x10)return std::nullopt;
      if(ioapic_select_==0||ioapic_select_==2)return std::uint32_t(ioapic_id_)<<24;
      if(ioapic_select_==1)return pc_details_ ? 0x00170020U : 0x00170011U; // max RTE 23
      if(ioapic_select_>=0x10&&ioapic_select_<0x40) {
        const unsigned pin=(ioapic_select_-0x10)/2;
        return (ioapic_select_&1)?io_redir_high_[pin]:ioapic_redirection_low(pin);
      }
    }
    return std::nullopt;
  }
  std::optional<std::uint8_t> mmio_byte(const LocalApic& apic, std::uint64_t a) const{
    const auto reg=mmio_register(apic, a&~std::uint64_t{3});
    if(!reg)return std::nullopt;
    return std::uint8_t((*reg>>((a&3)*8))&255U);
  }
  bool mmio_commit(LocalApic& apic, std::uint64_t base,std::uint32_t v) {
    if(base>=kLocalApic&&base<kLocalApic+4096){
      if(!apic.cpu->apic_global_enabled())return false;
      const auto r=unsigned(base-kLocalApic);
      if(const auto lvt=lvt_index(r)){
        if (*lvt == kTimer && (v & kTscDeadlineMode) &&
            (!deadline_hooks_attached_ || (v & kTimerModeMask) == kTimerModeMask)) return false;
        const std::uint32_t writable=*lvt==kTimer?(deadline_hooks_attached_?0x700ffU:0x300ffU):
            (*lvt==kLint0||*lvt==kLint1)?0x1a7ffU:
            (*lvt==kError?0x100ffU:0x107ffU);
        if (*lvt == kTimer) {
          hal_evidence_.lapic_lvt_timer_written_mask |= 1U << apic.cpu->apic_id();
          ++apic.timer_counters.lvt_timer_writes;
        }
        const bool was_deadline = deadline_mode(apic);
        apic.lvt[*lvt]=(v&writable)|(lapic_on(apic)?0:kLvtMasked);
        if (*lvt == kTimer && was_deadline != deadline_mode(apic)) {
          set_tsc_deadline(apic, 0);
          apic.timer_cycles = 0;
          apic.timer_reload = 0;
        }
        return true;
      }
      switch(r){
        // S3 resume writes the saved ID back; only the unchanged ID is accepted.
        case 0x20:return (v >> 24) == apic.cpu->apic_id();
        case 0x80:apic.cpu->set_apic_task_priority(std::uint8_t(v));return true;
        case 0xb0:complete_lapic_irq(apic);return true;
        case 0xd0:apic.ldr=v&0xff000000U;resample_inputs();return true;
        case 0xe0:apic.dfr=(v&0xf0000000U)|0x0fffffffU;resample_inputs();return true;
        case 0xf0:
          ++apic.timer_counters.svr_writes;
          apic.svr=v&(pc_details_ ? 0x11ffU : 0x1ffU);
          if(!lapic_on(apic))for(auto& lvt:apic.lvt)lvt|=kLvtMasked;
          resample_inputs();
          return true;
        case 0x280:apic.esr=std::exchange(apic.errors,0);return true;
        case 0x300:
          if (!send_local_ipi(apic, v)) return false;
          apic.cpu->note_guest_ipi_command();
          return true;
        case 0x310:apic.icr_high=v&0xff000000U;return true;
        case 0x380:
          ++apic.timer_counters.initial_count_writes;
          if (deadline_mode(apic)) return true;
          hal_evidence_.lapic_initial_count_written_mask |= 1U << apic.cpu->apic_id();
          apic.timer_reload=v;apic.timer_cycles=std::uint64_t(v)*timer_divisor(apic);return true;
        case 0x3e0:{
          ++apic.timer_counters.divide_config_writes;
          const auto count=timer_count(apic);
          apic.divider=v&0x0bU;apic.timer_cycles=std::uint64_t(count)*timer_divisor(apic);return true;
        }
        default:return false;
      }
    }
    if(base>=kIoApic&&base<kIoApic+4096){
      const auto r=unsigned(base-kIoApic);
      if(r==0){ioapic_select_=v&0xffU;return true;}
      if (pc_details_ && r==0x40) {
        ++directed_eois_;
        // Direct EOI acknowledges the IOAPIC only. A local EOI is still
        // required to retire the vector at the LAPIC.
        if ((v & 255U)>=16) release_remote(v & 255U,UINT32_MAX);
        return true;
      }
      if(r!=0x10)return false;
      // C06 advertises an eight-bit APIC ID for the I/O controller in the MADT.
      if(ioapic_select_==0){ioapic_id_=std::uint8_t(v>>24);return true;}
      if(ioapic_select_==1||ioapic_select_==2)return true; // Version and arbitration are read-only.
      if(ioapic_select_>=0x10&&ioapic_select_<0x40){
        const unsigned pin=(ioapic_select_-0x10)/2;
        if(ioapic_select_&1)io_redir_high_[pin]=v&0xff000000U;
        else {
          // A masked level-to-edge transition is the legacy EOI sequence.
          // Never let an obsolete Remote IRR block the reprogrammed input.
          if (!(v & (1U<<15)) && io_remote_vector_[pin]) {
            io_remote_vector_[pin]=0;
            io_remote_targets_[pin]=0;
            ++level_resets_;
          }
          io_redir_low_[pin]=v&0x1afffU; // Remote IRR and delivery status are read-only.
        }
        if(pin==kRtcLine)resample_rtc_level();
        if(pin==AcpiC06::sci_irq&&sci_active_)deliver_sci();
        if(hpet_.level_lines()&(1U<<pin))route_ioapic(pin, true);
        return true;
      }
      return false;
    }
    return false;
  }
  bool mmio_write(LocalApic& apic, std::uint64_t a,std::uint8_t byte) {
    const auto base=a&~std::uint64_t{3};
    if(a%4==0)apic.mmio_pending={base,0,0};
    if(apic.mmio_pending.aligned!=base||apic.mmio_pending.bytes!=(a&3))
      return false; // no partial/out-of-order MMIO register commits
    apic.mmio_pending.value|=std::uint32_t(byte)<<((a&3)*8);
    ++apic.mmio_pending.bytes;
    if((a&3)==3){
      const auto value=apic.mmio_pending.value;apic.mmio_pending={};
      return mmio_commit(apic, base,value);
    }
    return true;
  }
  static bool lapic_on(const LocalApic& apic){return apic.cpu->apic_global_enabled()&&(apic.svr&0x100U);}
  static bool deadline_mode(const LocalApic& apic) noexcept {
    return (apic.lvt[kTimer] & kTimerModeMask) == kTscDeadlineMode;
  }
  void set_tsc_deadline(LocalApic& apic, std::uint64_t value) noexcept {
    apic.tsc_deadline = value;
    const auto bit = std::uint32_t{1} << (&apic - apics_.data());
    if (value) armed_deadlines_ |= bit;
    else armed_deadlines_ &= ~bit;
  }
  void expire_tsc_deadline(LocalApic& apic, std::uint64_t elapsed_tsc = 0) {
    if (!apic.tsc_deadline) return;
    const auto now = apic.cpu->sampled_tsc();
    // An increment may cross the deadline and wrap before the next sample.
    const bool crossed_wrap = elapsed_tsc > now && apic.tsc_deadline >= now - elapsed_tsc;
    if (now < apic.tsc_deadline && !crossed_wrap) return;
    set_tsc_deadline(apic, 0);
    ++deadline_stats_.expirations;
    ++apic.timer_counters.deadline_expirations;
    const auto lvt = apic.lvt[kTimer];
    if (!lapic_on(apic) || (lvt & kLvtMasked)) return;
    const auto vector = lvt & 255U;
    if (vector < 16) {
      signal_apic_error(apic, 1U << 6);
      return;
    }
    if (!apic.pending.bits()[vector]) ++apic.timer_counters.deadline_irr_latches;
    apic.queue_interrupt(vector, clock_pacing_enabled_);
    ++deadline_stats_.signaled;
    ++apic.timer_counters.deadline_signals;
  }
  void update_tsc_deadlines(std::uint64_t previous_cycles) {
    // The device bus owns deadline state, including when the target is halted.
    const auto elapsed = (cpu_cycles_ - previous_cycles) * cosmic_pc::Cpu::kTscTicksPerCycle;
    for (unsigned id = 0, mask = armed_deadlines_; mask; ++id, mask >>= 1)
      if (mask & 1U) expire_tsc_deadline(apics_[id], elapsed);
  }
  unsigned deadline_batch_limit(unsigned steps) const {
    if (!armed_deadlines_ || !steps) return steps;
    std::uint64_t delta = UINT64_MAX;
    for (unsigned id = 0, mask = armed_deadlines_; mask; ++id, mask >>= 1) {
      if (!(mask & 1U)) continue;
      const auto& apic = apics_[id];
      const auto now = apic.cpu->sampled_tsc();
      if (now >= apic.tsc_deadline) return 1;
      delta = std::min(delta, apic.tsc_deadline - now);
    }
    constexpr auto ticks_per_cycle = cosmic_pc::Cpu::kTscTicksPerCycle;
    const auto cycles = 1 + (delta - 1) / ticks_per_cycle;
    constexpr std::uint64_t ns_per_second = 1'000'000'000ULL;
    const auto scale = active_clock_running_ ? ns_per_second : firmware_cycles_per_second_;
    const auto remainder = active_clock_running_ ? active_tsc_remainder_ : firmware_tsc_remainder_;
    auto numerator = cosmic_pc::wide_integer::multiply(cycles, scale);
    numerator.high -= numerator.low < remainder;
    numerator.low -= remainder;
    if (numerator.high >= tsc_cycles_per_second_) return steps;
    constexpr std::uint64_t board_hz = cosmic_pc::PcMachine::kVirtualCyclesPerSecond;
    const auto cap = active_clock_running_ ? (steps * ns_per_second + board_hz - 1) / board_hz : steps;
    // floor(numerator / rate) >= cap exactly when numerator >= cap * rate: a
    // deadline beyond this grant needs no long division (the usual case).
    const auto bound = cosmic_pc::wide_integer::multiply(cap, tsc_cycles_per_second_);
    if (numerator.high > bound.high || (numerator.high == bound.high && numerator.low >= bound.low)) return steps;
    const auto duration = cosmic_pc::wide_integer::divide(numerator, tsc_cycles_per_second_);
    if (duration.quotient >= cap) return steps;
    auto units = duration.quotient + (duration.remainder != 0);
    // Deterministic time converts to guest steps exactly. Active time uses
    // the board's ordinary device budget and samples the host after a batch.
    if (active_clock_running_)
      units = units * board_hz / ns_per_second;
    return units >= steps ? steps : std::max(1U, static_cast<unsigned>(units));
  }
  static bool local_timer_can_queue(const LocalApic& apic) {
    const auto lvt = apic.lvt[kTimer];
    const auto vector = lvt & 255U;
    // IRR can hold one pending request even when the same vector is in ISR.
    return apic.timer_cycles && !(lvt & kLvtMasked) && lapic_on(apic) &&
        (vector < 16 || !apic.pending.bits()[vector]);
  }
  bool pic_connected() const {
    const auto& apic = bsp();
    const auto lint=apic.lvt[kLint0];
    return !lapic_on(apic)||(lint&(kLvtMasked|0x700U))==0x700U; // ExtINT.
  }
  bool clock_needs_foreground(const LocalApic& apic) const noexcept {
    return apic.cpu->instructions - apic.clock_eoi_steps < kClockForegroundSteps;
  }
  bool defer_clock_irq(const LocalApic& apic) const noexcept {
    if (!active_clock_running_ || !apic.clock_eoi_valid || apic.cpu->halted) return false;
    const auto elapsed = ticks_ - apic.clock_eoi_tick;
    return elapsed < kClockMinTicks || (elapsed < kClockMaxTicks && clock_needs_foreground(apic));
  }
  unsigned deliverable_lapic_vector(const LocalApic& apic, std::bitset<256>* deferred = nullptr) const {
    if(!lapic_on(apic))return 0;
    const auto vector=apic.pending.highest();
    if (!vector) return 0;
    const auto priority = processor_priority(apic) & 0xf0U;
    if ((vector & 0xf0U) <= priority) return 0;
    const auto& clock = apic.pending_clock.bits();
    if (!clock.test(vector) || !defer_clock_irq(apic)) return vector;
    if (deferred) deferred->set(vector);
    if (apic.pending.bits().count() == 1) return 0;
    for (auto other = vector - 1; (other & 0xf0U) > priority; --other) {
      if (!apic.pending.bits().test(other)) continue;
      if (!clock.test(other)) return other;
      if (deferred) deferred->set(other);
    }
    return 0;
  }
  std::uint8_t cascaded_pic_requests(unsigned slave_irq) const {
    constexpr std::uint8_t cascade = 1U << 2;
    if (slave_irq) return master_.irr | cascade;
    return master_.isr & cascade ? master_.irr : std::uint8_t(master_.irr & ~cascade);
  }
  bool interrupt_pending() const {
    return deliverable_lapic_vector(bsp()) ||
           (pic_connected() && master_.pending(cascaded_pic_requests(slave_.pending())));
  }
  static bool lapic_destination(const LocalApic& apic, std::uint32_t command,std::uint32_t destination) {
    const auto id=destination>>24;
    if(!(command&(1U<<11)))return id==apic.cpu->apic_id()||id==255;
    const auto logical=apic.ldr>>24;
    if(id==255)return true;
    if((apic.dfr>>28)==15)return (id&logical)!=0;
    return (id&0xf0U)==(logical&0xf0U)&&(id&logical&0x0fU)!=0;
  }
  std::uint32_t interrupt_targets(std::uint32_t command, std::uint32_t destination,
                                  unsigned mode) const {
    std::uint32_t mask = 0;
    unsigned best = kMaxProcessors;
    for (unsigned id = 0; id < processor_count_; ++id) {
      const auto& apic = apics_[id];
      if (!apic.started || apic.init_pending || !lapic_on(apic) ||
          !lapic_destination(apic, command, destination)) continue;
      if (mode != 1) mask |= 1U << id;
      else if (best == kMaxProcessors || processor_priority(apic) < processor_priority(apics_[best]))
        best = id;
    }
    return best == kMaxProcessors ? mask : 1U << best;
  }
  bool send_local_ipi(LocalApic& source, std::uint32_t value) {
    const unsigned mode=(value>>8)&7U,shorthand=(value>>18)&3U,vector=value&255U;
    const auto sender = source.cpu->apic_id();
    const auto selected = [&](unsigned id) {
      return shorthand == 1 ? id == sender : shorthand == 2 ? true :
             shorthand == 3 ? id != sender : lapic_destination(apics_[id], value, source.icr_high);
    };
    if (mode > 1 && mode != 4 && mode != 5 && mode != 6) {
      for (unsigned id = 0; id < processor_count_; ++id)
        if (selected(id)) return false;
    }
    source.icr_low=value&0x000ccfffU;
    if (mode == 4) {
      bool queued = false;
      for (unsigned id = 0; id < processor_count_; ++id) {
        auto& target = apics_[id];
        // NMI ignores ICR.Vector and SVR software enable, and bypasses IRR and ISR.
        if (!selected(id) || !target.started || target.init_pending || !target.cpu->apic_global_enabled()) continue;
        target.nmi_pending = true;
        queued = true;
      }
      if (queued && sender == 0) pc_.yield_after_instruction();
      return true;
    }
    if (mode == 5 || mode == 6) {
      if (mode == 5) ++startup_ipis_.init_icr_writes;
      else ++startup_ipis_.sipi_icr_writes;
      // INIT level deassert has no effect on xAPIC startup state. Queue INIT
      // and SIPI so only the target's executor can reset its CPU or JIT cache.
      if (mode == 5 && (value & 0xc000U) == 0x8000U) return true;
      for (unsigned id = 1; id < processor_count_; ++id) {
        auto& target = apics_[id];
        if (!selected(id)) continue;
        // Publish the range under the same bus lock as INIT and SIPI, before
        // the AP starts running. Do not shrink it until the board resets.
        startup_extent_ = std::max(startup_extent_, id + 1);
        auto& trace = startup_trace_[id];
        if (mode == 6) {
          startup_ipis_.sipi_selected_mask |= 1U << id;
          ++trace.sipi_selected;
        } else {
          startup_ipis_.init_selected_mask |= 1U << id;
        }
        if (mode == 5) {
          infinite_core_smp_.receive_init(id);
          infinite_core_worker_lanes_[id] = 0;
          target.init_pending = true;
          target.startup_vector.reset();
          ++startup_ipis_.init_targets_queued;
          startup_ipis_.init_queued_mask |= 1U << id;
          ++trace.init_queued;
        } else if ((!target.started || target.init_pending) && !target.startup_vector) {
          infinite_core_smp_.receive_sipi(id, std::uint8_t(vector));
          // Pending marker only: every AP takes its vector from InfiniteCore.
          target.startup_vector = std::uint8_t{0};
          ++startup_ipis_.sipi_targets_queued;
          ++trace.sipi_queued;
          startup_ipis_.sipi_queued_mask |= 1U << id;
          if (sender == 0) pc_.yield_after_instruction();
        }
      }
      return true;
    }
    const auto current = source.in_service.highest();
    const bool from_clock = vector == 0xd2 && current && source.delivery_by_priority[current >> 4].clock;
    unsigned best = kMaxProcessors;
    for (unsigned id = 0; id < processor_count_; ++id) {
      auto& target = apics_[id];
      if (!selected(id) || !target.started || target.init_pending || !lapic_on(target)) continue;
      if (vector < 16) { signal_apic_error(source, 1U << 5); break; }
      if (mode == 0) target.queue_interrupt(vector, from_clock);
      else if (best == kMaxProcessors || processor_priority(target) < processor_priority(apics_[best]))
        best = id;
    }
    if (best != kMaxProcessors) apics_[best].queue_interrupt(vector, from_clock);
    return true;
  }
  bool signal_pci_msi(std::uint64_t address, std::uint16_t data) {
    const bool delivered = deliver_pci_msi(address,data);
    if(storage_trace_)
      emit_prime_storage_trace(storage_trace_,{"c06","msi",std::uint32_t(address),data,
          std::uint32_t(data & 255U),delivered ? 0U : 1U,!delivered,std::uint32_t(address >> 32)});
    return delivered;
  }
  bool deliver_pci_msi(std::uint64_t address, std::uint16_t data) {
    if (address >> 32 || (address & 0xfff00ff3U) != 0xfee00000U) return false;
    const unsigned vector = data & 255U, mode = (data >> 8) & 7U;
    // In xAPIC compatibility format bits 13:11 are reserved receiver bits.
    // Decode the delivered fields independently. A guest can preserve these
    // bits when programming the PCI message, as Windows does with bit 11.
    constexpr auto level_triggered = 1U << 15;
    if (mode > 1 || (data & level_triggered) || vector < 16) return false;
    const auto targets = interrupt_targets((address & 4U) ? 1U << 11 : 0,
                                           ((address >> 12) & 255U) << 24, mode);
    for (unsigned id = 0; id < processor_count_; ++id)
      if (targets & (1U << id)) apics_[id].queue_interrupt(vector);
    return targets != 0;
  }
  static void signal_apic_error(LocalApic& apic, std::uint32_t bit) {
    apic.errors|=bit;
    const auto lvt=apic.lvt[kError];
    if(lapic_on(apic)&&!(lvt&kLvtMasked)&&(lvt&255U)>=16)apic.queue_interrupt(lvt&255U);
  }
  void complete_lapic_irq(LocalApic& apic) {
    const auto vector=apic.in_service.highest();
    if(!vector)return;
    const auto& entry = apic.delivery_by_priority[vector >> 4];
    auto& stats = lapic_vectors_[vector];
    ++stats.eois;
    stats.entry_to_eoi_ticks += ticks_ - entry.tick;
    stats.entry_to_eoi_steps += apic.cpu->instructions - entry.steps;
    apic.in_service.reset(vector);
    if (entry.clock) {
      apic.clock_eoi_valid = true;
      apic.watchdog_counted = false;
      apic.clock_eoi_tick = ticks_;
      apic.clock_eoi_steps = apic.cpu->instructions;
    }
    if(!apic.in_service_level.test(vector))return;
    apic.in_service_level.reset(vector);
    if (apic.svr & (1U<<12)) { ++suppressed_eois_; return; }
    release_remote(vector,1U << apic.cpu->apic_id());
  }
  void resample_inputs() {
    resample_rtc_level();
    if (sci_active_ && (io_redir_low_[AcpiC06::sci_irq] & (1U<<15))) deliver_sci();
    route_hpet_requests(hpet_.level_lines());
  }
  void release_remote(unsigned vector, std::uint32_t targets) {
    bool released=false;
    for (unsigned line = 0; line < io_remote_vector_.size(); ++line) {
      if (io_remote_vector_[line] != vector) continue;
      io_remote_targets_[line] &= ~targets;
      if (!io_remote_targets_[line]) {
        io_remote_vector_[line] = 0;
        ++level_releases_;
        released=true;
      }
    }
    // Resample once after retiring ALL matches. New requests must not
    // be consumed by the same EOI when multiple inputs share a vector.
    if(released) resample_inputs();
  }
  void signal_isa_irq(unsigned line) {
    // Keep the legacy PIC edge even when the guest uses the I/O APIC.
    if(line>=8)slave_.irr|=std::uint8_t(1U<<(line-8));
    else master_.irr|=std::uint8_t(1U<<line);
    route_ioapic(line);
  }
  bool pit0_can_queue() const noexcept {
    // The PIC records edges while masked. An unmasked I/O APIC route is
    // independent of that latch and may still need its own first edge.
    return !(master_.irr & 1U) || !(io_redir_low_[0] & (1U << 16));
  }
  void record_pit0_expirations(std::uint64_t expirations) {
    pit_irqs_ += expirations;
    if (pit0_can_queue()) {
      signal_isa_irq(0);
      ++pit_irq_signals_;
      --expirations;
    }
    pit_irq_coalesced_ += expirations;
  }
  void advance_pit0(std::uint64_t clocks) {
    if (!pit_.enabled || !clocks) return;
    if (clocks >= pit_.counter) {
      const auto expirations = pit_.mode == 0 ? 1 : 1 + (clocks - pit_.counter) / pit_.reload;
      record_pit0_expirations(expirations);
    }
    pit_.advance_without_irq(clocks);
  }
  void route_ioapic(unsigned line, bool from_hpet = false) {
    const auto redirect=io_redir_low_[line];
    const unsigned vector=redirect&255U,mode=(redirect>>8)&7U;
    if ((redirect & (1U << 16)) || mode > 1) return;
    const auto targets = interrupt_targets(redirect, io_redir_high_[line], mode);
    if (!targets) return;
    if (vector < 16) { signal_apic_error(bsp(), 1U << 6); return; }
    const bool level=(redirect&(1U<<15))!=0;
    if (level) {
      if (io_remote_vector_[line]) return;
      io_remote_vector_[line] = std::uint8_t(vector);
      io_remote_targets_[line] = targets;
    }
    for (unsigned id = 0; id < processor_count_; ++id) {
      if (!(targets & (1U << id))) continue;
      auto& apic = apics_[id];
      apic.queue_interrupt(vector, clock_pacing_enabled_ && from_hpet && (vector == 0xd1 || vector == 0xd2));
      if (level) apic.pending_level.set(vector);
      if (line == 14) apic.pending_ata.set(vector);
      if (line == 15) apic.pending_atapi.set(vector);
      if (line == AcpiC06::sci_irq) apic.pending_sci.set(vector);
      if (line == kRtcLine) apic.pending_rtc.set(vector);
    }
  }
  void route_hpet_requests(std::uint32_t lines) {
    for (unsigned line = HpetC06::first_irq; lines; ++line) {
      const auto bit = 1U << line;
      if (lines & bit) {
        route_ioapic(line, true);
        lines &= ~bit;
      }
    }
  }
  void sync_hpet(bool sample_disabled = false) {
    if (!hpet_.enabled() && !sample_disabled) return;
    const auto held = hpet_.level_lines();
    const auto edges = hpet_.sample(device_clock_cycles(HpetC06::frequency));
    route_hpet_requests(edges | (hpet_.level_lines() & ~held));
  }
  std::uint64_t read_hpet(std::uint64_t address, unsigned width) {
    sync_active_clock();
    sync_hpet(true);
    return hpet_.read(address, width);
  }
  void write_hpet(std::uint64_t address, unsigned width, std::uint64_t value) {
    sync_active_clock();
    sync_hpet(true);
    const auto held = hpet_.level_lines();
    hpet_.write(address, width, value);
    route_hpet_requests(hpet_.level_lines() & ~held);
  }
  void deliver_sci() {
    const auto mask=std::uint8_t(1U<<(AcpiC06::sci_irq-8));
    if(sci_active_&&!(slave_.isr&mask))slave_.irr|=mask;
    route_ioapic(AcpiC06::sci_irq);
  }
  void update_sci() {
    sci_active_=(pm_status_ & pm_enable_ & pm_enable_mask())!=0;
    if(sci_active_)deliver_sci();
    else slave_.irr&=std::uint8_t(~(1U<<(AcpiC06::sci_irq-8)));
  }
  std::uint32_t pm_timer()const noexcept {
    return std::uint32_t(ticks_)&AcpiC06::pm_timer_mask;
  }
  static constexpr unsigned kPitClockDivider=cosmic_pc::PcMachine::kPitClockDivider;
  unsigned pm_timer_edge_in()const noexcept {
    return AcpiC06::pm_timer_half_period-(pm_timer()&(AcpiC06::pm_timer_half_period-1));
  }
  void latch_pm_timer_edge(std::uint64_t previous) {
    if ((pm_status_ & 1U) ||
        previous / AcpiC06::pm_timer_half_period == ticks_ / AcpiC06::pm_timer_half_period)
      return;
    pm_status_ |= 1U;
    if (pm_enable_ & 1U) update_sci();
  }
  void advance_apic_timer(LocalApic& apic, std::uint64_t cycles) {
    if (!apic.cpu->apic_global_enabled() || !apic.timer_cycles || !cycles) return;
    if (cycles < apic.timer_cycles) {
      apic.timer_cycles -= cycles;
      return;
    }
    const auto lvt = apic.lvt[kTimer];
    const auto period = (lvt & 0x20000U) ? std::uint64_t(apic.timer_reload)*timer_divisor(apic) : 0;
    const auto expirations = period ? 1 + (cycles - apic.timer_cycles) / period : 1;
    apic.timer_counters.countdown_expirations += expirations;
    if (lapic_on(apic) && !(lvt & kLvtMasked)) {
      if ((lvt & 255U) >= 16) {
        if (!apic.pending.bits()[lvt & 255U]) ++apic.timer_counters.countdown_irr_latches;
        apic.queue_interrupt(lvt & 255U, clock_pacing_enabled_);
        apic.timer_counters.countdown_signals += expirations;
      }
      else signal_apic_error(apic, 1U << 6);
    }
    apic.timer_cycles = period ? period - (cycles - apic.timer_cycles) % period : 0;
  }
  static bool deliverable_nmi(const LocalApic& apic) {
    return apic.nmi_pending && apic.cpu->accepts_nmi();
  }
  static bool deliver_nmi(LocalApic& apic) {
    if (!deliverable_nmi(apic)) return false;
    if (apic.cpu->raise_nmi()) apic.nmi_pending = false;
    return true;
  }
  bool deliver_lapic_irq(LocalApic& apic) {
    const bool accepts_irq = (apic.cpu->eflags & cosmic_pc::Cpu::IF) && !apic.cpu->fault;
    const auto vector = deliverable_lapic_vector(apic, accepts_irq ? &apic.deferred_clock : nullptr);
    if (active_clock_running_ && accepts_irq && apic.clock_eoi_valid && apic.deferred_clock.any() &&
        !apic.cpu->halted && ticks_ - apic.clock_eoi_tick < kClockMaxTicks && clock_needs_foreground(apic)) {
      watchdog_check_tick_ = std::min(watchdog_check_tick_, apic.clock_eoi_tick + kClockMaxTicks);
    }
    if (!vector) return false;
    const auto interrupted_rip = apic.cpu->eip;
    const bool was_halted = apic.cpu->halted;
    if (apic.cpu->raise_external_irq(std::uint8_t(vector))) {
      const bool from_clock = apic.pending_clock.bits().test(vector);
      if (from_clock && !was_halted && active_clock_running_ && apic.deferred_clock.test(vector) &&
          ticks_ - apic.clock_eoi_tick >= kClockMaxTicks && clock_needs_foreground(apic))
        ++clock_timeout_deliveries_;
      apic.in_service.set(vector);
      apic.pending.reset(vector);
      apic.pending_clock.reset(vector);
      apic.deferred_clock.reset(vector);
      apic.in_service_level.set(vector, apic.pending_level[vector]);
      apic.pending_level.reset(vector);
      if (apic.pending_ata[vector]) ++ata_irq_delivered_;
      if (apic.pending_atapi[vector]) ++atapi_irq_delivered_;
      if (apic.pending_sci[vector]) ++sci_irqs_;
      if (apic.pending_rtc[vector]) ++rtc_irq8_delivered_;
      apic.pending_ata.reset(vector);
      apic.pending_atapi.reset(vector);
      apic.pending_sci.reset(vector);
      apic.pending_rtc.reset(vector);
      ++apic_irqs_; ++irq_delivered_;
      ++lapic_vectors_[vector].deliveries;
      apic.delivery_by_priority[vector >> 4] = {apic_irqs_, ticks_, apic.cpu->instructions, interrupted_rip, from_clock};
      apic.last_irq_vector = vector;
      apic.last_irq_interrupted_rip = interrupted_rip;
    }
    return true;
  }
  Clock::time_point active_now() const {
    return clock_source_ ? clock_source_() : Clock::now();
  }
  // Accumulate units * rate / units_per_second. Splitting both factors keeps
  // the fractional product below 10^18 even for long host time intervals.
  static std::uint64_t scaled_cycles(std::uint64_t units, std::uint64_t rate,
                                     std::uint64_t units_per_second, std::uint64_t& remainder) {
    // Two 32-bit factors and a 32-bit carry always fit in 64 bits.
    // One divmod suffices for normal samples. Keep the split calculation
    // below for long gaps, very fast clocks and large retirement batches.
    if ((units | rate | remainder) <= UINT32_MAX) {
      const auto full = units * rate + remainder;
      remainder = full % units_per_second;
      return full / units_per_second;
    }
    const auto part = units % units_per_second;
    const auto fraction = part * (rate % units_per_second) + remainder;
    remainder = fraction % units_per_second;
    return (units / units_per_second) * rate + part * (rate / units_per_second) + fraction / units_per_second;
  }
  static std::uint64_t work_credit_ns(std::uint64_t steps, std::uint64_t frequency,
                                      std::uint64_t& remainder) {
    // At 128 MHz, sixteen steps give exactly 125 ns. Split off those
    // complete groups before multiplying, and keep the original remainder
    // units, even across arbitrary calls and 64-bit counter wraparound.
    constexpr std::uint64_t ns = 1'000'000'000ULL;
    constexpr std::uint64_t hz = 128'000'000ULL;
    if (frequency == hz) {
      const auto tail = (steps % 16) * ns + remainder;
      remainder = tail % hz;
      return (steps / 16) * 125 + tail / hz;
    }
    return scaled_cycles(steps, ns, frequency, remainder);
  }
  void advance_firmware_tsc(unsigned steps) {
    if (tsc_cycles_per_second_ == firmware_cycles_per_second_) cpu_cycles_ += steps;
    else cpu_cycles_ += scaled_cycles(steps, tsc_cycles_per_second_, firmware_cycles_per_second_,
                                      firmware_tsc_remainder_);
  }
  std::uint64_t exclude_delayed_clock_time(std::uint64_t ns) {
    if (watchdog_check_tick_ <= ticks_ || watchdog_check_tick_ == UINT64_MAX ||
        powered_off_ || faulted_processor_ || pc_.cpu.fault) return ns;
    constexpr std::uint64_t second = 1'000'000'000;
    const auto before = [&](std::uint64_t tick) {
      return ((tick - ticks_) * second - clock_tick_remainder_ - 1) / kClockHz;
    };
    if (ns <= before(watchdog_check_tick_)) return ns;

    std::uint64_t edge = UINT64_MAX;
    std::uint32_t waiting = 0;
    for (unsigned id = 0; id < processor_count_; ++id) {
      const auto& apic = apics_[id];
      if (!apic.started || apic.init_pending || apic.startup_vector || !apic.clock_eoi_valid ||
          apic.cpu->halted || apic.cpu->fault || !(apic.cpu->eflags & cosmic_pc::Cpu::IF)) continue;
      const auto vector = apic.pending_clock.highest();
      if (!vector || !apic.deferred_clock.test(vector) || !lapic_on(apic) ||
          (vector & 0xf0U) <= (processor_priority(apic) & 0xf0U) || !clock_needs_foreground(apic)) continue;
      const auto deadline = apic.clock_eoi_tick + kClockMaxTicks;
      if (deadline <= ticks_ || deadline > edge) continue;
      if (deadline < edge) waiting = 0;
      edge = deadline;
      waiting |= 1U << id;
    }
    watchdog_check_tick_ = edge;
    if (!waiting || ns <= before(edge)) return ns;
    // A VM-wide budget prevents starvation when many vCPUs delay the same tick.
    if (edge >= watchdog_rearm_tick_) {
      watchdog_rearm_tick_ = edge + kClockMaxTicks;
      watchdog_credit_ns_ = kWatchdogCreditNs;
    }
    const auto excluded = std::min(ns - before(edge), watchdog_credit_ns_);
    if (!excluded) return ns;
    watchdog_credit_ns_ -= excluded;
    watchdog_excluded_ns_ += excluded;
    for (unsigned id = 0; id < processor_count_; ++id) {
      if (!(waiting & (1U << id)) || apics_[id].watchdog_counted) continue;
      apics_[id].watchdog_counted = true;
      ++watchdog_preventions_;
    }
    return ns - excluded;
  }
  bool guest_has_runnable_processor() const noexcept {
    if (!pc_.cpu.halted) return true;
    for (unsigned id = 1; id < startup_extent_; ++id) {
      const auto& apic = apics_[id];
      if (apic.init_pending || apic.startup_vector || (apic.started && !apic.cpu->halted)) return true;
    }
    return false;
  }

  // Guest time is paid for with retired guest instructions: one guest second
  // per work_clock_steps_per_second_ steps summed over all vCPUs, and never
  // more than the host time that actually passed. A slow host therefore
  // stretches guest time instead of shrinking the work the guest can do
  // between two timer interrupts. With every started processor halted there
  // is no work to wait for, so host time passes through as before.
  std::uint64_t limit_to_guest_work(std::uint64_t host_ns) {
    if (!work_clock_steps_per_second_) return host_ns;
    auto& stats = work_clock_stats_;
    stats.host_ns += host_ns;
    const auto steps = total_processor_steps();
    // A warm reset restarts the counters; never read that as negative work.
    const auto retired = steps >= work_clock_steps_sample_ ? steps - work_clock_steps_sample_ : 0;
    work_clock_steps_sample_ = steps;
    if (retired) {
      stats.steps += retired;
      work_clock_stalled_ns_ = 0;
      work_clock_credit_ns_ += work_credit_ns(retired, work_clock_steps_per_second_,
                                               work_clock_credit_remainder_);
    }
    if (!guest_has_runnable_processor()) {
      stats.idle_ns += host_ns;
      return host_ns;
    }
    if (!retired) {
      work_clock_stalled_ns_ += host_ns;
      if (work_clock_stalled_ns_ >= kWorkClockStallNs) {
        ++stats.stall_releases;
        stats.stall_ns += host_ns;
        return host_ns;
      }
    }
    const auto ns = std::min(host_ns, work_clock_credit_ns_);
    work_clock_credit_ns_ -= ns;
    if (work_clock_credit_ns_ > kWorkClockBankNs) {
      stats.discarded_credit_ns += work_clock_credit_ns_ - kWorkClockBankNs;
      work_clock_credit_ns_ = kWorkClockBankNs;
    }
    stats.granted_ns += ns;
    stats.withheld_ns += host_ns - ns;
    return ns;
  }
  void sync_active_clock() {
    if(!active_clock_running_)return;
    const auto now=active_now();
    if(now<=clock_sample_)return;
    const auto host_ns=std::chrono::duration_cast<std::chrono::nanoseconds>(now-clock_sample_).count();
    if(!host_ns)return;
    clock_sample_=now;
    const auto ns=exclude_delayed_clock_time(limit_to_guest_work(static_cast<std::uint64_t>(host_ns)));
    if(!ns)return;
    active_clock_ns_+=ns;
    constexpr std::uint64_t second=1000000000U;
    constexpr std::uint64_t frequency=cosmic_pc::PcMachine::kVirtualCyclesPerSecond;
    const auto previous_cycles = cpu_cycles_;
    cpu_cycles_ += scaled_cycles(ns, tsc_cycles_per_second_, second, active_tsc_remainder_);
    if (armed_deadlines_) update_tsc_deadlines(previous_cycles);
    const auto fraction=std::uint64_t(ns)%second*frequency+clock_tick_remainder_;
    clock_tick_remainder_=fraction%second;
    const auto elapsed=std::uint64_t(ns)/second*frequency+fraction/second;
    const auto previous=ticks_;
    ticks_+=elapsed;
    active_clock_ticks_+=elapsed;
    if (watchdog_check_tick_ <= ticks_) watchdog_check_tick_ = UINT64_MAX;
    sync_hpet();
    if(!elapsed)return;

    // Virtual interrupts latch while the guest is between instruction
    // boundaries. Count PIT expirations, but queue a single pending edge.
    const auto pit_elapsed=pit_phase_+elapsed;
    const auto clocks=pit_elapsed/kPitClockDivider;
    pit_phase_=pit_elapsed%kPitClockDivider;
    advance_pit0(clocks);
    if((speaker_control_&1)&&pit2_.enabled)pit2_.advance_without_irq(clocks);
    latch_pm_timer_edge(previous);
    if((rtc_b_&kRtcPeriodic)&&!(rtc_c_&kRtcIrq))rtc_update_periodic();
    advance_apic_timer(bsp(),elapsed);
  }
  void attach_cpu_clock() {
    if (!clock_attached_) {
      prior_clock_ = pc_.cpu.set_shared_clock(&cpu_cycles_);
      cpu_cycles_ = prior_clock_ ? *prior_clock_ : pc_.cpu.clock_cycles();
      clock_attached_ = true;
    }
  }
  void activate_clock() {
    attach_cpu_clock();
    active_tsc_remainder_ = firmware_tsc_remainder_ * 1'000'000'000ULL / firmware_cycles_per_second_;
    active_clock_enabled_ = true;
  }
  void start_clock_sample() {
    clock_sample_ = active_now();
    active_clock_running_ = true;
  }
  void observe_guest_mode(const cosmic_pc::Cpu& cpu) {
    const bool start_supervisor = guest_supervisor_enabled_ && !guest_supervisor_.handoff_step && &cpu == &pc_.cpu;
    if ((!waiting_for_guest_mode_ && !start_supervisor) || cpu.is_real_mode()) return;
    const std::string_view mode = cpu.mode_name();
    if (mode != "protected32" && mode != "compat32" && mode != "long64") return;
    if (start_supervisor) guest_supervisor_.handoff_step = cpu.instructions;
    if (!waiting_for_guest_mode_) return;
    waiting_for_guest_mode_ = false;
    activate_clock();
    start_clock_sample();
    refresh_parked_processors();
  }
  struct ActiveClockRun {
    PcMotherboardC06& board;
    explicit ActiveClockRun(PcMotherboardC06& target):board(target){
      if (board.active_clock_enabled_) board.start_clock_sample();
      else board.waiting_for_guest_mode_ = board.clock_start_ == ClockStart::Guest32Or64;
    }
    ~ActiveClockRun(){
      board.sync_active_clock();
      board.active_clock_running_=false;
      board.waiting_for_guest_mode_ = false;
    }
  };
  void update_secondary_timer(LocalApic& apic) {
    advance_apic_timer(apic,ticks_-apic.last_tick);
    apic.last_tick=ticks_;
  }
  void sync_apic_clock(LocalApic& apic) {
    if(!active_clock_running_)return;
    sync_active_clock();
    if(&apic!=&bsp())update_secondary_timer(apic);
  }
  static bool timer_port(std::uint16_t port) {
    return (port>=0x40&&port<=0x43)||port==0x61||(port>=0x70&&port<=0x71)||
        (port>=AcpiC06::pm_event_port&&port<AcpiC06::pm_timer_port+4);
  }
  void poll(bool deliver_bsp = true){
    bool device_tick = false;
    if(active_clock_running_){
      if((++clock_polls_&15U)==0)sync_active_clock();
    }else{
      const auto previous_cycles = cpu_cycles_;
      advance_firmware_tsc(1);
      if (armed_deadlines_) update_tsc_deadlines(previous_cycles);
      device_tick = ++cpu_cycle_phase_ == cpu_clock_ratio_;
      if (device_tick) {
        cpu_cycle_phase_ = 0;
        ++ticks_;
        if ((rtc_b_ & kRtcPeriodic) && !(rtc_c_ & kRtcIrq) && ticks_ >= rtc_next_periodic_tick_)
          rtc_update_periodic();
      }
      sync_hpet();
    }
    auto& cpu=pc_.cpu;
    const bool ferr=cpu.x87_ferr_asserted();
    if(ferr&&!ferr_was_asserted_)signal_isa_irq(13);
    if(!ferr&&ferr_was_asserted_)cpu.set_x87_ignne(false);
    ferr_was_asserted_=ferr;
    if(device_tick&&++pit_phase_==kPitClockDivider){
      pit_phase_=0;
      if(pit_.enabled&&pit_.tick()) record_pit0_expirations(1);
      if((speaker_control_&1)&&pit2_.enabled)pit2_.tick();
    }
    if(device_tick && (ticks_ & (AcpiC06::pm_timer_half_period-1)) == 0)
      latch_pm_timer_edge(ticks_-1);
    // A held input can gain a destination after the guest enables or retargets its LAPIC.
    resample_rtc_level();
    if(sci_active_&&(io_redir_low_[AcpiC06::sci_irq]&0x8000U))deliver_sci();
    if(kd_serial_&&kd_serial_->take_irq_edge())signal_isa_irq(4);
    if(loop_irq()&&!(prior_in_(0x64,1).value_or(0)&1U)){
      signal_isa_irq(loop_aux_?12:1);
      loop_signaled_=true;
    }
    if(keyboard_&&!loop_reply_&&keyboard_->needs_irq()&&!(prior_in_(0x64,1).value_or(0)&1U)){
      signal_isa_irq(1);
      keyboard_->mark_irq();
    }
    if(aux_irq() && !(prior_in_(0x64,1).value_or(0)&1U)){
      signal_isa_irq(12);
      mouse_.mark_irq();
    }
    if(device_tick)advance_apic_timer(bsp(),1);
    // The slave's INT output reaches the master independently of CPU IF or
    // LAPIC acceptance. The guest can read both IRRs with interrupts disabled.
    const auto slave_irq=slave_.pending();
    master_.irr = cascaded_pic_requests(slave_irq);
    if(!deliver_bsp||cpu.fault||deliver_nmi(bsp())||!cpu.flag(cosmic_pc::Cpu::IF))return;
    if (deliver_lapic_irq(bsp())) return;
    // 8259 cascade: a pending slave IRQ presents IRQ2 at the master PIC.
    // Deliver the SLAVE vector, not master IRQ2's vector. Both PICs must EOI.
    const auto master_irq=pic_connected()?master_.pending():0;
    if(master_irq){
      const unsigned n=master_irq-1;
      if(n==2&&slave_irq){
        const unsigned sn=slave_irq-1;
        if(cpu.raise_external_irq(std::uint8_t(slave_.vector+sn))){
          slave_.accepted(sn);master_.accepted(2);
          ++irq_delivered_;if(sn==6)++ata_irq_delivered_;
          if(sn==7)++atapi_irq_delivered_;
          if(sn==AcpiC06::sci_irq-8)++sci_irqs_;
          if(sn==kRtcLine-8)++rtc_irq8_delivered_;
        }
      }else if(cpu.raise_external_irq(std::uint8_t(master_.vector+n))){
        master_.accepted(n);++irq_delivered_;
      }
    }
  }

  // The current step has already polled the board. Stop the batch before
  // another tick could change the interrupt or timer state visible to the CPU.
  unsigned batch_limit(unsigned steps) const {
    if (deliverable_nmi(bsp()) || (pc_.cpu.flag(cosmic_pc::Cpu::IF) && interrupt_pending()))
      return std::min(steps, 1U);
    return device_batch_limit(steps);
  }

  unsigned device_batch_limit(unsigned steps) const {
    if(prior_tick_ || powered_off_ || pc_.cpu.x87_ferr_asserted()!=ferr_was_asserted_ ||
       (keyboard_ && keyboard_->needs_irq()) || aux_irq() || loop_irq() ||
       (kd_serial_ && kd_serial_->irq_edge_pending())) return std::min(steps, 1U);
    steps = deadline_batch_limit(steps);
    // A masked PM event still latches status. An already-latched event
    // cannot create a second SCI before the guest clears its status.
    std::uint64_t edge = (pm_enable_ & 1U) && !(pm_status_ & 1U) ? pm_timer_edge_in() : UINT64_MAX;
    constexpr auto board_hz = cosmic_pc::PcMachine::kVirtualCyclesPerSecond;
    const auto hpet_delta = hpet_.ticks_to_next_interrupt();
    if (hpet_delta && hpet_delta <= std::uint64_t(steps) * HpetC06::frequency / board_hz + 1)
      edge = std::min(edge, std::max(UINT64_C(1), hpet_delta * board_hz / HpetC06::frequency));
    if (pit_.enabled && pit0_can_queue())
      edge = std::min<std::uint64_t>(edge, pit_.counter*kPitClockDivider-pit_phase_);
    if ((rtc_b_ & kRtcPeriodic) && !(rtc_c_ & kRtcIrq))
      edge = std::min(edge, rtc_next_periodic_tick_-ticks_);
    if (local_timer_can_queue(bsp()))
      edge = std::min<std::uint64_t>(edge, bsp().timer_cycles);
    if (edge >= steps) return steps;
    if (!edge) return std::min(1U, steps);
    if (!active_clock_running_) edge = edge * cpu_clock_ratio_ - cpu_cycle_phase_;
    return static_cast<unsigned>(std::min<std::uint64_t>(steps, edge));
  }
  void advance_batch(unsigned extra_steps) {
    if(active_clock_running_){
      if(extra_steps>=128 || armed_deadlines_ || hpet_.enabled())sync_active_clock();
      return;
    }
    // Carry the partial device tick across batches and individual instructions.
    const auto cycles = std::uint64_t(cpu_cycle_phase_) + extra_steps;
    const auto device_ticks = cycles / cpu_clock_ratio_;
    cpu_cycle_phase_ = static_cast<unsigned>(cycles % cpu_clock_ratio_);
    const auto previous_cycles = cpu_cycles_;
    advance_firmware_tsc(extra_steps);
    if (armed_deadlines_) update_tsc_deadlines(previous_cycles);
    const auto previous = ticks_;
    ticks_ += device_ticks;
    sync_hpet();
    latch_pm_timer_edge(previous);
    const auto pit_elapsed=std::uint64_t(pit_phase_)+device_ticks;
    advance_pit0(pit_elapsed/kPitClockDivider);
    // Channel 2 only drives the speaker output. It can cross expirations
    // within a batch while leaving the guest-visible counter exact.
    if((speaker_control_&1)&&pit2_.enabled)pit2_.advance_without_irq(pit_elapsed/kPitClockDivider);
    pit_phase_=pit_elapsed%kPitClockDivider;
    advance_apic_timer(bsp(),device_ticks);
  }
  std::uint64_t projected_idle_ticks_=0;
  unsigned advance_idle(unsigned max_extra) {
    if(!pc_.cpu.halted)return 0;
    if(!pc_.cpu.flag(cosmic_pc::Cpu::IF)) {
      // A masked HLT still consumes virtual time. The CPU transition is
      // identity up to the next device edge. No guest instructions retire.
      // Stay on the polling path for a live clock, observers or other CPUs.
      if(!max_extra || !pc_.cpu.laplace_connected() || pc_.cpu.fault ||
         prior_tick_ || prior_idle_advance_ || target_projection_hook_ ||
         active_clock_running_ || clock_pacing_enabled_ || secondary_can_run() ||
         armed_deadlines_ || hpet_.enabled() || bsp().timer_cycles ||
         (rtc_b_ & kRtcPeriodic) || sci_active_ || ferr_was_asserted_) return 0;
      unsigned grant=std::min(max_extra,4096u);
      // Even if a mask coalesces deliveries, preserve the exact poll that
      // latches a PIT expiration and propagates it to the cascaded PIC.
      if(pit_.enabled) {
        const auto edge=std::uint64_t(pit_.counter)*kPitClockDivider;
        if(edge<=pit_phase_+1u)return 0;
        grant=unsigned(std::min<std::uint64_t>(grant,edge-pit_phase_-1));
      }
      const auto extra=batch_limit(grant+1)-1;
      if(extra){advance_batch(extra);projected_idle_ticks_+=extra;}
      return extra;
    }
    sync_active_clock();
    const auto extra=batch_limit(max_extra+1)-1;
    advance_batch(extra);
    return extra;
  }

  bool installer_dma_ram(std::uint64_t address, std::size_t length) const {
    using Pc = cosmic_pc::PcMachine;
    const auto& memory = pc_.cpu.memory;
    if (!length || address >= memory.size() || length > memory.size() - address) return false;
    const auto overlaps = [&](std::uint64_t start, std::uint64_t bytes) {
      return bytes && address < start + bytes && start < address + length;
    };
    return !overlaps(Pc::kConventionalRamEnd, Pc::kExtendedRamStart - Pc::kConventionalRamEnd) &&
           !overlaps(Pc::kPciMmioBase, Pc::kPciMmioBytes) &&
           !overlaps(Pc::kIoApicAddress, Pc::kLegacyPhysicalLimit - Pc::kIoApicAddress) &&
           !overlaps(cosmic_pc::PcVideo::kFramebufferAddress, cosmic_pc::PcVideo::kApertureBytes) &&
           (!memory.has_window() || !overlaps(memory.window_base(), memory.window_bytes())) &&
           !mmio_range_claim(address, length);
  }

  void attach_mmio(cosmic_pc::Cpu& cpu, LocalApic& apic) {
    cpu.mmio_claim_hook = [this](std::uint64_t address) {
      if (outside_mmio_claims(address, 1)) return false;
      return HpetC06::owns(address) || mmio_claim(address) ||
             (PrimePciEcam::owns(address) && pci_ecam_enabled()) ||
             (tpm_crb_ && TpmCrb::owns(address)) ||
             (installer_nvme_ && installer_nvme_->owns(address)) ||
             (qssd_ahci_ && qssd_ahci_->owns(address)) ||
             (installer_usb3_ && installer_usb3_->owns(address)) ||
             (nic_ && nic_->owns(address)) ||
             (snd_ && snd_->owns(address)) ||
             (bal_ && bal_->owns(address)) ||
             (rgpu_ && rgpu_->claims(address)) ||
             (gpu_ && gpu_->claims(address)) || pci_mmio_claim(address) ||
             (prior_mmio_claim_ && prior_mmio_claim_(address));
    };
    cpu.mmio_range_claim_hook = [this](std::uint64_t start, std::size_t length) {
      return mmio_range_claim(start, length);
    };
    // The same certificate as outside_mmio_claims(), answered inside the CPU.
    cpu.mmio_range_claim_floor = prior_mmio_claim_ ? 0 : kMmioClaimFloor;
    cpu.mmio_range_claim_ceiling = prior_mmio_claim_ ? 0 : kMmioClaimCeiling;
    cpu.mmio_read_hook = [this, &apic](std::uint64_t address) {
      if (HpetC06::owns(address)) return std::optional<std::uint8_t>(read_hpet(address, 1));
      if (PrimePciEcam::owns(address) && pci_ecam_enabled())
        return std::optional<std::uint8_t>(pci_read_data(pci_ecam_access(address, 1)));
      if (mmio_claim(address)) {
        sync_apic_clock(apic);
        return mmio_byte(apic, address);
      }
      if (tpm_crb_ && TpmCrb::owns(address))
        return std::optional<std::uint8_t>(tpm_crb_->read(address,1));
      if (installer_nvme_ && installer_nvme_->owns(address))
        return std::optional<std::uint8_t>(installer_nvme_->read_mmio(address, 1));
      if (qssd_ahci_ && qssd_ahci_->owns(address))
        return std::optional<std::uint8_t>(qssd_ahci_->read_mmio(address, 1));
      if (installer_usb3_ && installer_usb3_->owns(address))
        return std::optional<std::uint8_t>(installer_usb3_->read_mmio(address, 1));
      if (nic_ && nic_->owns(address))
        return std::optional<std::uint8_t>(nic_->read_mmio(address, 1));
      if (snd_ && snd_->owns(address))
        return std::optional<std::uint8_t>(snd_->read_mmio(address, 1));
      if (bal_ && bal_->owns(address))
        return std::optional<std::uint8_t>(bal_->read_mmio(address, 1));
      if (rgpu_ && rgpu_->claims(address))
        return std::optional<std::uint8_t>(rgpu_->read(address));
      if (gpu_ && gpu_->claims(address)) {
        apic.cpu->note_guest_gpu_access();
        return std::optional<std::uint8_t>(gpu_->read(address));
      }
      if (prior_mmio_read_) {
        const auto value = prior_mmio_read_(address);
        if (value || (prior_mmio_claim_ && prior_mmio_claim_(address))) return value;
      }
      // Undecoded addresses in the PCI aperture have no RAM behind them.
      return pci_mmio_claim(address) ? std::optional<std::uint8_t>{0xff} : std::nullopt;
    };
    cpu.mmio_write_hook = [this, &apic](std::uint64_t address, std::uint8_t value) {
      if (HpetC06::owns(address)) {
        write_hpet(address, 1, value);
        return true;
      }
      if (PrimePciEcam::owns(address) && pci_ecam_enabled())
        return pci_write_data(pci_ecam_access(address, 1, value));
      if (mmio_claim(address)) {
        sync_apic_clock(apic);
        return mmio_write(apic, address, value);
      }
      if (tpm_crb_ && TpmCrb::owns(address)) {
        tpm_crb_->write(address,1,value);
        return true;
      }
      if (installer_nvme_ && installer_nvme_->owns(address)) {
        installer_nvme_->write_mmio(address, 1, value);
        return true;
      }
      if (qssd_ahci_ && qssd_ahci_->owns(address)) {
        qssd_ahci_->write_mmio(address, 1, value);
        return true;
      }
      if (installer_usb3_ && installer_usb3_->owns(address)) {
        installer_usb3_->write_mmio(address, 1, value);
        return true;
      }
      if (nic_ && nic_->owns(address)) {
        nic_->write_mmio(address, 1, value);
        return true;
      }
      if (snd_ && snd_->owns(address)) {
        snd_->write_mmio(address, 1, value);
        return true;
      }
      if (bal_ && bal_->owns(address)) {
        bal_->write_mmio(address, 1, value);
        return true;
      }
      if (rgpu_ && rgpu_->claims(address)) return rgpu_->write(address, value);
      if (gpu_ && gpu_->claims(address)) {
        const bool accepted = gpu_->write(address, value);
        if (accepted) apic.cpu->note_guest_gpu_access();
        return accepted;
      }
      if (prior_mmio_write_) {
        const bool written = prior_mmio_write_(address, value);
        if (written || (prior_mmio_claim_ && prior_mmio_claim_(address))) return written;
      }
      return pci_mmio_claim(address);
    };
    cpu.mmio_read32_hook = [this, &apic](std::uint64_t address) {
      if (HpetC06::owns(address)) return std::optional<std::uint32_t>(read_hpet(address, 4));
      if (PrimePciEcam::owns(address) && pci_ecam_enabled())
        return std::optional<std::uint32_t>(pci_read_data(pci_ecam_access(address, 4)));
      if (mmio_claim(address)) {
        sync_apic_clock(apic);
        return mmio_register(apic, address);
      }
      if (tpm_crb_ && TpmCrb::owns(address))
        return std::optional<std::uint32_t>(tpm_crb_->read(address,4));
      if (installer_nvme_ && installer_nvme_->owns(address))
        return std::optional<std::uint32_t>(installer_nvme_->read_mmio(address, 4));
      if (qssd_ahci_ && qssd_ahci_->owns(address))
        return std::optional<std::uint32_t>(qssd_ahci_->read_mmio(address, 4));
      if (installer_usb3_ && installer_usb3_->owns(address))
        return std::optional<std::uint32_t>(installer_usb3_->read_mmio(address, 4));
      if (nic_ && nic_->owns(address))
        return std::optional<std::uint32_t>(std::uint32_t(nic_->read_mmio(address, 4)));
      if (snd_ && snd_->owns(address))
        return std::optional<std::uint32_t>(std::uint32_t(snd_->read_mmio(address, 4)));
      if (bal_ && bal_->owns(address))
        return std::optional<std::uint32_t>(std::uint32_t(bal_->read_mmio(address, 4)));
      if (rgpu_ && rgpu_->claims(address, 4))
        return std::optional<std::uint32_t>(rgpu_->read32(address));
      if (gpu_ && gpu_->claims(address)) {
        apic.cpu->note_guest_gpu_access();
        return std::optional<std::uint32_t>(gpu_->read32(address));
      }
      return prior_mmio_read32_ ? prior_mmio_read32_(address) : std::nullopt;
    };
    cpu.mmio_write32_hook = [this, &apic](std::uint64_t address, std::uint32_t value)
        -> std::optional<bool> {
      if (HpetC06::owns(address)) {
        write_hpet(address, 4, value);
        return true;
      }
      if (PrimePciEcam::owns(address) && pci_ecam_enabled())
        return pci_write_data(pci_ecam_access(address, 4, value));
      if (mmio_claim(address)) {
        sync_apic_clock(apic);
        apic.mmio_pending = {};
        return mmio_commit(apic, address, value);
      }
      if (tpm_crb_ && TpmCrb::owns(address)) {
        tpm_crb_->write(address,4,value);
        return true;
      }
      if (installer_nvme_ && installer_nvme_->owns(address)) {
        installer_nvme_->write_mmio(address, 4, value);
        return true;
      }
      if (qssd_ahci_ && qssd_ahci_->owns(address)) {
        qssd_ahci_->write_mmio(address, 4, value);
        return true;
      }
      if (installer_usb3_ && installer_usb3_->owns(address)) {
        installer_usb3_->write_mmio(address, 4, value);
        return true;
      }
      if (nic_ && nic_->owns(address)) {
        nic_->write_mmio(address, 4, value);
        return true;
      }
      if (snd_ && snd_->owns(address)) {
        snd_->write_mmio(address, 4, value);
        return true;
      }
      if (bal_ && bal_->owns(address)) {
        bal_->write_mmio(address, 4, value);
        return true;
      }
      if (rgpu_ && rgpu_->claims(address, 4)) return rgpu_->write32(address, value);
      if (gpu_ && gpu_->claims(address)) {
        if (gpu_->write32(address, value)) {
          apic.cpu->note_guest_gpu_access();
          return true;
        }
        return std::nullopt;
      }
      return prior_mmio_write32_ ? prior_mmio_write32_(address, value) : std::nullopt;
    };
    cpu.mmio_read64_hook = [this, &apic](std::uint64_t address) -> std::optional<std::uint64_t> {
      if (HpetC06::owns(address)) return read_hpet(address, 8);
      if (prior_mmio_read64_) {
        if (const auto value = prior_mmio_read64_(address)) return value;
      }
      if (!gpu_can_decode_wide_mmio(address)) return std::nullopt;
      const auto value = gpu_->read_scanout64(address);
      if (value) apic.cpu->note_guest_gpu_access();
      return value;
    };
    cpu.mmio_write64_hook = [this, &apic](std::uint64_t address, std::uint64_t value) -> std::optional<bool> {
      if (HpetC06::owns(address)) {
        write_hpet(address, 8, value);
        return true;
      }
      if (prior_mmio_write64_) {
        if (const auto written = prior_mmio_write64_(address, value)) return written;
      }
      if (gpu_can_decode_wide_mmio(address) && gpu_->write_scanout64(address, value)) {
        apic.cpu->note_guest_gpu_access();
        return true;
      }
      return std::nullopt;
    };
  }

  bool gpu_can_decode_wide_mmio(std::uint64_t address) const noexcept {
    return gpu_ && !(installer_nvme_ && installer_nvme_->claims(address, 8)) &&
           !(qssd_ahci_ && qssd_ahci_->claims(address, 8)) &&
           !(installer_usb3_ && installer_usb3_->claims(address, 8)) &&
           !(nic_ && nic_->claims(address, 8)) &&
           !(snd_ && snd_->claims(address, 8)) &&
           !(bal_ && bal_->claims(address, 8)) &&
           !(rgpu_ && rgpu_->claims(address, 8));
  }

  bool needs_service(const LocalApic& apic) const noexcept {
    return apic.init_pending || apic.startup_vector ||
           (apic.started && infinite_core_smp_.permits_execution(apic.cpu->apic_id()) &&
            (!apic.cpu->halted || deliverable_nmi(apic) || apic.cpu->flag(cosmic_pc::Cpu::IF)));
  }
  void apply_startup(LocalApic& apic) {
    auto& cpu = *apic.cpu;
    const auto id = cpu.apic_id();
    if (apic.init_pending) {
      paused_at_steps_[id] = 0;
      startup_ipis_.init_applied_mask |= 1U << id;
      ++startup_trace_[id].init_applied;
      const auto sipi = apic.startup_vector;
      ram_views_before_init_[id] = processor_ram_views(id);
      userspace_before_init_.publish(cpu.user_execution(), id, retired_before_init_[id]);
      retired_before_init_[id] += cpu.instructions;
      if (id) secondary_crypto_before_init_.add(cpu);
      ether_steps_before_init_[id] += cpu.ether_arm64_stats().steps;
      translated_families_before_init_.add(cpu.translated_families());
      const auto& interpreter = cpu.state_vector_interpreter_stats();
      state_vector_steps_before_init_[id] += cpu.ether_arm64_stats().state_vector_steps +
                                              interpreter.projected_steps;
      interpreter_before_init_[id].add(interpreter);
      cpu.reset_preserving_timestamp_state(0, 0);
      set_tsc_deadline(apic, 0);
      apic = LocalApic{&cpu};
      apic.startup_vector = sipi;
      for (unsigned line = 0; line < io_remote_targets_.size(); ++line) {
        io_remote_targets_[line] &= ~(1U << id);
        if (!io_remote_targets_[line]) io_remote_vector_[line] = 0;
      }
    }
    if (apic.startup_vector) {
      const auto vector = infinite_core_smp_.take_sipi(id);
      cpu.reset_preserving_timestamp_state(std::uint16_t(vector) << 8, 0);
      cpu.a20_enabled = pc_.cpu.a20_enabled;
      apic.started = true;
      apic.startup_vector.reset();
      apic.last_tick = ticks_;
      ++startup_ipis_.sipi_targets_applied;
      ++startup_trace_[id].sipi_applied;
      startup_trace_[id].last_sipi_vector = vector;
      startup_ipis_.sipi_applied_mask |= 1U << id;
    }
  }
  static constexpr unsigned kSmpQuantum = 32;
  // Longest RAM lane run before the processor returns to the scheduler.
  static constexpr unsigned kRamLaneSteps = 4096;
  static constexpr unsigned kTimedSmpGrant = 512;
  static constexpr unsigned kExtendedSmpQuantum = 4096;
  // The 32- and 64-step turns bound how long a parked or waiting processor
  // can miss a timer edge while host time keeps running. With the work clock
  // guest time moves only with retired steps, so a turn of this many steps can
  // delay an edge by at most kWorkClockTurnSteps / steps-per-second of guest
  // time per running processor. A processor's own interrupts are still checked
  // before every instruction batch of its turn.
  static constexpr unsigned kWorkClockTurnSteps = 512;
  unsigned turn_steps(unsigned host_clock_steps) const noexcept {
    return work_clock_steps_per_second_ ? std::max(host_clock_steps, work_clock_turn_steps_) : host_clock_steps;
  }

  bool refresh_parked_processor(unsigned id) {
    const auto& apic = apics_[id];
    const bool parked = active_clock_running_ && apic.started &&
                        (apic.cpu->halted || causal_park_[id].active) &&
                        !apic.init_pending && !apic.startup_vector;
    parked_processors_.set(id, parked);
    parked_irq_processors_.set(id, parked && apic.cpu->flag(cosmic_pc::Cpu::IF));
    return parked;
  }

  bool parked_needs_short_grant() const {
    return parked_irq_processors_.any() || (parked_processors_[0] && prior_tick_);
  }

  void refresh_parked_processors() {
    parked_processors_.reset();
    parked_irq_processors_.reset();
    if (!active_clock_running_) return;
    for (unsigned id = 0; id < startup_extent_; ++id)
      refresh_parked_processor(id);
  }

  // The dispatch owns this snapshot. Its CPUs have no worker, so their timers
  // can be sampled under the device bus without touching another worker's CPU.
  // Queue a wake; only the target's executor may enter its interrupt handler.
  void poll_parked_processors() {
    if (!active_clock_running_ || parked_processors_.none()) return;
    sync_active_clock();
    if (parked_processors_[0]) {
      if (prior_tick_) prior_tick_();
      poll(false);
    }
    for (unsigned id = 0, mask = parked_processors_.to_ulong(); mask; ++id, mask >>= 1) {
      if (!(mask & 1U)) continue;
      auto& apic = apics_[id];
      if (id) update_secondary_timer(apic);
      if (causal_park_[id].active) {
        // It resumes when a cell it depends on changed, when it has an
        // interrupt to take, or at its horizon. It needs no wake grant: it is
        // a running processor again and takes its next ordinary turn.
        auto& park = causal_park_[id];
        ++park.polls_parked;
        const bool interrupt = apic.init_pending || apic.startup_vector || deliverable_nmi(apic) ||
            (parked_irq_processors_[id] && (id ? deliverable_lapic_vector(apic) != 0 : interrupt_pending()));
        if (interrupt) {
          end_causal_wait(id, WaitEnd::Interrupt);
        } else if (!apic.cpu->wait_holds(park.wait)) {
          // The change is published where it is seen; Bridge X hands it to
          // whoever depends on that cell.
          for (unsigned i = 0; i < park.wait.cells; ++i)
            pc_.mundo.bridge().emit({mundo_x::state::Component::Memory, mundo_x::state::Effect::Written,
                pc_.ram_authority(), 0, park.wait.cell[i].address, park.wait.cell[i].width, pc_.cpu.instructions});
          park.told_by_bridge += park.told;
          end_causal_wait(id, WaitEnd::Cell);
        } else if (++park.polls >= kCausalHorizonPolls) {
          end_causal_wait(id, WaitEnd::Horizon);
        }
        if (!park.active) refresh_parked_processor(id);
        continue;
      }
      if (!wake_pending_[id] && (apic.init_pending || apic.startup_vector || deliverable_nmi(apic) ||
          (parked_irq_processors_[id] &&
           (id ? deliverable_lapic_vector(apic) != 0 : interrupt_pending())))) {
        wake_pending_.set(id);
        wake_budget_[id] = kSmpQuantum;
      }
    }
  }

  std::optional<unsigned> supervisor_irq_target(const std::array<unsigned, kMaxProcessors>& runnable,
                                                unsigned count) const {
    if (!guest_supervisor_.handoff_step || supervisor_regular_grant_due_ || count < 2 ||
        pc_.cpu.is_real_mode()) return std::nullopt;
    const auto first = std::lower_bound(runnable.begin(), runnable.begin() + count, next_serial_cpu_);
    const auto start = static_cast<unsigned>(first - runnable.begin()) % count;
    for (unsigned offset = 0; offset < count; ++offset) {
      const auto id = runnable[(start + offset) % count];
      const auto& apic = apics_[id];
      if (apic.init_pending || apic.startup_vector) continue; // Handled by the existing startup path.
      if (deliverable_nmi(apic) || (apic.cpu->flag(cosmic_pc::Cpu::IF) &&
          (id ? deliverable_lapic_vector(apic) != 0 : interrupt_pending()))) return id;
    }
    return std::nullopt;
  }

  unsigned smp_quantum(const std::array<unsigned, kMaxProcessors>& runnable, unsigned count) const {
    for (unsigned slot = 0; slot < count; ++slot) {
      const auto& apic = apics_[runnable[slot]];
      const auto& cpu = *apic.cpu;
      if (!apic.started || apic.init_pending || apic.startup_vector || deliverable_nmi(apic) || local_timer_can_queue(apic) ||
          cpu.halted || cpu.flag(cosmic_pc::Cpu::IF | cosmic_pc::Cpu::TF) ||
          !cpu.is_long_mode() || !cpu.ether_arm64_block_candidate()) return kSmpQuantum;
    }
    return std::max(kSmpQuantum, batch_limit(kExtendedSmpQuantum));
  }

  unsigned secondary_batch_limit(const LocalApic& apic, unsigned remaining) const {
    const bool accepts_irq = apic.cpu->flag(cosmic_pc::Cpu::IF);
    // A masked request stays in IRR. A translated block cannot change guest
    // interrupt priority or issue an EOI without returning to the device bus.
    if (deliverable_nmi(apic) || (accepts_irq && deliverable_lapic_vector(apic))) return 1;
    auto limit = device_batch_limit(remaining);
    if (accepts_irq && local_timer_can_queue(apic))
      limit = unsigned(std::min<std::uint64_t>(limit, apic.timer_cycles));
    return limit;
  }

  static bool grouped_loop_candidate(const cosmic_pc::Cpu& cpu) {
    return cpu.scan_loop_batch_candidate() || cpu.shift_loop_batch_candidate() ||
           cpu.zero_loop_batch_candidate() || cpu.wide_multiply_loop_batch_candidate() ||
           cpu.sha256_loop_batch_candidate() ||
           cpu.ci_mulsub32_loop_candidate() || cpu.laplace_word_loop_candidate();
  }

  unsigned retire_secondary_loop(cosmic_pc::Cpu& cpu, unsigned limit, Clock::time_point deadline,
                                 bool preserve_ci_head = false) {
    if (cpu.sha256_loop_batch_candidate()) return cpu.try_sha256_loop_batch(limit, deadline);
    if (cpu.ci_mulsub32_loop_candidate()) {
      // Same write pins and grant as the wide multiply loop below. A foreign
      // loop of this shape, or a rejected attempt, continues as before.
      // If the peers are parked, leaving a verified head untouched allows
      // a full row on the next turn. Never fragment that handoff.
      const auto steps = preserve_ci_head && !cpu.ci_piece_offset() && !cpu.ci_power_candidate()
          ? cpu.try_ci_mulsub32_loop_batch(limit) : cpu.try_ci_dispatch(limit);
      if (steps) return steps;
    }
    if (cpu.scan_loop_batch_candidate()) {
      const auto steps = cpu.try_scan_loop_batch(limit);
      secondary_scan_steps_ += steps;
      return steps;
    }
    if (cpu.shift_loop_batch_candidate()) {
      const auto steps = cpu.try_shift_loop_batch(limit);
      secondary_shift_steps_ += steps;
      return steps;
    }
    if (cpu.zero_loop_batch_candidate()) {
      const auto steps = retire_zero_fill(cpu, limit);
      secondary_zero_steps_ += steps;
      return steps;
    }
    // These operations retire through secondary_multiply_steps_ exactly once.
    if (cpu.laplace_word_loop_candidate()) {
      const auto steps = cpu.try_laplace_word_loop(limit);
      secondary_multiply_steps_ += steps;
      return steps;
    }
    if (!cpu.wide_multiply_loop_batch_candidate()) return 0;
    const auto steps = unsigned(cpu.try_counter_loop_batch(limit));
    secondary_multiply_steps_ += steps;
    return steps;
  }

  // Thirty-two rounds of eleven instructions fill one 4 KiB page.
  static constexpr unsigned kZeroFillPageSteps = 352;
  // True only where retire_secondary_loop would reach the page fill.
  static bool zero_fill_candidate(const cosmic_pc::Cpu& cpu) {
    return cpu.is_long_mode() && cpu.zero_loop_batch_candidate() && !cpu.sha256_loop_batch_candidate() &&
           !cpu.ci_mulsub32_loop_candidate() && !cpu.scan_loop_batch_candidate() &&
           !cpu.shift_loop_batch_candidate();
  }
  // Windows zeroes a large page with one KeZeroPages call, and the fill
  // operator stops at every 4 KiB boundary. A page costs the host far less
  // than waiting for the bus behind a peer's slice (1.8 us against 106 us in
  // the 2026-12-07 phone run), so handing the bus over after each page left
  // the zeroing thread waiting nearly all the time. Each further page here is
  // another complete operator call: its own translation, alias, page-table
  // and coherent-cell guards, its own registers, flags and retired steps. The
  // only difference from separate grants is that the bus is not released.
  unsigned retire_zero_fill(cosmic_pc::Cpu& cpu, unsigned limit) {
    auto& stats = zero_fill_stats_;
    const bool sample = (stats.bursts & 63U) == 0;
    const auto start = sample ? Clock::now() : Clock::time_point{};
    // By region the operator recognises the loop once and covers the pages
    // of the burst itself; otherwise every page is a call of its own.
    const auto region = [&](unsigned done) { return zero_fill_region_ ? zero_fill_burst_pages_ - done : 1U; };
    const auto note_region = [&](unsigned retired) {
      const auto covered = cpu.last_zero_fill_pages();
      if (covered > 1) {
        ++stats.regions;
        stats.region_pages += covered;
        stats.region_steps += retired;
        stats.largest_region_pages = std::max(stats.largest_region_pages, covered);
      }
      return covered;
    };
    auto steps = cpu.try_zero_loop_batch(limit, region(0));
    if (!steps) return 0;
    unsigned pages = note_region(steps);
    while (pages < zero_fill_burst_pages_ && limit - steps >= kZeroFillPageSteps && zero_fill_candidate(cpu)) {
      const auto more = cpu.try_zero_loop_batch(limit - steps, region(pages));
      if (!more) break;
      steps += more;
      pages += note_region(more);
    }
    ++stats.bursts;
    stats.pages += pages;
    stats.steps += steps;
    stats.largest_burst_pages = std::max(stats.largest_burst_pages, pages);
    if (sample) {
      ++stats.sampled_bursts;
      stats.sampled_pages += pages;
      stats.sampled_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
    }
    return steps;
  }
  // The grant of a page fill counts pages, not the peers' instruction slices.
  // The caller states how many steps it can account for beyond its grant.
  unsigned zero_fill_grant(const cosmic_pc::Cpu& cpu, unsigned grant, unsigned ceiling) const {
    if (zero_fill_burst_pages_ < 2 || ceiling <= grant || !zero_fill_candidate(cpu)) return grant;
    return std::min(ceiling, std::max(grant, zero_fill_burst_pages_ * kZeroFillPageSteps));
  }

  unsigned shared_loop_limit(unsigned budget) const {
    auto limit = batch_limit(budget);
    for (unsigned id = 1; id < startup_extent_; ++id) {
      const auto& apic = apics_[id];
      if (apic.init_pending || apic.startup_vector || deliverable_nmi(apic)) return 1;
      if (!apic.started || !apic.cpu->flag(cosmic_pc::Cpu::IF)) continue;
      if (deliverable_lapic_vector(apic)) return 1;
      if (local_timer_can_queue(apic)) {
        const auto elapsed = ticks_ - apic.last_tick;
        if (elapsed >= apic.timer_cycles) return 1;
        limit = unsigned(std::min<std::uint64_t>(limit, apic.timer_cycles - elapsed));
      }
    }
    return limit;
  }

  static constexpr unsigned kMinCooperativeGrant = 12; // Two iterations of the six-instruction scan.

  unsigned run_shared_loop(cosmic_pc::Cpu& cpu, unsigned grant, Clock::time_point deadline,
                           unsigned zero_fill_ceiling = 0) {
    if (!infinite_core_smp_.permits_execution(cpu.apic_id())) return 0;
    const auto extended = zero_fill_grant(cpu, grant, zero_fill_ceiling);
    // Pending interrupts and timer edges of every processor bound it as before.
    const auto limit = shared_loop_limit(extended);
    if (limit < kMinCooperativeGrant) return 0;
    // Calls hold the shared bus. Sample execution time separately from the
    // time spent waiting for a lane; failed candidates publish no latency.
    const bool sample = (loop_timing_attempts_++ & 63U) == 0;
    const auto start = sample ? Clock::now() : Clock::time_point{};
    const auto steps = retire_secondary_loop(cpu, limit, deadline);
    zero_fill_stats_.extended_bursts += steps > grant;
    if (sample && steps) {
      ++loop_timing_.samples;
      loop_timing_.last_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
      loop_timing_.last_steps = steps;
    }
    return steps;
  }

  unsigned run_bounded_loop_with_sleeping_peers(LocalApic& apic, unsigned grant, Clock::time_point deadline,
                                                unsigned zero_fill_ceiling = 0) {
    auto& cpu = *apic.cpu;
    if (grant <= kSmpQuantum || !active_clock_running_ || !pc_.boot_acceleration_enabled() ||
        !apic.started || apic.init_pending || apic.startup_vector || cpu.halted ||
        !cpu.is_long_mode()) return 0;
    bool ci_row = false;
    if (cpu.sha256_loop_batch_candidate()) {
      // One SHA block can exceed the parked-peer slice. Retire at most one
      // after checking every device edge, then poll every parked peer again.
      grant = std::min<unsigned>(grant, cosmic_pc::sha256_loop::steps_per_block);
    } else if (cpu.zero_loop_batch_candidate()) {
      // The page fill also stops at a validated RAM page.
    } else if (cpu.ci_mulsub32_loop_candidate()) {
      // The CI.dll limb row is a RAM-only countdown with no I/O, like the page
      // fill. Without this its 16-step iterations never fit a 32-step turn
      // while idle peers sleep with IF set, which is the normal Windows case.
      ci_row = true;
      grant = std::min(grant, kExtendedSmpQuantum);
    } else return 0;

    poll_parked_processors();
    if (wake_pending_.any()) return 0;
    update_secondary_timer(apic);
    cpu.a20_enabled = pc_.cpu.a20_enabled;
    unsigned steps = 0;
    if (ci_row) {
      // Only the verified row may use this grant. A foreign loop of the same
      // shape, or a rejected attempt, keeps its ordinary 32-step turn.
      const auto limit = infinite_core_smp_.permits_execution(cpu.apic_id()) ? shared_loop_limit(grant) : 0U;
      if (limit >= kMinCooperativeGrant) steps = cpu.try_ci_dispatch(limit);
      sleeping_peer_ci_rows_ += steps != 0;
      sleeping_peer_ci_steps_ += steps;
    } else {
      steps = run_shared_loop(cpu, grant, deadline, zero_fill_ceiling);
    }
    if (steps) poll_parked_processors();
    return steps;
  }

  // The AP has reached a checked RAM or register loop. Commit one block
  // on the calling lane while it owns the bus, then service the BSP before
  // allowing another block. An IPI or an MMIO operation returns to dispatch.
  unsigned run_paired_loop(unsigned id, unsigned budget, Clock::time_point deadline,
                           bool& register_peer) {
    const bool previous_register_peer = register_peer;
    register_peer = false;
    auto& apic = apics_[id];
    auto& primary = pc_.cpu;
    if (!active_clock_running_ || !pc_.boot_acceleration_enabled() || !pc_.guest_execution_available() ||
        !apic.started || apic.init_pending || apic.startup_vector || apic.cpu->halted ||
        !grouped_loop_candidate(*apic.cpu) || (primary.halted && primary.flag(cosmic_pc::Cpu::IF)))
      return 0;
    const bool parked = primary.halted;
    const unsigned peer_limit = previous_register_peer ? 32768U : kExtendedSmpQuantum;
    const unsigned grant = parked ? std::min(65536U, budget) : std::min(peer_limit, budget / 2);
    if (grant < kMinCooperativeGrant) return 0;
    apic.cpu->a20_enabled = primary.a20_enabled;
    update_secondary_timer(apic);
    const cosmic_pc::MemoryFabric::ExclusiveRamReads exclusive(primary.memory);
    const auto steps = run_shared_loop(*apic.cpu, grant, deadline);
    if (!steps) return 0;
    record_infinite_core_worker(id, 0);
    ++paired_loop_blocks_;
    paired_loop_steps_ += steps;
    const auto before = primary.instructions;
    const auto start_ip = primary.eip;
    const auto counters_before = pc_.boot_acceleration().counter_loop_steps;
    // A complete AP iteration may leave a few steps of its share. Use them
    // on the peer so the next call starts at the validated AP backedge.
    const unsigned peer = parked ? 1U : steps + std::min(2U * (grant - steps), 16U);
    run_bsp(std::min(budget - steps, peer), deadline);
    // Widen the next pair only after the canonical BSP decoder has retired
    // this same short register countdown for an entire share (at most two
    // scalar boundary instructions). A polling loop that reads shared RAM
    // keeps its normal turn, so it can send an IPI as its condition changes.
    const auto peer_steps = primary.instructions - before;
    const auto counter_steps = pc_.boot_acceleration().counter_loop_steps - counters_before;
    if (budget - steps > peer_steps && counter_steps >= 128 && counter_steps + 2 >= peer_steps &&
        primary.eip == start_ip && primary.is_long_mode() && !primary.halted &&
        !primary.flag(cosmic_pc::Cpu::IF | cosmic_pc::Cpu::TF) && pc_.guest_execution_available()) {
      if (!primary.counter_loop_batch_candidate()) run_bsp(1, deadline);
      const auto& branch = primary.last_decoded_bytes();
      register_peer = primary.counter_loop_batch_candidate() && branch.size() == 2 &&
                      branch[0] == 0x75 && branch[1] >= 0xf9;
    }
    return steps + unsigned(primary.instructions - before);
  }

  // sleeping_peers: this is a 32-step turn granted while other processors
  // are parked with IF set. A turn that reaches the verified CI row with too
  // little left ends there, so the next dispatch starts on the row and
  // run_bounded_loop_with_sleeping_peers can retire it whole.
  void run_secondary(unsigned id, unsigned budget, Clock::time_point deadline,
                     std::unique_lock<cosmic_pc::BusMutex>* bus = nullptr, bool* pause_yielded = nullptr,
                     unsigned worker_lane = 0, bool sleeping_peers = false,
                     unsigned* fill_credit = nullptr) {
    end_causal_wait(id, WaitEnd::Run);
    // Count actual guest work on the coordinator too, not just worker-pool
    // dispatches. The cumulative counter survives a target-local INIT.
    struct LaneEvidence {
      PcMotherboardC06& board;
      unsigned id, lane;
      std::uint64_t before;
      ~LaneEvidence() {
        if (board.processor_steps(id) > before) board.record_infinite_core_worker(id, lane);
      }
    } lane_evidence{*this, id, worker_lane, processor_steps(id)};
    using Clock = cosmic_pc::PcMachine::RunClock;
    const bool timed = deadline != Clock::time_point::max();
    auto& apic = apics_[id];
    auto& cpu = *apic.cpu;
    unsigned dispatches = 0;
    std::optional<std::uint64_t> rejected_vector_ip;
    for (unsigned used = 0; used < budget;) {
      // The workers have joined before shared RAM or devices can change.
      if ((dispatches++ & 7U) == 0) {
        if (timed && Clock::now() >= deadline) return;
        sync_active_clock();
      }
      if (faulted_processor_ || powered_off_ ||
          pc_.guest_restart() != cosmic_pc::PcMachine::GuestRestart::None) return;
      apply_startup(apic);
      if (!apic.started || !infinite_core_smp_.permits_execution(id)) return;
      cpu.a20_enabled = pc_.cpu.a20_enabled;
      update_secondary_timer(apic);
      if (!deliver_nmi(apic)) deliver_lapic_irq(apic);
      if (cpu.fault) {
        faulted_processor_ = id;
        return;
      }
      if (cpu.halted) return;
      cpu.admit_user_execution_probe();
      observe_guest_mode(cpu);
      const auto remaining = budget - used;
      using Machine = cosmic_pc::PcMachine;
      using D = cosmic_pc::LaplaceDispatch;
      const bool codec = cpu.laplace_codec_stop(cpu.eip);
      const bool accelerate = !codec && pc_.boot_acceleration_enabled();
      const auto off = Machine::disabled_batches();  // diagnosis only (PROBE_NOBATCH)
      if (accelerate && !(off & Machine::kOffRep) && cpu.rep_batch_candidate()) {
        if (const auto elements = cpu.try_rep_batch(secondary_batch_limit(apic, remaining))) {
          secondary_rep_elements_ += elements;
          secondary_rep_bytes_ += cpu.last_rep_batch_bytes();
          used += elements;
          continue;
        }
      }
      if (accelerate && !(off & Machine::kOffChecksum) && cpu.pe_checksum_loop_batch_candidate()) {
        if (const auto steps = cpu.try_pe_checksum_loop_batch(secondary_batch_limit(apic, remaining), deadline)) {
          used += steps;
          continue;
        }
      }
      if (accelerate && !(off & Machine::kOffMulx) && remaining >= cosmic_pc::Cpu::kMulxAdxChainSteps &&
          cpu.mulx_adx_chain_candidate() && (!timed || Clock::now() < deadline)) {
        if (const auto steps = cpu.try_mulx_adx_chain(secondary_batch_limit(apic, remaining))) {
          used += steps;
          continue;
        }
      }
      constexpr unsigned grouped_off = Machine::kOffScan | Machine::kOffShift | Machine::kOffZero |
                                       Machine::kOffCounter | Machine::kOffSha256;
      if (accelerate && !(off & grouped_off) && grouped_loop_candidate(cpu)) {
        if (used && cpu.ci_power_short_turn(remaining)) return;
        constexpr auto budget_reject = unsigned(cosmic_pc::Cpu::CiMulSub32Stats::Reject::Budget);
        const auto short_rows = cpu.ci_mulsub32_stats().rejects[budget_reject];
        // Only the coordinator owns this credit. Other runnable CPUs have
        // already been allocated their full slices. A validated page fill
        // may use the unassigned part of the current dispatch, just as on a
        // worker. Neither its scalar tail nor a different operator may borrow.
        unsigned limit=secondary_batch_limit(apic, remaining);
        if(fill_credit && *fill_credit && zero_fill_candidate(cpu) &&
           !wake_pending_.any() && (!timed || Clock::now()<deadline)) {
          const auto ceiling=zero_fill_grant(cpu,remaining,remaining+*fill_credit);
          if(ceiling>remaining) {
            const auto guarded=shared_loop_limit(secondary_batch_limit(apic,ceiling));
            if(guarded>remaining)limit=guarded;
          }
        }
        if (const auto steps = retire_secondary_loop(cpu, limit, deadline, sleeping_peers && used)) {
          if(fill_credit && steps>remaining) {
            // A prefix already retired in this slice is covered by budget.
            // The region operator is bounded by limit <= remaining + credit.
            const auto excess=steps-remaining;
            *fill_credit-=excess;
            ++zero_fill_stats_.extended_bursts;
            ++zero_fill_stats_.coordinator_bursts;
            zero_fill_stats_.coordinator_extra_steps+=excess;
            return;
          }
          used += steps;
          continue;
        }
        // Only after progress: a turn that starts on the row always advances.
        if (sleeping_peers && used && cpu.ci_mulsub32_stats().rejects[budget_reject] != short_rows) return;
      }
      // Apply the same one-page XMM store coalescer as the boot CPU. Shared
      // writes stay inside the scheduler's bus grant in threaded mode.
      if (accelerate && !(off & Machine::kOffMovntdq) && cpu.movntdq_store_batch_candidate()) {
        if (const auto stores = cpu.try_movntdq_store_batch(secondary_batch_limit(apic, remaining))) {
          ++secondary_store_batches_;
          secondary_store_steps_ += stores;
          used += stores;
          continue;
        }
      }
      if (accelerate && !(off & Machine::kOffForwardCopy) && cpu.directing() &&
          cpu.forward_copy_loop_batch_candidate()) {
        if (const auto copied = cpu.try_forward_copy_loop_batch(secondary_batch_limit(apic, remaining))) {
          cpu.note_laplace_secondary_copy(copied);
          used += copied;
          continue;
        }
      }
      if (cpu.laplace_bus_pending()) cpu.laplace_bus_fallback(secondary_batch_limit(apic, remaining));
      const bool law = accelerate && !(off & Machine::kOffMemoryLaw) && cpu.memory_law_candidate();
      const bool vector = accelerate && !(off & Machine::kOffStateVector) &&
                          cpu.state_vector_batch_candidate() && rejected_vector_ip != cpu.eip;
      const bool simple = accelerate && !(off & Machine::kOffCounter) && cpu.laplace_short_counter();
      const bool packed = accelerate && !(off & Machine::kOffPacked) && cpu.laplace_packed_candidate();
      const bool native = !codec && remaining > 1 && !(off & Machine::kOffArm64) &&
                         cpu.ether_arm64_block_candidate() && !cpu.ether_arm64_known_decline();
      if (remaining == 1) cpu.note_short_ether_grant();
      if (remaining > 1 && (simple || packed || law || vector) &&
          cpu.laplace_cycle_mode() != cosmic_pc::Cpu::LaplaceCycleMode::Off) {
        const auto entry = cpu.eip;
        const auto result = cpu.try_directed_batch(D::Secondary, secondary_batch_limit(apic, remaining),
                                                    simple, packed, law, native, vector, bus, deadline, pause_yielded);
        if ((result.attempted & D::bit(D::Registers)) && result.route != D::Registers)
          rejected_vector_ip = entry;
        if (result.steps) {
          used += result.steps;
          if (pause_yielded && *pause_yielded) return;
          continue;
        }
      } else {
        if (law) {
          if (const auto steps = cpu.try_memory_law_batch(secondary_batch_limit(apic, remaining),bus,deadline)) {
            used += steps;
            continue;
          }
        }
        if (native) {
          const auto limit = cpu.flag(cosmic_pc::Cpu::IF) ? secondary_batch_limit(apic, remaining) : remaining;
          if (const auto steps = cpu.try_ether_arm64_block(limit, bus, deadline, pause_yielded)) {
            used += steps;
            if (pause_yielded && *pause_yielded) return;
            continue;
          }
        }
        if (vector) {
          const auto entry = cpu.eip;
          if (const auto steps = cpu.try_state_vector_batch(secondary_batch_limit(apic, remaining), deadline)) {
            used += steps;
            continue;
          }
          rejected_vector_ip = entry;
        }
      }
      if (accelerate && remaining>1 && cpu.series_candidate() &&
          !(off & (Machine::kOffSeries|Machine::kOffMulx|Machine::kOffPacked|Machine::kOffSha256|Machine::kOffMovntdq))) {
        if (const auto n=cpu.try_laplace_series(D::Secondary,secondary_batch_limit(apic,remaining),deadline)) {
          used+=n;
          continue;
        }
      }
      // Intérprete Mundo X: the tramo at RIP from its plan, under the same grant as Éter's blocks.
      if (!codec && remaining > 1 && cpu.mundo_x_enabled()) {
        const auto limit = cpu.flag(cosmic_pc::Cpu::IF) ? secondary_batch_limit(apic, remaining) : remaining;
        if (limit > 1) {
          if (const auto steps = cpu.try_mundo_x_block(limit)) {
            used += steps;
            continue;
          }
        }
      }
      const auto result = cpu.step();
      if (result == cosmic_pc::StepResult::Faulted) faulted_processor_ = id;
      if (result != cosmic_pc::StepResult::Executed) return;
      ++used;
      if (pause_yielded && cpu.last_step_was_pause()) {
        *pause_yielded = true;
        return;
      }
    }
  }

  // Resolve shared laws and independent memory effects before reserving workers. A single
  // coordinator advances several verified links. Never charge these steps
  // to the multi-worker metric, which measures a different phenomenon.
  unsigned run_joint_law(std::array<unsigned, kMaxProcessors>& ready, unsigned& count,
                         unsigned budget, Clock::time_point deadline) {
    using Machine = cosmic_pc::PcMachine;
    using Cpu = cosmic_pc::Cpu;
    if (count < 2 || budget < count * kMinParallelLoopSteps || !threaded_smp_enabled_ ||
        !active_clock_running_ || !pc_.cpu.laplace_connected() || !pc_.boot_acceleration_enabled() ||
        wake_pending_.any() || parked_needs_short_grant() ||
        (Machine::disabled_batches() & (Machine::kOffProjection | Machine::kOffStateVector)) ||
        !pc_.guest_execution_available() || !pc_.cpu.a20_enabled) return 0;
    if (sci_active_ && (io_redir_low_[AcpiC06::sci_irq] & 0x18000U) == 0x8000U &&
        !io_remote_targets_[AcpiC06::sci_irq]) return 0;

    // Choose cohorts by PC as a cheap hint only. The CPU re-reads the
    // executable page through *each* mapping and validates the complete law.
    unsigned candidates = 0;
    for (unsigned i = 0; i < count; ++i) {
      auto* c = apics_[ready[i]].cpu;
      if (c->state_vector_batch_candidate() && c->joint_candidate()) candidates |= 1u << ready[i];
    }
    candidates &= infinite_core_smp_.verified_lanes();
    if (!(candidates & (candidates - 1))) return 0;
    auto grant = std::min(budget / count, kExtendedSmpQuantum);
    for (unsigned i = 0; i < count; ++i) {
      const auto id = ready[i];
      const auto& apic = apics_[id];
      if (!apic.started || apic.init_pending || apic.startup_vector || deliverable_nmi(apic) ||
          (apic.cpu->flag(Cpu::IF) && deliverable_lapic_vector(apic))) return 0;
      if (id && local_timer_can_queue(apic)) {
        const auto elapsed = ticks_ - apic.last_tick;
        if (elapsed >= apic.timer_cycles) return 0;
        grant = unsigned(std::min<std::uint64_t>(grant, apic.timer_cycles - elapsed - 1));
      }
    }
    const auto limit = batch_limit(grant + 1);
    if (limit <= kMinParallelLoopSteps) return 0;
    auto& stats = threaded_smp_stats_;
    unsigned done = 0, retired = 0, bsp_steps = 0;
    const auto original = candidates;
    const auto stopped = [&] {
      return faulted_processor_ || !pc_.guest_execution_available() ||
          (deadline != Clock::time_point::max() && Clock::now() >= deadline);
    };
    const auto attempt = [&](unsigned mask, bool common) {
      std::array<Cpu*, kMaxProcessors> lanes;
      unsigned width=0;
      for (auto m=mask; m; m&=m-1) lanes[width++]=apics_[unsigned(__builtin_ctz(m))].cpu;
      if (width<2 || width>mundo_x::laplace::AffineLanes::width || stopped()) return;
      ++stats.joint_attempts;
      const auto answer=common ?
          Cpu::try_joint_law(lanes.data(),width,limit-1,deadline,true) :
          Cpu::try_joint_frontier(lanes.data(),width,limit-1,deadline);
      if (common) {
        ++stats.joint_common_attempts;
        ++stats.joint_common[unsigned(answer.stop)];
        if (!answer.steps) ++stats.joint_common_bytes[answer.first_byte];
      } else {
        ++stats.joint_frontier_attempts;
        ++stats.joint_frontier[unsigned(answer.stop)];
      }
      if (!answer.steps) return;
      ++stats.joint_waves;
      stats.joint_mixed += answer.lanes != count;
      stats.joint_detached += answer.detached;
      stats.joint_steps += answer.steps;
      stats.joint_projected += answer.projected;
      stats.joint_decoded_steps += answer.read_steps;
      stats.joint_fill_steps += answer.fill_steps;
      stats.joint_fill_bytes += answer.fill_bytes;
      stats.joint_stream_steps += answer.stream_steps;
      stats.joint_split_lanes += answer.split_lanes;
      stats.joint_single_lanes += answer.single_lanes;
      stats.joint_squares += answer.squares;
      stats.joint_reference_squares += answer.reference;
      stats.joint_levels += answer.levels;
      stats.joint_peak = std::max(stats.joint_peak, answer.lanes);
      stats.joint_full += answer.lanes==16;
      stats.joint_frontier_full += !common && answer.lanes==16;
      stats.joint_last_mask = answer.mask;
      done |= answer.mask;
      for (auto m=answer.mask; m; m&=m-1) {
        const auto id=unsigned(__builtin_ctz(m));
        record_infinite_core_worker(id, 0);
        if (id && apics_[id].cpu->fault) faulted_processor_ = id;
      }
      retired += answer.steps;
      bsp_steps += answer.bsp;
    };
    // Keep the established common-law probe and its original denominator.
    // A failed cohort is still eligible for the second, bounded, phase.
    while ((candidates & (candidates - 1)) && !stopped()) {
      const auto ip = apics_[unsigned(__builtin_ctz(candidates))].cpu->eip;
      unsigned group=0;
      for (auto m=candidates; m; m&=m-1) {
        const auto id=unsigned(__builtin_ctz(m));
        if (apics_[id].cpu->eip==ip) group|=1u<<id;
      }
      candidates &= ~group;
      attempt(group,true);
    }
    const auto remaining=original & ~done;
    if ((remaining & (remaining-1)) && !stopped()) {
      unsigned fills=0;
      for (auto m=remaining; m; m&=m-1) {
        const auto id=unsigned(__builtin_ctz(m));
        if (apics_[id].cpu->joint_fill_hint()) fills|=1u<<id;
      }
      // No speculative read may span a store epoch. Re-read the code
      // and operands on the shared bus after the earlier epoch retires.
      const auto off=Machine::disabled_batches();
      if (!(off & (Machine::kOffZero|Machine::kOffMovntdq))) attempt(fills,false);
      if (!(off & Machine::kOffMemoryLaw)) attempt(remaining & ~fills,false);
    }
    if (!retired) return 0;
    // Only retire confirmed lanes. Unmatched CPUs keep their original turn,
    // order and a bounded share of the remaining board budget.
    stats.joint_mask |= done;
    unsigned left = 0;
    for (unsigned i = 0; i < count; ++i)
      if (!(done & (1u << ready[i]))) ready[left++] = ready[i];
    count = left;
    if (bsp_steps) pc_.finish_parallel_ether_work();
    advance_batch(bsp_steps);
    poll_parked_processors();
    return retired;
  }

  unsigned run_parallel_ether_loops(const std::array<unsigned, kMaxProcessors>& runnable,
                                    unsigned count, unsigned budget,
                                    cosmic_pc::PcMachine::RunClock::time_point deadline,
                                    bool resident_only = false) {
    // A20 is board-wide. Normal grants synchronize the AP copies before
    // executing, but cached read jobs can still hold the earlier setting.
    if (!pc_.cpu.a20_enabled || !cosmic_pc::Cpu::ether_arm64_host() || !pc_.boot_acceleration_enabled() ||
        !pc_.guest_execution_available()) return 0;
    const auto short_grant = parked_needs_short_grant();
    if (resident_only) {
      if (!threaded_smp_enabled_) return 0;
      ++parallel_resident_ram_.attempts;
      if (count < 2) {
        ++parallel_resident_ram_.fewer_than_two_ready;
        return 0;
      }
    } else if (count < 2 || short_grant || budget < 2 * kMinParallelLoopSteps) {
      return 0;
    }
    if (sci_active_ && (io_redir_low_[AcpiC06::sci_irq] & 0x18000U) == 0x8000U &&
        !io_remote_targets_[AcpiC06::sci_irq]) {
      if (resident_only) ++parallel_resident_ram_.pending_events;
      return 0;
    }

    auto limit = resident_only ? std::min(budget, short_grant ? kSmpQuantum : 2 * kSmpQuantum) : budget;
    std::array<unsigned, kMaxProcessors> candidates{};
    unsigned candidate_count = 0, active_count = 0;
    bool has_resident_reader = false;
    const auto consider = [&](unsigned id) {
      const auto& cpu = *apics_[id].cpu;
      bool reads_ram = false;
      const auto length = resident_only ? cpu.ether_arm64_resident_block_length(reads_ram)
                                        : cpu.ether_arm64_loop_length(kParallelLoopAccess);
      if (!length) return false;
      candidates[candidate_count++] = id;
      has_resident_reader |= reads_ram;
      return true;
    };
    for (unsigned i = 0; i < count; ++i) {
      const auto id = runnable[i];
      const auto& apic = apics_[id];
      const auto& cpu = *apic.cpu;
      if (!infinite_core_smp_.permits_execution(id) || apic.init_pending || apic.startup_vector || deliverable_nmi(apic) ||
          (cpu.flag(cosmic_pc::Cpu::IF) && deliverable_lapic_vector(apic))) {
        if (resident_only) ++parallel_resident_ram_.pending_events;
        return 0;
      }
      if (id && local_timer_can_queue(apic)) {
        const auto elapsed = ticks_ - apic.last_tick;
        if (elapsed >= apic.timer_cycles) {
          if (resident_only) ++parallel_resident_ram_.pending_events;
          return 0;
        }
        limit = static_cast<unsigned>(std::min<std::uint64_t>(limit, apic.timer_cycles - elapsed - 1));
      }
      if (cpu.halted) continue;
      ++active_count;
      if (!consider(id) && !resident_only && !experimental_mixed_smp_) return 0;
    }
    if (candidate_count < 2 || (resident_only && !has_resident_reader)) {
      if (resident_only) {
        ++parallel_resident_ram_.insufficient_cached_readers;
        if (!candidate_count) ++parallel_resident_ram_.no_cached_candidate;
        else if (candidate_count == 1) ++parallel_resident_ram_.one_cached_candidate;
        else ++parallel_resident_ram_.register_only_candidates;
      }
      return 0;
    }
    // Bound one independent execution by the earliest device edge and the
    // aggregate budget, including the processors that need serial service.
    limit = batch_limit(std::min(limit, budget / active_count) + 1) - 1;
    if (limit < (resident_only ? 2U : kMinParallelLoopSteps)) {
      if (resident_only) ++parallel_resident_ram_.short_windows;
      return 0;
    }

    std::array<unsigned, kMaxProcessors> jobs{};
    std::array<cosmic_pc::Cpu::EtherLoopWork, kMaxProcessors> work{};
    const auto prepare = [&](bool ram_only) {
      unsigned ready = 0;
      for (unsigned i = 0; i < candidate_count; ++i) {
        const auto id = candidates[i];
        auto& cpu = *apics_[id].cpu;
        const auto accepted = resident_only
            ? cpu.prepare_parallel_ether_arm64_resident_block(limit, work[ready])
            : cpu.prepare_ether_arm64_loop(limit, work[ready], kParallelLoopAccess);
        if (accepted && (!ram_only || work[ready].reads_ram())) jobs[ready++] = id;
        else if (resident_only) ++parallel_resident_ram_.prepare_rejections;
        else if (!experimental_mixed_smp_) return 0U;
      }
      return ready;
    };
    const auto prepare_mixed = [&] {
      // Projected register rounds can be cheaper than starting workers.
      // Give distinct RAM readers a full grant before paying for a mixed batch.
      if (!experimental_mixed_smp_ || limit < kMixedParallelLoopSteps) return 0U;
      limit = kMixedParallelLoopSteps;
      return prepare(true);
    };
    auto job_count = resident_only || candidate_count == active_count ? prepare(false) : 0U;
    if (!resident_only && job_count < active_count) {
      job_count = prepare_mixed();
      // A runnable scalar processor need not stop two independent native
      // blocks. Join the workers before servicing the scalar remainder.
      if (job_count < 2 && experimental_mixed_smp_) job_count = prepare(false);
    }
    if (job_count < 2 || (resident_only && std::none_of(work.begin(), work.begin() + job_count,
        [](const auto& block) { return block.reads_ram(); }))) return 0;
    if (!workers_) workers_ = std::make_shared<SmpWorkers>(host_workers_capacity());

    // A worker publishes register state to its own vCPU and can use the
    // rest of its grant on cached register blocks. Shared writes and device
    // callbacks run at the boundary after all workers return.
    using Clock = cosmic_pc::PcMachine::RunClock;
    const auto wave_deadline = resident_only
        ? std::min(deadline, Clock::now() + std::chrono::microseconds(50)) : deadline;
    const bool profile_bsp = pc_.boot_hotspots() || pc_.boot_timing();
    struct Progress {
      unsigned steps = 0, ram_steps = 0, continuations = 0;
      unsigned ram_reads = 0, data_rejections = 0, retirement_rejections = 0;
    };
    std::array<Progress, kMaxProcessors> progress{};
    const unsigned fixed_jobs = jobs[0] == 0;
    const auto next_job = next_native_job_ % (job_count - fixed_jobs);
    const auto lanes = workers_->try_run(std::min(job_count, host_workers_capacity()), [&](unsigned lane, unsigned count) {
      const auto rotation = count < job_count ? next_job : 0U;
      for (unsigned position = lane; position < job_count; position += count) {
        const auto job = infinite_core_smp_.dispatch_job(position, job_count, rotation, fixed_jobs);
        const auto id = jobs[job];
        auto& cpu = *apics_[id].cpu;
        auto& block = work[job];
        auto& result = progress[job];
        const bool measure = id == 0 && profile_bsp;
        bool continued = false;
        do {
          const auto start = measure ? Clock::now() : Clock::time_point{};
          block.run(wave_deadline);
          const auto elapsed = measure ? Clock::now() - start : Clock::duration{};
          const auto completed = id == 0 ? pc_.retire_ether_loop(block, elapsed, true)
                                         : cpu.retire_ether_arm64_loop(block);
          if (!completed) {
            result.data_rejections += block.resident_ram_unavailable();
            result.retirement_rejections += !block.resident_ram_unavailable();
            break;
          }
          result.steps += completed;
          if (block.reads_ram()) {
            result.ram_steps += completed;
            result.ram_reads += block.ram_reads();
          }
          result.continuations += continued && !block.reads_ram();
          continued = result.steps < limit && (resident_only
              ? cpu.prepare_parallel_ether_arm64_resident_block(limit - result.steps, block)
              : cpu.prepare_parallel_ether_arm64_register_block(limit - result.steps, block));
        } while (continued);
      }
    });
    if (!lanes) {
      if (resident_only) ++parallel_resident_ram_.unavailable_workers;
      return 0;
    }
    const auto rotation = lanes < job_count ? next_job : 0U;
    if (lanes < job_count)
      // A one-slot advance visits every leading AP even when lane count and
      // AP count share a divisor (e.g. 6 movable lanes, 15 APs).
      next_native_job_ = (rotation + 1U) % (job_count - fixed_jobs);
    unsigned total = 0, processors = 0, longest = 0, ram_steps = 0, bsp_steps = 0;
    std::array<bool, kMaxProcessors> active_lanes{};
    std::array<bool, kMaxProcessors> serviced{};
    for (unsigned position = 0; position < job_count; ++position) {
      const auto job = infinite_core_smp_.dispatch_job(position, job_count, rotation, fixed_jobs);
      const auto& result = progress[job];
      serviced[jobs[job]] = result.steps != 0;
      active_lanes[position % lanes] |= result.steps != 0;
      if (result.steps) record_infinite_core_worker(jobs[job], position % lanes);
      if (jobs[job] == 0) bsp_steps = result.steps;
      total += result.steps;
      processors += result.steps != 0;
      longest = std::max(longest, result.steps);
      ram_steps += result.ram_steps;
      parallel_register_continuations_ += result.continuations;
      if (resident_only) {
        parallel_resident_ram_.reads += result.ram_reads;
        parallel_resident_ram_.reads_by_processor[jobs[job]] += result.ram_reads;
        parallel_resident_ram_.data_rejections += result.data_rejections;
        parallel_resident_ram_.retirement_rejections += result.retirement_rejections;
      }
    }
    if (bsp_steps) {
      pc_.finish_parallel_ether_work();
      advance_batch(bsp_steps);
    }
    const auto used_lanes = std::count(active_lanes.begin(), active_lanes.begin() + lanes, true);
    if (threaded_smp_enabled_) record_threaded_dispatch(used_lanes, total);
    if (resident_only) {
      parallel_resident_ram_.steps += ram_steps;
      parallel_resident_ram_.batches += used_lanes > 1 && ram_steps != 0;
      if (total) poll_parked_processors();
    }
    if (used_lanes > 1) {
      parallel_mixed_batches_ += (experimental_mixed_smp_ || resident_only) && processors < active_count;
      if (ram_steps) {
        ++parallel_ram_batches_;
        parallel_ram_steps_ += ram_steps;
        parallel_mixed_register_steps_ += total - ram_steps;
      } else {
        ++parallel_register_batches_;
        parallel_register_steps_ += total;
        longest_parallel_register_slice_ = std::max(longest_parallel_register_slice_, longest);
      }
    }

    // Only now can the other processors execute memory writes and device I/O.
    if ((!experimental_mixed_smp_ && !resident_only) || !total || processors == active_count ||
        (resident_only && wake_pending_.any())) return total;
    const auto serial_limit = std::min(limit, kMixedParallelLoopSteps);
    for (unsigned i = 0; i < count && !faulted_processor_ && pc_.guest_execution_available(); ++i) {
      const auto id = runnable[i];
      if (serviced[id] || (id && apics_[id].cpu->halted)) continue;
      const auto before = processor_steps(id);
      if (id) run_secondary(id, serial_limit, deadline);
      else run_bsp(serial_limit, deadline);
      total += static_cast<unsigned>(processor_steps(id) - before);
      if (resident_only) {
        refresh_parked_processor(id);
        poll_parked_processors();
        if (wake_pending_.any()) break;
      }
    }
    return total;
  }

  void run_bsp_grant(unsigned budget, cosmic_pc::PcMachine::RunClock::time_point deadline,
                     std::unique_lock<cosmic_pc::BusMutex>* bus, bool* pause_yielded, unsigned worker) {
    if (!infinite_core_smp_.permits_execution(0))
      throw std::logic_error("InfiniteCore BSP execution without activation");
    end_causal_wait(0, WaitEnd::Run);
    const auto before = processor_steps(0);
    pc_.run(budget, deadline, false, bus, pause_yielded);
    if (processor_steps(0) > before) record_infinite_core_worker(0, worker);
  }

  void run_bsp(unsigned budget, cosmic_pc::PcMachine::RunClock::time_point deadline,
               bool* pause_yielded = nullptr) {
    const cosmic_pc::MemoryFabric::ExclusiveRamReads exclusive(pc_.cpu.memory);
    run_bsp_grant(budget, deadline, nullptr, pause_yielded, 0);
  }

  bool peers_yielded_pause(const std::array<unsigned, kMaxProcessors>& ready, unsigned count) const {
    if (!threaded_smp_enabled_ || count < 2 || ready[0] != 0) return false;
    for (unsigned slot = 1; slot < count; ++slot) {
      const auto id = ready[slot];
      const auto& apic = apics_[id];
      // A PAUSE is only a hint about this exact retirement boundary. Any
      // execution through another path, startup, or deliverable event makes
      // the old hint unusable. Do not inspect or skip the guest's spin loop.
      if (!paused_at_steps_[id] || paused_at_steps_[id] != processor_steps(id) ||
          !apic.started || apic.init_pending || apic.startup_vector || apic.cpu->halted ||
          deliverable_nmi(apic) ||
          (apic.cpu->flag(cosmic_pc::Cpu::IF) && deliverable_lapic_vector(apic))) return false;
    }
    return true;
  }

  void record_threaded_dispatch(unsigned workers, std::uint64_t steps) noexcept {
    if (workers>1) {
      ++threaded_smp_stats_.multi_worker_dispatches;
      threaded_smp_stats_.multi_worker_guest_steps+=steps;
    }
    ++threaded_smp_stats_.dispatches;
    threaded_smp_stats_.guest_steps += steps;
    threaded_smp_stats_.last_workers = workers;
    threaded_smp_stats_.peak_workers = std::max(threaded_smp_stats_.peak_workers, workers);
  }

  void record_infinite_core_worker(unsigned id, unsigned worker) noexcept {
    if (infinite_core_smp_.permits_execution(id))
      infinite_core_worker_lanes_[id] |= 1U << worker;
  }

  // Whether processor id can start a RAM lane run: started, awake, with no
  // interrupt, INIT or SIPI to deliver. Those need the board (the bus path).
  bool ram_lane_ready(unsigned id) const {
    const auto& apic = apics_[id];
    const auto& cpu = *apic.cpu;
    if (!ram_lanes_ || !cpu.ram_lane_capable() || !pc_.boot_acceleration_enabled()) return false;
    // While RAM pages live in the disk backing (a phone short of free RAM), every
    // processor takes the bus: measured, lanes beside the backing corrupted guest
    // memory (systemd crashed); on the bus path the same load ran clean.
    if (pc_.cpu.memory.spilled_pages()) return false;
    if (id && (!apic.started || apic.init_pending || apic.startup_vector)) return false;
    if (parked_processors_[id] || wake_pending_.any() || deliverable_nmi(apic)) return false;
    if (cpu.flag(cosmic_pc::Cpu::IF) && deliverable_lapic_vector(apic)) return false;
    return id || !(pc_.cpu.flag(cosmic_pc::Cpu::IF) && interrupt_pending());
  }

  // A loop that the bus path retires as one batch (zeroing pages, REP
  // copies, checksums, store and vector loops). The lane hands it over
  // instead of stepping it one instruction at a time.
  bool bus_batch_candidate(const cosmic_pc::Cpu& cpu) const noexcept {
    // Only loop shapes the bus path folds into one operation (Windows zeroing
    // pages, PE checksums, MULX/ADX chains, grouped and streaming-store
    // loops). Ordinary backedges and REP stay on the lane: handing every
    // backedge over cost Linux 74 % on x86, and REP 50 % on ARM64 (873 s
    // against 1312 s for the Ubuntu validation).
    return pc_.boot_acceleration_enabled() &&
           (cpu.pe_checksum_loop_batch_candidate() || cpu.mulx_adx_chain_candidate() ||
            grouped_loop_candidate(cpu) || cpu.movntdq_store_batch_candidate() ||
            (cpu.forward_copy_loop_batch_candidate() && cpu.directing()));
  }

  // One RAM lane run. The processor executes without the control bus and stops
  // at the first instruction that needs it (undone and left for the bus path),
  // when another processor asks for the bus, or at anything the scheduler must
  // see: HLT, PAUSE, a change of IF, a fault. Returns the steps retired.
  unsigned run_ram_lane(unsigned id, unsigned budget, Clock::time_point deadline,
                        const cosmic_pc::BusMutex& bus, std::uint64_t& lane_miss, bool& gave_way) {
    lane_miss = 0;
    gave_way = false;
    auto& cpu = *apics_[id].cpu;
    // Native blocks run as on a worker that holds its bus: no serial-only
    // chains or reused page views. Safety comes from the lane itself.
    cosmic_pc::BusMutex own;
    std::unique_lock<cosmic_pc::BusMutex> held(own);
    const auto start = processor_steps(id);
    const bool interrupts = cpu.flag(cosmic_pc::Cpu::IF);
    auto& counters = ram_lane_counters_;
    using Machine = cosmic_pc::PcMachine;
    using D = cosmic_pc::LaplaceDispatch;
    const auto off = Machine::disabled_batches();
    const bool accelerate = pc_.boot_acceleration_enabled();
    const bool rep_batches_on_lane = accelerate && !(off & Machine::kOffRep);
    {
      const cosmic_pc::Cpu::RamLane lane(cpu);
      for (unsigned done = 0; done < budget;) {
        if (bus.held()) {
          counters.bus_requests.fetch_add(1, std::memory_order_relaxed);
          gave_way = true;
          break;
        }
        const auto before = processor_steps(id);
        bool stop = false;
        try {
          unsigned ran = 0;
          const bool codec = cpu.laplace_codec_stop(cpu.eip);
          if (!codec && bus_batch_candidate(cpu) && cpu.laplace_request_bus()) {
            counters.batch_handoffs.fetch_add(1, std::memory_order_relaxed);
            break;
          }
          // A REP string over lane pages moves a page at a time here, as on
          // the bus path; element by element it was a quarter of all
          // interpreted steps of the Ubuntu boot (STOSB 244 M, MOVSB 75 M).
          if (!codec && budget - done >= 2 && rep_batches_on_lane && cpu.rep_batch_candidate()) {
            ran = cpu.try_rep_batch(budget - done);
            if (ran) {
              counters.rep_batches.fetch_add(1, std::memory_order_relaxed);
              counters.rep_elements.fetch_add(ran, std::memory_order_relaxed);
            }
          }
          if (!ran && !codec && budget - done >= 2) {
            const auto grant = budget - done;
            const bool simple = accelerate && !(off & Machine::kOffCounter) && cpu.laplace_short_counter();
            const bool packed = accelerate && !(off & Machine::kOffPacked) && cpu.laplace_packed_candidate();
            const bool law = accelerate && !(off & Machine::kOffMemoryLaw) && cpu.memory_law_candidate();
            const bool native = !(off & Machine::kOffArm64) && cpu.ether_arm64_block_candidate();
            if ((simple || packed || law) && cpu.laplace_cycle_mode() != cosmic_pc::Cpu::LaplaceCycleMode::Off) {
              // The grant already ends at the next interrupt. Only register
              // counters and transactional memory laws may run without the bus.
              ran = cpu.try_directed_batch(D::Lane, grant, simple, packed, law, native, false, &held, deadline).steps;
            } else {
              if (law) ran = cpu.try_memory_law_batch(grant, &held, deadline);
              if (!ran && native) ran = cpu.try_ether_arm64_block(grant, &held, deadline, nullptr);
            }
          }
          if (!ran && accelerate && !codec && budget-done>1 && cpu.series_candidate() &&
              !(off & (Machine::kOffSeries|Machine::kOffMulx|Machine::kOffPacked|Machine::kOffSha256|Machine::kOffMovntdq)))
            ran=cpu.try_laplace_series(D::Lane,budget-done,deadline);
          // Intérprete Mundo X on the lane: RAM the lane may touch, everything else escalates.
          if (!ran && !codec && budget - done >= 2 && cpu.mundo_x_enabled()) {
            ran = cpu.try_mundo_x_block(budget - done);
            // The next instruction needs the bus (LOCK, XCHG, HLT): leave as the scalar's
            // escalation would, without throwing and unwinding an exception for it.
            if (!ran && cpu.mundo_x_bus_form()) {
              counters.escalations.fetch_add(1, std::memory_order_relaxed);
              counters.bus_forms.fetch_add(1, std::memory_order_relaxed);
              lane_miss = 0;
              break;
            }
          }
          if (!ran) {
            const auto result = cpu.step();
            stop = result != cosmic_pc::StepResult::Executed;
          }
        } catch (const cosmic_pc::LaneEscalation&) {
          counters.escalations.fetch_add(1, std::memory_order_relaxed);
          lane_miss = cosmic_pc::tls_lane_miss;
          break;
        }
        const auto ran = processor_steps(id) - before;
        done += unsigned(ran);
        if (stop || !ran || cpu.halted || cpu.fault || cpu.flag(cosmic_pc::Cpu::IF) != interrupts ||
            cpu.last_step_was_pause()) {
          counters.state_stops.fetch_add(1, std::memory_order_relaxed);
          break;
        }
      }
    }
    const auto retired = processor_steps(id) - start;
    counters.runs.fetch_add(1, std::memory_order_relaxed);
    counters.steps.fetch_add(retired, std::memory_order_relaxed);
    return unsigned(retired);
  }

  unsigned run_threaded_smp(const std::array<unsigned, kMaxProcessors>& ready, unsigned jobs,
                            unsigned budget, Clock::time_point deadline) {
    if (!threaded_smp_enabled_ || !pc_.guest_execution_available()) return 0;

    constexpr unsigned bus_steps = 64, timed_grant = kTimedSmpGrant;
    const auto quantum = std::min(kExtendedSmpQuantum,
        (active_clock_running_ ? timed_grant : kSmpQuantum) * cpu_clock_ratio_);
    // A full cold dispatch can put all runnable processors behind one
    // lock for thousands of steps. Sample one timed grant per CPU until
    // there is evidence of private work. Never extend a device deadline.
    const bool probe=adaptive_bus_ && !session_selects_bus_ && price_bus_ && probe_bus_;
    const auto grant = std::min(budget / jobs, probe ? std::min(quantum,timed_grant) : quantum);
    if (jobs < 2 || grant < kSmpQuantum) return 0;

    if (!workers_) workers_ = std::make_shared<SmpWorkers>(host_workers_capacity());

    // Each CPU stays on its worker for the dispatch. The bus protects RAM,
    // devices and IRQ delivery. Native blocks can release it for private
    // registers or a validated private view of fixed-address RAM words.
    const cosmic_pc::MemoryFabric::ExclusiveRamReads exclusive(pc_.cpu.memory);
    cosmic_pc::BusMutex bus;
    struct alignas(64) Progress { std::uint64_t steps = 0; };
    std::array<Progress, kMaxProcessors> progress{};
    const bool retry_lane = ram_lanes_ && pc_.cpu.directing();
    const unsigned fixed_jobs = ready[0] == 0;
    const auto next_job = next_threaded_job_ % (jobs - fixed_jobs);
    const auto cap=std::min(jobs,host_workers_capacity());
    const bool learn=learn_width_ && adaptive_bus_ && cap>2;
    const auto want=learn ? host_scale_.request(cap) : cap;
    const auto was=learn ? private_law_total() : 0;
    const auto scale_start=learn ? Clock::now() : Clock::time_point{};
    // A grant belongs to one job (vCPU), even if a worker takes several
    // jobs. Only unused dispatch credit is shared. All accesses to this
    // variable after publication are inside the same exclusive bus lock.
    unsigned fill_credit = budget - jobs * grant;
    // Here a worker holds neither a lane nor the exclusive lock. Once
    // its grant expires it can return to the join without spinning until
    // a different vCPU finishes. Never abandon an owned lock or the join.
    const auto wait_for_bus = [&] {
      unsigned polls = 0;
      cosmic_pc::lane_wait([&] {
        if (!bus.held()) return false;
        return deadline == Clock::time_point::max() || (++polls & 255U) || Clock::now() < deadline;
      });
      if (deadline == Clock::time_point::max() || Clock::now() < deadline) return true;
      expired_bus_waits_.fetch_add(1, std::memory_order_relaxed);
      return false;
    };
    const auto lanes = workers_->try_run(want, [&](unsigned worker, unsigned workers) {
      const auto rotation = workers < jobs ? next_job : 0U;
      for (unsigned position = worker; position < jobs; position += workers) {
        const auto id = ready[infinite_core_smp_.dispatch_job(position, jobs, rotation, fixed_jobs)];
        for (unsigned used = 0; used < grant;) {
          // First the processor's own lane: no bus while it touches only its
          // registers and ordinary RAM. The bus path below handles the rest.
          // Board state is read only inside the lane: while any processor is
          // on its lane nobody holds the bus, so nothing below can change.
          std::uint64_t lane_miss = 0;
          bool gave_way = false;
          // The bus is held by another processor's bus work. Wait for it and
          // enter the lane, instead of queuing for the bus behind it: a queue
          // keeps the bus held, every lane then gives way and joins it, and
          // all processors end up running one at a time. A processor that
          // needs the bus asks for it from the lane (escalation, state stop,
          // a lane that is not ready), and then takes the bus path below.
          if (ram_lanes_ && bus.held()) {
            ram_lane_counters_.entry_waits.fetch_add(1, std::memory_order_relaxed);
            if (!wait_for_bus()) return;
          }
          // If another processor took the bus between held() and
          // enter_lane(), retry once instead of joining the exclusive
          // queue and forcing every lane to give way a second time.
          bool entered = ram_lanes_ && bus.enter_lane();
          const bool retried = retry_lane && !entered;
          if (retried) {
            if (!wait_for_bus()) return;
            entered = bus.enter_lane();
            if (entered) apics_[id].cpu->laplace_lane_retry(true);
          }
          if (entered) {
            unsigned lane_steps = 0;
            if (ram_lane_ready(id)) {
              auto& apic = apics_[id];
              const auto want = std::min(grant - used, kRamLaneSteps);
              const auto limit = id ? secondary_batch_limit(apic, want) : batch_limit(want);
              if (limit > 1) lane_steps = run_ram_lane(id, limit, deadline, bus, lane_miss, gave_way);
            } else {
              ram_lane_counters_.refusals.fetch_add(1, std::memory_order_relaxed);
            }
            apics_[id].cpu->laplace_lane_result(lane_steps, gave_way);
            // INIT and wake publication take the exclusive bus. Take the
            // snapshot while the shared lane still prevents either mutation.
            if (lane_steps) record_infinite_core_worker(id, worker);
            bool stop = wake_pending_.any() || faulted_processor_;
            bus.leave_lane();
            // Before the active clock, the boot processor's steps drive the
            // device clock (PIT, HPET, APIC timer, TSC). Its lane stopped at
            // the next device edge (batch_limit), so the clock catches up now,
            // under the bus, before its next instruction. With the active
            // clock, device time follows the host and the bus path syncs it.
            if (lane_steps && id == 0 && !active_clock_running_) {
              const std::lock_guard<cosmic_pc::BusMutex> clock(bus);
              advance_batch(lane_steps);
              stop |= wake_pending_.any() || bool(faulted_processor_);
            }
            if (lane_steps) {
              used += lane_steps;
              progress[worker].steps += lane_steps;
              if (stop) return;
              if (used >= grant) break;
            }
            // The lane only gave way to another processor's bus work. Wait for
            // that work and return to the lane, instead of joining the bus queue
            // (which would stop every other lane in turn).
            if (gave_way) {
              if (!wait_for_bus()) return;
              continue;
            }
          }
          std::unique_lock<cosmic_pc::BusMutex> lock(bus, std::defer_lock);
          auto& wait = bus_wait_[id];
          if ((wait.grants++ & 63U) == 0) {
            ++wait.samples;
            if (!lock.try_lock()) {
              const auto started = Clock::now();
              lock.lock();
              const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - started).count();
              ++wait.contended;
              wait.wait_ns += ns;
              wait.max_ns = std::max(wait.max_ns, std::uint64_t(ns));
            }
          } else {
            lock.lock();
          }
          if (faulted_processor_ || !pc_.guest_execution_available() ||
              (deadline != Clock::time_point::max() && Clock::now() >= deadline)) return;
          if (retried && !entered) apics_[id].cpu->laplace_lane_retry(false);
          // The lane stopped on a page in another form: make it a plain page
          // now, under the bus, so this processor's next writes stay on its lane.
          if (lane_miss && pc_.cpu.memory.promote_lane_page(lane_miss - 1))
            ram_lane_counters_.promotions.fetch_add(1, std::memory_order_relaxed);
          if (wake_pending_.any()) return;
          const auto remaining = grant - used;
          auto& apic = apics_[id];
          const bool short_grant = parked_needs_short_grant();
          // Other vCPUs keep their grants. The page cap and interrupt
          // limits still apply in zero_fill_grant and shared_loop_limit.
          const auto zero_fill_ceiling = remaining + fill_credit;
          unsigned bulk = id && short_grant
              ? run_bounded_loop_with_sleeping_peers(apic, remaining, deadline, zero_fill_ceiling) : 0;
          if (id && !short_grant && remaining > bus_steps &&
              active_clock_running_ && pc_.boot_acceleration_enabled() &&
              apic.started && !apic.init_pending && !apic.startup_vector && !apic.cpu->halted &&
              grouped_loop_candidate(*apic.cpu)) {
            sync_active_clock();
            update_secondary_timer(apic);
            apic.cpu->a20_enabled = pc_.cpu.a20_enabled;
            // Other ready CPUs retain their shares. Only a validated, non-I/O
            // operation can hold the bus past its ordinary 64-step slice.
            bulk = run_shared_loop(*apic.cpu, remaining, deadline, zero_fill_ceiling);
          }
          if (bulk) {
            if (bulk > remaining) {
              const auto extra = bulk - remaining;
              fill_credit -= extra;
              ++zero_fill_stats_.worker_bursts;
              zero_fill_stats_.worker_extra_steps += extra;
            }
            ++worker_loop_blocks_;
            worker_loop_steps_ += bulk;
            progress[worker].steps += bulk;
            record_infinite_core_worker(id, worker);
            used += bulk;
            if (wake_pending_.any()) return;
            continue;
          }
          if (wake_pending_.any()) return;
          const auto before = processor_steps(id);
          const auto offer = std::min(turn_steps(short_grant ? kSmpQuantum : bus_steps),remaining);
          const auto slice = short_grant ? offer : apic.cpu->laplace_bus_limit(offer);
          const auto steps=adaptive_bus_ && !short_grant ? apic.cpu->laplace_boundary(slice) : slice;
          if(steps<slice) ++aligned_turns_;
          bool pause_yielded = false;
          if (id) run_secondary(id, steps, deadline, &lock, &pause_yielded, worker, short_grant);
          else run_bsp_grant(steps, deadline, &lock, &pause_yielded, worker);
          const auto retired = processor_steps(id) - before;
          paused_at_steps_[id] = pause_yielded ? processor_steps(id) : 0;
          progress[worker].steps += retired;
          if (retired) record_infinite_core_worker(id, worker);
          if (pause_yielded) ++threaded_smp_stats_.pause_yields;
          if (pause_yielded) consider_causal_wait(id);
          else causal_park_[id].candidate.reset();
          refresh_parked_processor(id);
          poll_parked_processors();
          if (wake_pending_.any()) return;
          // Releasing this grant lets another ready CPU publish its work.
          if (pause_yielded || parked_processors_[id]) break;
          if (!retired) break;
          used += unsigned(retired);
          if (retired < steps) break;
          // Leave sub-quantum slack in the board budget. The caller charges
          // only retired steps and will poll devices before the next wave.
          if(steps<slice && used<=grant && grant-used<kSmpQuantum) break;
        }
      }
    });
    ram_lane_bus_waits_ += bus.lane_waits();
    if (!lanes) return 0;
    if(probe) ++probe_dispatches_;
    if (lanes < jobs) next_threaded_job_ = (next_job + 1U) % (jobs - fixed_jobs);
    std::uint64_t retired = 0;
    unsigned active = 0;
    for (const auto& slot : progress) {
      const auto steps = slot.steps;
      retired += steps;
      active += steps != 0;
    }
    if(learn) {
      auto now=Clock::now();
      const auto prepared=private_law_total()-was;
      if(retired>=jobs*256U && prepared*4>=retired*3) {
        if(now<deadline && lanes==want)
          host_scale_.record(cap,active,retired,std::chrono::duration_cast<std::chrono::nanoseconds>(now-scale_start).count());
      } else if(now<deadline) host_scale_.clear();
    }
    // Observe actual retirement before the caller saturates subtraction.
    if (retired > budget) {
      ++threaded_smp_stats_.over_budget_dispatches;
      threaded_smp_stats_.over_budget_steps += retired - budget;
    }
    record_threaded_dispatch(active, retired);
    return static_cast<unsigned>(retired);
  }

 public:
  enum class QssdBus { Ide, Nvme, Ahci };

  explicit PcMotherboardC06(cosmic_pc::PcMachine& machine, BlockDisk* disk=nullptr,
                            AtapiCdrom::Reader optical={}, std::uint64_t optical_bytes=0,
                            const std::filesystem::path& graphics_vram={},
                            BlockDisk* data_disk=nullptr, cosmic_pc::CpuTopology topology={},
                            bool experimental_mixed_smp=false, std::shared_ptr<SmpWorkers> workers={},
                            CpuClock cpu_clock=CpuClock::Standard, BlockDisk* installer=nullptr,
                            QssdNvmeInstaller::DmaReference installer_reference={}, bool usb3=false,
                            QssdBus qssd_bus=QssdBus::Ide,TpmCrb::Submit tpm_submit={},
                            std::function<AcpiC06::TpmLog()> tpm_log={})
      :pc_(machine), tpm_crb_(tpm_submit ? std::make_unique<TpmCrb>(std::move(tpm_submit)) : nullptr),
       tpm_log_(std::move(tpm_log)), cpu_clock_ratio_(static_cast<unsigned>(
           cpu_clock == CpuClock::Experimental4_5THz || cpu_clock == CpuClock::Prime6_5GHz
               ? CpuClock::Twentyfold : cpu_clock)),
       firmware_cycles_per_second_(std::uint64_t(cosmic_pc::PcMachine::kVirtualCyclesPerSecond) * cpu_clock_ratio_),
       tsc_cycles_per_second_(cpu_clock == CpuClock::Prime6_5GHz ? kPrimeTscHz / cosmic_pc::Cpu::kTscTicksPerCycle :
           cpu_clock == CpuClock::Experimental4_5THz ? kExperimentalTscHz / cosmic_pc::Cpu::kTscTicksPerCycle :
           firmware_cycles_per_second_),
       processor_count_(topology.logical_processors()),
       experimental_mixed_smp_(experimental_mixed_smp), workers_(std::move(workers)) {
    if (!topology.valid()) throw std::invalid_argument("Invalid virtual processor topology");
    if (cpu_clock != CpuClock::Standard && cpu_clock != CpuClock::Double &&
        cpu_clock != CpuClock::Twentyfold && cpu_clock != CpuClock::Experimental4_5THz &&
        cpu_clock != CpuClock::Prime6_5GHz)
      throw std::invalid_argument("Invalid virtual CPU clock ratio");
    prior_topology_ = pc_.cpu.topology();
    prior_apic_id_ = pc_.cpu.apic_id();
    for (unsigned id = 1; id < processor_count_; ++id) {
      auto ap = std::make_unique<cosmic_pc::Cpu>(pc_.cpu.memory);
      ap->configure_topology(topology,id);
      ap->use_windows_x64_profile(pc_.cpu.windows_x64_profile());
      ap->declare(pc_.cpu.declared());
      ap->set_local_apic_present(true);
      ap->set_shared_clock(&cpu_cycles_);
      ap->enable_page_translation_cache();
      ap->enable_ether_arm64_blocks();
#if defined(MUNDO_X_PC_ETHER_NEXT)
      ap->enable_ether_next();
#endif
      secondary_cpus_[id] = std::move(ap);
    }
    pc_.cpu.configure_topology(topology,0);
    if(data_disk&&!disk)throw std::invalid_argument("ATA data disk requires a primary disk");
    if(installer && optical)throw std::invalid_argument("Selecciona un solo medio de instalación.");
    qssd_nvme_ = qssd_bus == QssdBus::Nvme && disk;
    const bool qssd_ahci = qssd_bus == QssdBus::Ahci && disk;
    const bool pci_qssd = qssd_nvme_ || qssd_ahci;
    if (pci_qssd && (optical || (installer && !usb3)))
      throw std::invalid_argument("El QSSD PCI requiere un medio de instalación USB 3.0.");
    const auto storage_clock = [this](std::uint64_t hz) {
      sync_active_clock();
      return device_clock_cycles(hz);
    };
    if(disk && !pci_qssd)ata_=std::make_unique<AtaC07>(*disk,[this](){signal_isa_irq(14);},AtaC07::Unit::Master,storage_clock);
    if(data_disk && !pci_qssd)data_ata_=std::make_unique<AtaC07>(
        *data_disk,[this](){signal_isa_irq(14);},AtaC07::Unit::Slave,storage_clock);
    if(optical)optical_=std::make_unique<AtapiCdrom>(
        std::move(optical),optical_bytes,[this](){signal_isa_irq(15);});
    if(pci_qssd && !graphics_vram.empty())
      joint_dma_.reset(new(std::nothrow) LaplaceDma(pc_.cpu.memory));
    if(installer || pci_qssd) {
      const auto dma_range = [this](auto address, auto bytes) { return installer_dma_ram(address,bytes); };
      const auto read = [this](auto address, auto* dest, auto bytes) {
        if(!installer_dma_ram(address,bytes)) return false;
        if(joint_dma_ && bytes==LaplaceDma::page && pc_.cpu.laplace_connected())
          joint_dma_->read(LaplaceDma::From::Disk,address,dest,bytes);
        else pc_.cpu.memory.read_block(address,dest,bytes);
        return true;
      };
      const auto write = [this](auto address, const auto* source, auto bytes) {
        if(!installer_dma_ram(address,bytes)) return false;
        pc_.cpu.memory.write_block(address,source,bytes);
        return true;
      };
      const auto interrupt = [this](auto address,auto data){return signal_pci_msi(address,data);};
      const auto seed_page = [this](std::uint64_t address) -> std::optional<mundo_x::EtherSeedPageV1> {
        if (!installer_dma_ram(address,mundo_x::EtherSeedPageV1::page_bytes)) return std::nullopt;
        return pc_.cpu.memory.seed_page_snapshot(address);
      };
      if (installer && usb3)
        installer_usb3_=std::make_unique<QssdUsb3Installer>(*installer,read,write,dma_range,interrupt,
                                                          std::move(installer_reference));
      if (qssd_nvme_) {
        installer_nvme_=std::make_unique<QssdNvme>(*disk,read,write,interrupt,QssdNvme::DmaReference{},
                                                   QssdNvme::Access::ReadWrite,data_disk,seed_page,dma_range);
        set_rule_transfer(true);
      }
      else if (qssd_ahci)
        qssd_ahci_ = std::make_unique<QssdAhci>(*disk, read, write, interrupt, data_disk,seed_page);
      else if (installer && !usb3)
        installer_nvme_=std::make_unique<QssdNvme>(*installer,read,write,interrupt,
                                                   std::move(installer_reference),QssdNvme::Access::ReadOnly,
                                                   nullptr,ReadSeedPage{},dma_range);
    }
    if(!graphics_vram.empty())gpu_=std::make_unique<GuestGpuC08>(
        pc_,graphics_vram,[this](auto address,auto data){return signal_pci_msi(address,data);},workers_,
        [this]{return device_clock_cycles(RW_PRIME_COMPONENT_HZ);});
    prior_device_memory_=pc_.device_memory();
    {  // reverseGPU, always present: Vulkan (Venus) over virtio-gpu, memory on the machine's QRAM.
      rgpu_=std::make_unique<puente::ReverseGpu<cosmic_pc::MemoryFabric>>(
          pc_.cpu.memory,[this](auto address,auto data){return signal_pci_msi(address,data);},
          nullptr,kReverseGpuHostmem);
      rgpu_->place_bars(kReverseGpuBar0,kReverseGpuBar2);
      // The guest's virtio-gpu scanout is the machine's screen: the changed rectangle
      // goes into the same framebuffer the app already shows (efifb hands over to it).
      if(const auto video=pc_.video_info();video.graphics && video.width && video.height)
        rgpu_->set_scanout_mode(video.width,video.height);
      rgpu_->set_presenter([this](const std::uint8_t* bgra,std::uint32_t stride,std::uint32_t x,
                                  std::uint32_t y,std::uint32_t w,std::uint32_t h){
        const auto video=pc_.video_info();
        if(!video.graphics || !video.pitch || x>=video.width || y>=video.height)return;
        const auto cols=std::min<std::uint32_t>(w,video.width-x), rows=std::min<std::uint32_t>(h,video.height-y);
        for(std::uint32_t row=0;row<rows;++row)
          pc_.cpu.memory.write_block(video.physical_address+std::uint64_t(y+row)*video.pitch+std::uint64_t(x)*4,
                                     bgra+std::uint64_t(y+row)*stride+std::uint64_t(x)*4,std::size_t(cols)*4);
      });
      // GPU Mundo X: the guest's Venus driver speaks Vulkan to the card; the card's own
      // translator runs it on the host's Vulkan (the phone's Adreno). Always on.
      rgpu_->attach_motor(std::make_shared<puente::MotorMundoX>());
      // The session reserves the window before UEFI builds its memory map; a board
      // mounted on its own reserves it here.
      auto [base,bytes]=pc_.device_memory();
      if(!bytes){
        std::tie(base,bytes)=reverse_gpu_window(pc_.cpu.memory.size());
        if(bytes)pc_.reserve_device_memory(base,bytes);
      }
      if(bytes){
        rgpu_->use_machine_memory(base,bytes);
        const auto watch=pc_.cpu.memory.add_device_watch(base,bytes);
        rgpu_->set_write_watch(
            [this,watch](std::vector<std::uint32_t>& pages){
              const auto& w=pc_.cpu.memory.device_watch(watch);
              if(w.full())return false;
              pages=w.pages();
              return true;
            },
            [this,watch]{pc_.cpu.memory.acknowledge_device_watch(watch);});
      }
    }
    if(gpu_ && joint_dma_) {
      gpu_->bind_laplace_dma(joint_dma_.get());
      const auto pattern=[this](std::uint64_t address,std::size_t bytes)
          -> std::shared_ptr<const RepeatingPage> {
        if(!pc_.cpu.laplace_connected() || !installer_dma_ram(address,bytes)) return {};
        return joint_dma_->operand(LaplaceDma::From::Disk,address,bytes);
      };
      const auto digests=[this](std::size_t bytes) {
        return pc_.cpu.laplace_connected()?joint_dma_->digests(bytes):nullptr;
      };
      if(qssd_nvme_ && installer_nvme_) {
        installer_nvme_->set_repeating_reader(pattern);
        installer_nvme_->set_page_rule_reader([this](std::uint64_t address,std::size_t bytes) {
          if(!pc_.cpu.laplace_connected() || !installer_dma_ram(address,bytes))return BlockDisk::PageRules{};
          return joint_dma_->page_operands(LaplaceDma::From::Disk,address,bytes);
        });
        installer_nvme_->set_digest_provider(digests);
      }
      if(qssd_ahci_) {
        qssd_ahci_->set_repeating_reader(pattern);
        qssd_ahci_->set_digest_provider(digests);
      }
    }
    // The machine must be booted/mounted first. ACPI goes into reserved BIOS
    // memory and is never presented by E820 as allocatable guest RAM.
    prior_in_=pc_.cpu.in_hook;prior_out_=pc_.cpu.out_hook;
    prior_pio_batch_limit_=pc_.cpu.pio_batch_limit_hook;
    prior_pio_batch_transfer_=pc_.cpu.pio_batch_transfer_hook;
    prior_mmio_claim_=pc_.cpu.mmio_claim_hook;
    prior_mmio_range_claim_=pc_.cpu.mmio_range_claim_hook;
    prior_mmio_read_=pc_.cpu.mmio_read_hook;
    prior_mmio_write_=pc_.cpu.mmio_write_hook;
    prior_mmio_read32_=pc_.cpu.mmio_read32_hook;
    prior_mmio_write32_=pc_.cpu.mmio_write32_hook;
    prior_mmio_read64_=pc_.cpu.mmio_read64_hook;
    prior_mmio_write64_=pc_.cpu.mmio_write64_hook;
    prior_tick_=pc_.device_step_hook;
    prior_batch_limit_=pc_.device_batch_limit_hook;
    prior_batch_advance_=pc_.device_batch_advance_hook;
    prior_idle_advance_=pc_.device_idle_advance_hook;
    prior_reset_=pc_.device_reset_hook;
    firmware_boot_seen_=pc_.boot_kind!="none";
    reset_devices();
    prior_pci_reservation_=pc_.pci_mmio_reserved();
    if(gpu_ || installer_nvme_ || qssd_ahci_ || installer_usb3_)pc_.reserve_pci_mmio(true);
    pc_.cpu.in_hook=[this](std::uint16_t p,unsigned w){
      if(keyboard_&&(p==0x60||p==0x64))return io_read(p,w);
      if(owned_port(p))return io_read(p,w);
      return prior_in_?prior_in_(p,w):std::nullopt;
    };
    pc_.cpu.out_hook=[this](std::uint16_t p,unsigned w,std::uint32_t v){
      if(keyboard_&&(p==0x60||p==0x64))return io_write(p,w,v);
      if(p==0xf0||owned_port(p))return io_write(p,w,v);
      return prior_out_&&prior_out_(p,w,v);
    };
    if(ata_){
      pc_.cpu.pio_batch_limit_hook=[this](std::uint16_t p,unsigned width,bool input,unsigned count){
        if(p==AtaC07::kData&&(ata_cfg_[4]&1U))
          return selected_ata()->pio_batch_limit(width,input,count);
        return 0U;
      };
      pc_.cpu.pio_batch_transfer_hook=[this](std::uint16_t p,unsigned width,bool input,
                                             std::uint8_t* data,unsigned count){
        return p==AtaC07::kData&&(ata_cfg_[4]&1U)&&
               selected_ata()->pio_batch_transfer(width,input,data,count);
      };
    }
    attach_mmio(pc_.cpu, bsp());
    for (unsigned id = 1; id < processor_count_; ++id) {
      auto& ap = *secondary_cpus_[id];
      ap.in_hook = pc_.cpu.in_hook;
      ap.out_hook = pc_.cpu.out_hook;
      ap.firmware_out_hook = [this](auto& caller,auto port,auto width,auto value) {
        const auto& service = pc_.cpu.firmware_out_hook;
        return service && service(caller,port,width,value);
      };
      ap.pio_batch_limit_hook = pc_.cpu.pio_batch_limit_hook;
      ap.pio_batch_transfer_hook = pc_.cpu.pio_batch_transfer_hook;
      attach_mmio(ap, apics_[id]);
    }
    pc_.device_step_hook=[this](){
      if(prior_tick_)prior_tick_();
      poll();
      if (target_projection_hook_ && pc_.cpu.halted && !pc_.cpu.flag(cosmic_pc::Cpu::IF) &&
          (!secondary_can_run() || (active_clock_running_ && !prior_tick_))) pc_.yield_after_instruction();
      // A guest can enter and leave protected mode inside a single Android slice.
      observe_guest_mode(pc_.cpu);
    };
    pc_.device_batch_limit_hook=[this](unsigned steps){return batch_limit(steps);};
    pc_.device_batch_advance_hook=[this](unsigned steps){advance_batch(steps);};
    pc_.device_idle_advance_hook=[this](unsigned steps){return advance_idle(steps);};
    pc_.device_reset_hook=[this](){
      if(prior_reset_)prior_reset_();
      reset_reason_=firmware_boot_seen_ && !powered_off_
          ? AcpiC06::ResetReason::ColdReset : AcpiC06::ResetReason::ColdBoot;
      firmware_boot_seen_=true;
      reset_devices();
    };
    prior_local_apic_=pc_.cpu.local_apic_present();
    pc_.cpu.set_local_apic_present(true);
    if (processor_count_ > 1 || cpu_clock_ratio_ != 1) {
      prior_clock_ = pc_.cpu.set_shared_clock(&cpu_cycles_);
      clock_attached_=true;
    }
  }
  ~PcMotherboardC06(){
    pc_.cpu.configure_user_execution_probe(nullptr, nullptr);
    // Never leave a hook pointing at a destroyed motherboard instance.
    if (ether_branches_attached_) pc_.cpu.configure_ether_branches(cosmic_pc::Cpu::EtherBranchMode::Off);
    // The machine outlives this board; its processor keeps its own setting.
    if (laplace_stream_) pc_.cpu.laplace_request={};
    if (quantum_attached_) pc_.cpu.enable_quantum_x86(prior_quantum_);
    if (laplace_mode_attached_) pc_.cpu.set_laplace_cycle_mode(prior_laplace_mode_);
    if (evolution_law_attached_) pc_.cpu.set_evolution_law(prior_evolution_law_);
    if (law_composer_attached_) {
      pc_.cpu.set_law_composer(prior_law_composer_);
      pc_.cpu.set_laplace_rsa_only(prior_laplace_rsa_only_);
    }
    pc_.cpu.set_local_apic_present(prior_local_apic_);
    pc_.cpu.configure_topology(prior_topology_, prior_apic_id_);
    if (clock_attached_) pc_.cpu.set_shared_clock(prior_clock_);
    if (timestamp_hook_attached_) pc_.cpu.before_timestamp_read_hook=std::move(prior_timestamp_read_);
    if (deadline_hooks_attached_) {
      pc_.cpu.tsc_deadline_read_hook = std::move(prior_deadline_read_);
      pc_.cpu.tsc_deadline_write_hook = std::move(prior_deadline_write_);
      pc_.cpu.after_timestamp_write_hook = std::move(prior_timestamp_write_);
    }
    pc_.reserve_pci_mmio(prior_pci_reservation_);
    if(rgpu_){pc_.reserve_device_memory(prior_device_memory_.first,prior_device_memory_.second);pc_.cpu.memory.remove_device_watches();}
    pc_.cpu.set_x87_ignne(false);
    pc_.cpu.in_hook=std::move(prior_in_);
    pc_.cpu.out_hook=std::move(prior_out_);
    pc_.cpu.pio_batch_limit_hook=std::move(prior_pio_batch_limit_);
    pc_.cpu.pio_batch_transfer_hook=std::move(prior_pio_batch_transfer_);
    pc_.cpu.mmio_claim_hook=std::move(prior_mmio_claim_);
    pc_.cpu.mmio_range_claim_hook=std::move(prior_mmio_range_claim_);
    pc_.cpu.mmio_range_claim_floor=0;
    pc_.cpu.mmio_range_claim_ceiling=0;
    pc_.cpu.mmio_read_hook=std::move(prior_mmio_read_);
    pc_.cpu.mmio_write_hook=std::move(prior_mmio_write_);
    pc_.cpu.mmio_read32_hook=std::move(prior_mmio_read32_);
    pc_.cpu.mmio_write32_hook=std::move(prior_mmio_write32_);
    pc_.cpu.mmio_read64_hook=std::move(prior_mmio_read64_);
    pc_.cpu.mmio_write64_hook=std::move(prior_mmio_write64_);
    pc_.device_step_hook=std::move(prior_tick_);
    if (target_projection_hook_) pc_.register_projection_limit_hook = {};
    pc_.device_batch_limit_hook=std::move(prior_batch_limit_);
    pc_.device_batch_advance_hook=std::move(prior_batch_advance_);
    pc_.device_idle_advance_hook=std::move(prior_idle_advance_);
    pc_.device_reset_hook=std::move(prior_reset_);
  }
  PcMotherboardC06(const PcMotherboardC06&)=delete;
  PcMotherboardC06& operator=(const PcMotherboardC06&)=delete;
  std::uint64_t projected_idle_ticks() const noexcept {return projected_idle_ticks_;}
  Evidence evidence()const{
    return {ticks_,irq_delivered_,pit_irqs_,apic_irqs_,true,true,powered_off_,ata_irq_delivered_,sci_irqs_,
            atapi_irq_delivered_,pit_irq_signals_,pit_irq_coalesced_};
  }
  const auto& lapic_vector_stats() const noexcept { return lapic_vectors_; }
  InterruptState interrupt_state()const{
    const auto vector = bsp().in_service.highest();
    const auto delivery = bsp().delivery_by_priority[vector >> 4]; // Class zero is never delivered.
    return {pc_.cpu.apic_global_enabled(),lapic_on(bsp()),bsp().pending.highest(),
            vector,processor_priority(bsp()),timer_count(bsp()),ioapic_select_,ioapic_id_,
            delivery.id,delivery.tick};
  }
  // Call after run() has joined every worker, like the other diagnostic
  // observers. This is a frozen sample: no clock synchronization, timer advance,
  // guest MSR access, lazy-flag materialization, or IRQ delivery is performed.
  // An AP countdown may have been updated before the current board tick; expose
  // its sample age instead of letting a diagnostic read change guest hardware.
  LapicTimerSnapshot diagnostic_lapic_timer_snapshot(unsigned id) const noexcept {
    if (id >= processor_count_ || !apics_[id].cpu) return {};
    const auto& apic = apics_[id];
    const auto& cpu = *apic.cpu;
    LapicTimerSnapshot result;
    result.valid = true;
    result.started = apic.started;
    result.id = id;
    result.apic_base = cpu.sampled_apic_base();
    result.global_enabled = cpu.apic_global_enabled();
    result.software_enabled = (apic.svr & 0x100U) != 0;
    result.svr = apic.svr;
    result.lvt_timer = apic.lvt[kTimer];
    result.masked = (result.lvt_timer & kLvtMasked) != 0;
    result.mode = (result.lvt_timer & kTimerModeMask) >> 17;
    result.divide_config = apic.divider;
    result.divisor = timer_divisor(apic);
    result.initial_count = apic.timer_reload;
    result.current_count = timer_count(apic);
    result.tsc_deadline = apic.tsc_deadline;
    result.sampled_tsc = cpu.sampled_tsc();
    result.shared_clock_attached = id != 0 || clock_attached_;
    if (result.shared_clock_attached) {
      result.shared_tsc_ticks = cpu_cycles_ * cosmic_pc::Cpu::kTscTicksPerCycle;
      result.tsc_offset_ticks = result.sampled_tsc - result.shared_tsc_ticks;
    }
    result.tsc_hz = guest_tsc_hz();
    result.countdown_clock_hz = cosmic_pc::PcMachine::kVirtualCyclesPerSecond;
    result.board_tick = ticks_;
    result.timer_sample_tick = id ? apic.last_tick : ticks_;
    result.timer_sample_age_ticks = ticks_ - result.timer_sample_tick;
    // IF is not a lazy arithmetic flag. Inspect eflags directly so reporting
    // cannot materialize pending arithmetic flags.
    result.interrupt_flag = (cpu.eflags & cosmic_pc::Cpu::IF) != 0;
    result.pending = apic.pending.highest();
    result.in_service = apic.in_service.highest();
    result.priority = processor_priority(apic);
    result.task_priority = cpu.apic_task_priority();
    result.last_irq_vector = apic.last_irq_vector;
    result.last_irq_interrupted_rip = apic.last_irq_interrupted_rip;
    if (result.in_service)
      result.in_service_interrupted_rip = apic.delivery_by_priority[result.in_service >> 4].interrupted_rip;
    result.counters = apic.timer_counters;
    return result;
  }
  bool secondary_can_run() const noexcept {
    for (unsigned id = 1; id < startup_extent_; ++id)
      if (needs_service(apics_[id])) return true;
    return false;
  }
  unsigned logical_processors() const noexcept { return processor_count_; }
  const char* processor_state(unsigned id) const {
    const auto& apic = apics_.at(id);
    if (!apic.cpu) throw std::out_of_range("Unknown vCPU");
    if (apic.init_pending || apic.startup_vector) return "startup_pending";
    if (!apic.started) return "wait_for_sipi";
    return apic.cpu->halted ? "halted" : "running";
  }
  std::uint64_t processor_rip(unsigned id) const {
    const auto& apic = apics_.at(id);
    if (!apic.cpu) throw std::out_of_range("Unknown vCPU");
    return apic.cpu->eip;
  }
  std::uint32_t userspace_processor_mask() const noexcept {
    std::uint32_t mask = 0;
    for (unsigned id = 0; id < processor_count_; ++id) {
      const auto& apic = apics_[id];
      if (apic.started && apic.cpu->cpl() == 3) mask |= std::uint32_t{1} << id;
    }
    return mask;
  }
  template <class Observer>
  bool inspect_started_processors(Observer&& observe) const {
    for (unsigned id = 0; id < processor_count_; ++id)
      if (apics_[id].started && observe(*apics_[id].cpu)) return true;
    return false;
  }

  // Explicit opt-in before the first guest step; existing port path otherwise unchanged.
  // A guest other than Windows probes legacy ports no device here decodes (Linux: 0xCFB,
  // 0x80, ...). Open bus answers them as a PC would, on every processor.
  void set_open_bus(bool enabled){
    pc_.cpu.set_open_bus(enabled);
    for(auto& ap:secondary_cpus_) if(ap) ap->set_open_bus(enabled);
  }
  // Set by the owner before starting the guest, after enabling system reset.
  void set_pc_details(bool enabled){
    if (pc_details_==enabled) return;
    pc_details_=enabled;
    install_firmware_input();
  }
  template <class Visit> void for_each_processor(Visit&& visit) const {
    for (unsigned id = 0; id < processor_count_; ++id)
      if (apics_[id].cpu) visit(*apics_[id].cpu);
  }
  void press_sleep_button() {
    if (!pc_details_ || powered_off_) return;
    ++sleep_presses_;
    pm_status_|=AcpiC06::sleep_event;
    update_sci();
  }
  bool sleeping() const noexcept { return sleeping_; }
  std::uint64_t sleep_entries() const noexcept { return sleep_entries_; }
  // After waking from S3: PM1_STS.WAK_STS tells the guest it resumed.
  void mark_woken() noexcept { pm_status_|=0x8000U; pm_control_=0x0001; }
  void press_power_button() {
    if (!pc_details_ || powered_off_) return;
    ++power_presses_;
    pm_status_|=AcpiC06::power_event;
    update_sci();
  }
  void write_pc_power(std::ostream& out) const {
    out<<"{\"pm1_status\":"<<pm_status_<<",\"pm1_enable\":"<<pm_enable_
       <<",\"sci_active\":"<<(sci_active_?"true":"false")<<",\"sci_deliveries\":"<<sci_irqs_
       <<",\"power_requests\":"<<power_presses_<<",\"power_acknowledged\":"<<power_acks_
       <<",\"s5\":"<<(powered_off_?"true":"false")<<",\"directed_eois\":"<<directed_eois_
       <<",\"suppressed_eois\":"<<suppressed_eois_<<",\"level_releases\":"<<level_releases_
       <<",\"level_to_edge_resets\":"<<level_resets_<<'}';
  }
  // Diagnostics: run every processor without Éter's ARM64 blocks (interpreter and batches only).
  void set_ether_blocks(bool enabled){
    pc_.cpu.enable_ether_arm64_blocks(enabled);
    for(auto& ap:secondary_cpus_) if(ap) ap->enable_ether_arm64_blocks(enabled);
  }
  void set_sse41_declared(bool declared){
    pc_.cpu.set_sse41_declared(declared);
    for(auto& ap:secondary_cpus_) if(ap) ap->set_sse41_declared(declared);
  }
  void enable_kd_serial(){
    if(kd_serial_) return;
    kd_serial_=std::make_unique<KdSerial>();
    install_firmware_input();
  }
  // COM1 as an interrupt-driven 16550 on ISA IRQ 4, declared in the DSDT.
  // Only for a console guest (Linux); Windows KDCOM keeps the polled port.
  void enable_com1_interrupts(){
    enable_kd_serial();
    if(kd_serial_->interrupts()) return;
    kd_serial_->enable_interrupts();
    install_firmware_input();
  }
  KdSerial* kd_serial() noexcept {return kd_serial_.get();}
  const KdSerial* kd_serial() const noexcept {return kd_serial_.get();}

  // Diagnostic observers run only between run() calls, after every worker has
  // joined. They must not execute the CPU or advance any device. Expose the
  // real processor id; counting callbacks would mislabel unstarted APs.
  template <class Observer>
  bool inspect_started_processors_with_id(Observer&& observe) const {
    for (unsigned id = 0; id < processor_count_; ++id)
      if (apics_[id].started && observe(static_cast<const cosmic_pc::Cpu&>(*apics_[id].cpu), id)) return true;
    return false;
  }

  SecondaryCryptoWork secondary_crypto_work() const noexcept {
    auto total = secondary_crypto_before_init_;
    for (unsigned id = 1; id < processor_count_; ++id)
      if (apics_[id].started) total.add(*apics_[id].cpu);
    return total;
  }

  // Resources such as JIT arenas also exist on APs waiting for SIPI.
  template <class Observer>
  void inspect_configured_processors(Observer&& observe) const {
    for (unsigned id = 0; id < processor_count_; ++id)
      observe(static_cast<const cosmic_pc::Cpu&>(*apics_[id].cpu));
  }

  // ExitBootServices may run inside a BSP dispatch. Only this atomic gate is
  // shared; workers record their own first retirement and the owner publishes.
  void enable_windows_userspace_probe() noexcept {
    windows_probe_enabled_.store(true, std::memory_order_release);
  }
  void publish_windows_userspace(WindowsBootReadiness& result) noexcept {
    if (!windows_probe_enabled_.load(std::memory_order_acquire) || result.ready()) return;
    if (userspace_before_init_.ready()) result = userspace_before_init_;
    for (unsigned id = 0; !result.ready() && id < processor_count_; ++id) {
      auto& cpu = *apics_[id].cpu;
      if (result.publish(cpu.user_execution(), id, retired_before_init_[id])) break;
      if (apics_[id].started) cpu.refresh_user_execution_probe();
    }
    if (result.ready()) {
      windows_probe_enabled_.store(false, std::memory_order_release);
      for (unsigned id = 0; id < processor_count_; ++id)
        apics_[id].cpu->disable_user_execution_probe();
    }
  }

  template <class Observer>
  void observe_userspace_processors(Observer&& observe) {
    for (unsigned id = 0; id < processor_count_; ++id) {
      auto& apic = apics_[id];
      if (apic.started && apic.cpu->cpl() == 3 && observe(*apic.cpu, processor_steps(id))) return;
    }
  }
  struct DiagnosticInterruptSnapshot {
    unsigned pending=0,in_service=0;
    bool nmi_pending=false;
    std::uint64_t last_delivery_id=0;
  };
  // Frozen snapshot only: do not synchronize clocks, poll timer_count(), or
  // acknowledge a controller while a reporter inspects interrupt state.
  DiagnosticInterruptSnapshot diagnostic_interrupt_snapshot(unsigned id) const noexcept {
    if(id>=processor_count_)return {};
    const auto& apic=apics_[id];
    DiagnosticInterruptSnapshot result{apic.pending.highest(),apic.in_service.highest(),apic.nmi_pending,0};
    for(const auto& delivery:apic.delivery_by_priority)
      result.last_delivery_id=std::max(result.last_delivery_id,delivery.id);
    return result;
  }
  void write_processor_boot_state(std::ostream& out, unsigned id) const {
    const auto& apic = apics_.at(id);
    const auto& cpu = *apic.cpu;
    out << "{\"id\":" << id << ",\"state\":\"" << processor_state(id)
        << "\",\"cpl\":" << cpu.cpl()
        << ",\"rip\":\"0x" << std::hex << cpu.eip << "\",\"cr3\":\"0x" << cpu.cr3
        << std::dec << "\",\"steps\":" << processor_steps(id)
        << ",\"if\":" << (cpu.flag(cosmic_pc::Cpu::IF) ? "true" : "false")
        << ",\"rflags\":" << cpu.eflags << ",\"single_step_traps\":" << cpu.single_step_traps()
        << ",\"directory_entry_scan_steps\":" << cpu.directory_entry_scan_steps()
        << ",\"bitmap_zero_scan_steps\":" << cpu.bitmap_zero_scan_steps()
        << ",\"streaming_zero_loop_steps\":" << cpu.streaming_zero_loop_steps()
        << ",\"streaming_pattern_fill_bytes\":" << cpu.streaming_pattern_fill_bytes()
        << ",\"overlapping_rep_copy_bytes\":" << cpu.overlapping_rep_copy_bytes()
        << ",\"aligned_fill_loop_steps\":" << cpu.aligned_fill_loop_steps()
        << ",\"lapic_lvt_timer\":" << apic.lvt[0] << ",\"lapic_timer_count\":" << timer_count(apic)
        << ",\"lapic_tsc_deadline\":" << apic.tsc_deadline
        << ",\"lapic_timer_reload\":" << apic.timer_reload << ",\"lapic_pending\":" << apic.pending.highest()
        << ",\"lapic_in_service\":" << apic.in_service.highest() << '}';
  }
  unsigned processors_started() const noexcept {
    return static_cast<unsigned>(std::count_if(apics_.begin(), apics_.begin() + processor_count_,
        [](const LocalApic& apic) { return apic.started; }));
  }
  StartupIpis startup_ipis() const noexcept { return startup_ipis_; }
  const StartupTrace& startup_trace(unsigned id) const { return startup_trace_.at(id); }
  std::uint64_t processor_epoch_steps(unsigned id) const { return apics_.at(id).cpu->instructions; }

  InfiniteCoreSmp::Stats infinite_core_smp_stats() const {
    auto result = infinite_core_smp_.stats();
    for (unsigned id = 0; id < processor_count_; ++id) {
      const auto bit = 1U << id;
      if ((result.ready_mask & bit) && infinite_core_worker_lanes_[id] != 0)
        result.dispatched_mask |= bit;
    }
    return result;
  }
  std::uint32_t infinite_core_worker_lanes(unsigned id) const {
    return infinite_core_worker_lanes_.at(id);
  }
  void configure_rtc_clock(RtcClock clock) {
    if (clock == rtc_clock_) return;
    sync_active_clock();
    rtc_update_periodic();
    rtc_clock_ = clock;
    rtc_schedule_periodic();
  }
  const HalEvidence& hal_evidence() const noexcept { return hal_evidence_; }
  const PciConfigEvidence& pci_config_evidence() const noexcept { return pci_config_evidence_; }
  bool attach_pci_config_write_journal(const std::string& path, std::uint64_t session_started_ms) {
    return pci_config_write_journal_.attach(path, session_started_ms);
  }
  bool pci_config_write_journal_attached() const noexcept { return pci_config_write_journal_.attached(); }
  const PciWriteAttempts& pci_config_write_attempts_by_device() const noexcept {
    return pci_config_write_journal_.attempts();
  }
  RtcEvidence rtc_evidence() const noexcept {
    const auto base_hz = static_cast<unsigned>(rtc_clock_);
    return {cmos_index_&0x7fU,rtc_a_,rtc_b_,rtc_c_,bool(cmos_index_&0x80U),
            rtc_irq8_assertions_,rtc_data_writes_,rtc_irq8_acknowledgements_,
            ioapic_redirection_low(kRtcLine),rtc_irq8_delivered_,base_hz,base_hz/4,rtc_periodic_hz_,
            rtc_c_reads_,rtc_irq8_deassertions_without_ack_};
  }
  unsigned worker_count() const noexcept { return workers_ ? workers_->size() : 1; }
  unsigned host_workers_capacity() const noexcept { return std::min(worker_limit_, processor_count_); }
  std::uint64_t private_law_total(bool conflicts=false) const noexcept {
    std::uint64_t n=0;
    for (unsigned i=0;i<processor_count_;++i)
      n+=conflicts ? apics_[i].cpu->private_law_conflicts() : apics_[i].cpu->private_law_steps();
    return n;
  }
  void learn_width(bool on){learn_width_=on;}
  void enable_laplace_circuit(bool on) {
    learn_width_=price_bus_=on;
    probe_bus_=true;
    host_scale_={};
    for(unsigned i=0;i<processor_count_;++i) apics_[i].cpu->enable_laplace_circuit(on);
  }
  void write_circuit(std::ostream& out) const {
    unsigned attached=0, private_enabled=0, answered=0;
    std::uint64_t cycles=0,probes=0,deduced=0,tables=0,rows=0,reused=0,squares=0;
    std::uint64_t batches=0, regs=0, ram=0, cpus=0, folded=0, feedback=0;
    for(unsigned i=0;i<processor_count_;++i){
      const auto& cpu=*apics_[i].cpu;
      attached+=cpu.laplace_connected();
      private_enabled+=cpu.laplace_private_enabled();
      const auto& e=cpu.evolution_stats();
      cycles+=e.deduced_cycles;probes+=e.deduced_cycle_probes;
      deduced+=e.deduced_steps;tables+=e.deduced_tables;rows+=e.deduced_rows;
      reused+=e.deduced_reuses;squares+=e.deduced_squares;
      answered+=bool(e.deduced_steps || e.terminal_steps || e.substitution_steps || e.shift_steps || e.excluded_steps || e.induction_steps);
      regs+=cpu.circuit_steps(false);
      ram+=cpu.circuit_steps(true);
      batches+=cpu.circuit_batches();
      folded+=cpu.folded_stores();
      feedback+=cpu.feedback_loads();
      cpus+=cpu.circuit_batches()!=0;
    }
    const auto joint=laplace_dma_stats();
    out << ",\"laplace_deduction\":{\"cpu_steps\":" << deduced << ",\"tables\":" << tables
        << ",\"rows\":" << rows << ",\"reuses\":" << reused << ",\"squares\":" << squares
        << ",\"cycles\":" << cycles << ",\"cycle_probes\":" << probes
        << ",\"idle_ticks\":" << projected_idle_ticks_
        << ",\"dense_trials\":" << joint.dense_trials << ",\"dense_learned\":" << joint.dense_learned
        << ",\"dense_reused\":" << joint.dense_reused << "}";
    out << ",\"laplace_joint\":{\"probes\":" << joint.rule_probes
        << ",\"fallbacks\":" << joint.rule_fallbacks << ",\"patterns_built\":" << joint.patterns
        << ",\"pattern_reuses\":" << joint.reused << ",\"cross_device_reuses\":" << joint.shared
        << ",\"gpu_operand_bytes\":" << joint.gpu_bytes << ",\"disk_operand_bytes\":" << joint.disk_bytes
        << ",\"vram_to_qram_bytes\":" << joint.returned_bytes << ",\"pinned_bytes\":" << joint.pinned_bytes
        << ",\"shared_digests\":" << joint.digest_hits << ",\"computed_digests\":" << joint.digest_computed
        << ",\"seed_reuses\":" << joint.hits << "}";
    out << ",\"laplace_circuit\":{\"batches\":" << batches
        << ",\"register_steps\":" << regs << ",\"memory_steps\":" << ram
        << ",\"aligned_turns\":" << aligned_turns_ << ",\"early_retries\":" << private_retries_
        << ",\"feedback_loads\":" << feedback
        << ",\"probe_dispatches\":" << probe_dispatches_
        << ",\"folded_stores\":" << folded << ",\"last_width\":" << host_scale_.last_winner
        << ",\"decisions\":" << host_scale_.elections
        << ",\"reduced\":" << host_scale_.reduced
        << ",\"attached\":" << attached << ",\"private_enabled\":" << private_enabled
        << ",\"adaptive_bus\":" << (adaptive_bus_?"true":"false")
        << ",\"session_selects_bus\":" << (session_selects_bus_?"true":"false")
        << ",\"cpus_with_answers\":" << answered << ",\"cpus\":" << cpus << "}";
  }
  void enable_adaptive_bus(bool on, bool session_selects_bus=false) {
    session_selects_bus_=on && session_selects_bus;
    adaptive_bus_=on;
    probe_bus_=true;
    if (on) pc_.cpu.memory.enable_code_page_versions(true);
    for (unsigned i=0;i<processor_count_;++i) apics_[i].cpu->enable_private_laws(on);
    bus_only_streak_=bus_retry_rounds_=0;
  }
  // Diagnosis only (probe): processors keep their threads but always take the bus.
  void set_ram_lanes(bool enabled) noexcept { ram_lanes_ = enabled; }
  void enable_threaded_smp(unsigned worker_limit = kMaxProcessors) {
    if (threaded_smp_enabled_) return;
    if (!workers_ || workers_->size() == 1) worker_limit_ = std::clamp(worker_limit, 1U, kMaxProcessors);
    // Enabling workers late must not reset any InfiniteCore link or SIPI.
    threaded_smp_enabled_ = true;
  }
  bool threaded_smp_enabled() const noexcept { return threaded_smp_enabled_; }
  // Laplace on every processor, including the ones started later: an INIT
  // resets architectural state only. See Cpu::LaplaceCycleMode.
  // vCPU waiting -> Bridge X holds its dependency -> the producer advances ->
  // the change is published -> the vCPU resumes. Off: a waiting processor
  // takes a turn for every PAUSE, as before.
  void set_causal_wait(bool enabled) {
    causal_wait_enabled_ = enabled;
    if (!enabled) for (unsigned id = 0; id < processor_count_; ++id) end_causal_wait(id, WaitEnd::Run);
  }
  bool causal_wait() const noexcept { return causal_wait_enabled_; }
  struct CausalWaitTotals {
    std::uint64_t parks = 0, polls_parked = 0, told_by_bridge = 0, described = 0;
    std::array<std::uint64_t, static_cast<std::size_t>(WaitEnd::Count)> ended{};
    std::array<std::uint64_t, static_cast<std::size_t>(cosmic_pc::Cpu::WaitReject::Count)> rejected{};
    unsigned parked_now = 0;
  };
  CausalWaitTotals causal_wait_totals() const {
    CausalWaitTotals totals;
    for (unsigned id = 0; id < processor_count_; ++id) {
      const auto& park = causal_park_[id];
      totals.parks += park.parks;
      totals.polls_parked += park.polls_parked;
      totals.told_by_bridge += park.told_by_bridge;
      totals.parked_now += park.active;
      for (std::size_t i = 0; i < totals.ended.size(); ++i) totals.ended[i] += park.ended[i];
      if (!apics_[id].cpu) continue;
      const auto& stats = apics_[id].cpu->wait_stats();
      totals.described += stats.described;
      for (std::size_t i = 0; i < totals.rejected.size(); ++i) totals.rejected[i] += stats.rejected[i];
    }
    return totals;
  }
  // The processor that just executed PAUSE says what it is waiting for. It is
  // parked only when the cycle it just ran, whole and with nothing else in
  // between, read these same values and came back to this same PAUSE: with
  // them it stays in the cycle, so only a change can let it out.
  void consider_causal_wait(unsigned id) {
    auto& park = causal_park_[id];
    if (!causal_wait_enabled_ || !active_clock_running_ || park.active) return;
    auto& apic = apics_[id];
    if (!apic.started || apic.init_pending || apic.startup_vector || apic.cpu->halted) {
      park.candidate.reset();
      return;
    }
    auto wait = apic.cpu->describe_wait();
    const auto steps = processor_steps(id);
    const bool proven = wait && park.candidate && *park.candidate == *wait &&
                        steps - park.candidate_steps == wait->cycle_steps;
    park.candidate = wait;
    park.candidate_steps = steps;
    if (!proven) return;
    park.wait = *wait;
    park.candidate.reset();
    park.active = true;
    park.told = false;
    park.polls = 0;
    ++park.parks;
    for (unsigned i = 0; i < park.wait.cells; ++i)
      park.dependency[i] = pc_.mundo.bridge().depend(pc_.ram_authority(), park.wait.cell[i].address,
          park.wait.cell[i].width, mundo_x::state::BridgeX::Unblocks,
          [&park](const mundo_x::state::Event&) { park.told = true; });
  }
  void end_causal_wait(unsigned id, WaitEnd why) {
    auto& park = causal_park_[id];
    if (!park.active) return;
    for (unsigned i = 0; i < park.wait.cells; ++i) pc_.mundo.bridge().release(park.dependency[i]);
    park.active = false;
    ++park.ended[static_cast<std::size_t>(why)];
  }
  // QSSD -> QRAM by relation, under the authority of Mundo X. Off: every
  // read of the QSSD moves bytes, as before.
  void set_rule_transfer(bool enabled) {
    if (!installer_nvme_ || !qssd_nvme_) return;
    rule_transfer_ = enabled && cosmic_pc::MemoryFabric::kUsesStateRam;
    if (!rule_transfer_) { installer_nvme_->enable_rule_transfer({}); return; }
    installer_nvme_->enable_rule_transfer(
        [this](std::uint64_t address,const mundo_x::state::Rule& rule) {
          if(!installer_dma_ram(address,static_cast<std::size_t>(rule.length()))) return false;
          try { return pc_.cpu.memory.assign_ram(address,rule); }
          catch (const std::exception&) { return false; }  // the canonical read stores every byte
        },&pc_.mundo,pc_.ram_authority(),[this] { return pc_.cpu.instructions; });
  }
  bool rule_transfer() const noexcept { return rule_transfer_; }
  // Set only at a quiescent session boundary. Each vCPU owns its simulator.
  void enable_quantum_x86(bool on) noexcept {
    if (!quantum_attached_) {
      prior_quantum_=pc_.cpu.quantum_x86_enabled();
      quantum_attached_=true;
    }
    for (unsigned id=0;id<processor_count_;++id) apics_[id].cpu->enable_quantum_x86(on);
  }
  bool quantum_x86_enabled() const noexcept { return pc_.cpu.quantum_x86_enabled(); }
  cosmic_pc::quantum_x86::Stats quantum_x86_totals() const noexcept {
    cosmic_pc::quantum_x86::Stats total;
    for (unsigned id=0;id<processor_count_;++id) total.add(apics_[id].cpu->quantum_x86_stats());
    return total;
  }
  void set_laplace_cycle_mode(cosmic_pc::Cpu::LaplaceCycleMode mode) {
    if (!laplace_mode_attached_) {
      prior_laplace_mode_ = pc_.cpu.laplace_cycle_mode();
      laplace_mode_attached_ = true;
    }
    laplace_cycle_mode_ = mode;
    if (gpu_) gpu_->enable_laplace_frame(mode==cosmic_pc::Cpu::LaplaceCycleMode::Act);
    for (unsigned id = 0; id < processor_count_; ++id) apics_[id].cpu->set_laplace_cycle_mode(mode);
  }
  cosmic_pc::Cpu::LaplaceCycleMode laplace_cycle_mode() const noexcept { return laplace_cycle_mode_; }
  // Laplace 10. A loop that counts to a bound is answered from the law Ether
  // describes, on every processor. Off: such loops run round by round.
  void set_evolution_law(bool enabled) {
    if (!evolution_law_attached_) {
      prior_evolution_law_ = pc_.cpu.evolution_law();
      evolution_law_attached_ = true;
    }
    evolution_law_ = enabled;
    for (unsigned id = 0; id < processor_count_; ++id) apics_[id].cpu->set_evolution_law(enabled);
  }
  bool evolution_law() const noexcept { return evolution_law_; }
  // Laplace 11. The composer builds the law of a loop from the laws of its
  // instructions and resolves it. Off: only the laws of Laplace 10 answer.
  void set_law_composer(bool enabled, bool laplace_rsa_only = false) {
    if (!law_composer_attached_) {
      prior_law_composer_ = pc_.cpu.law_composer();
      prior_laplace_rsa_only_ = pc_.cpu.laplace_rsa_only();
      law_composer_attached_ = true;
    }
    law_composer_ = enabled;
    for (unsigned id = 0; id < processor_count_; ++id) {
      apics_[id].cpu->set_law_composer(enabled);
      apics_[id].cpu->set_laplace_rsa_only(laplace_rsa_only);
    }
  }
  bool law_composer() const noexcept { return law_composer_; }
  struct EvolutionTotals {
    cosmic_pc::Cpu::EvolutionStats law;
    cosmic_pc::Cpu::LawTotals composed;  // laws the composer built, on both paths
    unsigned processors = 0;  // processors that answered at least one loop
  };
  // Like the other per-processor totals: read by the diagnostic while the machine may be running.
  EvolutionTotals evolution_totals() const {
    EvolutionTotals totals;
    for (unsigned id = 0; id < processor_count_; ++id) {
      const auto& one = apics_[id].cpu->evolution_stats();
      totals.law.compare_exit_batches += one.compare_exit_batches;
      totals.law.compare_exit_steps += one.compare_exit_steps;
      totals.law.few_rounds += one.few_rounds;
      totals.law.not_fixed_step += one.not_fixed_step;
      totals.law.composed_batches += one.composed_batches;
      totals.law.composed_steps += one.composed_steps;
      totals.law.binary_doubling_steps += one.binary_doubling_steps;
      for (std::size_t i = 0; i < one.composer_declined.size(); ++i)
        totals.law.composer_declined[i] += one.composer_declined[i];
      totals.law.memory_batches += one.memory_batches;
      totals.law.memory_steps += one.memory_steps;
      totals.law.memory_scan_steps += one.memory_scan_steps;
      totals.law.ordered_memory_steps += one.ordered_memory_steps;
      totals.law.proof_steps += one.proof_steps;
      totals.law.proof_recorded += one.proof_recorded;
      totals.law.proof_trials += one.proof_trials;
      totals.law.induction_steps += one.induction_steps;
      totals.law.shift_steps += one.shift_steps;
      totals.law.chain_consults += one.chain_consults;
      totals.law.chain_answers += one.chain_answers;
      totals.law.chain_inside += one.chain_inside;
      totals.law.induction_trials += one.induction_trials;
      totals.law.induction_answers += one.induction_answers;
      totals.law.bit_fast_trials += one.bit_fast_trials;
      totals.law.bit_fast_answers += one.bit_fast_answers;
      totals.law.induction_boolean_steps += one.induction_boolean_steps;
      for(unsigned i=0;i<one.induction_rejections.size();++i)
        totals.law.induction_rejections[i]+=one.induction_rejections[i];
      totals.law.boolean_steps+=one.boolean_steps;
      totals.law.boolean_read_steps+=one.boolean_read_steps;
      for(unsigned i=0;i<cosmic_pc::retirement::size;++i) {
        totals.law.boolean_by_family[i]+=one.boolean_by_family[i];
        totals.law.bit_induction_by_family[i]+=one.bit_induction_by_family[i];
      }
      totals.law.convergence_steps += one.convergence_steps;
      totals.law.convergence_suffix += one.convergence_suffix;
      totals.law.convergence_trials += one.convergence_trials;
      totals.law.column_steps += one.column_steps;
      totals.law.column_identity += one.column_identity;
      totals.law.column_pairs += one.column_pairs;
      totals.law.column_trials += one.column_trials;
      totals.law.excluded_steps += one.excluded_steps;
      totals.law.excluded_ranges += one.excluded_ranges;
      totals.law.exclusion_trials += one.exclusion_trials;
      totals.law.terminal_trials += one.terminal_trials;
      totals.law.terminal_native_exits += one.terminal_native_exits;
      totals.law.terminal_chain_deferred += one.terminal_chain_deferred;
      totals.law.terminal_steps += one.terminal_steps;
      totals.law.terminal_extended += one.terminal_extended;
      totals.law.terminal_short += one.terminal_short;
      totals.law.terminal_read_steps += one.terminal_read_steps;
      totals.law.terminal_saved += one.terminal_saved;
      totals.law.substitution_steps += one.substitution_steps;
      totals.law.substitution_outputs += one.substitution_outputs;
      totals.law.induction_nonlinear += one.induction_nonlinear;
      totals.law.induction_degree = std::max(totals.law.induction_degree,one.induction_degree);
      totals.law.memory_rule_sum_steps += one.memory_rule_sum_steps;
      totals.law.fixed_word_rmw_steps += one.fixed_word_rmw_steps;
      totals.law.data_search_steps += one.data_search_steps;
      totals.law.data_search_rule_steps += one.data_search_rule_steps;
      totals.law.memory_multi_sum_steps += one.memory_multi_sum_steps;
      totals.law.ordered_register_steps += one.ordered_register_steps;
      totals.law.nonaffine_exit_work.add(one.nonaffine_exit_work);
      totals.law.outside_domain_work.add(one.outside_domain_work);
      totals.law.ordered_overlap_copy_steps += one.ordered_overlap_copy_steps;
      totals.law.ordered_gapped_store_steps += one.ordered_gapped_store_steps;
      totals.law.ordered_layout_witnessed_steps += one.ordered_layout_witnessed_steps;
      for (unsigned i = 0; i < one.memory_family_retired.size(); ++i) {
        totals.law.memory_family_retired[i] += one.memory_family_retired[i];
        totals.law.memory_family_projected[i] += one.memory_family_projected[i];
        totals.law.memory_family_closed[i] += one.memory_family_closed[i];
        totals.law.memory_family_specialized[i] += one.memory_family_specialized[i];
      }
      for (unsigned i = 0; i < one.short_loops.size(); ++i) {
        totals.law.short_loops[i].add(one.short_loops[i]);
        totals.law.few_rounds_retired[i] += one.few_rounds_retired[i];
        totals.law.few_rounds_exits[i] += one.few_rounds_exits[i];
        totals.law.few_rounds_interrupted[i] += one.few_rounds_interrupted[i];
        totals.law.few_rounds_pending[i] += one.few_rounds_pending[i];
      }
      totals.law.memory_regions += one.memory_regions;
      totals.law.memory_fill_bytes += one.memory_fill_bytes;
      totals.law.memory_copy_bytes += one.memory_copy_bytes;
      totals.law.memory_whole_pages += one.memory_whole_pages;
      for (std::size_t i = 0; i < one.memory_declined.size(); ++i)
        totals.law.memory_declined[i] += one.memory_declined[i];
      const auto built = apics_[id].cpu->law_totals();
      totals.composed.compiled += built.compiled;
      totals.composed.reused += built.reused;
      for (std::size_t i = 0; i < built.rejected.size(); ++i) totals.composed.rejected[i] += built.rejected[i];
      totals.processors += one.compare_exit_batches != 0 || one.composed_batches != 0 || one.memory_batches != 0;
    }
    return totals;
  }
  struct LaplaceCycleTotals {
    cosmic_pc::Cpu::LaplaceCycleStats cycles;
    unsigned processors_with_proofs = 0;
  };
  LaplaceCycleTotals laplace_cycle_totals() const noexcept {
    LaplaceCycleTotals totals;
    for (unsigned id = 0; id < processor_count_; ++id) {
      const auto& stats = apics_[id].cpu->laplace_cycle_stats();
      totals.cycles.snapshots += stats.snapshots;
      totals.cycles.multi_return_proofs += stats.multi_return_proofs;
      totals.cycles.changed_returns += stats.changed_returns;
      totals.cycles.writes_stopped += stats.writes_stopped;
      totals.cycles.proofs += stats.proofs;
      totals.cycles.repeated_steps += stats.repeated_steps;
      totals.cycles.yields += stats.yields;
      totals.cycles.jumps += stats.jumps;
      totals.cycles.jumped_steps += stats.jumped_steps;
      totals.cycles.longest_cycle = std::max(totals.cycles.longest_cycle, stats.longest_cycle);
      totals.processors_with_proofs += stats.proofs != 0;
    }
    return totals;
  }
  void configure_ether_branches(cosmic_pc::Cpu::EtherBranchMode mode) {
    using Cpu = cosmic_pc::Cpu;
    Cpu::EtherBranchDispatch dispatch;
    if (mode != Cpu::EtherBranchMode::Off && Cpu::ether_arm64_host()) {
      if (!workers_) workers_ = std::make_shared<SmpWorkers>(std::max(2U, host_workers_capacity()));
      dispatch = [pool = workers_](const Cpu::EtherBranchTask& task) {
        return pool->try_run(2, [&](unsigned path, unsigned) { task(path); });
      };
    }
    ether_branches_attached_ = static_cast<bool>(dispatch);
    for (unsigned id = 0; id < processor_count_; ++id) apics_[id].cpu->configure_ether_branches(mode, dispatch);
  }
  struct EtherBranchEvidence {
    cosmic_pc::Cpu::EtherBranchMode mode;
    std::uint64_t prepared_groups = 0, prepared_blocks = 0, live_groups = 0, live_steps = 0;
  };
  EtherBranchEvidence ether_branch_evidence() const noexcept {
    EtherBranchEvidence evidence{pc_.cpu.ether_branch_mode()};
    for (unsigned id = 0; id < processor_count_; ++id) {
      const auto& stats = apics_[id].cpu->ether_arm64_stats();
      evidence.prepared_groups += stats.joint_compile_groups;
      evidence.prepared_blocks += stats.joint_compile_blocks;
      evidence.live_groups += stats.joint_live_groups;
      evidence.live_steps += stats.joint_live_steps;
    }
    return evidence;
  }
  const ThreadedSmpStats& threaded_smp_stats() const noexcept { return threaded_smp_stats_; }
  bool ram_lanes() const noexcept { return ram_lanes_; }
  cosmic_pc::LaplaceDispatch::Stats laplace_dispatch_totals() const noexcept {
    cosmic_pc::LaplaceDispatch::Stats out{};
    for (unsigned i = 0; i < processor_count_; ++i)
      if (apics_[i].cpu) out.add(apics_[i].cpu->laplace_dispatch_stats());
    return out;
  }
  void set_boot_wim(const cosmic_pc::Cpu::WimSource& source) {
    for(unsigned i=0;i<processor_count_;++i)
      if(apics_[i].cpu)apics_[i].cpu->set_boot_wim(source);
  }
  // Laplace answering the decoders of the guest (x86_laplace_codec.inc), all processors.
  cosmic_pc::Cpu::LaplaceCodecStats laplace_codec_totals() const noexcept {
    cosmic_pc::Cpu::LaplaceCodecStats t{};
    for (unsigned i = 0; i < processor_count_; ++i) {
      if (!apics_[i].cpu) continue;
      const auto& s = apics_[i].cpu->laplace_codec_stats();
      t.wim_entries += s.wim_entries;
      t.wim_blocks += s.wim_blocks;
      t.wim_bytes += s.wim_bytes;
      t.wim_partial_blocks += s.wim_partial_blocks;
      t.wim_partial_bytes += s.wim_partial_bytes;
      t.wim_reused += s.wim_reused;
      t.wim_reused_bytes += s.wim_reused_bytes;
      t.wim_stores += s.wim_stores;
      t.wim_observed += s.wim_observed;
      t.wim_confirmed += s.wim_confirmed;
      t.wim_verified += s.wim_verified;
      t.wim_misses += s.wim_misses;
      t.wim_declined += s.wim_declined;
      t.wim_code_misses += s.wim_code_misses;
      t.wim_invalidated += s.wim_invalidated;
      t.wim_saved_steps += s.wim_saved_steps;
      t.wim_lane += s.wim_lane;
      t.lane_samples += s.lane_samples;
      t.sampled += s.sampled; t.long_calls += s.long_calls; t.evaluated += s.evaluated;
      t.matched += s.matched; t.unsafe += s.unsafe; t.gates += s.gates; t.takeovers += s.takeovers;
      t.takeover_bytes += s.takeover_bytes; t.saved_steps += s.saved_steps; t.verified += s.verified;
      t.mismatches += s.mismatches; t.declined += s.declined; t.released += s.released;
      t.xpress += s.xpress; t.lzx += s.lzx; t.lzms += s.lzms;
    }
    return t;
  }
  // Encodings a processor does not implement reach the guest as #UD, as on a
  // physical CPU. Each distinct one (opcode and privilege) is named here once.
  // REP string elements that stayed scalar, by cause, across every vCPU.
  std::string rep_refusals_json() const {
    using Cpu = cosmic_pc::Cpu;
    constexpr auto kinds = unsigned(Cpu::RepRefusal::Count);
    std::array<std::uint64_t, kinds> merged{};
    for (unsigned i = 0; i < processor_count_; ++i) {
      if (!apics_[i].cpu) continue;
      const auto& counted = apics_[i].cpu->rep_refusals();
      for (unsigned k = 0; k < kinds; ++k) merged[k] += counted[k];
    }
    std::uint64_t total = 0;
    for (const auto n : merged) total += n;
    std::ostringstream o;
    o << "{\"total\":" << total;
    for (unsigned k = 0; k < kinds; ++k) o << ",\"" << Cpu::rep_refusal_name(k) << "\":" << merged[k];
    o << '}';
    return o.str();
  }
  std::string unimplemented_ud_json() const {
    struct Kind { std::uint16_t opcode = 0; unsigned cpl = 0; std::uint64_t count = 0, rip = 0;
                  std::string bytes, reason; };
    std::vector<Kind> kinds;
    std::uint64_t total = 0;
    for (unsigned i = 0; i < processor_count_; ++i) {
      if (!apics_[i].cpu) continue;
      const auto& cpu = *apics_[i].cpu;
      total += cpu.unimplemented_ud_total();
      for (const auto& e : cpu.unimplemented_ud()) {
        if (!e.count) continue;
        auto it = std::find_if(kinds.begin(), kinds.end(), [&](const Kind& k) {
          return k.opcode == e.opcode && k.cpl == (e.cs & 3U); });
        if (it != kinds.end()) { it->count += e.count; continue; }
        Kind k;
        k.opcode = e.opcode; k.cpl = e.cs & 3U; k.count = e.count; k.rip = e.rip;
        static const char* hex = "0123456789abcdef";
        for (unsigned j = 0; j < e.length; ++j) {
          if (j) k.bytes += ' ';
          k.bytes += hex[e.bytes[j] >> 4]; k.bytes += hex[e.bytes[j] & 15];
        }
        for (const char c : e.reason) if (c >= 0x20 && c != '"' && c != '\\') k.reason += c;
        kinds.push_back(std::move(k));
      }
    }
    std::ostringstream o;
    o << "{\"total\":" << total << ",\"kinds\":[";
    for (std::size_t i = 0; i < kinds.size(); ++i) {
      const auto& k = kinds[i];
      o << (i ? "," : "") << "{\"opcode\":\"" << std::hex << k.opcode << std::dec << "\",\"cpl\":" << k.cpl
        << ",\"count\":" << k.count << ",\"rip\":\"0x" << std::hex << k.rip << std::dec
        << "\",\"bytes\":\"" << k.bytes << "\",\"reason\":\"" << k.reason << "\"}";
    }
    o << "]}";
    return o.str();
  }
  RamLaneStats ram_lane_stats() const noexcept {
    const auto& c = ram_lane_counters_;
    return {c.runs.load(), c.steps.load(), c.escalations.load(), c.bus_requests.load(),
            c.state_stops.load(), c.refusals.load(), ram_lane_bus_waits_, c.promotions.load(),
            c.batch_handoffs.load(), c.entry_waits.load(), c.rep_batches.load(), c.rep_elements.load(),
            c.bus_forms.load()};
  }
  std::uint64_t pause_yields() const noexcept { return threaded_smp_stats_.pause_yields; }
  void configure_ether_x86_sessions(unsigned workers, unsigned max_sessions_per_vcpu) {
    if (!workers || !max_sessions_per_vcpu || ether_x86_sessions_) return;
    const auto slots = std::min<std::uint64_t>(workers, std::uint64_t(processor_count_) * max_sessions_per_vcpu);
    ether_x86_sessions_ = std::make_unique<EtherX86Sessions>(
        processor_count_, static_cast<unsigned>(slots), max_sessions_per_vcpu);
  }
  std::optional<EtherX86Sessions::Ticket> submit_ether_x86_session(unsigned vcpu, EtherX86Sessions::Job job) {
    if (!ether_x86_sessions_) return std::nullopt;
    return ether_x86_sessions_->submit(vcpu, std::move(job));
  }
  EtherX86Sessions::Stats ether_x86_session_stats(unsigned vcpu) const {
    return ether_x86_sessions_ ? ether_x86_sessions_->stats(vcpu) : EtherX86Sessions::Stats{};
  }
  unsigned ether_x86_session_workers() const noexcept {
    return ether_x86_sessions_ ? ether_x86_sessions_->worker_count() : 0;
  }
  std::uint64_t parallel_register_batches() const noexcept { return parallel_register_batches_; }
  std::uint64_t parallel_register_steps() const noexcept { return parallel_register_steps_; }
  std::uint64_t parallel_register_continuations() const noexcept { return parallel_register_continuations_; }
  std::uint64_t parallel_mixed_register_steps() const noexcept { return parallel_mixed_register_steps_; }
  std::uint64_t parallel_ram_batches() const noexcept { return parallel_ram_batches_; }
  std::uint64_t parallel_ram_steps() const noexcept { return parallel_ram_steps_; }
  const ParallelResidentRamStats& parallel_resident_ram_stats() const noexcept { return parallel_resident_ram_; }
  std::uint64_t secondary_store_batches() const noexcept { return secondary_store_batches_; }
  std::uint64_t secondary_store_steps() const noexcept { return secondary_store_steps_; }
  std::uint64_t secondary_rep_elements() const noexcept { return secondary_rep_elements_; }
  std::uint64_t secondary_rep_bytes() const noexcept { return secondary_rep_bytes_; }
  std::uint64_t secondary_scan_steps() const noexcept { return secondary_scan_steps_; }
  std::uint64_t secondary_shift_steps() const noexcept { return secondary_shift_steps_; }
  std::uint64_t secondary_zero_steps() const noexcept { return secondary_zero_steps_; }
  std::uint64_t secondary_multiply_steps() const noexcept { return secondary_multiply_steps_; }
  std::uint64_t parallel_mixed_batches() const noexcept { return parallel_mixed_batches_; }
  std::uint64_t paired_loop_blocks() const noexcept { return paired_loop_blocks_; }
  std::uint64_t paired_loop_steps() const noexcept { return paired_loop_steps_; }
  std::uint64_t sleeping_peer_ci_rows() const noexcept { return sleeping_peer_ci_rows_; }
  std::uint64_t sleeping_peer_ci_steps() const noexcept { return sleeping_peer_ci_steps_; }
  const LoopTiming& loop_timing() const noexcept { return loop_timing_; }
  const ZeroFillStats& zero_fill_stats() const noexcept { return zero_fill_stats_; }
  static constexpr unsigned kMaxZeroFillBurstPages = 512; // One 2 MiB large page.
  // Pages one processor may fill per hold of the bus. One keeps a page per
  // hold, as before. A burst of n pages retires 352 n guest steps at once.
  void set_zero_fill_burst_pages(unsigned pages) {
    if (!pages || pages > kMaxZeroFillBurstPages)
      throw std::invalid_argument("Page-fill burst outside one to 512 pages");
    zero_fill_burst_pages_ = pages;
  }
  unsigned zero_fill_burst_pages() const noexcept { return zero_fill_burst_pages_; }
  // Zeroing by region: the pages of a burst are one transformation of the
  // processor and the memory. The burst limit and its grant stay as they are.
  void set_zero_fill_region(bool enabled) noexcept { zero_fill_region_ = enabled; }
  bool zero_fill_region() const noexcept { return zero_fill_region_; }
  std::uint64_t worker_loop_blocks() const noexcept { return worker_loop_blocks_; }
  std::uint64_t worker_loop_steps() const noexcept { return worker_loop_steps_; }
  unsigned longest_parallel_register_slice() const noexcept { return longest_parallel_register_slice_; }
  const cosmic_pc::Cpu* faulted_cpu() const noexcept {
    return faulted_processor_ ? apics_[*faulted_processor_].cpu : nullptr;
  }
  bool has_memory_budget_fault() const noexcept {
    const auto* secondary = faulted_cpu();
    const auto memory_fault = [](const cosmic_pc::Cpu& cpu) {
      return cpu.fault && cpu.fault->code == cosmic_pc::FaultCode::MemoryBudget;
    };
    if (secondary && !memory_fault(*secondary)) return false;
    if (pc_.cpu.fault && !memory_fault(pc_.cpu)) return false;
    return secondary || pc_.cpu.fault.has_value();
  }
  void clear_memory_budget_fault() noexcept {
    if (!has_memory_budget_fault()) return;
    pc_.cpu.fault.reset();
    if (faulted_processor_) apics_[*faulted_processor_].cpu->fault.reset();
    faulted_processor_.reset();
  }
  void enable_active_clock(ClockSource source={}, ClockStart start=ClockStart::Immediate) {
    if(active_clock_enabled_)return;
    if(!timestamp_hook_attached_){
      prior_timestamp_read_=std::move(pc_.cpu.before_timestamp_read_hook);
      pc_.cpu.before_timestamp_read_hook=[this](){
        if(prior_timestamp_read_)prior_timestamp_read_();
        sync_active_clock();
      };
      for(unsigned id=1;id<processor_count_;++id)
        apics_[id].cpu->before_timestamp_read_hook=[this](){sync_active_clock();};
      timestamp_hook_attached_=true;
    }
    clock_source_=std::move(source);
    clock_start_ = start;
    if (start == ClockStart::Immediate) activate_clock();
  }
  bool active_clock_enabled() const noexcept {return active_clock_enabled_;}
  void enable_tsc_deadline() {
    if (deadline_hooks_attached_) return;
    attach_cpu_clock();
    prior_deadline_read_ = std::move(pc_.cpu.tsc_deadline_read_hook);
    prior_deadline_write_ = std::move(pc_.cpu.tsc_deadline_write_hook);
    prior_timestamp_write_ = std::move(pc_.cpu.after_timestamp_write_hook);
    deadline_hooks_attached_ = true;
    for (unsigned id = 0; id < processor_count_; ++id) {
      auto& apic = apics_[id];
      apic.cpu->tsc_deadline_read_hook = [this, &apic] {
        sync_active_clock();
        return apic.tsc_deadline;
      };
      apic.cpu->tsc_deadline_write_hook = [this, &apic](std::uint64_t value) {
        sync_active_clock();
        ++deadline_stats_.writes;
        ++apic.timer_counters.deadline_writes;
        if (!deadline_mode(apic)) return;
        set_tsc_deadline(apic, value);
        expire_tsc_deadline(apic);
      };
      apic.cpu->after_timestamp_write_hook = [this, &apic] {
        if (&apic == &bsp() && prior_timestamp_write_) prior_timestamp_write_();
        expire_tsc_deadline(apic);
      };
    }
  }
  void write_tsc_deadline_stats(std::ostream& out) const {
    out << "{\"enabled\":" << (deadline_hooks_attached_ ? "true" : "false")
        << ",\"armed_mask\":" << armed_deadlines_ << ",\"msr_writes\":" << deadline_stats_.writes
        << ",\"expirations\":" << deadline_stats_.expirations
        << ",\"signals\":" << deadline_stats_.signaled << '}';
  }
  void enable_guest_supervisor() noexcept { guest_supervisor_enabled_ = true; }
  const GuestSupervisorStats& guest_supervisor_stats() const noexcept { return guest_supervisor_; }
  void write_guest_supervisor(std::ostream& out) const {
    out << "{\"handoff_step\":";
    if (guest_supervisor_.handoff_step) out << *guest_supervisor_.handoff_step;
    else out << "null";
    out << ",\"run_calls_after_handoff\":" << guest_supervisor_.run_calls
        << ",\"irq_priority_grants\":" << guest_supervisor_.priority_grants
        << ",\"irq_priority_steps\":" << guest_supervisor_.priority_steps << '}';
  }
  void enable_execution_target() {
    if (pc_.register_projection_limit_hook || prior_tick_ || prior_batch_limit_ || prior_batch_advance_) return;
    pc_.register_projection_limit_hook = [this](unsigned requested) {
      if (!active_clock_running_ || powered_off_ || ((keyboard_ && keyboard_->needs_irq()) || aux_irq() || loop_irq() ||
       (kd_serial_ && kd_serial_->irq_edge_pending())) ||
          pc_.cpu.x87_ferr_asserted() != ferr_was_asserted_) return 0U;
      // The proven loop has neither I/O nor RAM operands. With IF clear
      // device time can be sampled after applying its atomic register state.
      return deliverable_nmi(bsp()) || pc_.cpu.flag(cosmic_pc::Cpu::IF)
          ? batch_limit(requested) : deadline_batch_limit(requested);
    };
    target_projection_hook_ = true;
  }
  // Android serializes this with run(). Preserve the counter, including per-vCPU
  // IA32_TSC offsets. Only subsequent elapsed time accrues at the chosen rate.
  void set_experimental_tsc(bool enabled) {
    sync_active_clock();
    if (enabled) attach_cpu_clock();
    tsc_cycles_per_second_ = enabled ? kExperimentalTscHz / cosmic_pc::Cpu::kTscTicksPerCycle
                                     : firmware_cycles_per_second_;
  }
  std::uint64_t guest_tsc_hz() const noexcept {
    return tsc_cycles_per_second_ * cosmic_pc::Cpu::kTscTicksPerCycle;
  }
  std::uint64_t ata_clock_hz() const noexcept {
    return ide_present() ? AtaC07::kControllerClockHz : 0;
  }
  std::uint64_t device_clock_cycles(std::uint64_t hz) const noexcept {
    // Derive the free-running oscillator on demand, once for the entire board.
    // The firmware phase stops where active VM time takes over, even mid-tick.
    const auto firmware_steps = (ticks_ - active_clock_ticks_) * cpu_clock_ratio_ + cpu_cycle_phase_;
    std::uint64_t firmware_remainder = 0, active_remainder = 0;
    const auto firmware = scaled_cycles(firmware_steps, hz, firmware_cycles_per_second_, firmware_remainder);
    return firmware + scaled_cycles(active_clock_ns_, hz, 1'000'000'000, active_remainder);
  }
  static constexpr std::uint64_t kBoardClockHz = 4'000'000;
  std::uint64_t board_clock_cycles() const noexcept { return device_clock_cycles(kBoardClockHz); }

  std::uint64_t ram_clock_cycles() const noexcept {
    return device_clock_cycles(kRamClockHz);
  }
  std::uint64_t active_clock_elapsed_ns() const noexcept {return active_clock_ns_;}
  std::uint64_t active_clock_ticks() const noexcept {return active_clock_ticks_;}
  std::uint32_t acpi_pm_timer_ticks() const noexcept { return pm_timer(); }
  std::uint64_t hpet_ticks() const noexcept { return hpet_.ticks(device_clock_cycles(HpetC06::frequency)); }
  std::uint64_t hpet_mmio_reads() const noexcept { return hpet_.reads(); }
  std::uint64_t hpet_mmio_writes() const noexcept { return hpet_.writes(); }
  bool hpet_enabled() const noexcept { return hpet_.enabled(); }
  void enable_post_firmware_clock_pacing() noexcept { clock_pacing_enabled_ = true; }
  // The firmware clock already advances one board tick per cpu_clock_ratio_
  // steps. The work clock must not let a step advance more than that, so the
  // batch limits computed in board ticks stay conservative.
  static constexpr std::uint64_t kMinWorkClockStepsPerSecond = cosmic_pc::PcMachine::kVirtualCyclesPerSecond;
  static constexpr std::uint64_t kMaxWorkClockStepsPerSecond = 1'000'000'000ULL;
  // Surplus credit kept between samples, so that a burst of batched work can
  // pay for the slower instructions around it.
  static constexpr std::uint64_t kWorkClockBankNs = 10'000'000;
  // Host time a runnable processor may spend without retiring anything
  // before that time is treated as idle time. Covers states that are not
  // HLT but cannot retire (for example a pending x87 FERR wait).
  static constexpr std::uint64_t kWorkClockStallNs = 50'000'000;
  void enable_work_clock(std::uint64_t guest_steps_per_second) {
    if (guest_steps_per_second &&
        (guest_steps_per_second < kMinWorkClockStepsPerSecond ||
         guest_steps_per_second > kMaxWorkClockStepsPerSecond))
      throw std::invalid_argument("Work clock rate outside 3'579'545..1'000'000'000 guest steps per second");
    sync_active_clock();
    work_clock_steps_per_second_ = guest_steps_per_second;
    work_clock_steps_sample_ = total_processor_steps();
    work_clock_credit_ns_ = work_clock_credit_remainder_ = work_clock_stalled_ns_ = 0;
  }
  std::uint64_t work_clock_steps_per_second() const noexcept { return work_clock_steps_per_second_; }
  // Keep the metadata of all translated-block caches under this many bytes
  // by dropping the caches of the processors that used theirs least. Zero
  // disables the governor. A dropped cache refills on demand.
  void set_jit_cache_budget(std::uint64_t bytes, std::uint64_t check_steps = kJitCacheCheckSteps) noexcept {
    jit_cache_budget_bytes_ = bytes;
    jit_cache_check_interval_ = check_steps ? check_steps : kJitCacheCheckSteps;
  }
  std::uint64_t jit_cache_budget() const noexcept { return jit_cache_budget_bytes_; }
  const JitCacheGovernorStats& jit_cache_governor_stats() const noexcept { return jit_cache_stats_; }
  static constexpr std::uint64_t kJitCacheCheckSteps = 32'000'000;
  // Only from run(), before any processor is dispatched: no block is executing
  // and no worker holds a pointer into a cache.
  void govern_jit_caches() noexcept {
    if (!jit_cache_budget_bytes_) return;
    const auto steps = total_processor_steps();
    if (steps >= jit_cache_check_steps_ && steps - jit_cache_check_steps_ < jit_cache_check_interval_) return;
    jit_cache_check_steps_ = steps;
    ++jit_cache_stats_.checks;
    std::array<JitCacheSample, kJitCacheProcessors> caches{};
    std::uint64_t total = 0;
    for (unsigned id = 0; id < processor_count_; ++id) {
      const auto& cpu = *apics_[id].cpu;
      const auto translated = cpu.ether_arm64_stats().steps;
      // A processor reset restarts its counter.
      const auto recent = translated >= jit_cache_activity_[id] ? translated - jit_cache_activity_[id] : translated;
      jit_cache_activity_[id] = translated;
      // Profiling storage must not change when the existing cache policy evicts a block.
      caches[id] = {cpu.ether_arm64_governor_bytes(), recent};
      total += caches[id].bytes;
    }
    std::array<bool, kJitCacheProcessors> aged{};
    if (total > jit_cache_budget_bytes_) {
      ++jit_cache_stats_.over_budget_checks;
      // Keep every processor's hot blocks: first drop, largest caches first,
      // the blocks a processor has not used since the previous check, down to
      // three quarters of the budget. Busy processors usually hold most of the
      // metadata, so dropping idle processors' whole caches alone cannot get
      // under budget and only makes them translate again. Whole caches go
      // (plan_jit_cache_trims, coldest processors first) only if still needed.
      const auto target = jit_cache_budget_bytes_ - jit_cache_budget_bytes_ / 4;
      std::array<unsigned, kJitCacheProcessors> largest{};
      for (unsigned id = 0; id < processor_count_; ++id) largest[id] = id;
      std::sort(largest.begin(), largest.begin() + processor_count_,
                [&](unsigned a, unsigned b) { return caches[a].bytes > caches[b].bytes; });
      for (unsigned i = 0; i < processor_count_ && total > target; ++i) {
        const auto id = largest[i];
        if (caches[id].bytes < kJitCacheMinTrimBytes) break;
        auto& cpu = *apics_[id].cpu;
        const auto bytes = cpu.trim_cold_ether_arm64_cache();
        aged[id] = true;
        ++jit_cache_stats_.cold_trims;
        jit_cache_stats_.cold_trimmed_bytes += bytes;
        const auto remaining = cpu.ether_arm64_governor_bytes();
        total -= caches[id].bytes - remaining;
        caches[id].bytes = remaining;
      }
      std::array<unsigned, kJitCacheProcessors> order{};
      const auto planned = plan_jit_cache_trims(caches, processor_count_, jit_cache_budget_bytes_, order);
      for (unsigned i = 0; i < planned; ++i) {
        if (const auto bytes = apics_[order[i]].cpu->trim_ether_arm64_cache()) {
          ++jit_cache_stats_.trims;
          jit_cache_stats_.trimmed_bytes += bytes;
        }
      }
    }
    // Every check closes one use interval on every processor.
    for (unsigned id = 0; id < processor_count_; ++id)
      if (!aged[id]) apics_[id].cpu->age_ether_arm64_cache();
  }
  const WorkClockStats& work_clock_stats() const noexcept { return work_clock_stats_; }
  std::uint64_t work_clock_credit_ns() const noexcept { return work_clock_credit_ns_; }
  unsigned work_clock_turn_steps() const noexcept { return turn_steps(kSmpQuantum); }
  // Steps of one turn while the work clock runs. A turn can delay a timer
  // edge of another processor by this many steps of guest time.
  void set_work_clock_turn_steps(unsigned steps) {
    if (steps < kSmpQuantum || steps > kExtendedSmpQuantum)
      throw std::invalid_argument("Work clock turn outside 32 to 4096 steps");
    work_clock_turn_steps_ = steps;
  }
  bool clock_pacing_enabled() const noexcept { return clock_pacing_enabled_; }
  std::uint64_t watchdog_preventions() const noexcept { return watchdog_preventions_; }
  std::uint64_t watchdog_excluded_ns() const noexcept { return watchdog_excluded_ns_; }
  std::uint64_t clock_timeout_deliveries() const noexcept { return clock_timeout_deliveries_; }
  std::uint64_t processor_steps(unsigned id) const noexcept {
    return apics_[id].cpu->instructions + retired_before_init_[id];
  }
  const BusWaitStats& processor_bus_wait(unsigned id) const noexcept { return bus_wait_[id]; }
  RamViewStats processor_ram_views(unsigned id) const noexcept {
    auto result = ram_views_before_init_[id];
    const auto& cpu = apics_[id].cpu->ether_arm64_stats();
    result.add({cpu.off_bus_ram_blocks, cpu.off_bus_ram_steps, cpu.ram_view_conflicts});
    return result;
  }
  const cosmic_pc::retirement::BlockTotals& translated_families_before_init() const noexcept { return translated_families_before_init_; }
  std::uint64_t processor_ether_arm64_steps(unsigned id) const noexcept {
    return apics_[id].cpu->ether_arm64_stats().steps + ether_steps_before_init_[id];
  }
  std::uint64_t processor_state_vector_steps(unsigned id) const noexcept {
    const auto& cpu = *apics_[id].cpu;
    return cpu.ether_arm64_stats().state_vector_steps + cpu.state_vector_interpreter_stats().projected_steps +
        state_vector_steps_before_init_[id];
  }
  std::uint64_t processor_state_vector_interpreter_steps(unsigned id) const noexcept {
    return apics_[id].cpu->state_vector_interpreter_stats().steps + interpreter_before_init_[id].steps;
  }
  struct CpuExecutionTotals {
    std::uint64_t guest_steps = 0, ether_steps = 0, projected_steps = 0;
    std::uint64_t state_vector_interpreter_steps = 0;
    std::uint64_t interpreter_blocks = 0, interpreter_decoded_steps = 0, interpreter_projected_steps = 0;
    std::uint64_t interpreter_bitwise_steps = 0;
    unsigned interpreter_largest_decoded_batch_steps = 0;
    unsigned processors_with_projected_steps = 0;
    RamViewStats ram_views;
    std::uint64_t bus_samples = 0, bus_contended = 0, bus_wait_ns = 0;
  };
  CpuExecutionTotals cpu_execution_totals() const noexcept {
    CpuExecutionTotals totals;
    for (unsigned id = 0; id < processor_count_; ++id) {
      totals.ram_views.add(processor_ram_views(id));
      const auto& wait = bus_wait_[id];
      totals.bus_samples += wait.samples;
      totals.bus_contended += wait.contended;
      totals.bus_wait_ns += wait.wait_ns;
      const auto projected = processor_state_vector_steps(id);
      totals.guest_steps += processor_steps(id);
      totals.ether_steps += processor_ether_arm64_steps(id);
      totals.projected_steps += projected;
      totals.state_vector_interpreter_steps += processor_state_vector_interpreter_steps(id);
      auto interpreted = interpreter_before_init_[id];
      interpreted.add(apics_[id].cpu->state_vector_interpreter_stats());
      totals.interpreter_blocks += interpreted.blocks;
      totals.interpreter_decoded_steps += interpreted.decoded_steps;
      totals.interpreter_projected_steps += interpreted.projected_steps;
      totals.interpreter_bitwise_steps += interpreted.bitwise_projected_steps;
      totals.interpreter_largest_decoded_batch_steps = std::max(totals.interpreter_largest_decoded_batch_steps,
                                                               interpreted.largest_decoded_batch_steps);
      totals.processors_with_projected_steps += projected != 0;
    }
    return totals;
  }
  std::uint64_t total_processor_steps() const noexcept {
    std::uint64_t steps = 0;
    for (unsigned id = 0; id < startup_extent_; ++id) steps += processor_steps(id);
    return steps;
  }
  // DMA still runs between grants and uses the controller's original
  // 4-command / 1 MiB bound, CQ ownership and MSI-X delivery sequence.
  void measure_linux_io() noexcept { measure_linux_io_ = true; }
  std::uint64_t nvme_service_ns() const noexcept { return nvme_service_ns_; }
  std::uint64_t nvme_service_peak_ns() const noexcept { return nvme_service_peak_ns_; }
  std::uint64_t expired_bus_waits() const noexcept { return expired_bus_waits_.load(std::memory_order_relaxed); }
  void service_laplace_io() {
    if (!installer_nvme_->has_pending_io()) return;
    const auto start = measure_linux_io_ ? Clock::now() : Clock::time_point{};
    const auto done = installer_nvme_->service_pending_io();
    if (measure_linux_io_) {
      const std::uint64_t ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
      nvme_service_ns_ += ns;
      nvme_service_peak_ns_ = std::max(nvme_service_peak_ns_, ns);
    }
    if (pc_.cpu.directing() && (done || installer_nvme_->has_pending_io()))
      pc_.cpu.laplace_io_result(done, installer_nvme_->has_pending_io());
  }
  unsigned laplace_io_window(unsigned budget, unsigned cpus) {
    return installer_nvme_ && installer_nvme_->has_pending_io()
        ? pc_.cpu.laplace_io_limit(budget, cpus) : budget;
  }
  void run(unsigned budget, cosmic_pc::PcMachine::RunClock::time_point deadline=
           cosmic_pc::PcMachine::RunClock::time_point::max(), bool coordinator_shared_bus = false) {
    // Firmware input pauses the whole VM even if a secondary CPU is first
    // in the ready rotation.
    if (!pc_.guest_execution_available()) return;
    govern_jit_caches();
    struct DeviceMediaCommit {
      cosmic_pc::PcMachine& pc;
      ~DeviceMediaCommit() { pc.commit_deferred_media_references(); }
    } media_commit{pc_};
    const ActiveClockRun elapsed(*this);
    using Clock=cosmic_pc::PcMachine::RunClock;
    const bool timed=deadline!=Clock::time_point::max();
    if(!timed)budget=std::min(budget,cosmic_pc::PcMachine::kDefaultRunSteps);
    if (guest_supervisor_.handoff_step) ++guest_supervisor_.run_calls;
    refresh_parked_processors();
    if (!secondary_can_run() && wake_pending_.none()) {
      supervisor_regular_grant_due_ = false;
      if (budget && (!timed || Clock::now() < deadline) && installer_nvme_)
        service_laplace_io();
      run_bsp(laplace_io_window(budget, 1), deadline);
      if (budget && !faulted_processor_ && !powered_off_ && pc_.guest_execution_available() &&
          (!timed || Clock::now() < deadline) && installer_nvme_)
        service_laplace_io();
      refresh_parked_processor(0);
      poll_parked_processors();
      return;
    }
    // The budget counts work across the whole VM. Small calls keep a rotating
    // position so that every runnable processor gets a turn.
    bool register_peer = false;
    while (budget && !faulted_processor_ && !powered_off_ && pc_.guest_execution_available()) {
      if(timed&&Clock::now()>=deadline)return;
      // Worker grants have ended. Transfer a small DMA slice and post its CQs
      // without holding the workers' shared bus or extending a doorbell store.
      if (installer_nvme_) service_laplace_io();
      refresh_parked_processors();
      poll_parked_processors();
      // A wake survives a short run() or an exhausted host deadline. Service
      // it before starting another long worker grant, including with one lane.
      for (unsigned id = 0; id < processor_count_; ++id) {
        if (!wake_pending_[id]) continue;
        if (!budget || (timed && Clock::now() >= deadline)) return;
        if (!needs_service(apics_[id])) { wake_pending_.reset(id); continue; }
        parked_processors_.reset(id);
        parked_irq_processors_.reset(id);
        const auto before = processor_steps(id);
        // A run(1) can enter an IRQ and stop before its handler completes.
        // Carry the rest of the bounded wake grant into the next run.
        auto& wake_budget = wake_budget_[id];
        const auto grant = std::min(budget, wake_budget);
        if (id) run_secondary(id, grant, deadline);
        else run_bsp(grant, deadline);
        refresh_parked_processor(id);
        const auto retired = static_cast<unsigned>(processor_steps(id) - before);
        if (retired) {
          budget -= retired;
          wake_budget -= retired;
          if (!wake_budget || parked_processors_[id]) wake_pending_.reset(id);
        } else if (apics_[id].cpu->halted || !needs_service(apics_[id])) {
          wake_pending_.reset(id);
        } else return;
        if (faulted_processor_ || !pc_.guest_execution_available() || powered_off_) return;
      }
      if (!budget) return;
      std::array<unsigned, kMaxProcessors> runnable{};
      unsigned count = 0;
      bool sleeping = parked_irq_processors_.any();
      if (!active_clock_running_ || !(pc_.cpu.halted || causal_park_[0].active)) runnable[count++] = 0;
      sync_active_clock();
      for (unsigned id = 1; id < startup_extent_; ++id) {
        auto& apic = apics_[id];
        if (!needs_service(apic)) continue;
        if (apic.cpu->halted && !apic.init_pending && !apic.startup_vector) {
          update_secondary_timer(apic);
          if (!deliverable_nmi(apic) && !deliverable_lapic_vector(apic)) { sleeping = true; continue; }
        }
        // Waiting on a cause: poll_parked_processors() makes it runnable again.
        if (causal_park_[id].active) { sleeping = true; continue; }
        runnable[count++] = id;
      }
      // Firmware time advances through BSP steps, retaining its old polling
      // policy. Active time lets sleeping CPUs return their entire shares;
      // threaded dispatches sample their events inside the worker grant.
      if (!count) {
        const auto grant = std::min(budget, kSmpQuantum);
        const auto before = pc_.cpu.instructions;
        run_bsp(grant, deadline);
        refresh_parked_processor(0);
        poll_parked_processors();
        const auto retired = static_cast<unsigned>(pc_.cpu.instructions - before);
        budget -= wake_pending_.any() ? retired : grant;
        continue;
      }
      auto dispatch_budget = laplace_io_window(sleeping && !active_clock_running_
          ? std::min(budget, count * kSmpQuantum) : budget, count);
      // Retire the urgent CPU through the normal IRQ path before granting a
      // block to its peers. Follow each priority grant with regular work so a
      // stream of IRQs cannot starve the rest of the guest, even across run(1).
      if (const auto urgent = supervisor_irq_target(runnable, count)) {
        supervisor_regular_grant_due_ = true;
        const auto before = processor_steps(*urgent);
        const auto grant = std::min(dispatch_budget, kSmpQuantum);
        if (*urgent) run_secondary(*urgent, grant, deadline);
        else run_bsp(grant, deadline);
        const auto retired = static_cast<unsigned>(processor_steps(*urgent) - before);
        budget -= retired;
        ++guest_supervisor_.priority_grants;
        guest_supervisor_.priority_steps += retired;
        continue; // An interrupt handler can change which CPUs are ready.
      }
      supervisor_regular_grant_due_ = false;
      if (count == 2 && runnable[0] == 0 && !sleeping) {
        const auto id = runnable[1];
        if (active_clock_running_ && pc_.boot_acceleration_enabled() && apics_[id].startup_vector &&
            dispatch_budget >= 2 * kSmpQuantum && pc_.guest_execution_available()) {
          // A SIPI starts in 16-bit firmware. Service its first bounded slice
          // here before waking workers for two running instruction streams.
          const auto grant = std::min(dispatch_budget / 2, 128U);
          const auto before = total_processor_steps();
          register_peer = false;
          run_bsp(grant, deadline);
          if (!pc_.guest_execution_available() || powered_off_) return;
          run_secondary(id, grant, deadline);
          const auto retired = unsigned(total_processor_steps() - before);
          if (retired) { budget -= retired; continue; }
        }
        if (const auto retired = run_paired_loop(runnable[1], dispatch_budget, deadline, register_peer)) {
          budget -= retired;
          continue;
        }
      }
      // Preserve the validated single-AP loop path when the parked BSP cannot
      // accept interrupts. A checked non-I/O loop cannot send a startup IPI.
      if (count == 1 && runnable[0] != 0 && !sleeping) {
        if (const auto retired = run_paired_loop(runnable[0], dispatch_budget, deadline, register_peer)) {
          budget -= retired;
          continue;
        }
      }
      register_peer = false;
      if (count == 1) {
        if (threaded_smp_enabled_ && pc_.boot_acceleration_enabled() && cosmic_pc::Cpu::ether_arm64_host()) {
          ++parallel_resident_ram_.attempts;
          ++parallel_resident_ram_.fewer_than_two_ready;
        }
        const auto id = runnable[0];
        const bool short_grant = parked_needs_short_grant();
        if (id && short_grant) {
          const cosmic_pc::MemoryFabric::ExclusiveRamReads exclusive(pc_.cpu.memory);
          if (const auto steps = run_bounded_loop_with_sleeping_peers(apics_[id], dispatch_budget, deadline)) {
            record_infinite_core_worker(id, 0);
            budget -= steps;
            continue;
          }
          if (wake_pending_.any()) continue;
        }
        const auto grant = short_grant ? std::min(dispatch_budget, turn_steps(kSmpQuantum)) : dispatch_budget;
        const auto before = processor_steps(id);
        if (id) run_secondary(id, grant, deadline, nullptr, nullptr, 0, short_grant);
        else run_bsp(grant, deadline);
        refresh_parked_processor(id);
        poll_parked_processors();
        const auto retired = static_cast<unsigned>(processor_steps(id) - before);
        budget -= wake_pending_.any() ? retired : grant;
        if (!sleeping && !parked_processors_.any()) return;
        continue;
      }
      const auto joint_share = std::min(dispatch_budget / count, kExtendedSmpQuantum);
      if (const auto completed = run_joint_law(runnable, count, dispatch_budget, deadline)) {
        budget -= completed;
        if (!count || wake_pending_.any() || powered_off_ || faulted_processor_ ||
            !pc_.guest_execution_available()) continue;
        if (timed && Clock::now() >= deadline) return;
        dispatch_budget = std::min(dispatch_budget - completed, joint_share * count);
        if (count == 1) {
          const auto id = runnable[0];
          const auto before = processor_steps(id);
          if (id) run_secondary(id, dispatch_budget, deadline);
          else run_bsp(dispatch_budget, deadline);
          const auto retired = unsigned(processor_steps(id) - before);
          budget -= std::min(budget, retired);
          refresh_parked_processor(id);
          poll_parked_processors();
          if (!retired && wake_pending_.none()) return;
          continue;
        }
      }
      if (const auto completed = run_parallel_ether_loops(runnable, count, dispatch_budget, deadline)) {
        budget -= completed;
        continue;
      }
      if (const auto completed = run_parallel_ether_loops(runnable, count, dispatch_budget, deadline, true)) {
        budget -= completed;
        continue;
      }
      // Keep peers that just yielded PAUSE on the coordinator instead of
      // waking workers to repeat a shared-memory wait. Thermal policy can
      // also request this path. Independent loops above still use workers.
      const bool pause_coordinator = peers_yielded_pause(runnable, count);
      // The independent register / RAM jobs above ALWAYS get first refusal.
      // If generic workers keep holding one shared lock for their whole job,
      // do the next bus turns here. Probe again after bounded, fair rounds.
      // Sample counters only before dispatch and after the pool has joined.
      const bool defer_bus_workers = adaptive_bus_ && !session_selects_bus_ && bus_retry_rounds_ && threaded_smp_enabled_;
      if (defer_bus_workers) {
        --bus_retry_rounds_;
        ++threaded_smp_stats_.bus_backoff_rounds;
      }
      if (!coordinator_shared_bus && !pause_coordinator && !defer_bus_workers) {
        const auto private_steps = [&] {
          std::uint64_t total=0;
          for (unsigned i=0;i<count;++i) {
            const auto& stats=apics_[runnable[i]].cpu->ether_arm64_stats();
            total+=stats.off_bus_register_steps+stats.off_bus_ram_steps+apics_[runnable[i]].cpu->private_law_steps();
          }
          return total;
        };
        const auto before=adaptive_bus_ ? private_steps() : 0;
        if (const auto scheduled = run_threaded_smp(runnable, count, dispatch_budget, deadline)) {
          if (adaptive_bus_) {
            const auto after=private_steps();
            if (after>before) threaded_smp_stats_.worker_private_steps+=after-before;
            // Occasional private instructions alone cannot pay for a whole
            // worker wave. Keep probing if less than one quarter ran privately.
            probe_bus_=!session_selects_bus_ && (after<before || (after-before)*4 < scheduled);
            if (after<before || !probe_bus_) {
              bus_only_streak_=0;
            } else if (++bus_only_streak_>=2) {
              bus_only_streak_=0;
              bus_retry_rounds_=64;
              ++threaded_smp_stats_.bus_backoffs;
            }
          }
          // A page-fill burst can pass its processor's share of the dispatch.
          budget -= std::min(budget, scheduled);
          continue;
        }
      }
      if (wake_pending_.any()) continue;
      const bool pause_aware_coordinator = threaded_smp_enabled_ &&
          (coordinator_shared_bus || pause_coordinator || defer_bus_workers);
      if (pause_aware_coordinator) ++threaded_smp_stats_.coordinator_shared_bus_rounds;
      const auto quantum = parked_needs_short_grant() ? turn_steps(kSmpQuantum) :
          pause_coordinator ? kTimedSmpGrant : turn_steps(smp_quantum(runnable, count));
      const auto chunk = std::min(dispatch_budget, count * quantum);
      // Each worker's share stays reserved, even when a peer zeroes RAM.
      const auto spare=adaptive_bus_ && active_clock_running_ && pause_aware_coordinator &&
                       zero_fill_region_ ? dispatch_budget-chunk : 0U;
      unsigned fill_credit=spare;
      const auto first_ready = std::lower_bound(runnable.begin(), runnable.begin() + count, next_serial_cpu_);
      const auto start = static_cast<unsigned>(first_ready - runnable.begin()) % count;
      const auto extra = chunk % count;
      const auto before = total_processor_steps();
      bool parked_during_round = false;
      bool paused_during_round = false;
      unsigned independent=0;
      bool aligned=false;
      const auto grants = std::min(chunk, count);
      unsigned i = 0;
      for (; i < grants; ++i) {
        if (timed && Clock::now() >= deadline) return;
        poll_parked_processors();
        if (wake_pending_.any()) break;
        const auto slot = (start + i) % count;
        const auto id = runnable[slot];
        const auto share=chunk/count+(i<extra);
        const auto work=defer_bus_workers ? apics_[id].cpu->laplace_boundary(share) : share;
        if(work<share) {aligned=true;++aligned_turns_;}
        const auto private_before=defer_bus_workers ? apics_[id].cpu->circuit_steps(false) : 0;
        next_serial_cpu_ = runnable[(slot + 1) % count];
        bool paused = false;
        if (id) run_secondary(id, work, deadline, nullptr, pause_aware_coordinator ? &paused : nullptr,
                              0,false,fill_credit ? &fill_credit : nullptr);
        else run_bsp(work, deadline, pause_aware_coordinator ? &paused : nullptr);
        if(defer_bus_workers && work>=kSmpQuantum &&
           apics_[id].cpu->circuit_steps(false)-private_before>=work/2) ++independent;
        if (pause_aware_coordinator) {
          paused_at_steps_[id] = paused ? processor_steps(id) : 0;
          paused_during_round |= paused;
          threaded_smp_stats_.pause_yields += paused;
          if (paused) consider_causal_wait(id);
          else causal_park_[id].candidate.reset();
        }
        parked_during_round |= refresh_parked_processor(id);
        poll_parked_processors();
        if (faulted_processor_ || !pc_.guest_execution_available() || powered_off_) return;
        if (wake_pending_.any()) break;
      }
      // A burst of shared operations may have ended. Two distinct CPUs
      // now have independent register work, so try the pool again early.
      if(independent>=2 && bus_retry_rounds_ && !coordinator_shared_bus) {
        bus_retry_rounds_=0;
        probe_bus_=false;
        ++private_retries_;
      }
      if (i == grants) next_serial_cpu_ = runnable[(start + extra) % count];
      budget -= aligned || wake_pending_.any() || parked_during_round || paused_during_round
          ? static_cast<unsigned>(total_processor_steps() - before) : chunk+(spare-fill_credit);
    }
  }
  // Deterministic single guest-cycle advance; no host sleeper or background
  // worker. PC's canonical run loop calls this once per guest step.
  void advance_one(){poll();}
  void enable_cooperative_nvme_io() noexcept {
    if (installer_nvme_) installer_nvme_->enable_cooperative_io();
  }
  void enable_ps2_keyboard(){keyboard_.emplace();install_firmware_input();}
  void install_firmware_input() {
    const auto [device_base,device_bytes]=pc_.device_memory();
    AcpiC06::install(pc_.cpu,ide_present(),gpu_ || installer_nvme_ || qssd_ahci_ || installer_usb3_ || nic_ || snd_ || bal_ || rgpu_,
        bool(keyboard_),bool(tpm_crb_),tpm_crb_ && tpm_log_ ? tpm_log_() : AcpiC06::TpmLog{},reset_reason_,bool(kd_serial_),
        kd_serial_ && kd_serial_->interrupts(),pc_details_,device_base,device_bytes);
  }
  const TpmCrb* attached_tpm_crb() const noexcept { return tpm_crb_.get(); }
  void pointer(int dx,int dy,unsigned buttons,bool buffered=false) {
    if(keyboard_)mouse_.input(dx,dy,buttons,buffered);
  }
  bool guest_uses_ps2_scancodes()const noexcept {
    return keyboard_&&keyboard_->guest_uses_scancodes();
  }
  bool inject_ps2_key(unsigned code,bool pressed){
    return keyboard_&&keyboard_->inject(code,pressed);
  }
  AtaC07* attached_ata(){return ata_.get();}
  LaplaceDma::Stats laplace_dma_stats() const noexcept {
    return joint_dma_?joint_dma_->stats():LaplaceDma::Stats{};
  }
  const GuestGpuC08* attached_gpu() const noexcept {return gpu_.get();}
  puente::ReverseGpu<cosmic_pc::MemoryFabric>* attached_reverse_gpu() noexcept {return rgpu_.get();}
  GuestGpuC08* attached_gpu() noexcept {return gpu_.get();}
  void set_gpu_cache_enabled(bool enabled) noexcept {
    if (gpu_) gpu_->set_vram_cache_enabled(enabled);
  }
  const AtaC07* attached_ata()const{return ata_.get();}
  const AtaC07* attached_data_ata()const{return data_ata_.get();}
  const AtapiCdrom* attached_atapi()const{return optical_.get();}
  const QssdNvme* attached_installer_nvme() const {return qssd_nvme_ ? nullptr : installer_nvme_.get();}
  void set_storage_trace(PrimeStorageTrace trace) {
    storage_trace_=trace;
    if(qssd_ahci_)qssd_ahci_->set_storage_trace(trace);
    if(installer_nvme_)installer_nvme_->set_storage_trace(trace);
    if(installer_usb3_)installer_usb3_->set_storage_trace(std::move(trace));
  }
  void set_cpuid_trace(const std::function<void(const cosmic_pc::Cpu::CpuidTrace&)>& trace) {
    for (unsigned id = 0; id < processor_count_; ++id) apics_[id].cpu->cpuid_trace_hook = trace;
  }
  // One observer for every processor, told which one called it. See
  // Cpu::user_entry_hook. Both calls only between run() calls, after every
  // worker has joined.
  void set_user_entry_observer(std::function<void(const cosmic_pc::Cpu&, unsigned)> observer) {
    for (unsigned id = 0; id < processor_count_; ++id) {
      if (observer)
        apics_[id].cpu->user_entry_hook = [observer, id](const cosmic_pc::Cpu& cpu) { observer(cpu, id); };
      else
        apics_[id].cpu->user_entry_hook = nullptr;
    }
  }
  void watch_user_entry(std::uint64_t rip) noexcept {
    for (unsigned id = 0; id < processor_count_; ++id) apics_[id].cpu->user_entry_watch_rip = rip;
  }
  // The same for a status a system call returns (Cpu::user_status_hook).
  void set_user_status_observer(std::function<void(const cosmic_pc::Cpu&, unsigned)> observer) {
    for (unsigned id = 0; id < processor_count_; ++id) {
      if (observer)
        apics_[id].cpu->user_status_hook = [observer, id](const cosmic_pc::Cpu& cpu) { observer(cpu, id); };
      else
        apics_[id].cpu->user_status_hook = nullptr;
    }
  }
  void watch_user_status(std::uint32_t status) noexcept {
    for (unsigned id = 0; id < processor_count_; ++id) apics_[id].cpu->user_status_watch = status;
  }

  void finish_storage_trace() noexcept {
    if(installer_usb3_)installer_usb3_->finish_storage_trace();
  }
  const QssdAhci* attached_qssd_ahci() const { return qssd_ahci_.get(); }
  const QssdNvme* attached_qssd_nvme() const {return qssd_nvme_ ? installer_nvme_.get() : nullptr;}
  const QssdUsb3Installer* attached_installer_usb3() const {return installer_usb3_.get();}
  // virtio-net (PCI 00:07) with a user-mode NAT: 10.0.2.15 behind 10.0.2.2.
  // Its frames, sockets and interrupts move only in service_network(), which
  // the owner calls between engine windows.
  // The Terminal-X profile executes all vCPUs on the owner thread.
  void enable_laplace_stream(){
    if (laplace_stream_ || laplace_cycle_mode_!=cosmic_pc::Cpu::LaplaceCycleMode::Act) return;
    laplace_stream_=std::make_unique<LaplaceStream>();
    for(unsigned i=0;i<processor_count_;++i)
      apics_[i].cpu->laplace_request=[this](cosmic_pc::Cpu& c,std::uint32_t op){
        std::lock_guard<std::mutex> guard(laplace_stream_lock_);
        return laplace_stream_->request(c,op);
      };
  }
  void write_laplace_transfer_stats(std::ostream& out) const {
    std::uint64_t bytes=0,blocks=0;
    for(unsigned i=0;i<processor_count_;++i){
      bytes+=apics_[i].cpu->laplace_periodic_bytes;
      blocks+=apics_[i].cpu->laplace_periodic_blocks;
    }
    out << ",\"laplace_periodic\":{\"blocks\":" << blocks << ",\"bytes\":" << bytes << '}';
    if (laplace_stream_) {
      std::lock_guard<std::mutex> guard(laplace_stream_lock_);
      laplace_stream_->diagnostic(out);
    }
  }
  void enable_network(std::unique_ptr<UserNet> net){
    if(nic_) return;
    const auto read=[this](std::uint64_t address,std::uint8_t* dest,std::size_t bytes){
      if(!installer_dma_ram(address,bytes)) return false;
      pc_.cpu.memory.read_block(address,dest,bytes);
      return true;
    };
    const auto write=[this](std::uint64_t address,const std::uint8_t* source,std::size_t bytes){
      if(!installer_dma_ram(address,bytes)) return false;
      pc_.cpu.memory.write_block(address,source,bytes);
      return true;
    };
    nic_=std::make_unique<VirtioNet>(read,write,
        [this](std::uint64_t address,std::uint16_t data){return signal_pci_msi(address,data);},std::move(net));
    pc_.reserve_pci_mmio(true);
    install_firmware_input();
  }
  void service_network(){ if(nic_) nic_->service(); if(snd_) snd_->service(); if(bal_) bal_->service(); if(rgpu_) rgpu_->pulse(); }
  // virtio-balloon (PCI 00:09) con informe de páginas libres: los bloques que
  // Linux ya no usa vuelven a la regla del campo de la QRAM (cero implícito,
  // sin bytes en el teléfono). Atendido con la red, entre ventanas.
  void enable_free_page_reporting(){
    if(bal_) return;
    const auto read=[this](std::uint64_t address,std::uint8_t* dest,std::size_t bytes){
      if(!installer_dma_ram(address,bytes)) return false;
      pc_.cpu.memory.read_block(address,dest,bytes);
      return true;
    };
    const auto write=[this](std::uint64_t address,const std::uint8_t* source,std::size_t bytes){
      if(!installer_dma_ram(address,bytes)) return false;
      pc_.cpu.memory.write_block(address,source,bytes);
      return true;
    };
    const auto release=[this](std::uint64_t address,std::uint64_t bytes)->std::uint64_t{
      constexpr std::uint64_t page=4096;
      const auto first=(address+page-1)&~(page-1), end=(address+bytes)&~(page-1);
      if(end<=first||!installer_dma_ram(first,std::size_t(end-first))) return 0;
      auto& memory=pc_.cpu.memory;
      const auto before=memory.allocated_pages();
      memory.fill(first,0,std::size_t(end-first));
      const auto after=memory.allocated_pages();
      return before>after?before-after:0;
    };
    bal_=std::make_unique<VirtioBalloon>(read,write,
        [this](std::uint64_t address,std::uint16_t data){return signal_pci_msi(address,data);},release);
    pc_.reserve_pci_mmio(true);
    install_firmware_input();
  }
  const VirtioBalloon* attached_balloon() const {return bal_.get();}
  const VirtioNet* attached_nic() const {return nic_.get();}
  // The Android terminal's size, for the guest to read on UDP 10.0.2.2:5.
  void set_terminal_size(unsigned columns,unsigned rows){ if(nic_) nic_->net().set_terminal_size(columns,rows); }
  // virtio-snd (PCI 00:08): one output stream into `ring`, which the host
  // player empties at the speaker's pace. Serviced with the network.
  void enable_sound(std::shared_ptr<AudioRing> ring){
    if(snd_) return;
    const auto read=[this](std::uint64_t address,std::uint8_t* dest,std::size_t bytes){
      if(!installer_dma_ram(address,bytes)) return false;
      pc_.cpu.memory.read_block(address,dest,bytes);
      return true;
    };
    const auto write=[this](std::uint64_t address,const std::uint8_t* source,std::size_t bytes){
      if(!installer_dma_ram(address,bytes)) return false;
      pc_.cpu.memory.write_block(address,source,bytes);
      return true;
    };
    snd_=std::make_unique<VirtioSound>(read,write,
        [this](std::uint64_t address,std::uint16_t data){return signal_pci_msi(address,data);},std::move(ring));
    pc_.reserve_pci_mmio(true);
    install_firmware_input();
  }
  const VirtioSound* attached_sound() const {return snd_.get();}
  bool optical_attached()const{return bool(optical_);}
};
} // namespace reverse_windows
