#pragma once

// COSMIC PC: an original, bounded x86 interpreter.
// Instruction encodings and architectural semantics follow the Intel SDM.
// Unsupported instructions and states stop with an explicit fault. The CPU
// models a subset of x86 real, protected and long modes, including CPL0/CPL3
// privilege transitions and guest x87, MMX and XMM state.
// Each step executes one instruction, or ONE element of a REP string operation,
// so an untrusted guest cannot monopolize a host thread inside a single step.
// instructions counts these bounded execution steps, not hardware retired ops.

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cmath>
#include <cfenv>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <deque>
#include <functional>
#include <iomanip>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <unordered_map>
#include <vector>
#if defined(__SSE__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 1)
#include <xmmintrin.h>
#endif
#include "memory_fabric.hpp"
#include "x86_ext80.hpp"
#include "x86_x87_transcendental.hpp"
#include "x86_wide_integer.hpp"
#include "x86_quantum_carry.hpp"
#include "x86_quantum_window.hpp"
#include "x86_ether_arm64.hpp"
#include "x86_ether_lazy_flags.hpp"
#include "x86_pe_checksum_reduce.hpp"
#include "laplace_codecs.hpp"
#include "x86_laplace_dispatch.hpp"
#include "x86_sha256_compress.hpp"
#include "x86_ci_power.hpp"
#include "x86_byte_range_scan.hpp"
#include "mundo_x/infinite_core.hpp"
#include "mundo_x/infinite_crypto_register.hpp"
#include "mundo_x/laplace/product.hpp"
#include "mundo_x/laplace/induction.hpp"
#include "mundo_x/laplace/bit_induction.hpp"
#include "mundo_x/laplace/deduction.hpp"
#include "mundo_x/laplace/column.hpp"
#include "mundo_x/laplace/convergence.hpp"
#include "mundo_x/laplace/exclusion.hpp"
#include "mundo_x/laplace/word_carry.hpp"
#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
#include "../../native/include/mundo_x/ether_virtual/space.hpp"
#endif
#include "../../native/include/mundo_x/experimental/ether_memory_block.hpp"
#include "../../native/include/mundo_x/experimental/ether_shift_loop.hpp"
#if defined(MUNDO_X_PC_ETHER_NEXT)
#include "mundo_x/experimental/ether_transform.hpp"
#endif
// Dispatch the guarded CI reduction and related word arithmetic. The
// production session enables Laplace. The joint-register reference stays
// available for comparison, and the host can disable dispatch per vCPU.
#ifndef MUNDO_X_CI_MULSUB32_HOOK
#define MUNDO_X_CI_MULSUB32_HOOK 1
#endif

namespace cosmic_pc {

enum class FaultCode {
  MemoryBounds, SegmentLimit, InvalidInstruction, UnsupportedOpcode,
  UnsupportedState, DivideError, UnsupportedPort, HostError, ProtectionFault,
  PageFault, MemoryBudget, DeviceNotAvailable, SimdFloatingPoint, X87FloatingPoint,
  StackFault, SegmentNotPresent, DebugException
};

enum class IdtSource { SoftwareInterrupt, CpuException, HardwareInterrupt };

struct IdtAttempt {
  IdtSource source = IdtSource::CpuException;
  std::uint8_t vector = 0;
  bool has_error = false;
  std::uint32_t stacked_error = 0;
  unsigned entry_bytes = 0, bytes_read = 0;
  std::optional<std::uint64_t> entry_address;
  std::uint64_t low = 0, high = 0;
  int failure_vector = -1;
  std::uint32_t failure_error = 0;
  std::uint64_t failure_address = 0;
  std::string failure;
};

struct IdtLoad {
  std::uint64_t ip, operand, base, cr3;
  std::uint16_t limit;
};

struct NearCall {
  std::uint64_t from, target, return_ip, rsp;
  std::array<std::uint64_t, 4> argument_registers;
};

struct InterruptFaultOrigin {
  static constexpr unsigned kRecentCalls = 8;
  std::uint64_t rip = 0, rsp = 0;
  std::optional<IdtLoad> last_idt_load;
  std::array<NearCall, kRecentCalls> recent_calls{};
  unsigned call_count = 0;
  std::array<std::uint8_t, 32> code{};
  std::array<std::uint8_t, 128> stack{};
  unsigned code_bytes = 0, stack_bytes = 0;
};

struct Fault {
  static constexpr unsigned kMaxIdtAttempts = 4;
  FaultCode code = FaultCode::HostError;
  std::uint16_t cs = 0;
  std::uint64_t eip = 0;
  std::uint16_t opcode = 0;
  std::vector<std::uint8_t> bytes;
  std::string reason;
  std::uint64_t linear_address = 0;
  std::uint32_t error_code = 0;
  std::array<IdtAttempt, kMaxIdtAttempts> idt_attempts{};
  unsigned idt_attempt_count = 0;
  std::optional<InterruptFaultOrigin> interrupt_origin = std::nullopt;
  std::string describe() const {
    std::ostringstream out;
    out << std::hex << std::setfill('0') << std::setw(4) << cs << ':'
        << std::setw(4) << eip << " opcode=" << std::setw(opcode > 255 ? 4 : 2)
        << opcode << " bytes=";
    for (const auto b : bytes) out << std::setw(2) << unsigned(b) << ' ';
    out << "(" << reason << ')';
    if (code == FaultCode::PageFault) out << " linear=" << linear_address << " error=" << error_code;
    return out.str();
  }
};

enum class StepResult { Executed, Halted, Faulted, WaitingForX87 };

// One x86 package, with contiguous xAPIC IDs and one or two threads per core.
struct CpuTopology {
  static constexpr unsigned kMaxLogical = 16;
  unsigned cores = 1;
  unsigned threads_per_core = 1;

  bool valid() const noexcept {
    return (threads_per_core == 1 || threads_per_core == 2) &&
           cores && cores <= kMaxLogical / threads_per_core;
  }
  unsigned logical_processors() const noexcept { return cores * threads_per_core; }
  static unsigned id_shift(unsigned count) noexcept {
    unsigned width = 0;
    for (unsigned encoded = count ? count - 1 : 0; encoded; encoded >>= 1) ++width;
    return width;
  }
};

class Cpu {
  friend struct IsolatedPowerTransition;
#ifdef MUNDO_X_LAPLACE_HOST_TEST
  friend struct LaplaceHostTest;
#endif
 private:
  std::unique_ptr<MemoryFabric> owned_memory_;

 public:
  static constexpr std::uint64_t kLocalApicAddress = 0xfee00000ULL;
  enum Register : unsigned { EAX, ECX, EDX, EBX, ESP, EBP, ESI, EDI, R8, R9, R10, R11, R12, R13, R14, R15 };
  enum Segment : unsigned { ES, CS, SS, DS, FS, GS };
  static constexpr std::uint32_t CF = 0x0001, PF = 0x0004, AF = 0x0010,
      ZF = 0x0040, SF = 0x0080, TF = 0x0100, IF = 0x0200, DF = 0x0400,
      OF = 0x0800;
  struct DescriptorTable { std::uint16_t limit; std::uint64_t base; };
  // LDTR/TR have visible selectors AND hidden descriptor caches. The
  // emulator does not claim hardware task switching or a full TSS engine.
  struct SystemRegister {
    std::uint16_t selector = 0;
    std::uint64_t base = 0;
    std::uint32_t limit = 0;
    bool valid = false;
    bool tss16 = false;
  };
  struct SegmentCache {
    std::uint64_t base = 0;
    std::uint32_t limit = 0xffff;
    std::uint16_t selector = 0;
    bool valid = true, code = false, writable = true, readable = true,
         big = false, long_code = false, conforming = false;
    std::uint8_t dpl = 0;
    bool inherited_from_real_mode = false;
    bool expand_down = false;
  };

  std::array<std::uint64_t, 16> regs{};
  std::array<std::uint16_t, 6> segments{};
  std::uint64_t eip = 0x7c00, cr2 = 0, cr3 = 0, efer = 0, fs_base = 0, gs_base = 0;
  // Lazy arithmetic state is a native-scope implementation detail. Public
  // observers see materialized EFLAGS whenever execution returns to the host.
  mutable std::uint32_t eflags = 2;
  std::uint32_t cr0 = 0x10, cr4 = 0;
  // Architectural XMM/MXCSR owned by the original guest CPU.
  std::array<std::array<std::uint8_t,16>,16> xmm{};
  std::uint32_t mxcsr=0x1f80;
  static constexpr std::uint32_t kMxcsrMask=0x0000ffffU; // DAZ bit6, FTZ bit15, all status/masks
#if defined(MUNDO_X_PC_ETHER_NEXT)
  struct EtherNextStats {
    std::uint64_t native_instructions = 0;
    mundo_x::ether_next::Cache::Stats cache;
  };
  // An explicit host policy for a subset already implemented by the
  // interpreter. Guest-visible CPUID is independent of this optimization.
  void enable_ether_next(bool enabled = true) noexcept {
    ether_next_enabled_ = enabled;
    if (!enabled) ether_next_cache_.invalidate();
  }
  bool ether_next_enabled() const noexcept { return ether_next_enabled_; }
  static constexpr bool ether_next_native_host() noexcept {
#if defined(__aarch64__) && defined(__linux__) && \
    defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    return true;
#else
    return false;
#endif
  }
  EtherNextStats ether_next_stats() const noexcept {
    return {ether_next_native_instructions_, ether_next_cache_.stats()};
  }
#endif
  struct EtherArm64Stats {
    std::uint64_t translated = 0, hits = 0, blocks = 0, steps = 0;
    std::uint64_t protected32_steps = 0;
    std::uint64_t invalidated = 0, data_fallbacks = 0;
    std::uint64_t compiled_evictions = 0, native_compile_ns = 0;
    std::uint64_t code_version_hits = 0, code_byte_checks = 0, code_bytes_read = 0;
    std::uint64_t mapping_adoptions = 0;
    std::uint64_t off_bus_register_steps = 0;
    std::uint64_t off_bus_ram_blocks = 0, off_bus_ram_steps = 0, ram_view_conflicts = 0;
    std::uint64_t staged_ram_blocks = 0, staged_ram_steps = 0, coalesced_ram_writes = 0;
    std::uint64_t ram_add_steps = 0;
    std::uint64_t repeated_loop_dispatches = 0, repeated_loop_steps = 0, rotate_steps = 0;
    std::uint64_t variable_rotate_steps = 0;
    std::uint64_t resident_read_hits = 0, resident_read_misses = 0, ram_read_callbacks = 0;
    std::uint64_t private_loop_steps = 0;
    std::uint64_t state_vector_dispatches = 0, state_vector_steps = 0;
    std::uint64_t protected32_state_vector_steps = 0;
    std::uint64_t lazy_flag_records = 0, lazy_flag_materializations = 0;
    std::uint64_t lazy_flags_evaluated = 0, lazy_flags_overwritten = 0;
    std::uint64_t chain_dispatches = 0, chain_links = 0, chain_steps = 0, chain_guard_exits = 0;
    std::uint64_t fused_test_branches = 0, fused_compare_branches = 0;
    std::uint64_t joint_compile_groups = 0, joint_compile_blocks = 0;
    std::uint64_t joint_live_groups = 0, joint_live_steps = 0;
    std::uint64_t unsupported_block_fallbacks = 0;
    // Blocks that end before an instruction outside the translated subset.
    std::uint64_t prefix_blocks = 0, prefix_steps = 0;
    // Laplace director: lone instructions Éter can read, run by the interpreter
    // inside the dispatch (no return to the scheduler), and why a run stopped.
    std::uint64_t director_steps = 0, director_device_stops = 0, director_state_stops = 0;
    std::uint64_t director_wide_steps = 0;  // level 2: forms Éter cannot read
  };
  class EtherFlagScope {
   public:
    explicit EtherFlagScope(Cpu& cpu, bool enabled = true) noexcept : cpu_(cpu), enabled_(enabled) {
      if (enabled_) ++cpu_.ether_flag_scope_depth_;
    }
    EtherFlagScope(const EtherFlagScope&) = delete;
    EtherFlagScope& operator=(const EtherFlagScope&) = delete;
    ~EtherFlagScope() noexcept {
      if (enabled_ && cpu_.ether_flag_scope_depth_ && !--cpu_.ether_flag_scope_depth_)
        cpu_.materialize_ether_flags();
    }
   private:
    Cpu& cpu_;
    bool enabled_;
  };
  void materialize_ether_flags(std::uint32_t requested = ether_arm64::LazyFlags::kArithmetic) const noexcept {
    const auto evaluated = ether_lazy_flags_.materialize(eflags, requested);
    if (evaluated) {
      ++ether_arm64_stats_.lazy_flag_materializations;
      ether_arm64_stats_.lazy_flags_evaluated += evaluated;
    }
  }
  static constexpr bool ether_arm64_host() noexcept {
#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
    return true;
#else
    return false;
#endif
  }
  void enable_ether_arm64_blocks(bool enabled = true) {
#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
    if (enabled && !ether_arm64_cache_) {
      constexpr auto extent = ether_arm64::Cache::kLogicalBytes;
      auto space = std::make_unique<mundo_x::ether_virtual::Space>(extent);
      ether_arm64_cache_ = space->create<ether_arm64::Cache>(0, extent);
      ether_arm64_cache_->set_compose_laws(law_composer_);
      ether_arm64_space_ = std::move(space);
    }
    ether_arm64_enabled_ = enabled;
    if (ether_arm64_enabled_ || topology_.logical_processors() == 1)
      memory.enable_code_page_versions(ether_arm64_enabled_);
#else
    (void)enabled;
#endif
  }
  bool ether_arm64_blocks_enabled() const noexcept {
#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
    return ether_arm64_enabled_;
#else
    return false;
#endif
  }
  // Switch at a vCPU boundary. A fresh translation makes the callback-only
  // control run use its own dispatch sequence with no failed inline probes.
  void enable_ether_arm64_resident_reads(bool enabled = true) noexcept {
#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
    if (ether_arm64_resident_reads_ != enabled && ether_arm64_cache_) ether_arm64_cache_->clear();
    ether_arm64_resident_reads_ = enabled;
#else
    (void)enabled;
#endif
  }
  const EtherArm64Stats& ether_arm64_stats() const noexcept { return ether_arm64_stats_; }
  // Drop every translated block of this processor and give the pages of its
  // cache metadata and code arena back to the host. Guest state is untouched;
  // blocks are translated again on demand. Call at a vCPU boundary, as for
  // enable_ether_arm64_resident_reads. Returns the metadata bytes released.
  std::uint64_t trim_ether_arm64_cache() noexcept {
#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
    if (ether_arm64_cache_ && ether_arm64_cache_->allocated_sets()) {
      const auto bytes = ether_arm64_cache_->metadata_bytes() - sizeof(ether_arm64::Cache);
      ether_arm64_cache_->clear();
      ++ether_arm64_cache_trims_;
      return bytes;
    }
#endif
    return 0;
  }
  std::uint64_t ether_arm64_cache_trims() const noexcept { return ether_arm64_cache_trims_; }
  // Keep the blocks this processor used since the previous call and drop the
  // rest (see ether_arm64::Cache::trim_cold); returns the metadata released.
  // Only between dispatches, like trim_ether_arm64_cache().
  std::uint64_t trim_cold_ether_arm64_cache() noexcept {
#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
    if (ether_arm64_cache_ && ether_arm64_cache_->allocated_sets()) {
      ++ether_arm64_cache_cold_trims_;
      return ether_arm64_cache_->trim_cold();
    }
#endif
    return 0;
  }
  // Close one governor interval without dropping anything.
  void age_ether_arm64_cache() noexcept {
#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
    if (ether_arm64_cache_) ether_arm64_cache_->age();
#endif
  }
  std::uint64_t ether_arm64_cache_cold_trims() const noexcept { return ether_arm64_cache_cold_trims_; }
  std::uint64_t ether_arm64_governor_bytes() const noexcept {
#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
    if (ether_arm64_cache_) return ether_arm64_cache_->governor_bytes();
#endif
    return 0;
  }
  struct EtherVirtualStats {
    std::uint64_t logical_bytes = 0, cache_metadata_bytes = 0;
    unsigned allocated_sets = 0, translated_block_capacity = 0;
    unsigned cache_metadata_mappings = 0;
    std::uint64_t jit_arena_bytes_used = 0, jit_arena_capacity_bytes = 0, jit_arena_flushes = 0;
    std::uint64_t cache_header_bytes = 0, decoded_block_payload_bytes = 0;
    std::uint64_t decoded_block_payloads = 0;
  };
  EtherVirtualStats ether_arm64_virtual_stats() const noexcept {
#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
    if (ether_arm64_cache_) {
      const auto sets = ether_arm64_cache_->allocated_sets();
      const auto& arena = ether_arm64_cache_->code_arena();
      return {ether_arm64_cache_->logical_bytes(),
              ether_arm64_cache_->metadata_bytes(),
              sets, ether_arm64::Cache::kSets * ether_arm64::Cache::kWays,
              ether_arm64_cache_->metadata_mappings(), arena.bytes_used(), arena.capacity(), arena.flushes(),
              ether_arm64_cache_->header_bytes(), ether_arm64_cache_->decoded_payload_bytes(),
              ether_arm64_cache_->decoded_payloads()};
    }
#endif
    return {};
  }
  bool ether_arm64_block_candidate() const noexcept;
  // The block at RIP was decoded before and Éter declined it: the same
  // processor mode and code bytes decline again. Records the fallback exactly
  // as a dispatch would; the caller then skips the dispatch (and its grant).
  bool ether_arm64_known_decline(bool learned=false) noexcept;
  // yield_turn: the caller can hand this processor's turn to another one. See
  // LaplaceCycleMode::Act for when it is set.
  unsigned try_ether_arm64_block(unsigned budget, std::unique_lock<BusMutex>* bus = nullptr,
      std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::time_point::max(),
      bool* yield_turn = nullptr) {
    return govern<LaplaceGovernor::NativeBlock>(budget, [&] {
      return execute_ether_arm64_block(budget, bus, deadline, yield_turn);
    });
  }

  // Laplace, the demon of this world. A processor whose translated work comes
  // back to the same instruction with the same general registers and the same
  // arithmetic flags, having written nothing in between, is in a closed cycle.
  // Translated blocks read only RAM and change only general registers,
  // arithmetic flags, RIP and memory. From that state the processor therefore
  // retires the same cycle again, with the same number of steps, for as long
  // as the RAM it reads stays the same. Only another processor, a device or an
  // interrupt can end it.
  //   Off     dispatch exactly as without Laplace.
  //   Observe prove and count, never act.
  //   Act     on a proof made while other processors run (bus held) and the
  //           caller passed yield_turn: set it and return, like a PAUSE does.
  //           Handing a turn over is a scheduling choice; no state changes.
  //           With no bus nothing else runs and no device ticks during the
  //           call. A cycle that ran entirely inside the call, or that reads
  //           no memory at all, is then answered in closed form: the whole
  //           cycles that still fit in the grant retire at once without being
  //           executed. The caller already bounded the grant by the next
  //           device or timer event, the processor state after k cycles is
  //           the state it is in now, and the retired instruction counter
  //           advances by exactly k times the cycle.
  // The statistics are diagnostics and survive reset().
  // Configure while the owning vCPU is stopped. Reset preserves the mode.
  void enable_salto(bool enabled) noexcept { salto_enabled_=enabled; }
  void enable_quantum_x86(bool enabled) noexcept { quantum_x86_enabled_=enabled; }
  bool quantum_x86_enabled() const noexcept { return quantum_x86_enabled_; }
  const quantum_x86::Stats& quantum_x86_stats() const noexcept { return quantum_stats_; }
  enum class LaplaceCycleMode : unsigned char { Off, Observe, Act };
  struct LaplaceCycleStats {
    std::uint64_t multi_return_proofs = 0, changed_returns = 0, writes_stopped = 0;
    std::uint64_t snapshots = 0;       // states recorded at a retirement boundary
    std::uint64_t proofs = 0;          // returns to a recorded state, exactly equal
    std::uint64_t repeated_steps = 0;  // steps executed inside proven cycles
    std::uint64_t yields = 0;          // proofs answered by handing the turn over
    std::uint64_t jumps = 0;           // proofs answered in closed form
    std::uint64_t jumped_steps = 0;    // steps retired by those answers without executing them
    std::uint64_t longest_cycle = 0;   // steps in the longest proven cycle
  };
  void set_laplace_cycle_mode(LaplaceCycleMode mode) noexcept {
    if (laplace_mode_ != mode) { dispatch_.clear_hints(); forget_series(); clear_wim(); }
    laplace_mode_ = mode;
    laplace_stage_ = LaplaceStage::None;
    laplace_skip_ = laplace_progress_ = 0;
  }
  LaplaceCycleMode laplace_cycle_mode() const noexcept { return laplace_mode_; }
#include "x86_laplace_series.hpp"
  const LaplaceDispatch::Stats& laplace_dispatch_stats() const noexcept { return dispatch_.stats; }
  bool directing() const noexcept {
    return laplace_mode_ == LaplaceCycleMode::Act && laplace_director_level() >= 2;
  }
  unsigned laplace_window_limit(unsigned grant) noexcept {
    return directing() ? dispatch_.governor.window_limit(dispatch_.stats.control, grant) : grant;
  }
  void laplace_window_result(std::uint64_t target, std::uint64_t elapsed,
                             std::uint64_t retired, bool polled) noexcept {
    if (!directing()) return;
    dispatch_.governor.window_result(dispatch_.stats.control, target, elapsed, retired);
    dispatch_.stats.control.early_polls += polled;
  }
  void laplace_lane_result(unsigned steps, bool gave_way) noexcept {
    if (directing()) dispatch_.governor.lane_result(dispatch_.stats.control, steps, gave_way);
  }
  void laplace_lane_retry(bool entered) noexcept {
    ++dispatch_.stats.control.lane_retries;
    dispatch_.stats.control.lane_reentries += entered;
  }
  unsigned laplace_bus_limit(unsigned grant) noexcept {
    return directing() ? dispatch_.governor.bus_limit(dispatch_.stats.control, grant) : grant;
  }
  void laplace_io_result(unsigned commands, bool pending) noexcept {
    dispatch_.governor.io_result(dispatch_.stats.control, commands, pending);
  }
  unsigned laplace_io_limit(unsigned grant, unsigned cpus) noexcept {
    return directing() ? dispatch_.governor.io_limit(dispatch_.stats.control, grant, cpus) : grant;
  }
  bool laplace_short_counter() const noexcept {
    // Restrict the lane to the register-only form. Other counter operators
    // can write RAM and belong to the original bus path.
    return opcode_ == 0x75 && cursor_ > eip && cursor_ - eip <= 10 &&
           generic_counter_loop_batch_candidate() && !ci_mulsub32_loop_candidate() && directing();
  }
  // All these 66 0F forms already share packed_integer_result with
  // the interpreter. No immediate, memory, MMX or scalar FP form is here.
  static constexpr bool laplace_integer_extra(unsigned op) noexcept {
    return (op >= 0x60 && op <= 0x63) || (op >= 0x67 && op <= 0x6d) ||
           (op >= 0xd1 && op <= 0xd3) || op == 0xd5 || (op >= 0xd8 && op <= 0xda) ||
           (op >= 0xdc && op <= 0xde) || (op >= 0xe0 && op <= 0xe5) ||
           (op >= 0xe8 && op <= 0xea) || (op >= 0xec && op <= 0xee) ||
           (op >= 0xf1 && op <= 0xf6);
  }
  bool laplace_packed_candidate() const noexcept {
    if ((opcode_ & 0xff00U) != 0x0f00U || cursor_ != eip || ip_written_) return false;
    const unsigned op = opcode_ & 255U;
    return (op == 0x6f || op == 0x10 || op == 0x28 || op == 0xef || op == 0x74 ||
            op == 0x76 || op == 0xdb || op == 0xeb || op == 0xd7 || op == 0x11 || op == 0x29 ||
            (op >= 0x54 && op <= 0x57) || (operand_override_ && laplace_integer_extra(op))) && directing() && is_long_mode();
  }
  LaplaceDispatch::Result try_directed_batch(LaplaceDispatch::Path path, unsigned grant,
      bool counter, bool packed, bool memory_law, bool arm64, bool registers, std::unique_lock<BusMutex>* bus,
      std::chrono::steady_clock::time_point deadline, bool* yield_turn = nullptr);
  bool laplace_request_bus() noexcept {
    if (!directing()) return true;
    // A prior pending proposal that progressed through a specialized grant
    // never reached the ordinary fallback. Forget its earlier misses.
    dispatch_.accept_pending();
    return dispatch_.request_bus(laplace_bus_key(), instructions);
  }
  bool laplace_bus_pending() const noexcept { return dispatch_.pending(); }
  void laplace_bus_fallback(unsigned grant) noexcept {
    if (dispatch_.pending()) dispatch_.finish_bus(laplace_bus_key(), instructions, grant, false);
  }
  void note_laplace_secondary_copy(unsigned steps) noexcept { dispatch_.stats.secondary_copies += steps; }
  const LaplaceCycleStats& laplace_cycle_stats() const noexcept { return laplace_stats_; }
  // Open bus: an I/O port no device decodes reads as all ones and ignores writes, as on a PC.
  // Off by default, where an unknown port stops the machine; counted when on.
  void set_open_bus(bool enabled) noexcept { open_bus_ = enabled; }
  // SSE4.1 instructions always execute; CPUID leaf 1 declares them only when
  // asked, so the Windows profile keeps the processor it was measured with.
  void set_sse41_declared(bool declared) noexcept { sse41_declared_ = declared; }
  bool sse41_declared() const noexcept { return sse41_declared_; }
  bool open_bus() const noexcept { return open_bus_; }
  std::uint64_t open_bus_reads() const noexcept { return open_bus_reads_; }
  std::uint64_t open_bus_writes() const noexcept { return open_bus_writes_; }
  std::uint16_t last_open_bus_port() const noexcept { return last_open_bus_port_; }
  // RDMSR/WRMSR of registers this processor does not have, answered with #GP(0).
  std::uint64_t unknown_msr_reads() const noexcept { return unknown_msr_reads_; }
  std::uint64_t unknown_msr_writes() const noexcept { return unknown_msr_writes_; }
  std::uint32_t last_unknown_msr() const noexcept { return last_unknown_msr_; }
  enum class EtherLoopAccess { Registers, ReadOnlyRam, ResidentRam };
  unsigned ether_arm64_loop_length(EtherLoopAccess access) const noexcept;
  unsigned ether_arm64_resident_block_length(bool& reads_ram) const noexcept;
  unsigned ether_arm64_register_loop_length() const noexcept {
    return ether_arm64_loop_length(EtherLoopAccess::Registers);
  }
  // The owner reserves the vCPU and its native cache from prepare through
  // retirement and joins RAM readers before changing shared guest memory.
  class EtherLoopWork {
   public:
    using Clock = std::chrono::steady_clock;
    struct InstructionView {
      std::uint64_t ip = 0;
      const std::uint8_t* bytes = nullptr;
      unsigned size = 0;
    };
    void run(Clock::time_point deadline = Clock::time_point::max()) noexcept;
    InstructionView instruction_at(unsigned step) const noexcept;
    bool reads_ram() const noexcept {
#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
      return entry_ && !entry_->block().register_only;
#else
      return false;
#endif
    }
    unsigned ram_reads() const noexcept {
#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
      return frame_.resident_read_hits + frame_.ram_read_callbacks;
#else
      return 0;
#endif
    }
    bool resident_ram_unavailable() const noexcept {
#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
      return frame_.resident_ram_unavailable;
#else
      return false;
#endif
    }

   private:
    friend class Cpu;
#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
    const Cpu* owner_ = nullptr;
    const ether_arm64::Cache::Entry* entry_ = nullptr;
    ether_arm64::Frame frame_{};
    std::uint64_t page_epoch_ = 0, code_version_ = 0;
    unsigned round_limit_ = 0, rounds_ = 0, outcome_ = 0;
#endif
  };
  using EtherRegisterWork = EtherLoopWork;
  bool prepare_ether_arm64_loop(unsigned budget, EtherLoopWork& work, EtherLoopAccess access);
  bool prepare_parallel_ether_arm64_register_block(unsigned budget, EtherLoopWork& work);
  bool prepare_parallel_ether_arm64_resident_block(unsigned budget, EtherLoopWork& work);
  unsigned retire_ether_arm64_loop(EtherLoopWork& work);
  struct EtherSuperposedPaths {
    unsigned workers = 0, evaluated_steps = 0, retired_steps = 0;
    double selected_probability = 0;
    bool taken = false;
  };
  // The owner reserves this vCPU and its translation cache until both workers
  // join. Dispatch invokes each of the two indices once and returns its lane count.
  template<class Dispatch>
  EtherSuperposedPaths try_ether_superposed_paths(unsigned budget, EtherLoopWork::Clock::time_point deadline,
                                                 Dispatch&& dispatch);
  struct EtherJointCompile {
    unsigned workers = 0;
    std::array<unsigned, 2> blocks{}, original_words{}, compiled_words{};
    std::array<std::uint64_t, 2> prefixes{};
  };
  // Profile-guided preparation for warm register chains after the last Jcc.
  // The owner reserves the vCPU and its translations through publication.
  // Dispatch invokes each of the two paths once. Publication preserves the x86 blocks.
  template<class Dispatch>
  EtherJointCompile prepare_ether_joint_add_blocks(unsigned budget, Dispatch&& dispatch);
  enum class EtherBranchMode { Off, Prepare, Live };
  using EtherBranchTask = std::function<void(unsigned)>;
  using EtherBranchDispatch = std::function<unsigned(const EtherBranchTask&)>;
  void configure_ether_branches(EtherBranchMode mode, EtherBranchDispatch dispatch = {}) {
#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
    ether_branch_mode_ = dispatch ? mode : EtherBranchMode::Off;
    ether_branch_dispatch_ = std::move(dispatch);
#else
    (void)mode;
    (void)dispatch;
#endif
  }
  EtherBranchMode ether_branch_mode() const noexcept {
#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
    return ether_branch_mode_;
#else
    return EtherBranchMode::Off;
#endif
  }
  bool prepare_ether_arm64_register_loop(unsigned budget, EtherRegisterWork& work) {
    return prepare_ether_arm64_loop(budget, work, EtherLoopAccess::Registers);
  }
  unsigned retire_ether_arm64_register_loop(EtherRegisterWork& work) {
    return retire_ether_arm64_loop(work);
  }
  unsigned try_ether_arm64_register_loop(unsigned budget, std::unique_lock<BusMutex>& bus);
  // Eight physical 80-bit x87 registers. Full x87 tags are stored in
  // physical order (R0..R7); status[13:11] records TOP. No host stack.
  using Extended80 = std::array<std::uint8_t,10>;
  std::array<Extended80,8> x87{};
  std::uint16_t fpu_control=0x037f, fpu_status=0, fpu_tags=0xffff;
  std::uint16_t fpu_opcode=0, fpu_cs=0, fpu_ds=0;
  std::uint64_t fpu_ip=0, fpu_dp=0;
  DescriptorTable gdtr{0, 0}, idtr{0x3ff, 0};
  SystemRegister ldtr{}, tr{};
  MemoryFabric& memory;
  bool a20_enabled = false;
  bool halted = false;
  std::optional<Fault> fault;
  std::uint64_t instructions = 0;
  struct LaplaceCodecStats {
    std::uint64_t wim_entries = 0;
    std::uint64_t wim_blocks = 0;
    std::uint64_t wim_bytes = 0;
    std::uint64_t wim_partial_blocks = 0;
    std::uint64_t wim_partial_bytes = 0;
    std::uint64_t wim_reused = 0;
    std::uint64_t wim_reused_bytes = 0;
    std::uint64_t wim_stores = 0;
    std::uint64_t wim_observed = 0;
    std::uint64_t wim_confirmed = 0;
    std::uint64_t wim_verified = 0;
    std::uint64_t wim_misses = 0;
    std::uint64_t wim_declined = 0;
    std::uint64_t wim_code_misses = 0;
    std::uint64_t wim_invalidated = 0;
    std::uint64_t wim_saved_steps = 0;
    std::uint64_t wim_lane = 0;

    std::uint64_t lane_samples = 0;  // sampled CALLs carried from a lane to the control bus
    std::uint64_t sampled = 0, long_calls = 0, evaluated = 0, matched = 0, unsafe = 0, gates = 0;
    std::uint64_t takeovers = 0, takeover_bytes = 0, saved_steps = 0, verified = 0, mismatches = 0;
    std::uint64_t declined = 0, released = 0, xpress = 0, lzx = 0, lzms = 0;
  };
  using WimSource = std::function<bool(const std::uint8_t*,unsigned,unsigned)>;
  void set_boot_wim(WimSource source) {
    wim_source_=std::move(source);
    clear_wim();
  }
  struct CodecHypothesis {
    std::uint8_t format = 0;  // 1 XPRESS Huffman, 2 LZX (WIM), 3 LZMS (ESD)
    std::uint8_t in = 0, in_len = 0, out = 0, out_len = 0;
    std::uint8_t rax_rule = 0;  // 0 constant, 1 output size
    std::uint8_t size_slot = 0xff, size_offset = 0, size_width = 0;
    std::uint64_t rax = 0;
    bool operator==(const CodecHypothesis& o) const noexcept {
      return format == o.format && in == o.in && in_len == o.in_len && out == o.out && out_len == o.out_len &&
             rax_rule == o.rax_rule && size_slot == o.size_slot && size_offset == o.size_offset &&
             size_width == o.size_width && rax == o.rax;
    }
  };
  struct CodecEntry {
    std::uint64_t target = 0, cr3 = 0, code_hash = 0, hits = 0, steps = 0;
    CodecHypothesis rule;
    unsigned confirmations = 0;
    bool unsafe = false;
  };
  struct CodecWatch {
    bool active = false, verify = false, early = false;
    std::uint64_t target = 0, ret = 0, rsp = 0, cr3 = 0, start = 0;
    std::array<std::uint64_t, 7> args{};
    std::array<std::array<std::uint8_t, 64>, 7> side{};
    std::array<bool, 7> side_ok{};
  };
  bool codec_enabled_ = true, codec_armed_ = false;
  std::uint64_t codec_calls_ = 0;
  unsigned codec_sample_base_ = 64, codec_sample_every_ = 64, codec_countdown_ = 64, codec_learning_ = 0;
  // True only while Laplace answers a gated call in place of the guest's code:
  // then its reads and writes walk the page tables as the guest's own would.
  bool codec_acting_ = false;
  CodecWatch codec_watch_;
  bool codec_lane_pending_ = false;
  std::array<CodecEntry, 8> codec_candidates_{};
  std::array<CodecEntry, 8> codec_gates_{};
  struct CodecMiss { std::uint64_t target = 0, cr3 = 0; unsigned count = 0; };
  std::array<CodecMiss, 16> codec_misses_{};
  unsigned codec_miss_next_ = 0;
  unsigned codec_gate_count_ = 0;
  LaplaceCodecStats codec_stats_{};
  std::uint64_t wbinvd_retired = 0;
  // Diagnostic counter: one increment per actual IA-32e page-table walk.
  // Used to prove that multi-byte accesses do not repeat the same walk.
  std::uint64_t page_walks = 0;
  std::uint64_t instruction_page_hits = 0;
  std::uint64_t instruction_page_reuses = 0;
  std::uint64_t page_translation_hits = 0;
  std::uint64_t idt_bulk_reads = 0;

  // When CPUs share this fabric, the machine serializes RAM and device access.
  // A caller that changes its bus map must invalidate cached translations.
  void enable_page_translation_cache(bool enabled = true) noexcept {
    page_translation_cache_enabled_ = enabled;
    memory.invalidate_page_tables();
  }

  struct StepTrace {
    std::uint64_t sequence=0, rip_before=0, rip_after=0;
    std::uint16_t cs_before=0, cs_after=0, opcode=0;
    std::uint32_t flags_before=0, flags_after=0;
    std::uint64_t rsp_before=0, rsp_after=0, cr2=0, cr3=0;
    std::uint64_t page_walks_delta=0;
    std::string mode_before,mode_after,outcome;
    std::vector<std::uint8_t> decoded_bytes;
    int delivered_vector=-1;
    std::uint32_t delivered_error=0;
    std::uint64_t delivered_linear=0;
    std::optional<Fault> terminal_fault;
  };
  // Observation only: callback runs AFTER a bounded guest CPU step finishes.
  // When unset, it does not decode extra instructions or allocate trace data.
  std::function<void(const StepTrace&)> step_trace_hook;
  // Differential oracle (diagnosis only): called before and after each step()
  // that starts in 64-bit ring 3, so another implementation can run the same
  // instruction from the same state. Observation; its exceptions are dropped.
  std::function<void(Cpu&)> oracle_before_step;
  std::function<void(Cpu&)> oracle_after_step;
  struct IrqTrace {
    std::uint8_t vector=0;
    std::uint16_t cs_before=0,cs_after=0;
    std::uint64_t rip_before=0,rip_after=0;
    std::uint64_t sequence=0;
    bool delivered=false;
  };
  std::function<void(const IrqTrace&)> irq_trace_hook;

  // Narrow observer for guest CPUID. Independent of per-instruction tracing.
  struct CpuidTrace {
    unsigned apic_id, cpl;
    std::uint16_t cs;
    std::uint64_t rip, sequence;
    std::uint32_t leaf, subleaf, eax, ebx, ecx, edx;
  };
  std::function<void(const CpuidTrace&)> cpuid_trace_hook;
  // Private software leaf. Installed only for a guest with the matching
  // user-space client. A CPUID observer never participates in execution.
  using LaplaceReply = std::array<std::uint32_t,4>;
  std::function<LaplaceReply(Cpu&,std::uint32_t)> laplace_request;
  std::uint64_t laplace_periodic_bytes = 0, laplace_periodic_blocks = 0;
  // why (optional): 1 state, 2 not present or protected, 3 not ordinary RAM,
  // 4 quantum cells, 5 the page shares a page-table watch (observations only:
  // an acting write drops the cached translations, as a guest store does).
  // set_bits=false: an observation only. A page whose accessed or dirty bit is
  // not already set is refused rather than walked, so watching a guest never
  // writes its page tables (each such write retires translated code).
  std::optional<std::uint64_t> laplace_user_page(std::uint64_t linear, bool write, unsigned* why = nullptr,
                                                 bool set_bits = true) {
    const auto refuse = [&](unsigned reason) -> std::optional<std::uint64_t> {
      if (why) *why = reason;
      return std::nullopt;
    };
    if (cpl()!=3 || supervisor_internal_ || !is_long_mode() || !(cr0 & 0x80000000U) ||
        !a20_enabled || (linear & 4095) || linear >= (1ULL<<47) || (dr7_ & 255U) ||
        (mmio_claim_hook && !mmio_range_claim_hook)) return refuse(1);
    try {
      // The client faults in any lazy/COW page itself. The request runs under
      // the control bus, so a present, permitted page whose accessed or dirty
      // bit another processor's schedule left unset gets them as a real
      // walker would set them; a missing or protected page still refuses.
      bool ordinary=false;
      const auto access = write ? Access::Write : Access::Read;
      auto physical=translate(linear,access,&ordinary,true);
      if (physical==UINT64_MAX && set_bits) {
        ordinary=false;
        physical=translate(linear,access,&ordinary,false);
      }
      if (physical==UINT64_MAX) return refuse(2);
      if (!ordinary || !bulk_ram_range(physical,4096)) return refuse(3);
      if (memory.intersects_quantum_bytes(physical,4096)) return refuse(4);
      if (write && memory.may_touch_page_tables(physical,4096)) {
        // A page-table watch is a hashed bucket: with sixteen processors
        // walking page tables, an ordinary output page often shares one. A
        // guest store there drops the cached translations and goes ahead;
        // an acting request (under the control bus) does the same. Only an
        // observation, which must not change anything, still refuses.
        if (!set_bits || tls_ram_lane) return refuse(5);
        memory.invalidate_page_tables();
      }
      return physical;
    } catch (const Trap&) { return refuse(2); }
  }

  // Narrow observer for one ring-3 address. It runs when an instruction
  // executed in ring 0 retires and leaves this processor in 64-bit ring 3 at
  // that address, on the thread executing the processor and while it still
  // holds the machine. Observation only: it sees the processor as const and
  // nothing it throws reaches the guest. Zero disables it. Change either
  // member only while no processor is executing.
  std::uint64_t user_entry_watch_rip = 0;
  std::function<void(const Cpu&)> user_entry_hook;
  // The same kind of observer for a status that a system call hands back:
  // it runs when SYSRET retires from ring 0 into 64-bit ring 3 with this
  // value in EAX. Same rules as user_entry_hook. Zero disables it.
  std::uint32_t user_status_watch = 0;
  std::function<void(const Cpu&)> user_status_hook;

  // The page faults this processor raised most recently, kept for observers
  // such as the two above. Recorded when an instruction faults, before the
  // guest handler is entered; never part of the architectural state.
  struct RaisedPageFault {
    std::uint64_t rip = 0, address = 0, cr3 = 0, instructions = 0;
    std::uint32_t error = 0;
    std::uint16_t cs = 0;
  };
  static constexpr unsigned kRecentPageFaults = 8;
  std::uint64_t raised_page_faults() const noexcept { return raised_page_faults_; }
  // Oldest first, at most kRecentPageFaults.
  std::vector<RaisedPageFault> recent_page_faults() const {
    std::vector<RaisedPageFault> out;
    const auto kept = std::min<std::uint64_t>(raised_page_faults_, kRecentPageFaults);
    for (auto i = raised_page_faults_ - kept; i < raised_page_faults_; ++i)
      out.push_back(recent_page_faults_[i % kRecentPageFaults]);
    return out;
  }

  // true: the host BIOS handled INT, with EIP already past the instruction.
  // false: execute the guest IVT handler with a real interrupt stack frame.
  std::function<bool(Cpu&, std::uint8_t)> interrupt_hook;
  // Widths are BYTES (1, 2, or 4). A missing/declined hook is a fault.
  std::function<std::optional<std::uint32_t>(std::uint16_t, unsigned)> in_hook;
  std::function<bool(std::uint16_t, unsigned, std::uint32_t)> out_hook;
  // Scalar firmware calls need the issuing processor's registers and paging.
  std::function<bool(Cpu&, std::uint16_t, unsigned, std::uint32_t)> firmware_out_hook;
  // Ports may bulk-transfer only within an already prepared hardware phase.
  // The limit excludes the element that would cause IRQ, I/O or status changes.
  // A declined transfer must leave the port untouched.
  std::function<unsigned(std::uint16_t,unsigned,bool,unsigned)> pio_batch_limit_hook;
  std::function<bool(std::uint16_t,unsigned,bool,std::uint8_t*,unsigned)> pio_batch_transfer_hook;
  // A device claims individual physical bus bytes, including MMIO above RAM.
  // A claimed but unreadable/unwritable address faults rather than becoming RAM.
  std::function<bool(std::uint64_t)> mmio_claim_hook;
  // False certifies that no byte in this already A20-normalized span is MMIO.
  std::function<bool(std::uint64_t, std::size_t)> mmio_range_claim_hook;
  // Set by the owner of mmio_range_claim_hook: a span that ends at or below
  // this bus address is one the hook certifies, without calling it. 0: always ask.
  std::uint64_t mmio_range_claim_floor = 0;
  // Exclusive upper bound supplied by the same MMIO owner. Zero leaves
  // high addresses unclassified. Consult only after bus/A20 normalization.
  std::uint64_t mmio_range_claim_ceiling = 0;
  bool may_decode_device(std::uint64_t bus) const noexcept {
    return bus >= mmio_range_claim_floor &&
        (!mmio_range_claim_ceiling || bus < mmio_range_claim_ceiling);
  }
  std::function<std::optional<std::uint8_t>(std::uint64_t)> mmio_read_hook;
  std::function<bool(std::uint64_t, std::uint8_t)> mmio_write_hook;
  // The device must own the full aligned, A20-normalized span.
  // An empty result falls back to byte access without any device side effects.
  // A false write result means the device rejected the transaction.
  std::function<std::optional<std::uint32_t>(std::uint64_t)> mmio_read32_hook;
  std::function<std::optional<bool>(std::uint64_t, std::uint32_t)> mmio_write32_hook;
  std::function<std::optional<std::uint64_t>(std::uint64_t)> mmio_read64_hook;
  std::function<std::optional<bool>(std::uint64_t, std::uint64_t)> mmio_write64_hook;

  explicit Cpu(std::size_t ram_bytes = 2 * 1024 * 1024)
      : Cpu(ram_bytes, MemoryFabric::default_budget(ram_bytes)) {}
  Cpu(std::size_t ram_bytes, std::size_t resident_budget_bytes)
      : owned_memory_(std::make_unique<MemoryFabric>(ram_bytes, resident_budget_bytes)),
        memory(*owned_memory_),
        physical_address_bits_(physical_address_width(ram_bytes)),
        physical_page_mask_((1ULL << physical_address_bits_) - 4096) {
    reserve_execution_state();
  }
  // The owning CPU and its motherboard outlive all CPUs on the same bus.
  explicit Cpu(MemoryFabric& shared_memory)
      : memory(shared_memory),
        physical_address_bits_(physical_address_width(memory.size())),
        physical_page_mask_((1ULL << physical_address_bits_) - 4096) {
    reserve_execution_state();
  }

  void configure_topology(CpuTopology topology, unsigned apic_id) {
    if (!topology.valid() || apic_id >= topology.logical_processors())
      throw std::invalid_argument("Invalid x86 CPU topology or APIC ID");
    topology_ = topology;
    apic_id_ = apic_id;
    apic_base_ = (apic_base_ & ~kApicBsp) | (apic_id_ == 0 ? kApicBsp : 0);
  }
  CpuTopology topology() const noexcept { return topology_; }
  unsigned apic_id() const noexcept { return apic_id_; }
  void use_windows_x64_profile(bool enabled = true) noexcept {
    if (windows_x64_profile_ != enabled) memory.invalidate_page_tables();
    windows_x64_profile_ = enabled;
  }
  bool windows_x64_profile() const noexcept { return windows_x64_profile_; }
  // What the Intel-compatible profile declares about this processor beyond
  // its baseline. Every field is a promise to the guest, so the machine has
  // to keep it: a declared capability is used without being asked for again.
  struct Declared {
    // CPUID.01H:EAX. The baseline is family 6, model 23, stepping 10.
    std::uint32_t signature = 0x0001067aU;
    // CPUID.80000007H:EDX[8]. The counter ticks at one rate whatever the
    // processor is doing, halted or not, and every processor reads the same.
    bool invariant_timestamp = false;
    // CPUID.06H:EAX[2]. The local APIC timer keeps counting while halted.
    bool apic_timer_always_running = false;
    // CPUID.07H:EBX[9] and EDX[4]. REP MOVSB and REP STOSB are the fast way
    // to move and fill a block of any length. Only a hint to the guest.
    bool fast_strings = false;
    // CPUID.07H:EDX[29] and IA32_ARCH_CAPABILITIES. Nothing here executes
    // guest instructions ahead of their permission checks, so the guest
    // need not defend against the processor reading across privilege.
    bool no_transient_leaks = false;
  };
  // RDCL_NO, SSB_NO, MDS_NO, IF_PSCHANGE_MC_NO and TAA_NO.
  static constexpr std::uint64_t kArchCapabilities = 0x171U;
  static constexpr std::uint32_t kArchCapabilitiesMsr = 0x10aU;
  void declare(const Declared& declared) noexcept { declared_ = declared; }
  const Declared& declared() const noexcept { return declared_; }
  // How often the guest used what the profile declares: evidence of which
  // promises it took up, for a device report. Never read by the guest.
  struct DeclaredUse {
    std::uint64_t timestamp_reads = 0;           // RDTSC and RDTSCP
    std::uint64_t arch_capabilities_reads = 0;   // RDMSR IA32_ARCH_CAPABILITIES
    std::uint64_t address_space_loads = 0;       // MOV to CR3
    std::uint64_t power_leaf_queries = 0;        // CPUID.06H
    std::uint64_t advanced_power_leaf_queries = 0;  // CPUID.80000007H
  };
  const DeclaredUse& declared_use() const noexcept { return declared_use_; }
  const char* cpuid_vendor() const noexcept {
    return windows_x64_profile_ ? "GenuineIntel" : "MUNDOX PC   ";
  }
  const std::uint64_t* set_shared_clock(const std::uint64_t* cycles) noexcept {
    return std::exchange(shared_clock_, cycles);
  }
  // The platform can refresh its latched time without delivering an IRQ
  // inside the timestamp instruction.
  std::function<void()> before_timestamp_read_hook;
  std::function<void()> after_timestamp_write_hook;
  // The local APIC owns the deadline and its delivery state.
  std::function<std::uint64_t()> tsc_deadline_read_hook;
  std::function<void(std::uint64_t)> tsc_deadline_write_hook;

  // Read the latched guest counter without asking the board to refresh it.
  std::uint64_t sampled_tsc() const noexcept {
    return tsc_offset_ + (shared_clock_ ? *shared_clock_ : clock_cycles()) * kTscTicksPerCycle;
  }

  // Reset architectural state; deliberately preserve loaded RAM and hooks.
  void reset(std::uint16_t cs = 0, std::uint64_t ip = 0x7c00) {
    dispatch_.clear_hints(); forget_series();
    pending_fallback_.reason = retirement::ScalarFallback::NoOrdinaryAttempt;
    ether_lazy_flags_.clear();
    laplace_stage_ = LaplaceStage::None;
    laplace_skip_ = laplace_progress_ = 0;
    // A new guest can reuse the previous virtual addresses and CR3.
    clear_wim();
    codec_armed_ = codec_acting_ = codec_lane_pending_ = false;
    codec_watch_ = {}; codec_candidates_ = {}; codec_gates_ = {}; codec_misses_ = {};
    codec_gate_count_ = codec_learning_ = codec_miss_next_ = 0;
    codec_countdown_ = codec_sample_every_ = codec_sample_base_;
    ether_flag_scope_depth_ = 0;
    regs.fill(0); xmm={}; mxcsr=0x1f80;
    x87={};fpu_control=0x037f;fpu_status=0;fpu_tags=0xffff;
    fpu_opcode=fpu_cs=fpu_ds=0;fpu_ip=fpu_dp=0;
    segments.fill(0); segments[CS] = cs;
    reset_user_execution_probe();
    end_loop_observation(false);
    eip = ip; eflags = 2; cr0 = 0x10; cr2 = cr3 = cr4 = efer = fs_base = gs_base = 0;
    pae_pdpte_registers_ = {};
    system_call_msrs_ = {};
    platform_msrs_ = {};
    tsc_offset_ = 0;
    idle_clock_steps_ = 0;
    apic_task_priority_ = 0;
    apic_base_ = kLocalApicAddress | kApicEnable | (apic_id_ == 0 ? kApicBsp : 0);
    debug_address_.fill(0);
    dr6_ = 0xffff0ff0;
    dr7_ = 0x400;
    single_step_traps_ = 0;
    diagnostic_exception_deliveries_ = 0;
    diagnostic_last_exception_vector_ = -1;
    cache_.fill(SegmentCache{}); cache_[CS].code = true;
    cache_[CS].selector = cs; cache_[CS].base = std::uint64_t(cs) << 4;
    gdtr = {0, 0}; idtr = {0x3ff, 0};
    ldtr = {}; tr = {};
    x87_ignne_ = false;
    interrupt_shadow_ = false;
    stack_segment_shadow_ = false;
    nmi_blocked_ = false;
    last_rep_batch_bytes_ = 0;
    last_rep_direct_page_copy_bytes_ = 0;
    last_idt_load_.reset();
    near_calls_written_ = near_calls_count_ = 0;
    last_relative_call_return_ip_ = 0;
    last_xmm_copy_end_ip_ = 0;
    last_immediate_rotate_ip_ = UINT64_MAX;
    last_variable_rotate_ip_ = UINT64_MAX;
    last_movntdq_end_ip_ = UINT64_MAX;
    directory_entry_scan_steps_ = 0;
    directory_code_ = {};
    exclusions_.reset();
#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
    terminals_.reset();
#endif
    pe_checksum_stats_ = {};
    sha256_loop_stats_ = {};
    mulx_adx_chain_batches_ = mulx_adx_code_checks_ = mulx_adx_code_cache_hits_ = 0;
    mulx_adx_miss_ = {};
    mulx_adx_code_cache_ = {};
    mulx_adx_code_cache_next_ = 0;
    sha256_code_ = {};
    pe_checksum_code_ = {};
    pe_checksum_joint_.reset();
    ci_mulsub32_stats_ = {};
    ci_mulsub32_code_ = {};
    ci_power_pages_ = {};
    ci_verified_head_ = UINT64_MAX;
    ci_mulsub32_joint_.reset();
    laplace_products_ = laplace_carry_words_ = 0;
    bitmap_zero_scan_steps_ = 0;
    byte_range_scan_steps_ = 0;
    byte_range_scan_neon_bytes_ = 0;
    scan_loop_iterations_ = scan_loop_neon_bytes_ = 0;
    streaming_zero_loop_steps_ = 0;
    streaming_pattern_fill_bytes_ = 0;
    overlapping_rep_copy_bytes_ = 0;
    rep_refusals_ = {};
    aligned_fill_loop_steps_ = 0;
    counted_call_loop_.reset();
    affine_ram_rotate_block_.reset();
    idt_bulk_reads = 0;
    ether_arm64_stats_ = {};
    state_vector_interpreter_stats_ = {};
    rejected_register_loop_.reset();
#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
    if (ether_arm64_cache_) { ether_arm64_cache_->clear(); ether_arm64_cache_->reset_family_history(); }
#endif
    a20_enabled = false; halted = false; fault.reset(); instructions = 0; page_walks = 0; wbinvd_retired = 0;
    instruction_page_ = {};
    instruction_page_hits = 0;
    instruction_page_reuses = 0;
    page_translation_hits = 0;
    memory.invalidate_page_tables();
    transaction_ = false; clear_write_journal(); decoded_.clear(); fetch_window_count_ = 0;
  }
  // INIT/SIPI with a board-owned clock reinitialize execution state while
  // retaining the local timestamp offset and IA32_TSC_AUX. Preserve the
  // offset directly: sampling/rebasing would advance the shared board clock.
  // APIC state, including its timer mode/deadline, remains the board's job.
  void reset_preserving_timestamp_state(std::uint16_t cs, std::uint64_t ip) {
    const auto offset = tsc_offset_;
    const auto aux = platform_msrs_.tsc_aux;
    reset(cs, ip);
    tsc_offset_ = offset;
    platform_msrs_.tsc_aux = aux;
  }
  // This CPU asserts FERR# as soon as the unmasked condition is pending.
  // An asserted IGNNE# allows a waiting instruction to execute while the
  // existing error remains visible to the external circuit.
  bool x87_ferr_asserted() const noexcept {
    return !(cr0 & 0x20U) && (fpu_status & 0x0080U);
  }
  void set_x87_ignne(bool active) noexcept { x87_ignne_ = active; }
  // CR8 and local APIC MMIO share this architectural task-priority byte.
  std::uint8_t apic_task_priority() const noexcept { return apic_task_priority_; }
  void set_apic_task_priority(std::uint8_t value) noexcept { apic_task_priority_ = value; }
  bool apic_global_enabled() const noexcept { return (apic_base_ & kApicEnable) != 0; }
  // Read-only diagnostics must not materialize flags or advance the board clock.
  std::uint64_t sampled_apic_base() const noexcept { return apic_base_; }
  bool local_apic_present() const noexcept { return local_apic_present_; }
  void set_local_apic_present(bool present) noexcept { local_apic_present_ = present; }
  // A live motherboard spends a cycle even while waiting for an interrupt.
  void advance_idle_clock(unsigned cycles=1) noexcept { idle_clock_steps_+=cycles; }
  std::uint64_t clock_cycles() const noexcept { return instructions + idle_clock_steps_; }
  static constexpr std::uint64_t kTscTicksPerCycle = 64;
  const std::vector<std::uint8_t>& last_decoded_bytes() const noexcept { return decoded_; }
  std::uint64_t single_step_traps() const noexcept { return single_step_traps_; }
  // Consult immediately after an executed scalar step. Ordinary NOP is not a yield hint.
  bool last_step_was_pause() const noexcept {
    return decoded_.size() == 2 && decoded_[0] == 0xf3 && decoded_[1] == 0x90;
  }
  // What a processor that just executed PAUSE is waiting for, read from
  // Ether's description of the code that follows. See x86_causal_wait.inc.
  struct WaitCell { std::uint64_t address = 0, value = 0; unsigned width = 0; };
  struct CausalWait {
    static constexpr unsigned kMaxCells = 4;
    std::array<WaitCell, kMaxCells> cell{};
    unsigned cells = 0, cycle_steps = 0;
    std::uint64_t pause_rip = 0;
    bool operator==(const CausalWait& other) const noexcept {
      if (pause_rip != other.pause_rip || cells != other.cells) return false;
      for (unsigned i = 0; i < cells; ++i)
        if (cell[i].address != other.cell[i].address || cell[i].value != other.cell[i].value ||
            cell[i].width != other.cell[i].width) return false;
      return true;
    }
  };
  // Why the code after a PAUSE was not a causal wait.
  enum class WaitReject : std::uint8_t {
    State,          // not in 64-bit mode, single-stepping, a breakpoint armed
    Code,           // the code could not be read as ordinary RAM
    Leaves,         // it reaches an instruction Ether does not describe before coming back
    Stores,         // it writes memory
    Stack,          // it uses the stack
    TooLong,        // it does not come back within the bound
    Ambiguous,      // more than one way comes back
    NoCell,         // it reads no memory: a delay, not a wait
    TooManyCells,
    MovingAddress,  // it changes a register it reads memory through: a scan
    NotRam,         // a cell is a device, unmapped, or a coherent cell
    Count
  };
  struct WaitStats {
    std::uint64_t described = 0;
    std::array<std::uint64_t, static_cast<std::size_t>(WaitReject::Count)> rejected{};
  };
  std::optional<CausalWait> describe_wait();
  bool wait_holds(const CausalWait& wait);
  const WaitStats& wait_stats() const noexcept { return wait_stats_; }
  // Laplace 10: loops resolved by composing the law Ether describes.
  // Attempts can revisit the same upcoming guest instructions. Their candidate
  // lengths are separate from the actual, nonduplicated retirements.
  struct ShortLoopRejections {
    std::array<std::uint64_t, 32> guest_exit_rounds{};
    std::array<std::uint64_t, 4> budget_rounds{};
    std::uint64_t guest_exit_candidate_steps = 0, budget_candidate_steps = 0, other_attempts = 0;
    void record(unsigned exit_rounds, unsigned granted_rounds, unsigned body, unsigned times = 1) noexcept {
      if (exit_rounds && exit_rounds < guest_exit_rounds.size()) {
        guest_exit_rounds[exit_rounds] += times;
        guest_exit_candidate_steps += std::uint64_t(times) * exit_rounds * body;
      } else if (!exit_rounds && granted_rounds < budget_rounds.size()) {
        budget_rounds[granted_rounds] += times;
        budget_candidate_steps += std::uint64_t(times) * granted_rounds * body;
      } else {
        other_attempts += times;
      }
    }
    void add(const ShortLoopRejections& other) noexcept {
      for (unsigned i = 0; i < guest_exit_rounds.size(); ++i) guest_exit_rounds[i] += other.guest_exit_rounds[i];
      for (unsigned i = 0; i < budget_rounds.size(); ++i) budget_rounds[i] += other.budget_rounds[i];
      guest_exit_candidate_steps += other.guest_exit_candidate_steps;
      budget_candidate_steps += other.budget_candidate_steps;
      other_attempts += other.other_attempts;
    }
  };
  struct ObservedPlanWork {
    std::uint64_t ordered = 0, scalar = 0, translated = 0, decoded = 0;
    void add(const ObservedPlanWork& other) noexcept {
      ordered += other.ordered;
      scalar += other.scalar;
      translated += other.translated;
      decoded += other.decoded;
    }
  };
  struct EvolutionStats {
    ObservedPlanWork nonaffine_exit_work{}, outside_domain_work{};
    std::array<ShortLoopRejections, 2> short_loops{};  // register, memory
    std::uint64_t compare_exit_batches = 0;   // loops answered for all rounds but the last
    std::uint64_t compare_exit_steps = 0;     // instructions those answers stand for, not executed
    // Loops under the law that were not answered, by cause.
    std::uint64_t few_rounds = 0;             // too few rounds left or granted
    std::uint64_t not_fixed_step = 0;         // the registers met do not move by a fixed step
    // Laplace 11: loops answered by a law the composer built from the laws of the instructions.
    std::uint64_t composed_batches = 0, composed_steps = 0;
    std::uint64_t data_search_steps = 0, data_search_rule_steps = 0;  // disjoint dense and wholly rule-backed searches
    std::uint64_t ordered_register_steps = 0;
    // Subset of resolved work whose binary recurrence used an integer doubling or scaling.
    std::uint64_t binary_doubling_steps = 0;
    std::uint64_t laws_compiled = 0, laws_reused = 0;   // on the interpreted path; translated blocks keep theirs
    std::array<std::uint64_t, std::size_t(mundo_x::laplace::Plan::Reject::Count)> laws_rejected{};
    std::array<std::uint64_t, std::size_t(mundo_x::laplace::Plan::Decline::Count)> composer_declined{};
    // Laplace 11, memory: loops whose composed law reads and stores memory, made effective as regions.
    std::uint64_t memory_batches = 0, memory_steps = 0;       // answers, and the instructions they stand for
    std::uint64_t memory_multi_sum_steps = 0;  // subset of dense scans and ruled sums
    std::uint64_t memory_scan_steps = 0;  // subset of memory_steps used by the sum operator
    std::uint64_t ordered_memory_steps = 0, memory_rule_sum_steps = 0;
    std::uint64_t fixed_word_rmw_steps = 0;
    std::uint64_t deduced_cycles=0,deduced_cycle_probes=0;
    std::uint64_t deduced_steps=0,deduced_tables=0,deduced_reuses=0,deduced_rows=0,deduced_squares=0;
    std::uint64_t induction_trials=0, induction_steps=0, induction_nonlinear=0;
    unsigned induction_degree=0;
    std::uint64_t induction_boolean_steps=0, induction_answers=0;
    std::uint64_t bit_fast_trials=0,bit_fast_answers=0;
    mundo_x::laplace::Induction::Rejections induction_rejections{};
    std::uint64_t shift_steps=0;
    std::uint64_t chain_answers=0, chain_inside=0, chain_consults=0;
    std::uint64_t convergence_trials=0,convergence_steps=0,convergence_suffix=0;
    std::uint64_t column_trials=0,column_steps=0,column_pairs=0,column_identity=0;
    std::uint64_t substitution_steps=0,substitution_outputs=0;
    retirement::Counts boolean_by_family{},bit_induction_by_family{};
    std::uint64_t boolean_steps=0,boolean_read_steps=0; // subsets of substitution_steps
    std::uint64_t terminal_trials=0,terminal_steps=0,terminal_read_steps=0,terminal_saved=0;
    std::uint64_t terminal_extended=0,terminal_short=0;
    std::uint64_t terminal_native_exits=0, terminal_chain_deferred=0;
    std::uint64_t excluded_steps=0,excluded_ranges=0,exclusion_trials=0;
    std::uint64_t proof_steps=0,proof_recorded=0,proof_trials=0;
    // Independent semantic tags on actual loop-body retirement. Several can apply to one step.
    std::array<std::uint64_t, 3> memory_family_retired{}, memory_family_projected{}, memory_family_closed{};
    std::array<std::uint64_t, 3> memory_family_specialized{};  // certified pre-existing operators, a subset of retired
    std::array<std::uint64_t, 2> few_rounds_retired{};  // register-only, memory
    std::array<std::uint64_t, 2> few_rounds_exits{}, few_rounds_interrupted{}, few_rounds_pending{};
    std::uint64_t memory_regions = 0, memory_fill_bytes = 0, memory_copy_bytes = 0;
    std::uint64_t memory_whole_pages = 0;                     // pages given to the memory whole, not as bytes
    std::uint64_t ordered_overlap_copy_steps = 0, ordered_gapped_store_steps = 0;
    std::uint64_t ordered_layout_witnessed_steps = 0;  // union of these two tags
    std::array<std::uint64_t, std::size_t(mundo_x::laplace::Plan::Decline::Count)> memory_declined{};
  };
  const EvolutionStats& evolution_stats() const noexcept { return evolution_stats_; }
  // Off: counting loops run round by round, as before Laplace 10.
  void set_evolution_law(bool enabled) noexcept { evolution_law_ = enabled; }
  bool evolution_law() const noexcept { return evolution_law_; }
  // Laplace 11, memory. A backward branch was just taken into a loop whose
  // composed law may be one the region mechanism resolves. The loop is
  // examined once; afterwards this costs a look at one table entry.
  bool memory_law_candidate(bool consume=true) const noexcept {
    if (!law_composer_ || !ip_written_ || start_cs_ != segments[CS] || eip >= start_ip_ || start_ip_ >= cursor_ ||
        cursor_ - eip > ether_arm64::Block::kMaxBytes ||
        !((opcode_ & 0xfff0U) == 0x70 || (opcode_ & 0xfff0U) == 0x0f80 || opcode_ == 0xeb || opcode_ == 0xe9))
      return false;
    if (auto* site = memory_law_site(eip)) {
      if (!site->wait) return true;
      if(consume) --site->wait;
      return false;
    }
    // A loop not looked at yet. Looking costs a decode and a composition, so
    // new loops are taken up at a bounded pace: one that matters comes round again.
    // Short unsigned byte loops often finish inside the ordinary discovery
    // interval. Preserve explicit pacing and the per-site cooldown above.
    if(quantum_x86_enabled_ && memory_law_examine_pace_==kMemoryLawExaminePace &&
       (opcode_==0x72 || opcode_==0x0f82) && cursor_-eip>=13 && cursor_-eip<=24 &&
       is_long_mode() && laplace_connected())return true;
    const auto since = instructions - memory_law_examined_;
    if (since >= memory_law_examine_pace_) return true;
    // Promote an unseen loop containing a recently expensive scalar step.
    // Never override site backoff, disabled laws or an explicit custom pace.
    return memory_law_examine_pace_ == kMemoryLawExaminePace && since >= 256 && directing() &&
           dispatch_.contains_slow(eip, cursor_, cr3, segments[CS], instructions);
  }
  // Resolves the loop at RIP through its composed law, registers and memory
  // together, within `budget` instructions. Returns the instructions retired,
  // or zero with nothing changed.
  unsigned try_convergence(const mundo_x::laplace::Plan&,unsigned,std::array<std::uint64_t,16>&);
  unsigned try_column(const mundo_x::laplace::Plan&,unsigned,std::uint64_t,unsigned,bool&,
                      std::array<std::uint64_t,16>&);
  unsigned try_memory_law_batch(unsigned budget, std::unique_lock<BusMutex>* bus=nullptr,
      EtherLoopWork::Clock::time_point deadline=EtherLoopWork::Clock::time_point::max());
  // Laplace and the decoders of a real PC (x86_laplace_codec.inc). A ring-3
  // function that turns an XPRESS Huffman, LZX or LZMS chunk into its bytes
  // is found by watching sampled long calls: Laplace decodes the same input
  // itself and compares with what the function wrote. After four identical
  // answers, with nothing else changed but an output size, Laplace answers
  // the call: it writes the bytes, sets RAX and returns. Every 64th call the
  // guest's own code runs again and must still agree, or Laplace lets go.
  const LaplaceCodecStats& laplace_codec_stats() const noexcept { return codec_stats_; }
  void enable_laplace_codecs(bool on) noexcept {
    codec_enabled_ = on;
    if (!on) {
      clear_wim();
      codec_lane_pending_ = codec_watch_.active = false;
      dispatch_.governor.results.clear();
    }
    codec_armed_ = on && (codec_gate_count_ || codec_lane_pending_ || codec_watch_.active);
  }
  void set_laplace_codec_sampling(unsigned every) noexcept {
    codec_sample_base_ = codec_sample_every_ = every ? every : 1;
    codec_countdown_ = codec_sample_every_;
  }
  bool laplace_codec_stop(std::uint64_t rip) const noexcept {
    if (wim_stop_ && rip==wim_stop_) return true;
    if (!codec_armed_) return false;
    if (codec_lane_pending_ && rip == codec_watch_.target) return true;
    if (codec_watch_.active && rip == codec_watch_.ret) return true;
    for (unsigned i = 0; i < codec_gate_count_; ++i)
      if (codec_gates_[i].target == rip) return true;
    return false;
  }
  // A small compressed buffer and a disjoint, power-of-two chunk in the
  // four Win64 argument slots deserve observation even between samples.
  // This checks registers only. No guest IP or decoder is assumed.
  bool codec_chunk_args() const noexcept {
    const auto a = regs[EDX], b = regs[R9];
    const auto large = std::max(a, b);
    if (large < 4096 || large > (64ULL << 20) || (large & (large - 1))) return false;
    if (a == b || std::min(a, b) < 16) return false;
    const auto p = regs[ECX], q = regs[R8];
    return p >= 0x10000 && q >= 0x10000 && p <= (1ULL << 47) - a && q <= (1ULL << 47) - b &&
           (p + a <= q || q + b <= p);
  }
  void laplace_codec_call(std::uint64_t target, std::uint64_t return_ip) {
    if (codec_watch_.active && instructions - codec_watch_.start <= 400'000'000ULL) return;
    const bool due = --codec_countdown_ == 0;
    const bool chunk = !due && codec_chunk_args();
    if (due || chunk || codec_learning_) laplace_codec_sample(target, return_ip, chunk);
  }
  void laplace_codec_sample(std::uint64_t target, std::uint64_t return_ip, bool chunk);
  void codec_begin_watch();
  bool laplace_codec_step();
  void codec_returned();
  bool codec_copy(std::uint64_t linear, std::size_t n, std::uint8_t* out, bool write,
                  const std::uint8_t* in = nullptr);
  bool codec_pages_ok(std::uint64_t linear, std::size_t n, bool write);
  bool codec_decode(unsigned format, const std::vector<std::uint8_t>& in, std::vector<std::uint8_t>& out);
  bool codec_decode_into(unsigned format, const std::vector<std::uint8_t>& in, std::uint8_t* out, std::size_t n);
  void codec_count_learning() noexcept;
  // Scheduling hint only. It may shorten a slice, never grant additional
  // work, read guest RAM, recognize code or retire instructions.
  unsigned laplace_boundary(unsigned budget) const noexcept {
    if(!laplace_circuit_ || !last_circuit_width_ || budget<4*last_circuit_width_ ||
       instructions<last_circuit_boundary_ || instructions-last_circuit_boundary_>=last_circuit_width_)
      return budget;
    const auto phase=unsigned(instructions-last_circuit_boundary_);
    if(!phase && eip!=last_circuit_entry_) return budget;
    return budget-(budget+phase)%last_circuit_width_;
  }
  void enable_laplace_circuit(bool on) noexcept { laplace_circuit_=on; }
  std::uint64_t circuit_steps(bool memory) const noexcept { return circuit_steps_[memory]; }
  std::uint64_t folded_stores() const noexcept { return folded_stores_; }
  std::uint64_t feedback_loads() const noexcept { return feedback_loads_; }
  std::uint64_t circuit_batches() const noexcept { return circuit_batches_; }
  void enable_private_laws(bool on) noexcept { private_laws_=on; }
  std::uint64_t private_law_steps() const noexcept { return private_law_steps_; }
  std::uint64_t private_law_conflicts() const noexcept { return private_law_conflicts_; }
  // Retired instructions between two first examinations of loops (tests set zero to examine every loop at once).
  void set_memory_law_examine_pace(std::uint64_t pace) noexcept { memory_law_examine_pace_ = pace; }
  // Laplace 11. Off: only the laws of Laplace 10 answer loops.
  void set_law_composer(bool enabled) noexcept {
    law_composer_ = enabled;
#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
    if (ether_arm64_cache_) ether_arm64_cache_->set_compose_laws(enabled);
#endif
  }
  std::uint64_t laplace_carry_words() const noexcept { return laplace_carry_words_; }
  std::uint64_t laplace_products() const noexcept { return laplace_products_; }
  void set_laplace_rsa_only(bool enabled) noexcept { laplace_rsa_only_ = enabled; }
  bool laplace_rsa_only() const noexcept { return laplace_rsa_only_; }
  bool laplace_arithmetic() const noexcept { return law_composer_ || laplace_rsa_only_; }
  bool law_composer() const noexcept { return law_composer_; }
  bool laplace_connected() const noexcept {
    return laplace_circuit_ && law_composer_ && laplace_mode_==LaplaceCycleMode::Act;
  }
  bool laplace_private_enabled() const noexcept { return private_laws_; }
  // Ask the composed law before the older, narrower ones. Both answer the
  // same on what both cover; the tests use this to prove it.
  void set_composer_first(bool enabled) noexcept { composer_first_ = enabled; }
  // Laws composed for loops, on both paths: how many, and by reason those with no closed resolution.
  struct LawTotals {
    std::uint64_t compiled = 0, reused = 0;
    std::array<std::uint64_t, std::size_t(mundo_x::laplace::Plan::Reject::Count)> rejected{};
  };
  LawTotals law_totals() const noexcept {
    LawTotals totals{evolution_stats_.laws_compiled, evolution_stats_.laws_reused, evolution_stats_.laws_rejected};
#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
    if (ether_arm64_cache_) {
      const auto& translated = ether_arm64_cache_->law_stats();
      totals.compiled += translated.compiled;
      for (std::size_t i = 0; i < totals.rejected.size(); ++i) totals.rejected[i] += translated.rejected[i];
    }
#endif
    return totals;
  }
  unsigned last_rep_batch_bytes() const noexcept { return last_rep_batch_bytes_; }
  // Why a REP string element stayed scalar: one count per refused batch.
  enum class RepRefusal : unsigned {
    Grant, State, Paging, Decode, Short, PortIo, Code, PageEdge, TargetMmio,
    SourceMmio, CodeOverlap, Overlap, PageTables, Exception, Lane, Count
  };
  static constexpr const char* rep_refusal_name(unsigned why) noexcept {
    constexpr const char* names[] = {"concesion", "estado", "paginacion", "decodificacion", "corto",
        "puertos", "codigo", "borde_de_pagina", "destino_no_ram", "origen_no_ram",
        "pisa_el_codigo", "solapado", "tablas_de_paginas", "excepcion", "carril"};
    return why < unsigned(RepRefusal::Count) ? names[why] : "?";
  }
  const std::array<std::uint64_t, unsigned(RepRefusal::Count)>& rep_refusals() const noexcept {
    return rep_refusals_;
  }
  void note_rep_refusal(RepRefusal why) noexcept { ++rep_refusals_[unsigned(why)]; }
  unsigned last_rep_direct_page_copy_bytes() const noexcept { return last_rep_direct_page_copy_bytes_; }
  bool rep_batch_candidate() const noexcept {
    return repeat_ && start_ip_ == eip && start_cs_ == segments[CS] &&
           ((opcode_&0xfeU)==0xa4||(opcode_&0xfeU)==0xaa||
            (pio_batch_limit_hook&&pio_batch_transfer_hook&&opcode_>=0x6c&&opcode_<=0x6f)) &&
           decoded_.size() >= 2;
  }
  bool scan_loop_batch_candidate() const noexcept {
    if (!page_translation_cache_enabled_ || (opcode_ != 0x75 && opcode_ != 0x72) || !ip_written_ ||
        start_cs_ != segments[CS] || decoded_.size() != 2 || decoded_[0] != opcode_) return false;
    if (opcode_ == 0x72) {
      if (cursor_ <= eip || start_ip_ != cursor_ - 2 || !is_long_mode()) return false;
      const auto length = cursor_ - eip;
      return (decoded_[1] == 0xd9 && length == kBitmapZeroScanBytes) ||
             (decoded_[1] == 0xee && length == kByteRangeScanBytes);
    }
    const auto long_mode = is_long_mode();
    if (!long_mode && ((cr0 & 0x80000001U) != 1 || (efer & 0x400U) || !cache_[CS].big))
      return false;
    const auto length = long_mode ? (decoded_[1] == 0xcf ? kDirectoryEntryScanBytes : 22U) : 17U;
    return decoded_[1] == 0x100U - length && start_ip_ == eip + length - 2 && cursor_ == eip + length;
  }
  unsigned try_scan_loop_batch(unsigned budget) {
    return govern<LaplaceGovernor::Scan>(budget, [&] {
      return execute_scan_loop_batch(budget);
    });
  }
  std::uint64_t scan_loop_iterations() const noexcept { return scan_loop_iterations_; }
  std::uint64_t scan_loop_neon_bytes() const noexcept { return scan_loop_neon_bytes_; }
  std::uint64_t directory_entry_scan_steps() const noexcept { return directory_entry_scan_steps_; }
  std::uint64_t bitmap_zero_scan_steps() const noexcept { return bitmap_zero_scan_steps_; }
  std::uint64_t byte_range_scan_steps() const noexcept { return byte_range_scan_steps_; }
  std::uint64_t byte_range_scan_neon_bytes() const noexcept { return byte_range_scan_neon_bytes_; }
  // The machine must bound this budget by the next device observation. Zero
  // means call step() for the original fault/IO behavior and diagnostics.
  unsigned try_rep_batch(unsigned budget) {
    return govern<LaplaceGovernor::Rep>(budget, [&] {
      return execute_rep_batch(budget);
    });
  }
  bool shift_loop_batch_candidate() const noexcept {
    return opcode_ == 0xe2 && ip_written_ && start_cs_ == segments[CS] &&
           decoded_.size() == 2 && decoded_[0] == 0xe2 && decoded_[1] == 0xfa &&
           eip <= 0xfffa && start_ip_ == eip + 4 && cursor_ == eip + 6 && code_mask() == 0xffff;
  }
  // Keep device observations on their original guest instruction boundaries.
  // Returns only complete shift/rotate/LOOP iterations within the granted budget.
  unsigned try_shift_loop_batch(unsigned step_budget) {
    return govern<LaplaceGovernor::Shift>(step_budget, [&] {
      return execute_shift_loop_batch(step_budget);
    });
  }
  bool zero_loop_batch_candidate() const noexcept {
    if (streaming_fill_loop_candidate() || aligned_fill_loop_candidate()) return true;
    return opcode_ == 0x75 && ip_written_ && start_cs_ == segments[CS] &&
           decoded_.size() == 2 && decoded_[0] == 0x75 && decoded_[1] == 0xf7 &&
           eip <= UINT32_MAX - 8 && start_ip_ == eip + 7 && cursor_ == eip + 9 &&
           !is_real_mode() && !(efer & 0x400U) && cache_[CS].big;
  }
  // max_pages above one lets the long-mode zeroing loop cover a region of
  // whole pages in one transformation. See x86_streaming_zero_loop.inc.
  unsigned try_zero_loop_batch(unsigned step_budget, unsigned max_pages = 1) {
    return govern<LaplaceGovernor::Zero>(step_budget, [&] {
      return execute_zero_loop_batch(step_budget, max_pages);
    });
  }
  // Pages covered by the latest successful try_zero_loop_batch.
  unsigned last_zero_fill_pages() const noexcept { return last_zero_fill_pages_; }
  std::uint64_t streaming_zero_loop_steps() const noexcept { return streaming_zero_loop_steps_; }
  std::uint64_t streaming_pattern_fill_bytes() const noexcept { return streaming_pattern_fill_bytes_; }
  std::uint64_t overlapping_rep_copy_bytes() const noexcept { return overlapping_rep_copy_bytes_; }
  std::uint64_t aligned_fill_loop_steps() const noexcept { return aligned_fill_loop_steps_; }
  bool forward_copy_loop_batch_candidate() const noexcept {
    return opcode_ == 0x7f && ip_written_ && start_cs_ == segments[CS] &&
           decoded_.size() == 2 && decoded_[0] == 0x7f && decoded_[1] == 0xf4 &&
           eip <= UINT32_MAX - 11 && start_ip_ == eip + 10 && cursor_ == eip + 12 &&
           (cr0 & 0x80000001U) == 1 && !(efer & 0x400U) && cache_[CS].big;
  }
  unsigned try_forward_copy_loop_batch(unsigned step_budget) {
    return govern<LaplaceGovernor::Copy>(step_budget, [&] {
      return execute_forward_copy_loop_batch(step_budget);
    });
  }
  bool movntdq_store_batch_candidate() const noexcept {
    const bool adjacent = opcode_ == 0x0fe7 && cursor_ == eip;
    const bool after_arithmetic = (opcode_ == 0x03 || opcode_ == 0xff) &&
        last_movntdq_end_ip_ == start_ip_ && !ip_written_ && cursor_ == eip;
    // The observed streaming fill returns to its first store with JNZ -47.
    const bool backedge = opcode_ == 0x75 && ip_written_ && last_movntdq_end_ip_ == start_ip_ &&
        decoded_.size() == 2 && decoded_[1] == 0xd1 && cursor_ > eip && cursor_ - eip == 47;
    return (adjacent || after_arithmetic || backedge) && page_translation_cache_enabled_ &&
        is_long_mode() && start_cs_ == segments[CS];
  }
  unsigned try_movntdq_store_batch(unsigned budget) {
    return govern<LaplaceGovernor::Stream>(budget, [&] {
      return execute_movntdq_store_batch(budget);
    });
  }
  bool rotate_xor_loop_batch_candidate() const noexcept {
    return opcode_ == 0x75 && ip_written_ && start_cs_ == segments[CS] &&
        cursor_ > eip && cursor_ - eip >= 12 && cursor_ - eip <= 17 &&
        start_ip_ == cursor_ - 2 && decoded_.size() == 2 && cursor_ - eip == 0x100U - decoded_[1] &&
        eip <= last_immediate_rotate_ip_ && last_immediate_rotate_ip_ < start_ip_ && is_long_mode();
  }
  bool affine_ram_rotate_loop_candidate() const noexcept {
    return opcode_ == 0x75 && ip_written_ && start_cs_ == segments[CS] &&
        cursor_ > eip && cursor_ - eip >= 13 && cursor_ - eip <= ether_arm64::Block::kMaxBytes &&
        start_ip_ == cursor_ - 2 && decoded_.size() == 2 && cursor_ - eip == 0x100U - decoded_[1] &&
        eip <= last_variable_rotate_ip_ && last_variable_rotate_ip_ < start_ip_ && is_long_mode();
  }
  std::uint64_t try_affine_ram_rotate_loop(std::uint64_t step_budget) {
    return govern<LaplaceGovernor::Affine>(step_budget, [&] {
      return execute_affine_ram_rotate_loop(step_budget);
    });
  }
  bool wide_multiply_loop_batch_candidate() const noexcept {
    return opcode_ == 0x75 && ip_written_ && start_cs_ == segments[CS] &&
        cursor_ > eip && cursor_ - eip == kWideMultiplyLoopBytes &&
        start_ip_ == cursor_ - 2 && decoded_.size() == 2 && decoded_[1] == 0xe1 &&
        (regs[R9] >> 63) && is_long_mode();
  }
  struct PeChecksumStats {
    std::uint64_t attempts=0, hits=0, steps=0, bytes=0, neon_bytes=0, iterations=0;
    std::uint64_t direct_bytes=0, copied_bytes=0, pages=0, host_ns=0;
    std::uint64_t state_rejects=0, signature_rejects=0, memory_rejects=0;
    std::uint64_t joint_transforms=0, joint_bytes=0, joint_neon_bytes=0, joint_rejects=0, joint_host_ns=0;
    std::uint64_t joint_spans=0;
    unsigned joint_active_qubits=0, joint_state_bytes=0, joint_max_spans=0;
    unsigned max_batch_bytes=0;
  };
  const PeChecksumStats& pe_checksum_stats() const noexcept { return pe_checksum_stats_; }
  bool pe_checksum_loop_batch_candidate() const noexcept {
    return is_long_mode() && opcode_==0x72 && ip_written_ && start_cs_==segments[CS] &&
        cursor_>eip && cursor_-eip==sizeof(pe_checksum::signature) &&
        start_ip_==cursor_-2 && decoded_.size()==2 && decoded_[0]==0x72 && decoded_[1]==0xc9;
  }
  unsigned try_pe_checksum_loop_batch(unsigned budget,
      EtherLoopWork::Clock::time_point deadline = EtherLoopWork::Clock::time_point::max()) {
    return govern<LaplaceGovernor::Checksum>(budget, [&] {
      return execute_pe_checksum_loop_batch(budget, deadline);
    });
  }
  enum class RamProbeReject : unsigned {
    PageBoundary, Alignment, PageAccessedBitClear, TranslationUnavailable, OutsideRam,
    Mmio, UnknownMmioRange, MappedWindow, QuantumBytes, PageNotPresent, PageProtection,
    ReservedPte, GuestTrap, BackendException, Count
  };
  static constexpr std::array<const char*,unsigned(RamProbeReject::Count)> ram_reject_names{
    "page_boundary","alignment","accessed_bit_clear","translation_unavailable","outside_ram",
    "mmio","unknown_mmio_range","mapped_window","quantum_bytes","page_not_present",
    "page_protection","reserved_pte","guest_trap","backend_exception"
  };
  struct Sha256RejectSample {
    const char* operand = nullptr;
    RamProbeReject reason = RamProbeReject::BackendException;
    std::uint64_t rip = 0, linear = 0;
  };
  struct Sha256LoopStats {
    std::uint64_t attempts = 0, batches = 0, blocks = 0, steps = 0, arm_sha2_blocks = 0;
    std::uint64_t signature_rejects = 0, memory_rejects = 0, host_ns = 0;
    std::uint64_t deadline_rejects = 0, cross_page_blocks = 0;
    std::array<std::uint64_t,ram_reject_names.size()> memory_reject_counts{};
    Sha256RejectSample first_memory_reject{};
  };
  const Sha256LoopStats& sha256_loop_stats() const noexcept { return sha256_loop_stats_; }
  bool sha256_loop_batch_candidate() const noexcept {
    return opcode_ == 0x0f85 && ip_written_ && start_cs_ == segments[CS] && cursor_ > eip &&
           cursor_ - eip == sha256_loop::code_size && decoded_.size() == sha256_loop::backedge.size() &&
           start_ip_ == cursor_ - decoded_.size() &&
           std::equal(decoded_.begin(), decoded_.end(), sha256_loop::backedge.begin()) &&
           is_long_mode() && !step_trace_hook && !irq_trace_hook;
  }
  unsigned try_sha256_loop_batch(unsigned budget, EtherLoopWork::Clock::time_point deadline) {
    return govern<LaplaceGovernor::Sha>(budget, [&] {
      return execute_sha256_loop_batch(budget, deadline);
    });
  }
  static constexpr unsigned kMulxAdxChainSteps = 20;
  bool mulx_adx_chain_candidate() const noexcept {
    static constexpr std::array<std::uint8_t,5> head{0xc4,0xe2,0xfb,0xf6,0x19};
    return opcode_==0xc4 && mulx_adx_chains_enabled_ && decoded_.size()==head.size() &&
        std::equal(decoded_.begin(),decoded_.end(),head.begin()) && cursor_==eip &&
        start_cs_==segments[CS] && !ip_written_ && is_long_mode();
  }
  void enable_mulx_adx_chains(bool enabled=true) noexcept { mulx_adx_chains_enabled_=enabled; }
  // A/B control for structural-code reuse only. Guest data is always read anew.
  void enable_mulx_adx_code_cache(bool enabled=true) noexcept { mulx_adx_code_cache_enabled_=enabled; }
  std::uint64_t mulx_adx_chain_batches() const noexcept { return mulx_adx_chain_batches_; }
  std::uint64_t mulx_adx_code_checks() const noexcept { return mulx_adx_code_checks_; }
  std::uint64_t mulx_adx_code_cache_hits() const noexcept { return mulx_adx_code_cache_hits_; }
  unsigned try_mulx_adx_chain(unsigned budget) {
    return govern<LaplaceGovernor::Mulx>(budget, [&] {
      return execute_mulx_adx_chain(budget);
    });
  }
  // ci!SymCryptFdefRawDivMod limb loop with per-backend accounting.
  // Dispatched unless MUNDO_X_CI_MULSUB32_HOOK=0 or a host disables it.
  struct CiMulSub32Stats {
    enum class Reject : unsigned {
      Budget, CpuState, OperandRange, CounterShort, PageEdge, Memory, Alias, PageTables, Joint, Count
    };
    static constexpr std::array<const char*, unsigned(Reject::Count)> reject_names{
      "budget","cpu_state","operand_range","counter_short","page_edge","memory","alias",
      "page_tables","joint"};
    // foreign_loops and code_unreadable are not attempts: the bytes at RIP
    // were another loop, or could not be read as ordinary executable RAM.
    std::uint64_t foreign_loops = 0, code_unreadable = 0;
    std::uint64_t attempts = 0, hits = 0, steps = 0, limbs = 0;
    std::array<std::uint64_t, unsigned(Reject::Count)> rejects{};
    std::array<std::uint64_t, unsigned(RamProbeReject::Count)> memory_reasons{};
    unsigned max_limbs = 0;
    // Laplace committed subsets of hits. A row ending is not a signature.
    std::uint64_t entry_hits = 0, short_grants = 0, single_limbs = 0, row_ends = 0;
    // Subsets of the already charged rows. A pair is two 32-bit limbs.
    std::uint64_t first_entries = 0, sub_pairs = 0, add_pairs = 0;
    // Disjoint from complete limbs. The scalar dispatcher can execute
    // either side of an interruptible split.
    std::uint64_t prefixes = 0, suffixes = 0, piece_steps = 0;
    std::array<std::uint64_t,4> power_rows{};
    std::uint64_t triangles=0,diagonals=0,square_part_steps=0;
    std::uint64_t power_steps() const noexcept {
      return square_part_steps+115*triangles+82*diagonals+ci_power::cost*(power_rows[0]+power_rows[1]+power_rows[2]+power_rows[3]);
    }
    // Accumulation and correction are separate operators, never CI subtractions.
    std::uint64_t conversions = 0, converted_words = 0;
    std::uint64_t conversion_steps() const noexcept { return 7 * converted_words; }
    std::uint64_t products = 0, product_limbs = 0, corrections = 0, correction_limbs = 0;
    std::uint64_t word_steps() const noexcept { return 11 * product_limbs + 9 * correction_limbs; }
    // Largest grant too short for the selected implementation.
    unsigned largest_rejected_budget = 0;
    std::uint64_t laplace_rows = 0, laplace_limbs = 0;
    mundo_x::crypto_detail::CryptoStats joint;
    std::uint64_t misses() const noexcept { return attempts - hits; }
    CiMulSub32Stats& operator+=(const CiMulSub32Stats& other) noexcept {
      foreign_loops += other.foreign_loops; code_unreadable += other.code_unreadable;
      attempts += other.attempts; hits += other.hits; steps += other.steps; limbs += other.limbs;
      for (unsigned i = 0; i < rejects.size(); ++i) rejects[i] += other.rejects[i];
      for (unsigned i = 0; i < memory_reasons.size(); ++i) memory_reasons[i] += other.memory_reasons[i];
      max_limbs = std::max(max_limbs, other.max_limbs);
      largest_rejected_budget = std::max(largest_rejected_budget, other.largest_rejected_budget);
      laplace_rows += other.laplace_rows; laplace_limbs += other.laplace_limbs;
      triangles+=other.triangles;diagonals+=other.diagonals;square_part_steps+=other.square_part_steps;
      for(unsigned i=0;i<4;++i)power_rows[i]+=other.power_rows[i];
      prefixes += other.prefixes; suffixes += other.suffixes; piece_steps += other.piece_steps;
      first_entries += other.first_entries;
      conversions += other.conversions; converted_words += other.converted_words;
      sub_pairs += other.sub_pairs; add_pairs += other.add_pairs;
      entry_hits += other.entry_hits; short_grants += other.short_grants;
      single_limbs += other.single_limbs; row_ends += other.row_ends;
      products += other.products; product_limbs += other.product_limbs;
      corrections += other.corrections; correction_limbs += other.correction_limbs;
      joint.ops += other.joint.ops; joint.limbs += other.joint.limbs; joint.tiles += other.joint.tiles;
      joint.host_ns += other.joint.host_ns; joint.rejects += other.joint.rejects;
      joint.active_qubits = std::max(joint.active_qubits, other.joint.active_qubits);
      return *this;
    }
  };
  const CiMulSub32Stats& ci_mulsub32_stats() const noexcept { return ci_mulsub32_stats_; }
  // Cheap shape only: a taken 2-byte JNE whose target is 51 bytes back.
  bool ci_mulsub32_loop_shape() const noexcept {
    return opcode_ == 0x75 && ip_written_ && start_cs_ == segments[CS] && cursor_ > eip &&
        cursor_ - eip == 51 && start_ip_ == cursor_ - 2 && decoded_.size() == 2 &&
        decoded_[1] == 0xcd && is_long_mode();
  }
  unsigned try_ci_mulsub32_loop_batch(unsigned budget) {
    return govern<LaplaceGovernor::CiRow>(budget, [&] {
      return execute_ci_mulsub32_loop_batch(budget);
    });
  }
  static constexpr bool kCiMulSub32HookCompiled = MUNDO_X_CI_MULSUB32_HOOK != 0;
  void enable_ci_mulsub32_hook(bool enabled = true) noexcept { ci_mulsub32_hook_enabled_ = enabled; }
  bool ci_mulsub32_hook_enabled() const noexcept { return ci_mulsub32_hook_enabled_; }
  // The remembered address is a scheduling hint only. Execution must still
  // validate the current translation, code identity, operands and each span.
  bool ci_laplace_head() const noexcept {
    // The observed RVA in 19041 ends in 0x0f6 even under ASLR. This is
    // only a low-cost invitation to verify every byte BEFORE iteration 1.
    // Other images and relocated test loops still learn via a taken JNE.
    const bool known = eip == ci_verified_head_ && ci_verified_head_ != UINT64_MAX;
    if (!known && ((eip & 4095U) != 0x0f6 || !regs[R15] || regs[R15]>1024 ||
                   regs[R8]>1 || ((regs[EBX]|regs[R9])>>32))) return false;
    return ci_mulsub32_hook_enabled_ && laplace_arithmetic() && is_long_mode();
  }
  unsigned ci_piece_offset() const noexcept {
    if (ci_verified_head_ == UINT64_MAX) return 0;
    const auto offset = eip - ci_verified_head_;
    return (offset == 12 || offset == 24) && laplace_arithmetic() && is_long_mode()
        ? unsigned(offset) : 0;
  }
  bool ci_power_candidate() const noexcept {
    return ci_power::hint(eip) && kCiMulSub32HookCompiled && ci_mulsub32_hook_enabled_ &&
           mulx_adx_chains_enabled_ && laplace_arithmetic() && is_long_mode() && cpl()==0;
  }
  // Yield only after earlier work in this slice. No IRQ or timer grant
  // is extended and the next turn starting here must still make progress.
  bool ci_power_short_turn(unsigned remaining) {
    return remaining<30 && ci_power_candidate() && remaining<ci_power::unit(ci_power::hint(eip))
        && ci_power_verified_entry();
  }
  bool ci_mulsub32_loop_candidate() const noexcept {
    return ci_mulsub32_hook_enabled_ &&
        (ci_mulsub32_loop_shape() || ci_laplace_head() || ci_piece_offset() || ci_power_candidate());
  }
  unsigned try_ci_dispatch(unsigned budget) {
    if (budget>=ci_power::min_cost && ci_power_candidate()) {
      const auto n=govern<LaplaceGovernor::CiRow>(budget,[&]{return execute_ci_power(budget);});
      if (n) return n;
    }
    const auto offset=ci_piece_offset();
    if (offset || (budget>=4 && budget<16 && laplace_arithmetic())) {
      const auto steps=govern<LaplaceGovernor::CiRow>(budget, [&] {
        return execute_ci_piece(budget,offset);
      });
      if (steps || offset) return steps;
    }
    return try_ci_mulsub32_loop_batch(budget);
  }
  bool laplace_word_loop_candidate() const noexcept {
    if (opcode_ != 0x75 || !ip_written_ || decoded_.size() != 2 ||
        (decoded_[1] != 0xd9 && decoded_[1] != 0xdd && decoded_[1] != 0xec)) return false;
    if (decoded_[1]==0xec && regs[R14]-regs[EDX]>256 && regs[EBX]-regs[EAX]>256) return false;
    return ci_mulsub32_hook_enabled_ && laplace_arithmetic() && is_long_mode() &&
           start_cs_ == segments[CS] && cursor_ > eip && start_ip_ == cursor_ - 2 &&
           cursor_ - eip == 256u - decoded_[1];
  }
  unsigned try_laplace_word_loop(unsigned budget);
  bool counter_loop_batch_candidate() const noexcept {
    return ci_mulsub32_loop_candidate() || laplace_word_loop_candidate() || generic_counter_loop_batch_candidate();
  }
  bool generic_counter_loop_batch_candidate() const noexcept {
    if (!ip_written_ || start_cs_ != segments[CS] || cursor_ <= eip) return false;
    const unsigned branch_bytes = opcode_ == 0x75 ? 2 : opcode_ == 0x0f85 ? 6 : 0;
    if (!branch_bytes || decoded_.size() != branch_bytes || start_ip_ != cursor_ - branch_bytes)
      return false;
    const auto length = cursor_ - eip;
    if (length >= 12 && length <= 17 && rotate_xor_loop_batch_candidate()) return true;
    if (length >= 17) {
      if (!is_long_mode()) return false;
      if (sse_copy_loop_tail(length, branch_bytes) ||
          (length == kWideMultiplyLoopBytes && wide_multiply_loop_batch_candidate())) return true;
      if (length > ether_arm64::Block::kMaxBytes ||
          last_relative_call_return_ip_ <= eip || last_relative_call_return_ip_ >= start_ip_) return false;
      const auto counter_bytes = start_ip_ - last_relative_call_return_ip_;
      return counter_bytes >= 3 && counter_bytes <= 7;
    }
    if (branch_bytes != 2 || decoded_[0] != 0x75 || length != 0x100U - decoded_[1]) return false;
    const bool supported_length = (length >= 3 && length <= 7) ||
        ((length == 9 || length == 10) && is_long_mode());
    return supported_length && eip <= code_mask() - length;
  }
  // The machine supplies a budget up to the next device observation.
  // The returned count is the number of equivalent x86 instructions retired.
  std::uint64_t try_counter_loop_batch(std::uint64_t step_budget) {
    return govern<LaplaceGovernor::Counted>(step_budget, [&] {
      return execute_counter_loop_batch(step_budget);
    });
  }
  static constexpr unsigned kMaxDecodedRegisterBatchSteps = 32'768;
  struct StateVectorInterpreterStats {
    std::uint64_t steps = 0, projected_steps = 0;
    std::uint64_t blocks = 0, decoded_steps = 0, bitwise_projected_steps = 0;
    unsigned largest_decoded_batch_steps = 0;
    void add(const StateVectorInterpreterStats& other) noexcept {
      steps += other.steps;
      projected_steps += other.projected_steps;
      blocks += other.blocks;
      decoded_steps += other.decoded_steps;
      bitwise_projected_steps += other.bitwise_projected_steps;
      largest_decoded_batch_steps = std::max(largest_decoded_batch_steps, other.largest_decoded_batch_steps);
    }
  };
  const StateVectorInterpreterStats& state_vector_interpreter_stats() const noexcept {
    return state_vector_interpreter_stats_;
  }
  bool state_vector_batch_candidate() const noexcept {
    if (rejected_register_loop_ && rejected_register_loop_->rip == eip &&
        rejected_register_loop_->cr3 == cr3 && rejected_register_loop_->cs == segments[CS] &&
        instructions - rejected_register_loop_->steps < 256) return false;
    return ip_written_ && start_cs_ == segments[CS] && eip < start_ip_ &&
        start_ip_ < cursor_ && cursor_ - eip <= ether_arm64::Block::kMaxBytes &&
        ((opcode_ & 0xfff0U) == 0x70 || (opcode_ & 0xfff0U) == 0x0f80 ||
         opcode_ == 0xeb || opcode_ == 0xe9);
  }
  enum class JointStop : unsigned {
    None, State, Layout, Code, DifferentBytes, Decode, Memory, Branch, Observer,
    Deduction, Plan, Rounds, Deadline, Alias, Width, Count
  };
  struct JointResult {
    JointStop stop = JointStop::None;
    unsigned mask = 0, detached = 0, read_steps = 0, fill_steps = 0, fill_bytes = 0;
    unsigned first_byte = 256, stream_steps = 0, split_lanes = 0, single_lanes = 0;
    unsigned steps = 0, projected = 0, bsp = 0, lanes = 0;
    unsigned squares = 0, reference = 0, levels = 0;
  };
  bool joint_candidate() const noexcept {
    return laplace_connected() && state_vector_batch_candidate() && ram_lane_capable() &&
        is_long_mode() && a20_enabled && !transaction_ && !interrupt_shadow_ &&
        !on_ram_lane() && !(eflags & (TF | 0x20000U | 0x10000U)) && !(dr7_ & 0xffU) &&
        (cpl() == 0 || cpl() == 3);
  }
  static JointResult try_joint_law(Cpu* const* lanes, unsigned count, unsigned budget,
                                   EtherLoopWork::Clock::time_point deadline, bool partition=false);
  static JointResult try_joint_frontier(Cpu* const* lanes, unsigned count, unsigned budget,
                                        EtherLoopWork::Clock::time_point deadline);
  bool joint_fill_hint() const noexcept {
    // The ordinary single-CPU accelerator requires two complete iterations.
    // The wave can also retire the last one. Full bytes are checked below.
    return opcode_==0x75 && ip_written_ && cursor_>eip && start_ip_==cursor_-2 &&
           ((cursor_-eip==kAlignedFillLoopBytes && regs[R9]) ||
            (cursor_-eip==kStreamingFillLoopBytes && regs[EDX] && regs[EAX]==kStreamingFillIterationBytes));
  }
  // Use the same ownership as step() and stop at the caller's device boundary.
  unsigned try_state_vector_batch(unsigned budget, EtherLoopWork::Clock::time_point deadline =
      EtherLoopWork::Clock::time_point::max());
  unsigned try_register_projection(unsigned budget, EtherLoopWork::Clock::time_point deadline =
      EtherLoopWork::Clock::time_point::max()) {
    return govern<LaplaceGovernor::Projection>(budget, [&] {
      return execute_register_projection(budget, deadline);
    });
  }
  std::uint16_t reg16(unsigned r) const { check_register(r); return std::uint16_t(regs[r]); }
  void set_reg16(unsigned r, std::uint16_t value) {
    check_register(r); regs[r] = (regs[r] & ~std::uint64_t{0xffff}) | value;
  }
  std::uint8_t reg8(unsigned r) const {
    if (r >= 8) throw std::out_of_range("legacy byte register index");
    return std::uint8_t(regs[r & 3U] >> (r < 4 ? 0 : 8));
  }
  void set_reg8(unsigned r, std::uint8_t value) {
    if (r >= 8) throw std::out_of_range("legacy byte register index");
    const unsigned shift = r < 4 ? 0 : 8;
    auto& target = regs[r & 3U];
    target = (target & ~(std::uint64_t{0xff} << shift)) | (std::uint64_t(value) << shift);
  }
  bool is_long_mode() const { return (efer & 0x400) && cache_[CS].long_code; }
  bool is_real_mode() const { return !(cr0 & 1); }
  std::uint32_t real_mode_segment_address(unsigned segment, std::uint16_t offset) const {
    return std::uint32_t(segment_linear(segment, offset, 1, Access::Read));
  }
  void load_real_data_segment(unsigned segment, std::uint16_t selector) {
    if (!is_real_mode() || segment >= segments.size() || segment == CS)
      fail("BIOS data segment requires real mode", FaultCode::InvalidInstruction);
    reload_real_segment(segment, selector);
  }
  unsigned cpl() const {
    return is_real_mode() || cache_[CS].inherited_from_real_mode
        ? 0U : unsigned(segments[CS] & 3U);
  }
  const char* mode_name() const {
    if (is_real_mode()) return cache_[CS].big ? "real32" : "real16";
    if (is_long_mode()) return "long64";
    if (efer & 0x400) return cache_[CS].big ? "compat32" : "compat16";
    return cache_[CS].big ? "protected32" : "protected16";
  }
  bool flag(std::uint32_t bit) const {
    if (ether_lazy_flags_.pending() & bit) materialize_ether_flags(bit);
    return (eflags & bit) != 0;
  }
  void set_flag(std::uint32_t bit, bool value) {
    // Keep the interpreter/eager return path free of telemetry stores when
    // there is no pending producer to supersede.
    if (ether_lazy_flags_.pending() & bit)
      ether_arm64_stats_.lazy_flags_overwritten += ether_lazy_flags_.discard(bit);
    if (value) eflags |= bit; else eflags &= ~bit;
    eflags |= 2;
  }
  struct UnimplementedUd {
    std::uint16_t opcode = 0, cs = 0;
    std::uint64_t rip = 0, count = 0;
    std::array<std::uint8_t, 15> bytes{};
    std::uint8_t length = 0;
    std::string reason;
  };
  static constexpr unsigned kUnimplementedUdKinds = 16;
  // Encodings that this processor does not implement reached the guest as #UD.
  // The diagnostic names each distinct one (opcode and privilege) and counts it.
  const std::array<UnimplementedUd, kUnimplementedUdKinds>& unimplemented_ud() const noexcept { return unimplemented_ud_; }
  std::uint64_t unimplemented_ud_total() const noexcept { return unimplemented_ud_total_; }
  void note_unimplemented_ud(const std::string& reason) noexcept {
    ++unimplemented_ud_total_;
    const auto cs = start_cs_;
    for (auto& e : unimplemented_ud_)
      if (e.count && e.opcode == opcode_ && (e.cs & 3U) == (cs & 3U)) { ++e.count; return; }
    for (auto& e : unimplemented_ud_)
      if (!e.count) {
        e.opcode = opcode_; e.cs = cs; e.rip = start_ip_; e.count = 1;
        e.length = std::uint8_t(std::min<std::size_t>(decoded_.size(), e.bytes.size()));
        std::copy_n(decoded_.begin(), e.length, e.bytes.begin());
        try { e.reason = reason; } catch (...) {}
        return;
      }
  }
  [[noreturn]] void fail(const std::string& reason,
                         FaultCode code = FaultCode::HostError, std::uint32_t error = 0) const {
    Trap trap{code, reason};
    trap.error = error;
    throw trap;
  }

  // Physical BUS accesses: A20 masking applies. Direct memory[] access is for
  // host image loading and bypasses CPU bus semantics and the write journal.
  bool try_read_ram_block(std::uint64_t address, std::uint8_t* data, unsigned bytes) const {
    if (!bulk_ram_range(address, bytes)) return false;
    memory.read_block(bus_address(address), data, bytes);
    return true;
  }
  // Read from an already quiescent snapshot. The range-claim predicate is a
  // pure address-map query; no device read/write hooks are ever invoked.
  // A machine with an unverified MMIO map is rejected conservatively.
  DiagnosticReadStatus diagnostic_read_physical(std::uint64_t address,
      std::uint8_t* data, std::size_t bytes) const noexcept {
    if (bytes > kDiagnosticReadMaxBytes || (bytes && !data) ||
        (bytes && address > UINT64_MAX - (bytes - 1))) return DiagnosticReadStatus::InvalidRange;
    if (!bytes) return address <= memory.size() ? DiagnosticReadStatus::Ok : DiagnosticReadStatus::InvalidRange;
    const auto bus = bus_address(address);
    if (bus >= memory.size() || bytes > memory.size() - bus ||
        bus_address(address + bytes - 1) != bus + bytes - 1) return DiagnosticReadStatus::InvalidRange;
    if (mmio_claim_hook) {
      try {
        if (!mmio_range_claim_hook || mmio_range_claim_hook(bus, bytes))
          return DiagnosticReadStatus::DeviceOrUnverified;
      } catch (...) { return DiagnosticReadStatus::DeviceOrUnverified; }
    }
    try { return memory.diagnostic_peek_ram_block(bus, data, bytes); }
    catch (...) { return DiagnosticReadStatus::DecodeFailed; }
  }
  unsigned diagnostic_physical_address_bits() const noexcept { return physical_address_bits_; }
  std::uint64_t diagnostic_lstar() const noexcept { return system_call_msrs_.lstar; }
  std::uint64_t diagnostic_exception_deliveries() const noexcept { return diagnostic_exception_deliveries_; }
  // Instructions retired by step(), by opcode: one-byte opcodes at their own
  // value, the 0F map at 256 plus its second byte (0F 38 and 0F 3A each as
  // one entry, C4 and C5 for VEX). Translated blocks and loop operators do
  // not pass through step(), so this is what the interpreter is left with.
  const retirement::ExecutionContexts& scalar_contexts() const noexcept { return scalar_contexts_; }
  // The scheduler has already limited this dispatch to fewer than two steps.
  void note_short_ether_grant() noexcept {
    if (ether_arm64_block_candidate()) decline_scalar(Fallback::InsufficientGrant);
  }
  // MMIO callbacks may service several bytes for one instruction. A fault drops its marks.
  void note_guest_gpu_access() noexcept { pending_gpu_access_ = true; }
  void note_guest_ipi_command() noexcept { pending_ipi_command_ = true; }

  // Per-boot ledgers survive a processor INIT/SIPI within the same boot.
  void reset_boot_family_counters() noexcept {
    batch_families_ = {};
    scalar_families_ = {};
    scalar_fallbacks_ = {};
    pending_fallback_.reason = retirement::ScalarFallback::NoOrdinaryAttempt;
    scalar_law_minimum_ = {};
    interpreted_opcodes_ = {};
    retired_escapes_ = {};
    scalar_contexts_ = {};
    pending_gpu_access_ = pending_ipi_command_ = false;
    evolution_stats_ = {};
    laplace_stats_ = {};
    observed_loop_ = {};
  }
  const retirement::BatchTotals& batch_families() const noexcept { return batch_families_; }
  const retirement::ScalarFallbackTotals& scalar_fallbacks() const noexcept { return scalar_fallbacks_; }
  const retirement::Counts& scalar_families() const noexcept { return scalar_families_; }
  const retirement::Counts& scalar_law_minimum() const noexcept { return scalar_law_minimum_; }
  const retirement::Escapes& retired_escapes() const noexcept { return retired_escapes_; }
  retirement::BlockTotals translated_families() const noexcept {
#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
    if (ether_arm64_cache_) return ether_arm64_cache_->family_totals();
#endif
    return {};
  }
  ether_arm64::GenerationHistogram jit_generation_histogram() const noexcept {
#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
    if (ether_arm64_cache_) return ether_arm64_cache_->generation_totals();
#endif
    return {};
  }
  // Guest steps one translated dispatch (a native chain, or a run of blocks)
  // may retire before it returns to the scheduler, which polls devices and
  // interrupts between dispatches. Callers bound it further by device time.
  inline static std::atomic<unsigned> ether_chain_steps_{64};
  static unsigned ether_chain_steps() noexcept { return ether_chain_steps_.load(std::memory_order_relaxed); }
  // Whether memory blocks link into native chains (serialized processor only).
  // Off by default: on ARM64 the chain guard's retirement cost about what it
  // saved (Linux boot and CPU test within ±2 %). Kept for measurement.
  inline static std::atomic<bool> ether_memory_chains_{false};
  // Laplace director (level 2 by default): when Éter declines a lone instruction it
  // can read (a RET, a jump, the one good instruction before an unsupported
  // one), the interpreter runs it inside the same dispatch and translated code
  // continues. Anything that touches a device, changes IF, halts or pauses
  // still returns to the scheduler, which polls devices and interrupts.
  // Level 2 (wide) also runs an instruction Éter cannot read at all, unless it
  // is one the scheduler must handle (I/O, interrupts, system registers,
  // far transfers, REP strings, HLT, PAUSE): see director_plain_form().
  // Measured on ARM64 (Neoverse N2, phone engine, one thread, Linux boot and
  // CPU test, Dec 2026, two interleaved rounds, same md5): off 7.38 / 6.49 M
  // steps/s; level 1 +1.8 % / +4.2 %; level 2 +6.6 % / +13.9 %.
  inline static std::atomic<unsigned> laplace_director_{2};
  // Whether a block Éter already declined skips the dispatch (see
  // ether_arm64_known_decline). Off by default: measured interleaved on ARM64,
  // the CPU test was 5 % faster but the boot 6 % slower (the check costs a
  // cache miss on every dispatch). Kept switchable for measurement.
  inline static std::atomic<bool> ether_known_declines_{false};
  static void set_ether_known_declines(bool enabled) noexcept {
    ether_known_declines_.store(enabled, std::memory_order_relaxed);
  }
  static bool ether_memory_chains() noexcept { return ether_memory_chains_.load(std::memory_order_relaxed); }
  static bool laplace_director() noexcept { return laplace_director_.load(std::memory_order_relaxed) != 0; }
  static unsigned laplace_director_level() noexcept { return laplace_director_.load(std::memory_order_relaxed); }
  static void set_laplace_director_level(unsigned level) noexcept {
    laplace_director_.store(std::min(level, 2U), std::memory_order_relaxed);
  }
  // An instruction the Laplace director may run inside a dispatch even though
  // Éter cannot read it: anything but what the scheduler must see at once.
  // Decodes only legacy prefixes, REX and the opcode; an unknown or truncated
  // form is refused.
  // RAM lane (lane_bus.hpp). The board runs this processor without the control
  // bus inside a RamLane scope. RAM it may touch is read and written directly;
  // devices, MSRs, interrupts, guest exceptions and changes to the memory map
  // throw LaneEscalation, the instruction is undone and the board repeats it
  // under the bus.
  class RamLane {
   public:
    explicit RamLane(Cpu& cpu) noexcept : cpu_(cpu) { cpu_.ram_lane_ = true; }
    ~RamLane() { cpu_.ram_lane_ = false; }
    RamLane(const RamLane&) = delete;
    RamLane& operator=(const RamLane&) = delete;
   private:
    Cpu& cpu_;
    RamLaneScope scope_;
  };
  bool on_ram_lane() const noexcept { return ram_lane_; }
  bool ram_lane_capable() const noexcept {
    return !fault && !halted && !oracle_before_step && !oracle_after_step && !step_trace_hook &&
           !irq_trace_hook && !probe_user_retirement_ && !boot_scalar_timing_;
  }
  void lane_board() const {
    if (ram_lane_) throw LaneEscalation{};
  }
  static bool director_plain_form(const std::uint8_t* b, unsigned n, bool long_mode) noexcept {
    unsigned i = 0;
    bool rep = false;
    for (; i < n; ++i) {
      const auto x = b[i];
      if (x == 0xf2 || x == 0xf3) { rep = true; continue; }
      if (x == 0x66 || x == 0x67 || x == 0xf0 || x == 0x2e || x == 0x36 || x == 0x3e || x == 0x26 ||
          x == 0x64 || x == 0x65) continue;
      break;
    }
    if (long_mode && i < n && (b[i] & 0xf0) == 0x40) ++i;  // REX
    if (i >= n) return false;
    const auto op = b[i];
    if (op != 0x0f) {
      switch (op) {
        case 0xf4: case 0xfa: case 0xfb: case 0x9d: case 0xcf: case 0xcc: case 0xcd: case 0xce: case 0xf1:
        case 0xe4: case 0xe5: case 0xe6: case 0xe7: case 0xec: case 0xed: case 0xee: case 0xef:
        case 0x6c: case 0x6d: case 0x6e: case 0x6f: case 0x8e: case 0x9a: case 0xea: case 0xca: case 0xcb:
        case 0xc4: case 0xc5: case 0x62: case 0x8f:  // VEX, EVEX and XOP forms: refuse
          return false;
        case 0x90: return !rep;  // PAUSE (F3 90) yields the processor
        default: break;
      }
      // REP/REPNE string operations keep their own batch operator.
      if (rep && (op == 0xa4 || op == 0xa5 || op == 0xa6 || op == 0xa7 || (op >= 0xaa && op <= 0xaf))) return false;
      return true;
    }
    if (i + 1 >= n) return false;
    const auto op2 = b[i + 1];
    switch (op2) {
      case 0x00: case 0x01: case 0x05: case 0x06: case 0x07: case 0x08: case 0x09: case 0x0b:
      case 0x20: case 0x21: case 0x22: case 0x23: case 0x30: case 0x32: case 0x33: case 0x34: case 0x35:
      case 0x37: case 0x78: case 0x79: case 0xa2: case 0xaa:
        return false;
      default: return true;
    }
  }
  // Of the steps the last try_ether_arm64_block() returned, those the interpreter ran.
  unsigned last_director_steps() const noexcept { return last_director_steps_; }
  static void set_laplace_director(bool enabled) noexcept {
    laplace_director_.store(enabled ? 1U : 0U, std::memory_order_relaxed);
  }
  static void set_ether_memory_chains(bool enabled) noexcept {
    ether_memory_chains_.store(enabled, std::memory_order_relaxed);
  }
  // Diagnostics and A/B measurement: at least 2 steps, at most 4096.
  static void set_ether_chain_steps(unsigned steps) noexcept {
    ether_chain_steps_.store(std::clamp(steps, 2U, 4096U), std::memory_order_relaxed);
  }
  static constexpr unsigned kInterpretedOpcodes = 512;
  const std::array<std::uint64_t, kInterpretedOpcodes>& interpreted_opcodes() const noexcept {
    return interpreted_opcodes_;
  }
  // The exact instructions Éter declined to start or to finish a block with:
  // up to four leading bytes (prefixes included) and the cause. Bounded; a
  // full table counts the rest as dropped. Diagnostics only: one decline in
  // kSampleEvery is recorded, so the counts estimate steps in those units.
  struct UntranslatedForms {
    static constexpr unsigned kSlots = 1024, kProbes = 16, kSampleEvery = 8;
    unsigned countdown = 0;
    struct Slot { std::uint64_t key = 0, steps = 0; };
    std::array<Slot, kSlots> slots{};
    std::uint64_t dropped = 0;
    // key: cause + 1 in bits 40..47, byte count in bits 32..39, bytes in 0..31 (first byte highest).
    void note(unsigned cause, const std::uint8_t* bytes, unsigned count) noexcept {
      count = count < 4 ? count : 4;
      std::uint64_t key = (std::uint64_t(cause + 1) << 40) | (std::uint64_t(count) << 32);
      for (unsigned i = 0; i < count; ++i) key |= std::uint64_t(bytes[i]) << (24 - 8 * i);
      auto index = unsigned((key * 0x9e3779b97f4a7c15ULL) >> 54) % kSlots;
      for (unsigned probe = 0; probe < kProbes; ++probe, index = (index + 1) % kSlots) {
        auto& slot = slots[index];
        if (slot.key == key || !slot.key) { slot.key = key; ++slot.steps; return; }
      }
      ++dropped;
    }
  };
  const UntranslatedForms& untranslated_forms() const noexcept { return untranslated_forms_; }
  int diagnostic_last_exception_vector() const noexcept { return diagnostic_last_exception_vector_; }

  // Firmware services can validate an EFI buffer without raising a guest fault or setting PTE bits.
  // An entry to ring 3 only arms the probe. Its identity is read under
  // the guest bus for the first instruction or batch that actually retires.
  struct UserExecution {
    unsigned identity = 0;
    std::uint64_t cr3 = 0, step = 0;
  };
  using UserExecutionProbe = unsigned (*)(Cpu&) noexcept;
  const UserExecution& user_execution() const noexcept { return user_execution_; }
  void configure_user_execution_probe(UserExecutionProbe probe, const std::atomic<bool>* enabled) noexcept {
    user_execution_probe_ = probe;
    user_probe_enabled_ = enabled;
    reset_user_execution_probe();
  }
  void refresh_user_execution_probe() noexcept {
    if (probe_user_retirement_ || user_execution_.identity || !is_long_mode() || cpl() != 3) return;
    if (last_user_probe_cr3_ == cr3 && instructions - last_user_probe_step_ < 4096) return;
    prepare_user_execution_probe();
  }
  void prepare_user_execution_probe() noexcept {
    const bool eligible = !user_execution_.identity && user_execution_probe_ && is_long_mode() &&
                          cpl() == 3 && !halted && !fault;
    probe_user_retirement_ = eligible && user_probe_enabled_->load(std::memory_order_acquire);
    await_user_probe_gate_ = eligible && !probe_user_retirement_;
  }
  // An AP can enter user mode before the BSP exits firmware. Admit an
  // already-running context only at the start of an actual bus-owned grant.
  // An off-bus frame prepared before the handoff cannot attest earlier work.
  void admit_user_execution_probe() noexcept {
    if (await_user_probe_gate_ && user_probe_enabled_->load(std::memory_order_acquire)) {
      probe_user_retirement_ = is_long_mode() && cpl() == 3;
      await_user_probe_gate_ = false;
    }
  }
  void disable_user_execution_probe() noexcept {
    user_execution_probe_ = nullptr;
    user_probe_enabled_ = nullptr;
    probe_user_retirement_ = await_user_probe_gate_ = false;
  }
  std::optional<std::uint64_t> firmware_ram_page(std::uint64_t linear, unsigned bytes, bool write) {
    if (!bytes || bytes > 4096 - (linear & 0xfffU)) return std::nullopt;
    try {
      const auto address = translate<true>(linear, write ? Access::Write : Access::Read);
      if (address == UINT64_MAX || !bulk_ram_range(address, bytes)) return std::nullopt;
      return bus_address(address);
    } catch (const Trap&) {
      return std::nullopt;
    }
  }
  bool try_write_ram_block(std::uint64_t address, const std::uint8_t* data, unsigned bytes) {
    if (!bulk_ram_range(address, bytes)) return false;
    const auto physical = bus_address(address);
    if (transaction_) {
      // Capture the original RAM and commit the store in one backing pass.
      const auto position = block_journal_bytes_.size();
      block_journal_bytes_.resize(position + bytes);
      block_journal_.push_back({physical, journal_.size(), position, 0});
      memory.write_ram_block_with_previous(physical, data, block_journal_bytes_.data() + position, bytes);
      block_journal_.back().count = bytes;
      return true;
    }
    memory.write_block(physical, data, bytes);
    return true;
  }
  std::size_t reference_committed_media(std::uint64_t address, std::uint64_t offset,
                                        const std::uint8_t* data, unsigned bytes) {
    if (transaction_ || !bulk_ram_range(address, bytes)) return 0;
    return memory.reference_media_transfer(bus_address(address), offset, data, bytes);
  }
  std::uint8_t read8(std::uint64_t address) const {
    const auto bus=bus_address(address);
    if (mmio_claim_hook && may_decode_device(bus) && mmio_claim_hook(bus)) {
      lane_board();
      ++device_touches_;  // the Laplace director ends its run after any device access
      const BootScalarTiming::Scope sample(boot_scalar_timing_, BootTimePart::GuestIo);
      if (mmio_read_hook) {
        const auto byte=mmio_read_hook(bus);
        if (byte) return *byte;
      }
      fail_unsupported_mmio(bus, 1, false);
    }
    return memory[physical_index(address)];
  }
  std::uint16_t read16(std::uint64_t address) const { return std::uint16_t(read_physical(address, 2)); }
  std::uint32_t read32(std::uint64_t address) const { return std::uint32_t(read_physical(address, 4)); }
  std::uint64_t read64(std::uint64_t address) const { return read_physical(address, 8); }
  void write8(std::uint64_t address, std::uint8_t value) {
    const auto bus=bus_address(address);
    if (mmio_claim_hook && may_decode_device(bus) && mmio_claim_hook(bus)) {
      lane_board();
      ++device_touches_;  // the Laplace director ends its run after any device access
      const BootScalarTiming::Scope sample(boot_scalar_timing_, BootTimePart::GuestIo);
      if (!mmio_write_hook || !mmio_write_hook(bus,value))
        fail_unsupported_mmio(bus, 1, true);
      return; // device-side MMIO writes cannot be reversed by RAM journaling
    }
    const auto index = physical_index(address);
    if (memory.compact_writes_enabled() && bulk_ram_range(address, 1)) {
      write_ram_word(index, 1, value);
      return;
    }
    memory.prepare_write(index, 1);
    if (transaction_) journal_.push_back({index, {memory.read_byte(index)}, 1});
    memory.write_byte(index, value);
  }
  void write16(std::uint64_t address, std::uint16_t value) { write_physical(address, 2, value); }
  void write32(std::uint64_t address, std::uint32_t value) { write_physical(address, 4, value); }
  void write64(std::uint64_t address, std::uint64_t value) { write_physical(address, 8, value); }
  std::uint32_t linear(std::uint16_t segment, std::uint32_t offset,
                       unsigned bytes = 1) const {
    if (bytes == 0 || std::uint64_t(offset) + bytes > 0x10000ULL)
      fail("real-mode segment limit (64 KiB) exceeded", FaultCode::SegmentLimit);
    return (std::uint32_t(segment) << 4U) + offset;
  }

  StepResult step() { return step_observed(retirement::ScalarFallback::NoOrdinaryAttempt); }

 private:
  StepResult step_observed(retirement::ScalarFallback source) {
    const auto fallback = take_scalar_fallback(source);
    const auto sampled_at = laplace_mode_ != LaplaceCycleMode::Off && source != Fallback::CanonicalLawTail
        ? dispatch_.start_scalar() : 0;
    // Interpreter reads include PUSHF/LAHF, exceptions and helpers that take
    // an entire flags image. Never expose a native descriptor to that path.
    materialize_ether_flags();
    if (fault) return StepResult::Faulted;
    if (halted) return StepResult::Halted;
    failed_idt_count_ = 0;
    // Declared first, so it runs after every other guard of this step.
    const bool oracle = oracle_before_step && is_long_mode() && cpl() == 3;
    if (oracle) {
      try { oracle_before_step(*this); } catch (...) {}
    }
    struct OracleAfter {
      Cpu& cpu;
      bool on;
      ~OracleAfter() noexcept {
        if (!on || !cpu.oracle_after_step) return;
        try { cpu.oracle_after_step(cpu); } catch (...) {}
      }
    } oracle_after{*this, oracle};
    struct FinishBulkWrites {
      MemoryFabric& memory;
      ~FinishBulkWrites() noexcept { memory.finish_bulk_writes(); }
    } bulk_writes{memory};
    const auto memory_writes = memory.pin_writes();
    if (wim_stop_ && eip==wim_stop_ && wim_step()) return StepResult::Executed;
    if (laplace_codec_stop(eip) && laplace_codec_step()) return StepResult::Executed;
    auto before = snapshot(false);
    admit_user_execution_probe();
    // SYSCALL and software interrupts may leave ring 3 in this same
    // instruction. Keep its source identity local until the transaction commits.
    const bool probing_user = probe_user_retirement_ && is_long_mode() && cpl() == 3;
    const auto source_user_identity = probing_user ? user_execution_probe_(*this) : 0U;
    const bool was_shadowed=interrupt_shadow_;
    interrupt_shadow_=false;
    stack_segment_shadow_ = false;
    const auto trace_mode_before=step_trace_hook?std::string(mode_name()):std::string{};
    const auto trace_walks_before=page_walks;
    int delivered_vector=-1;
    std::uint32_t delivered_error=0;
    std::uint64_t delivered_linear=0;
    bool waiting_for_x87=false;
    bool single_step_debug=false;
    auto publish_trace=[&]() noexcept {
      if(!step_trace_hook)return;
      try {
        StepTrace record;
        record.sequence=instructions;
        record.rip_before=before.eip;record.rip_after=eip;
        record.cs_before=before.segments[CS];record.cs_after=segments[CS];
        record.opcode=opcode_;record.flags_before=before.eflags;record.flags_after=eflags;
        record.rsp_before=before.regs[ESP];record.rsp_after=regs[ESP];
        record.cr2=cr2;record.cr3=cr3;
        record.page_walks_delta=page_walks-trace_walks_before;
        record.mode_before=trace_mode_before;record.mode_after=mode_name();
        record.outcome=fault?"fault":delivered_vector>=0?"exception-delivered":
                       waiting_for_x87?"waiting-for-x87":halted?"halted":"executed";
        record.decoded_bytes=decoded_;
        record.delivered_vector=delivered_vector;
        record.delivered_error=delivered_error;
        record.delivered_linear=delivered_linear;
        record.terminal_fault=fault;
        step_trace_hook(record);
      }catch(...){
        // Instrumentation is never allowed to mutate or fail the guest step.
      }
    };
    struct TraceGuard {
      decltype(publish_trace)& callback;
      ~TraceGuard() noexcept {callback();}
    } trace_guard{publish_trace};
    start_ip_ = eip; start_cs_ = segments[CS]; cursor_ = eip;
    instruction_bytes_.valid = false; fetch_window_count_ = 0;
    decoded_.clear(); clear_write_journal(); opcode_ = 0;
    operand_override_ = address_override_ = lock_prefix_ = false; rex_ = 0;
    op32_ = is_long_mode() || cache_[CS].big;
    addr32_ = op32_; repeat_ = 0; override_ = -1;
    ip_written_ = false; transaction_ = true;
    pending_simd_flags_=0;
    pending_gpu_access_ = pending_ipi_command_ = false;
    pending_io_debug_=0;
    pending_icebp_=false;
    try {
      if (!is_real_mode() && cpl() != 0 && cpl() != 3)
        fail("only CPL0/CPL3 are modeled", FaultCode::UnsupportedState);
      if (eflags & 0x20000U)
        fail("virtual-8086 state is not implemented", FaultCode::UnsupportedState);
      std::uint8_t op;
      for (;;) {
        op = fetch8();
        if (is_long_mode() && op >= 0x40 && op <= 0x4f) { rex_ = op; continue; }
        if (op == 0x66) { operand_override_ = true; rex_ = 0; continue; }
        if (op == 0x67) { address_override_ = true; rex_ = 0; continue; }
        if (op == 0xf2 || op == 0xf3) { repeat_ = op; rex_ = 0; continue; }
        if (op == 0x26) { override_ = ES; rex_ = 0; continue; }
        if (op == 0x2e) { override_ = CS; rex_ = 0; continue; }
        if (op == 0x36) { override_ = SS; rex_ = 0; continue; }
        if (op == 0x3e) { override_ = DS; rex_ = 0; continue; }
        if (op == 0x64) { override_ = FS; rex_ = 0; continue; }
        if (op == 0x65) { override_ = GS; rex_ = 0; continue; }
        opcode_ = op;
        if (op == 0xf0) {
          if (lock_prefix_) fail("duplicate LOCK prefix", FaultCode::InvalidInstruction);
          lock_prefix_=true;rex_=0;continue;
        }
        break;
      }
      op32_ = (is_long_mode() || cache_[CS].big) != operand_override_;
      addr32_ = is_long_mode() ? address_override_
          : (cache_[CS].big != address_override_);
      if (!preserves_floating_state(op)) before.floating.emplace(snapshot_floating());
      const auto op_index = decoded_.size()-1;
      const bool source_long_mode = is_long_mode();
      // RAM lane: LOCK, XCHG with memory and HLT go to the control bus.
      if (ram_lane_ && (lock_prefix_ || op == 0xf4 || op == 0x86 || op == 0x87)) throw LaneEscalation{};
      execute(op);
      if (ram_lane_ && tls_lane_violation) throw LaneEscalation{};
      if (fault) fail(fault->reason, fault->code);
      if ((before.eflags | eflags) & TF) {
        const bool software_interrupt = opcode_ == 0xcc || opcode_ == 0xcd ||
            (opcode_ == 0xce && (before.eflags & OF));
        const bool masked_syscall = opcode_ == 0x0f05 && !flag(TF);
        // POPF and IRET that enable TF start stepping at the next instruction.
        // SYSRET can instead trap immediately at its return address.
        const bool stepping = (before.eflags & TF) || (opcode_ == 0x0f07 && flag(TF));
        single_step_debug = stepping && !stack_segment_shadow_ && !software_interrupt && !masked_syscall;
      }
      // Only the first instruction in a consecutive blocking sequence
      // inhibits IRQ delivery. A bounded REP step consumes the shadow at
      // the first interruptible element boundary.
      if(was_shadowed) {
        interrupt_shadow_ = false;
        stack_segment_shadow_ = false;
      }
      if (!ip_written_) eip = cursor_ & code_mask();
      eflags |= 2;
      // SYSRET/IRET into user mode do not themselves establish user work.
      // SYSCALL as the first user instruction does, using its source CR3.
      if (probing_user)
        finish_user_probe(source_user_identity, before.cr3, 1);
      ++instructions;
      // Read only bytes the successful decode already fetched. Faults arrive above.
      const auto part = [&](unsigned n) -> unsigned {
        return op_index+n < decoded_.size() ? decoded_[op_index+n] : 256U;
      };
      const auto second=part(1), third=part(2);
      // Direct and indirect CALL/RET are control transfers, including FF /2 and /3.
      // None is a definite flag writer. Preserve LOCK classification and observe
      // any actual flag change on a far transfer or privilege transition.
      const bool call_return = retirement::call_or_return(op, second);
      const auto family = unsigned(call_return && !lock_prefix_ ? retirement::Family::Control :
          retirement::classify(op, second, third, part(3), lock_prefix_, repeat_, source_long_mode));
      ++scalar_families_[family];
      // Only successful scalar retirements supply hints. A hint never authorizes execution.
      if (source_long_mode && (op == 0xc4 || op == 0x0f || op == 0x8b || op == 0x89 || integer_series_start(op)) &&
          source != Fallback::CanonicalLawTail && directing())
        learn_series(before.eip, op, second, third, part(3), family);
      if (sampled_at) dispatch_.scalar(family, LaplaceDispatch::now() - sampled_at,
                                       before.eip, before.cr3, before.segments[CS], instructions);
      record_scalar_fallback(retirement::Family(family), fallback);
      if (observed_loop_.active)
        observe_loop_commit(before.eip, decoded_.data(), unsigned(decoded_.size()), 1, 1, source_long_mode,
                            before.cr3, before.segments[CS], 0, &ObservedPlanWork::scalar);
      if (call_return) ++scalar_contexts_.non_loop;
      if (before.eflags != eflags ||
          (!call_return && retirement::definite_flag_writer(op, second, third, source_long_mode)))
        ++scalar_contexts_.flags;
      if (pending_gpu_access_) ++scalar_contexts_.gpu;
      if (pending_ipi_command_ || op == 0xf4 || (op == 0x90 && repeat_ == 0xf3 && !(rex_ & 1)))
        ++scalar_contexts_.smp;
      if (laplace_arithmetic() && ((op>=0x10&&op<=0x15)||(op>=0x18&&op<=0x1d)||
          (op==0x0f&&second==0x38&&third==0xf6)||
          (op==0xc4&&(second&31)==2&&part(3)==0xf6)))
        ++scalar_law_minimum_[family];
      if (op==0x0f && (second==0x38 || second==0x3a) && third<256)
        ++retired_escapes_.bins[second==0x3a][third];
      ++interpreted_opcodes_[opcode_ < 0x100U ? opcode_ : 0x100U | (opcode_ & 0xffU)];
      transaction_ = false; clear_write_journal();
      if ((segments[CS] & 3U) == 3 && ((before.segments[CS] & 3U) != 3 ||
          !before.cache[CS].long_code) && is_long_mode()) {
        prepare_user_execution_probe();
        if (user_entry_watch_rip && eip == user_entry_watch_rip && user_entry_hook &&
            (before.segments[CS] & 3U) == 0) {
          try { user_entry_hook(*this); } catch (...) { /* observation must not alter the guest */ }
        }
        if (user_status_watch && opcode_ == 0x0f07 && std::uint32_t(regs[EAX]) == user_status_watch &&
            user_status_hook && (before.segments[CS] & 3U) == 0) {
          try { user_status_hook(*this); } catch (...) { /* observation must not alter the guest */ }
        }
      }
      if (opcode_ == 0x72) observe_pe_checksum_loop_iterations(1);
      if (pending_icebp_) {
        pending_icebp_ = false;
        halted = false;
        Trap debug{FaultCode::DebugException, "INT1 (ICEBP) debug trap"};
        debug.after_instruction = true;
        throw debug;
      }
      if (pending_io_debug_ || single_step_debug) {
        dr6_ |= pending_io_debug_ | (single_step_debug ? (1U << 14) : 0U);
        dr7_ &= ~0x2000U; // The debug handler can access DRn.
        halted = false; // A pending #DB also wakes a single-stepped HLT.
        Trap debug{FaultCode::DebugException, single_step_debug ? "single-step debug trap" : "I/O breakpoint"};
        debug.after_instruction = true;
        throw debug;
      }
      return halted ? StepResult::Halted : StepResult::Executed;
    } catch (const LaneEscalation&) {
      // Undo this instruction; the board repeats it under the control bus.
      rollback(before);
      throw;
    } catch (const WaitingForX87&) {
      rollback(before);
      waiting_for_x87=true;
      return StepResult::WaitingForX87;
    } catch (const Trap& t) {
      // A guest exception on the RAM lane is delivered under the control bus.
      if (ram_lane_) {
        rollback(before);
        throw LaneEscalation{};
      }
      // Debug traps preserve the retired instruction and any device effects
      // even if delivery of #DB faults.
      const auto retired = t.after_instruction ? std::optional<Snapshot>{snapshot()} : std::nullopt;
      if (!retired && !before.floating) before.floating.emplace(snapshot_floating());
      const auto& saved = retired ? *retired : before;
      const auto resume_ip = retired ? saved.eip : start_ip_;
      rollback(saved);
      // Intel preserves MXCSR sticky status across #XM/#UD on an unmasked
      // SIMD arithmetic exception even when the instruction does not retire.
      // Snapshot rollback must NOT erase these architecturally sticky flags.
      if(pending_simd_flags_)mxcsr|=pending_simd_flags_;
      fault = Fault{t.code, start_cs_, start_ip_, opcode_, decoded_, t.reason, t.address, t.error};
      if (t.code == FaultCode::PageFault) {
        cr2 = t.address;
        recent_page_faults_[raised_page_faults_++ % kRecentPageFaults] =
            {start_ip_, t.address, cr3, instructions, t.error, start_cs_};
      }
      if (t.code == FaultCode::UnsupportedOpcode) note_unimplemented_ud(t.reason);
      int vector = exception_vector(t.code);
      const bool real_exception = retired || t.code == FaultCode::X87FloatingPoint ||
          t.code == FaultCode::SimdFloatingPoint || t.code == FaultCode::DeviceNotAvailable ||
          t.code == FaultCode::InvalidInstruction || t.code == FaultCode::UnsupportedOpcode;
      if (is_real_mode() && real_exception) {
        // Deliver architectural exceptions regardless of IF or BIOS hooks.
        // An empty or inaccessible vector preserves the terminal diagnostic.
        try {
          transaction_ = true;
          const auto target = real_ivt_target(std::uint8_t(vector));
          if (target.cs || target.ip) {
            dispatch_real_interrupt(target, resume_ip);
            transaction_ = false; clear_write_journal();
            if (!retired) {
              ++instructions;
              ++batch_families_.fault_deliveries;
            }
            delivered_vector = vector;
            ++diagnostic_exception_deliveries_;
            diagnostic_last_exception_vector_ = vector;
            if (vector == 1 && single_step_debug) ++single_step_traps_;
            fault.reset();
            return StepResult::Executed;
          }
          transaction_ = false;
        } catch (const std::exception&) {
          rollback(saved);
          if(pending_simd_flags_)mxcsr|=pending_simd_flags_;
        }
      }
      // Restore the proper resume IP for a fault or a post-instruction trap.
      if (vector >= 0 && !is_real_mode()) {
        auto error = t.error;
        auto address = t.address;
        bool shutdown = false;
        for (unsigned i = 0; i < Fault::kMaxIdtAttempts; ++i) {
          const auto saved_cr2 = cr2;
          const auto restore = [&] {
            rollback(saved);
            cr2 = saved_cr2;
            if (pending_simd_flags_) mxcsr |= pending_simd_flags_;
          };
          try {
            transaction_ = true;
            const bool with_error = vector == 8 || (vector >= 11 && vector <= 14);
            dispatch_idt(std::uint8_t(vector), resume_ip, IdtSource::CpuException, with_error, error);
            transaction_ = false; clear_write_journal();
            if (!retired) {
              ++instructions; // One bounded step delivered a fault without retiring its opcode.
              ++batch_families_.fault_deliveries;
            }
            delivered_vector = vector;
            ++diagnostic_exception_deliveries_;
            diagnostic_last_exception_vector_ = vector;
            if (vector == 1 && single_step_debug) ++single_step_traps_;
            delivered_error = error;
            delivered_linear = address;
            fault.reset();
            return StepResult::Executed;
          } catch (const Trap& nested) {
            restore();
            if (nested.code == FaultCode::PageFault) cr2 = nested.address;
            const auto next = exception_vector(nested.code);
            if (next < 0) break;
            if (vector == 8 && (contributory_exception(next) || next == 14)) {
              shutdown = true;
              break;
            }
            const bool double_fault =
                (contributory_exception(vector) && contributory_exception(next)) ||
                (vector == 14 && (contributory_exception(next) || next == 14));
            vector = double_fault ? 8 : next;
            error = double_fault ? 0 : nested.error;
            address = double_fault ? 0 : nested.address;
          } catch (const std::exception&) {
            restore();
            break;
          }
        }
        fault = Fault{t.code, start_cs_, start_ip_, opcode_, decoded_,
                      t.reason + (shutdown ? " (guest IDT delivery failed; triple fault)"
                                           : " (guest IDT delivery stopped)"), t.address, t.error};
        attach_idt_attempts();
        return StepResult::Faulted;
      }
    } catch (const MemoryFabric::BudgetExceeded& e) {
      rollback(before);
      if (ram_lane_) throw LaneEscalation{};
      fault = Fault{FaultCode::MemoryBudget, start_cs_, start_ip_, opcode_, decoded_, e.what()};
    } catch (const std::exception& e) {
      rollback(before);
      if (ram_lane_) throw LaneEscalation{};
      fault = Fault{FaultCode::HostError, start_cs_, start_ip_, opcode_, decoded_, e.what()};
    }
    attach_idt_attempts();
    return StepResult::Faulted;
  }

 public:
  StepResult step_with_timing(BootTiming& timing) {
    BootScalarTiming sample(timing);
    boot_scalar_timing_ = &sample;
    memory.set_boot_scalar_timing(&sample);
    struct ResetTiming {
      Cpu& cpu;
      ~ResetTiming() {
        cpu.memory.set_boot_scalar_timing(nullptr);
        cpu.boot_scalar_timing_ = nullptr;
      }
    } reset{*this};
    return step();
  }

  // External hardware IRQ is not a software INT: it ignores gate DPL,
  // uses the next instruction's IP and obeys IF and the interrupt shadow.
  // Pending IRQs remain with the originating device/controller.
  bool raise_external_irq(std::uint8_t vector) {
    if (!flag(IF) || interrupt_shadow_ || fault) return false;
    return raise_hardware_interrupt(vector);
  }

  bool accepts_nmi() const noexcept {
    return !nmi_blocked_ && !stack_segment_shadow_ && !fault;
  }
  bool raise_nmi() {
    if (!accepts_nmi() || !raise_hardware_interrupt(2)) return false;
    nmi_blocked_ = true;
    return true;
  }

 private:
  bool raise_hardware_interrupt(std::uint8_t vector) {
    pending_fallback_.reason = Fallback::NoOrdinaryAttempt;
    failed_idt_count_ = 0;
    const auto memory_writes = memory.pin_writes();
    const auto before = snapshot();
    start_ip_=eip;start_cs_=segments[CS];clear_write_journal();transaction_=true;
    try {
      if (is_real_mode()) {
        dispatch_real_interrupt(real_ivt_target(vector), eip);
      } else {
        dispatch_idt(vector,eip,IdtSource::HardwareInterrupt,false,0);
      }
      halted=false;
      transaction_=false;clear_write_journal();
      if(irq_trace_hook) {
        try {
          irq_trace_hook(IrqTrace{vector,before.segments[CS],segments[CS],
                                 before.eip,eip,instructions,true});
        }catch(...){ /* IRQ observation must not alter the guest */ }
      }
      return true;
    } catch (const Trap& t) {
      rollback(before);
      fault=Fault{t.code,start_cs_,start_ip_,0,{},"hardware IRQ delivery: "+t.reason,t.address,t.error};
      if(t.code==FaultCode::PageFault)cr2=t.address;
    } catch(const std::exception& e) {
      rollback(before);
      fault=Fault{FaultCode::HostError,start_cs_,start_ip_,0,{},std::string("hardware IRQ delivery: ")+e.what()};
    }
    attach_idt_attempts();
    return false;
  }

  static constexpr unsigned kDirectoryEntryScanBytes = 49;
  unsigned try_directory_entry_scan(unsigned budget);
  using DirectoryExclusion = mundo_x::laplace::Exclusion<50,30>;
  std::unique_ptr<DirectoryExclusion> exclusions_;
  std::uint64_t directory_entry_scan_steps_ = 0;
  struct { std::uint64_t physical = 0, version = 0; } directory_code_;
  static constexpr unsigned kBitmapZeroScanBytes = 39;
  unsigned try_bitmap_zero_scan(unsigned budget);
  std::uint64_t bitmap_zero_scan_steps_ = 0;
  static constexpr unsigned kByteRangeScanBytes = 18;
  unsigned try_byte_range_scan(unsigned budget);
  std::uint64_t byte_range_scan_steps_ = 0, byte_range_scan_neon_bytes_ = 0;
  std::uint64_t scan_loop_iterations_ = 0, scan_loop_neon_bytes_ = 0;
  static constexpr unsigned kStreamingFillLoopBytes = 47;
  static constexpr unsigned kAlignedFillLoopBytes = 43;
  // Two groups of four contiguous XMM stores, plus ADD to RCX, DEC RDX
  // and JNZ. Register fields may vary between stores.
  // The fence after the loop remains a separate guest instruction.
  inline static constexpr std::array<std::uint8_t, kStreamingFillLoopBytes> streaming_fill_signature_{
      0x66,0x0f,0xe7,0x01, 0x66,0x0f,0xe7,0x41,0x10, 0x66,0x0f,0xe7,0x41,0x20, 0x66,0x0f,0xe7,0x41,0x30,
      0x48,0x03,0xc8, 0x66,0x0f,0xe7,0x41,0xc0, 0x66,0x0f,0xe7,0x41,0xd0,
      0x48,0xff,0xca, 0x66,0x0f,0xe7,0x41,0xe0, 0x66,0x0f,0xe7,0x41,0xf0, 0x75,0xd1};
  // Eight aligned MOVAPS stores, ADD RCX,128, DEC R9 and JNZ.
  inline static constexpr std::array<std::uint8_t, kAlignedFillLoopBytes> aligned_fill_signature_{
      0x0f,0x29,0x01, 0x0f,0x29,0x41,0x10, 0x48,0x81,0xc1,0x80,0,0,0,
      0x0f,0x29,0x41,0xa0, 0x0f,0x29,0x41,0xb0, 0x49,0xff,0xc9, 0x0f,0x29,0x41,0xc0,
      0x0f,0x29,0x41,0xd0, 0x0f,0x29,0x41,0xe0, 0x0f,0x29,0x41,0xf0, 0x75,0xd5};
  static constexpr unsigned kStreamingFillIterationBytes = 128;
  bool streaming_fill_loop_candidate() const noexcept {
    return opcode_ == 0x75 && ip_written_ && decoded_.size() == 2 && decoded_[1] == 0xd1 &&
           start_cs_ == segments[CS] && last_movntdq_end_ip_ == start_ip_ &&
           cursor_ > eip && cursor_ - eip == kStreamingFillLoopBytes && is_long_mode() &&
           regs[EAX] == kStreamingFillIterationBytes && regs[EDX] >= 2;
  }
  bool aligned_fill_loop_candidate() const noexcept {
    return opcode_ == 0x75 && ip_written_ && decoded_.size() == 2 && decoded_[1] == 0xd5 &&
           start_cs_ == segments[CS] && cursor_ > eip && cursor_ - eip == kAlignedFillLoopBytes &&
           start_ip_ == cursor_ - 2 && is_long_mode() && regs[R9] >= 2;
  }
  unsigned try_long_mode_fill_loop(unsigned step_budget, unsigned max_pages);
  unsigned last_zero_fill_pages_ = 1;
  std::uint64_t streaming_zero_loop_steps_ = 0;
  std::uint64_t streaming_pattern_fill_bytes_ = 0;
  std::uint64_t overlapping_rep_copy_bytes_ = 0;
  std::uint64_t aligned_fill_loop_steps_ = 0;

  struct WaitingForX87 {};
  bool x87_ignne_ = false;
  bool interrupt_shadow_ = false;
  bool stack_segment_shadow_ = false;
  bool nmi_blocked_ = false;
  unsigned last_rep_batch_bytes_ = 0;
  unsigned last_rep_direct_page_copy_bytes_ = 0;
  std::array<std::uint64_t, unsigned(RepRefusal::Count)> rep_refusals_{};
  std::array<IdtAttempt, Fault::kMaxIdtAttempts> failed_idt_attempts_{};
  unsigned failed_idt_count_ = 0;
  std::optional<IdtLoad> last_idt_load_;
  std::array<NearCall, InterruptFaultOrigin::kRecentCalls> recent_near_calls_{};
  std::uint64_t last_relative_call_return_ip_ = 0;
  std::uint64_t last_xmm_copy_end_ip_ = 0;
  std::uint64_t last_immediate_rotate_ip_ = UINT64_MAX;
  std::uint64_t last_variable_rotate_ip_ = UINT64_MAX;
  std::uint64_t last_movntdq_end_ip_ = UINT64_MAX;
  unsigned near_calls_written_ = 0, near_calls_count_ = 0;

  void remember_idt_failure(IdtAttempt& attempt, const char* message) noexcept {
    if (failed_idt_count_ == failed_idt_attempts_.size()) return;
    try {
      attempt.failure = message;
    } catch (...) {
      // Preserve the original exception if there is no space for its text.
    }
    failed_idt_attempts_[failed_idt_count_++] = std::move(attempt);
  }
  void attach_idt_attempts() noexcept {
    if (!fault) return;
    for (unsigned i = 0; i < failed_idt_count_; ++i)
      fault->idt_attempts[i] = std::move(failed_idt_attempts_[i]);
    fault->idt_attempt_count = std::exchange(failed_idt_count_, 0);
    if (fault->idt_attempt_count && is_long_mode() && cpl() == 0) capture_interrupt_origin();
  }
  void capture_interrupt_origin() noexcept;

  struct Trap : std::runtime_error {
    FaultCode code;
    std::string reason;
    std::uint64_t address = 0;
    std::uint32_t error = 0;
    bool after_instruction = false;
    Trap(FaultCode c, std::string message)
        : std::runtime_error(message), code(c), reason(std::move(message)) {}
  };
  UserExecutionProbe user_execution_probe_ = nullptr;
  const std::atomic<bool>* user_probe_enabled_ = nullptr;
  UserExecution user_execution_{};
  bool probe_user_retirement_ = false, await_user_probe_gate_ = false;
  // RAM lane (lane_bus.hpp): this processor runs without the control bus.
  bool ram_lane_ = false;
  std::uint64_t last_user_probe_cr3_ = UINT64_MAX, last_user_probe_step_ = 0;

  void reset_user_execution_probe() noexcept {
    probe_user_retirement_ = await_user_probe_gate_ = false;
    user_execution_ = {};
    last_user_probe_cr3_ = UINT64_MAX;
    last_user_probe_step_ = 0;
  }
  void finish_user_probe(unsigned identity, std::uint64_t user_cr3, std::uint64_t steps) noexcept {
    probe_user_retirement_ = false;
    last_user_probe_cr3_ = user_cr3;
    last_user_probe_step_ = instructions + steps;
    if (identity) user_execution_ = {identity, user_cr3, last_user_probe_step_};
  }

  // Batched instructions cannot switch CPL or CR3. A CPU awaiting an
  // identity read is excluded from private/parallel frames for this commit.
  // Guest exceptions, idle ticks and speculative evaluations never come here.
  void retire_guest_work(std::uint64_t count) noexcept {
    if (probe_user_retirement_ && count && is_long_mode() && cpl() == 3)
      finish_user_probe(user_execution_probe_(*this), cr3, count);
    instructions += count;
  }

  struct SystemCallMsrs {
    std::uint64_t star = 0, lstar = 0, cstar = 0, kernel_gs_base = 0;
    std::uint32_t fmask = 0;
  };
  struct PlatformMsrs {
    std::uint64_t pat = 0x0007040600070406ULL;
    std::uint64_t misc_enable = 1;
    std::uint64_t mtrr_default_type = 0;
    std::array<std::uint64_t, 16> mtrr_variable{};
    std::array<std::uint64_t, 11> mtrr_fixed{};
    std::uint64_t machine_check_control = 0;
    std::uint64_t sysenter_esp = 0, sysenter_eip = 0;
    std::uint32_t sysenter_cs = 0, tsc_aux = 0;
  };
  struct FloatingSnapshot {
    std::array<std::array<std::uint8_t,16>,16> xmm;
    std::uint32_t mxcsr;
    std::array<Extended80,8> x87;
    std::uint16_t control, status, tags, opcode, cs, ds;
    std::uint64_t ip, dp;
  };
  FloatingSnapshot snapshot_floating() const noexcept {
    return {xmm, mxcsr, x87, fpu_control, fpu_status, fpu_tags,
            fpu_opcode, fpu_cs, fpu_ds, fpu_ip, fpu_dp};
  }
  static bool preserves_floating_state(std::uint8_t op) noexcept {
    // Primary integer ALU, Jcc, TEST, XCHG and MOV leave x87, XMM and MXCSR intact.
    // Keep the full checkpoint for other opcodes, including the 0F and x87 maps.
    return (op <= 0x3d && (op & 7U) <= 5U) || (op >= 0x70 && op <= 0x8b) ||
        (op >= 0xb0 && op <= 0xbf);
  }
  struct Snapshot {
    std::array<std::uint64_t, 16> regs;
    std::array<std::uint16_t, 6> segments;
    std::array<SegmentCache, 6> cache;
    std::uint64_t eip;
    std::uint32_t eflags, cr0, cr4;
    std::uint64_t cr2, cr3, efer, fs_base, gs_base;
    std::array<std::uint64_t, 4> pae_pdpte_registers;
    SystemCallMsrs system_call_msrs;
    DescriptorTable gdtr, idtr;
    SystemRegister ldtr, tr;
    bool a20, halted;
    std::uint64_t tsc_offset, apic_base;
    std::uint8_t apic_task_priority;
    std::optional<FloatingSnapshot> floating;
  };
  Snapshot snapshot(bool include_floating = true) const noexcept {
    materialize_ether_flags();
    return {regs, segments, cache_, eip, eflags, cr0, cr4, cr2, cr3, efer, fs_base, gs_base, pae_pdpte_registers_,
            system_call_msrs_, gdtr, idtr, ldtr, tr, a20_enabled, halted, tsc_offset_, apic_base_,
            apic_task_priority_, include_floating ? std::optional{snapshot_floating()} : std::nullopt};
  }
  struct Operand {
    bool is_register = false;
    unsigned index = 0;
    unsigned segment = DS;
    std::uint64_t offset = 0;
    bool uses_esp = false;
    bool rip_relative = false;
  };
  struct CountedCallLoop {
    std::array<std::uint8_t, ether_arm64::Block::kMaxBytes> code{};
    std::array<std::uint8_t, 12> callee{};
    std::array<ether_arm64::Instruction, 4> stores{};
    std::uint64_t entry, target, delta, multiplier;
    unsigned code_bytes, callee_bytes, call_offset, store_count;
    unsigned accumulator, counter, counter_width, saved, source, product;
  };
  std::optional<CountedCallLoop> counted_call_loop_;
  std::optional<CountedCallLoop> decode_counted_call_loop(const std::uint8_t* code, unsigned length);
  std::uint64_t try_counted_call_loop_batch(std::uint64_t step_budget);
  static constexpr unsigned kSseCopyLoopBytes = 47, kStreamingSseCopyLoopBytes = 52;
  bool sse_copy_loop_tail(std::uint64_t length, unsigned branch_bytes) const noexcept {
    return (length == kSseCopyLoopBytes || length == kStreamingSseCopyLoopBytes) &&
        branch_bytes == 2 && last_xmm_copy_end_ip_ == start_ip_;
  }
  std::uint64_t try_sse_copy_loop_batch(std::uint64_t step_budget, unsigned length);
  static constexpr unsigned kWideMultiplyLoopBytes = 31;
  std::uint64_t try_wide_multiply_loop_batch(std::uint64_t step_budget);
  std::uint64_t try_rotate_xor_loop_batch(std::uint64_t step_budget);
  struct AffineRamRotateBlock {
    std::uint64_t ip, physical, version;
    unsigned length;
    ether_arm64::Block block;
  };
  std::optional<AffineRamRotateBlock> affine_ram_rotate_block_;
  PeChecksumStats pe_checksum_stats_;
  Sha256LoopStats sha256_loop_stats_;
  std::uint64_t mulx_adx_chain_batches_ = 0, mulx_adx_code_checks_ = 0;
  std::uint64_t mulx_adx_code_cache_hits_ = 0;
  bool mulx_adx_chains_enabled_ = true;
  bool mulx_adx_code_cache_enabled_ = true;
  struct MulxAdxMiss {
    std::uint64_t rip=0, physical=0, cr3=0, epoch=0, version=0;
  } mulx_adx_miss_;
  // Unrolled multiplication visits several independent sites in each row.
  // Keep the validated rotation and final instruction, never operand data.
  // Physical execute translation is rechecked even on a cache hit.
  struct MulxAdxCode {
    std::uint64_t physical=0, version=0;
    std::array<std::uint8_t,6> last{};
    unsigned rotation=0;
  };
  std::array<MulxAdxCode,16> mulx_adx_code_cache_{};
  unsigned mulx_adx_code_cache_next_ = 0;
  struct {
    std::array<std::uint64_t,2> physical{}, version{};
    sha256_loop::OperandOffsets offsets{};
    bool matches=false;
  } sha256_code_;
  struct PeChecksumCode {
    std::uint64_t physical=0, version=0;
    bool matches=false;
  } pe_checksum_code_;
  std::optional<bool> verify_pe_checksum_loop(std::uint64_t start);
  void observe_pe_checksum_loop_iterations(unsigned rounds) noexcept;
  // Exclusive to this vCPU under the same grant as its architectural state.
  std::optional<mundo_x::InfiniteCore::JointRegister> pe_checksum_joint_;
  CiMulSub32Stats ci_mulsub32_stats_;
  std::uint64_t ci_verified_head_ = UINT64_MAX;
  bool ci_mulsub32_hook_enabled_ = kCiMulSub32HookCompiled;
  struct CiMulSub32Code {
    std::uint64_t physical=0, version=0;
    bool matches=false;
  } ci_mulsub32_code_;
  std::array<CiMulSub32Code,2> ci_power_pages_{};
  unsigned execute_ci_power(unsigned budget);
  bool ci_verify_power_page(unsigned index,std::uint64_t& physical);
  bool ci_power_verified_entry();
  std::optional<bool> verify_ci_mulsub32_loop(std::uint64_t start);
  std::optional<mundo_x::InfiniteCryptoRegister> ci_mulsub32_joint_;
  struct ModRM { unsigned reg; Operand rm; unsigned group = 0; };
  using AtomicRam = std::array<std::size_t, 16>;

  bool op32_ = false, addr32_ = false, ip_written_ = false, transaction_ = false;
  bool operand_override_ = false, address_override_ = false, lock_prefix_ = false;
  std::uint8_t rex_ = 0;
  std::uint8_t apic_task_priority_ = 0;
  static constexpr std::uint64_t kApicBsp = 1U << 8, kApicEnable = 1U << 11;
  enum class Access { Read, Write, Execute };
#include "x86_laplace_wim.inc"
  std::optional<std::uint64_t> counted_loop_ram_address(unsigned segment, std::uint64_t offset,
                                                        unsigned bytes, Access access,
                                                        RamProbeReject* why = nullptr);
  std::uint64_t apic_base_ = kLocalApicAddress | kApicBsp | kApicEnable;
  bool local_apic_present_ = false;
  bool windows_x64_profile_ = false;
  CpuTopology topology_;
  unsigned apic_id_ = 0;
  const std::uint64_t* shared_clock_ = nullptr;
  Declared declared_;
  DeclaredUse declared_use_;
  std::array<std::uint64_t, 4> debug_address_{};
  std::uint32_t dr6_ = 0xffff0ff0, dr7_ = 0x400;
  std::uint64_t single_step_traps_ = 0;
  std::uint64_t diagnostic_exception_deliveries_ = 0;
  int diagnostic_last_exception_vector_ = -1;
  std::array<RaisedPageFault, kRecentPageFaults> recent_page_faults_{};
  std::uint64_t raised_page_faults_ = 0;
  std::array<std::uint64_t, kInterpretedOpcodes> interpreted_opcodes_{};
  UntranslatedForms untranslated_forms_{};
  retirement::ExecutionContexts scalar_contexts_{};
  bool pending_gpu_access_ = false, pending_ipi_command_ = false;
  using RetireFamily = retirement::Family;
  retirement::BatchTotals batch_families_{};
  retirement::Counts scalar_families_{}, scalar_law_minimum_{};

  using Fallback = retirement::ScalarFallback;
  retirement::ScalarFallbackTotals scalar_fallbacks_{};
  // This latch belongs to one vCPU. Only a declined ordinary dispatch writes
  // it. A probe, compiled hit, off-bus worker or projection cannot publish it.
  struct {
    Fallback reason = Fallback::NoOrdinaryAttempt;
    std::uint64_t sequence = 0, rip = 0, root = 0, epoch = 0, physical = 0, version = 0;
    std::uint16_t cs = 0;
    bool long_mode = false;
    unsigned checked = 0;
    std::array<std::uint8_t, 15> bytes{};
  } pending_fallback_;

  unsigned decline_scalar(Fallback reason, const std::uint8_t* bytes = nullptr, unsigned checked = 0,
                          std::uint64_t physical = 0, std::uint64_t version = 0) noexcept {
    auto& p = pending_fallback_;
    p.reason = reason;
    p.sequence = instructions;
    p.rip = eip;
    p.cs = segments[CS];
    p.root = cr3;
    p.long_mode = is_long_mode();
    p.epoch = memory.page_table_epoch();
    p.physical = physical;
    p.version = version;
    p.checked = std::min<unsigned>(checked, p.bytes.size());
    if (p.checked) std::copy_n(bytes, p.checked, p.bytes.begin());
    return 0;
  }

  Fallback take_scalar_fallback(Fallback source) noexcept {
    auto& p = pending_fallback_;
    const auto reason = p.reason;
    if (reason == Fallback::NoOrdinaryAttempt) return source;
    p.reason = Fallback::NoOrdinaryAttempt; // Consume on entry, even if this step later faults.
    if (source == Fallback::CanonicalLawTail) return source;
    if (p.sequence != instructions || p.rip != eip ||
        p.cs != segments[CS] || p.root != cr3 || p.long_mode != is_long_mode())
      return Fallback::NoOrdinaryAttempt;
    // Validate before the guest instruction can legitimately modify the mapping
    // or its own code. A stable watched page also proves the following suffix.
    if (p.epoch != memory.page_table_epoch() ||
        (p.checked && ((!p.epoch && p.long_mode) || !p.version ||
                       p.version != memory.code_page_version(p.physical))))
      return Fallback::ChangedEvidence;
    return reason;
  }

  void record_scalar_fallback(retirement::Family family, Fallback reason) noexcept {
    const auto row = retirement::scalar_probe_row(family);
    if (row == retirement::scalar_probe_families.size()) return;
    if (reason != Fallback::NoOrdinaryAttempt && reason != Fallback::CanonicalLawTail &&
        pending_fallback_.checked &&
        (pending_fallback_.checked < decoded_.size() ||
         !std::equal(decoded_.begin(), decoded_.end(), pending_fallback_.bytes.begin())))
      reason = Fallback::ChangedEvidence;
    ++scalar_fallbacks_.by_family[row][unsigned(reason)];
    if (reason == Fallback::UnreadForm || reason == Fallback::RejectedSuffix ||
        reason == Fallback::SingleInstruction)
      if (++untranslated_forms_.countdown == UntranslatedForms::kSampleEvery) {
        untranslated_forms_.countdown = 0;
        untranslated_forms_.note(unsigned(reason), decoded_.data(), unsigned(decoded_.size()));
      }
  }

  template<class Body>
  void note_batch_body(const Body& body, std::uint64_t complete_rounds) noexcept {
    for (unsigned i = 0; i < body.count; ++i) {
      const auto& op = body.instructions[i];
      batch_families_.note(ether_arm64::instruction_family(op.kind, op.opcode), complete_rounds);
    }
  }
  retirement::Escapes retired_escapes_{};
  unsigned pending_io_debug_ = 0;
  bool x87_underflow_ = false;
  bool pending_icebp_ = false;
  unsigned io_breakpoint_mask(std::uint16_t port, unsigned bytes) const noexcept;

  void reserve_execution_state() {
    if (memory.empty()) throw std::invalid_argument("RAM must not be empty");
    decoded_.reserve(15);
    journal_.reserve(64);
  }
  std::array<SegmentCache, 6> cache_{};
  SystemCallMsrs system_call_msrs_;
  PlatformMsrs platform_msrs_;
  std::array<std::uint64_t, 4> pae_pdpte_registers_{};
  static constexpr std::uint64_t kMiscXdDisable = 1ULL << 34;
  static int fixed_mtrr_index(std::uint32_t number) noexcept;
  std::optional<std::uint64_t> read_platform_msr(std::uint32_t number) const noexcept;
  bool write_platform_msr(std::uint32_t number, std::uint64_t value);
  template <bool Inspect>
  std::uint64_t translate_legacy(std::uint64_t address, Access access, bool speculative,
                                 unsigned* mapping_bytes_left);
  template <bool Inspect>
  std::uint64_t translate_legacy_pae(std::uint64_t address, Access access, bool speculative,
                                     unsigned* mapping_bytes_left);
  bool legacy_pae_enabled(std::uint32_t control0, std::uint32_t control4) const noexcept {
    return windows_x64_profile_ && !(efer & 0x100U) && (control0 & 0x80000000U) && (control4 & 0x20U);
  }
  void load_legacy_pae_pdpte(std::uint64_t root);
  int override_ = -1;
  std::uint8_t repeat_ = 0;
  std::uint16_t start_cs_ = 0, opcode_ = 0;
  std::uint64_t start_ip_ = 0, cursor_ = 0;
  struct InstructionPage {
    std::uint64_t linear = 0, physical = 0;
    std::uint64_t memory_epoch = 0, cr3 = 0;
    unsigned policy = 0;
    bool reusable = false;
    bool tracked = false;
  };
  InstructionPage instruction_page_;
  struct InstructionBytes {
    static constexpr unsigned kCapacity = 15;
    std::array<std::uint8_t, kCapacity> bytes;
    std::uint64_t physical = 0;
    bool valid = false;

    const std::uint8_t* find(std::uint64_t address, unsigned count) const noexcept {
      const auto offset = address - physical;
      return valid && offset < kCapacity && count <= kCapacity - offset
          ? bytes.data() + offset : nullptr;
    }
  };
  InstructionBytes instruction_bytes_;
  std::uint64_t fetch_window_linear_ = 0;
  unsigned fetch_window_count_ = 0;
  struct CachedTranslation {
    std::uint64_t linear_page = 0, physical_page = 0;
    std::uint64_t cr3 = 0, memory_epoch = 0;
    unsigned policy = 0;
    unsigned page_offset_mask = 0; // Size of the original paging leaf, minus one.
  };
  struct TranslationSet {
    std::array<CachedTranslation, 2> ways{};
    unsigned recent = 0;
  };
  std::array<TranslationSet, 128> page_translations_{};
  bool page_translation_cache_enabled_ = false;
  mutable EtherArm64Stats ether_arm64_stats_{};
  mutable ether_arm64::LazyFlags ether_lazy_flags_;
  unsigned ether_flag_scope_depth_ = 0;
  [[gnu::always_inline]] inline void record_ether_alu_flags(ether_arm64::LazyFlags::Operation operation,
                              std::uint64_t left, std::uint64_t right, unsigned width,
                              std::uint32_t writes = ether_arm64::LazyFlags::kArithmetic) noexcept {
    // A block returning to C++ must expose its complete architectural flags.
    // Reuse the existing ALU at that boundary instead of allocating a producer
    // only to resolve it immediately. Within a native chain, keep it deferred.
    if (!ether_flag_scope_depth_ && writes == ether_arm64::LazyFlags::kArithmetic) {
      using Operation = ether_arm64::LazyFlags::Operation;
      const auto op = operation == Operation::Add ? 0U : operation == Operation::Subtract ? 5U
          : operation == Operation::And ? 4U : operation == Operation::Or ? 1U : 6U;
      alu(op, left, right, width);
      return;
    }
    ++ether_arm64_stats_.lazy_flag_records;
    ether_arm64_stats_.lazy_flags_overwritten +=
        ether_lazy_flags_.record(operation, left, right, width, writes);
    if (!ether_flag_scope_depth_) materialize_ether_flags();
  }
  StateVectorInterpreterStats state_vector_interpreter_stats_{};
  std::uint64_t unknown_msr_reads_ = 0, unknown_msr_writes_ = 0;
  bool open_bus_ = false;
  // SSE4.1 is always declared next to SSE4.2: no physical processor has one
  // without the other, and every SSE4.1 form matches an Intel processor.
  bool sse41_declared_ = true;
  std::array<UnimplementedUd, kUnimplementedUdKinds> unimplemented_ud_{};
  std::uint64_t unimplemented_ud_total_ = 0;
  std::uint64_t open_bus_reads_ = 0, open_bus_writes_ = 0;
  // Every MMIO or port access the processor made (see the Laplace director).
  mutable std::uint64_t device_touches_ = 0;
  // Steps the Laplace director ran on the interpreter in the last translated dispatch.
  unsigned last_director_steps_ = 0;
  std::uint16_t last_open_bus_port_ = 0;
  std::uint32_t last_unknown_msr_ = 0;
  struct RejectedRegisterLoop {
    std::uint64_t rip, cr3, steps;
    std::uint16_t cs;
  };
  std::optional<RejectedRegisterLoop> rejected_register_loop_;
  // Only translated callers supply the family mask. Distinguish the decoded
  // route inside an active observation without a seventh dispatch argument.
  static constexpr unsigned kDecodedRetirement = 1U << 31;
  // target: where a taken block goes; kBlockTarget means block.target (a RET passes what it loaded).
  static constexpr std::uint64_t kBlockTarget = ~std::uint64_t{0};
  void retire_ether_decoded_block(const ether_arm64::Block& block, const std::uint8_t* code,
                                  std::uint64_t origin, bool taken, unsigned retired,
                                  unsigned memory_families = kDecodedRetirement, std::uint64_t target = kBlockTarget);
  bool supports_decoded_register_loop(const ether_arm64::Block& block) const noexcept;
  unsigned run_decoded_register_loop(const ether_arm64::Block& block, const std::uint8_t* code,
                                     unsigned budget, EtherLoopWork::Clock::time_point deadline);
  std::uint64_t ether_arm64_cache_trims_ = 0, ether_arm64_cache_cold_trims_ = 0;
  // Laplace cycle proof. See LaplaceCycleMode. Three stages per head, so
  // that code which never comes back to an address unchanged costs a compare:
  // a candidate is only a RIP; returning to it without a store takes the full
  // snapshot; returning again to the same state is the proof.
  enum class LaplaceStage : unsigned char { None, Candidate, Snapshot };
  static constexpr unsigned kLaplaceRetiresPerHead = 64;
  // A head revisited this many times with different registers belongs to a
  // loop that progresses. Look away for a while, longer each time.
  static constexpr unsigned kLaplaceProgressBeforeBackoff = 8, kLaplaceMaxSkip = 4096;
  LaplaceDispatch dispatch_;
  template<LaplaceGovernor::Work kind, class Fn>
  auto govern(std::uint64_t grant, Fn run) -> decltype(run()) {
    if (!directing()) return run();
    const auto tag = LaplaceDispatch::key(eip, cr3, segments[CS], opcode_, unsigned(cursor_ - eip),
        on_ram_lane() ? LaplaceDispatch::Lane : LaplaceDispatch::Boot, unsigned(grant));
    return dispatch_.governor.offer<kind>(dispatch_.stats.control, tag, grant, run);
  }
  unsigned execute_rep_batch(unsigned budget);
  unsigned execute_scan_loop_batch(unsigned budget);
  unsigned execute_shift_loop_batch(unsigned step_budget);
  unsigned execute_zero_loop_batch(unsigned step_budget, unsigned max_pages);
  unsigned execute_forward_copy_loop_batch(unsigned step_budget);
  unsigned execute_movntdq_store_batch(unsigned budget);
  std::uint64_t execute_affine_ram_rotate_loop(std::uint64_t step_budget);
  unsigned execute_pe_checksum_loop_batch(unsigned budget,
      EtherLoopWork::Clock::time_point deadline);
  unsigned execute_sha256_loop_batch(unsigned budget, EtherLoopWork::Clock::time_point deadline);
  unsigned execute_mulx_adx_chain(unsigned budget);
  unsigned execute_ci_mulsub32_loop_batch(unsigned budget);
  unsigned execute_ci_piece(unsigned budget,unsigned offset);
  unsigned execute_laplace_conversion(unsigned budget);
  unsigned execute_register_projection(unsigned budget, EtherLoopWork::Clock::time_point deadline);
  std::uint64_t execute_counter_loop_batch(std::uint64_t step_budget);
  unsigned execute_ether_arm64_block(unsigned budget, std::unique_lock<BusMutex>* bus,
      std::chrono::steady_clock::time_point deadline,
      bool* yield_turn);
  std::uint64_t laplace_bus_key() const noexcept {
    return LaplaceDispatch::key(eip, cr3, segments[CS], opcode_, unsigned(cursor_ - eip), LaplaceDispatch::Lane, 0);
  }
  unsigned try_packed_registers(unsigned budget);
  static unsigned packed_sign_mask(const std::array<std::uint8_t, 16>& bytes) noexcept {
    unsigned mask = 0;
    for (unsigned i = 0; i < 16; ++i) mask |= unsigned(bytes[i] >> 7) << i;
    return mask;
  }
  LaplaceCycleMode laplace_mode_ = LaplaceCycleMode::Off;
  LaplaceStage laplace_stage_ = LaplaceStage::None;
  bool ether_arm64_last_writes_ = false;  // the latest retired translated block stores to memory
  bool ether_arm64_last_reads_ = false;   // ... or has any memory operand
  unsigned laplace_returns_ = 0;
  unsigned laplace_retires_ = 0, laplace_progress_ = 0, laplace_skip_ = 0;
  std::uint64_t laplace_rip_ = 0, laplace_seen_instructions_ = 0, laplace_steps_ = 0;
  std::uint64_t laplace_period_ = 0;  // steps of the cycle proven last
  // try_ether_arm64_block() calls, and the call in which the recorded state
  // was last reached. Within one call without a bus no other processor runs
  // and no device ticks. A cycle that ran entirely inside the current call,
  // or that read no memory at all, therefore proves what the processor does
  // with the RAM as it is now.
  std::uint64_t laplace_call_ = 0, laplace_head_call_ = 0;
  bool laplace_cycle_reads_ = false, laplace_proof_current_ = false;
  // The snapshot keeps the deferred flag producers as they were; both sides
  // are resolved only when RIP and registers already match.
  std::uint32_t laplace_eflags_ = 0;
  ether_arm64::LazyFlags laplace_lazy_flags_;
  std::array<std::uint64_t, 16> laplace_regs_{};
  LaplaceCycleStats laplace_stats_;
  WaitStats wait_stats_;
  mutable EvolutionStats evolution_stats_;
  std::uint64_t laplace_products_ = 0, laplace_carry_words_ = 0;
  bool laplace_rsa_only_ = false;
  bool evolution_law_ = true;
  // Off unless asked for: a processor built on its own behaves as Laplace 10
  // did, path for path. The session turns the composer on (Mundo X level 4).
  bool law_composer_ = false, composer_first_ = false;
  std::uint64_t folded_stores_=0, feedback_loads_=0;
  unsigned last_circuit_width_=0;
  std::uint64_t last_circuit_boundary_=0, last_circuit_entry_=0;
  bool quantum_x86_enabled_=false;
  bool salto_enabled_=true;
  quantum_x86::Stats quantum_stats_{};
  bool private_laws_=false, laplace_circuit_=true;
  std::uint64_t circuit_steps_[2]{}, circuit_batches_=0;
  std::uint64_t private_law_steps_=0, private_law_conflicts_=0;
  // The interpreted path composes the law of a loop once and keeps it while its bytes stay.
#include "x86_laplace_read_proof.hpp"
  struct ComposedLaw {
    mutable std::unique_ptr<ReadProof> proof;
    // Scoped to one CPU and this exact decoded loop. A code edit, a new
    // guard or a slot replacement discards both positive and negative facts.
    mutable std::unique_ptr<mundo_x::laplace::DeducedLoop> deduction;
    mutable bool analyzed=false;
    std::uint64_t rip = 0;
    unsigned length = 0;
    std::array<std::uint8_t, ether_arm64::Block::kMaxBytes> bytes{};
    std::unique_ptr<const mundo_x::laplace::Plan> plan;
    ether_laws::EarlyExit guard{};
    unsigned memory_family_mask = 0;
    unsigned count = 0;                  // instructions of one round; zero when Ether does not decode the loop whole
    bool single_register_block = false;  // one block on registers alone: the older path asks for it
    std::array<std::uint8_t, retirement::size> family_mix{};
    template<class Body>
    void describe_families(const Body& body) noexcept {
      family_mix.fill(0);
      for (unsigned i = 0; i < body.count; ++i) {
        const auto& op = body.instructions[i];
        ++family_mix[unsigned(ether_arm64::instruction_family(op.kind, op.opcode))];
      }
    }
  };
  std::array<ComposedLaw, 64> composed_laws_;
  using Deduced=mundo_x::laplace::DeducedLoop;
  bool deduce_loop(const mundo_x::laplace::Plan& plan,mundo_x::laplace::Plan::Wave& wave,
                   unsigned lanes,unsigned grant,Deduced::Work& cost) {
    if(!laplace_connected() || grant<32 || plan.reject()!=mundo_x::laplace::Plan::Reject::NoDomain ||
       (eflags & (TF|0x20000U|0x10000U)) || (dr7_ & 0xffU) || interrupt_shadow_ ||
       step_trace_hook || irq_trace_hook || !is_long_mode())return false;
    auto& slot=composed_laws_[((eip>>1)^(eip>>7))&63U];
    if(slot.plan.get()!=&plan || slot.guard.stride)return false;
    if(wim_stop_ || codec_armed_)for(unsigned i=0;i<slot.length;++i)
      if(laplace_codec_stop(eip+i))return false;
    if(!slot.analyzed) {
      slot.deduction=Deduced::compile(plan);
      slot.analyzed=true;
    }
    return slot.deduction && slot.deduction->resolve(wave,lanes,grant,cost);
  }
  unsigned deduce_single(const mundo_x::laplace::Plan& plan,mundo_x::laplace::Plan::RegisterView& tail,
                         unsigned grant,Deduced::Work& cost) {
    if(grant<32 || plan.reject()!=mundo_x::laplace::Plan::Reject::NoDomain)return 0;
    mundo_x::laplace::Plan::Wave wave;
    wave.states[0]=regs;
    if(!deduce_loop(plan,wave,1,grant,cost))return 0;
    tail=wave.states[0];
    return wave.rounds[0];
  }
  void note_deduction(const Deduced::Work& cost) noexcept {
    evolution_stats_.deduced_cycles+=cost.cycles;
    evolution_stats_.deduced_cycle_probes+=cost.probes;
    evolution_stats_.deduced_tables+=cost.rows!=0;
    evolution_stats_.deduced_rows+=cost.rows;
    evolution_stats_.deduced_reuses+=cost.reuse;
    evolution_stats_.deduced_squares+=cost.squares;
  }
  const mundo_x::laplace::Plan& composed_law(const ether_arm64::Block& block, const std::uint8_t* code, unsigned length) {
    auto& slot = composed_laws_[((eip >> 1) ^ (eip >> 7)) & 63U];
    if (slot.plan && slot.rip == eip && slot.length == length && std::equal(code, code + length, slot.bytes.begin())) {
      if (!slot.guard.stride) {
        ++evolution_stats_.laws_reused;
        return *slot.plan;
      }
    }
    auto plan = mundo_x::laplace::Plan::compile(ether_laws::block_law(block));
    ++evolution_stats_.laws_compiled;
    ++evolution_stats_.laws_rejected[std::size_t(plan.reject())];
    slot.rip = eip;
    slot.length = length;
    std::copy_n(code, length, slot.bytes.begin());
    slot.proof.reset();
    slot.deduction.reset();
    slot.analyzed=false;
    slot.plan = std::make_unique<const mundo_x::laplace::Plan>(std::move(plan));
    slot.guard = {};
    slot.memory_family_mask = 0;
    slot.count = block.count;
    slot.describe_families(block);
    slot.single_register_block = true;
    return *slot.plan;
  }
  // The same cache for a whole loop, which may be several of Ether's blocks and may touch memory.
  const ComposedLaw& composed_loop(const std::uint8_t* code, unsigned length) {
    auto& slot = composed_laws_[((eip >> 1) ^ (eip >> 7)) & 63U];
    if (slot.plan && slot.rip == eip && slot.length == length && std::equal(code, code + length, slot.bytes.begin())) {
      ++evolution_stats_.laws_reused;
      return slot;
    }
    ether_laws::EarlyExit guard;
    auto loop = ether_laws::decode_loop(code, length, eip, &guard);
    // Keep the original instruction mix. The interior conditional has no
    // effect inside the proven horizon, so the usual composer owns the rest.
    if (guard.stride) loop.instructions[guard.branch].kind = ether_arm64::Instruction::Nop;
    auto plan = loop.whole ? mundo_x::laplace::Plan::compile(ether_laws::loop_law(loop)) : mundo_x::laplace::Plan();
    if (guard.stride) loop.instructions[guard.branch].kind = ether_arm64::Instruction::Conditional;
    if (loop.whole) {
      ++evolution_stats_.laws_compiled;
      ++evolution_stats_.laws_rejected[std::size_t(plan.reject())];
    }
    slot.rip = eip;
    slot.length = length;
    std::copy_n(code, length, slot.bytes.begin());
    slot.proof.reset();
    slot.deduction.reset();
    slot.analyzed=false;
    slot.plan = std::make_unique<const mundo_x::laplace::Plan>(std::move(plan));
    slot.guard = guard;
    slot.memory_family_mask = ether_laws::memory_family_mask(slot.plan->law());
    slot.count = loop.whole ? loop.count : 0;
    slot.describe_families(loop);
    slot.single_register_block = loop.whole && loop.blocks == 1 && loop.register_only;
    return slot;
  }
  // A full compiled plan supplies one first rejection. Subpart 4 observes
  // only these two reasons; a decode or an attempted dispatch earns no work.
  using PlanGroup = ObservedPlanWork EvolutionStats::*;
  static PlanGroup stage1_plan_group(mundo_x::laplace::Plan::Reject reason) noexcept {
    using Reject = mundo_x::laplace::Plan::Reject;
    if (reason == Reject::NoExit) return &EvolutionStats::nonaffine_exit_work;
    if (reason == Reject::NoDomain) return &EvolutionStats::outside_domain_work;
    return nullptr;
  }
  struct ObservedLoop {
    PlanGroup plan_group = nullptr;
    bool active = false, long_mode = false, few_rounds = false, memory_decline = false;
    unsigned length = 0, mask = 0, skip = 0;
    std::uint16_t cs = 0;
    std::uint64_t cr3 = 0, head = 0, next_rip = 0, next_retirement = 0;
    std::array<std::uint8_t, ether_arm64::Block::kMaxBytes> bytes{};
  } observed_loop_;
  void end_loop_observation(bool exited) noexcept {
    auto& loop = observed_loop_;
    if (loop.active && loop.few_rounds) {
      --evolution_stats_.few_rounds_pending[loop.memory_decline];
      ++(exited ? evolution_stats_.few_rounds_exits : evolution_stats_.few_rounds_interrupted)[loop.memory_decline];
    }
    loop.active = loop.few_rounds = false;
  }
  void observe_loop_retirements(const std::uint8_t* code, unsigned length, unsigned mask,
                                bool few, bool with_memory, unsigned skip = 0, PlanGroup plan_group = nullptr) noexcept {
    if (!length || length > observed_loop_.bytes.size() || (!mask && !few && !plan_group)) return;
    auto& loop = observed_loop_;
    const bool same = loop.active && loop.head == eip && loop.next_rip == eip &&
        loop.next_retirement == instructions && loop.length == length && loop.cr3 == cr3 &&
        loop.cs == segments[CS] && loop.long_mode == is_long_mode() && std::equal(code, code + length, loop.bytes.begin());
    if (!same) {
      // A new subpart-4 observation must not interrupt an existing short-loop
      // episode. Its next regular commit still owns any discontinuity.
      if (plan_group && !mask && !few && loop.few_rounds) return;
      end_loop_observation(false);
      loop.active = true;
      loop.head = loop.next_rip = eip;
      loop.next_retirement = instructions;
      loop.length = length;
      loop.cr3 = cr3;
      loop.cs = segments[CS];
      loop.long_mode = is_long_mode();
      loop.mask = 0;
      loop.plan_group = nullptr;
      loop.few_rounds = false;
      std::copy_n(code, length, loop.bytes.begin());
    }
    loop.mask |= mask;
    if (plan_group) loop.plan_group = plan_group;
    if (few && !loop.few_rounds) {
      loop.few_rounds = true;
      loop.memory_decline = with_memory;
      ++evolution_stats_.few_rounds_pending[with_memory];
      loop.skip = skip;
    }
  }
  void mark_few_rounds_loop(const std::uint8_t* code, unsigned length, bool with_memory,
                            unsigned ignored_prefix_steps = 0) noexcept {
    observe_loop_retirements(code, length, 0, true, with_memory, ignored_prefix_steps);
  }
  static void add_memory_family_steps(std::array<std::uint64_t, 3>& counters, unsigned mask,
                                      std::uint64_t steps) noexcept {
    for (unsigned i = 0; i < counters.size(); ++i)
      if (mask & (1U << i)) counters[i] += steps;
  }
  // These paths retire through their own verified guest instruction sequences,
  // ahead of the composer. They do not also commit a scalar or translated body.
  void note_specialized_memory_family(unsigned mask, std::uint64_t steps) noexcept {
    if (observed_loop_.active) end_loop_observation(false);
    add_memory_family_steps(evolution_stats_.memory_family_retired, mask, steps);
    add_memory_family_steps(evolution_stats_.memory_family_specialized, mask, steps);
  }
  // Called *after* retirement with the bytes the successful execution used.
  // Discontinuities (interrupt, another operator, code edit, CR3 switch) end
  // the observation. A retry of the same rejection retains one marker.
  void observe_loop_commit(std::uint64_t rip, const std::uint8_t* code, unsigned size, unsigned steps,
                           unsigned body_steps, bool long_mode, std::uint64_t source_cr3,
                           std::uint16_t source_cs, unsigned direct_mask,
                           std::uint64_t ObservedPlanWork::*route) noexcept {
    auto& loop = observed_loop_;
    if (loop.active) {
      const auto offset = rip - loop.head;
      const bool repeated = steps > body_steps;
      if (rip == loop.next_rip && instructions - steps == loop.next_retirement && long_mode == loop.long_mode &&
          loop.cr3 == source_cr3 && loop.cs == source_cs && offset < loop.length && size <= loop.length - offset &&
          (!repeated || (offset == 0 && size == loop.length && steps % body_steps == 0)) &&
          std::equal(code, code + size, loop.bytes.begin() + offset)) {
        direct_mask |= loop.mask;
        if (loop.plan_group) {
          auto& group = evolution_stats_.*loop.plan_group;
          group.*route += steps;
        }
        if (loop.few_rounds) {
          const auto skip = std::min(loop.skip, steps);
          loop.skip -= skip;
          evolution_stats_.few_rounds_retired[loop.memory_decline] += steps - skip;
        }
        loop.next_retirement = instructions;
        loop.next_rip = eip;
        if (offset + size == loop.length) {
          if (eip != loop.head) end_loop_observation(eip == rip + size);
        } else if (eip != rip + size) {
          end_loop_observation(false);
        }
      } else {
        end_loop_observation(false);
      }
    }
    add_memory_family_steps(evolution_stats_.memory_family_retired, direct_mask, steps);
  }
  // Memory laws. One entry per loop head met: when to ask again.
  struct MemoryLawSite {
    std::uint64_t rip = ~std::uint64_t{0};
    std::uint32_t wait = 0;
    std::uint8_t backoff = 0;
  };
  // Two entries per set: an inner and an outer loop head that fall together do not evict each other.
  static constexpr unsigned kMemoryLawSets = 1024;
  static constexpr std::uint64_t kMemoryLawExaminePace = 4096;  // retired instructions between two new loops
  std::uint64_t memory_law_examine_pace_ = kMemoryLawExaminePace;
  mutable std::array<std::array<MemoryLawSite, 2>, kMemoryLawSets> memory_law_sites_;
  std::uint64_t memory_law_examined_ = 0;
  MemoryLawSite* memory_law_site(std::uint64_t rip) const noexcept {
    auto& set = memory_law_sites_[(rip ^ (rip >> 10)) & (kMemoryLawSets - 1)];
    return set[0].rip == rip ? &set[0] : set[1].rip == rip ? &set[1] : nullptr;
  }
  // The entry for a loop head, taking the place of the older of the two when it is new.
  MemoryLawSite& memory_law_site_for(std::uint64_t rip) noexcept {
    if (auto* site = memory_law_site(rip)) return *site;
    auto& set = memory_law_sites_[(rip ^ (rip >> 10)) & (kMemoryLawSets - 1)];
    set[1] = set[0];
    set[0] = MemoryLawSite{};
    set[0].rip = rip;
    return set[0];
  }
  // Pages of one stream a single resolution validates; the loop goes on from there.
  unsigned try_byte_window(const std::uint8_t*,unsigned,std::uint64_t,unsigned,
                           EtherLoopWork::Clock::time_point);
  static constexpr unsigned kLawMemoryPages = 256;
  struct LawWalk {  // ascending pieces of one range: one page walk per mapping
    std::uint64_t linear = ~std::uint64_t{0}, physical = 0;
    unsigned left = 0;
  };
  struct LawRun {   // physically contiguous memory of one region
    std::uint64_t bus = 0, bytes = 0, offset = 0;  // offset: bytes from the start of the region
    std::uint16_t region = 0;
    bool store = false, source = false;
  };
  std::vector<LawRun> law_runs_;
  std::vector<std::uint32_t> law_run_order_;
  std::optional<std::uint64_t> law_memory_piece(std::uint64_t address, unsigned bytes, bool store, std::uint64_t code,
                                                unsigned code_bytes, LawWalk* walk) noexcept;
  bool law_memory_load(std::uint64_t address, unsigned bits, std::uint64_t& value) noexcept;
  bool law_memory_sum_words(const mundo_x::laplace::Plan::Region& region, unsigned word_bytes, std::uint64_t& sum, bool& closed) noexcept;
  unsigned law_memory_admit(const mundo_x::laplace::Plan::Span* spans, unsigned count, unsigned rounds,
                            std::uint64_t code, unsigned code_bytes) noexcept;
  bool law_memory_collapse(const mundo_x::laplace::Plan::Region* regions, unsigned count, std::uint64_t code,
                           unsigned code_bytes, bool& layout_conflict) noexcept;
  // This processor's memory, as the resolution of a law sees it.
  struct LawMemory {
    Cpu& cpu;
    std::uint64_t code = 0;   // where the loop's own bytes are
    unsigned code_bytes = 0;
    bool layout_conflict = false, sum_closed = true;  // AND of all successful reductions in this dispatch
    bool load(std::uint64_t address, unsigned bits, std::uint64_t& value) { return cpu.law_memory_load(address, bits, value); }
    bool single_lane_fill = false;
    unsigned admit(const mundo_x::laplace::Plan::Span* spans, unsigned count, unsigned rounds) {
      // Keep both the projected prefix and the scalar tail on one page.
      // Only an aligned, forward, consecutive stream with no reads qualifies.
      if (cpu.ram_lane_ && cpu.directing() && count == 1 && spans[0].store &&
          spans[0].bytes && spans[0].step == spans[0].bytes && !(spans[0].first % spans[0].bytes)) {
        single_lane_fill = true;
        const auto left = MemoryFabric::kPageSize - spans[0].first % MemoryFabric::kPageSize;
        rounds = std::min(rounds, unsigned(left / spans[0].bytes));
        // Only the prefix is written as a batch. The final scalar store
        // still needs to fit the page and the original scheduler grant.
        if (rounds) rounds = 1 + LaplaceDispatch::lane_elements(
            rounds - 1, spans[0].bytes, cpu.memory.lane_write_limit());
      }
      return cpu.law_memory_admit(spans, count, rounds, code, code_bytes);
    }
    bool search_closed = false;
    mundo_x::laplace::Plan::SearchResult find_word(const mundo_x::laplace::Plan::Span& span, std::uint64_t key,
                                                    bool stop_on_equal, unsigned limit);
    bool sum_words(const mundo_x::laplace::Plan::Region& region, unsigned word_bytes, std::uint64_t& sum) {
      bool closed = false;
      if (!cpu.law_memory_sum_words(region, word_bytes, sum, closed)) return false;
      sum_closed = sum_closed && closed;
      return true;
    }
    bool collapse(const mundo_x::laplace::Plan::Region* regions, unsigned count) {
      using Region = mundo_x::laplace::Plan::Region;
      if (single_lane_fill && count == 1 && regions[0].kind == Region::Fill && !regions[0].folded_word) {
        const auto& r = regions[0];
        constexpr auto page = MemoryFabric::kPageSize;
        if (!r.bytes || !r.period || r.period > r.pattern.size() || r.bytes > page - r.address % page)
          return false;
        const auto dest = cpu.law_memory_piece(r.address, unsigned(r.bytes), true, code, code_bytes, nullptr);
        if (!dest || tls_lane_violation || r.bytes > page - *dest % page) return false;
        try {
          // The same all-or-nothing lane write as REP. No representation
          // changes, watched pages, page tables, I/O or speculative stores.
          cpu.memory.prepare_write(*dest, r.bytes);
          std::array<std::uint8_t, page> block;
          const auto n = std::min<std::size_t>(r.period, r.bytes);
          std::copy_n(r.pattern.data(), n, block.data());
          mundo_x::ether_next::repeat_byte_prefix(block.data(), n, r.bytes);
          cpu.memory.write_block(*dest, block.data(), r.bytes);
          cpu.evolution_stats_.memory_fill_bytes += r.bytes;
          ++cpu.evolution_stats_.memory_regions;
          cpu.dispatch_.stats.lane_fill_bytes += r.bytes;
          return true;
        } catch (const std::exception&) { return false; }
      }
      return cpu.law_memory_collapse(regions, count, code, code_bytes, layout_conflict);
    }
  };
  struct OrderedLawMemory {
    struct Store {
      std::uint64_t bus, value;
      unsigned bytes;
    };
    Cpu& cpu;
    std::uint64_t code;
    unsigned code_bytes;
    std::vector<Store> stores;
    struct Word {
      std::uint64_t value = 0, mask = 0;
    };
    std::unordered_map<std::uint64_t, Word> overlay;

    // One store in each whole round. For copies the sole load must be the
    // exact value of that store at the same width; equal data alone proves nothing.
    bool single_store = false, direct_copy = false;
    // Local to a single ordered transaction, never shared across grants.
    bool feedback=false;
    ReadProof::Region* reads=nullptr;
    unsigned feedback_bytes=0;
    std::uint64_t feedback_linear=0, feedback_bus=0;
    std::uint64_t last_source = 0, first_linear = 0;
    std::array<std::uint64_t, 4> recent_linear{};
    std::size_t first_overlap = 0;
    struct PhysicalRun {
      std::uint64_t low = 0, end = 0;
      void include(std::uint64_t address, unsigned bytes) noexcept {
        const auto after = address + bytes;  // within the validated RAM extent
        if (!end || address > end || after < low) {
          low = address;
          end = after;
        } else {
          low = std::min(low, address);
          end = std::max(end, after);
        }
      }
    } sources{}, destinations{};
    void note_single_store(std::uint64_t address, std::uint64_t bus, unsigned bytes) noexcept;
    void count_committed_layout(unsigned rounds, unsigned body_steps) const noexcept;

    std::size_t size() const noexcept { return stores.size(); }
    bool load(std::uint64_t address, unsigned bytes, std::uint64_t& value);
    bool store(std::uint64_t address, unsigned bytes, std::uint64_t value);
    bool commit(std::size_t count);
  };
  static std::uint32_t laplace_resolved_flags(ether_arm64::LazyFlags lazy, std::uint32_t value) noexcept {
    if (lazy.pending()) lazy.materialize(value, ether_arm64::LazyFlags::kArithmetic);
    return value | 2U;
  }
  void laplace_candidate() noexcept {
    laplace_stage_ = LaplaceStage::Candidate;
    laplace_rip_ = eip;
    laplace_retires_ = 0;
  }
  void laplace_snapshot() noexcept {
    laplace_stage_ = LaplaceStage::Snapshot;
    laplace_head_call_ = laplace_call_;
    laplace_cycle_reads_ = false;
    laplace_regs_ = regs;
    laplace_eflags_ = eflags;
    laplace_lazy_flags_ = ether_lazy_flags_;
    laplace_steps_ = 0;
    laplace_retires_ = 0;
    laplace_returns_ = 0;
    ++laplace_stats_.snapshots;
  }
  // After a translated retirement of `retired` steps; true when it proves a
  // cycle. A store, or any step retired outside these observations (an
  // interpreted instruction, a loop operator, another dispatch, a reset),
  // ends the chain of proof. Interrupt and exception delivery change RIP and
  // RSP and need an interpreted IRET to come back, so they end it as well.
  bool laplace_observe_retire(unsigned retired) noexcept {
    const bool continuous = laplace_stage_ != LaplaceStage::None &&
                            instructions - retired == laplace_seen_instructions_;
    laplace_seen_instructions_ = instructions;
    if (laplace_skip_) {
      --laplace_skip_;
      laplace_stage_ = LaplaceStage::None;
      return false;
    }
    if (ether_arm64_last_writes_) {
      ++laplace_stats_.writes_stopped;
      laplace_stage_ = LaplaceStage::None;
      return false;
    }
    if (!continuous) {
      laplace_candidate();
      return false;
    }
    ++laplace_retires_;
    if (eip != laplace_rip_) {
      if (laplace_stage_ == LaplaceStage::Snapshot) {
        laplace_steps_ += retired;
        laplace_cycle_reads_ |= ether_arm64_last_reads_;
      }
      if (laplace_retires_ >= kLaplaceRetiresPerHead) {
        laplace_progress_ = 0;  // Not a tight loop: forget any backoff.
        laplace_candidate();
      }
      return false;
    }
    if (laplace_stage_ == LaplaceStage::Candidate) {
      laplace_snapshot();
      return false;
    }
    laplace_steps_ += retired;
    laplace_cycle_reads_ |= ether_arm64_last_reads_;
    if (regs != laplace_regs_ ||
        laplace_resolved_flags(ether_lazy_flags_, eflags) != laplace_resolved_flags(laplace_lazy_flags_, laplace_eflags_)) {
      // A changed state is not a proof. Keep one fixed anchor for up
      // to four visits. An alternating state can return on visits 2..4.
      // Retain every read and step since the anchor, including across
      // grants. Never replace equality with a sample-based prediction.
      ++laplace_stats_.changed_returns;
      ++laplace_returns_;
      if (++laplace_progress_ >= kLaplaceProgressBeforeBackoff) {
        const auto doubling = std::min(laplace_progress_ - kLaplaceProgressBeforeBackoff, 8U);
        laplace_skip_ = std::min(kLaplaceMaxSkip, 16U << doubling);
        laplace_stage_ = LaplaceStage::None;
      } else if (laplace_returns_ >= 4) {
        laplace_snapshot();
      } else {
        laplace_retires_ = 0;
      }
      return false;
    }
    laplace_stats_.multi_return_proofs += laplace_returns_ != 0;
    laplace_returns_ = 0;
    ++laplace_stats_.proofs;
    laplace_stats_.repeated_steps += laplace_steps_;
    laplace_stats_.longest_cycle = std::max(laplace_stats_.longest_cycle, laplace_steps_);
    laplace_period_ = laplace_steps_;
    laplace_proof_current_ = laplace_head_call_ == laplace_call_ || !laplace_cycle_reads_;
    laplace_head_call_ = laplace_call_;
    laplace_cycle_reads_ = false;
    laplace_progress_ = 0;
    laplace_steps_ = 0;
    laplace_retires_ = 0;
    return true;  // The same state: keep it, later returns repeat the proof.
  }
  // Only the caller holding a fresh exact proof can enter this method.
  // With a shared bus the scheduler may hand the turn to another CPU.
  // No device tick may occur within the granted interval.
  bool laplace_answer_cycle(unsigned budget,unsigned& completed,bool shared,bool* yield_turn) noexcept {
    if(laplace_mode_!=LaplaceCycleMode::Act || !laplace_period_ || completed>budget)return false;
    if(shared) {
      if(!yield_turn)return false;
      *yield_turn=true;
      ++laplace_stats_.yields;
      return true;
    }
    // A memory-reading proof spanning grants is observation only.
    if(!laplace_proof_current_)return false;
    const auto cycles=(budget-completed)/laplace_period_;
    if(!cycles)return false;
    const auto jumped=cycles*laplace_period_;
    retire_guest_work(jumped);
    batch_families_.cycle_without_kinds+=jumped;
    laplace_seen_instructions_=instructions;
    completed+=unsigned(jumped);
    ++laplace_stats_.jumps;
    laplace_stats_.jumped_steps+=jumped;
    return true;
  }
#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
  std::unique_ptr<mundo_x::ether_virtual::Space> ether_arm64_space_;
  std::shared_ptr<ether_arm64::Cache> ether_arm64_cache_;
  std::unique_ptr<ether_arm64::Terminal::Table> terminals_;
  bool run_terminal(const ether_arm64::Cache::Entry&,ether_arm64::Frame&,unsigned&);
  bool resolve_laplace_link(const ether_arm64::Cache::Entry&,ether_arm64::Frame&,unsigned&);
  bool ether_arm64_enabled_ = false;
  bool ether_arm64_resident_reads_ = true;
  EtherBranchMode ether_branch_mode_ = EtherBranchMode::Off;
  EtherBranchDispatch ether_branch_dispatch_;
  bool ether_arm64_dispatch_ready() const noexcept;
  bool ether_joint_pair_ready(const ether_arm64::Cache::Entry& branch, unsigned budget) const noexcept;
  template<class Dispatch>
  EtherJointCompile compile_ether_joint_pair(const std::array<std::uint64_t, 2>& successor,
                                             unsigned budget, Dispatch&& dispatch);
  const ether_arm64::Cache::Entry* cached_ether_arm64_work(EtherLoopAccess access, bool loop_only,
                                                         std::uint64_t rip) const noexcept;
  unsigned retire_ether_arm64_block(unsigned budget, unsigned loop_budget, std::unique_lock<BusMutex>* bus,
                                    ether_arm64::ResidentReadPages& resident, bool projection_only = false,
                                    EtherLoopWork::Clock::time_point deadline = EtherLoopWork::Clock::time_point::max());
  struct EtherRamView;
  unsigned run_ether_ram_view(const ether_arm64::Cache::Entry& entry, ether_arm64::Frame& frame,
                              unsigned rounds, std::unique_lock<BusMutex>& bus, unsigned& off_bus_steps);
  unsigned commit_ether_arm64_result(const ether_arm64::Cache::Entry& entry, const ether_arm64::Frame& frame,
                                      unsigned rounds, unsigned outcome, bool direct_regs, bool private_frame);
  static const void* ether_arm64_chain_next(ether_arm64::Frame* frame, unsigned outcome) noexcept;
  bool retire_ether_memory_link(const ether_arm64::Cache::Entry& entry, ether_arm64::Frame& frame,
                                unsigned outcome) noexcept;
  template <bool ParallelRead = false, bool ResidentOnly = false, bool Capture = false>
  static unsigned ether_arm64_read(ether_arm64::Frame* frame, std::uint64_t address,
                                  unsigned width) noexcept;
  static unsigned ether_arm64_write(ether_arm64::Frame* frame, std::uint64_t address,
                                    unsigned width, std::uint64_t value) noexcept;
  std::uint64_t ether_arm64_load_ram(const ether_arm64::Frame& frame, std::uint64_t physical, unsigned width);
  void ether_arm64_commit_word(std::uint64_t physical, unsigned width, std::uint64_t value);
  template <bool ParallelRead = false, bool ResidentOnly = false>
  std::optional<std::uint64_t> ether_arm64_ram_address(std::uint64_t address, unsigned width,
                                                      bool stack, Access access);
#endif
  TranslationSet& translation_set(std::uint64_t linear_page, Access access) noexcept {
    const auto index = (linear_page ^ (linear_page >> 8) ^ (linear_page >> 16) ^
                        (unsigned(access) * 73U)) &
        (page_translations_.size() - 1);
    return page_translations_[index];
  }
  bool same_translation(const CachedTranslation& entry, std::uint64_t page, unsigned policy,
                        std::uint64_t epoch) const noexcept {
    return epoch && entry.memory_epoch == epoch &&
        entry.linear_page == page && entry.cr3 == cr3 && entry.policy == policy;
  }
  bool can_cache_translations() const noexcept {
    return page_translation_cache_enabled_ && a20_enabled && !step_trace_hook &&
        !irq_trace_hook && (!mmio_claim_hook || mmio_range_claim_hook);
  }
  unsigned paging_policy(Access access) const noexcept {
    return unsigned(access) | (unsigned(cpl() == 3 && !supervisor_internal_) << 2) |
        (unsigned((efer & 0x800U) != 0) << 3) | (unsigned((cr0 & 0x10000U) != 0) << 4);
  }
  static constexpr std::uint32_t kTscMsr = 0x10U, kTscDeadlineMsr = 0x6e0U, kTscAuxMsr = 0xc0000103U;
  static constexpr std::uint32_t kCr4Tsd = 1U << 2;
  std::uint64_t tsc_offset_ = 0;
  std::uint64_t idle_clock_steps_ = 0;
  std::uint64_t timestamp_counter() const {
    if (before_timestamp_read_hook) {
      lane_board();
      before_timestamp_read_hook();
    }
    return sampled_tsc();
  }
  bool tsc_deadline_available() const noexcept {
    return local_apic_present() && tsc_deadline_read_hook && tsc_deadline_write_hook;
  }
  std::vector<std::uint8_t> decoded_;
  struct WordUndo {
    std::uint64_t address;
    std::array<std::uint8_t, 8> previous;
    unsigned count;
  };
  std::vector<WordUndo> journal_;
  struct BlockUndo { std::uint64_t address; std::size_t after_words, position; unsigned count; };
  std::vector<BlockUndo> block_journal_;
  std::vector<std::uint8_t> block_journal_bytes_;
  BootScalarTiming* boot_scalar_timing_ = nullptr;
  // Architectural descriptor/IDT/TSS reads and a supervisor stack switch are
  // performed by the virtual CPU at privilege 0, not by guest CPL3 code.
  bool supervisor_internal_ = false;
  std::uint32_t pending_simd_flags_=0;
#if defined(MUNDO_X_PC_ETHER_NEXT)
  mundo_x::ether_next::Cache ether_next_cache_{32};
  std::uint64_t ether_next_native_instructions_ = 0;
  bool ether_next_enabled_ = false;
#endif
  struct SupervisorAccess {
    Cpu& cpu;
    bool old;
    explicit SupervisorAccess(Cpu& owner) : cpu(owner), old(owner.supervisor_internal_) {
      cpu.supervisor_internal_ = true;
    }
    ~SupervisorAccess() { cpu.supervisor_internal_ = old; }
  };

  void clear_write_journal() noexcept {
    journal_.clear();
    block_journal_.clear();
    block_journal_bytes_.clear();
    // A retired instruction remains committed when a subsequent trap frame
    // fails. Start the quantum undo baseline at the same boundary as the
    // classical journal; exception-delivery retries also begin here.
    memory.commit_write_scope();
  }
  void rollback(const Snapshot& s) {
    // Only our architectural state and write* calls are transactional. Host
    // callbacks can have external side effects that cannot be rolled back.
    auto words = journal_.size();
    const auto restore_words = [&](std::size_t until) {
      while (words > until) {
        const auto& entry = journal_[--words];
        for (unsigned i = entry.count; i > 0; --i)
          memory.restore_byte(entry.address + i - 1, entry.previous[i - 1]);
      }
    };
    for (auto it = block_journal_.rbegin(); it != block_journal_.rend(); ++it) {
      restore_words(it->after_words);
      for (unsigned i = 0; i < it->count; ++i)
        memory.restore_byte(it->address + i, block_journal_bytes_[it->position + i]);
    }
    restore_words(0);
    transaction_ = false; clear_write_journal();
    ether_lazy_flags_.clear();
    regs = s.regs; segments = s.segments; eip = s.eip; eflags = s.eflags;
    cache_ = s.cache; cr0 = s.cr0; cr4 = s.cr4; cr2 = s.cr2; cr3 = s.cr3;
    efer = s.efer; fs_base = s.fs_base; gs_base = s.gs_base;
    pae_pdpte_registers_ = s.pae_pdpte_registers;
    system_call_msrs_ = s.system_call_msrs;
    gdtr = s.gdtr; idtr = s.idtr;
    ldtr = s.ldtr; tr = s.tr;
    if (s.floating) {
      const auto& floating = *s.floating;
      xmm = floating.xmm; mxcsr = floating.mxcsr; x87 = floating.x87;
      fpu_control = floating.control; fpu_status = floating.status; fpu_tags = floating.tags;
      fpu_opcode = floating.opcode; fpu_cs = floating.cs; fpu_ds = floating.ds;
      fpu_ip = floating.ip; fpu_dp = floating.dp;
    }
    tsc_offset_ = s.tsc_offset;
    apic_base_ = s.apic_base;
    apic_task_priority_ = s.apic_task_priority;
    a20_enabled = s.a20; halted = s.halted;
  }
  static void check_register(unsigned r) {
    if (r >= 16) throw std::out_of_range("register index");
  }
  std::uint64_t bus_address(std::uint64_t address) const {
    return a20_enabled ? address : address & ~std::uint64_t{0x100000};
  }
  static unsigned physical_address_width(std::uint64_t ram_bytes) noexcept {
    unsigned bits = 32;
    for (auto high = ram_bytes ? (ram_bytes - 1) >> 32 : 0; high && bits < 52; high >>= 1)
      ++bits;
    return bits;
  }
  unsigned physical_address_bits_;
  std::uint64_t physical_page_mask_;
  bool mmio_at(std::uint64_t address) const {
    const auto bus=bus_address(address);
    return mmio_claim_hook && may_decode_device(bus) && mmio_claim_hook(bus);
  }
  static std::uint64_t little_endian_word(const std::uint8_t* data, unsigned bytes) noexcept {
    std::uint64_t result = 0;
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    switch (bytes) {
      case 1: return *data;
      case 2: {
        std::uint16_t word;
        std::memcpy(&word, data, sizeof(word));
        return word;
      }
      case 4: {
        std::uint32_t word;
        std::memcpy(&word, data, sizeof(word));
        return word;
      }
      case 8: std::memcpy(&result, data, sizeof(result)); break;
      default: std::memcpy(&result, data, bytes); break;
    }
#else
    for (unsigned i = 0; i < bytes; ++i) result |= std::uint64_t(data[i]) << (8U * i);
#endif
    return result;
  }
  template <bool ParallelRead = false>
  std::uint64_t read_ram_span(std::uint64_t index, unsigned bytes) const {
    std::array<std::uint8_t, 8> data;
    if (memory.field_writes()) {
      if (memory.try_read_present_ram_block<ParallelRead>(index, data.data(), bytes))
        return little_endian_word(data.data(), bytes);
    } else if (const auto* span = memory.resident_ram_span(index, bytes, !ParallelRead)) {
      return little_endian_word(span, bytes);
    }
    if constexpr (ParallelRead) memory.read_parallel_ram_block(index, data.data(), bytes);
    else memory.read_block(index, data.data(), bytes);
    return little_endian_word(data.data(), bytes);
  }
  void write_ram_word(std::uint64_t index, unsigned bytes, std::uint64_t value) {
    std::array<std::uint8_t, 8> data;
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    std::memcpy(data.data(), &value, bytes);
#else
    for (unsigned i = 0; i < bytes; ++i) data[i] = std::uint8_t(value >> (8U * i));
#endif
    if (transaction_) {
      if (!memory.has_window_block(index, bytes)) {
        // Reserve the undo record before touching RAM. A failed preflight
        // leaves the record empty and the original bytes intact.
        journal_.push_back({index, {}, 0});
        auto& entry = journal_.back();
        memory.write_ram_block_with_previous(index, data.data(), entry.previous.data(), bytes);
        entry.count = bytes;
        return;
      }
      memory.prepare_write(index, bytes);
      WordUndo entry{index, {}, bytes};
      memory.read_block(index, entry.previous.data(), bytes);
      journal_.push_back(entry);
    }
    memory.write_block(index, data.data(), bytes);
  }
  bool bulk_memory_range(std::uint64_t address, unsigned bytes, bool allow_window = false,
                         RamProbeReject* why = nullptr) const {
    if (!bytes || address > UINT64_MAX - (bytes - 1)) {
      if (why) *why = RamProbeReject::OutsideRam;
      return false;
    }
    const auto bus = bus_address(address);
    if (bus >= memory.size() || bytes > memory.size() - bus ||
        bus_address(address + bytes - 1) != bus + bytes - 1) {
      if (why) *why = RamProbeReject::OutsideRam;
      return false;
    }
    if (mmio_claim_hook && (!mmio_range_claim_hook ||
        ((!mmio_range_claim_ceiling || bus < mmio_range_claim_ceiling) &&
         (bus >= mmio_range_claim_floor || bytes > mmio_range_claim_floor - bus) &&
         mmio_range_claim_hook(bus, bytes)))) {
      if (why) *why = mmio_range_claim_hook ? RamProbeReject::Mmio : RamProbeReject::UnknownMmioRange;
      return false;
    }
    if (!memory.has_window() || bus >= memory.window_base() + memory.window_bytes() ||
        memory.window_base() >= bus + bytes) return true;
    if (allow_window && memory.has_window_block(bus, bytes)) return true;
    if (why) *why = RamProbeReject::MappedWindow;
    return false;
  }
  bool bulk_ram_range(std::uint64_t address, unsigned bytes) const {
    return bulk_memory_range(address, bytes);
  }
  std::uint64_t read_page_entry(std::uint64_t address, bool& ordinary_ram) const {
    if (bulk_ram_range(address, 8)) return read_ram_span(bus_address(address), 8);
    ordinary_ram = false;
    return read64(address);
  }
  std::size_t physical_index(std::uint64_t address) const {
    const std::uint64_t bus = bus_address(address);
    if (bus >= memory.size()) fail("physical RAM access outside allocation", FaultCode::MemoryBounds);
    return bus;
  }
  [[noreturn]] void fail_unsupported_mmio(std::uint64_t physical, unsigned bytes, bool write) const {
    std::ostringstream message;
    message << "claimed MMIO " << (write ? "write" : "read") << " is unsupported: physical=0x"
            << std::hex << physical << ", bytes=" << std::dec << bytes;
    fail(message.str(), FaultCode::UnsupportedPort);
  }
  void preflight(std::uint64_t address, unsigned bytes) const {
    if (bytes == 0 || address > std::numeric_limits<std::uint64_t>::max() - (bytes - 1))
      fail("physical address overflow", FaultCode::MemoryBounds);
    for (unsigned i = 0; i < bytes; ++i)
      if (!mmio_at(address + i)) (void)physical_index(address + i);
  }
  template <typename Word>
  std::optional<Word> read_mmio(std::uint64_t address,
      const std::function<std::optional<Word>(std::uint64_t)>& hook) const {
    if (!hook || (address & (sizeof(Word) - 1U)) || !mmio_at(address)) return std::nullopt;
    lane_board();
      ++device_touches_;  // the Laplace director ends its run after any device access
    const BootScalarTiming::Scope sample(boot_scalar_timing_, BootTimePart::GuestIo);
    return hook(bus_address(address));
  }
  template <typename Word>
  bool write_mmio(std::uint64_t address, Word value,
                  const std::function<std::optional<bool>(std::uint64_t, Word)>& hook) {
    if (!hook || (address & (sizeof(Word) - 1U)) || !mmio_at(address)) return false;
    lane_board();
      ++device_touches_;  // the Laplace director ends its run after any device access
    const BootScalarTiming::Scope sample(boot_scalar_timing_, BootTimePart::GuestIo);
    const auto written = hook(bus_address(address), value);
    if (!written) return false;
    if (!*written) fail_unsupported_mmio(bus_address(address), sizeof(Word), true);
    return true;
  }
  std::uint64_t read_physical(std::uint64_t address, unsigned bytes) const {
    if (bytes == 4)
      if (const auto word = read_mmio(address, mmio_read32_hook)) return *word;
    if (bytes == 8)
      if (const auto word = read_mmio(address, mmio_read64_hook)) return *word;
    if (bulk_ram_range(address, bytes)) return read_ram_span(bus_address(address), bytes);
    preflight(address, bytes);
    std::uint64_t result = 0;
    for (unsigned i = 0; i < bytes; ++i) result |= std::uint64_t(read8(address + i)) << (8U * i);
    return result;
  }
  void write_physical(std::uint64_t address, unsigned bytes, std::uint64_t value) {
    if (bytes == 4 && write_mmio(address, std::uint32_t(value), mmio_write32_hook)) return;
    if (bytes == 8 && write_mmio(address, value, mmio_write64_hook)) return;
    if (bulk_ram_range(address, bytes)) {
      write_ram_word(bus_address(address), bytes, value);
      return;
    }
    preflight(address, bytes);
    bool ram_only=true;
    for (unsigned i=0;i<bytes;++i) ram_only &= !mmio_at(address+i);
    if (ram_only) {
      const auto first = physical_index(address), last = physical_index(address + bytes - 1);
      if (last == first + bytes - 1) memory.prepare_write(first, bytes);
    }
    for (unsigned i = 0; i < bytes; ++i) write8(address + i, std::uint8_t(value >> (8U * i)));
  }
  static bool canonical(std::uint64_t value) {
    return (value >> 48) == ((value & (std::uint64_t{1} << 47)) ? 0xffffU : 0U);
  }
  std::uint64_t real_segment_base(unsigned segment) const noexcept {
    // Host setup can assign a public visible selector before running guest
    // code. A guest segment load always updates both representations.
    const auto& cache = cache_[segment];
    return cache.selector == segments[segment]
        ? cache.base : std::uint64_t(segments[segment]) << 4;
  }
  void reload_real_segment(unsigned segment, std::uint16_t selector) {
    auto& cache = cache_[segment];
    segments[segment] = selector;
    cache.selector = selector;
    cache.base = std::uint64_t(selector) << 4;
    cache.valid = true;
    // A real-mode load changes the base without reloading limit or D/B.
    cache.inherited_from_real_mode = true;
  }
  std::uint64_t segment_linear(unsigned segment, std::uint64_t offset,
                               unsigned bytes, Access access) const {
    if (segment >= 6) fail("segment index", FaultCode::InvalidInstruction);
    if (is_real_mode()) {
      const auto& cache = cache_[segment];
      if (!cache.valid) fail("null/unusable real-mode segment", FaultCode::ProtectionFault);
      // Keep legacy CS overrides usable in real mode. Other registers retain
      // the memory permissions of the descriptors loaded in protected mode.
      if (segment != CS && ((access == Access::Write && !cache.writable) ||
                           (access == Access::Read && !cache.readable)))
        fail("real-mode segment access denied", FaultCode::ProtectionFault);
      const auto limit = cache.limit;
      if (bytes == 0 || offset > limit || bytes - 1 > limit - offset)
        fail("real-mode segment limit exceeded", FaultCode::SegmentLimit);
      return std::uint32_t(real_segment_base(segment) + offset);
    }
    if (is_long_mode()) {
      const auto base = segment == FS ? fs_base : segment == GS ? gs_base : 0;
      const auto address = base + offset;
      if (!canonical(address) || bytes == 0 || address > UINT64_MAX - (bytes - 1) || !canonical(address + bytes - 1))
        fail("non-canonical long-mode address", segment == SS ? FaultCode::StackFault : FaultCode::ProtectionFault);
      return address;
    }
    const auto& cache = cache_[segment];
    if (!cache.valid) fail("null/unusable protected-mode segment", FaultCode::ProtectionFault);
    if (!supervisor_internal_ && segment != CS) {
      const auto privilege = cpl();
      // On entry to protected mode the visible selector is still a real-mode
      // segment value. Its low bits become RPL only after a descriptor load.
      const auto requested = cache.inherited_from_real_mode
          ? 0U : unsigned(segments[segment] & 3U);
      if (segment == SS) {
        if (requested != privilege || cache.dpl != privilege)
          fail("protected-mode SS RPL/DPL does not match CPL", FaultCode::ProtectionFault);
      } else if (!cache.conforming && std::max(privilege,requested) > cache.dpl) {
        fail("protected-mode data-segment privilege check failed", FaultCode::ProtectionFault);
      }
    }
    const auto upper = cache.expand_down ? (cache.big ? 0xffffffffU : 0xffffU) : cache.limit;
    if (bytes == 0 || offset > upper || bytes - 1 > upper - offset ||
        (cache.expand_down && offset <= cache.limit))
      fail("protected-mode segment limit exceeded",
           segment == SS && (efer & 0x400U) ? FaultCode::StackFault : FaultCode::SegmentLimit);
    if ((access == Access::Write && (cache.code || !cache.writable)) ||
        (access == Access::Read && cache.code && !cache.readable) ||
        (access == Access::Execute && !cache.code))
      fail("protected-mode segment access denied", FaultCode::ProtectionFault);
    return std::uint32_t(cache.base + offset);
  }
  template <bool Inspect = false, bool ParallelRead = false, bool ResidentOnly = false>
  std::uint64_t translate(std::uint64_t address, Access access, bool* ordinary_page = nullptr,
                          bool speculative = false, unsigned* mapping_bytes_left = nullptr,
                          RamProbeReject* why = nullptr);
  template <bool ParallelRead = false, bool ResidentOnly = false>
  [[gnu::always_inline]] inline std::uint64_t translate_instruction(std::uint64_t linear, bool& ordinary, bool speculative = false) {
    const auto page = linear & ~std::uint64_t{0xfff};
    const auto& cached = instruction_page_;
    const bool cacheable = can_cache_translations();
    const auto policy = paging_policy(Access::Execute);
    if (cacheable && cached.tracked && cached.linear == page && cached.memory_epoch &&
        cached.memory_epoch == memory.page_table_epoch() && cached.cr3 == cr3 &&
        cached.policy == policy && (efer & 0x400U) && (cr4 & 0x20U) &&
        bulk_ram_range(cached.physical, 4096)) {
      // The mapping and permissions match. Fetch the current bytes from RAM
      // and recheck that no device owns the page on this instruction boundary.
      ordinary = true;
      ++page_translation_hits;
      ++instruction_page_reuses;
      return cached.physical | (linear & 0xfffU);
    }
    // Worker walks do not watch page-table dependencies and must not install a fetch cache entry.
    if constexpr (ParallelRead)
      return translate<false, true, ResidentOnly>(linear, Access::Execute, &ordinary, true);
    const auto physical = translate(linear, Access::Execute, &ordinary, speculative);
    // Only walks with dependency tracking can outlive the current instruction.
    instruction_page_ = {page, physical & ~std::uint64_t{0xfff},
                         memory.page_table_epoch(), cr3, policy, ordinary, ordinary && cacheable};
    return physical;
  }
  template <bool ParallelRead>
  bool prepare_ether_arm64_work(unsigned budget, EtherLoopWork& work, EtherLoopAccess access, std::uint64_t rip);
  std::uint64_t read_linear(std::uint64_t address, unsigned bytes, Access access = Access::Read) {
    if (bytes == 0 || bytes > 8 || address > UINT64_MAX - (bytes - 1))
      fail("invalid linear read width", FaultCode::InvalidInstruction);
    std::uint64_t result = 0;
    unsigned done = 0;
    while (done < bytes) {
      const auto linear = address + done;
      // One page-table walk validates the contiguous remainder of this page.
      const auto physical = translate(linear, access);
      const unsigned chunk = std::min<unsigned>(bytes - done, 0x1000U - unsigned(linear & 0xfffU));
      if (chunk > 1 && bulk_memory_range(physical, chunk, access != Access::Execute)) {
        result |= read_ram_span(bus_address(physical), chunk) << (8U * done);
      } else {
        if (bytes == 4 && chunk == 4 && access == Access::Read)
          if (const auto word = read_mmio(physical, mmio_read32_hook)) return *word;
        if (bytes == 8 && chunk == 8 && access == Access::Read)
          if (const auto word = read_mmio(physical, mmio_read64_hook)) return *word;
        for (unsigned i = 0; i < chunk; ++i)
          result |= std::uint64_t(read8(physical + i)) << (8U * (done + i));
      }
      done += chunk;
    }
    return result;
  }
  void write_linear(std::uint64_t address, unsigned bytes, std::uint64_t value) {
    // A single byte has no second address to preflight. write8 still handles
    // MMIO, A20, the Ether window, RAM preparation and rollback.
    if (bytes == 1) {
      write8(translate(address, Access::Write), std::uint8_t(value));
      return;
    }
    std::array<std::uint64_t, 8> physical{};
    if (bytes == 0 || bytes > physical.size() || address > UINT64_MAX - (bytes - 1))
      fail("invalid write width", FaultCode::InvalidInstruction);
    const bool page_local = bytes <= 0x1000U - unsigned(address & 0xfffU);
    const auto translated = page_local ? translate(address, Access::Write) : 0;
    if (page_local && bytes > 1) {
      if (bulk_memory_range(translated, bytes, true)) {
        write_ram_word(bus_address(translated), bytes, value);
        return;
      }
      if (bytes == 4 && write_mmio(translated, std::uint32_t(value), mmio_write32_hook)) return;
      if (bytes == 8 && write_mmio(translated, value, mmio_write64_hook)) return;
    }
    // Resolve one translation per touched page, then validate every physical
    // byte before committing any guest write. This preserves the previous
    // all-or-nothing preflight semantics across page boundaries.
    unsigned done = 0;
    while (done < bytes) {
      const auto linear = address + done;
      const auto first_physical = page_local ? translated : translate(linear, Access::Write);
      const unsigned chunk = std::min<unsigned>(bytes - done, 0x1000U - unsigned(linear & 0xfffU));
      for (unsigned i = 0; i < chunk; ++i) {
        physical[done + i] = first_physical + i;
        if (!mmio_at(physical[done + i])) (void)physical_index(physical[done + i]);
      }
      done += chunk;
    }
    bool contiguous=true,ram_only=true;
    for (unsigned i=0;i<bytes;++i) if (mmio_at(physical[i])) ram_only=false;
    if (ram_only) {
      const auto first=physical_index(physical[0]);
      for(unsigned i=1;i<bytes;++i)
        if(physical_index(physical[i])!=first+i)contiguous=false;
      if(contiguous)memory.prepare_write(first,bytes);
      else for(unsigned i=0;i<bytes;++i)memory.prepare_write(physical_index(physical[i]),1);
    }
    for (unsigned i = 0; i < bytes; ++i)
      write8(physical[i], std::uint8_t(value >> (8U * i)));
  }
  std::uint64_t read_segment(unsigned segment, std::uint64_t offset, unsigned bytes, Access access = Access::Read) {
    return read_linear(segment_linear(segment, offset, bytes, access), bytes, access);
  }
  void write_segment(unsigned segment, std::uint64_t offset, unsigned bytes, std::uint64_t value) {
    write_linear(segment_linear(segment, offset, bytes, Access::Write), bytes, value);
  }
  unsigned width() const { return is_long_mode() && (rex_ & 8) ? 8 : op32_ ? 4 : 2; }
  unsigned address_width() const { return is_long_mode() ? (addr32_ ? 4 : 8) : addr32_ ? 4 : 2; }
  unsigned stack_operand_width() const { return is_long_mode() ? (operand_override_ && !(rex_ & 8) ? 2 : 8) : width(); }
  unsigned stack_address_width() const { return is_long_mode() ? 8 : cache_[SS].big ? 4 : 2; }
  std::uint64_t code_mask() const { return is_long_mode() ? UINT64_MAX : cache_[CS].big ? 0xffffffffULL : 0xffffULL; }
  static std::uint64_t mask(unsigned bytes) { return bytes == 8 ? UINT64_MAX : ((std::uint64_t{1} << (8U * bytes)) - 1); }
  static std::uint64_t reverse_bytes(std::uint64_t value, unsigned bytes) {
    std::uint64_t reversed = 0;
    for (unsigned i = 0; i < bytes; ++i) {
      reversed = (reversed << 8) | (value & 0xffU);
      value >>= 8;
    }
    return reversed;
  }
  static std::uint64_t sign_bit(unsigned bytes) { return std::uint64_t{1} << (8U * bytes - 1); }
  static std::int64_t signed_value(std::uint64_t value, unsigned bytes) {
    const std::uint64_t v = value & mask(bytes);
    if (bytes == 8) return (v & sign_bit(8)) ? -1 - std::int64_t(~v) : std::int64_t(v);
    return (v & sign_bit(bytes)) ? std::int64_t(v) - (std::int64_t{1} << (8 * bytes)) : std::int64_t(v);
  }
  bool can_reuse_long_code_page(unsigned bytes) const noexcept {
    const auto offset = unsigned(cursor_ & 0xfffU);
    return !decoded_.empty() && instruction_page_.reusable &&
        instruction_page_.linear == cursor_ - offset && bytes <= 0x1000U - offset &&
        instruction_page_.memory_epoch == memory.page_table_epoch() &&
        (cr0 & 0x80000000U) && is_long_mode();
  }
  bool can_fetch_flat_unpaged_immediate(unsigned bytes) const {
    const auto& code = cache_[CS];
    return (cr0 & 0x80000001U) == 1 && !(efer & 0x400U) && a20_enabled &&
        code.valid && code.code && code.big && !code.expand_down && !code.base &&
        cursor_ <= code.limit && bytes - 1 <= code.limit - cursor_ &&
        bytes <= 0x1000U - unsigned(cursor_ & 0xfffU) && bulk_ram_range(cursor_, bytes);
  }

  std::uint8_t fetch_ram_code_byte(std::uint64_t physical) {
    if (const auto* data = instruction_bytes_.find(physical, 1)) return *data;
    if (decoded_.empty() && instruction_page_.tracked && is_long_mode()) {
      // Copy only an already mapped, resident RAM span. The next instruction
      // reads its own bytes, including any changes made by guest writes or DMA.
      if (const auto* data = memory.resident_ram_span(physical, InstructionBytes::kCapacity)) {
        std::memcpy(instruction_bytes_.bytes.data(), data, InstructionBytes::kCapacity);
        instruction_bytes_.physical = physical;
        instruction_bytes_.valid = true;
        // The copy is fetched once for the whole instruction: its later bytes,
        // up to the end of this page, come from it without another page check.
        fetch_window_linear_ = cursor_;
        fetch_window_count_ = std::min<unsigned>(InstructionBytes::kCapacity, 0x1000U - unsigned(cursor_ & 0xfffU));
        return instruction_bytes_.bytes[0];
      }
    }
    return memory.read_byte(physical);
  }
  std::uint8_t fetch8() {
    // Later bytes of an instruction whose bytes were already copied (see
    // fetch_ram_code_byte): no page check, no timing sample is running.
    if (const auto offset = cursor_ - fetch_window_linear_;
        offset < fetch_window_count_ && !decoded_.empty() && decoded_.size() < 15 && !boot_scalar_timing_) {
      const auto value = instruction_bytes_.bytes[offset];
      ++instruction_page_hits;
      ++cursor_;
      decoded_.push_back(value);
      return value;
    }
    const BootScalarTiming::Scope sample(boot_scalar_timing_, BootTimePart::Decode);
    if (decoded_.size() >= 15) fail("instruction exceeds 15 bytes", FaultCode::InvalidInstruction);
    if (can_reuse_long_code_page(1)) {
      const auto value = fetch_ram_code_byte(bus_address(instruction_page_.physical | (cursor_ & 0xfffU)));
      ++instruction_page_hits;
      ++cursor_;
      decoded_.push_back(value);
      return value;
    }
    const auto linear = segment_linear(CS, cursor_, 1, Access::Execute);
    auto physical = linear;
    bool reusable = false;
    if (cr0 & 0x80000000U) {
      const auto page = linear & ~std::uint64_t{0xfff};
      if (!decoded_.empty() && instruction_page_.reusable && instruction_page_.linear == page &&
          instruction_page_.memory_epoch == memory.page_table_epoch()) {
        physical = instruction_page_.physical | (linear & 0xfffU);
        ++instruction_page_hits;
      } else {
        bool ordinary_page;
        physical = translate_instruction(linear, ordinary_page);
      }
      reusable = instruction_page_.reusable;
    }
    const auto value = reusable ? fetch_ram_code_byte(bus_address(physical)) : read8(physical);
    ++cursor_; decoded_.push_back(value);
    return value;
  }
  std::uint64_t consume_immediate(const std::uint8_t* data, unsigned bytes) {
    decoded_.insert(decoded_.end(), data, data + bytes);
    cursor_ += bytes;
    return little_endian_word(data, bytes);
  }
  std::uint64_t immediate(unsigned bytes) {
    const bool can_fetch_block = bytes >= 2 && bytes <= 8 && decoded_.size() + bytes <= 15;
    if (can_fetch_block && can_reuse_long_code_page(bytes)) {
      // The opcode already established a readable executable RAM page.
      // Page crossings and overlength encodings keep byte-precise fetches.
      const BootScalarTiming::Scope sample(boot_scalar_timing_, BootTimePart::Decode);
      const auto physical = bus_address(instruction_page_.physical | (cursor_ & 0xfffU));
      std::array<std::uint8_t, 8> buffer;
      const auto* data = instruction_bytes_.find(physical, bytes);
      if (!data) data = memory.resident_ram_span(physical, bytes);
      if (!data) {
        memory.read_block(physical, buffer.data(), bytes);
        data = buffer.data();
      }
      instruction_page_hits += bytes;
      return consume_immediate(data, bytes);
    }
    if (can_fetch_block && can_fetch_flat_unpaged_immediate(bytes)) {
      const BootScalarTiming::Scope sample(boot_scalar_timing_, BootTimePart::Decode);
      std::array<std::uint8_t, 8> buffer;
      if (memory.try_read_present_ram_block(cursor_, buffer.data(), bytes))
        return consume_immediate(buffer.data(), bytes);
    }
    std::uint64_t value = 0;
    for (unsigned i = 0; i < bytes; ++i) value |= std::uint64_t(fetch8()) << (8 * i);
    return value;
  }
  std::uint64_t arithmetic_immediate(unsigned bytes) {
    return bytes == 8 ? std::uint64_t(signed_value(immediate(4), 4)) : immediate(bytes);
  }
  std::uint64_t get_reg(unsigned r, unsigned bytes) const {
    check_register(r);
    if (bytes == 1) return rex_ ? regs[r] & 0xffU : reg8(r);
    return regs[r] & mask(bytes);
  }
  void put_reg(unsigned r, unsigned bytes, std::uint64_t value) {
    check_register(r);
    if (bytes == 1 && rex_) regs[r] = (regs[r] & ~std::uint64_t{0xff}) | (value & 0xffU);
    else if (bytes == 1) set_reg8(r, std::uint8_t(value));
    else if (bytes == 2) set_reg16(r, std::uint16_t(value));
    else regs[r] = value & mask(bytes);  // 32-bit register writes zero the upper half.
  }
  unsigned data_segment(unsigned fallback = DS) const {
    return override_ < 0 ? fallback : unsigned(override_);
  }
  ModRM modrm(int prefetched = -1) {
    const BootScalarTiming::Scope sample(boot_scalar_timing_, BootTimePart::Decode);
    const auto encoded = prefetched < 0 ? fetch8() : unsigned(prefetched);
    const unsigned mod = encoded >> 6, group = (encoded >> 3) & 7, rm = encoded & 7;
    const unsigned reg = group + ((rex_ & 4) ? 8 : 0), rm_reg = rm + ((rex_ & 1) ? 8 : 0);
    if (mod == 3) return {reg, Operand{true, rm_reg, DS, 0, false, false}, group};
    std::uint64_t offset = 0;
    unsigned default_segment = DS;
    bool uses_esp = false, rip_relative = false;
    if (address_width() == 2) {
      switch (rm) {
        case 0: offset = reg16(EBX) + reg16(ESI); break;
        case 1: offset = reg16(EBX) + reg16(EDI); break;
        case 2: offset = reg16(EBP) + reg16(ESI); default_segment = SS; break;
        case 3: offset = reg16(EBP) + reg16(EDI); default_segment = SS; break;
        case 4: offset = reg16(ESI); break;
        case 5: offset = reg16(EDI); break;
        case 6:
          if (mod == 0) offset = immediate(2);
          else { offset = reg16(EBP); default_segment = SS; }
          break;
        case 7: offset = reg16(EBX); break;
      }
      if (mod == 1) offset += std::uint64_t(signed_value(immediate(1), 1));
      if (mod == 2) offset += immediate(2);
      offset &= 0xffffU;
    } else {
      if (rm == 4) {
        const auto sib = fetch8();
        const unsigned scale = sib >> 6, index = ((sib >> 3) & 7) + ((rex_ & 2) ? 8 : 0);
        const unsigned base_low = sib & 7, base = base_low + ((rex_ & 1) ? 8 : 0);
        if (index != 4) offset += regs[index] << scale;
        if (base_low == 5 && mod == 0) offset += std::uint64_t(signed_value(immediate(4), 4));
        else {
          offset += regs[base];
          if (base_low == ESP || base_low == EBP) default_segment = SS;
          uses_esp = base == ESP;
        }
      } else if (rm == 5 && mod == 0) {
        offset = std::uint64_t(signed_value(immediate(4), 4)); rip_relative = is_long_mode();
      } else { offset = regs[rm_reg]; if (rm == EBP) default_segment = SS; }
      if (mod == 1) offset += std::uint64_t(signed_value(immediate(1), 1));
      if (mod == 2) offset += std::uint64_t(signed_value(immediate(4), 4));
    }
    offset &= mask(address_width());
    return {reg, Operand{false, 0, data_segment(default_segment), offset, uses_esp, rip_relative}, group};
  }
  std::uint64_t operand_offset(const Operand& operand) const {
    return (operand.offset + (operand.rip_relative ? cursor_ : 0)) & mask(address_width());
  }
  std::uint64_t get(const Operand& operand, unsigned bytes) {
    return operand.is_register ? get_reg(operand.index, bytes)
        : read_segment(operand.segment, operand_offset(operand), bytes);
  }
  void put(const Operand& operand, unsigned bytes, std::uint64_t value) {
    if (operand.is_register) put_reg(operand.index, bytes, value);
    else write_segment(operand.segment, operand_offset(operand), bytes, value);
  }
  void require_lock_destination(const Operand& operand, bool modifies_memory = true) const {
    if (lock_prefix_ && (operand.is_register || !modifies_memory))
      fail("LOCK requires a writable memory destination", FaultCode::InvalidInstruction);
  }
  AtomicRam atomic_ram(std::uint64_t address, unsigned bytes) {
    AtomicRam indices{};
    // The single-vCPU board ticks between instructions. Resolve all page and
    // bus addresses before reading the operand, using write-sense access for RMW.
    for (unsigned done = 0; done < bytes;) {
      const auto linear = address + done;
      const auto physical = translate(linear, Access::Write);
      const auto chunk = std::min(bytes - done, 0x1000U - unsigned(linear & 0xfffU));
      for (unsigned i = 0; i < chunk; ++i) {
        const auto bus = physical + i;
        if (mmio_at(bus))
          fail("atomic memory operation on MMIO is unsupported", FaultCode::UnsupportedState);
        const auto index = physical_index(bus);
        if (index >= memory.window_base() && index - memory.window_base() < memory.window_bytes())
          fail("atomic memory operation on the Ether window is unsupported", FaultCode::UnsupportedState);
        indices[done + i] = index;
      }
      done += chunk;
    }
    return indices;
  }
  std::uint64_t read_atomic_ram(const AtomicRam& indices, unsigned offset, unsigned bytes) const {
    std::uint64_t value = 0;
    for (unsigned i = 0; i < bytes; ++i)
      value |= std::uint64_t(memory.read_byte(indices[offset + i])) << (8U * i);
    return value;
  }
  void write_atomic_ram(const AtomicRam& indices, unsigned offset, unsigned bytes,
                        std::uint64_t value) {
    for (unsigned i = 0; i < bytes; ++i) {
      const auto index = indices[offset + i];
      const auto previous = memory.read_byte(index);
      const auto next = std::uint8_t(value >> (8U * i));
      if (previous == next) continue;
      journal_.push_back({index, {previous}, 1});
      memory.write_byte(index, next);
    }
  }
  template<class Update>
  void modify_operand(const Operand& operand, unsigned bytes, Update update,
                      bool implicit_atomic = false) {
    if (!operand.is_register && (lock_prefix_ || implicit_atomic)) {
      const auto address = segment_linear(operand.segment, operand_offset(operand), bytes, Access::Write);
      const auto indices = atomic_ram(address, bytes);
      write_atomic_ram(indices, 0, bytes, update(read_atomic_ram(indices, 0, bytes)));
    } else {
      put(operand, bytes, update(get(operand, bytes)));
    }
  }
  void fpu_init() {
    fpu_control=0x037f;fpu_status=0;fpu_tags=0xffff;
    fpu_opcode=fpu_cs=fpu_ds=0;fpu_ip=fpu_dp=0;
    // x87 register data becomes architecturally empty; data bits are stale.
  }
  void fpu_recompute_summary() noexcept {
    if(fpu_status&~fpu_control&0x3fU)fpu_status|=0x8080U;
    else fpu_status&=~std::uint16_t(0x8080U);
  }
  static constexpr std::uint16_t fpu_normalize_control(std::uint16_t word) noexcept {
    return std::uint16_t((word&0x1f3fU)|0x0040U);
  }
  unsigned fpu_top() const {return unsigned((fpu_status>>11)&7U);}
  unsigned fpu_slot(unsigned logical) const {return (fpu_top()+logical)&7U;}
  unsigned fpu_tag(unsigned slot) const {return (fpu_tags>>(2*slot))&3U;}
  void fpu_tag_set(unsigned slot,unsigned tag) {
    fpu_tags=std::uint16_t((fpu_tags&~(3U<<(2*slot)))|((tag&3U)<<(2*slot)));
  }
  static std::uint64_t ext_significand(const Extended80& value) {
    std::uint64_t v=0;for(unsigned i=0;i<8;++i)v|=std::uint64_t(value[i])<<(8*i);
    return v;
  }
  static unsigned ext_biased_exp(const Extended80& value) {
    return unsigned(value[8])|((unsigned(value[9])&0x7fU)<<8);
  }
  static unsigned classify_ext(const Extended80& value) {
    const auto exp=ext_biased_exp(value);
    const auto sig=ext_significand(value);
    if(!exp&&!sig)return 1U; // zero
    if(exp==0x7fff||!exp||!(sig&(1ULL<<63)))return 2U; // special
    return 0U; // valid finite normal
  }
  // IEEE binary32 / binary64 -> 80-bit extended is always exact. Decode
  // exponent and fraction directly, independent of whether Android's
  // long double is IEEE binary128 or the x86 host's extended80 format.
  static Extended80 extended_from_ieee(std::uint64_t raw,unsigned width) {
    if(width!=4&&width!=8)
      throw std::runtime_error("x87 FLD IEEE source width invalid");
    const unsigned frac_bits=width==4?23U:52U;
    const unsigned exp_bits=width==4?8U:11U;
    const int bias=width==4?127:1023;
    const auto frac_mask=(std::uint64_t{1}<<frac_bits)-1U;
    const auto exp_mask=(1U<<exp_bits)-1U;
    const auto fraction=raw&frac_mask;
    const auto exponent=unsigned((raw>>frac_bits)&exp_mask);
    const auto sign=((raw>>(frac_bits+exp_bits))&1U)!=0;
    std::uint64_t significand=0;
    unsigned extended_exp=0;
    if(exponent==exp_mask) {
      extended_exp=0x7fff;
      significand=(1ULL<<63)|(fraction<<(63-frac_bits));
    }else if(exponent||fraction) {
      int e=exponent?int(exponent)-bias:1-bias;
      significand=(exponent?(1ULL<<frac_bits):0ULL)|fraction;
      if(!exponent)
        while(!(significand&(1ULL<<frac_bits))) {
          significand<<=1;--e;
        }
      extended_exp=unsigned(e+16383);
      significand<<=(63-frac_bits);
    }
    Extended80 out{};
    for(unsigned byte=0;byte<8;++byte)
      out[byte]=std::uint8_t(significand>>(byte*8));
    out[8]=std::uint8_t(extended_exp);
    out[9]=std::uint8_t((extended_exp>>8)|(sign?0x80U:0U));
    return out;
  }
  static Extended80 x87_indefinite() {
    Extended80 value{};
    value[7]=0xc0;value[8]=0xff;value[9]=0xff;
    return value; // sign=1, exponent=all ones, QNaN integer/quiet bits
  }
  void fpu_stack_fault(bool overflow) {
    // Native x87 preserves a deferred IE+SF fault when unmasked. C1 reflects
    // overflow (1) versus underflow (0). The TOP remains unchanged until
    // a masked stack operation commits; #MF may later be raised by FWAIT.
    fpu_status=std::uint16_t((fpu_status&~0x0200U)|0x0041U|
                              (overflow?0x0200U:0U));
    if(!(fpu_control&1U))fpu_status|=0x8080U; // ES+B
  }
  void fpu_arithmetic_result(x87_numeric::Result result, unsigned slot, bool pop) {
    using namespace x87_numeric;
    // A masked stack underflow stores the indefinite, not a NaN propagated
    // from the other operand.
    if (x87_underflow_) result = {x87_indefinite(), 0, false};
    fpu_status=std::uint16_t((fpu_status&~0x0200U) | (result.rounded_up?0x0200U:0U) |
                             result.exceptions);
    const auto unmasked=result.exceptions&~fpu_control&0x3fU;
    if(unmasked) fpu_status|=0x8080U; // ES+B; the next waiting instruction raises #MF.
    // Invalid operands and division by zero leave the destination unchanged.
    // Range exceptions with x87 register destinations use a biased exponent.
    if(unmasked&(Invalid|Denormal|DivideByZero)) return;
    x87[slot]=result.value;
    fpu_tag_set(slot,classify_ext(result.value));
    if(pop) fpu_retire_pop();
  }
  // The reserved precision control PC=01 rounds to 64 bits on Intel processors,
  // like PC=11; x87_numeric::finish already maps it that way.
  void fpu_arithmetic(unsigned group,const Extended80& lhs,const Extended80& rhs,
                      unsigned slot,bool pop=false,bool memory_denormal=false) {
    fpu_arithmetic_result(x87_numeric::arithmetic(group,lhs,rhs,fpu_control,memory_denormal),slot,pop);
  }
  void fpu_sqrt() {
    fpu_arithmetic_result(x87_numeric::square_root(fpu_peek(),fpu_control),fpu_slot(0),false);
  }
  void fpu_push(Extended80 value) {
    const auto top=(fpu_top()+7U)&7U;
    if(fpu_tag(top)!=3U) {
      fpu_stack_fault(!x87_underflow_);  // an empty source was the first fault: C1 stays 0
      if(!(fpu_control&1U))return; // unmasked: no TOP/data update
      value=x87_indefinite(); // masked: push Intel indefinite 80-bit
    } else fpu_status=std::uint16_t(fpu_status&~0x0200U);
    x87[top]=value;
    fpu_tag_set(top,classify_ext(value));
    fpu_status=std::uint16_t((fpu_status&~0x3800U)|(top<<11));
  }
  Extended80 fpu_peek(unsigned logical=0) const {
    const auto slot=fpu_slot(logical);
    if(fpu_tag(slot)==3U)
      fail("x87 stack underflow exception handling not implemented",FaultCode::UnsupportedState);
    return x87[slot];
  }
  void require_fpu() const {
    if(cr0&0xcU)fail("x87 CR0.TS/EM device unavailable",FaultCode::DeviceNotAvailable);
  }
#include "x86_x87_state.inc"
  static std::uint16_t load16(const std::array<std::uint8_t,512>& src,unsigned off) {
    return std::uint16_t(src[off])|(std::uint16_t(src[off+1])<<8);
  }
  static std::uint32_t load32(const std::array<std::uint8_t,512>& src,unsigned off) {
    std::uint32_t result=0;
    for(unsigned i=0;i<4;++i)result|=std::uint32_t(src[off+i])<<(i*8);
    return result;
  }
  static std::uint64_t load64(const std::array<std::uint8_t,512>& src,unsigned off) {
    return std::uint64_t(load32(src,off))|(std::uint64_t(load32(src,off+4))<<32);
  }
  static void store16(std::array<std::uint8_t,512>& dst,unsigned off,std::uint16_t value) {
    dst[off]=std::uint8_t(value);dst[off+1]=std::uint8_t(value>>8);
  }
  static void store32(std::array<std::uint8_t,512>& dst,unsigned off,std::uint32_t value) {
    for(unsigned i=0;i<4;++i)dst[off+i]=std::uint8_t(value>>(8*i));
  }
  static void store64(std::array<std::uint8_t,512>& dst,unsigned off,std::uint64_t value) {
    store32(dst,off,std::uint32_t(value));store32(dst,off+4,std::uint32_t(value>>32));
  }
  void fxstate(const Operand& memory_operand,bool restore) {
    require_memory(memory_operand);
    require_fpu();
    // With OSFXSR clear the x87 image is still available. This CPU profile
    // omits the implementation-dependent XMM and MXCSR fields in that mode.
    const bool save_simd = (cr4 & 0x200U) != 0;
    const auto access=restore?Access::Read:Access::Write;
    const auto address=segment_linear(memory_operand.segment,operand_offset(memory_operand),512,access);
    if(address&15U)fail("FXSAVE/FXRSTOR require 16-byte aligned memory",FaultCode::ProtectionFault);
    // The architecture checks all 512 bytes, including the software tail.
    // Preflight both pages exactly once before accessing the state image.
    std::array<std::size_t,512> indices{};
    for(unsigned offset=0;offset<indices.size();) {
      const auto linear=address+offset;
      const auto physical=translate(linear,access);
      const auto count=std::min(unsigned(indices.size())-offset,0x1000U-unsigned(linear&0xfffU));
      for(unsigned i=0;i<count;++i) {
        const auto bus=physical+i;
        if(mmio_at(bus))fail("FXSAVE/FXRSTOR requires RAM",FaultCode::UnsupportedState);
        const auto index=physical_index(bus);
        if(index>=memory.window_base() && index-memory.window_base()<memory.window_bytes())
          fail("FXSAVE/FXRSTOR cannot access the Ether window",FaultCode::UnsupportedState);
        indices[offset+i]=index;
      }
      offset+=count;
    }
    std::array<std::uint8_t,512> buffer{};
    if(restore) {
      for(unsigned i=0;i<(save_simd?416U:160U);++i) {
        if(!save_simd&&i>=24&&i<32)continue;
        buffer[i]=memory.read_byte(indices[i]);
      }
      const auto candidate_mxcsr=save_simd?load32(buffer,24):mxcsr;
      if(save_simd&&(candidate_mxcsr&~kMxcsrMask))
        fail("FXRSTOR reserved MXCSR bit",FaultCode::ProtectionFault);
      // Parse and validate entire image before committing any CPU state.
      const auto new_control=fpu_normalize_control(load16(buffer,0));
      const auto new_status=load16(buffer,2);
      const auto abridged=buffer[4];
      const auto new_opcode=std::uint16_t(load16(buffer,6)&0x7ffU);
      const bool wide_pointers=is_long_mode()&&(rex_&8);
      const auto new_ip=wide_pointers?load64(buffer,8):load32(buffer,8);
      const auto new_dp=wide_pointers?load64(buffer,16):load32(buffer,16);
      const auto new_cs=wide_pointers?std::uint16_t{0}:load16(buffer,12);
      const auto new_ds=wide_pointers?std::uint16_t{0}:load16(buffer,20);
      std::array<Extended80,8> new_regs{};
      std::uint16_t new_tags=0xffff;
      // FXSAVE stores DATA in logical ST(0..7) order, while FTW bits
      // describe PHYSICAL R(0..7) tags. Recover the physical data slots
      // using the TOP field from the saved x87 status word.
      const auto new_top=(new_status>>11)&7U;
      for(unsigned i=0;i<8;++i) {
        const unsigned physical=(new_top+i)&7U;
        for(unsigned j=0;j<10;++j)
          new_regs[physical][j]=buffer[32+16*i+j];
      }
      for(unsigned physical=0;physical<8;++physical)
        if(abridged&(1U<<physical))
          new_tags=std::uint16_t(
              (new_tags&~(3U<<(2*physical)))|
              (classify_ext(new_regs[physical])<<(2*physical)));

      std::array<std::array<std::uint8_t,16>,16> new_xmm=xmm;
      if(save_simd)
        for(unsigned i=0;i<xmm_count();++i)
          for(unsigned j=0;j<16;++j)new_xmm[i][j]=buffer[160+16*i+j];
      fpu_control=new_control;fpu_status=new_status;fpu_tags=new_tags;
      fpu_recompute_summary();
      fpu_opcode=new_opcode;fpu_ip=new_ip;fpu_dp=new_dp;
      fpu_cs=new_cs;fpu_ds=new_ds;x87=new_regs;
      mxcsr=candidate_mxcsr;xmm=new_xmm;
    }else{
      store16(buffer,0,fpu_control);store16(buffer,2,fpu_status);
      for(unsigned i=0;i<8;++i)
        if(fpu_tag(i)!=3U)buffer[4]|=std::uint8_t(1U<<i);
      store16(buffer,6,fpu_opcode&0x7ffU);
      const bool wide_pointers=is_long_mode()&&(rex_&8);
      if(wide_pointers){
        store64(buffer,8,fpu_ip);store64(buffer,16,fpu_dp);
      }else {
        store32(buffer,8,std::uint32_t(fpu_ip));store16(buffer,12,fpu_cs);
        store32(buffer,16,std::uint32_t(fpu_dp));store16(buffer,20,fpu_ds);
      }
      if(save_simd) {
        store32(buffer,24,mxcsr);store32(buffer,28,kMxcsrMask);
      }
      // X87 saved data ST(i) is LOGICAL, not the physical R(i)
      // position indicated by the separate abridged tag mask.
      for(unsigned i=0;i<8;++i)
        for(unsigned j=0;j<10;++j)
          buffer[32+16*i+j]=x87[fpu_slot(i)][j];
      if(save_simd)
        for(unsigned i=0;i<xmm_count();++i)
          for(unsigned j=0;j<16;++j)buffer[160+16*i+j]=xmm[i][j];
      // Bytes past the last XMM register (416-511 in 64-bit mode, 288-511
      // otherwise) are reserved or belong to software: FXSAVE leaves them as
      // they were, exactly as an Intel processor does.
      const unsigned end=160U+16U*xmm_count();
      for(unsigned i=0;i<end;++i) {
        if(!save_simd&&((i>=24&&i<32)||i>=160))continue;
        write8(indices[i],buffer[i]);
      }
    }
  }
  unsigned xmm_count() const {return is_long_mode()?16U:8U;}
  void require_xmm(unsigned index) const {
    if(index>=xmm_count())fail("XMM register index unavailable",FaultCode::InvalidInstruction);
  }
  void require_sse_state() const {
    if(!(cr4&0x200U))
      fail("SSE2 requires CR4.OSFXSR",FaultCode::InvalidInstruction);
    if(cr0&0x4U)
      fail("SSE2 disabled by CR0.EM",FaultCode::InvalidInstruction);
    if(cr0&0x8U)
      fail("SSE2 task-switched CR0.TS",FaultCode::DeviceNotAvailable);
  }
  void sha_extension(unsigned opcode_map, unsigned opcode);
  void sha_words(unsigned opcode, unsigned function, bool sha1_rounds,
                 std::array<std::uint8_t,16>& destination,
                 const std::array<std::uint8_t,16>& source);
  void aes_extension(unsigned opcode_map, unsigned opcode);
#if defined(MUNDO_X_PC_ETHER_NEXT)
  bool try_ether_next(const ModRM& operands) {
    if (!ether_next_native_host() || !ether_next_enabled_ ||
        !operands.rm.is_register || !is_long_mode() || override_ >= 0 ||
        address_override_ || lock_prefix_ || step_trace_hook || irq_trace_hook)
      return false;
    // The caller already validated this specific SSE2 register opcode and
    // its architectural state. Reuse the bytes fetched for this instruction.
    // Cpu::step still owns RIP, retirement, rollback, and device boundaries.
    mundo_x::ether_next::Guard guard;
    guard.sse2_enabled = true;
    guard.osfxsr = (cr4 & 0x200U) != 0;
    guard.cr0_em = (cr0 & 4U) != 0;
    guard.cr0_ts = (cr0 & 8U) != 0;
    guard.single_step = flag(TF);
    if (!ether_next_cache_.execute(decoded_, xmm, guard)) return false;
    ++ether_next_native_instructions_;
    return true;
  }
#endif
  std::array<std::uint8_t,16> read_xmm_operand(const Operand& m,bool aligned) {
    if(m.is_register){require_xmm(m.index);return xmm[m.index];}
    const auto address=segment_linear(m.segment,operand_offset(m),16,Access::Read);
    if(aligned&&(address&15U))fail("aligned SSE2 operand requires 16-byte alignment",FaultCode::ProtectionFault);
    std::array<std::uint8_t,16> result{};
    if (result.size() <= MemoryFabric::kPageSize - (address % MemoryFabric::kPageSize)) {
      const auto physical = translate(address, Access::Read);
      if (bulk_ram_range(physical, result.size())) {
        memory.read_block(bus_address(physical), result.data(), result.size());
        return result;
      }
    }
    for(unsigned i=0;i<16;++i)result[i]=std::uint8_t(read_linear(address+i,1));
    return result;
  }
  void write_xmm_operand(const Operand& m,const std::array<std::uint8_t,16>& value,bool aligned) {
    if(m.is_register){require_xmm(m.index);xmm[m.index]=value;return;}
    const auto address=segment_linear(m.segment,operand_offset(m),16,Access::Write);
    if(aligned&&(address&15U))fail("aligned SSE2 operand requires 16-byte alignment",FaultCode::ProtectionFault);
    if (value.size() <= MemoryFabric::kPageSize - (address % MemoryFabric::kPageSize) &&
        (!(cr0 & 0x80000000U) || can_cache_translations())) {
      const auto physical = translate(address, Access::Write);
      if (!memory.may_touch_page_tables(bus_address(physical), value.size()) &&
          try_write_ram_block(physical, value.data(), value.size())) return;
    }
    // Preflight the entire destination before the first guest byte write.
    for(unsigned i=0;i<16;++i){
      const auto p=translate(address+i,Access::Write);
      if(mmio_at(p))fail("128-bit SSE2 MMIO write unsupported",FaultCode::UnsupportedState);
      (void)physical_index(p);
    }
    for(unsigned i=0;i<16;++i)write_linear(address+i,1,value[i]);
  }
  void masked_store(const std::array<std::uint8_t,16>& data,
                    const std::array<std::uint8_t,16>& mask_bytes,unsigned bytes) {
    const auto segment=override_>=0?unsigned(override_):DS;
    const auto address=segment_linear(segment,get_reg(EDI,address_width()),bytes,Access::Write);
    std::array<std::uint64_t,16> physical{};
    // Match the modelled Intel behavior: even masked-off addresses are
    // checked, but only selected bytes reach the memory bus as stores.
    for(unsigned done=0;done<bytes;){
      const auto linear=address+done;
      const auto first=translate(linear,Access::Write);
      const auto count=std::min(bytes-done,0x1000U-unsigned(linear&0xfffU));
      for(unsigned i=0;i<count;++i){
        const auto bus=first+i;
        physical[done+i]=bus;
        if(mask_bytes[done+i]&0x80U){
          if(mmio_at(bus))
            fail("masked SIMD store cannot write MMIO",FaultCode::UnsupportedState);
          (void)physical_index(bus);
        }
      }
      done+=count;
    }
    for(unsigned i=0;i<bytes;++i)
      if(mask_bytes[i]&0x80U)memory.prepare_write(physical_index(physical[i]),1);
    for(unsigned i=0;i<bytes;++i)
      if(mask_bytes[i]&0x80U)write8(physical[i],data[i]);
  }
  static std::uint64_t packed_lane(const std::array<std::uint8_t,16>& value,
                                   unsigned offset,unsigned size) {
    std::uint64_t result=0;
    for(unsigned i=0;i<size;++i)result|=std::uint64_t(value[offset+i])<<(8*i);
    return result;
  }
  static void packed_set(std::array<std::uint8_t,16>& value,
                         unsigned offset,unsigned size,std::uint64_t bits) {
    for(unsigned i=0;i<size;++i)value[offset+i]=std::uint8_t(bits>>(8*i));
  }
  // The host rounding environment is borrowed for ONE guest operation and
  // restored even on exceptions. Volatile arithmetic forces a runtime FP op
  // at -O2; oracle tests compare status/results to real x86 hardware.
  struct HostRound {
    std::fenv_t saved{};
    explicit HostRound(std::uint32_t csr) {
      if(std::feholdexcept(&saved)!=0)
        throw std::runtime_error("host non-trapping floating environment unavailable");
      const int mode=((csr>>13)&3U)==0?FE_TONEAREST:
                     ((csr>>13)&3U)==1?FE_DOWNWARD:
                     ((csr>>13)&3U)==2?FE_UPWARD:FE_TOWARDZERO;
      if(std::fesetround(mode)!=0) {
        (void)std::fesetenv(&saved);
        throw std::runtime_error("host IEEE rounding mode unsupported");
      }
      // Compute with gradual underflow. Guest DAZ/FTZ are applied explicitly.
#if defined(__SSE__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 1)
      _mm_setcsr(_mm_getcsr()&~0x8040U); // MXCSR FTZ and DAZ.
#elif defined(__aarch64__) && (defined(__GNUC__) || defined(__clang__))
      std::uint64_t control=0;
      asm volatile("mrs %0, fpcr":"=r"(control)::"memory");
      control&=~((1ULL<<24)|3ULL); // FPCR FZ, AH and FIZ.
      asm volatile("msr fpcr, %0"::"r"(control):"memory");
#endif
    }
    ~HostRound() noexcept {(void)std::fesetenv(&saved);}
    std::uint32_t status() const {
      const int f=std::fetestexcept(FE_ALL_EXCEPT);
      return ((f&FE_INVALID)?1U:0U)|((f&FE_DIVBYZERO)?4U:0U)|
             ((f&FE_OVERFLOW)?8U:0U)|((f&FE_UNDERFLOW)?16U:0U)|
             ((f&FE_INEXACT)?32U:0U);
    }
  };
  static double fp64_from_bits(std::uint64_t bits) {
    double result{};std::memcpy(&result,&bits,sizeof(result));return result;
  }
  static std::uint64_t fp64_bits(double value) {
    std::uint64_t bits{};std::memcpy(&bits,&value,sizeof(bits));return bits;
  }
  static bool fp64_subnormal(std::uint64_t raw) {
    return (raw&0x7ff0000000000000ULL)==0 &&
           (raw&0x000fffffffffffffULL)!=0;
  }
  static bool fp64_nan(std::uint64_t raw) {
    return (raw&0x7ff0000000000000ULL)==0x7ff0000000000000ULL &&
           (raw&0x000fffffffffffffULL)!=0;
  }
  static bool fp64_snan(std::uint64_t raw) {
    return fp64_nan(raw) && !(raw&(1ULL<<51));
  }
  static std::uint32_t fp32_bits(float value) {
    std::uint32_t bits{};std::memcpy(&bits,&value,sizeof(bits));return bits;
  }
  static std::uint32_t sse_approximate_lane(std::uint32_t raw,bool rsqrt) {
    const auto sign=raw&0x80000000U;
    const auto magnitude=raw&0x7fffffffU;
    if(magnitude>0x7f800000U)return raw|0x00400000U;
    if(magnitude<0x00800000U)return sign|0x7f800000U; // Signed zero or denormal.
    if(rsqrt&&sign)return 0xffc00000U;
    if(magnitude==0x7f800000U)return sign;
    float value;
    std::memcpy(&value,&raw,sizeof(value));
    // The architectural accuracy bound does not prescribe a lookup table.
    // Round using nearest regardless of guest MXCSR and discard host flags.
    HostRound nearest(0x1f80);
    volatile double input=value;
    volatile float approximate=static_cast<float>(1.0/(rsqrt?std::sqrt(input):input));
    const auto result=fp32_bits(approximate);
    return (result&0x7f800000U)?result:sign; // RCP always flushes tiny results.
  }
  void sse_approximate(unsigned opcode) {
    if(operand_override_||(repeat_&&repeat_!=0xf3))
      fail("invalid reciprocal SSE prefix",FaultCode::InvalidInstruction);
    require_sse_state();
    const auto m=modrm();require_xmm(m.reg);
    const bool scalar=repeat_==0xf3,rsqrt=opcode==0x52;
    auto result=xmm[m.reg];
    if(scalar)packed_set(result,0,4,sse_approximate_lane(sse32_source(m.rm),rsqrt));
    else {
      const auto source=read_xmm_operand(m.rm,true);
      for(unsigned offset=0;offset<16;offset+=4)
        packed_set(result,offset,4,sse_approximate_lane(std::uint32_t(packed_lane(source,offset,4)),rsqrt));
    }
    xmm[m.reg]=result;
  }
  static bool fp32_denormal(std::uint32_t raw) {
    return (raw&0x7f800000U)==0 && (raw&0x007fffffU)!=0;
  }
  static bool fp32_nan(std::uint32_t raw) {
    return (raw&0x7f800000U)==0x7f800000U && (raw&0x007fffffU)!=0;
  }
  static bool fp32_snan(std::uint32_t raw) {
    return fp32_nan(raw) && !(raw&0x00400000U);
  }
  std::uint32_t fp32_apply_daz(std::uint32_t raw) const {
    return (mxcsr&0x40U)&&fp32_denormal(raw) ? raw&0x80000000U : raw;
  }
  static std::uint32_t fp32_order_key(std::uint32_t raw) {
    constexpr std::uint32_t sign=0x80000000U;
    if((raw&~sign)==0)raw=0;
    return (raw&sign)?~raw:(raw^sign);
  }
  static std::uint64_t fp64_order_key(std::uint64_t raw) {
    // For ordered operands the sign-adjusted bit pattern sorts numerically.
    // The two signed zeros compare equal.
    constexpr auto sign=0x8000000000000000ULL;
    if((raw&~sign)==0)raw=0;
    return (raw&sign)?~raw:(raw^sign);
  }
  std::uint64_t fp64_apply_daz(std::uint64_t raw) const {
    if((mxcsr&0x40U)&&fp64_subnormal(raw))
      return raw&0x8000000000000000ULL;
    return raw;
  }
  void simd_status(std::uint32_t flags) {
    flags&=0x3fU;
    // These exceptions are detected before the rounded result is formed.
    const auto unmasked=flags&~(mxcsr>>7);
    if(unmasked&7U)flags&=7U;
    if(!flags)return;
    mxcsr|=flags;
    if(unmasked) {
      pending_simd_flags_|=flags;
      if(!(cr4&0x400U))
        fail("unmasked SSE2 exception requires CR4.OSXMMEXCPT (#UD)",
             FaultCode::InvalidInstruction);
      fail("unmasked SSE2 SIMD floating point exception (#XM)",
           FaultCode::SimdFloatingPoint);
    }
  }
  std::uint64_t sse64_source(const Operand& source) {
    if(source.is_register){
      require_xmm(source.index);
      return packed_lane(xmm[source.index],0,8);
    }
    return read_segment(source.segment,operand_offset(source),8);
  }
  std::uint32_t sse32_source(const Operand& source) {
    if(source.is_register){require_xmm(source.index);return std::uint32_t(packed_lane(xmm[source.index],0,4));}
    return std::uint32_t(get(source,4));
  }
  template<typename Float>
  Float compute_simd_float(unsigned opcode,volatile Float a,volatile Float b) {
    switch(opcode) {
      case 0x58:{volatile Float result=a+b;return result;}
      case 0x5c:{volatile Float result=a-b;return result;}
      case 0x59:{volatile Float result=a*b;return result;}
      case 0x5e:{volatile Float result=a/b;return result;}
      case 0x51:{volatile Float result=std::sqrt(b);return result;}
      default:fail("unsupported SSE floating-point operation",FaultCode::UnsupportedOpcode);
    }
  }
  template<typename Bits>
  static std::pair<Bits,int> simd_normalized(Bits magnitude) {
    constexpr bool single=sizeof(Bits)==4;
    constexpr unsigned shift=single?23:52;
    constexpr int bias=single?127:1023;
    constexpr auto fraction=(Bits{1}<<shift)-1;
    auto exponent=int(magnitude>>shift);
    if(!exponent) {
      exponent=1;
      while(!(magnitude&(Bits{1}<<shift))){magnitude<<=1;--exponent;}
    }
    return {(Bits(bias)<<shift)|(magnitude&fraction),exponent-bias};
  }
  template<typename Float, typename Bits>
  Bits simd_float_op(unsigned opcode,Bits left_raw,Bits right_raw,std::uint32_t& status) {
    constexpr bool single=sizeof(Bits)==4;
    constexpr Bits sign=Bits{1}<<(sizeof(Bits)*8-1);
    constexpr Bits quiet=Bits{1}<<(single?22:51);
    constexpr Bits indefinite=static_cast<Bits>(single?0xffc00000ULL:0xfff8000000000000ULL);
    constexpr Bits min_normal=Bits{1}<<(single?23:52);
    constexpr Bits infinity=static_cast<Bits>(single?0x7f800000ULL:0x7ff0000000000000ULL);
    const auto nan=[](Bits raw) { if constexpr(single)return fp32_nan(raw);else return fp64_nan(raw); };
    const auto denormal=[](Bits raw) { if constexpr(single)return fp32_denormal(raw);else return fp64_subnormal(raw); };
    const auto order=[](Bits raw) { if constexpr(single)return fp32_order_key(raw);else return fp64_order_key(raw); };
    const auto daz=[&](Bits raw) { return (mxcsr&0x40U)&&denormal(raw)?raw&~(sign-1):raw; };
    left_raw=opcode==0x51?0:daz(left_raw);
    right_raw=daz(right_raw);
    const bool minmax=opcode==0x5d||opcode==0x5f;
    const bool left_nan=nan(left_raw),right_nan=nan(right_raw);
    if(left_nan||right_nan) {
      if(minmax||(left_nan&&!(left_raw&quiet))||(right_nan&&!(right_raw&quiet)))status|=1U;
      // MIN/MAX select the second operand unchanged. Arithmetic quiets
      // the first NaN in operand order, preserving its sign and payload.
      if(minmax)return right_raw;
      return (left_nan?left_raw:right_raw)|quiet;
    }
    const auto left_magnitude=left_raw&~sign,right_magnitude=right_raw&~sign;
    if(opcode==0x51&&(right_raw&sign)&&right_magnitude) {
      status|=1U;return indefinite; // Invalid precedes denormal on a negative root.
    }
    if(opcode==0x5e&&left_magnitude&&left_magnitude<infinity&&!right_magnitude) {
      status|=4U;return ((left_raw^right_raw)&sign)|infinity; // Divide-by-zero suppresses DE.
    }
    const bool denormal_source=denormal(left_raw)||denormal(right_raw);
    if(denormal_source) {
      status|=2U;
      if(!(mxcsr&(1U<<8)))return indefinite; // Unmasked DE precedes arithmetic.
    }
    if(minmax) {
      const auto l=order(left_raw),r=order(right_raw);
      if(l==r)return right_raw;
      return opcode==0x5d?(l<r?left_raw:right_raw):
                             (l>r?left_raw:right_raw);
    }
    Float left{},right{},rounded{};
    std::memcpy(&left,&left_raw,sizeof(left));
    std::memcpy(&right,&right_raw,sizeof(right));
    std::uint32_t result_status=0;
    {
      HostRound rounding(mxcsr);
      rounded=compute_simd_float(opcode,left,right);
      result_status=rounding.status();
    }
    if(result_status&1U) {
      status|=result_status;
      return indefinite;
    }
    Bits bits{};std::memcpy(&bits,&rounded,sizeof(bits));
    const auto magnitude=bits&~sign;
    bool tiny=magnitude<min_normal&&(magnitude||(result_status&16U));
    std::uint32_t normal_precision=result_status&32U;
    const bool near_tiny=magnitude<=min_normal&&(magnitude||(result_status&16U));
    const bool overflow_traps=(result_status&8U)&&!(mxcsr&(1U<<10));
    if((near_tiny||overflow_traps)&&(result_status&32U)&&
       (opcode==0x59||opcode==0x5e||overflow_traps)) {
      // Intel detects tininess from the arithmetic rounded at its precision
      // with an unbounded exponent. Rescale the original significands to a
      // portable normal operation, avoiding host underflow/tininess policy.
      constexpr int bias=single?127:1023;
      constexpr unsigned shift=single?23:52;
      auto l=simd_normalized(left_magnitude),r=simd_normalized(right_magnitude);
      if(opcode==0x58||opcode==0x5c) {
        // Overflowing finite sums cannot be produced by a zero plus a
        // representable operand. Uniform rescaling preserves their sum.
        const auto maximum=std::max(l.second,r.second);
        const auto scale=[&](auto& value) {
          const auto exponent=std::max(1,bias+value.second-maximum);
          value.first=(value.first&(min_normal-1))|(Bits(exponent)<<shift);
        };
        scale(l);scale(r);
      }
      const auto lbits=l.first|(left_raw&sign),rbits=r.first|(right_raw&sign);
      Float a{},b{};
      std::memcpy(&a,&lbits,sizeof(a));std::memcpy(&b,&rbits,sizeof(b));
      HostRound rounding(mxcsr);
      volatile Float normal=compute_simd_float(opcode,a,b);
      const Float normal_value=normal;
      Bits normalized{};std::memcpy(&normalized,&normal_value,sizeof(normalized));
      if(near_tiny) {
        const auto exponent=int((normalized&~sign)>>shift)-bias+l.second+
                            (opcode==0x59?r.second:-r.second);
        tiny=exponent<1-bias;
      }
      normal_precision=rounding.status()&32U;
    }
    if(overflow_traps)result_status=(result_status&~32U)|normal_precision;
    result_status&=~16U;
    if(tiny&&!(mxcsr&(1U<<11))) {
      result_status=(result_status&~32U)|16U|normal_precision;
    }else if((mxcsr&0x8000U)&&tiny) {
      bits&=sign;
      result_status|=16U|32U;
    }else if(tiny&&(result_status&32U))result_status|=16U;
    status|=result_status;
    return bits;
  }
  void xmm_from_word(unsigned dst,unsigned n,std::uint64_t value) {
    xmm[dst].fill(0);
    packed_set(xmm[dst],0,n,value);
  }
  void sse_logic_value(unsigned op,unsigned dst,const std::array<std::uint8_t,16>& source) {
    if(quantum_x86_enabled_ && op>=0x54 && op<=0x57) {
      constexpr unsigned map[]={0xdb,0xdf,0xeb,0xef};
      xmm[dst]=packed_integer_result<16>(map[op-0x54],xmm[dst],source);
      return;
    }
    for(unsigned i=0;i<16;++i){
      const auto lhs=xmm[dst][i],rhs=source[i];
      xmm[dst][i]=op==0x54?(lhs&rhs):
                     op==0x55?(std::uint8_t(~lhs)&rhs):
                     op==0x56?(lhs|rhs):std::uint8_t(lhs^rhs);
    }
  }
  void sse_float(unsigned opcode) {
    if(operand_override_&&repeat_)
      fail("conflicting SSE floating-point prefixes",FaultCode::InvalidInstruction);
    const bool scalar=repeat_!=0;
    const bool single=repeat_==0xf3 || (!scalar&&!operand_override_);
    const unsigned n=single?4:8;
    require_sse_state();
    const auto m=modrm();
    require_xmm(m.reg);
    std::array<std::uint8_t,16> source{};
    if(!scalar)source=read_xmm_operand(m.rm,true);
    else if(m.rm.is_register){require_xmm(m.rm.index);source=xmm[m.rm.index];}
    else packed_set(source,0,n,get(m.rm,n));
    sse_float_value(opcode,scalar,single,m.reg,source);
  }
  void sse_float_value(unsigned opcode,bool scalar,bool single,unsigned dst,
                       const std::array<std::uint8_t,16>& source) {
    const unsigned n=single?4:8;
    const auto before=xmm[dst];
    auto result=before;
    std::uint32_t aggregated_status=0;
    for(unsigned at=0;at<(scalar?n:16U);at+=n) {
      const auto left=packed_lane(before,at,n),right=packed_lane(source,at,n);
      const auto value=single?std::uint64_t(simd_float_op<float>(opcode,std::uint32_t(left),std::uint32_t(right),aggregated_status)):
                              simd_float_op<double>(opcode,left,right,aggregated_status);
      packed_set(result,at,n,value);
    }
    simd_status(aggregated_status);
    xmm[dst]=result;
  }
  std::uint64_t sse2_fp64_to_integer(std::uint64_t raw,unsigned bytes,
                                    bool truncate,std::uint32_t& status) {
    // These conversions honor DAZ without raising a denormal-operand
    // exception. Rounding a nonzero subnormal to an integer raises PE.
    raw=fp64_apply_daz(raw);
    if((raw&0x7ff0000000000000ULL)!=0x7ff0000000000000ULL) {
      HostRound mode(mxcsr);
      const auto value=fp64_from_bits(raw);
      volatile double input=value;
      // nearbyint, not rint: GCC expands rint inline on x86 as a rounding of
      // the magnitude with the sign put back, which reverses the directed
      // modes for negative values. PE is derived below, not from the host.
      volatile double rounded=truncate?std::trunc(input):std::nearbyint(input);
      const double limit=bytes==8?0x1p63:0x1p31;
      if(rounded>=-limit && rounded<limit) {
        if(rounded!=value)status|=32U;
        return std::uint64_t(static_cast<std::int64_t>(rounded));
      }
    }
    status|=1U;
    return std::uint64_t{1}<<(8*bytes-1); // Integer indefinite.
  }
  void sse_compare_bits(unsigned opcode,bool wide,unsigned dst,std::uint64_t rhs) {
    std::uint32_t status=0;
    bool unordered,equal,less,signaling,denormal;
    if(wide) {
      const auto left=fp64_apply_daz(packed_lane(xmm[dst],0,8));
      const auto right=fp64_apply_daz(rhs);
      unordered=fp64_nan(left)||fp64_nan(right);
      signaling=fp64_snan(left)||fp64_snan(right);
      denormal=fp64_subnormal(left)||fp64_subnormal(right);
      equal=fp64_order_key(left)==fp64_order_key(right);
      less=fp64_order_key(left)<fp64_order_key(right);
    }else {
      const auto left=fp32_apply_daz(std::uint32_t(packed_lane(xmm[dst],0,4)));
      const auto right=fp32_apply_daz(std::uint32_t(rhs));
      unordered=fp32_nan(left)||fp32_nan(right);
      signaling=fp32_snan(left)||fp32_snan(right);
      denormal=fp32_denormal(left)||fp32_denormal(right);
      equal=fp32_order_key(left)==fp32_order_key(right);
      less=fp32_order_key(left)<fp32_order_key(right);
    }
    if(!unordered&&denormal)status|=2U;
    if(unordered&&(opcode==0x2f||signaling))status|=1U;
    simd_status(status);
    eflags&=~std::uint32_t(CF|PF|AF|ZF|SF|OF);
    set_flag(ZF,unordered||equal);set_flag(PF,unordered);set_flag(CF,unordered||less);
  }
  void sse2_scalar_misc(unsigned opcode) {
    require_sse_state();
    const auto m=modrm();
    const bool compare=opcode==0x2e||opcode==0x2f;
    if(compare) {
      if(repeat_)fail("invalid UCOMIS/COMIS prefix",FaultCode::InvalidInstruction);
      require_xmm(m.reg);
      sse_compare_bits(opcode,operand_override_,m.reg,operand_override_?sse64_source(m.rm):sse32_source(m.rm));
      return;
    }
    if(!repeat_||operand_override_)
      fail("scalar SSE conversion requires F2 or F3",FaultCode::UnsupportedOpcode);
    const bool single=repeat_==0xf3;
    if(opcode==0x2a) { // CVTSI2SS/CVTSI2SD
      require_xmm(m.reg);
      const unsigned bytes=is_long_mode()&&(rex_&8U)?8U:4U;
      const auto integer=signed_value(get(m.rm,bytes),bytes);
      std::uint32_t status=0;
      std::uint64_t result=0;
      {
        HostRound mode(mxcsr);
        volatile std::int64_t input=integer;
        if(single) {
          volatile float converted=static_cast<float>(input);
          result=fp32_bits(converted);
        }else {
          volatile double converted=static_cast<double>(input);
          result=fp64_bits(converted);
        }
        status|=mode.status();
      }
      simd_status(status);
      packed_set(xmm[m.reg],0,single?4:8,result);
      return;
    }
    if(opcode==0x2c||opcode==0x2d) { // CVTT/CVT SS/SD to a GPR.
      const unsigned bytes=is_long_mode()&&(rex_&8U)?8U:4U;
      std::uint32_t status=0;
      const auto converted=single?sse_fp32_to_integer(sse32_source(m.rm),bytes,opcode==0x2c,status):
          sse2_fp64_to_integer(sse64_source(m.rm),bytes,opcode==0x2c,status);
      simd_status(status);
      put_reg(m.reg,bytes,converted);
      return;
    }
    fail("unsupported SSE2 scalar conversion",FaultCode::UnsupportedOpcode);
  }
  static std::uint64_t fp32_promote(std::uint32_t raw) {
    constexpr auto fraction_mask=0x007fffffU;
    const auto sign=std::uint64_t(raw&0x80000000U)<<32;
    const auto exponent=(raw>>23)&0xffU;
    auto fraction=raw&fraction_mask;
    if(exponent==0xffU)
      return sign|0x7ff0000000000000ULL|(std::uint64_t(fraction)<<29);
    if(exponent)
      return sign|(std::uint64_t(exponent+896U)<<52)|(std::uint64_t(fraction)<<29);
    if(!fraction)return sign;
    unsigned exp=897;
    while(!(fraction&0x00800000U)){fraction<<=1;--exp;}
    return sign|(std::uint64_t(exp)<<52)|(std::uint64_t(fraction&fraction_mask)<<29);
  }
  std::uint64_t sse_fp32_to_integer(std::uint32_t raw,unsigned bytes,
                                     bool truncate,std::uint32_t& status) {
    return sse2_fp64_to_integer(fp32_promote(fp32_apply_daz(raw)),bytes,truncate,status);
  }
  std::uint64_t sse2_widen_fp32(std::uint32_t raw,std::uint32_t& status) const {
    raw=fp32_apply_daz(raw);
    const auto promoted=fp32_promote(raw);
    if(fp32_snan(raw)) {
      status|=1U;
      return promoted|(1ULL<<51);
    }
    if(fp32_denormal(raw))status|=2U;
    return promoted;
  }
  std::uint32_t sse2_narrow_fp64(std::uint64_t raw,std::uint32_t& status) {
    raw=fp64_apply_daz(raw);
    const auto sign=std::uint32_t((raw>>32)&0x80000000U);
    if(fp64_nan(raw)) {
      if(fp64_snan(raw))status|=1U;
      return sign|0x7fc00000U|std::uint32_t((raw>>29)&0x003fffffU);
    }
    if(fp64_subnormal(raw))status|=2U;
    std::uint32_t result=0;
    std::uint32_t flags=0;
    {
      HostRound mode(mxcsr);
      volatile double source=fp64_from_bits(raw);
      volatile float rounded=static_cast<float>(source);
      result=fp32_bits(rounded);
      flags=mode.status();
    }
    if((flags&8U)&&!(mxcsr&(1U<<10))) {
      // The unmasked result keeps binary32 precision with an unbounded
      // exponent. Losing only exponent range does not signal precision.
      flags=(flags&~32U)|((raw&0x1fffffffU)?32U:0U);
    }
    constexpr auto single_min_normal=0x3810000000000000ULL;
    const auto magnitude=raw&0x7fffffffffffffffULL;
    if(magnitude&&magnitude<single_min_normal) {
      // x86 tests tininess after rounding to 24 significant bits with an
      // unbounded exponent, before applying the binary32 subnormal range.
      const auto rc=(mxcsr>>13)&3U;
      const bool away=(rc==1&&sign)||(rc==2&&!sign);
      const bool tiny=rc==0?magnitude<0x380ffffff0000000ULL:
                      away?magnitude<=0x380fffffe0000000ULL:true;
      flags&=~16U;
      if(tiny&&!(mxcsr&(1U<<11))) {
        // Unmasked underflow reports only precision lost in the unbounded
        // rounding, independently of rounded bits in the stored format.
        auto normalized=magnitude;
        if(fp64_subnormal(raw)) {
          while(!(normalized&(1ULL<<52)))normalized<<=1;
        }
        flags=(flags&~32U)|16U|((normalized&0x1fffffffU)?32U:0U);
      }else if(tiny&&(mxcsr&0x8000U)) {
        result=sign;
        flags|=16U|32U;
      }else if(tiny&&(flags&32U)) {
        flags|=16U;
      }
    }
    status|=flags;
    return result;
  }
  void sse2_convert_precision() { // 0F 5A: binary32/binary64
    if(operand_override_&&repeat_)
      fail("conflicting SSE2 conversion prefixes",FaultCode::InvalidInstruction);
    require_sse_state();
    const auto m=modrm();
    require_xmm(m.reg);
    const bool scalar=repeat_!=0;
    const bool widen=repeat_==0xf3||(!scalar&&!operand_override_);
    auto result=scalar?xmm[m.reg]:std::array<std::uint8_t,16>{};
    std::uint32_t status=0;
    if(widen) {
      const auto source=scalar?sse32_source(m.rm):sse64_source(m.rm);
      packed_set(result,0,8,sse2_widen_fp32(std::uint32_t(source),status));
      if(!scalar)packed_set(result,8,8,sse2_widen_fp32(std::uint32_t(source>>32),status));
    }else if(scalar) {
      packed_set(result,0,4,sse2_narrow_fp64(sse64_source(m.rm),status));
    }else{
      const auto source=read_xmm_operand(m.rm,true);
      for(unsigned lane=0;lane<2;++lane)
        packed_set(result,lane*4,4,sse2_narrow_fp64(packed_lane(source,lane*8,8),status));
    }
    simd_status(status);
    xmm[m.reg]=result;
  }
  void sse2_convert_dword() { // 0F 5B: binary32/signed32
    if(repeat_==0xf2||(operand_override_&&repeat_))
      fail("invalid SSE2 dword conversion prefix",FaultCode::InvalidInstruction);
    require_sse_state();
    const auto m=modrm();
    require_xmm(m.reg);
    const auto source=read_xmm_operand(m.rm,true);
    std::array<std::uint8_t,16> result{};
    std::uint32_t status=0;
    if(!operand_override_&&!repeat_) {
      HostRound mode(mxcsr);
      for(unsigned lane=0;lane<4;++lane) {
        volatile std::int64_t input=signed_value(packed_lane(source,lane*4,4),4);
        volatile float rounded=static_cast<float>(input);
        packed_set(result,lane*4,4,fp32_bits(rounded));
      }
      status=mode.status();
    }else{
      for(unsigned lane=0;lane<4;++lane) {
        const auto raw=std::uint32_t(packed_lane(source,lane*4,4));
        packed_set(result,lane*4,4,sse_fp32_to_integer(raw,4,repeat_==0xf3,status));
      }
    }
    simd_status(status);
    xmm[m.reg]=result;
  }
  void sse2_convert_packed() { // F3 CVTDQ2PD, F2 CVTPD2DQ, 66 CVTTPD2DQ
    const bool dq_to_pd=repeat_==0xf3 && !operand_override_;
    const bool pd_to_dq=repeat_==0xf2 && !operand_override_;
    const bool pd_to_dq_trunc=operand_override_ && repeat_==0;
    if(!dq_to_pd&&!pd_to_dq&&!pd_to_dq_trunc)
      fail("SSE2 packed integer/FP conversion requires F3/F2/66",
           FaultCode::UnsupportedOpcode);
    require_sse_state();
    const auto m=modrm();
    require_xmm(m.reg);
    std::array<std::uint8_t,16> result{};
    if(dq_to_pd) {
      std::uint64_t low=0;
      if(m.rm.is_register) {
        require_xmm(m.rm.index);
        low=packed_lane(xmm[m.rm.index],0,8);
      }else low=get(m.rm,8);
      for(unsigned i=0;i<2;++i) {
        const auto raw=(low>>(i*32))&0xffffffffULL;
        const auto signed_int=(raw&0x80000000ULL)?
            std::int64_t(raw)-0x100000000LL:std::int64_t(raw);
        packed_set(result,i*8,8,fp64_bits(static_cast<double>(signed_int)));
      }
    }else{
      const auto source=read_xmm_operand(m.rm,true);
      std::uint32_t flags=0;
      for(unsigned i=0;i<2;++i) {
        const auto converted=sse2_fp64_to_integer(packed_lane(source,i*8,8),4,
                                                  pd_to_dq_trunc,flags);
        packed_set(result,i*4,4,converted);
      }
      simd_status(flags); // full packed conversion must be atomic on #XM
    }
    xmm[m.reg]=result; // upper64 zero for packed FP->DQ
  }
  void sse_cmp_vector() {
    if(operand_override_&&repeat_)fail("conflicting SSE CMP prefixes",FaultCode::InvalidInstruction);
    const bool scalar=repeat_!=0;
    const bool single=repeat_==0xf3||(!scalar&&!operand_override_);
    const unsigned n=single?4:8;
    require_sse_state();
    const auto m=modrm();
    require_xmm(m.reg);
    // Decode imm8 first: RIP-relative address is based on the next IP.
    const auto predicate=unsigned(immediate(1))&7U;
    const auto before=xmm[m.reg];
    auto result=before;
    std::array<std::uint8_t,16> source{};
    if(scalar)packed_set(source,0,n,single?sse32_source(m.rm):sse64_source(m.rm));
    else source=read_xmm_operand(m.rm,true);
    std::uint32_t status=0;
    const bool signaling=(predicate==1U||predicate==2U||
                          predicate==5U||predicate==6U);
    for(unsigned off=0;off<(scalar?n:16U);off+=n){
      bool unordered,snan,denormal;
      std::uint64_t a,b;
      if(single) {
        const auto left=fp32_apply_daz(std::uint32_t(packed_lane(before,off,n)));
        const auto right=fp32_apply_daz(std::uint32_t(packed_lane(source,off,n)));
        unordered=fp32_nan(left)||fp32_nan(right);
        snan=fp32_snan(left)||fp32_snan(right);
        denormal=fp32_denormal(left)||fp32_denormal(right);
        a=fp32_order_key(left);b=fp32_order_key(right);
      }else {
        const auto left=fp64_apply_daz(packed_lane(before,off,n));
        const auto right=fp64_apply_daz(packed_lane(source,off,n));
        unordered=fp64_nan(left)||fp64_nan(right);
        snan=fp64_snan(left)||fp64_snan(right);
        denormal=fp64_subnormal(left)||fp64_subnormal(right);
        a=fp64_order_key(left);b=fp64_order_key(right);
      }
      if(!unordered&&denormal)status|=2U;
      if((unordered&&signaling)||snan)status|=1U;
      bool matching=false;
      switch(predicate){
        case 0:matching=!unordered&&a==b;break;          // EQ
        case 1:matching=!unordered&&a<b;break;           // LT
        case 2:matching=!unordered&&a<=b;break;          // LE
        case 3:matching=unordered;break;                 // UNORD
        case 4:matching=unordered||a!=b;break;           // NEQ
        case 5:matching=unordered||!(a<b);break;          // NLT
        case 6:matching=unordered||!(a<=b);break;         // NLE
        case 7:matching=!unordered;break;                // ORD
      }
      packed_set(result,off,n,matching?UINT64_MAX:0);
    }
    simd_status(status); // all lanes first, then exception before commit
    xmm[m.reg]=result;
  }
  static void shift_packed_lanes(std::array<std::uint8_t,16>& value,
                                 unsigned bytes, std::uint64_t count, unsigned operation,
                                 unsigned vector_bytes = 16) {
    const unsigned bits = 8U * bytes;
    const auto lane_mask = mask(bytes);
    // /2 = logical right, /4 = arithmetic right, /6 = logical left.
    if (operation == 4) count = std::min<std::uint64_t>(count, bits - 1);
    else if (count >= bits) { value.fill(0); return; }
    if (count == 0) return;
    for (unsigned offset = 0; offset < vector_bytes; offset += bytes) {
      const auto lane = packed_lane(value, offset, bytes);
      auto shifted = operation == 6 ? lane << count : lane >> count;
      if (operation == 4 && (lane & sign_bit(bytes)))
        shifted |= lane_mask ^ (lane_mask >> count);
      packed_set(value, offset, bytes, shifted);
    }
  }
  void sse_integer_shift_immediate(unsigned opcode) {
    if (!operand_override_ || repeat_)
      fail("packed integer immediate shift requires 66", FaultCode::UnsupportedOpcode);
    require_sse_state();
    const auto m = modrm();
    const bool byte_shift = opcode == 0x73 && (m.group == 3 || m.group == 7);
    const bool lane_shift = m.group == 2 || m.group == 6 || (opcode != 0x73 && m.group == 4);
    if (!m.rm.is_register || (!byte_shift && !lane_shift))
      fail("invalid packed integer immediate shift", FaultCode::InvalidInstruction);
    require_xmm(m.rm.index);
    const auto count = unsigned(immediate(1));
    auto& dest = xmm[m.rm.index];
    if (!byte_shift) {
      shift_packed_lanes(dest, 2U << (opcode - 0x71U), count, m.group);
      return;
    }
    const auto source = dest;
    for (unsigned i = 0; i < 16; ++i) {
      const int src = m.group == 3 ? int(i) + int(count) : int(i) - int(count);
      dest[i] = src >= 0 && src < 16 ? source[unsigned(src)] : 0;
    }
  }
  void sse_integer(unsigned opcode) {
    if(!operand_override_||repeat_)
      fail("packed integer SSE2 requires 66 prefix",FaultCode::UnsupportedOpcode);
    require_sse_state();
    const auto m=modrm();require_xmm(m.reg);
#if defined(MUNDO_X_PC_ETHER_NEXT)
    switch (opcode) {
      case 0xdb: case 0xdf: case 0xeb: // PAND/PANDN/POR
        if(quantum_x86_enabled_)break;
        [[fallthrough]];
      case 0xfc: case 0xfd: case 0xfe: case 0xd4: // PADD
      case 0xf8: case 0xf9: case 0xfa: case 0xfb: // PSUB
        if (try_ether_next(m)) return;
        break;
      default: break;
    }
#endif
    xmm[m.reg]=packed_integer_result<16>(opcode,xmm[m.reg],read_xmm_operand(m.rm,true));
  }
  template<unsigned vector_bytes>
  std::array<std::uint8_t,16> packed_integer_result(unsigned opcode,
        const std::array<std::uint8_t,16>& lhs,const std::array<std::uint8_t,16>& rhs) {
    static_assert(vector_bytes == 8 || vector_bytes == 16);
    constexpr unsigned half=vector_bytes/2;
    auto result=lhs;
    switch(opcode){
      case 0xdb: case 0xdf: case 0xeb: case 0xef: { // PAND, PANDN, POR, PXOR
        if(quantum_x86_enabled_) {
          quantum_x86::Register<2> q;
          if(q.begin(vector_bytes*8)) {
            for(unsigned j=0;j<vector_bytes/8;++j) {
              auto a=packed_lane(lhs,j*8,8);
              if(opcode==0xdf)a=~a;
              const auto b=packed_lane(rhs,j*8,8);
              quantum_x86::logic(q,j,opcode==0xef?6u:opcode==0xeb?1u:4u,a,b);
            }
            for(unsigned j=0;j<vector_bytes/8;++j)packed_set(result,j*8,8,q.observe(j));
            ++quantum_stats_.simd;
            quantum_stats_.graph(vector_bytes*8);
            return result;
          }
          ++quantum_stats_.fallbacks;
        }
        for(unsigned i=0;i<vector_bytes;++i)
          result[i]=opcode==0xdb?std::uint8_t(lhs[i]&rhs[i]):
                    opcode==0xdf?std::uint8_t(~lhs[i]&rhs[i]):
                                     opcode==0xeb?std::uint8_t(lhs[i]|rhs[i]):
                                     std::uint8_t(lhs[i]^rhs[i]);
        break;
      }
      case 0x60: case 0x61: case 0x62: case 0x6c:
      case 0x68: case 0x69: case 0x6a: case 0x6d: { // PUNPCK low/high
        const bool high=(opcode==0x68||opcode==0x69||opcode==0x6a||opcode==0x6d);
        const unsigned size=(opcode==0x60||opcode==0x68)?1U:
                            (opcode==0x61||opcode==0x69)?2U:
                            (opcode==0x62||opcode==0x6a)?4U:8U;
        const unsigned first=high?half:0U;
        for(unsigned i=0;i<half/size;++i){
          for(unsigned j=0;j<size;++j) {
            result[(2*i)*size+j]=lhs[first+i*size+j];
            result[(2*i+1)*size+j]=rhs[first+i*size+j];
          }
        }
        break;
      }
      case 0x63: case 0x67: case 0x6b: { // PACKSSWB, PACKUSWB, PACKSSDW.
        const unsigned bytes = opcode == 0x6b ? 2U : 1U;
        const auto low = opcode == 0x67 ? 0 : -(std::int64_t{1} << (8U * bytes - 1));
        const auto high = opcode == 0x67 ? 255 : -low - 1;
        for (unsigned lane = 0; lane < half / bytes; ++lane) {
          const auto at = lane * bytes;
          const auto l = signed_value(packed_lane(lhs, at * 2, bytes * 2), bytes * 2);
          const auto r = signed_value(packed_lane(rhs, at * 2, bytes * 2), bytes * 2);
          packed_set(result, at, bytes, std::uint64_t(std::clamp(l, low, high)));
          packed_set(result, at + half, bytes, std::uint64_t(std::clamp(r, low, high)));
        }
        break;
      }
      case 0xd8: case 0xd9: case 0xdc: case 0xdd:
      case 0xe8: case 0xe9: case 0xec: case 0xed: { // Saturating PADD/PSUB.
        const unsigned bytes = (opcode & 1U) + 1;
        const bool is_signed = (opcode & 0x20U) != 0;
        const bool subtract = (opcode & 4U) == 0;
        const auto low = is_signed ? -(std::int64_t{1} << (8U * bytes - 1)) : 0;
        const auto high = is_signed ? -low - 1 : std::int64_t(mask(bytes));
        for (unsigned at = 0; at < vector_bytes; at += bytes) {
          const auto left = packed_lane(lhs, at, bytes), right = packed_lane(rhs, at, bytes);
          const auto l = is_signed ? signed_value(left, bytes) : std::int64_t(left);
          const auto r = is_signed ? signed_value(right, bytes) : std::int64_t(right);
          const auto answer = std::clamp(subtract ? l - r : l + r, low, high);
          packed_set(result, at, bytes, std::uint64_t(answer));
        }
        break;
      }
      case 0xd5: case 0xe4: case 0xe5: { // PMULLW, PMULHUW, PMULHW.
        for (unsigned at = 0; at < vector_bytes; at += 2) {
          const auto l = packed_lane(lhs, at, 2), r = packed_lane(rhs, at, 2);
          const auto product = opcode == 0xe5
              ? std::uint64_t(signed_value(l, 2) * signed_value(r, 2)) : l * r;
          packed_set(result, at, 2, opcode == 0xd5 ? product : product >> 16);
        }
        break;
      }
      case 0xf4: { // PMULUDQ multiplies even dwords into qwords.
        for (unsigned at = 0; at < vector_bytes; at += 8)
          packed_set(result, at, 8, packed_lane(lhs, at, 4) * packed_lane(rhs, at, 4));
        break;
      }
      case 0xf5: { // PMADDWD wraps the sum of two signed word products.
        for (unsigned at = 0; at < vector_bytes; at += 4) {
          const auto first = signed_value(packed_lane(lhs, at, 2), 2) *
                             signed_value(packed_lane(rhs, at, 2), 2);
          const auto second = signed_value(packed_lane(lhs, at + 2, 2), 2) *
                              signed_value(packed_lane(rhs, at + 2, 2), 2);
          packed_set(result, at, 4, std::uint64_t(first + second));
        }
        break;
      }
      case 0xda: case 0xde: case 0xea: case 0xee: { // PMINUB, PMAXUB, PMINSW, PMAXSW.
        const unsigned bytes = (opcode & 0x20U) ? 2U : 1U;
        const bool maximum = (opcode & 4U) != 0;
        for (unsigned at = 0; at < vector_bytes; at += bytes) {
          const auto left = packed_lane(lhs, at, bytes), right = packed_lane(rhs, at, bytes);
          const auto l = bytes == 2 ? signed_value(left, bytes) : std::int64_t(left);
          const auto r = bytes == 2 ? signed_value(right, bytes) : std::int64_t(right);
          packed_set(result, at, bytes, std::uint64_t(maximum ? std::max(l, r) : std::min(l, r)));
        }
        break;
      }
      case 0xe0: case 0xe3: { // PAVGB/PAVGW round the unsigned mean upward.
        const unsigned bytes = (opcode & 1U) + 1;
        for (unsigned at = 0; at < vector_bytes; at += bytes) {
          const auto l = packed_lane(lhs, at, bytes), r = packed_lane(rhs, at, bytes);
          packed_set(result, at, bytes, (l + r + 1) / 2);
        }
        break;
      }
      case 0xf6: { // PSADBW writes one zero-extended sum per qword.
        for (unsigned at = 0; at < vector_bytes; at += 8) {
          unsigned sum = 0;
          for (unsigned i = at; i < at + 8; ++i)
            sum += lhs[i] >= rhs[i] ? lhs[i] - rhs[i] : rhs[i] - lhs[i];
          packed_set(result, at, 8, sum);
        }
        break;
      }
      case 0xd1: case 0xd2: case 0xd3: // PSRLW/D/Q.
      case 0xe1: case 0xe2:            // PSRAW/D.
      case 0xf1: case 0xf2: case 0xf3: // PSLLW/D/Q.
        shift_packed_lanes(result, 2U << ((opcode & 3U) - 1), packed_lane(rhs, 0, 8),
                           opcode < 0xe0 ? 2 : opcode < 0xf0 ? 4 : 6,vector_bytes);
        break;
      case 0x74: { // PCMPEQB
        for (unsigned i = 0; i < vector_bytes; ++i) result[i] = lhs[i] == rhs[i] ? 0xff : 0;
        break;
      }
      default: { // Packed integer wrapping arithmetic and comparisons.
        const bool is_compare=(opcode>=0x74&&opcode<=0x76)||
                               (opcode>=0x64&&opcode<=0x66);
        const bool is_add=(opcode>=0xfc&&opcode<=0xfe)||opcode==0xd4;
        const bool is_sub=(opcode>=0xf8&&opcode<=0xfa)||opcode==0xfb;
        if(!is_compare&&!is_add&&!is_sub)
          fail("packed SSE2 arithmetic opcode not implemented",FaultCode::UnsupportedOpcode);
        const unsigned size=
          (opcode==0x74||opcode==0x64||opcode==0xfc||opcode==0xf8)?1U:
          (opcode==0x75||opcode==0x65||opcode==0xfd||opcode==0xf9)?2U:
          (opcode==0x76||opcode==0x66||opcode==0xfe||opcode==0xfa)?4U:8U;
        const auto lane_mask=size==8?UINT64_MAX:((1ULL<<(8*size))-1);
        for(unsigned offset=0;offset<vector_bytes;offset+=size){
          const auto l=packed_lane(lhs,offset,size);
          const auto r=packed_lane(rhs,offset,size);
          std::uint64_t next=0;
          if(is_compare) {
            const bool matches=opcode>=0x74?
                l==r:signed_value(l,size)>signed_value(r,size);
            next=matches?lane_mask:0;
          }else next=is_add?l+r:l-r;
          packed_set(result,offset,size,next);
        }
        break;
      }
    }
    return result;
  }
#include "x86_mmx.inc"
#include "x86_sse3.inc"
#include "x86_sse41.inc"
#include "x86_sse42.inc"
  void require_memory(const Operand& operand) const {
    if (operand.is_register) fail("instruction requires a memory operand", FaultCode::InvalidInstruction);
  }
  void szp(std::uint64_t value, unsigned bytes) {
    value &= mask(bytes);
    set_flag(SF, (value & sign_bit(bytes)) != 0);
    set_flag(ZF, value == 0);
    unsigned parity = value & 0xffU;
    parity ^= parity >> 4; parity ^= parity >> 2; parity ^= parity >> 1;
    set_flag(PF, (parity & 1U) == 0);
  }
  // Group 1: ADD, OR, ADC, SBB, AND, SUB, XOR, CMP.
  std::uint64_t alu(unsigned operation, std::uint64_t a, std::uint64_t b, unsigned bytes) {
    const auto m = mask(bytes), sign = sign_bit(bytes);
    a &= m; b &= m;
    if (quantum_x86_enabled_) {
      quantum_x86::Answer q;
      if (quantum_x86::run(operation,a,b,(operation==2 || operation==3) && flag(CF),
                           bytes,q,quantum_stats_)) {
        // One publication. Logical instructions preserve even a lazy AF.
        const bool logical=operation==1 || operation==4 || operation==6;
        const unsigned changed=ether_arm64::LazyFlags::kArithmetic & ~(logical?AF:0u);
        if(ether_lazy_flags_.pending()&changed)
          ether_arm64_stats_.lazy_flags_overwritten+=ether_lazy_flags_.discard(changed);
        unsigned next=2u | (q.carry?CF:0u) | (q.value&sign?SF:0u) |
          (!q.value?ZF:0u) | (!__builtin_parity(unsigned(q.value)&255u)?PF:0u);
        if(!logical) {
          const bool sub=operation==3 || operation==5 || operation==7;
          next|=(((sub?(a^b):~(a^b))&(a^q.value)&sign)?OF:0u) |
                unsigned((a^b^q.value)&AF);
        }
        eflags=(eflags&~changed)|next;
        return q.value;
      }
      ++quantum_stats_.fallbacks;  // No guest flags or registers changed.
    }
    std::uint64_t result;
    if (operation == 1 || operation == 4 || operation == 6) {
      result = operation == 1 ? a | b : operation == 4 ? a & b : a ^ b;
      set_flag(CF, false); set_flag(OF, false);
      // AF is architecturally undefined for logical operations: preserve it.
    } else {
      const unsigned carry = (operation == 2 || operation == 3) && flag(CF) ? 1 : 0;
      const bool subtract = operation == 3 || operation == 5 || operation == 7;
      if (laplace_arithmetic() && (operation == 2 || operation == 3)) {
        const auto word = subtract ? mundo_x::laplace::resolve_word_carry<true>(a, b, carry, bytes * 8)
                                   : mundo_x::laplace::resolve_word_carry<false>(a, b, carry, bytes * 8);
        result = word.value;
        set_flag(CF, word.carry);
        const auto overflow_inputs = subtract ? (a ^ b) : ~(a ^ b);
        set_flag(OF, (overflow_inputs & (a ^ result) & sign) != 0);
        ++laplace_carry_words_;
      } else if (subtract) {
        result = (a - b - carry) & m;
        set_flag(CF, a < b || (carry && a == b));
        set_flag(OF, ((a ^ b) & (a ^ result) & sign) != 0);
      } else {
        const auto partial = a + b, full = partial + carry;
        result = full & m;
        set_flag(CF, bytes == 8 ? (partial < a || full < partial) : full > m);
        set_flag(OF, (~(a ^ b) & (a ^ result) & sign) != 0);
      }
      set_flag(AF, ((a ^ b ^ result) & 0x10U) != 0);
    }
    szp(result, bytes);
    return result;
  }
  bool condition(unsigned cc) const {
    switch (cc) {
      case 0: return flag(OF); case 1: return !flag(OF);
      case 2: return flag(CF); case 3: return !flag(CF);
      case 4: return flag(ZF); case 5: return !flag(ZF);
      case 6: return flag(CF) || flag(ZF); case 7: return !flag(CF) && !flag(ZF);
      case 8: return flag(SF); case 9: return !flag(SF);
      case 10: return flag(PF); case 11: return !flag(PF);
      case 12: return flag(SF) != flag(OF); case 13: return flag(SF) == flag(OF);
      case 14: return flag(ZF) || flag(SF) != flag(OF);
      default: return !flag(ZF) && flag(SF) == flag(OF);
    }
  }
  void jump(std::uint64_t target, unsigned bytes) {
    target &= mask(bytes);
    (void)segment_linear(CS, target, 1, Access::Execute);
    eip = target; ip_written_ = true;
  }
  void relative(std::int64_t displacement, unsigned bytes) {
    jump(cursor_ + std::uint64_t(displacement), is_long_mode() ? 8 : bytes);
  }
  void record_near_call(const NearCall& call) noexcept {
    recent_near_calls_[near_calls_written_] = call;
    near_calls_written_ = (near_calls_written_ + 1) % recent_near_calls_.size();
    near_calls_count_ = std::min(near_calls_count_ + 1, unsigned(recent_near_calls_.size()));
  }
  void near_call(std::uint64_t target, unsigned bytes) {
    const auto return_ip = cursor_ & mask(bytes);
    jump(target, bytes);
    push(return_ip, bytes);
    if (opcode_ == 0xe8) last_relative_call_return_ip_ = return_ip;
    if (codec_enabled_ && cpl() == 3) laplace_codec_call(eip, return_ip);
    else if (wim_source_ && codec_enabled_ && cpl()==0) wim_call(eip,return_ip);
    // Only kernel-half calls are needed for the boot fault evidence.
    if ((start_ip_ >> 63) && is_long_mode() && cpl() == 0) {
      record_near_call({start_ip_, eip, return_ip, regs[ESP], {regs[ECX], regs[EDX], regs[R8], regs[R9]}});
    }
  }
  void push(std::uint64_t value, unsigned bytes) {
    const auto n = stack_address_width();
    const auto sp = (get_reg(ESP, n) - bytes) & mask(n);
    write_segment(SS, sp, bytes, value);
    put_reg(ESP, n, sp);
  }
  std::uint64_t pop(unsigned bytes) {
    const auto n = stack_address_width();
    const auto sp = get_reg(ESP, n);
    const auto value = read_segment(SS, sp, bytes);
    put_reg(ESP, n, sp + bytes);
    return value;
  }
  void enter_frame(std::uint16_t allocation, unsigned nesting, unsigned bytes) {
    // Operand size selects the saved frame-pointer slots. SS.B (or long mode)
    // independently selects the stack address width; 67 and segment overrides
    // never redirect these implicit SS accesses. The lexical level is imm8%32,
    // bounding this instruction to at most 32 pushes.
    const auto n = stack_address_width();
    auto previous = get_reg(EBP, n);
    push(get_reg(EBP, bytes), bytes);
    const auto frame = get_reg(ESP, bytes);
    for (unsigned level = 1; level < nesting; ++level) {
      previous = (previous - bytes) & mask(n);
      push(read_segment(SS, previous, bytes), bytes);
    }
    if (nesting != 0) push(frame, bytes);

    const auto sp = (get_reg(ESP, n) - allocation) & mask(n);
    // ENTER validates a write at the final stack pointer even though reserving
    // locals does not write their contents. Keep the probe on the CPU's normal
    // segment/page path, without allocating or modifying the reserved RAM.
    const auto address = segment_linear(SS, sp, bytes, Access::Write);
    for (unsigned i = 0; i < bytes; ++i)
      (void)physical_index(translate(address + i, Access::Write));
    put_reg(EBP, bytes, frame);
    put_reg(ESP, n, sp);
  }
  std::uint64_t index(unsigned r) const { return get_reg(r, address_width()); }
  void put_index(unsigned r, std::uint64_t value) { put_reg(r, address_width(), value); }
  void advance_index(unsigned r, unsigned bytes) {
    put_index(r, index(r) + (flag(DF) ? -std::uint64_t(bytes) : bytes));
  }
  std::uint32_t port_in(std::uint16_t port, unsigned bytes) {
    if (cpl() > ((eflags >> 12) & 3U))
      fail("CPL exceeds IOPL for IN (TSS I/O bitmap not modeled)", FaultCode::ProtectionFault);
    if (!in_hook) fail("IN has no port backend", FaultCode::UnsupportedPort);
    lane_board();
      ++device_touches_;  // the Laplace director ends its run after any device access
    const BootScalarTiming::Scope sample(boot_scalar_timing_, BootTimePart::GuestIo);
    const auto value = in_hook(port, bytes);
    if (!value) {
      if (!open_bus_) fail("IN port not implemented: " + std::to_string(port), FaultCode::UnsupportedPort);
      ++open_bus_reads_;
      last_open_bus_port_ = port;
      pending_io_debug_ |= io_breakpoint_mask(port, bytes);
      return mask(bytes);  // no device decodes the port: the bus floats high
    }
    pending_io_debug_ |= io_breakpoint_mask(port, bytes);
    return *value & mask(bytes);
  }
  void port_out(std::uint16_t port, unsigned bytes, std::uint32_t value) {
    if (cpl() > ((eflags >> 12) & 3U))
      fail("CPL exceeds IOPL for OUT (TSS I/O bitmap not modeled)", FaultCode::ProtectionFault);
    lane_board();
      ++device_touches_;  // the Laplace director ends its run after any device access
    const BootScalarTiming::Scope sample(boot_scalar_timing_, BootTimePart::GuestIo);
    const auto payload = std::uint32_t(value & mask(bytes));
    const bool handled = firmware_out_hook && firmware_out_hook(*this, port, bytes, payload);
    if (!handled && (!out_hook || !out_hook(port, bytes, payload))) {
      if (!open_bus_) fail("OUT port not implemented: " + std::to_string(port), FaultCode::UnsupportedPort);
      ++open_bus_writes_;  // no device decodes the port: the write is lost, as on a PC
      last_open_bus_port_ = port;
    }
    pending_io_debug_ |= io_breakpoint_mask(port, bytes);
  }
  void restore_flags(std::uint32_t value, unsigned bytes) {
    // POPFD cannot change VM/RF; accepted bits exclude reserved flags.
    std::uint32_t writable = 0x00247fd5U;
    // POPF at CPL3 cannot change IOPL; IF is preserved unless CPL<=IOPL.
    if (cpl() != 0) writable &= ~0x3000U;
    if (cpl() > ((eflags >> 12) & 3U)) writable &= ~IF;
    const auto bits = writable & mask(bytes);
    eflags = (eflags & ~bits) | (value & bits) | 2;
  }
  struct RealInterruptTarget { std::uint16_t cs, ip; };
  RealInterruptTarget real_ivt_target(std::uint8_t vector) {
    const auto offset = std::uint32_t(vector) * 4;
    if (offset + 3 > idtr.limit || idtr.base > UINT64_MAX - offset - 3)
      fail("interrupt vector exceeds real-mode IVT limit", FaultCode::SegmentLimit);
    const auto ip = read16(idtr.base + offset);
    return {read16(idtr.base + offset + 2), ip};
  }
  void dispatch_real_interrupt(RealInterruptTarget target, std::uint64_t resume_ip) {
    // Real-mode IVT delivery saves FLAGS, CS and IP as three words.
    push(eflags, 2); push(segments[CS], 2); push(resume_ip, 2);
    eflags &= ~(IF | TF);
    far_transfer(target.cs, target.ip, 2);
  }
  void interrupt(std::uint8_t vector) {
    if (!is_real_mode()) {
      dispatch_idt(vector, cursor_, IdtSource::SoftwareInterrupt, false, 0);
      return;
    }
    eip = cursor_ & code_mask(); ip_written_ = true;
    if (interrupt_hook) {
      lane_board();
      ++device_touches_;  // the Laplace director ends its run after any device access
      const BootScalarTiming::Scope sample(boot_scalar_timing_, BootTimePart::GuestIo);
      if (interrupt_hook(*this, vector)) return;
    }
    dispatch_real_interrupt(real_ivt_target(vector), eip);
  }

  static SegmentCache null_stack_cache(std::uint16_t selector) noexcept {
    // 64-bit stack addressing ignores SS. Legacy and compatibility
    // code still check the cache, so the null descriptor is unusable.
    SegmentCache stack;
    stack.selector = selector;
    stack.dpl = std::uint8_t(selector & 3U);
    stack.valid = false;
    return stack;
  }

  static int exception_vector(FaultCode code) {
    switch (code) {
      case FaultCode::DivideError: return 0;      // #DE
      case FaultCode::DebugException: return 1;  // #DB
      case FaultCode::InvalidInstruction: return 6;
      // An encoding this processor lacks is #UD, exactly as on a physical
      // CPU: the program that ran it gets the exception, the machine goes on.
      case FaultCode::UnsupportedOpcode: return 6;
      case FaultCode::DeviceNotAvailable: return 7; // #NM
      case FaultCode::SimdFloatingPoint: return 19; // #XM/#XF
      case FaultCode::X87FloatingPoint: return 16; // #MF deferred x87 error
      case FaultCode::SegmentNotPresent: return 11; // #NP
      case FaultCode::StackFault: return 12;       // #SS
      case FaultCode::ProtectionFault:
      case FaultCode::SegmentLimit: return 13;    // #GP
      case FaultCode::PageFault: return 14;        // #PF
      default: return -1; // Unsupported opcodes and host/resource failures.
    }
  }
  static bool contributory_exception(int vector) noexcept {
    return vector == 0 || (vector >= 10 && vector <= 13);
  }
  void dispatch_idt(std::uint8_t vector, std::uint64_t resume_ip,
                    IdtSource source, bool has_error, std::uint32_t error) {
    IdtAttempt attempt;
    attempt.source = source;
    attempt.vector = vector;
    attempt.has_error = has_error;
    attempt.stacked_error = error;
    // EFER.LMA selects the IDT format, including for compatibility code.
    attempt.entry_bytes = (efer & 0x400U) ? 16U : 8U;
    try {
      deliver_idt_gate(attempt, resume_ip);
    } catch (const Trap& trap) {
      attempt.failure_vector = exception_vector(trap.code);
      attempt.failure_error = trap.error;
      attempt.failure_address = trap.address;
      remember_idt_failure(attempt, trap.reason.c_str());
      throw;
    } catch (const std::exception& error) {
      remember_idt_failure(attempt, error.what());
      throw;
    }
  }
  void deliver_idt_gate(IdtAttempt& attempt, std::uint64_t resume_ip) {
    const bool software = attempt.source == IdtSource::SoftwareInterrupt;
    const auto external = software ? 0U : 1U;
    const auto idt_error = (std::uint32_t(attempt.vector) << 3) | 2U | external;
    const auto length = attempt.entry_bytes;
    const bool long_gate = length == 16;
    const auto old_cpl = cpl();
    const auto slot = std::uint64_t(attempt.vector) * length;
    if (idtr.base <= UINT64_MAX - slot) attempt.entry_address = idtr.base + slot;
    if (slot + length - 1 > idtr.limit || idtr.base > UINT64_MAX - slot - (length - 1))
      fail("interrupt vector outside guest IDT", FaultCode::ProtectionFault, idt_error);
    const auto address = *attempt.entry_address;
    if (long_gate && (!canonical(address) || !canonical(address + length - 1)))
      fail("noncanonical IDT entry", FaultCode::ProtectionFault);
    {
      SupervisorAccess system(*this);
      if (!long_gate || !try_read_idt_gate(attempt, address)) {
        attempt.low = read_linear(address, 8);
        attempt.bytes_read = 8;
        if (long_gate) {
          attempt.high = read_linear(address + 8, 8);
          attempt.bytes_read = 16;
        }
      }
    }
    const auto low = attempt.low, high = attempt.high;
    const auto selector = std::uint16_t((low >> 16) & 0xffffU);
    const auto ist = unsigned((low >> 32) & 7U);
    const auto reserved = unsigned((low >> 35) & 31U);
    const auto attr = unsigned((low >> 40) & 255U);
    const auto type = attr & 31U;
    const bool gate16 = !long_gate && (type == 6 || type == 7);
    if (!gate16 && type != 0xe && type != 0xf)
      fail("IDT gate is not an interrupt or trap gate for this mode", FaultCode::ProtectionFault, idt_error);
    if (software && old_cpl > ((attr >> 5) & 3U))
      fail("INT gate DPL check failed", FaultCode::ProtectionFault, idt_error);
    if (!(attr & 0x80))
      fail("IDT gate not present", FaultCode::SegmentNotPresent, idt_error);
    if (reserved || (!long_gate && ist) || (long_gate && (high >> 32)))
      fail("IDT gate reserved fields are set", FaultCode::ProtectionFault, idt_error);
    if (!(selector & 0xfffcU))
      fail("IDT gate has a null code selector", FaultCode::ProtectionFault, external);
    const auto target_ip = (low & 0xffffU) | (gate16 ? 0 : ((low >> 48) & 0xffffU) << 16) |
                           ((high & 0xffffffffULL) << 32);
    if (long_gate && !canonical(target_ip))
      fail("noncanonical IDT handler RIP", FaultCode::ProtectionFault);
    const auto target_cache = descriptor(selector);
    if (!target_cache.code || (long_gate && (!target_cache.long_code || target_cache.big)))
      fail("IDT destination is not a compatible code segment", FaultCode::ProtectionFault);
    const auto target_cpl = target_cache.conforming ? old_cpl : unsigned(target_cache.dpl);
    if (target_cache.dpl > old_cpl ||
        target_cpl > old_cpl || (target_cpl != 0 && target_cpl != 3))
      fail("IDT destination privilege transition not supported", FaultCode::ProtectionFault);
    const bool switch_cpl = target_cpl < old_cpl;
    const auto original_cs = segments[CS], original_ss = segments[SS];
    const auto original_rsp = regs[ESP];
    const auto original_flags = eflags;
    const unsigned width = long_gate ? 8U : gate16 ? 2U : 4U;
    if (switch_cpl || (long_gate && ist)) {
      if (!tr.valid) fail("interrupt stack switch needs a loaded TSS", FaultCode::ProtectionFault);
      SupervisorAccess system(*this);
      if (long_gate) {
        const auto tss_offset = ist ? 36U + (ist-1U)*8U : 4U;
        if (tr.limit < tss_offset+7U)
          fail("TSS does not contain the requested 64-bit stack", FaultCode::ProtectionFault);
        const auto new_rsp = read_linear(tr.base+tss_offset,8);
        if (!canonical(new_rsp) || !new_rsp)
          fail("TSS provided a noncanonical or null RSP", FaultCode::ProtectionFault);
        // IA-32e selects a null SS with the handler's RPL on a stack switch.
        segments[SS] = std::uint16_t(target_cpl);
        cache_[SS] = null_stack_cache(segments[SS]);
        regs[ESP] = new_rsp;
      } else {
        const unsigned sp_offset = tr.tss16 ? 2U : 4U;
        const unsigned sp_width = tr.tss16 ? 2U : 4U;
        const auto ss_offset = sp_offset + sp_width;
        if (tr.limit < ss_offset+1)
          fail("TSS does not contain the requested protected-mode stack", FaultCode::ProtectionFault);
        const auto new_sp = read_linear(tr.base+sp_offset,sp_width);
        const auto ss0 = std::uint16_t(read_linear(tr.base+ss_offset,2));
        const auto ss_cache = descriptor(ss0);
        if (!ss_cache.valid || ss_cache.code || !ss_cache.writable ||
            ss_cache.dpl != target_cpl || (ss0 & 3U) != target_cpl)
          fail("TSS stack selector must be writable data for the handler CPL", FaultCode::ProtectionFault);
        segments[SS] = ss0;
        cache_[SS] = ss_cache;
        put_reg(ESP,4,new_sp);
      }
    }
    // The destination stack uses the handler's address size and privilege.
    // For a compatibility-mode source, switch CS before pushing on the
    // 64-bit stack so the pushes do not use that source's 16/32-bit SS cache.
    segments[CS] = std::uint16_t((selector & ~3U) | target_cpl);
    cache_[CS] = target_cache;
    cache_[CS].selector = segments[CS];
    if (long_gate) {
      regs[ESP] &= ~std::uint64_t{15};
      // 64-bit gate pushes SS:RSP even for a same-CPL interrupt.
      push(original_ss,8); push(original_rsp,8);
    } else if (switch_cpl) {
      push(original_ss,width); push(original_rsp,width);
    }
    push(original_flags,width);push(original_cs,width);push(resume_ip,width);
    if (attempt.has_error) push(attempt.stacked_error,width);
    jump(target_ip,width);
    if (type == 6 || type == 0xe) eflags &= ~IF;
    eflags &= ~(TF | 0x34000U); // Clear NT/RF/VM after saving their image.
  }
  bool try_read_idt_gate(IdtAttempt& attempt, std::uint64_t address) {
    if (!page_translation_cache_enabled_ || !a20_enabled || step_trace_hook || irq_trace_hook ||
        (mmio_claim_hook && !mmio_range_claim_hook) || (address & 0xfffU) > 4096 - 16) return false;
    std::uint64_t physical;
    try {
      physical = translate(address, Access::Read, nullptr, true);
    } catch (const std::exception&) {
      return false;
    }
    if (!bulk_ram_range(physical, 16)) return false;
    std::array<std::uint8_t, 16> bytes;
    memory.read_block(bus_address(physical), bytes.data(), bytes.size());
    for (unsigned i = 0; i < 8; ++i) {
      attempt.low |= std::uint64_t(bytes[i]) << (8 * i);
      attempt.high |= std::uint64_t(bytes[i + 8]) << (8 * i);
    }
    attempt.bytes_read = bytes.size();
    ++idt_bulk_reads;
    return true;
  }

  void string_operation(std::uint8_t op);
  void shift(const ModRM& m, unsigned bytes, unsigned count);
  std::uint64_t shift_register_result(unsigned operation, unsigned bytes, unsigned count,
                                      std::uint64_t original);
  void double_shift(const ModRM& m, unsigned bytes, unsigned count, bool left);
  void group3(const ModRM& m, unsigned bytes);
  void group3_wide(unsigned operation, std::uint64_t operand);
  wide_integer::DoubleWord resolve_wide_product(std::uint64_t a, std::uint64_t b,
                                                bool signed_product = false) {
    if (!laplace_arithmetic())
      return signed_product ? wide_integer::multiply_signed(a, b) : wide_integer::multiply(a, b);
    auto words = mundo_x::laplace::resolve_product(a, b);
    if (signed_product) {
      if (a >> 63) words.high -= b;
      if (b >> 63) words.high -= a;
    }
    ++laplace_products_;
    return {words.high, words.low};
  }
  void multiply_signed(unsigned destination, std::uint64_t a, std::uint64_t b, unsigned bytes);
  SegmentCache descriptor(std::uint16_t selector);
  struct TransferDescriptor {
    SegmentCache segment;
    std::uint64_t address;
    unsigned access;
    bool stack;
  };
  static SegmentCache decode_descriptor(std::uint16_t selector, std::uint64_t raw) noexcept;
  TransferDescriptor descriptor_for_transfer(std::uint16_t selector, bool stack = false,
                                               bool allow_system = false);
  void check_transfer_descriptor_present(const TransferDescriptor& descriptor) const;
  void commit_transfer_descriptor(const TransferDescriptor& descriptor);
  void invalidate_outer_data_segments(unsigned target_cpl) noexcept;
  void load_segment(unsigned segment, std::uint16_t selector);
  void far_transfer(std::uint16_t selector, std::uint64_t target, unsigned bytes);
  void far_return(unsigned bytes, std::uint16_t adjustment);
  void indirect_far_branch(const Operand& source, unsigned bytes, bool call);
  void write_cr0(std::uint64_t value);
  void write_cr3(std::uint64_t value);
  void write_cr4(std::uint64_t value);
  void write_msr(std::uint32_t number, std::uint64_t value);
  std::uint64_t read_msr(std::uint32_t number);
  void system_call_segments(std::uint16_t cs, std::uint16_t ss, bool code64);
  void system_call(bool returning);
  [[noreturn]] void page_fault(std::uint64_t address, Access access,
                              bool present, bool reserved, const std::string& reason,
                              bool instruction_fetch_flag = true) const;
  void execute_bmi2(std::uint8_t vex, std::uint8_t map_and_registers);
  void extended();
  bool try_adx(unsigned subopcode);
  void execute(std::uint8_t op);
};

inline Cpu::SegmentCache Cpu::decode_descriptor(std::uint16_t selector, std::uint64_t raw) noexcept {
  const unsigned access = (raw >> 40) & 0xffU, attributes = (raw >> 52) & 15U;
  SegmentCache result;
  result.selector = selector;
  result.base = ((raw >> 16) & 0xffffffU) | ((raw >> 32) & 0xff000000U);
  result.limit = (raw & 0xffffU) | ((raw >> 32) & 0xf0000U);
  if (attributes & 8) result.limit = (result.limit << 12) | 0xfffU;
  result.code = (access & 8) != 0;
  result.dpl = std::uint8_t((access >> 5) & 3U);
  result.conforming = result.code && (access & 4U);
  result.expand_down = !result.code && (access & 4U);
  result.readable = !result.code || (access & 2);
  result.writable = !result.code && (access & 2);
  result.big = (attributes & 4) != 0;
  result.long_code = result.code && (attributes & 2);
  return result;
}

inline Cpu::SegmentCache Cpu::descriptor(std::uint16_t selector) {
  if (selector & 4) fail("LDT selectors are not implemented", FaultCode::UnsupportedState);
  SupervisorAccess system(*this);
  const std::uint32_t offset = selector & 0xfff8U;
  if (!offset || offset + 7 > gdtr.limit)
    fail("selector outside GDT or null code/stack selector", FaultCode::ProtectionFault);
  if (gdtr.base > UINT64_MAX - offset - 7)
    fail("GDT address overflow", FaultCode::ProtectionFault);
  const auto raw = read_linear(gdtr.base + offset, 8);
  const unsigned access = (raw >> 40) & 0xffU, attributes = (raw >> 52) & 15U;
  if (!(access & 0x80)) fail("segment descriptor not present", FaultCode::ProtectionFault);
  if (!(access & 0x10)) fail("system segments, call gates and task switches are not implemented", FaultCode::UnsupportedState);
  const auto result = decode_descriptor(selector, raw);
  // Retain the legacy loader's supported descriptor profile.
  if (result.conforming || result.expand_down)
    fail("conforming code / expand-down segments are not implemented", FaultCode::UnsupportedState);
  if ((result.long_code && result.big) || (!result.code && (attributes & 2)))
    fail("invalid segment L/D attributes", FaultCode::ProtectionFault);
  if (result.long_code && !(efer & 0x400))
    fail("64-bit code descriptor requires active IA-32e paging", FaultCode::ProtectionFault);
  // Loading a segment sets its accessed bit. This write obeys paging/WP.
  if (!(access & 1)) write_linear(gdtr.base + offset + 5, 1, access | 1U);
  return result;
}

inline Cpu::TransferDescriptor Cpu::descriptor_for_transfer(std::uint16_t selector, bool stack,
                                                              bool allow_system) {
  const auto error = selector & 0xfffcU;
  if (error == 0) fail("null far transfer selector", FaultCode::ProtectionFault);
  const bool local = (selector & 4U) != 0;
  const auto base = local ? ldtr.base : gdtr.base;
  const auto limit = local ? ldtr.limit : gdtr.limit;
  const auto offset = selector & 0xfff8U;
  if ((local && !ldtr.valid) || offset + 7 > limit || base > UINT64_MAX - offset - 7 ||
      !canonical(base + offset) || !canonical(base + offset + 7))
    fail("far transfer selector outside descriptor table", FaultCode::ProtectionFault, error);
  const auto address = base + offset;
  SupervisorAccess system(*this);
  const auto raw = read_linear(address, 8);
  const auto access = unsigned((raw >> 40) & 0xffU);
  if ((access & 0x10U) == 0) {
    if (allow_system && (access & 0xfU) == 0xcU)
      fail("IA-32e far transfer through a call gate is not implemented", FaultCode::UnsupportedState);
    fail("invalid system descriptor for a far transfer", FaultCode::ProtectionFault, error);
  }
  const auto segment = decode_descriptor(selector, raw);
  if (segment.long_code && segment.big)
    fail("invalid far code descriptor L/D attributes", FaultCode::ProtectionFault, error);
  return {segment, address + 5, access, stack};
}

inline void Cpu::check_transfer_descriptor_present(const TransferDescriptor& descriptor) const {
  if ((descriptor.access & 0x80U) == 0)
    fail("far transfer segment not present",
         descriptor.stack ? FaultCode::StackFault : FaultCode::SegmentNotPresent,
         descriptor.segment.selector & 0xfffcU);
}

inline void Cpu::commit_transfer_descriptor(const TransferDescriptor& descriptor) {
  if ((descriptor.access & 1U) == 0) {
    SupervisorAccess system(*this);
    write_linear(descriptor.address, 1, descriptor.access | 1U);
  }
}

inline void Cpu::invalidate_outer_data_segments(unsigned target_cpl) noexcept {
  for (unsigned segment : {unsigned(DS), unsigned(ES), unsigned(FS), unsigned(GS)}) {
    auto& value = cache_[segment];
    if ((segments[segment] & 0xfffcU) != 0 &&
        (value.conforming || value.dpl >= target_cpl)) continue;
    segments[segment] = 0;
    value.selector = 0;
    value.valid = false;
  }
}

inline void Cpu::load_segment(unsigned segment, std::uint16_t selector) {
  if (segment >= 6 || segment == CS) fail("invalid segment load", FaultCode::InvalidInstruction);
  if (is_real_mode()) {
    reload_real_segment(segment, selector);
    return;
  }
  if ((selector & 0xfffcU) == 0) {
    if (segment == SS) {
      const auto privilege = cpl();
      if (!is_long_mode() || privilege == 3 || (selector & 3U) != privilege)
        fail("null SS requires 64-bit mode, CPL below 3, and matching RPL", FaultCode::ProtectionFault);
      segments[SS] = selector;
      cache_[SS] = null_stack_cache(selector);
      return;
    }
    segments[segment] = selector; cache_[segment].selector = selector; cache_[segment].valid = false;
    // AMD64 preserves the FS/GS hidden base when loading a null selector.
    return;
  }
  const auto value = descriptor(selector);
  if ((segment == SS && (value.code || !value.writable)) || (value.code && !value.readable))
    fail("segment type is invalid for this data/stack register", FaultCode::ProtectionFault);
  const auto requested = unsigned(selector & 3U), privilege = cpl();
  if (segment == SS) {
    if (requested != privilege || value.dpl != privilege)
      fail("stack selector RPL/DPL must equal CPL", FaultCode::ProtectionFault);
  } else if (!value.conforming && std::max(requested, privilege) > value.dpl) {
    fail("data selector DPL/RPL access denied", FaultCode::ProtectionFault);
  }
  segments[segment] = selector; cache_[segment] = value;
  if (segment == FS) fs_base = value.base;
  if (segment == GS) gs_base = value.base;
}

inline void Cpu::far_transfer(std::uint16_t selector, std::uint64_t target, unsigned bytes) {
  if (is_real_mode()) {
    jump(target, bytes);
    reload_real_segment(CS, selector);
    return;
  }
  const auto value = descriptor(selector);
  if (!value.code) fail("far transfer target is not a code segment", FaultCode::ProtectionFault);
  if ((selector & 3U) > cpl() ||
      (value.conforming ? value.dpl > cpl() : value.dpl != cpl()))
    fail("far control transfer privilege check failed", FaultCode::ProtectionFault);
  segments[CS] = std::uint16_t((selector & ~3U) | cpl()); cache_[CS] = value;
  cache_[CS].selector = segments[CS];
  jump(target, value.long_code ? 8 : bytes);
}

inline void Cpu::far_return(unsigned bytes, std::uint16_t adjustment) {
  if (!(efer & 0x400U)) {
    const auto target = pop(bytes);
    const auto selector = std::uint16_t(pop(bytes));
    far_transfer(selector, target, bytes);
    const auto stack_width = stack_address_width();
    put_reg(ESP, stack_width, get_reg(ESP, stack_width) + adjustment);
    return;
  }

  // RETF's frame is sized by the operand size (not the near RET default).
  // Validate and read it using the original stack, before changing CS or SS.
  const auto stack_width = stack_address_width();
  const auto original_sp = get_reg(ESP, stack_width);
  (void)segment_linear(SS, original_sp, 2 * bytes, Access::Read);
  const auto target = pop(bytes);
  const auto selector = std::uint16_t(pop(bytes));
  const auto code = descriptor_for_transfer(selector);
  const auto new_cpl = unsigned(selector & 3U);
  const auto old_cpl = cpl();
  const auto selector_error = selector & 0xfffcU;
  if (!code.segment.code || new_cpl < old_cpl ||
      (code.segment.conforming ? code.segment.dpl > new_cpl : code.segment.dpl != new_cpl))
    fail("far return code selector type or privilege mismatch", FaultCode::ProtectionFault, selector_error);
  check_transfer_descriptor_present(code);
  if (new_cpl != 0 && new_cpl != 3)
    fail("far return privilege level is not implemented", FaultCode::UnsupportedState);

  put_reg(ESP, stack_width, get_reg(ESP, stack_width) + adjustment);
  const auto check_target = [&] {
    if (code.segment.long_code ? !canonical(target) : target > code.segment.limit)
      fail("far return target outside code segment", FaultCode::ProtectionFault);
  };
  if (new_cpl > old_cpl) {
    (void)segment_linear(SS, original_sp, 4 * bytes + adjustment, Access::Read);
    const auto saved_sp = pop(bytes);
    const auto saved_ss = std::uint16_t(pop(bytes));
    const auto stack = descriptor_for_transfer(saved_ss, true);
    if (stack.segment.code || !stack.segment.writable || stack.segment.dpl != new_cpl ||
        (saved_ss & 3U) != new_cpl)
      fail("far return stack selector type or privilege mismatch", FaultCode::ProtectionFault,
           saved_ss & 0xfffcU);
    check_transfer_descriptor_present(stack);
    check_target();
    commit_transfer_descriptor(code);
    commit_transfer_descriptor(stack);
    segments[SS] = saved_ss;
    cache_[SS] = stack.segment;
    regs[ESP] = saved_sp;
    const auto new_stack_width = code.segment.long_code ? 8U : stack.segment.big ? 4U : 2U;
    put_reg(ESP, new_stack_width, get_reg(ESP, new_stack_width) + adjustment);
    invalidate_outer_data_segments(new_cpl);
  } else {
    check_target();
    commit_transfer_descriptor(code);
  }
  // The high half of RSP is undefined when entering compatibility mode.
  // Use the full original RSP for the frame above, then retain just ESP.
  if (!code.segment.long_code) regs[ESP] = std::uint32_t(regs[ESP]);
  segments[CS] = selector;
  cache_[CS] = code.segment;
  eip = target;
  ip_written_ = true;
}

inline void Cpu::indirect_far_branch(const Operand& source, unsigned bytes, bool call) {
  require_memory(source);
  const auto address = segment_linear(source.segment, operand_offset(source), bytes + 2, Access::Read);
  auto target = read_linear(address, bytes);
  const auto selector = std::uint16_t(read_linear(address + bytes, 2));
  if (!(efer & 0x400)) {
    if (call) {
      push(segments[CS], bytes);
      push(cursor_ & mask(bytes), bytes);
    }
    far_transfer(selector, target, bytes);
    return;
  }

  const auto descriptor = descriptor_for_transfer(selector, false, true);
  const auto& code = descriptor.segment;
  const auto privilege = cpl();
  const bool permitted = code.conforming ? code.dpl <= privilege :
      code.dpl == privilege && (selector & 3U) <= privilege;
  if (!code.code || !permitted)
    fail("far branch target selector type or privilege mismatch",
         FaultCode::ProtectionFault, selector & ~3U);
  check_transfer_descriptor_present(descriptor);

  // A same-level direct far call pushes onto the caller's stack before
  // changing code mode. The pointer width also determines its frame slots.
  if (call) {
    const auto stack_width = stack_address_width();
    const auto sp = get_reg(ESP, stack_width);
    (void)segment_linear(SS, (sp - bytes) & mask(stack_width), bytes, Access::Write);
    (void)segment_linear(SS, (sp - 2 * bytes) & mask(stack_width), bytes, Access::Write);
    if (!code.long_code) target = std::uint32_t(target);
  }
  if (code.long_code ? !canonical(target) : target > code.limit)
    fail("far branch offset outside target code segment", FaultCode::ProtectionFault);
  if (call) {
    push(segments[CS], bytes);
    push(cursor_ & mask(bytes), bytes);
  }
  commit_transfer_descriptor(descriptor);
  segments[CS] = std::uint16_t((selector & ~3U) | privilege);
  cache_[CS] = code;
  cache_[CS].selector = segments[CS];
  jump(target, code.long_code ? 8 : 4);
}

inline void Cpu::write_cr0(std::uint64_t value) {
  constexpr std::uint32_t allowed = 0xe005003fU;
  if (value & ~std::uint64_t(allowed)) fail("reserved CR0 bits", FaultCode::ProtectionFault);
  if ((value & 0x20000000U) && !(value & 0x40000000U))
    fail("CR0.NW requires CR0.CD", FaultCode::ProtectionFault);
  if ((value & 0x80000000U) && !(value & 1))
    fail("CR0.PG requires CR0.PE", FaultCode::ProtectionFault);
  const bool enabling_paging = !(cr0 & 0x80000000U) && (value & 0x80000000U);
  if (enabling_paging) {
    if (efer & 0x100) {
      if (!(cr4 & 0x20)) fail("long-mode paging requires CR4.PAE", FaultCode::ProtectionFault);
      if (cache_[CS].long_code) fail("paging cannot be enabled while CS.L is set", FaultCode::ProtectionFault);
      if (cr3 & 0xfe7U) fail("PML4 CR3 address is misaligned", FaultCode::ProtectionFault);
    } else if (!windows_x64_profile_ || cr3 > UINT32_MAX) {
      fail("unsupported legacy paging configuration", FaultCode::UnsupportedState);
    }
  }
  if ((cr0 & 0x80000000U) && !(value & 0x80000000U) && is_long_mode())
    fail("leave 64-bit code before disabling paging", FaultCode::ProtectionFault);
  // PG, CD and NW transitions reload the four PDPTE registers in PAE mode.
  if (((cr0 ^ value) & 0xe0000000U) && legacy_pae_enabled(std::uint32_t(value), cr4))
    load_legacy_pae_pdpte(cr3);
  if (!(cr0 & 1) && (value & 1)) {
    for (unsigned s = 0; s < 6; ++s) {
      cache_[s].base = real_segment_base(s);
      cache_[s].selector = segments[s];
      cache_[s].inherited_from_real_mode = true;
    }
  }
  // Changing PE does not reload the visible selectors or descriptor caches.
  if ((cr0 ^ value) & 0x80010001U) memory.invalidate_page_tables();
  cr0 = std::uint32_t(value) | 0x10U;
  if (enabling_paging && (efer & 0x100)) efer |= 0x400U;
  else if (!(cr0 & 0x80000000U)) efer &= ~std::uint64_t{0x400};
}

inline void Cpu::write_cr3(std::uint64_t value) {
  // Legacy Windows paging ignores unused CR3 address bits in its 32-bit
  // operand. Bits 11:5 can become significant when switching to PAE.
  const bool legacy_windows = windows_x64_profile_ && !(efer & 0x100U);
  if (!legacy_windows && (value & ~(physical_page_mask_ | 0x18U)))
    fail("unsupported/reserved CR3 address or PCID bits", FaultCode::ProtectionFault);
  if (windows_x64_profile_ && !(efer & 0x400) && value > UINT32_MAX)
    fail("legacy CR3 address exceeds 32 bits", FaultCode::ProtectionFault);
  if (legacy_pae_enabled(cr0, cr4)) load_legacy_pae_pdpte(value);
  cr3 = value;
  ++declared_use_.address_space_loads;
  memory.invalidate_page_tables();
}

inline void Cpu::write_cr4(std::uint64_t value) {
  if ((efer & 0x400) && !(value & 0x20))
    fail("cannot clear CR4.PAE while long mode is active", FaultCode::ProtectionFault);
  if (!windows_x64_profile_ && !(efer & 0x400) && (cr0 & 0x80000000U) && (value & 0x20))
    fail("legacy PAE paging is not implemented", FaultCode::UnsupportedState);
  // PSE, PAE and PGE. Discard software translations on changes.
  const std::uint32_t supported = (0x000006b0U | kCr4Tsd | (1U << 3)) |
      (windows_x64_profile_ ? 1U << 6 : 0); // CR4.MCE in the Windows profile.
  if (value & ~std::uint64_t(supported))
    fail("CR4 requests an unimplemented feature (e.g. SIMD, PCID, LA57, SMEP or SMAP)", FaultCode::UnsupportedState);
  // In legacy PAE, changing PSE, PAE or PGE reloads the PDPTE registers.
  if (((cr4 ^ value) & 0xb0U) && legacy_pae_enabled(cr0, std::uint32_t(value)))
    load_legacy_pae_pdpte(cr3);
  if (cr4 != value) memory.invalidate_page_tables();
  cr4 = std::uint32_t(value);
}

inline std::uint64_t Cpu::read_msr(std::uint32_t number) {
  lane_board();
  if (number == kTscMsr) return timestamp_counter();
  if (number == kTscDeadlineMsr) {
    if (!tsc_deadline_available()) fail("IA32_TSC_DEADLINE is unavailable", FaultCode::ProtectionFault);
    return tsc_deadline_read_hook();
  }
  if (number == 0x1bU) return apic_base_;
  if (number == 0xc0000080U) return efer;
  if (number == 0xc0000081U) return system_call_msrs_.star;
  if (number == 0xc0000082U) return system_call_msrs_.lstar;
  if (number == 0xc0000083U) return system_call_msrs_.cstar;
  if (number == 0xc0000084U) return system_call_msrs_.fmask;
  if (number == 0xc0000100U) return fs_base;
  if (number == 0xc0000101U) return gs_base;
  if (number == 0xc0000102U) return system_call_msrs_.kernel_gs_base;
  if (windows_x64_profile_)
    if (const auto value = read_platform_msr(number)) {
      if (number == kArchCapabilitiesMsr) ++declared_use_.arch_capabilities_reads;
      return *value;
    }
  // A model-specific register this processor does not have: a real CPU raises #GP(0), which
  // operating systems use to probe optional MSRs (Linux reads MISC_FEATURES_ENABLES, 0x140).
  // Counted so the access stays visible instead of stopping the machine.
  ++unknown_msr_reads_;
  last_unknown_msr_ = number;
  std::ostringstream reason;
  reason << "RDMSR of a register this processor does not have (ECX=0x" << std::hex << number << ')';
  fail(reason.str(), FaultCode::ProtectionFault);
}

inline void Cpu::write_msr(std::uint32_t number, std::uint64_t value) {
  lane_board();
  if (number == kTscMsr) {
    tsc_offset_ += value - timestamp_counter();
    if (after_timestamp_write_hook) after_timestamp_write_hook();
    return;
  }
  if (number == kTscDeadlineMsr) {
    if (!tsc_deadline_available()) fail("IA32_TSC_DEADLINE is unavailable", FaultCode::ProtectionFault);
    tsc_deadline_write_hook(value);
    return;
  }
  if (number == 0x1bU) {
    if (value & ~(physical_page_mask_ | kApicBsp | kApicEnable))
      fail("IA32_APIC_BASE reserved bits or unsupported x2APIC mode", FaultCode::ProtectionFault);
    // The virtual board reserves exactly this local APIC MMIO page.
    if ((value & physical_page_mask_) != kLocalApicAddress)
      fail("the virtual local APIC cannot be relocated", FaultCode::UnsupportedState);
    apic_base_ = value;
    if (topology_.logical_processors() > 1)
      apic_base_ = (apic_base_ & ~kApicBsp) | (apic_id_ == 0 ? kApicBsp : 0);
    return;
  }
  if (number == 0xc0000080U) {
    constexpr std::uint64_t supported = 0xd01U; // SCE, LME, read-only LMA, NXE.
    if (value & ~supported) fail("EFER requests an unimplemented feature or reserved bit", FaultCode::UnsupportedState);
    if ((platform_msrs_.misc_enable & kMiscXdDisable) && (value & 0x800U))
      fail("IA32_MISC_ENABLE disables NX", FaultCode::ProtectionFault);
    if ((cr0 & 0x80000000U) && ((value ^ efer) & 0x100))
      fail("cannot change EFER.LME while paging is enabled", FaultCode::ProtectionFault);
    if ((efer ^ value) & 0x900U) memory.invalidate_page_tables();
    efer = (value & ~std::uint64_t{0x400}) | (efer & 0x400);
    return;
  }
  if (number == 0xc0000081U) {
    if (std::uint32_t(value)) fail("reserved IA32_STAR bits", FaultCode::ProtectionFault);
    system_call_msrs_.star = value;
    return;
  }
  if (number == 0xc0000082U) {
    if (!canonical(value)) fail("noncanonical IA32_LSTAR", FaultCode::ProtectionFault);
    system_call_msrs_.lstar = value;
    return;
  }
  if (number == 0xc0000083U) {
    // Intel provides CSTAR as an R/W MSR but never uses it as a target.
    system_call_msrs_.cstar = value;
    return;
  }
  if (number == 0xc0000084U) {
    if (value >> 32) fail("reserved IA32_FMASK bits", FaultCode::ProtectionFault);
    system_call_msrs_.fmask = std::uint32_t(value);
    return;
  }
  if (number == 0xc0000100U || number == 0xc0000101U) {
    if (!canonical(value)) fail("non-canonical FS/GS base MSR", FaultCode::ProtectionFault);
    if (number == 0xc0000100U) { fs_base = value; cache_[FS].base = value; }
    else { gs_base = value; cache_[GS].base = value; }
    return;
  }
  if (number == 0xc0000102U) {
    if (!canonical(value)) fail("noncanonical IA32_KERNEL_GS_BASE", FaultCode::ProtectionFault);
    system_call_msrs_.kernel_gs_base = value;
    return;
  }
  if (windows_x64_profile_ && write_platform_msr(number, value)) return;
  ++unknown_msr_writes_;
  last_unknown_msr_ = number;
  std::ostringstream reason;
  reason << "WRMSR of a register this processor does not have (ECX=0x" << std::hex << number << ')';
  fail(reason.str(), FaultCode::ProtectionFault);
}

inline void Cpu::system_call_segments(std::uint16_t cs, std::uint16_t ss, bool code64) {
  // Intel64 constructs these caches directly; it never reads the GDT/LDT.
  SegmentCache code, stack;
  code.selector = cs;
  stack.selector = ss;
  code.dpl = stack.dpl = std::uint8_t(cs & 3U);
  code.limit = stack.limit = UINT32_MAX;
  code.code = true;
  code.writable = false;
  code.big = !code64;
  code.long_code = code64;
  stack.big = true;
  segments[CS] = cs;
  segments[SS] = ss;
  cache_[CS] = code;
  cache_[SS] = stack;
}

inline void Cpu::system_call(bool returning) {
  // Intel64 supports entry only from 64-bit code, and exit from 64-bit
  // code either to 64-bit code or to a 32-bit compatibility segment.
  if (!is_long_mode() || !(efer & 1U))
    fail("SYSCALL/SYSRET requires 64-bit mode and EFER.SCE", FaultCode::InvalidInstruction);

  if (!returning) {
    const auto selector = std::uint16_t((system_call_msrs_.star >> 32) & 0xfffcU);
    regs[ECX] = cursor_;
    regs[R11] = eflags;
    eflags &= ~system_call_msrs_.fmask;
    system_call_segments(selector, std::uint16_t(selector + 8U), true);
    jump(system_call_msrs_.lstar, 8);
    return;
  }

  if (cpl() != 0) fail("SYSRET requires CPL0", FaultCode::ProtectionFault);
  const bool code64 = (rex_ & 8U) != 0;
  const auto target = code64 ? regs[ECX] : std::uint64_t(std::uint32_t(regs[ECX]));
  if (!canonical(target)) fail("SYSRET RCX is noncanonical", FaultCode::ProtectionFault);
  const auto selector = std::uint16_t(system_call_msrs_.star >> 48);
  const auto cs = std::uint16_t((selector + (code64 ? 16U : 0U)) | 3U);
  const auto ss = std::uint16_t((selector + 8U) | 3U);
  eflags = (std::uint32_t(regs[R11]) & 0x003cf7d7U) | 2U;
  system_call_segments(cs, ss, code64);
  jump(target, code64 ? 8 : 4);
}

inline void Cpu::page_fault(std::uint64_t address, Access access,
                            bool present, bool reserved, const std::string& reason,
                            bool instruction_fetch_flag) const {
  Trap trap{FaultCode::PageFault, reason};
  trap.address = address;
  trap.error = (present ? 1U : 0U) | (access == Access::Write ? 2U : 0U) |
               ((cpl() == 3 && !supervisor_internal_) ? 4U : 0U) |
               (reserved ? 8U : 0U) | (access == Access::Execute && instruction_fetch_flag ? 16U : 0U);
  throw trap;
}

template <bool Inspect, bool ParallelRead, bool ResidentOnly>
inline std::uint64_t Cpu::translate(std::uint64_t address, Access access, bool* ordinary_page,
                                    bool speculative, unsigned* mapping_bytes_left, RamProbeReject* why) {
  if constexpr (ParallelRead) {
    if (access == Access::Write || !is_long_mode()) return UINT64_MAX;
  }
  if (ordinary_page) *ordinary_page = false;
  if (!(cr0 & 0x80000000U)) return address;
  const BootScalarTiming::Scope sample(ParallelRead ? nullptr : boot_scalar_timing_, BootTimePart::Ram);
  if (windows_x64_profile_ && !(efer & 0x400)) {
    if (cr4 & 0x20U)
      return translate_legacy_pae<Inspect>(address, access, speculative, mapping_bytes_left);
    return translate_legacy<Inspect>(address, access, speculative, mapping_bytes_left);
  }
  if (!(efer & 0x400) || !(cr4 & 0x20))
    fail("only four-level IA-32e paging is implemented", FaultCode::UnsupportedState);
  if (!canonical(address)) fail("non-canonical page-walk address", FaultCode::ProtectionFault);
  const bool user_mode = cpl() == 3 && !supervisor_internal_;
  const bool write_protected = (cr0 & 0x10000U) != 0;
  const bool nxe = (efer & 0x800U) != 0;
  const bool cacheable = !Inspect && can_cache_translations();
  TranslationSet* set = nullptr;
  unsigned policy = 0;
  const auto linear_page = address >> 12;
  if (cacheable) {
    set = &translation_set(linear_page, access);
    policy = paging_policy(access);
    const auto epoch = memory.page_table_epoch();
    for (unsigned probe = 0; probe < set->ways.size(); ++probe) {
      const auto way = set->recent ^ probe;
      const auto& entry = set->ways[way];
      if (!same_translation(entry, linear_page, policy, epoch)) continue;
      set->recent = way;
      const auto physical = entry.physical_page;
      if (ordinary_page) *ordinary_page = bulk_ram_range(physical, 4096);
      if (mapping_bytes_left)
        *mapping_bytes_left = entry.page_offset_mask + 1 - unsigned(address & entry.page_offset_mask);
      ++page_translation_hits;
      return physical | (address & 0xfffU);
    }
  }
  if constexpr (!Inspect) ++page_walks;
  constexpr std::uint64_t physical_field = 0x000ffffffffff000ULL;
  const auto address_mask = physical_page_mask_;
  std::uint64_t table = cr3 & address_mask;
  bool ordinary_entries = true;
  bool writable = true, executable = true, user_access = true;
  std::array<std::uint64_t, 4> table_entries;
  for (unsigned level = 4; level != 0; --level) {
    const unsigned shift = 12 + 9 * (level - 1);
    const auto entry_address = table + (((address >> shift) & 0x1ffU) * 8);
    if (cacheable) table_entries[level - 1] = entry_address;
    if ((Inspect || speculative || ParallelRead) && !bulk_memory_range(entry_address, 8, false, why))
      return UINT64_MAX;
    std::uint64_t entry;
    if constexpr (ResidentOnly) {
      std::array<std::uint8_t, 8> bytes;
      if (!memory.try_read_present_ram_block<true>(bus_address(entry_address), bytes.data(), bytes.size()))
        return UINT64_MAX;
      entry = little_endian_word(bytes.data(), bytes.size());
    } else if constexpr (ParallelRead) {
      entry = read_ram_span<true>(bus_address(entry_address), 8);
    } else {
      entry = read_page_entry(entry_address, ordinary_entries);
    }
    if (!(entry & 1)) page_fault(address, access, false, false, "page-table entry is not present");
    if (entry & (physical_field & ~address_mask))
      page_fault(address, access, true, true, "page-table physical address exceeds CPUID width");
    if ((entry >> 63) && !nxe)
      page_fault(address, access, true, true, "NX bit is reserved while EFER.NXE is clear");
    if (level == 4 && (entry & 0x80))
      page_fault(address, access, true, true, "PML4 page-size bit is reserved");
    const bool large = (level == 2 || level == 3) && (entry & 0x80);
    const unsigned offset_mask = large ? (1U << shift) - 1 : 0xfffU;
    if (large && level == 3 && !windows_x64_profile_)
      page_fault(address, access, true, true, "1-GiB page-size bit is reserved in this CPU profile");
    // Bit 12 is PAT on both large-page formats. The remaining low address bits are reserved.
    if (large && (entry & (offset_mask & ~0x1fffU)))
      page_fault(address, access, true, true, "large page physical base is misaligned");
    writable = writable && (entry & 2);
    user_access = user_access && (entry & 4);
    executable = executable && !(entry >> 63);
    const bool leaf = level == 1 || large;
    if (leaf) {
      if (user_mode && !user_access)
        page_fault(address, access, true, false, "CPL3 access denied by U/S page permissions");
      if (access == Access::Write && !writable && (user_mode || write_protected))
        page_fault(address, access, true, false, "page is read-only for this privilege");
      if (access == Access::Execute && !executable)
        page_fault(address, access, true, false, "instruction fetch denied by NX page permissions");
    }
    const auto marked = entry | 0x20U | (leaf && access == Access::Write ? 0x40U : 0U);
    if constexpr (!Inspect) {
      if ((speculative || ParallelRead) && marked != entry) {
        if (why && access != Access::Write) *why = RamProbeReject::PageAccessedBitClear;
        return UINT64_MAX;
      }
      if constexpr (!ParallelRead)
        if (marked != entry) {
          // A/D updates are atomic on a real walker: the control bus does them.
          if (ram_lane_) throw LaneEscalation{};
          write64(entry_address, marked);
        }
    }
    if (leaf) {
      const auto physical = (entry & address_mask & ~std::uint64_t(offset_mask)) | (address & offset_mask);
      const bool reusable = (set || ordinary_page) && ordinary_entries &&
          bulk_memory_range(physical & ~std::uint64_t{0xfff}, 4096, false, why);
      if (ordinary_page) *ordinary_page = reusable;
      if ((speculative || ParallelRead) && !reusable) return UINT64_MAX;
      if (!ParallelRead && set && reusable) {
        // Register every level after A/D-bit updates. All subsequent stores
        // through the MemoryFabric can then invalidate the cached result.
        // A lane may cache the result only if every level is already watched.
        bool watched = true;
        for (unsigned i = level - 1; i < table_entries.size(); ++i) {
          if (ram_lane_) watched = watched && memory.page_table_watched(table_entries[i]);
          else memory.watch_page_table(table_entries[i]);
        }
        if (watched) {
          set->recent ^= 1U;
          set->ways[set->recent] = {linear_page, physical & ~std::uint64_t{0xfff}, cr3,
                                    memory.page_table_epoch(), policy, offset_mask};
        }
      }
      if (mapping_bytes_left) *mapping_bytes_left = offset_mask + 1 - unsigned(address & offset_mask);
      return physical;
    }
    table = entry & address_mask;
  }
  fail("invalid page walker state", FaultCode::HostError);
}

#include "x86_platform_profile.inc"

inline void Cpu::capture_interrupt_origin() noexcept {
  auto& origin = fault->interrupt_origin.emplace();
  origin.rip = fault->eip;
  origin.rsp = regs[ESP];
  origin.last_idt_load = last_idt_load_;
  origin.call_count = near_calls_count_;
  const auto first = (near_calls_written_ + recent_near_calls_.size() - near_calls_count_) %
      recent_near_calls_.size();
  for (unsigned i = 0; i < origin.call_count; ++i)
    origin.recent_calls[i] = recent_near_calls_[(first + i) % recent_near_calls_.size()];
  const auto read = [&](std::uint64_t start, std::uint8_t* bytes, unsigned count, Access access) {
    unsigned done = 0;
    try {
      for (; done < count && start <= UINT64_MAX - done;) {
        const auto address = start + done;
        const auto chunk = std::min(count - done, 4096U - unsigned(address & 0xfffU));
        const auto physical = translate<true>(address, access);
        if (!bulk_ram_range(physical, chunk)) break;
        memory.read_block(bus_address(physical), bytes + done, chunk);
        done += chunk;
      }
    } catch (const std::exception&) {
      // Preserve any readable prefix and the original terminal fault.
    }
    return done;
  };
  origin.code_bytes = read(origin.rip, origin.code.data(), origin.code.size(), Access::Execute);
  origin.stack_bytes = read(origin.rsp, origin.stack.data(), origin.stack.size(), Access::Read);
}

inline unsigned Cpu::execute_rep_batch(unsigned budget) {
  last_rep_batch_bytes_ = 0;
  last_rep_direct_page_copy_bytes_ = 0;
  // Every refusal costs one scalar element: count it by cause.
  const auto refuse = [this](RepRefusal why) { ++rep_refusals_[unsigned(why)]; return 0U; };
  if (budget < 2) return refuse(RepRefusal::Grant);
  if (!rep_batch_candidate() || fault || halted || transaction_ ||
      interrupt_shadow_ || (eflags & (TF | 0x20000U)) ||
      (cpl() != 0 && cpl() != 3) || step_trace_hook || irq_trace_hook || lock_prefix_)
    return refuse(RepRefusal::State);
  const bool paged = (cr0 & 0x80000000U) != 0;
  if (paged && (!page_translation_cache_enabled_ || !a20_enabled ||
                (mmio_claim_hook && !mmio_range_claim_hook) ||
                !(efer & 0x400U) || !(cr4 & 0x20U))) return refuse(RepRefusal::Paging);

  // Only use decoded state from a matching scalar iteration. The guest can
  // mutate its own instructions, even through an A20 alias.
  const bool long_mode = is_long_mode();
  const bool default32 = long_mode || cache_[CS].big;
  const bool current_addr32 = long_mode ? address_override_ : cache_[CS].big != address_override_;
  if (op32_ != (default32 != operand_override_) || addr32_ != current_addr32 || (rex_ && !long_mode))
    return refuse(RepRefusal::Decode);

  const auto remaining = index(ECX);
  if (remaining < 2) return refuse(RepRefusal::Short);
  const bool backward = flag(DF);
  const bool copying = (opcode_ & 0xfeU) == 0xa4;
  const bool pio = opcode_ >= 0x6c && opcode_ <= 0x6f;
  const bool input = (opcode_ & 0xfeU) == 0x6c;
  if (pio && (backward || cpl() > ((eflags >> 12) & 3U))) return refuse(RepRefusal::PortIo);
  // On a RAM lane (no control bus) a batch touches only lane memory: dense
  // pages this processor may write, read and written through lane_read and
  // lane_write, all or nothing per page. Ports, compaction, fills and
  // anything a page walk would have to watch stay with the bus.
  const bool lane = ram_lane_;
  if (lane && pio) return refuse(RepRefusal::Lane);
  const unsigned width_bytes = opcode_ & 1U ? (pio ? (op32_ ? 4 : 2) : width()) : 1;
  const auto src = index(ESI), dst = index(EDI);
  const auto index_limit = mask(address_width());
  const auto page_bytes = MemoryFabric::kPageSize;
  auto elements = unsigned(std::min<std::uint64_t>(budget, remaining));

  try {
    const auto length = unsigned(decoded_.size());
    const auto linear_code = segment_linear(CS, eip, length, Access::Execute);
    if (!long_mode && length - 1 > UINT32_MAX - linear_code) return refuse(RepRefusal::Code);
    if (paged && length > page_bytes - linear_code % page_bytes) return refuse(RepRefusal::Code);
    // A read-only walk can refill a translation discarded by the last A/D
    // update. Missing access bits or invalid mappings use the scalar path.
    const auto physical_code = paged ? translate(linear_code, Access::Execute, nullptr, true) : linear_code;
    if (!bulk_ram_range(physical_code, length)) return refuse(RepRefusal::Code);
    const auto code = bus_address(physical_code);
    std::array<std::uint8_t, 15> observed;
    memory.read_block(code, observed.data(), length);
    if (!std::equal(decoded_.begin(), decoded_.end(), observed.begin())) return refuse(RepRefusal::Code);

    const auto limit_from = [&](unsigned seg, std::uint64_t offset, Access access) {
      const auto linear = segment_linear(seg, offset, width_bytes, access);
      const auto within_page = bus_address(linear) % page_bytes;
      if (width_bytes > page_bytes - within_page || width_bytes - 1 > index_limit - offset)
        return std::uint64_t{0};
      const auto by_page = backward ? 1 + within_page / width_bytes :
                                     (page_bytes - within_page) / width_bytes;
      const auto extra_by_index = backward ? offset / width_bytes :
          (index_limit - offset - (width_bytes - 1)) / width_bytes;
      return 1 + std::min<std::uint64_t>(by_page - 1, extra_by_index);
    };
    if(!pio||input)
      elements = unsigned(std::min<std::uint64_t>(elements, limit_from(ES, dst, Access::Write)));
    if(copying||(pio&&!input))
      elements = unsigned(std::min<std::uint64_t>(elements, limit_from(data_segment(), src, Access::Read)));
    // The seeded field does not allow a fragment-sized lane write. Bound
    // the transfer before preflight. The existing physical page guards and
    // exact forward/backward overlap semantics apply to this prefix.
    const auto offered = elements;
    if (lane && directing())
      elements = LaplaceDispatch::lane_elements(elements, width_bytes, memory.lane_write_limit());
    const auto port=reg16(EDX);
    if (pio) {
      lane_board();
      if (io_breakpoint_mask(port, width_bytes)) return refuse(RepRefusal::PortIo);
      elements = std::min(elements, pio_batch_limit_hook(port, width_bytes, input, elements));
    }
    if (elements < 2) return refuse(pio ? RepRefusal::PortIo : RepRefusal::PageEdge);

    const auto bytes = elements * width_bytes;
    const auto back = backward ? bytes - width_bytes : 0;
    const auto target_access=pio&&!input?Access::Read:Access::Write;
    const auto target_segment=pio&&!input?data_segment():ES;
    const auto target_offset=pio&&!input?src:dst;
    const auto dst_linear = segment_linear(target_segment, target_offset - back, bytes, target_access);
    const auto dst_physical = paged ? translate(dst_linear, target_access, nullptr, true) : dst_linear;
    if (!bulk_ram_range(dst_physical, bytes))
      return refuse(pio && !input ? RepRefusal::SourceMmio : RepRefusal::TargetMmio);
    if (lane) {
      // A walk that would watch a new page table, or a target page that is
      // not this lane's to write, leaves the elements to the scalar path.
      if (tls_lane_violation) return refuse(RepRefusal::Lane);
      try {
        memory.prepare_write(bus_address(dst_physical), bytes);  // on a lane: a check only
      } catch (const LaneEscalation&) {
        return refuse(RepRefusal::Lane);
      }
    }
    const auto target = bus_address(dst_physical);
    if(bytes>page_bytes-target%page_bytes)return refuse(RepRefusal::PageEdge);
    const auto overlaps = [](std::uint64_t first, unsigned first_bytes,
                             std::uint64_t second, unsigned second_bytes) {
      return first < second + second_bytes && second < first + first_bytes;
    };
    if ((!pio||input)&&overlaps(target, bytes, code, length)) return refuse(RepRefusal::CodeOverlap);

    const auto within_page = target % page_bytes;
    const bool completes_page = backward ? within_page == 0 : within_page + bytes == page_bytes;
    if(pio){
      std::array<std::uint8_t,MemoryFabric::kPageSize> buffer;
      if(input){
        if(paged&&memory.may_touch_page_tables(target,bytes))return refuse(RepRefusal::PageTables);
        memory.prepare_write(target,bytes);
      }else memory.read_block(target,buffer.data(),bytes);
      if(!pio_batch_transfer_hook(port,width_bytes,input,buffer.data(),elements))return refuse(RepRefusal::PortIo);
      if(input)memory.write_block(target,buffer.data(),bytes);
      else put_index(ESI,src+bytes);
    }else if (copying) {
      const auto src_linear = segment_linear(data_segment(), src - back, bytes, Access::Read);
      const auto src_physical = paged ? translate(src_linear, Access::Read, nullptr, true) : src_linear;
      if (!bulk_ram_range(src_physical, bytes)) return refuse(RepRefusal::SourceMmio);
      if (lane && tls_lane_violation) return refuse(RepRefusal::Lane);
      const auto source = bus_address(src_physical);
      const bool overlapping = overlaps(target, bytes, source, bytes);
      if (overlapping && (target == source || (dr7_ & 0xffU) ||
          memory.intersects_quantum_bytes(source, bytes) ||
          memory.intersects_quantum_bytes(target, bytes))) return refuse(RepRefusal::Overlap);
      if (paged && memory.may_touch_page_tables(target, bytes)) return refuse(RepRefusal::PageTables);
      if (overlapping && (backward ? target < source : target > source)) {
        // A write becomes a future read, as in an LZ back-reference. When
        // the gap is an integral number of elements, the first gap bytes
        // determine the entire result. For DF=1 the seed is at the high end.
        const auto gap = unsigned(backward ? source-target : target-source);
        if (laplace_mode_!=LaplaceCycleMode::Act || gap%width_bytes ||
            bytes>page_bytes-source%page_bytes) return refuse(RepRefusal::Overlap);
        std::array<std::uint8_t,MemoryFabric::kPageSize> result;
        const unsigned start = backward ? bytes-gap : 0;
        memory.read_block(source+start,result.data()+start,gap);
        for (unsigned filled=gap; filled<bytes;) {
          const unsigned n=std::min(filled,bytes-filled);
          const unsigned to=backward ? bytes-filled-n : filled;
          const unsigned from=backward ? bytes-n : 0;
          std::memcpy(result.data()+to,result.data()+from,n);
          filled+=n;
        }
        memory.write_block(target,result.data(),bytes);
        laplace_periodic_bytes+=bytes;
        ++laplace_periodic_blocks;
      } else if (mundo_x::ether_next::copy_ram_block(memory, source, target, bytes)) {
        last_rep_direct_page_copy_bytes_ = bytes;
      }
      if (overlapping) overlapping_rep_copy_bytes_ += bytes;
      put_index(ESI, src + (backward ? -std::uint64_t(bytes) : bytes));
    } else {
      if (paged && memory.may_touch_page_tables(target, bytes)) return refuse(RepRefusal::PageTables);
      if (lane) {
        // A lane writes bytes: no zero fill or page rule (those change a
        // page's representation, which only the bus may do).
        std::array<std::uint8_t, MemoryFabric::kPageSize> block;
        const auto value = get_reg(EAX, width_bytes);
        for (unsigned i = 0; i < width_bytes; ++i) block[i] = std::uint8_t(value >> (8 * i));
        mundo_x::ether_next::repeat_byte_prefix(block.data(), width_bytes, bytes);
        memory.write_block(target, block.data(), bytes);
      } else {
        bool assigned=false;
        const auto value=get_reg(EAX,width_bytes);
        if(quantum_x86_enabled_ && memory.seeded_field() && bytes>=64 && quantum_x86::Cone::get().valid &&
           !memory.intersects_quantum_bytes(target,bytes)) {
          std::uint8_t data[8];
          for(unsigned i=0;i<width_bytes;++i)data[i]=std::uint8_t(value>>(8*i));
          // Only the rule crosses the bus. This is a symbolic window,
          // not an allocation or a gate evaluation for every stored bit.
          quantum_x86::Rule decoded;
          try {
            quantum_x86::Field field(quantum_x86::Rule::constant(0,bytes));
            field.z(quantum_x86::Rule::pattern(data,width_bytes,bytes));
            decoded=field.decoded();
          } catch(const std::bad_alloc&) { /* no change, use the canonical fill */ }
          if(!decoded.empty())assigned=memory.assign_ram(target,decoded);
          if(assigned) {
            ++quantum_stats_.qrams;
            quantum_stats_.peak_rule_qubits=std::max(quantum_stats_.peak_rule_qubits,decoded.length()*8);
          }
        }
        if(!assigned)mundo_x::ether_next::repeat_ram_value(memory,target,value,width_bytes,bytes);
      }
    }
    // Keep sparse deltas for RAM maintenance. At the end of a hot REP
    // span, only compact exact zero or repeating pages.
    if (completes_page && (!pio || input) && !lane) memory.compact_exact_repeating_page(target);
    if(!pio||input)put_index(EDI, dst + (backward ? -std::uint64_t(bytes) : bytes));
    put_index(ECX, remaining - elements);
    if (remaining == elements) eip = cursor_ & code_mask();
    eflags |= 2;
    retire_guest_work(elements);
    batch_families_.note(retirement::classify(opcode_), elements);
    last_rep_batch_bytes_ = bytes;
    if (lane && elements < offered) {
      ++dispatch_.stats.sized_rep_batches;
      dispatch_.stats.sized_rep_elements += elements;
    }
    return elements;
  } catch (const std::exception&) {
    // Range checks, or the all-or-nothing preparation of one destination
    // page, can fail before altering any bytes. Let the scalar path commit
    // individually up to the precise failing element.
    return refuse(RepRefusal::Exception);
  }
}

#include "x86_ether_arm64.inc"
#include "x86_shift_loop.inc"
#include "x86_counted_call_loop.inc"
#include "x86_sse_copy_loop.inc"
#include "x86_causal_wait.inc"
#include "x86_movntdq_store_batch.inc"
#include "x86_laplace_dispatch.inc"
#include "x86_laplace_series.inc"
#include "x86_streaming_zero_loop.inc"
#include "x86_memory_law.inc"
#include "x86_laplace_codec.inc"
#include "x86_bitmap_zero_scan.inc"
#include "x86_byte_range_scan.inc"
#include "x86_wide_multiply_loop.inc"
#include "x86_mulx_adx_chain.inc"
#include "x86_ci_mulsub_loop.inc"
#include "x86_ci_power.inc"
#include "x86_laplace_words.inc"
#include "x86_rotate_xor_loop.inc"
#include "x86_affine_ram_rotate_loop.inc"
#include "x86_pe_checksum_loop.inc"
#include "x86_sha256_loop.inc"

inline void Cpu::retire_ether_decoded_block(const ether_arm64::Block& block, const std::uint8_t* code,
                                            std::uint64_t origin, bool taken, unsigned retired, unsigned memory_families,
                                            std::uint64_t target) {
  const auto& last = block.instructions[block.count - 1];
  start_cs_ = segments[CS];
  start_ip_ = origin + last.begin;
  cursor_ = origin + last.end;
  ip_written_ = taken;
  // A translated RET supplies its loaded target; every other transfer has block.target.
  eip = taken ? (target == kBlockTarget ? block.target : target) : block.long_mode ? cursor_ : std::uint32_t(cursor_);
  opcode_ = std::uint16_t(last.opcode);
  repeat_ = 0;
  decoded_.assign(code + last.begin, code + last.end);
  retire_guest_work(retired);
  const auto families = memory_families & ~kDecodedRetirement;
  if (observed_loop_.active || families) {
    const auto route = memory_families & kDecodedRetirement ? &ObservedPlanWork::decoded : &ObservedPlanWork::translated;
    observe_loop_commit(origin, code, block.size, retired, block.count, block.long_mode, cr3, segments[CS], families, route);
  }
  eflags |= 2;
  if (opcode_ == 0x72) observe_pe_checksum_loop_iterations(retired / block.count);
}

inline bool Cpu::supports_decoded_register_loop(const ether_arm64::Block& block) const noexcept {
  using Instruction = ether_arm64::Instruction;
  for (unsigned i = 0; i + 1 < block.count; ++i) {
    const auto& op = block.instructions[i];
    if (op.lhs.memory || op.rhs.memory || op.lhs.high_byte || op.rhs.high_byte ||
        op.lhs.reg >= regs.size() || op.rhs.reg >= regs.size() ||
        (op.width != 1 && op.width != 2 && op.width != 4 && op.width != 8)) return false;
    switch (op.kind) {
      case Instruction::Nop: case Instruction::Move: case Instruction::MoveByte:
      case Instruction::Add: case Instruction::Subtract: case Instruction::Compare:
      case Instruction::And: case Instruction::Or: case Instruction::Xor: case Instruction::Test:
      case Instruction::Increment: case Instruction::Decrement:
        break;
      default: return false;
    }
  }
  return true;
}

inline unsigned Cpu::run_decoded_register_loop(const ether_arm64::Block& block, const std::uint8_t* code,
                                               unsigned budget, EtherLoopWork::Clock::time_point deadline) {
  using Instruction = ether_arm64::Instruction;
  constexpr unsigned kDeadlineInterval = 32;
  const auto& branch = block.instructions[block.count - 1];
  decoded_.reserve(branch.end - branch.begin);
  const auto origin = eip;
  const auto limit = std::min(budget, kMaxDecodedRegisterBatchSteps);
  const bool timed = deadline != EtherLoopWork::Clock::time_point::max();
  unsigned retired = 0, until_check = 0;
  bool taken = true;
  while (taken && limit - retired >= block.count) {
    if (timed && retired >= until_check) {
      if (EtherLoopWork::Clock::now() >= deadline) break;
      until_check = retired + kDeadlineInterval;
    }
    for (unsigned i = 0; i + 1 < block.count; ++i) {
      const auto& op = block.instructions[i];
      if (op.kind == Instruction::Nop) continue;
      auto& destination = regs[op.lhs.reg];
      const auto bits = mask(op.width);
      const auto left = destination & bits;
      const auto right = op.rhs.immediate ? op.rhs.immediate_value : regs[op.rhs.reg];
      std::uint64_t value;
      switch (op.kind) {
        case Instruction::Move: case Instruction::MoveByte: value = right; break;
        case Instruction::Add: value = alu(0, left, right, op.width); break;
        case Instruction::Subtract: value = alu(5, left, right, op.width); break;
        case Instruction::And: value = alu(4, left, right, op.width); break;
        case Instruction::Or: value = alu(1, left, right, op.width); break;
        case Instruction::Xor: value = alu(6, left, right, op.width); break;
        case Instruction::Compare: case Instruction::Test:
          (void)alu(op.kind == Instruction::Compare ? 7 : 4, left, right, op.width);
          continue;
        case Instruction::Increment: case Instruction::Decrement: {
          const auto carry = flag(CF);
          value = alu(op.kind == Instruction::Increment ? 0 : 5, left, 1, op.width);
          set_flag(CF, carry);
          break;
        }
        default: continue;
      }
      // The decoder normalizes register operands and rejects high-byte encodings here.
      destination = (op.width < 4 ? destination & ~bits : 0) | (value & bits);
    }
    taken = branch.kind == Instruction::Jump || condition(branch.opcode & 15);
    retired += block.count;
  }
  if (retired) {
    retire_ether_decoded_block(block, code, origin, taken, retired);
    note_batch_body(block, retired / block.count);
  }
  return retired;
}

#include "x86_laplace_lanes.inc"

inline unsigned Cpu::try_state_vector_batch(unsigned budget, EtherLoopWork::Clock::time_point deadline) {
  constexpr unsigned minimum_rounds = 4;
  if (budget < 2 || !state_vector_batch_candidate() ||
      fault || halted || transaction_ || interrupt_shadow_ ||
      oracle_before_step || oracle_after_step || probe_user_retirement_ || (dr7_ & 0xffU) ||
      (eflags & (TF | 0x30000U)) || (cpl() != 0 && cpl() != 3) ||
      step_trace_hook || irq_trace_hook ||
      (deadline != EtherLoopWork::Clock::time_point::max() && EtherLoopWork::Clock::now() >= deadline)) return 0;
  const auto long_mode = is_long_mode();
  if (!long_mode && ((cr0 & 0x80000001U) != 1 || (efer & 0x400U) || !cache_[CS].big))
    return 0;

  const auto length = unsigned(cursor_ - eip);
  std::array<std::uint8_t, ether_arm64::Block::kMaxBytes> code;
  try {
    // Validate the current executable bytes, including edits made since the backedge.
    const auto linear = segment_linear(CS, eip, length, Access::Execute);
    if (linear % MemoryFabric::kPageSize > MemoryFabric::kPageSize - length) return 0;
    const auto physical = translate(linear, Access::Execute, nullptr, true);
    if (!bulk_ram_range(physical, length)) return 0;
    memory.read_block(bus_address(physical), code.data(), length);
  } catch (const std::exception&) {
    return 0;
  }

  const auto block = ether_arm64::decode(code.data(), length, eip, long_mode);
  const auto reject_loop = [this] {
    rejected_register_loop_ = RejectedRegisterLoop{eip, cr3, instructions, segments[CS]};
    return 0U;
  };
  if (block.size != length || block.count < 2 || !block.register_only || block.target != eip) {
    if(quantum_x86_enabled_ && long_mode && laplace_connected() && budget>=32 &&
       !wim_stop_ && !codec_armed_ && !on_ram_lane() && !tls_ram_lane && a20_enabled &&
       can_cache_translations() && !boot_scalar_timing_) {
      quantum_x86::CarryLoop loop;
      if(loop.compile(code.data(),length)) {
        const auto first=instructions;
        // Salto returns the whole grant in complete rounds. Reuse only the
        // exact, previously taken JNZ, including its decoded bytes and cursor.
        // SUB 1 (or the following CMP 0) overwrites all arithmetic flags.
        const auto branch_size=unsigned(decoded_.size());
        if(salto_enabled_ && !stack_segment_shadow_ && !observed_loop_.active &&
           instructions<=UINT64_MAX-budget && canonical(cursor_) &&
           ((opcode_==0x75 && branch_size==2) || (opcode_==0x0f85 && branch_size==6)) &&
           start_ip_==cursor_-branch_size &&
           std::equal(decoded_.begin(),decoded_.end(),code.data()+length-branch_size)) {
          if(const auto done=loop.project(regs,budget,deadline,quantum_stats_)) {
            const auto batched=done*loop.count();
            const auto left=regs[loop.counter_reg()];
            if(loop.has_compare())(void)alu(7,left,0,loop.counter_bytes());
            else (void)alu(5,left+1,1,loop.counter_bytes());
            ip_written_=left!=0;
            if(!ip_written_)eip=cursor_;
            retire_guest_work(batched);
            loop.account(batch_families_,done);
            auto& stats=state_vector_interpreter_stats_;
            ++stats.blocks; stats.steps+=batched; stats.projected_steps+=batched;
            return batched;
          }
        }
        const auto done=loop.execute(regs,budget,deadline,quantum_stats_);
        if(!done)return 0;
        const auto batched=done*loop.count();
        retire_guest_work(batched);
        loop.account(batch_families_,done);
        for(unsigned i=0;i<loop.count();++i)
          if(step_observed(Fallback::CanonicalLawTail)!=StepResult::Executed)break;
        const auto retired=unsigned(instructions-first);
        auto& stats=state_vector_interpreter_stats_;
        ++stats.blocks;stats.steps+=retired;stats.decoded_steps+=batched;
        stats.largest_decoded_batch_steps=std::max(stats.largest_decoded_batch_steps,batched);
        return retired;
      }
    }
    return reject_loop();
  }
  if (block.count > budget) return 0;
  const auto& branch = block.instructions[block.count - 1];
  if (branch.kind != ether_arm64::Instruction::Conditional &&
      branch.kind != ether_arm64::Instruction::Jump) return reject_loop();
  if (deadline != EtherLoopWork::Clock::time_point::max() && EtherLoopWork::Clock::now() >= deadline)
    return 0;
  using Vector = ether_arm64::RegisterStateVector;
  const auto vector = Vector::build(block);
  const auto limit = budget / block.count;
  unsigned retired = 0, projected = 0, bitwise = 0;
  if (vector.compare_register != Vector::kRegisters) {
    std::uint64_t left, right;
    if (const auto rounds = vector.project_compare(regs.data(), limit, left, right)) {
      decoded_.reserve(branch.end - branch.begin);
      regs[vector.compare_register] = left;
      regs[vector.counter] = right;
      // CMP overwrites the arithmetic flags from SUB and INC.
      alu(7, left, right, block.flag_width);
      retired = rounds * block.count;
      projected = retired - block.count;
      retire_ether_decoded_block(block, code.data(), eip, condition(branch.opcode & 15), retired);
      note_batch_body(block, rounds);
    }
  } else {
    Vector::Registers tail;
    // Laplace 11: the law of this block, composed from the laws of its instructions.
    unsigned rounds = 0;
    bool composed = false;
    const auto compose = [&] {
      if (!law_composer_ || !long_mode) return;
      const auto& plan = composed_law(block, code.data(), length);
      if (!plan.resolvable()) {
        Deduced::Work learned;
        rounds=deduce_single(plan,tail,limit,learned);
        if(rounds && deadline!=EtherLoopWork::Clock::time_point::max() &&
            EtherLoopWork::Clock::now()>=deadline)rounds=0;
        if(rounds){
          composed=true;
          note_deduction(learned);
          const auto skipped=std::uint64_t(rounds-1)*block.count;
          evolution_stats_.deduced_steps+=skipped;
          ++evolution_stats_.composed_batches;
          evolution_stats_.composed_steps+=skipped;
          if(!learned.cycles)bitwise=skipped;
        }
        return;
      }
      auto cause = mundo_x::laplace::Plan::Decline::None;
      tail = regs;
      // Against the interpreter, whose instruction costs tens of nanoseconds.
      unsigned short_exit = 0;
      bool bit_answer=false;
      if(laplace_circuit_ && plan.bit_places() && limit>=16) {
        ++evolution_stats_.bit_fast_trials;
        rounds=mundo_x::laplace::BitInduction::resolve(plan,tail,limit,minimum_rounds);
        if(rounds) {
          bit_answer=true;
          ++evolution_stats_.bit_fast_answers;
          evolution_stats_.induction_boolean_steps+=std::uint64_t(rounds-1)*block.count;
          evolution_stats_.induction_steps+=std::uint64_t(rounds-1)*block.count;
          for(unsigned i=0;i<block.count;++i) {
            const auto& op=block.instructions[i];
            evolution_stats_.bit_induction_by_family[unsigned(ether_arm64::instruction_family(op.kind,op.opcode))]+=rounds-1;
          }
        }
      }
      if(!rounds)rounds = ether_laws::resolve_registers(plan, regs.data(), tail, limit, minimum_rounds, &cause, 24, &short_exit);
      composed = rounds != 0;
      if (composed) {
        ++evolution_stats_.composed_batches;
        const auto projected = std::uint64_t(rounds - 1) * block.count;
        evolution_stats_.composed_steps += projected;
        if (!bit_answer && plan.uses_binary_doubling()) evolution_stats_.binary_doubling_steps += projected;
      } else {
        ++evolution_stats_.composer_declined[std::size_t(cause)];
        if (cause == mundo_x::laplace::Plan::Decline::FewRounds) {
          evolution_stats_.short_loops[0].record(short_exit, limit, block.count);
          mark_few_rounds_loop(code.data(), length, false);
        }
      }
    };
    if (quantum_x86_enabled_ && laplace_connected() && limit>=8 &&
        !wim_stop_ && !codec_armed_ && !on_ram_lane() && a20_enabled) {
      ether_arm64::ReversibleLoop reversible;
      quantum_x86::Stats work;
      if(reversible.compile(block))rounds=reversible.project(regs.data(),limit,tail,&work);
      if(rounds) {
        if(deadline!=EtherLoopWork::Clock::time_point::max() && EtherLoopWork::Clock::now()>=deadline)
          return 0;
        bitwise=(rounds-1)*block.count;
        work.loop_steps=bitwise;
        quantum_stats_.add(work);
        ++evolution_stats_.composed_batches;
        evolution_stats_.composed_steps+=bitwise;
      }
    }
    if (!rounds && composer_first_) compose();
    if (!rounds) rounds = vector.project_tail(block, regs.data(), limit, tail, minimum_rounds);
    bool by_exit = false;
    if (!rounds && evolution_law_) {
      // Laplace 10: the law of a loop that counts up or down to a bound.
      auto why = Vector::ExitDecline::None;
      rounds = vector.project_exit(block, regs.data(), limit, tail, minimum_rounds, &why);
      by_exit = rounds != 0;
      evolution_stats_.few_rounds += why == Vector::ExitDecline::FewRounds;
      evolution_stats_.not_fixed_step += why == Vector::ExitDecline::NotFixedStep;
    }
    if (by_exit) {
      ++evolution_stats_.compare_exit_batches;
      evolution_stats_.compare_exit_steps += std::uint64_t(rounds - 1) * block.count;
    }
    if (!rounds) {
      rounds = ether_arm64::project_bitwise_tail(block, regs.data(), limit, tail, minimum_rounds);
      if (rounds) bitwise = (rounds - 1) * block.count;
    }
    // Every older law has had its say; what none of them covers, the composed law may.
    if (!rounds && !composer_first_) compose();
    if (rounds) {
      const auto before = instructions;
      projected = (rounds - 1) * block.count;
      regs = tail;
      retire_guest_work(projected);
      note_batch_body(block, rounds - 1);
      // Retire the final countdown round with the original flag semantics.
      for (unsigned i = 0; i < block.count; ++i)
        if (step_observed(Fallback::CanonicalLawTail) != StepResult::Executed) break;
      retired = unsigned(instructions - before);
    }
  }
  if (!retired) {
    if (!supports_decoded_register_loop(block)) {
      // A valid affine loop may become projectable with the next register state or a larger grant.
      return vector.counter == Vector::kRegisters ? reject_loop() : 0;
    }
    retired = run_decoded_register_loop(block, code.data(), budget, deadline);
    state_vector_interpreter_stats_.decoded_steps += retired;
    state_vector_interpreter_stats_.largest_decoded_batch_steps =
        std::max(state_vector_interpreter_stats_.largest_decoded_batch_steps, retired);
  }
  state_vector_interpreter_stats_.steps += retired;
  state_vector_interpreter_stats_.projected_steps += projected;
  state_vector_interpreter_stats_.bitwise_projected_steps += bitwise;
  if (retired) ++state_vector_interpreter_stats_.blocks;
  return retired;
}

inline std::uint64_t Cpu::execute_counter_loop_batch(std::uint64_t step_budget) {
  if (ci_mulsub32_loop_candidate()) {
    // A foreign loop of the same shape, or a rejected attempt, continues below
    // exactly as if this dispatch did not exist.
    if (const auto steps = try_ci_dispatch(
            unsigned(std::min<std::uint64_t>(step_budget, std::numeric_limits<unsigned>::max()))))
      return steps;
  }
  if (laplace_word_loop_candidate()) {
    if (const auto steps = try_laplace_word_loop(unsigned(std::min<std::uint64_t>(step_budget, UINT32_MAX))))
      return steps;
  }
  if (step_budget < 4 || !generic_counter_loop_batch_candidate() ||
      fault || halted || transaction_ || interrupt_shadow_ ||
      (eflags & (TF | 0x20000U)) || (cpl() != 0 && cpl() != 3) ||
      step_trace_hook || irq_trace_hook) return 0;

  const auto length = unsigned(cursor_ - eip);
  if (length >= 12 && length <= 17 && rotate_xor_loop_batch_candidate())
    return try_rotate_xor_loop_batch(step_budget);
  if (sse_copy_loop_tail(length, unsigned(decoded_.size())))
    return try_sse_copy_loop_batch(step_budget, length);
  if (length == kWideMultiplyLoopBytes && wide_multiply_loop_batch_candidate())
    return try_wide_multiply_loop_batch(step_budget);
  if (length >= 17) return try_counted_call_loop_batch(step_budget);
  const auto body = length - 2;
  const bool has_accumulator = length >= 9;
  const unsigned steps_per_iteration = has_accumulator ? 3 : 2;
  if (step_budget < 2 * steps_per_iteration) return 0;
  std::array<std::uint8_t, 10> code;
  try {
    // Re-read the current bytes as executable RAM. Paged code must already
    // have valid accessed bits and fit in a single translated page.
    const auto linear = segment_linear(CS, eip, length, Access::Execute);
    if (linear % MemoryFabric::kPageSize > MemoryFabric::kPageSize - length) return 0;
    bool ordinary_page = false;
    const auto physical = translate(linear, Access::Execute, &ordinary_page, true);
    if (!bulk_ram_range(physical, length)) return 0;
    memory.read_block(bus_address(physical), code.data(), length);
  } catch (const std::exception&) {
    return 0;
  }
  if (code[body] != 0x75 || code[body + 1] != decoded_[1]) return 0;

  unsigned pos = 0, accumulator = 0, accumulator_operation = 0;
  std::uint64_t operand = 0;
  if (has_accumulator) {
    // REX.W ADD/SUB r64, sign-extended imm8. Both operands of the countdown
    // are verified below, so each iteration adds an independent constant.
    if ((code[0] & 0xfeU) != 0x48U || code[1] != 0x83) return 0;
    const auto form = code[2] & 0xf8U;
    if (form != 0xc0U && form != 0xe8U) return 0;
    accumulator = (code[2] & 7U) + ((code[0] & 1U) ? 8 : 0);
    accumulator_operation = form == 0xc0U ? 0 : 5;
    operand = std::uint64_t(signed_value(code[3], 1));
    pos = 4;
  }
  const bool override_width = code[pos] == 0x66;
  if (override_width) ++pos;
  const bool long_code = is_long_mode();
  std::uint8_t rex = 0;
  if (long_code && pos < body && (code[pos] & 0xf0U) == 0x40U) rex = code[pos++];
  if (pos == body) return 0;
  const auto opcode = code[pos++];
  unsigned reg;
  bool preserves_carry = true;
  if (!long_code && opcode >= 0x48 && opcode <= 0x4f && pos == body) {
    reg = opcode & 7U;
  } else if (opcode == 0xff && body - pos == 1 && (code[pos] & 0xf8U) == 0xc8U) {
    reg = (code[pos] & 7U) + ((rex & 1U) ? 8 : 0);
  } else if (opcode == 0x83 && body - pos == 2 &&
             (code[pos] & 0xf8U) == 0xe8U && code[pos + 1] == 1) {
    reg = (code[pos] & 7U) + ((rex & 1U) ? 8 : 0);
    preserves_carry = false;
  } else {
    return 0;
  }

  const bool dword = (long_code || cache_[CS].big) != override_width;
  const unsigned bytes = (rex & 8U) ? 8 : dword ? 4 : 2;
  if (has_accumulator && (bytes != 8 || accumulator == reg)) return 0;
  const auto remaining = get_reg(reg, bytes);
  const auto iterations = std::min(remaining, step_budget / steps_per_iteration);
  if (iterations < 2) return 0;
  if (has_accumulator) {
    // Unsigned arithmetic gives the exact modulo-2^64 recurrence. The
    // final ADD/SUB also establishes the carry that a following DEC keeps.
    const auto delta = accumulator_operation ? 0U - operand : operand;
    const auto before_last = regs[accumulator] + (iterations - 1) * delta;
    put_reg(accumulator, 8, alu(accumulator_operation, before_last, operand, 8));
  }
  const bool carry = flag(CF);
  // DEC retains carry and writes the other arithmetic flags. SUB writes
  // all arithmetic flags, and JNZ keeps the flags from the countdown.
  put_reg(reg, bytes, alu(5, remaining - iterations + 1, 1, bytes));
  if (preserves_carry) set_flag(CF, carry);
  ip_written_ = remaining != iterations;
  if (!ip_written_) eip = cursor_ & code_mask();
  eflags |= 2;
  const auto steps = iterations * steps_per_iteration;
  retire_guest_work(steps);
  batch_families_.note(RetireFamily::Arithmetic, steps - iterations);
  batch_families_.note(RetireFamily::Control, iterations);
  return steps;
}

inline unsigned Cpu::execute_zero_loop_batch(unsigned step_budget, unsigned max_pages) {
  constexpr unsigned steps_per_iteration = 4;
  if (step_budget < steps_per_iteration || !zero_loop_batch_candidate() ||
      fault || halted || transaction_ || interrupt_shadow_ ||
      (eflags & (TF | 0x20000U)) ||
      (cpl() != 0 && cpl() != 3) || step_trace_hook || irq_trace_hook)
    return 0;
  if (is_long_mode()) return try_long_mode_fill_loop(step_budget, max_pages);
  if (cr0 & 0x80000000U) return 0;
  last_zero_fill_pages_ = 1;

  // MOV BYTE [EDX],0; INC EDX; SUB ECX,1; JNZ to MOV.
  static constexpr std::array<std::uint8_t, 9> expected{{
      0xc6, 0x02, 0x00, 0x42, 0x83, 0xe9, 0x01, 0x75, 0xf7}};
  constexpr auto page_bytes = MemoryFabric::kPageSize;
  const auto remaining = std::uint32_t(regs[ECX]);
  const auto dst = std::uint32_t(regs[EDX]);
  if (!remaining) return 0;

  unsigned count = std::min(remaining, step_budget / steps_per_iteration);
  try {
    const auto linear_code = segment_linear(CS, eip, expected.size(), Access::Execute);
    if (expected.size() - 1 > UINT32_MAX - linear_code ||
        !bulk_ram_range(linear_code, expected.size())) return 0;
    const auto code = bus_address(linear_code);
    std::array<std::uint8_t, expected.size()> current;
    memory.read_block(code, current.data(), current.size());
    if (current != expected) return 0;

    const auto linear = segment_linear(DS, dst, 1, Access::Write);
    const auto target = bus_address(linear);
    const auto room = unsigned(page_bytes - target % page_bytes);
    count = std::min(count, room);
    if (count < 2 || count - 1 > UINT32_MAX - dst) return 0;
    (void)segment_linear(DS, dst, count, Access::Write);
    if (!bulk_ram_range(linear, count) ||
        (target < code + current.size() && code < target + count)) return 0;

    // Preflight one page as in the scalar store. If backing fails, the
    // interpreter still reports the exact failing guest instruction.
    mundo_x::ether_next::repeat_ram_value(memory, target, 0, 1, count);
    if (count == room) memory.compact_exact_repeating_page(target);
  } catch (const std::exception&) {
    return 0;
  }

  put_reg(EDX, 4, std::uint64_t(dst) + count);
  // The last SUB replaces every flag affected by INC. Use the scalar ALU.
  put_reg(ECX, 4, alu(5, remaining - count + 1, 1, 4));
  ip_written_ = remaining != count;
  if (!ip_written_) eip = cursor_ & code_mask();
  eflags |= 2;
  const auto steps = count * steps_per_iteration;
  retire_guest_work(steps);
  batch_families_.note(RetireFamily::Registers, count);
  batch_families_.note(RetireFamily::Arithmetic, 2ULL * count);
  batch_families_.note(RetireFamily::Control, count);
  return steps;
}

inline unsigned Cpu::execute_scan_loop_batch(unsigned budget) {
  static constexpr std::array<std::uint8_t, 22> pattern64{
      0x44,0x8d,0x40,0x01,              // LEA R8D,[RAX+1]
      0x48,0xff,0xc2,                   // INC RDX
      0x41,0x8b,0xc0,                   // MOV EAX,R8D
      0x41,0x89,0x81,0xd8,0x2e,0,0,    // MOV [R9+2ED8h],EAX
      0x80,0x3a,0xe8,                   // CMP BYTE [RDX],E8h
      0x75,0xea};                       // JNE to LEA
  static constexpr std::array<std::uint8_t, 17> pattern32{
      0x8d,0x70,0x01,                   // LEA ESI,[EAX+1]
      0x42,                             // INC EDX
      0x8b,0xc6,                        // MOV EAX,ESI
      0x89,0x81,0xc8,0x2e,0,0,         // MOV [ECX+2EC8h],EAX
      0x80,0x3a,0xe8,                   // CMP BYTE [EDX],E8h
      0x75,0xef};                       // JNE to LEA
  constexpr unsigned per_iteration = 6;
  if (budget < 2 * per_iteration || !scan_loop_batch_candidate() ||
      fault || halted || transaction_ || interrupt_shadow_ || stack_segment_shadow_ || !a20_enabled ||
      (eflags & (TF | 0x30000U)) || (dr7_ & 0xffU) || (cpl() != 0 && cpl() != 3) ||
      step_trace_hook || irq_trace_hook)
    return 0;

  const auto long_mode = is_long_mode();
  if (long_mode && opcode_ == 0x72)
    return cursor_ - eip == kByteRangeScanBytes ? try_byte_range_scan(budget) : try_bitmap_zero_scan(budget);
  if (long_mode && cursor_ - eip == kDirectoryEntryScanBytes)
    return try_directory_entry_scan(budget);
  const unsigned length = long_mode ? pattern64.size() : pattern32.size();
  const auto* pattern = long_mode ? pattern64.data() : pattern32.data();
  const std::uint64_t address_limit = long_mode ? UINT64_MAX : UINT32_MAX;
  const auto position = long_mode ? regs[EDX] : std::uint32_t(regs[EDX]);
  const auto object = long_mode ? regs[R9] : std::uint32_t(regs[ECX]);
  const unsigned field = long_mode ? 0x2ed8U : 0x2ec8U;
  if (eip > address_limit - length || position == address_limit || object > address_limit - field - 3)
    return 0;
  const auto input = position + 1;
  const auto output = object + field;
  if (long_mode && (!(cr0 & 0x80000000U) || !(cr4 & 0x20U) || (eip & 0xfffU) > 4096 - length ||
                    (output & 0xfffU) > 4092 || !canonical(output + 3) || !canonical(eip + length - 1)))
    return 0;

  try {
    unsigned mapping_bytes_left = 0;
    const auto code = long_mode ? translate(eip, Access::Execute, nullptr, true) :
                                  segment_linear(CS, eip, length, Access::Execute);
    const auto from = long_mode ? translate(input, Access::Read, nullptr, true, &mapping_bytes_left) :
                                  segment_linear(DS, input, 1, Access::Read);
    const auto to = long_mode ? translate(output, Access::Write, nullptr, true) :
                                segment_linear(DS, output, 4, Access::Write);
    if (!long_mode) {
      if (code > UINT32_MAX - (length - 1) || (to & 0xfffU) > 4092 ||
          !memory.has_writable_ram_representation(to, 4)) return 0;
      const auto& segment = cache_[DS];
      const auto upper = segment.expand_down ? (segment.big ? UINT32_MAX : 0xffffU) : segment.limit;
      mapping_bytes_left = static_cast<unsigned>(std::min<std::uint64_t>(
          {budget / per_iteration, std::uint64_t(upper) - input + 1, UINT32_MAX - from + 1}));
    }
    if (!bulk_ram_range(code, length) ||
        !bulk_ram_range(to, 4) || memory.may_touch_page_tables(to, 4)) return 0;
    const auto overlaps = [](auto left, auto left_bytes, auto right, auto right_bytes) {
      return left < right + right_bytes && right < left + left_bytes;
    };
    if (overlaps(to, 4, code, length)) return 0;
    const auto safe_input = [&](unsigned bytes) {
      return bytes >= 2 && bulk_ram_range(from, bytes) && !overlaps(to, 4, from, bytes);
    };
    // Permissions, accessed bits and physical contiguity hold up to the leaf's
    // end. The caller's IRQ/sampling budget can still require a shorter batch.
    auto maximum = std::min(budget / per_iteration, mapping_bytes_left);
    if (!safe_input(maximum)) {
      // A large mapping can contain a device, an Ether window or a physical
      // alias of the output. Keep the original first-page batch when safe.
      const auto first_page = 4096U - unsigned((long_mode ? input : from) & 0xfffU);
      if (maximum <= first_page || !safe_input(first_page)) return 0;
      maximum = first_page;
    }
    std::array<std::uint8_t, pattern64.size()> actual;
    memory.read_block(code, actual.data(), length);
    if (!std::equal(pattern, pattern + length, actual.begin())) return 0;
    const auto scanned = memory.scan_ram_until_byte(from, maximum, 0xe8);
    const auto count = static_cast<unsigned>(scanned.examined);
    const auto value = std::uint32_t(regs[EAX]) + count;
    std::array<std::uint8_t, 4> saved;
    for (unsigned i = 0; i < saved.size(); ++i) saved[i] = std::uint8_t(value >> (8 * i));
    memory.write_block(to, saved.data(), saved.size());
    if (long_mode) regs[EDX] += count;
    else put_reg(EDX, 4, position + count);
    put_reg(EAX, 4, value);
    put_reg(long_mode ? R8 : ESI, 4, value);
    // The final CMP defines all flags touched by INC.
    (void)alu(7, scanned.last, 0xe8, 1);
    if (scanned.last == 0xe8) {
      eip = cursor_;
      ip_written_ = false;
    }
    retire_guest_work(count * per_iteration);
    note_specialized_memory_family(ether_laws::DataExit, count * per_iteration);
    batch_families_.note(RetireFamily::Registers, 3ULL * count);
    batch_families_.note(RetireFamily::Arithmetic, 2ULL * count);
    batch_families_.note(RetireFamily::Control, count);
    scan_loop_iterations_ += count;
    scan_loop_neon_bytes_ += scanned.neon_bytes;
    return count * per_iteration;
  } catch (const std::exception&) {
    return 0; // Faults or A/D updates remain the responsibility of scalar execution.
  }
}

inline unsigned Cpu::try_directory_entry_scan(unsigned budget) {
  // This loop compares a 20-byte key at +30 in each 50-byte record.
  // The final TEST accepts a matching record only if bit zero at +7 is clear.
  static constexpr std::array<std::uint8_t, kDirectoryEntryScanBytes> pattern{
      0x48,0x8b,0x41,0x1e, 0x48,0x3b,0x02, 0x75,0x18,
      0x48,0x8b,0x41,0x26, 0x48,0x3b,0x42,0x08, 0x75,0x0e,
      0x8b,0x41,0x2e, 0x3b,0x42,0x10, 0x75,0x06,
      0xf6,0x41,0x07,0x01, 0x74,0x10,
      0x48,0x8d,0x41,0x32, 0x48,0x3b,0x47,0x38,
      0x48,0x1b,0xc9, 0x48,0x23,0xc8, 0x75,0xcf};
  constexpr unsigned record_bytes = 0x32;
  constexpr unsigned min_steps = 8;
  constexpr auto page_bytes = MemoryFabric::kPageSize;
  if (!can_cache_translations() || !(cr0 & 0x80000000U) || (dr7_ & 0xffU) || !canonical(cursor_))
    return 0;
  auto cursor = regs[ECX];
  const unsigned records = std::min<unsigned>(
      budget / min_steps, (page_bytes - (cursor % page_bytes)) / record_bytes);
  if (!records || cursor > UINT64_MAX - records * record_bytes) return 0;

  std::array<std::uint8_t, page_bytes> records_copy;
  std::array<std::uint8_t, 20> key;
  DirectoryExclusion::Summary* summary=nullptr;
  unsigned first=0,skip=0;
  const std::uint8_t* data=nullptr;
  const std::uint8_t* basis = nullptr;
  std::uint64_t end;
  try {
    const auto code = counted_loop_ram_address(CS, eip, pattern.size(), Access::Execute);
    if (!code) return 0;
    const auto version = memory.code_page_version(*code);
    // A version describes guest writes. External media or backing may cease
    // to be readable without a guest write; re-read such representations.
    if (!version || directory_code_.physical != *code || directory_code_.version != version ||
        !memory.has_writable_ram_representation(*code, pattern.size())) {
      std::array<std::uint8_t, pattern.size()> actual;
      memory.read_block(*code, actual.data(), actual.size());
      if (actual != pattern) return 0;
      directory_code_ = {*code, memory.watch_code_page(*code)};
    }
    const auto key_address = counted_loop_ram_address(DS, regs[EDX], key.size(), Access::Read);
    const auto end_address = counted_loop_ram_address(DS, regs[EDI] + 0x38, 8, Access::Read);
    const auto source = counted_loop_ram_address(DS, cursor, records * record_bytes, Access::Read);
    if (!key_address || !end_address || !source) return 0;
    memory.read_block(*key_address, key.data(), key.size());
    end = read_ram_span(*end_address, 8);
    // If the first key word is absent, every comparison takes the
    // shortest branch. Compute both the count and the terminal state
    // without touching the individual records, even for a new key.
    if(law_composer_ && laplace_circuit_ && !tls_ram_lane && !on_ram_lane() &&
       records>=2 && memory.has_writable_ram_representation(*source,records*record_bytes)) {
      ++evolution_stats_.exclusion_trials;
      if(!exclusions_) exclusions_.reset(new(std::nothrow) DirectoryExclusion);
      if(exclusions_) {
        summary=exclusions_->select(*source,memory.watch_code_page(*source));
        first=unsigned(*source % page_bytes);
        const auto limit=DirectoryExclusion::reachable(cursor,end,records);
        if(summary && limit>=2 && summary->excludes(little_endian_word(key.data(),8),first,limit))
          skip=limit;
      }
    }
    if(!skip) {
      // Borrow after all other RAM reads. The scheduler owns the bus (or has
      // joined its workers) through these comparisons, including on APs.
      const auto view = memory.resident_read_view(*source, records * record_bytes);
      data = view.bytes;
      basis = view.xor_base;
      if (!data) {
        memory.read_block(*source, records_copy.data(), records * record_bytes);
        data = records_copy.data();
      }
    }
  } catch (const std::exception&) {
    return 0;
  }

  const auto key_low = little_endian_word(key.data(), 8);
  const auto key_high = little_endian_word(key.data() + 8, 8);
  const auto key_tail = little_endian_word(key.data() + 16, 4);
  unsigned retired = 0, iterations = 0, tested_flags = 0;
  std::uint64_t accumulator = regs[EAX];
  bool matched = false;
  if(skip) {
    iterations=skip;
    retired=skip*min_steps;
    accumulator=cursor+skip*record_bytes;
    cursor=accumulator<end?accumulator:0;
  }
  for (unsigned index = 0; !skip && index < records; ++index) {
    const auto offset = index * record_bytes;
    const auto field = [&](unsigned at, unsigned bytes) {
      const auto value = little_endian_word(data + offset + at, bytes);
      return basis ? value ^ little_endian_word(basis + offset + at, bytes) : value;
    };
    unsigned comparisons = 3;
    bool accepted = false;
    const auto low=field(0x1e,8);
    if(summary)summary->observe(first+offset,low);
    if (low == key_low) {
      comparisons = 6;
      if (field(0x26, 8) == key_high) {
        comparisons = 9;
        if (field(0x2e, 4) == key_tail) {
          comparisons = 11;
          accepted = (field(7, 1) & 1) == 0;
        }
      }
    }
    const unsigned steps = comparisons + (accepted ? 0 : 5);
    if (steps > budget - retired) break;
    retired += steps;
    ++iterations;
    tested_flags += comparisons == 11;
    if (accepted) {
      accumulator = key_tail;
      matched = true;
      break;
    }
    accumulator = cursor + record_bytes;
    cursor = accumulator < end ? accumulator : 0;
    if (!cursor) break;
  }
  if (!retired) return 0;

  regs[EAX] = accumulator;
  regs[ECX] = cursor;
  // Logical operations preserve AF in Mundo X. The preceding successful
  // CMP clears it, while SBB RCX,RCX derives it from the bounds comparison.
  set_flag(AF, !matched && cursor != 0);
  if (matched) (void)alu(4, 0, 1, 1);
  else (void)alu(4, cursor, accumulator, 8);
  ip_written_ = cursor && !matched;
  if (!ip_written_) eip = cursor_;
  retire_guest_work(retired);
  // Each completed comparison is MOV/CMP/Jcc. The optional TEST/Jcc and
  // the five-instruction LEA/CMP/SBB/AND/Jcc suffix are path dependent.
  const unsigned suffixes = iterations - unsigned(matched);
  const unsigned triples = (retired - 5 * suffixes - 2 * tested_flags) / 3;
  batch_families_.note(RetireFamily::Registers, triples + suffixes);
  batch_families_.note(RetireFamily::Arithmetic, triples + 2 * suffixes);
  batch_families_.note(RetireFamily::Logic, tested_flags + suffixes);
  batch_families_.note(RetireFamily::Control, triples + tested_flags + suffixes);
  note_specialized_memory_family(ether_laws::DataExit, retired);
  if(skip) {
    evolution_stats_.excluded_steps+=retired;
    ++evolution_stats_.excluded_ranges;
  }
  directory_entry_scan_steps_ += retired;
  scan_loop_iterations_ += iterations;
  return retired;
}

inline unsigned Cpu::execute_forward_copy_loop_batch(unsigned step_budget) {
  // MOV AL,[ECX]; MOV [EDX+EBX],AL; INC EBX; INC ECX; DEC EDI; TEST EDI,EDI; JG.
  static constexpr std::array<std::uint8_t, 12> pattern{
      0x8a,0x01,0x88,0x04,0x1a,0x43,0x41,0x4f,0x85,0xff,0x7f,0xf4};
  constexpr unsigned steps_per_iteration = 7;
  constexpr auto page_size = MemoryFabric::kPageSize;
  const auto remaining = std::uint32_t(regs[EDI]);
  if (step_budget < 2 * steps_per_iteration || remaining < 2 || remaining > INT32_MAX ||
      !forward_copy_loop_batch_candidate() || fault || halted || transaction_ || interrupt_shadow_ ||
      !a20_enabled || (eflags & (TF | 0x20000U)) || (cpl() != 0 && cpl() != 3) ||
      step_trace_hook || irq_trace_hook) return 0;

  const auto source_offset = std::uint32_t(regs[ECX]);
  const auto target_offset = std::uint32_t(regs[EDX] + regs[EBX]);
  auto count = std::min(remaining, step_budget / steps_per_iteration);
  std::array<std::uint8_t, page_size> bytes;
  try {
    const auto code = segment_linear(CS, eip, pattern.size(), Access::Execute);
    std::array<std::uint8_t, pattern.size()> actual;
    if (pattern.size() - 1 > UINT32_MAX - code || !bulk_ram_range(code, pattern.size()) ||
        !memory.try_read_present_ram_block(code, actual.data(), actual.size()) || actual != pattern)
      return 0;
    const auto source = segment_linear(DS, source_offset, 1, Access::Read);
    const auto target = segment_linear(DS, target_offset, 1, Access::Write);
    count = std::min({count, unsigned(page_size - source % page_size),
                      unsigned(page_size - target % page_size)});
    if (count < 2 || count - 1 > UINT32_MAX - source_offset ||
        count - 1 > UINT32_MAX - target_offset || !bulk_ram_range(source, count) ||
        !bulk_ram_range(target, count) || memory.may_touch_page_tables(target, count) ||
        (target < code + pattern.size() && code < target + count)) return 0;
    (void)segment_linear(DS, source_offset, count, Access::Read);
    (void)segment_linear(DS, target_offset, count, Access::Write);
    if (!memory.has_writable_ram_representation(target, count)) return 0;

    // If a store reaches an upcoming input byte, the scalar loop reads
    // that new value. Repeat the original prefix to reproduce this case.
    const auto seed = target > source && target < source + count
        ? unsigned(target - source) : count;
    if (!memory.try_read_present_ram_block(source, bytes.data(), seed)) return 0;
    for (unsigned copied = seed; copied < count;) {
      const auto chunk = std::min(copied, count - copied);
      std::copy_n(bytes.data(), chunk, bytes.data() + copied);
      copied += chunk;
    }
    memory.write_block(target, bytes.data(), count);
  } catch (const std::exception&) {
    return 0;
  }

  set_reg8(EAX, bytes[count - 1]);
  put_reg(EBX, 4, std::uint32_t(regs[EBX]) + count);
  put_reg(ECX, 4, source_offset + count);
  const auto left = remaining - count;
  put_reg(EDI, 4, left);
  (void)alu(4, left, left, 4);
  ip_written_ = left != 0;
  if (!ip_written_) eip = cursor_ & code_mask();
  eflags |= 2;
  const auto steps = count * steps_per_iteration;
  retire_guest_work(steps);
  batch_families_.note(RetireFamily::Registers, 2ULL * count);
  batch_families_.note(RetireFamily::Arithmetic, 3ULL * count);
  batch_families_.note(RetireFamily::Logic, count);
  batch_families_.note(RetireFamily::Control, count);
  return steps;
}

inline void Cpu::string_operation(std::uint8_t op) {
  if (repeat_ && index(ECX) == 0) return;
  const unsigned bytes = (op & 1U) ? (op < 0x70 ? (op32_ ? 4 : 2) : width()) : 1;
  const auto src = index(ESI), dst = index(EDI);
  bool compare = false;
  switch (op & 0xfeU) {
    case 0xa4: {
      const auto value = read_segment(data_segment(), src, bytes);
      write_segment(ES, dst, bytes, value);
      advance_index(ESI, bytes); advance_index(EDI, bytes); break;
    }
    case 0xa6:
      (void)alu(7, read_segment(data_segment(), src, bytes),
                read_segment(ES, dst, bytes), bytes);
      advance_index(ESI, bytes); advance_index(EDI, bytes); compare = true; break;
    case 0xaa:
      write_segment(ES, dst, bytes, get_reg(EAX, bytes));
      advance_index(EDI, bytes); break;
    case 0xac:
      put_reg(EAX, bytes, read_segment(data_segment(), src, bytes));
      advance_index(ESI, bytes); break;
    case 0xae:
      (void)alu(7, get_reg(EAX, bytes), read_segment(ES, dst, bytes), bytes);
      advance_index(EDI, bytes); compare = true; break;
    case 0x6c: {
      const auto address = segment_linear(ES, dst, bytes, Access::Write);
      // Validate and reserve destination backing before consuming port input.
      for (unsigned i = 0; i < bytes; ++i)
        memory.prepare_write(physical_index(translate(address + i, Access::Write)), 1);
      write_linear(address, bytes, port_in(reg16(EDX), bytes));
      advance_index(EDI, bytes); break;
    }
    case 0x6e: {
      const auto value = read_segment(data_segment(), src, bytes);
      port_out(reg16(EDX), bytes, value);
      advance_index(ESI, bytes); break;
    }
    default: fail("unknown string instruction", FaultCode::InvalidInstruction);
  }
  if (repeat_) {
    put_index(ECX, index(ECX) - 1);
    if (index(ECX) != 0 && (!compare || (repeat_ == 0xf3 ? flag(ZF) : !flag(ZF)))) {
      // Decode again on the next bounded step, permitting host cancellation.
      eip = start_ip_; ip_written_ = true;
    }
  }
}

inline std::uint64_t Cpu::shift_register_result(unsigned operation, unsigned bytes, unsigned count,
                                                std::uint64_t original) {
  count &= bytes == 8 ? 63 : 31;
  const auto value_mask = mask(bytes);
  original &= value_mask;
  if (!count) return original;
  const auto sign = sign_bit(bytes);
  const bool left = operation == 4 || operation == 6;
  auto value = left ? (original << count) & value_mask : original >> count;
  if (operation == 7 && (original & sign)) value |= value_mask ^ (value_mask >> count);
  set_flag(CF, (original >> (left ? bytes * 8 - count : count - 1)) & 1);
  szp(value, bytes);
  if (count == 1)
    set_flag(OF, left ? ((value & sign) != 0) != flag(CF) : operation == 5 && (original & sign));
  return value;
}

inline void Cpu::shift(const ModRM& m, unsigned bytes, unsigned count) {
  count &= bytes == 8 ? 63 : 31;
  const auto original = get(m.rm, bytes);
  if (m.rm.is_register && bytes >= 4 && m.group >= 4) {
    put(m.rm, bytes, shift_register_result(m.group, bytes, count, original));
    return;
  }
  // The destination is still written for a zero count. In long mode an r32
  // destination therefore clears its high half, while RFLAGS stay unchanged.
  if (count == 0) { put(m.rm, bytes, original); return; }
  const auto bits = 8U * bytes;
  const auto mask_value = mask(bytes), sign = sign_bit(bytes);
  auto value = original;
  const auto operation = m.group;
  unsigned effective = count;
  if (operation <= 1) effective %= bits;
  if (operation == 2 || operation == 3) effective %= (bits + 1);
  if ((operation == 2 || operation == 3) && effective == 0) { put(m.rm, bytes, original); return; }
  if (operation <= 1 && effective) {
    const auto left = operation == 0 ? effective : bits - effective;
    value = ((value << left) | (value >> (bits - left))) & mask_value;
    effective = 0;
  }
  for (unsigned i = 0; i < effective; ++i) {
    const bool old_cf = flag(CF);
    switch (operation) {
      case 2: set_flag(CF, (value & sign) != 0); value = ((value << 1) | (old_cf ? 1U : 0U)) & mask_value; break;
      case 3: set_flag(CF, (value & 1) != 0); value = (value >> 1) | (old_cf ? sign : 0U); break;
      case 4: case 6: set_flag(CF, (value & sign) != 0); value = (value << 1) & mask_value; break;
      case 5: set_flag(CF, (value & 1) != 0); value >>= 1; break;
      case 7: set_flag(CF, (value & 1) != 0); value = (value >> 1) | (value & sign); break;
    }
  }
  if (operation == 0) set_flag(CF, (value & 1) != 0);
  if (operation == 1) set_flag(CF, (value & sign) != 0);
  if (operation >= 4) szp(value, bytes);
  if (count == 1) {
    if (operation == 0 || operation == 2 || operation == 4 || operation == 6)
      set_flag(OF, ((value & sign) != 0) != flag(CF));
    else if (operation == 1 || operation == 3)
      set_flag(OF, ((value & sign) != 0) != ((value & (sign >> 1)) != 0));
    else if (operation == 5) set_flag(OF, (original & sign) != 0);
    else set_flag(OF, false);
  }
  // OF for a multi-bit shift/rotate, and AF for shifts, are undefined; preserve.
  put(m.rm, bytes, value);
}

inline void Cpu::double_shift(const ModRM& m, unsigned bytes, unsigned count, bool left) {
  // Intel SDM Vol. 2B, SHLD/SHRD: the mask depends on operand size, not on
  // address size. Fetch/decode the entire instruction before resolving RIP.
  // https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdm.html
  count &= bytes == 8 ? 63 : 31;
  const auto original = get(m.rm, bytes);
  // A zero count preserves flags but still writes the destination, including
  // zero-extension of an r32 destination in long mode and memory protection.
  if (count == 0) { put(m.rm, bytes, original); return; }
  const auto source = get_reg(m.reg, bytes);
  const unsigned bits = bytes * 8U;
  std::uint64_t value;
  if (count > bits) {
    // Only the 16-bit form can reach this case after masking. Intel leaves its
    // result and arithmetic flags undefined. Our deterministic policy rotates
    // the concatenated 32-bit pair and preserves those flags; callers must not
    // rely on this policy as an architectural guarantee. Counts are 17..31,
    // so neither expression can invoke an oversized or negative C++ shift.
    const auto pair = std::uint32_t(left ? (original << 16) | source
                                         : (source << 16) | original);
    const auto rotated = left ? std::uint32_t((pair << count) | (pair >> (32U - count)))
                              : std::uint32_t((pair >> count) | (pair << (32U - count)));
    put(m.rm, bytes, left ? rotated >> 16 : rotated & 0xffffU);
    return;
  }
  // A full-width count is possible only for 16-bit operands. Handle it
  // separately so a 64-bit C++ operand is never shifted by 64.
  if (count == bits) value = source;
  else value = left ? (original << count) | (source >> (bits - count))
                    : (original >> count) | (source << (bits - count));
  value &= mask(bytes);
  set_flag(CF, ((original >> (left ? bits - count : count - 1)) & 1U) != 0);
  szp(value, bytes);
  if (count == 1) set_flag(OF, ((original ^ value) & sign_bit(bytes)) != 0);
  // AF is undefined for every nonzero shift; OF is undefined for count > 1.
  // Preserve both wherever the architecture does not define their value.
  put(m.rm, bytes, value);
}

inline void Cpu::multiply_signed(unsigned destination, std::uint64_t a,
                                 std::uint64_t b, unsigned bytes) {
  bool overflow;
  if (bytes == 8) {
    const auto product = resolve_wide_product(a, b, true);
    overflow = product.high != (product.low & sign_bit(8) ? UINT64_MAX : 0);
    put_reg(destination, bytes, product.low);
  } else {
    const auto product = signed_value(a, bytes) * signed_value(b, bytes);
    const auto low = std::uint64_t(product);
    overflow = product != signed_value(low, bytes);
    put_reg(destination, bytes, low);
  }
  set_flag(CF, overflow); set_flag(OF, overflow);
}

inline void Cpu::group3_wide(unsigned operation, std::uint64_t operand) {
  const auto low = get_reg(EAX, 8), high = get_reg(EDX, 8);
  const auto sign = sign_bit(8);
  const bool is_signed = (operation & 1U) != 0;
  if (operation < 6) {
    const auto product = resolve_wide_product(low, operand, is_signed);
    const bool overflow = product.high != (is_signed && (product.low & sign) ? UINT64_MAX : 0);
    put_reg(EAX, 8, product.low); put_reg(EDX, 8, product.high);
    set_flag(CF, overflow); set_flag(OF, overflow);
    return;
  }
  if (!operand) fail("integer divide by zero", FaultCode::DivideError);
  const bool negative_dividend = is_signed && (high & sign);
  const bool negative_divisor = is_signed && (operand & sign);
  const bool negative_quotient = negative_dividend != negative_divisor;
  const wide_integer::DoubleWord dividend{high, low};
  const auto magnitude = negative_dividend ? wide_integer::negate(dividend) : dividend;
  const auto divisor = negative_divisor ? std::uint64_t{0} - operand : operand;
  if (magnitude.high >= divisor) fail("integer quotient overflow", FaultCode::DivideError);
  const auto result = wide_integer::divide(magnitude, divisor);
  if (is_signed && result.quotient > (negative_quotient ? sign : sign - 1))
    fail("signed integer quotient overflow", FaultCode::DivideError);
  put_reg(EAX, 8, negative_quotient ? std::uint64_t{0} - result.quotient : result.quotient);
  put_reg(EDX, 8, negative_dividend ? std::uint64_t{0} - result.remainder : result.remainder);
}

inline void Cpu::group3(const ModRM& m, unsigned bytes) {
  require_lock_destination(m.rm, m.group == 2 || m.group == 3);
  if (m.group == 2 || m.group == 3) {
    modify_operand(m.rm, bytes, [&](std::uint64_t old) {
      return m.group == 2 ? ~old : alu(5, 0, old, bytes);
    });
    return;
  }
  if (m.group == 0 || m.group == 1) {  // /1 is TEST on Intel processors too
    const auto value = arithmetic_immediate(bytes); // RIP base follows the complete instruction.
    (void)alu(4, get(m.rm, bytes), value, bytes); return;
  }
  const auto operand = get(m.rm, bytes);
  if (bytes == 8 && m.group >= 4) { group3_wide(m.group, operand); return; }
  const auto bits = bytes * 8U;
  const auto maximum = mask(bytes);
  switch (m.group) {
    case 4: case 5: {
      std::uint64_t product;
      bool overflow;
      if (m.group == 4) {
        product = std::uint64_t(get_reg(EAX, bytes)) * operand;
        overflow = (product >> bits) != 0;
      } else {
        const auto signed_product = signed_value(get_reg(EAX, bytes), bytes) * signed_value(operand, bytes);
        product = std::uint64_t(signed_product);
        overflow = signed_value(std::uint32_t(product) & maximum, bytes) != signed_product;
      }
      if (bytes == 1) set_reg16(EAX, std::uint16_t(product));
      else { put_reg(EAX, bytes, std::uint32_t(product)); put_reg(EDX, bytes, std::uint32_t(product >> bits)); }
      set_flag(CF, overflow); set_flag(OF, overflow); return;
    }
    case 6: case 7: {
      if (operand == 0) fail("integer divide by zero", FaultCode::DivideError);
      const std::uint64_t dividend = bytes == 1 ? reg16(EAX)
          : (std::uint64_t(get_reg(EDX, bytes)) << bits) | get_reg(EAX, bytes);
      std::uint32_t quotient, remainder;
      if (m.group == 6) {
        const auto q = dividend / operand;
        if (q > maximum) fail("integer quotient overflow", FaultCode::DivideError);
        quotient = std::uint32_t(q); remainder = std::uint32_t(dividend % operand);
      } else {
        std::int64_t signed_dividend;
        if (bytes == 1) signed_dividend = signed_value(std::uint32_t(dividend), 2);
        else if (bytes == 2) signed_dividend = signed_value(std::uint32_t(dividend), 4);
        else {
          // Avoid implementation-defined conversion of unsigned > INT64_MAX.
          signed_dividend = (dividend & (std::uint64_t{1} << 63))
              ? -1 - std::int64_t(~dividend) : std::int64_t(dividend);
        }
        const auto divisor = signed_value(operand, bytes);
        if (signed_dividend == std::numeric_limits<std::int64_t>::min() && divisor == -1)
          fail("signed integer quotient overflow", FaultCode::DivideError);
        const auto q = signed_dividend / divisor;
        const auto min_q = -(std::int64_t{1} << (bits - 1));
        const auto max_q = (std::int64_t{1} << (bits - 1)) - 1;
        if (q < min_q || q > max_q) fail("signed integer quotient overflow", FaultCode::DivideError);
        quotient = std::uint32_t(q); remainder = std::uint32_t(signed_dividend % divisor);
      }
      if (bytes == 1) { set_reg8(0, std::uint8_t(quotient)); set_reg8(4, std::uint8_t(remainder)); }
      else { put_reg(EAX, bytes, quotient); put_reg(EDX, bytes, remainder); }
      // All arithmetic status flags are undefined after DIV/IDIV: preserve.
      return;
    }
  }
}

inline bool Cpu::try_adx(unsigned subopcode) {
  if (subopcode != 0xf6) return false;
  const bool adcx = operand_override_ && !repeat_;
  const bool adox = !operand_override_ && repeat_ == 0xf3;
  if (!adcx && !adox) fail("invalid ADCX/ADOX prefix", FaultCode::InvalidInstruction);

  // 66 and F3 select different carry chains. Both use 32-bit operands
  // unless a long-mode REX.W selects 64 bits.
  const unsigned bytes = (rex_ & 8U) ? 8 : 4;
  const auto operands = modrm();
  const auto lhs = get_reg(operands.reg, bytes);
  const auto rhs = get(operands.rm, bytes);
  const auto carry_flag = adcx ? CF : OF;
  if (laplace_arithmetic()) {
    const auto word = mundo_x::laplace::resolve_word_carry<false>(lhs, rhs, flag(carry_flag), bytes * 8);
    put_reg(operands.reg, bytes, word.value);
    set_flag(carry_flag, word.carry);
    ++laplace_carry_words_;
    return true;
  }
  const auto sum = (lhs + rhs) & mask(bytes);
  const auto result = (sum + unsigned(flag(carry_flag))) & mask(bytes);
  put_reg(operands.reg, bytes, result);
  set_flag(carry_flag, sum < lhs || result < sum);
  return true;
}

#include "x86_sha.inc"
#include "x86_aes.inc"

inline void Cpu::extended() {
  const auto op = fetch8(); opcode_ = std::uint16_t(0x0f00U | op);
  const auto bytes = width();
  if (lock_prefix_) {
    switch (op) {
      case 0xab: case 0xb3: case 0xbb: case 0xba:
      case 0xb0: case 0xb1: case 0xc0: case 0xc1: case 0xc7:
        break;
      default: fail("LOCK prefix is invalid for this opcode", FaultCode::InvalidInstruction);
    }
  }
  if (try_sse3(op) || try_mmx(op)) return;
  if (op >= 0x40 && op <= 0x4f) {  // CMOVcc
    const auto m = modrm();
    const auto source = get(m.rm, bytes); // A false condition does not suppress source faults.
    if (condition(op & 15)) put_reg(m.reg, bytes, source);
    else if (bytes == 4 && (efer & 0x400U)) put_reg(m.reg, bytes, get_reg(m.reg, bytes));
    return;
  }
  if (op >= 0x80 && op <= 0x8f) {
    const auto displacement_width = is_long_mode() ? 4 : bytes;
    const auto disp = signed_value(immediate(displacement_width), displacement_width);
    if (condition(op & 15)) relative(disp, bytes);
    return;
  }
  if (op >= 0x90 && op <= 0x9f) { const auto m = modrm(); put(m.rm, 1, condition(op & 15) ? 1 : 0); return; }
  if (op >= 0xc8 && op <= 0xcf) {
    const unsigned r = (op & 7) + ((rex_ & 1) ? 8 : 0);
    // BSWAP r16 is undefined in the SDM; Intel processors write zero to the
    // 16-bit register and keep the rest of it.
    if (bytes == 2) { put_reg(r, 2, 0); return; }
    put_reg(r, bytes, reverse_bytes(get_reg(r, bytes), bytes));
    return;
  }
  if(op==0x58||op==0x59||op==0x5c||op==0x5e||
     op==0x51||op==0x5d||op==0x5f) {
    sse_float(op);return;
  }
  if(op==0x2a||op==0x2c||op==0x2d||op==0x2e||op==0x2f) {
    sse2_scalar_misc(op);return;
  }
  if((op==0x10||op==0x11)&&repeat_) { // MOVSS/MOVSD xmm/mem
    if(operand_override_)fail("conflicting scalar MOV prefixes",FaultCode::InvalidInstruction);
    require_sse_state();
    const auto m=modrm();require_xmm(m.reg);
    const unsigned n=repeat_==0xf3?4:8;
    if(op==0x10) {
      if(m.rm.is_register) {
        require_xmm(m.rm.index);
        packed_set(xmm[m.reg],0,n,packed_lane(xmm[m.rm.index],0,n));
      }else {
        const auto bits=get(m.rm,n);
        xmm[m.reg].fill(0);
        packed_set(xmm[m.reg],0,n,bits);
      }
    }else {
      const auto bits=packed_lane(xmm[m.reg],0,n);
      if(m.rm.is_register){require_xmm(m.rm.index);packed_set(xmm[m.rm.index],0,n,bits);}
      else put(m.rm,n,bits);
    }
    return;
  }
  switch (op) {
    case 0x38: {
      const auto subopcode = fetch8();
      if (try_adx(subopcode)) return;
      if (subopcode >= 0xc8 && subopcode <= 0xcd) {
        sha_extension(op, subopcode);
        return;
      }
      if (subopcode >= 0xdb && subopcode <= 0xdf) {
        aes_extension(op, subopcode);
        return;
      }
      if (try_ssse3(subopcode)) return;
      if (subopcode == 0x37) {
        sse42_compare_qwords();
        return;
      }
      if (try_sse41_0f38(subopcode)) return;
      if (subopcode != 0xf0 && subopcode != 0xf1)
        fail("0F 38 opcode is not implemented", FaultCode::UnsupportedOpcode);
      // F2 selects CRC32. The unprefixed map uses the same opcodes for MOVBE.
      if (repeat_ == 0xf3) fail("REP is invalid for MOVBE", FaultCode::InvalidInstruction);
      const auto operands = modrm();
      if (!repeat_) {
        require_memory(operands.rm);
        if (subopcode == 0xf0)
          put_reg(operands.reg, bytes, reverse_bytes(get(operands.rm, bytes), bytes));
        else
          put(operands.rm, bytes, reverse_bytes(get_reg(operands.reg, bytes), bytes));
        return;
      }
      const unsigned source_bytes = subopcode == 0xf0 ? 1 : bytes;
      auto source = get(operands.rm, source_bytes);
      auto crc = std::uint32_t(get_reg(operands.reg, 4));
      static constexpr auto table = [] {
        // Reflected Castagnoli polynomial. The accumulator has no initial or final XOR.
        std::array<std::uint32_t, 256> result{};
        for (unsigned byte = 0; byte < result.size(); ++byte) {
          std::uint32_t entry = byte;
          for (unsigned bit = 0; bit < 8; ++bit)
            entry = (entry >> 1) ^ ((entry & 1) ? 0x82f63b78U : 0);
          result[byte] = entry;
        }
        return result;
      }();
      for (unsigned i = 0; i < source_bytes; ++i) {
        crc = (crc >> 8) ^ table[(crc ^ source) & 0xffU];
        source >>= 8;
      }
      // Both destination forms zero the upper dword and preserve EFLAGS.
      put_reg(operands.reg, 4, crc);
      return;
    }
    case 0x3a: {
      const auto subopcode = fetch8();
      if (subopcode == 0x44) { // 66 PCLMULQDQ xmm, xmm/m128, imm8.
        if (!operand_override_ || repeat_)
          fail("PCLMULQDQ requires the 66 mandatory prefix", FaultCode::InvalidInstruction);
        const auto operands = modrm();
        const auto selector = fetch8();
        require_sse_state();
        require_xmm(operands.reg);
        const auto source = read_xmm_operand(operands.rm, true);
        auto& destination = xmm[operands.reg];
        // Multiply polynomials over GF(2). Only immediate bits 0 and 4 select lanes.
        auto multiplicand_low = packed_lane(destination, (selector & 1U) * 8, 8);
        auto multiplier = packed_lane(source, ((selector >> 4) & 1U) * 8, 8);
        std::uint64_t multiplicand_high = 0, product_low = 0, product_high = 0;
        for (; multiplier; multiplier >>= 1) {
          if (multiplier & 1U) {
            product_low ^= multiplicand_low;
            product_high ^= multiplicand_high;
          }
          multiplicand_high = (multiplicand_high << 1) | (multiplicand_low >> 63);
          multiplicand_low <<= 1;
        }
        packed_set(destination, 0, 8, product_low);
        packed_set(destination, 8, 8, product_high);
        return;
      }
      if (subopcode == 0xcc) {
        sha_extension(op, subopcode);
        return;
      }
      if (subopcode == 0xdf) {
        aes_extension(op, subopcode);
        return;
      }
      if (try_ssse3(subopcode, true)) return;
      if (subopcode >= 0x60 && subopcode <= 0x63) {
        sse42_compare_strings(subopcode);
        return;
      }
      if (try_sse41_0f3a(subopcode)) return;
      fail("0F 3A opcode is not implemented", FaultCode::UnsupportedOpcode);
    }
    case 0x5a: sse2_convert_precision();return;
    case 0x5b: sse2_convert_dword();return;
    case 0x52: case 0x53: sse_approximate(op);return;
    case 0xe6: // CVTDQ2PD, CVTPD2DQ, CVTTPD2DQ
      sse2_convert_packed();return;
    case 0x54: case 0x55: case 0x56: case 0x57: { // AND/ANDN/OR/XOR PS and PD
      if(repeat_)fail("invalid packed logical SSE prefix",FaultCode::InvalidInstruction);
      require_sse_state();
      const auto m=modrm();require_xmm(m.reg);
      const auto source=read_xmm_operand(m.rm,true);
      sse_logic_value(op,m.reg,source);
      return;
    }
    case 0x50: { // MOVMSKPS/MOVMSKPD r32, xmm
      if(repeat_)fail("invalid MOVMSK prefix",FaultCode::InvalidInstruction);
      require_sse_state();
      const auto m=modrm();
      if(!m.rm.is_register)fail("MOVMSK source must be XMM",FaultCode::InvalidInstruction);
      require_xmm(m.rm.index);
      const unsigned n=operand_override_?8:4;
      unsigned bits=0;
      for(unsigned i=0;i<16/n;++i)bits|=unsigned(xmm[m.rm.index][(i+1)*n-1]>>7)<<i;
      put_reg(m.reg,4,bits);
      return;
    }
    case 0xc2: { // CMPPS/CMPSS/CMPPD/CMPSD imm8
      sse_cmp_vector();
      return;
    }
    case 0xc6: { // SHUFPS/SHUFPD xmm, xmm/m128, imm8
      if(repeat_)fail("invalid SHUFPS/SHUFPD prefix",FaultCode::InvalidInstruction);
      require_sse_state();
      const auto m=modrm();require_xmm(m.reg);
      const auto order=unsigned(immediate(1));
      const auto src=read_xmm_operand(m.rm,true);
      const auto dst=xmm[m.reg];
      const unsigned n=operand_override_?8:4, bits=operand_override_?1:2;
      for(unsigned i=0;i<16/n;++i) {
        const auto lane=(order>>(bits*i))&((1U<<bits)-1);
        packed_set(xmm[m.reg],i*n,n,packed_lane(i*n<8?dst:src,lane*n,n));
      }
      return;
    }
    case 0x14: case 0x15: { // UNPCKL/UNPCKH PS and PD
      if(repeat_)fail("invalid UNPCK prefix",FaultCode::InvalidInstruction);
      require_sse_state();
      const auto m=modrm();require_xmm(m.reg);
      const auto dst=xmm[m.reg],src=read_xmm_operand(m.rm,true);
      const unsigned n=operand_override_?8:4,start=op==0x15?8:0;
      for(unsigned offset=0;offset<8;offset+=n) {
        packed_set(xmm[m.reg],2*offset,n,packed_lane(dst,start+offset,n));
        packed_set(xmm[m.reg],2*offset+n,n,packed_lane(src,start+offset,n));
      }
      return;
    }
    case 0x12: case 0x13: case 0x16: case 0x17: { // MOVL/MOVH PS and PD
      if(repeat_)fail("unsupported MOVL/MOVH prefix",FaultCode::UnsupportedOpcode);
      require_sse_state();
      const auto m=modrm();require_xmm(m.reg);
      const unsigned at=(op==0x16||op==0x17)?8U:0U;
      if(m.rm.is_register) {
        if(operand_override_||op==0x13||op==0x17)
          fail("MOVL/MOVH requires a memory operand",FaultCode::InvalidInstruction);
        require_xmm(m.rm.index);
        packed_set(xmm[m.reg],at,8,packed_lane(xmm[m.rm.index],8-at,8));
      }else if(op==0x12||op==0x16)
        packed_set(xmm[m.reg],at,8,get(m.rm,8));
      else put(m.rm,8,packed_lane(xmm[m.reg],at,8));
      return;
    }
    case 0xdb: case 0xdf: case 0xeb: // PAND/PANDN/POR
    case 0x60: case 0x61: case 0x62: case 0x6c: // PUNPCKL
    case 0x68: case 0x69: case 0x6a: case 0x6d: // PUNPCKH
    case 0x63: case 0x67: case 0x6b: // PACKSSWB, PACKUSWB, PACKSSDW
    case 0x74: case 0x75: case 0x76: // PCMPEQ
    case 0x64: case 0x65: case 0x66: // PCMPGT
    case 0xfc: case 0xfd: case 0xfe: case 0xd4: // PADD
    case 0xf8: case 0xf9: case 0xfa: case 0xfb: // PSUB
    case 0xd8: case 0xd9: case 0xdc: case 0xdd: // Unsigned saturating PSUB/PADD
    case 0xe8: case 0xe9: case 0xec: case 0xed: // Signed saturating PSUB/PADD
    case 0xd5: case 0xe4: case 0xe5: case 0xf4: case 0xf5: // Packed multiplication
    case 0xda: case 0xde: case 0xea: case 0xee: // PMIN/PMAX
    case 0xe0: case 0xe3: case 0xf6: // PAVG/PSADBW
    case 0xd1: case 0xd2: case 0xd3: // PSRL
    case 0xe1: case 0xe2: // PSRA
    case 0xf1: case 0xf2: case 0xf3: // PSLL
      sse_integer(op); return;
    case 0x71: case 0x72: case 0x73:
      sse_integer_shift_immediate(op);
      return;
    case 0x70: { // PSHUFD, PSHUFLW, PSHUFHW xmm, xmm/m128, imm8.
      if(operand_override_ == (repeat_ != 0))
        fail("packed integer shuffle requires 66, F2 or F3",FaultCode::UnsupportedOpcode);
      require_sse_state();
      const auto m=modrm();require_xmm(m.reg);
      // Consume the immediate BEFORE resolving RIP-relative memory operands.
      const auto order=unsigned(immediate(1));
      const auto source=read_xmm_operand(m.rm,true);
      const unsigned bytes=operand_override_?4U:2U;
      const unsigned start=repeat_==0xf3?8U:0U;
      auto result=source;
      for(unsigned lane=0;lane<4;++lane)
        packed_set(result,start+lane*bytes,bytes,
                   packed_lane(source,start+((order>>(lane*2))&3U)*bytes,bytes));
      xmm[m.reg]=result;
      return;
    }
    case 0xc4: case 0xc5: { // PINSRW / PEXTRW.
      if (!operand_override_ || repeat_)
        fail("PINSRW/PEXTRW XMM form requires 66", FaultCode::UnsupportedOpcode);
      require_sse_state();
      const auto m = modrm();
      const auto lane = unsigned(immediate(1)) & 7U;
      if (op == 0xc4) {
        require_xmm(m.reg);
        packed_set(xmm[m.reg], lane * 2, 2, get(m.rm, 2));
      } else {
        if (!m.rm.is_register)
          fail("PEXTRW source must be an XMM register", FaultCode::InvalidInstruction);
        require_xmm(m.rm.index);
        put_reg(m.reg, 4, packed_lane(xmm[m.rm.index], lane * 2, 2));
      }
      return;
    }
    case 0xe7: { // MOVNTDQ m128, xmm. Cached writes share the same RAM path.
      if (!operand_override_ || repeat_)
        fail("MOVNTDQ requires 66", FaultCode::UnsupportedOpcode);
      require_sse_state();
      const auto m = modrm();
      require_memory(m.rm);
      require_xmm(m.reg);
      write_xmm_operand(m.rm, xmm[m.reg], true);
      last_movntdq_end_ip_ = cursor_;
      return;
    }
    case 0xd7: { // PMOVMSKB r32, xmm
      if(!operand_override_||repeat_)
        fail("PMOVMSKB requires 66 prefix",FaultCode::UnsupportedOpcode);
      require_sse_state();
      const auto m=modrm();
      if(!m.rm.is_register)
        fail("PMOVMSKB source must be XMM register",FaultCode::InvalidInstruction);
      require_xmm(m.rm.index);
      put_reg(m.reg,4,packed_sign_mask(xmm[m.rm.index]));
      return;
    }
    case 0x6e: case 0x7e: { // 66 MOVD/MOVQ, F3 MOVQ xmm load
      if(!operand_override_&&!(op==0x7e&&repeat_==0xf3))
        fail("MOVD/MOVQ mandatory prefix missing",FaultCode::UnsupportedOpcode);
      if(operand_override_&&repeat_)
        fail("conflicting MOVD/MOVQ prefixes",FaultCode::InvalidInstruction);
      require_sse_state();
      const auto m=modrm();require_xmm(m.reg);
      const unsigned n=(is_long_mode()&&(rex_&8))||repeat_==0xf3?8U:4U;
      if(op==0x6e||(op==0x7e&&repeat_==0xf3)) {
        const auto value=(op==0x7e&&repeat_==0xf3&&m.rm.is_register)
          ?(require_xmm(m.rm.index),packed_lane(xmm[m.rm.index],0,8))
          :get(m.rm,n);
        xmm_from_word(m.reg,n,value);
      }else{
        put(m.rm,n,packed_lane(xmm[m.reg],0,n));
      }
      return;
    }
    case 0xd6: { // 66 MOVQ xmm/m64, xmm low64
      if(!operand_override_||repeat_)
        fail("MOVQ xmm store requires 66 prefix",FaultCode::UnsupportedOpcode);
      require_sse_state();
      const auto m=modrm();require_xmm(m.reg);
      const auto low=packed_lane(xmm[m.reg],0,8);
      if(m.rm.is_register) {
        require_xmm(m.rm.index);
        xmm[m.rm.index].fill(0);
        packed_set(xmm[m.rm.index],0,8,low);
      }else put(m.rm,8,low);
      return;
    }
    case 0x2b: { // MOVNTPS/MOVNTPD xmm to aligned memory
      if(repeat_)fail("invalid MOVNT prefix",FaultCode::InvalidInstruction);
      require_sse_state();
      const auto m=modrm();require_memory(m.rm);require_xmm(m.reg);
      write_xmm_operand(m.rm,xmm[m.reg],true);
      return;
    }
    case 0xc3: { // MOVNTI uses GPRs, without requiring OSFXSR/cleared TS.
      if(operand_override_||repeat_)
        fail("invalid MOVNTI prefix",FaultCode::InvalidInstruction);
      const auto m=modrm();require_memory(m.rm);
      const unsigned amount=is_long_mode()&&(rex_&8U)?8U:4U;
      put(m.rm,amount,get_reg(m.reg,amount));
      return;
    }
    case 0xf7: { // MASKMOVDQU xmm data, xmm mask, implicit DS:(R)DI.
      if(!operand_override_||repeat_)
        fail("MASKMOVDQU requires 66 prefix",FaultCode::UnsupportedOpcode);
      require_sse_state();
      const auto m=modrm();
      if(!m.rm.is_register)fail("MASKMOVDQU mask must be XMM",FaultCode::InvalidInstruction);
      require_xmm(m.reg);require_xmm(m.rm.index);
      masked_store(xmm[m.reg],xmm[m.rm.index],16);
      return;
    }
    case 0x10: case 0x11: case 0x28: case 0x29: { // MOVU/MOVA PS and PD
      if(repeat_)fail("invalid packed MOV prefix",FaultCode::InvalidInstruction);
      require_sse_state();
      const auto m=modrm();require_xmm(m.reg);
      const bool aligned=op==0x28||op==0x29;
      if(op==0x10||op==0x28)xmm[m.reg]=read_xmm_operand(m.rm,aligned);
      else write_xmm_operand(m.rm,xmm[m.reg],aligned);
      if(op==0x28 && decoded_.size()==3 && decoded_[2]==0xc4) last_xmm_copy_end_ip_=cursor_;
      return;
    }
    case 0x6f: case 0x7f: { // 66 MOVDQA / F3 MOVDQU
      if(!operand_override_&&repeat_!=0xf3)
        fail("SSE2 MOVDQA/MOVDQU requires 66/F3 prefix",FaultCode::UnsupportedOpcode);
      if(operand_override_&&repeat_)
        fail("conflicting SSE2 mandatory prefixes",FaultCode::InvalidInstruction);
      require_sse_state();
      const auto m=modrm();require_xmm(m.reg);
#if defined(MUNDO_X_PC_ETHER_NEXT)
      if (try_ether_next(m)) return;
#endif
      const bool aligned=operand_override_;
      if(op==0x6f)xmm[m.reg]=read_xmm_operand(m.rm,aligned);
      else write_xmm_operand(m.rm,xmm[m.reg],aligned);
      return;
    }
    case 0xef: { // 66 PXOR xmm, xmm/m128
      if(!operand_override_||repeat_)
        fail("PXOR xmm requires 66 prefix",FaultCode::UnsupportedOpcode);
      require_sse_state();
      const auto m=modrm();require_xmm(m.reg);
#if defined(MUNDO_X_PC_ETHER_NEXT)
      if (!quantum_x86_enabled_ && try_ether_next(m)) return;
#endif
      const auto rhs=read_xmm_operand(m.rm,true);
      if(quantum_x86_enabled_)xmm[m.reg]=packed_integer_result<16>(0xef,xmm[m.reg],rhs);
      else for(unsigned i=0;i<16;++i)xmm[m.reg][i]^=rhs[i];
      return;
    }
    case 0xae: { // FX state, MXCSR, fences and CLFLUSH
      if(operand_override_||repeat_)
        fail("unsupported 0F AE mandatory prefix",FaultCode::InvalidInstruction);
      const auto m=modrm();
      if(m.rm.is_register&&m.group>=5)
        return; // The single-vCPU memory bus executes accesses in order.
      if(!m.rm.is_register&&m.group==7) {
        const auto linear_address=segment_linear(m.rm.segment,operand_offset(m.rm),1,Access::Read);
        // CLFLUSH checks read permissions even though this CPU has no caches to flush.
        (void)translate(linear_address,Access::Read);
        return;
      }
      require_memory(m.rm);
      if(m.group==0||m.group==1){fxstate(m.rm,m.group==1);return;}
      if(m.group!=2&&m.group!=3)
        fail("0F AE operation not implemented",FaultCode::UnsupportedOpcode);
      require_sse_state();
      const auto address=segment_linear(m.rm.segment,operand_offset(m.rm),4,
                                       m.group==2?Access::Read:Access::Write);
      if(m.group==2){
        const auto candidate=std::uint32_t(read_linear(address,4));
        if(candidate&~kMxcsrMask)
          fail("LDMXCSR reserved bits",FaultCode::ProtectionFault);
        mxcsr=candidate;
      }else write_linear(address,4,mxcsr);
      return;
    }
    case 0x1f: { // Multi-byte NOP: 0F 1F /0, and /1-/7 are reserved NOPs on Intel processors.
      (void)modrm();
      return; // Decode the full operand without accessing its address.
    }
    case 0x19: case 0x1a: case 0x1b: case 0x1c: case 0x1d: case 0x1e:
      // Reserved/hint NOP space of the opcode map (0F 19-0F 1E: NOP Ev). On a processor
      // without MPX or CET these retire as NOPs and access no memory, ENDBR64
      // (F3 0F 1E FA) and ENDBR32 included, which every CET-built binary carries.
      (void)modrm();
      return;
    case 0x18: { // PREFETCHNTA/T0/T1/T2; /4-/7 and register forms are reserved NOPs.
      (void)modrm();
      return;
    }
    case 0x0d: { // AMD PREFETCH/PREFETCHW advisory hints.
      const auto m=modrm();
      require_memory(m.rm);
      // /1 is PREFETCHW; every other /r is a prefetch hint or a reserved NOP
      // on Intel processors. None of them faults or reads memory.
      // PREFETCHW is a non-faulting hint. Decode the effective address but
      // do NOT read or materialize any RAM, page tables, QSSD or MMIO.
      (void)operand_offset(m.rm);
      return;
    }
    case 0xa3: case 0xab: case 0xb3: case 0xbb: case 0xba: { // BT, BTS, BTR, BTC.
      auto m = modrm();
      const unsigned operation = op == 0xba ? m.group : 4U + ((op - 0xa3U) >> 3);
      if (operation < 4) fail("reserved bit-test encoding", FaultCode::InvalidInstruction);
      const auto index = op == 0xba ? immediate(1) : get_reg(m.reg, bytes);
      const unsigned bits = 8U * bytes, bit = unsigned(index & (bits - 1));
      require_lock_destination(m.rm, operation != 4);
      if (op != 0xba && !m.rm.is_register) {
        // Register indices name a signed bit position in a memory bit string.
        const auto element = (signed_value(index, bytes) - bit) / bits;
        m.rm.offset += std::uint64_t(element) * bytes;
      }
      const auto bit_mask = std::uint64_t{1} << bit;
      if (operation == 4) set_flag(CF, (get(m.rm, bytes) & bit_mask) != 0);
      else modify_operand(m.rm, bytes, [&](std::uint64_t old) {
        set_flag(CF, (old & bit_mask) != 0);
        if (operation == 5) return old | bit_mask;
        if (operation == 6) return old & ~bit_mask;
        return old ^ bit_mask;
      });
      return;
    }
    case 0xb8: { // F3 POPCNT r, r/m.
      if (repeat_ != 0xf3) fail("POPCNT requires the F3 prefix", FaultCode::InvalidInstruction);
      const auto m = modrm();
      const auto source = get(m.rm, bytes);
      unsigned count = 0;
      for (auto bits = source; bits != 0; bits &= bits - 1) ++count;
      put_reg(m.reg, bytes, count);
      eflags &= ~(CF | PF | AF | ZF | SF | OF);
      set_flag(ZF, source == 0);
      return;
    }
    case 0xbc: case 0xbd: { // BSF, BSR.
      // Without BMI1 or ABM, an F3 prefix also decodes as BSF or BSR.
      const auto m = modrm();
      auto source = get(m.rm, bytes);
      set_flag(ZF, source == 0);
      // The architecture leaves the zero-input destination undefined.
      if (source == 0) return;
      unsigned index = 0;
      if (op == 0xbc) {
        while ((source & 1) == 0) {
          source >>= 1;
          ++index;
        }
      } else {
        while (source > 1) {
          source >>= 1;
          ++index;
        }
      }
      put_reg(m.reg, bytes, index);
      return;
    }
    case 0xb0: case 0xb1: { // CMPXCHG r/m, reg.
      const auto m = modrm();
      const unsigned amount = op == 0xb0 ? 1 : bytes;
      require_lock_destination(m.rm);
      const auto accumulator = get_reg(EAX, amount);
      const auto source = get_reg(m.reg, amount);
      if (m.rm.is_register) {
        const auto old = get(m.rm, amount);
        (void)alu(7, accumulator, old, amount);
        if (flag(ZF)) put(m.rm, amount, source);
        else put_reg(EAX, amount, old);
      } else {
        modify_operand(m.rm, amount, [&](std::uint64_t old) {
          (void)alu(7, accumulator, old, amount);
          if (flag(ZF)) return source;
          put_reg(EAX, amount, old);
          return old;
        }, true); // A failed comparison still requires a write-capable operand.
      }
      return;
    }
    case 0xc0: case 0xc1: { // XADD r/m, reg.
      const auto m = modrm();
      const unsigned amount = op == 0xc0 ? 1 : bytes;
      require_lock_destination(m.rm);
      const auto source = get_reg(m.reg, amount);
      modify_operand(m.rm, amount, [&](std::uint64_t old) {
        put_reg(m.reg, amount, old);
        return alu(0, old, source, amount);
      });
      return;
    }
    case 0xc7: { // CMPXCHG8B / CMPXCHG16B, /1 memory only.
      const auto m=modrm();
      if(m.group!=1 || m.rm.is_register)
        fail("0F C7 requires /1 memory operand", FaultCode::InvalidInstruction);
      const bool large=is_long_mode() && (rex_&8);
      const unsigned amount=large?16U:8U;
      const auto address=segment_linear(m.rm.segment,operand_offset(m.rm),
                                        amount,Access::Write);
      if(large && (address&15U))
        fail("CMPXCHG16B requires 16-byte aligned address",
             FaultCode::ProtectionFault);
      const auto indices=atomic_ram(address,amount);
      const unsigned half=amount/2;
      const auto low=read_atomic_ram(indices,0,half);
      const auto high=read_atomic_ram(indices,half,half);
      const auto rax=get_reg(EAX,half);
      const auto rdx=get_reg(EDX,half);
      const bool equal=low==rax && high==rdx;
      if(equal) {
        write_atomic_ram(indices,0,half,get_reg(EBX,half));
        write_atomic_ram(indices,half,half,get_reg(ECX,half));
      }else{
        put_reg(EAX,half,low);
        put_reg(EDX,half,high);
      }
      set_flag(ZF,equal);
      return;
    }
    case 0x02: { // LAR: read a descriptor's access rights without loading it.
      if (is_real_mode() || flag(1U << 17))
        fail("LAR requires protected mode outside virtual-8086 mode", FaultCode::InvalidInstruction);
      const auto m = modrm();
      const auto selector = std::uint16_t(get(m.rm, 2));
      set_flag(ZF, false);
      if ((selector & 0xfffcU) == 0) return;
      const bool local = (selector & 4U) != 0;
      if (local && !ldtr.valid) return;
      const auto table_base = local ? ldtr.base : gdtr.base;
      const auto table_limit = local ? ldtr.limit : std::uint32_t(gdtr.limit);
      const auto offset = std::uint32_t(selector & 0xfff8U);
      if (offset + 7 > table_limit || table_base > UINT64_MAX - offset - 7) return;
      SupervisorAccess system(*this);
      const auto raw = read_linear(table_base + offset, 8);
      const unsigned access = (raw >> 40) & 0xffU;
      const unsigned type = access & 15U;
      const bool code_or_data = (access & 0x10U) != 0;
      const bool wide_system = !code_or_data && (efer & 0x400U);
      // LDT, TSS and call gates (and the 16-bit kinds outside IA-32e mode).
      if (!code_or_data && type != 2 && type != 9 && type != 11 && type != 12 &&
          (wide_system || (type != 1 && type != 3 && type != 4 && type != 5))) return;
      const bool conforming = code_or_data && (type & 0xcU) == 0xcU;
      const unsigned dpl = (access >> 5) & 3U;
      if (!conforming && dpl < std::max(cpl(), unsigned(selector & 3U))) return;
      if (wide_system) {
        if (offset + 15 > table_limit || table_base > UINT64_MAX - offset - 15) return;
        const auto high = read_linear(table_base + offset + 8, 8);
        if (high & (0x1fULL << 40)) return;
      }
      const auto rights = std::uint32_t(raw >> 32) & (bytes == 2 ? 0xff00U : 0x00f0ff00U);
      put_reg(m.reg, bytes, rights);
      set_flag(ZF, true);
      return;
    }
    case 0x03: { // LSL: inspect a segment limit without loading the segment.
      if (is_real_mode() || flag(1U << 17))
        fail("LSL requires protected mode outside virtual-8086 mode", FaultCode::InvalidInstruction);
      const auto m = modrm();
      const auto selector = std::uint16_t(get(m.rm, 2));
      set_flag(ZF, false);
      if ((selector & 0xfffcU) == 0) return;

      const bool local = (selector & 4U) != 0;
      if (local && !ldtr.valid) return;
      const auto table_base = local ? ldtr.base : gdtr.base;
      const auto table_limit = local ? ldtr.limit : std::uint32_t(gdtr.limit);
      const auto offset = std::uint32_t(selector & 0xfff8U);
      if (offset + 7 > table_limit || table_base > UINT64_MAX - offset - 7) return;

      SupervisorAccess system(*this);
      const auto raw = read_linear(table_base + offset, 8);
      const unsigned access = (raw >> 40) & 0xffU;
      const unsigned type = access & 15U;
      const bool code_or_data = (access & 0x10U) != 0;
      const bool wide_system = !code_or_data && (efer & 0x400U);
      if (!code_or_data && type != 2 && type != 9 && type != 11 &&
          (wide_system || (type != 1 && type != 3))) return;

      const auto segment = decode_descriptor(selector, raw);
      if (!(code_or_data && segment.conforming) &&
          segment.dpl < std::max(cpl(), unsigned(selector & 3U))) return;
      if (wide_system) {
        if (offset + 15 > table_limit || table_base > UINT64_MAX - offset - 15) return;
        const auto high = read_linear(table_base + offset + 8, 8);
        if (high & (0x1fULL << 40)) return;
      }
      put_reg(m.reg, bytes, segment.limit);
      set_flag(ZF, true);
      return;
    }
    case 0x00: { // Group 6: SLDT, STR, LLDT, LTR, VERR, VERW
      const auto m = modrm(); // Always decode ModRM before any unsupported fault.
      if (is_real_mode())
        fail("0F 00 group-6 requires protected mode", FaultCode::InvalidInstruction);
      if (m.group >= 6)
        fail("0F 00 group-6 reserved /6 or /7", FaultCode::InvalidInstruction);
      if (m.group <= 1) {
        // SLDT/STR write a 16-bit selector to memory; for register forms,
        // the operand-size attribute controls 16/32/64-bit zero-extension.
        const auto selector = m.group == 0 ? ldtr.selector : tr.selector;
        put(m.rm, m.rm.is_register ? bytes : 2, selector);
        return;
      }

      const auto selector = std::uint16_t(get(m.rm, 2));
      if (m.group >= 4) {
        // VERR/VERW never fault merely because a selector is invalid; only
        // invalid memory addressing of the *operand* may fault.
        bool permitted = false;
        if ((selector & 0xfffcu) != 0) {
          const bool local = (selector & 4u) != 0;
          const auto table_base = local ? ldtr.base : gdtr.base;
          const auto table_limit = local ? ldtr.limit : std::uint32_t(gdtr.limit);
          const auto offset = std::uint32_t(selector & 0xfff8u);
          if ((!local || ldtr.valid) &&
              offset <= table_limit && table_limit - offset >= 7u &&
              table_base <= UINT64_MAX - offset - 7u) {
            const auto descriptor_value = read_linear(table_base + offset, 8);
            const unsigned access = unsigned(descriptor_value >> 40) & 0xffu;
            const bool segment = (access & 0x10u) != 0;
            const bool present = (access & 0x80u) != 0;
            const bool code = (access & 8u) != 0;
            const bool conforming = code && (access & 4u);
            const bool accessible = ((access >> 5) & 3u) >= std::max<unsigned>(cpl(),selector & 3u);
            const bool privilege_ok = conforming || accessible;
            const bool read_ok = !code || (access & 2u);
            const bool write_ok = !code && (access & 2u);
            permitted = segment && present && privilege_ok &&
                        (m.group == 4 ? read_ok : write_ok);
          }
        }
        set_flag(ZF, permitted);
        return;
      }

      // LLDT/LTR require CPL0. The current CPU has no ring3 execution,
      // so the guard remains explicit rather than promising task switching.
      if (segments[CS] & 3u)
        fail("LLDT/LTR privileged instruction requires CPL0", FaultCode::ProtectionFault);
      if (m.group == 2 && (selector & 0xfffcu) == 0) {
        ldtr = {};  // Architectural null LLDT invalidates the descriptor cache.
        return;
      }
      if ((selector & 0xfffcu) == 0)
        fail("LTR null task selector", FaultCode::ProtectionFault);
      if (selector & 4u)
        fail("LLDT/LTR selector must reference global descriptor table",
             FaultCode::ProtectionFault);
      if (selector & 3u)
        fail("LLDT/LTR nonzero selector RPL not modeled in ring0",
             FaultCode::UnsupportedState);

      const auto offset = std::uint32_t(selector & 0xfff8u);
      if (offset > gdtr.limit || unsigned(gdtr.limit) - offset < 7u ||
          gdtr.base > UINT64_MAX - offset - 7u)
        fail("LLDT/LTR selector exceeds GDT limit", FaultCode::ProtectionFault);
      const auto descriptor_address = gdtr.base + offset;
      const auto raw = read_linear(descriptor_address, 8);
      const auto access = unsigned(raw >> 40) & 0xffu;
      const auto type = access & 0xfu;
      if (access & 0x10u)
        fail("LLDT/LTR requires a system descriptor, not code/data",
             FaultCode::ProtectionFault);
      if (!(access & 0x80u))
        fail("LLDT/LTR descriptor is not present", FaultCode::ProtectionFault);
      if (m.group == 2 && type != 2u)
        fail("LLDT requires an LDT descriptor (type 2)",
             FaultCode::ProtectionFault);
      if (m.group == 3 && type != 1u && type != 9u)
        fail("LTR requires an available TSS descriptor (type 1 or 9)",
             FaultCode::ProtectionFault);
      if (m.group == 3 && (efer & 0x400U) && type == 1u)
        fail("IA-32e LTR requires a 64-bit TSS descriptor", FaultCode::ProtectionFault);

      std::uint64_t base = ((raw >> 16) & 0xffffffu) |
                           ((raw >> 32) & 0xff000000u);
      std::uint64_t limit = (raw & 0xffffu) | ((raw >> 32) & 0xf0000u);
      if (raw & (std::uint64_t{1} << 55)) limit = (limit << 12) | 0xfffu;
      if (m.group == 3 && limit < (type == 1u ? 0x2bu : 0x67u))
        fail("TSS limit below architectural minimum", FaultCode::ProtectionFault);
      if (efer & 0x400u) {
        // In IA-32e, TSS and LDT descriptors occupy two GDT slots.
        if (offset > gdtr.limit || unsigned(gdtr.limit) - offset < 15u ||
            gdtr.base > UINT64_MAX - offset - 15u)
          fail("IA-32e system descriptor requires 16 GDT bytes",
               FaultCode::ProtectionFault);
        const auto upper = read_linear(descriptor_address + 8, 8);
        if (upper >> 32)
          fail("reserved upper half of 64-bit system descriptor set",
               FaultCode::ProtectionFault);
        base |= (upper & 0xffffffffu) << 32;
        if (!canonical(base))
          fail("noncanonical 64-bit system descriptor base",
               FaultCode::ProtectionFault);
      }
      if (limit > UINT32_MAX)
        fail("system descriptor limit outside representable size",
             FaultCode::ProtectionFault);
      const SystemRegister next{selector, base, std::uint32_t(limit), true, type == 1u};
      if (m.group == 2) {
        ldtr = next;
      } else {
        // LTR marks an AVAILABLE TSS busy without actually switching tasks.
        // GDT writes follow normal guest paging and transactional rollback.
        write_linear(descriptor_address + 5, 1, access | 2u);
        tr = next;
      }
      return;
    }
    case 0x01: {
      const auto m = modrm();
      if (m.group == 7) { // INVLPG m, SWAPGS, RDTSCP
        if (m.rm.is_register && (m.rm.index & 7U) == EAX) { // SWAPGS
          if (!is_long_mode()) fail("SWAPGS requires 64-bit mode", FaultCode::InvalidInstruction);
          if (cpl() != 0) fail("SWAPGS requires CPL0", FaultCode::ProtectionFault);
          std::swap(gs_base, system_call_msrs_.kernel_gs_base);
          cache_[GS].base = gs_base;
          return;
        }
        if (windows_x64_profile_ && m.rm.is_register && (m.rm.index & 7U) == ECX) {
          if ((cr4 & kCr4Tsd) && cpl() != 0)
            fail("CR4.TSD restricts RDTSCP to CPL0", FaultCode::ProtectionFault);
          const auto ticks = timestamp_counter();
          ++declared_use_.timestamp_reads;
          put_reg(EAX, 4, ticks);
          put_reg(EDX, 4, ticks >> 32);
          put_reg(ECX, 4, platform_msrs_.tsc_aux);
          return;
        }
        require_memory(m.rm);
        if (cpl() != 0) fail("INVLPG requires CPL0", FaultCode::ProtectionFault);
        // Drop cached translations conservatively. INVLPG never reads the
        // operand's memory, and a noncanonical 64-bit operand is a no-op.
        const auto base = m.rm.segment == FS ? fs_base : m.rm.segment == GS ? gs_base : 0;
        if (!is_long_mode() || canonical(base + operand_offset(m.rm)))
          memory.invalidate_page_tables();
        return;
      }
      if (m.group == 4) { put(m.rm, m.rm.is_register ? bytes : 2, cr0); return; }
      if (m.group == 6) {
        if (cpl() != 0) fail("LMSW requires CPL0", FaultCode::ProtectionFault);
        const auto value = get(m.rm, 2) & 15;
        write_cr0((cr0 & ~15U) | value | (cr0 & 1)); return;
      }
      if (m.group > 3) fail("system group-7 instruction not implemented", FaultCode::UnsupportedOpcode);
      if (cpl() != 0 && m.group >= 2)
        fail("LGDT/LIDT require CPL0", FaultCode::ProtectionFault);
      require_memory(m.rm);
      const unsigned base_bytes = is_long_mode() ? 8 : 4;
      const auto address = segment_linear(m.rm.segment, operand_offset(m.rm), base_bytes + 2,
                                           m.group < 2 ? Access::Write : Access::Read);
      auto& table = (m.group & 1U) ? idtr : gdtr;
      if (m.group < 2) {
        write_linear(address, 2, table.limit);
        write_linear(address + 2, base_bytes,
                     table.base & (is_long_mode() ? UINT64_MAX : op32_ ? 0xffffffffULL : 0x00ffffffULL));
      }
      else {
        const auto limit = std::uint16_t(read_linear(address, 2));
        const auto base = read_linear(address + 2, base_bytes) &
            (is_long_mode() ? UINT64_MAX : op32_ ? 0xffffffffULL : 0x00ffffffULL);
        if (is_long_mode() && !canonical(base)) fail("non-canonical descriptor-table base", FaultCode::ProtectionFault);
        table = {limit, base};
        if (m.group == 3) last_idt_load_ = IdtLoad{start_ip_, address, base, cr3, limit};
      }
      return;
    }
    case 0x06:
      if (cpl() != 0) fail("CLTS requires CPL0", FaultCode::ProtectionFault);
      cr0 &= ~8U; return;  // no floating-point execution is claimed.
    case 0x09: // WBINVD
      if (cpl() != 0) fail("WBINVD requires CPL0", FaultCode::ProtectionFault);
      // Guest stores reach shared RAM at each retired instruction. This
      // serializing instruction completes on the coherent emulated bus.
      ++wbinvd_retired;
      return;
    case 0x20: case 0x22: {
      // The MOD bits do not encode a memory operand for MOV CR. REX.R
      // selects the extended control register and REX.B selects a GPR.
      const auto encoded = fetch8();
      const auto control = unsigned((encoded >> 3) & 7U) + ((rex_ & 4) ? 8U : 0U);
      const auto general = unsigned(encoded & 7U) + ((rex_ & 1) ? 8U : 0U);
      if (control != 0 && control != 2 && control != 3 && control != 4 && control != 8)
        fail("reserved control register encoding", FaultCode::InvalidInstruction);
      if (cpl() != 0) fail("MOV CR requires CPL0", FaultCode::ProtectionFault);
      if (control == 8) {
        if (op == 0x20) put_reg(general, 8, apic_task_priority() >> 4);
        else {
          const auto value = get_reg(general, 8);
          if (value & ~std::uint64_t{15}) fail("reserved CR8 bits", FaultCode::ProtectionFault);
          set_apic_task_priority(std::uint8_t(value << 4));
        }
        return;
      }
      const unsigned n = is_long_mode() ? 8 : 4;
      if (op == 0x20) put_reg(general, n, control == 0 ? cr0 : control == 2 ? cr2 : control == 3 ? cr3 : cr4);
      else {
        const auto value = get_reg(general, n);
        if (control == 0) write_cr0(value);
        else if (control == 2) cr2 = value;
        else if (control == 3) write_cr3(value);
        else write_cr4(value);
      }
      return;
    }
    case 0x21: case 0x23: {
      const auto encoded = fetch8();
      auto debug = unsigned((encoded >> 3) & 7U);
      const auto general = unsigned(encoded & 7U) + ((rex_ & 1U) ? 8U : 0U);
      if (rex_ & 4U) fail("REX.R is invalid for MOV DR", FaultCode::InvalidInstruction);
      if (debug == 4 || debug == 5) {
        if (cr4 & 8U) fail("DR4/DR5 are reserved with CR4.DE set", FaultCode::InvalidInstruction);
        debug += 2;
      }
      if (cpl() != 0) fail("MOV DR requires CPL0", FaultCode::ProtectionFault);
      if (dr7_ & 0x2000U) {
        dr7_ &= ~0x2000U;
        dr6_ |= 0x2000U;
        fail("DR7.GD detected debug-register access", FaultCode::DebugException);
      }
      const auto width = is_long_mode() ? 8U : 4U;
      if (op == 0x21) {
        put_reg(general, width, debug < 4 ? debug_address_[debug] : debug == 6 ? dr6_ : dr7_);
      } else {
        const auto value = get_reg(general, width);
        if (debug < 4) debug_address_[debug] = value;
        else {
          if (value >> 32) fail("reserved upper MOV DR6/DR7 bits", FaultCode::ProtectionFault);
          if (debug == 6) dr6_ = std::uint32_t(value & 0xe00fU) | 0xffff0ff0U;
          else dr7_ = std::uint32_t(value & 0xffff23ffU) | 0x400U;
        }
      }
      return;
    }
    case 0x30:
      if (cpl() != 0) fail("WRMSR requires CPL0", FaultCode::ProtectionFault);
      write_msr(std::uint32_t(regs[ECX]), (std::uint64_t(std::uint32_t(regs[EDX])) << 32) | std::uint32_t(regs[EAX])); return;
    case 0x05: case 0x07: system_call(op == 0x07); return;
    case 0x32: {
      if (cpl() != 0) fail("RDMSR requires CPL0", FaultCode::ProtectionFault);
      const auto value = read_msr(std::uint32_t(regs[ECX]));
      put_reg(EAX, 4, value); put_reg(EDX, 4, value >> 32); return;
    }
    case 0x31: {
      if ((cr4 & kCr4Tsd) && cpl() != 0)
        fail("CR4.TSD restricts RDTSC to CPL0", FaultCode::ProtectionFault);
      const auto ticks = timestamp_counter();
      ++declared_use_.timestamp_reads;
      put_reg(EAX, 4, ticks); put_reg(EDX, 4, ticks >> 32);
      return;
    }
    case 0xa2: {  // CPUID: a truthful, deliberately conservative emulated CPU.
      const auto requested_leaf = std::uint32_t(regs[EAX]);
      const auto subleaf = std::uint32_t(regs[ECX]);
      std::uint32_t eax=0,ebx=0,ecx=0,edx=0;
      const auto logical = topology_.logical_processors();
      const auto max_basic = windows_x64_profile_ ? 0x1fU : (logical > 1 ? 0x0bU : 7U);
      constexpr std::uint32_t max_extended = 0x80000008U;
      constexpr std::uint32_t line_bytes = 64, cache_ways = 8, l1_sets = 64, l2_sets = 512;
      const bool software_leaf = requested_leaf >= 0x40000000U && requested_leaf <= 0x4fffffffU;
      const bool out_of_range = requested_leaf < 0x80000000U
          ? requested_leaf > max_basic : requested_leaf > max_extended;
      // The Intel-compatible profile aliases out-of-range inputs to its highest
      // basic leaf. The software range is reserved and has no interfaces here.
      const auto leaf = windows_x64_profile_ && out_of_range && !software_leaf ? max_basic : requested_leaf;
      const auto word=[](const char* text) {
        return std::uint32_t(std::uint8_t(text[0])) |
            (std::uint32_t(std::uint8_t(text[1])) << 8) |
            (std::uint32_t(std::uint8_t(text[2])) << 16) |
            (std::uint32_t(std::uint8_t(text[3])) << 24);
      };
      if (requested_leaf==0x4c505831U && laplace_request && laplace_mode_==LaplaceCycleMode::Act &&
          cpl()==3 && is_long_mode() && !supervisor_internal_ && (cr0 & 0x80000000U)) {
        lane_board();  // the stream service is shared: it answers under the control bus
        ++device_touches_;
        auto reply=laplace_request(*this,subleaf);
        eax=reply[0]; ebx=reply[1]; ecx=reply[2]; edx=reply[3];
      } else if(leaf==0) {
        eax=max_basic;
        const auto* vendor=cpuid_vendor();
        ebx=word(vendor);edx=word(vendor+4);ecx=word(vendor+8);
      }else if(leaf==1){
        eax=windows_x64_profile_ ? declared_.signature : 0x00000663U;
        ebx=(std::uint32_t(apic_id_) << 24) | (std::uint32_t(logical) << 16);
        // TSC, MSR, PAE, CX8, CMOV, MMX, FXSR, SSE and SSE2.
        edx=(1U<<4)|(1U<<5)|(1U<<6)|(1U<<8)|(1U<<15)|(1U<<23)|(1U<<24)|(1U<<25)|(1U<<26);
        if (windows_x64_profile_) {
          ebx |= (line_bytes / 8) << 8; // CLFLUSH line size in units of eight bytes.
          // x87, DE, PSE, MCE, MTRR, PGE, MCA, PAT and CLFLUSH.
          edx |= (1U<<0)|(1U<<2)|(1U<<3)|(1U<<7)|(1U<<12)|(1U<<13)|
                 (1U<<14)|(1U<<16)|(1U<<19);
        }
        if (local_apic_present() && apic_global_enabled()) edx |= 1U << 9;
        if (logical > 1) edx |= 1U << 28; // Logical processors share the package.
        ecx=(1U<<13); // CMPXCHG16B guest primitive
        if (tsc_deadline_available()) ecx |= 1U << 24;
        if (windows_x64_profile_) {
          ecx |= (1U << 0) | (1U << 9) | (1U << 20); // SSE3, SSSE3 and SSE4.2.
          if (sse41_declared_) ecx |= 1U << 19; // SSE4.1, declared on request.
          ecx |= (1U << 22) | (1U << 23); // MOVBE and POPCNT.
          ecx |= (1U << 1) | (1U << 25); // PCLMULQDQ and AES-NI.
        }

      }else if(windows_x64_profile_ && leaf==2) {
        // One descriptor response. 0xff directs the guest to deterministic cache leaf 4.
        eax = 0x0000ff01U;
      }else if(windows_x64_profile_ && leaf==4 && subleaf<3) {
        // Per-core virtual caches: 32 KiB L1 data, 32 KiB L1 instruction, 256 KiB unified L2.
        // Sibling threads share all three. The 64-byte line agrees with leaf 1 CLFLUSH.
        constexpr std::uint32_t type_and_level[] = {0x21, 0x22, 0x43};
        eax = type_and_level[subleaf] | (1U << 8) |
              ((topology_.threads_per_core - 1U) << 14) | ((topology_.cores - 1U) << 26);
        ebx = ((cache_ways - 1) << 22) | (line_bytes - 1); // One partition.
        ecx = (subleaf == 2 ? l2_sets : l1_sets) - 1;
      }else if((leaf==0x0bU && logical > 1) ||
               (windows_x64_profile_ && (leaf==0x0bU || leaf==0x1fU))) {
        // Both topology leaves describe the same single-package SMT/core hierarchy.
        // The ID is valid irrespective of whether the guest can enable x2APIC mode.
        edx=apic_id_;
        ecx=subleaf & 255U;
        if (subleaf < 2) {
          ebx = subleaf == 0 ? topology_.threads_per_core : logical;
          eax = CpuTopology::id_shift(ebx);
          ecx |= (subleaf + 1) << 8;
        }
      }else if(windows_x64_profile_ && leaf==6){
        ++declared_use_.power_leaf_queries;
        if (declared_.apic_timer_always_running) eax = 1U << 2; // ARAT.
      }else if(leaf==7 && subleaf==0){
        if (windows_x64_profile_) {
          ebx = (1U << 8) | (1U << 19) | (1U << 29); // BMI2, ADX, SHA.
          if (declared_.fast_strings) { ebx |= 1U << 9; edx |= 1U << 4; } // ERMS and FSRM.
          if (declared_.no_transient_leaks) edx |= 1U << 29; // IA32_ARCH_CAPABILITIES.
        }
      }else if(leaf==0x80000000U){
        eax=max_extended;
      }else if(leaf==0x80000001U){
        edx=(1U<<20)|(1U<<29); // NX and modeled IA-32e long mode
        if (windows_x64_profile_) {
          edx |= (1U << 11) | (1U << 26) | (1U << 27); // SYSCALL/SYSRET, 1-GiB pages and RDTSCP.
          if (platform_msrs_.misc_enable & kMiscXdDisable) edx &= ~(1U<<20);
        }
        ecx=(1U<<0)|(1U<<8); // tested LAHF/SAHF and non-faulting PREFETCHW
      }else if(windows_x64_profile_ && leaf>=0x80000002U && leaf<=0x80000004U){
        static constexpr char brand[48]="Mundo X Virtual x86-64";
        const auto* part=brand+16*(leaf-0x80000002U);
        eax=word(part);ebx=word(part+4);ecx=word(part+8);edx=word(part+12);
      }else if(windows_x64_profile_ && leaf==0x80000006U){
        constexpr auto l2_kib = line_bytes * cache_ways * l2_sets / 1024;
        ecx = (l2_kib << 16) | (6U << 12) | line_bytes; // 6 denotes eight-way L2.
      }else if(windows_x64_profile_ && leaf==0x80000007U){
        ++declared_use_.advanced_power_leaf_queries;
        if (declared_.invariant_timestamp) edx = 1U << 8; // Invariant TSC.
      }else if(leaf==0x80000008U){
        eax=physical_address_bits_|(48U<<8);
      }
      put_reg(EAX, 4, eax);put_reg(EBX, 4, ebx);
      put_reg(ECX, 4, ecx);put_reg(EDX, 4, edx);
      if (cpuid_trace_hook) {
        try {
          cpuid_trace_hook({apic_id_,cpl(),start_cs_,start_ip_,instructions + 1,
                            requested_leaf,subleaf,eax,ebx,ecx,edx});
        } catch (...) {
          // Observers cannot change CPUID results or fail the guest.
        }
      }
      return;
    }
    case 0xa0: push(segments[FS], stack_operand_width()); return;
    case 0xa1: load_segment(FS, std::uint16_t(pop(stack_operand_width()))); return;
    case 0xa4: case 0xa5: case 0xac: case 0xad: {
      const auto m = modrm();
      const unsigned count = (op & 1U) ? reg8(ECX) : fetch8();
      double_shift(m, bytes, count, (op & 8U) == 0); return;
    }
    case 0xa8: push(segments[GS], stack_operand_width()); return;
    case 0xa9: load_segment(GS, std::uint16_t(pop(stack_operand_width()))); return;
    case 0xaf: {
      const auto m = modrm(); multiply_signed(m.reg, get_reg(m.reg, bytes), get(m.rm, bytes), bytes); return;
    }
    case 0xb2: case 0xb4: case 0xb5: {
      const auto m = modrm(); require_memory(m.rm);
      const auto address = segment_linear(m.rm.segment, operand_offset(m.rm), bytes + 2, Access::Read);
      const auto value = read_linear(address, bytes);
      const auto segment = std::uint16_t(read_linear(address + bytes, 2));
      load_segment(op == 0xb2 ? SS : op == 0xb4 ? FS : GS, segment);
      put_reg(m.reg, bytes, value);
      return;
    }
    case 0xb6: case 0xb7: case 0xbe: case 0xbf: {
      const auto m = modrm(); const unsigned source_width = (op & 1U) ? 2 : 1;
      const auto value = get(m.rm, source_width);
      put_reg(m.reg, bytes, (op & 8U) ? std::uint64_t(signed_value(value, source_width)) : value); return;
    }
    case 0x0b: fail("UD2 invalid opcode", FaultCode::InvalidInstruction);
    case 0xb9: fail("UD1 invalid opcode", FaultCode::InvalidInstruction);
    case 0xff: fail("UD0 invalid opcode", FaultCode::InvalidInstruction);
    default: fail("two-byte opcode is not implemented", FaultCode::UnsupportedOpcode);
  }
}

#include "x86_bmi2.inc"

inline void Cpu::execute(std::uint8_t op) {
  if (lock_prefix_ && !(op <= 0x31 && (op & 7U) <= 1)) {
    switch (op) {
      case 0x0f: case 0x80: case 0x81: case 0x83: case 0x86: case 0x87:
      case 0xf6: case 0xf7: case 0xfe: case 0xff:
        break;
      default: fail("LOCK prefix is invalid for this opcode", FaultCode::InvalidInstruction);
    }
  }
  const unsigned bytes = width();
  const unsigned stack_bytes = stack_operand_width();
  const unsigned encoded_register = (op & 7U) + ((rex_ & 1) ? 8 : 0);
  if (is_long_mode()) {
    switch (op) {
      case 0x06: case 0x07: case 0x0e: case 0x16: case 0x17: case 0x1e: case 0x1f:
      case 0x60: case 0x61: case 0x9a: case 0xce: case 0xea:
        fail("instruction encoding is invalid in 64-bit mode", FaultCode::InvalidInstruction);
      default: break;
    }
  }
  if (op <= 0x3d && (op & 7U) <= 5) {
    const unsigned operation = op >> 3, form = op & 7U;
    const unsigned w = (op & 1U) ? bytes : 1;
    if (form >= 4) {
      const auto result = alu(operation, get_reg(EAX, w), arithmetic_immediate(w), w);
      if (operation != 7) put_reg(EAX, w, result);
    } else {
      const auto m = modrm();
      require_lock_destination(m.rm);
      if (form & 2U) {
        const auto result = alu(operation, get_reg(m.reg, w), get(m.rm, w), w);
        if (operation != 7) put_reg(m.reg, w, result);
      } else if (operation == 7) {
        (void)alu(operation, get(m.rm, w), get_reg(m.reg, w), w);
      } else {
        modify_operand(m.rm, w, [&](std::uint64_t old) {
          return alu(operation, old, get_reg(m.reg, w), w);
        });
      }
    }
    return;
  }
  if (op >= 0x40 && op <= 0x4f) {
    const bool old_cf = flag(CF);
    put_reg(op & 7, bytes, alu((op & 8) ? 5 : 0, get_reg(op & 7, bytes), 1, bytes));
    set_flag(CF, old_cf); return;
  }
  if (op >= 0x50 && op <= 0x57) { push(get_reg(encoded_register, stack_bytes), stack_bytes); return; }
  if (op >= 0x58 && op <= 0x5f) { const auto value = pop(stack_bytes); put_reg(encoded_register, stack_bytes, value); return; }
  if (op >= 0x70 && op <= 0x7f) {
    const auto disp = signed_value(immediate(1), 1);
    if (condition(op & 15)) relative(disp, bytes);
    return;
  }
  if (op >= 0x90 && op <= 0x97) {
    if (encoded_register == 0) return; // NOP/PAUSE preserves the entire RAX.
    const auto value = get_reg(EAX, bytes);
    put_reg(EAX, bytes, get_reg(encoded_register, bytes)); put_reg(encoded_register, bytes, value); return;
  }
  if (op >= 0xb0 && op <= 0xb7) { put_reg(encoded_register, 1, immediate(1)); return; }
  if (op >= 0xb8 && op <= 0xbf) { put_reg(encoded_register, bytes, immediate(bytes)); return; }
  if ((op >= 0xa4 && op <= 0xa7) || (op >= 0xaa && op <= 0xaf) || (op >= 0x6c && op <= 0x6f)) {
    string_operation(op); return;
  }
  switch (op) {
    case 0x06: push(segments[ES], bytes); return;
    case 0x07: load_segment(ES, std::uint16_t(pop(bytes))); return;
    case 0x0e: push(segments[CS], bytes); return;
    case 0x0f: extended(); return;
    case 0x16: push(segments[SS], bytes); return;
    case 0x17:
      load_segment(SS, std::uint16_t(pop(bytes)));
      interrupt_shadow_=true;
      stack_segment_shadow_ = true;
      return;
    case 0x1e: push(segments[DS], bytes); return;
    case 0x1f: load_segment(DS, std::uint16_t(pop(bytes))); return;
    case 0x60: {
      const auto old_sp = get_reg(ESP, bytes);
      for (unsigned r = 0; r < 8; ++r) push(r == ESP ? old_sp : get_reg(r, bytes), bytes);
      return;
    }
    case 0x61:
      for (int r = 7; r >= 0; --r) { const auto value = pop(bytes); if (r != ESP) put_reg(unsigned(r), bytes, value); }
      return;
    case 0x63: {
      if (!is_long_mode())
        fail("ARPL is not implemented", FaultCode::UnsupportedOpcode);
      const auto m = modrm();
      // Without REX.W the 64-bit MOVSXD forms copy a dword (zero-extended
      // like any dword write) or a word, as the native oracle shows.
      if (bytes != 8) { put_reg(m.reg, bytes, get(m.rm, bytes)); return; }
      put_reg(m.reg, 8, std::uint64_t(signed_value(get(m.rm, 4), 4))); return;
    }
    case 0x68: push(arithmetic_immediate(stack_bytes), stack_bytes); return;
    case 0x6a: push(std::uint64_t(signed_value(immediate(1), 1)), stack_bytes); return;
    case 0x69: case 0x6b: {
      const auto m = modrm();
      const auto value = op == 0x6b ? std::uint64_t(signed_value(immediate(1), 1)) : arithmetic_immediate(bytes);
      multiply_signed(m.reg, get(m.rm, bytes), value, bytes); return;
    }
    case 0x80: case 0x81: case 0x83: {
      const auto m = modrm(); const unsigned w = op == 0x80 ? 1 : bytes;
      const auto value = op == 0x83 ? std::uint64_t(signed_value(immediate(1), 1)) : arithmetic_immediate(w);
      require_lock_destination(m.rm, m.group != 7);
      if (m.group == 7) (void)alu(m.group, get(m.rm, w), value, w);
      else modify_operand(m.rm, w, [&](std::uint64_t old) { return alu(m.group, old, value, w); });
      return;
    }
    case 0x84: case 0x85: {
      const auto m = modrm(); const unsigned w = op == 0x84 ? 1 : bytes;
      (void)alu(4, get(m.rm, w), get_reg(m.reg, w), w); return;
    }
    case 0x86: case 0x87: {
      const auto m = modrm(); const unsigned w = op == 0x86 ? 1 : bytes;
      require_lock_destination(m.rm);
      const auto source = get_reg(m.reg, w);
      std::uint64_t old = 0;
      modify_operand(m.rm, w, [&](std::uint64_t value) { old = value; return source; }, true);
      put_reg(m.reg, w, old);
      return;
    }
    case 0x88: case 0x89: case 0x8a: case 0x8b: {
      const auto m = modrm(); const unsigned w = (op & 1U) ? bytes : 1;
      if (op & 2U) put_reg(m.reg, w, get(m.rm, w)); else put(m.rm, w, get_reg(m.reg, w));
      return;
    }
    case 0x8c: case 0x8e: {
      const auto m = modrm();
      if (m.group > GS || (op == 0x8e && m.group == CS))
        fail("invalid segment register encoding", FaultCode::InvalidInstruction);
      if (op == 0x8c) put(m.rm, m.rm.is_register ? bytes : 2, segments[m.group]);
      else {
        load_segment(m.group, std::uint16_t(get(m.rm, 2)));
        if(m.group==SS) {
          interrupt_shadow_ = true;
          stack_segment_shadow_ = true;
        }
      }
      return;
    }
    case 0x8d: { const auto m = modrm(); require_memory(m.rm); put_reg(m.reg, bytes, operand_offset(m.rm)); return; }
    case 0x8f: {
      auto m = modrm();
      if (m.group != 0) fail("reserved POP encoding", FaultCode::InvalidInstruction);
      const auto old_esp = regs[ESP]; const auto value = pop(stack_bytes);
      if (!m.rm.is_register && m.rm.uses_esp) m.rm.offset += regs[ESP] - old_esp;
      put(m.rm, stack_bytes, value); return;
    }
    case 0x90: return;  // NOP / F3 90 PAUSE (no timing guarantee).
    case 0x98:
      put_reg(EAX, bytes, std::uint64_t(signed_value(get_reg(EAX, bytes / 2), bytes / 2))); return;
    case 0x99: put_reg(EDX, bytes, (get_reg(EAX, bytes) & sign_bit(bytes)) ? mask(bytes) : 0); return;
    case 0x9b: { // FWAIT: x87 deferred unmasked exceptions.
      if((cr0&0x8U)&&(cr0&0x2U))
        fail("FWAIT with TS and MP",FaultCode::DeviceNotAvailable);
      require_no_pending_x87();
      return;
    }
    case 0x9a: {
      const auto target = immediate(bytes); const auto cs = std::uint16_t(immediate(2));
      push(segments[CS], bytes); push(cursor_ & mask(bytes), bytes); far_transfer(cs, target, bytes); return;
    }
    case 0x9c: push(eflags & ~0x30000U, stack_bytes); return;
    case 0x9d: { const auto value = pop(stack_bytes); restore_flags(std::uint32_t(value), stack_bytes); return; }
    case 0x9e:
      eflags = (eflags & ~0xd5U) | (reg8(4) & 0xd5U) | 2; return;
    case 0x9f: set_reg8(4, std::uint8_t((eflags & 0xd5U) | 2)); return;
    case 0xa0: case 0xa1: case 0xa2: case 0xa3: {
      const auto address = immediate(address_width()); const unsigned w = (op & 1U) ? bytes : 1;
      if (op & 2U) write_segment(data_segment(), address, w, get_reg(EAX, w));
      else put_reg(EAX, w, read_segment(data_segment(), address, w));
      return;
    }
    case 0xa8: case 0xa9: {
      const unsigned w = (op & 1U) ? bytes : 1; (void)alu(4, get_reg(EAX, w), arithmetic_immediate(w), w); return;
    }
    case 0xc0: case 0xc1: case 0xd0: case 0xd1: case 0xd2: case 0xd3: {
      const auto m = modrm(); const unsigned w = (op & 1U) ? bytes : 1;
      const unsigned count = op < 0xd0 ? immediate(1) : op < 0xd2 ? 1 : reg8(ECX);
      shift(m, w, count);
      if (w == 8 && m.group < 2 && m.rm.is_register && (op == 0xc1 || op == 0xd1) && (count & 63U))
        last_immediate_rotate_ip_ = start_ip_;
      if (w == 8 && m.group < 2 && m.rm.is_register && op == 0xd3)
        last_variable_rotate_ip_ = start_ip_;
      return;
    }
    case 0xc2: case 0xc3: {
      const auto adjustment = op == 0xc2 ? immediate(2) : 0;
      // 64-bit mode on this GenuineIntel CPU: 66h does not shrink near branches
      // (CALL, JMP, RET, Jcc); they stay 64-bit, as relative() already does.
      const unsigned n = is_long_mode() ? 8 : bytes;
      const auto target = pop(n); jump(target, n);
      put_reg(ESP, stack_address_width(), get_reg(ESP, stack_address_width()) + adjustment); return;
    }
    case 0xc4: case 0xc5: {
      const auto second = fetch8();
      // Outside 64-bit mode VEX is distinguished from LES/LDS by the
      // apparent ModRM register form, which those legacy opcodes forbid.
      if (is_long_mode() || (second & 0xc0U) == 0xc0U) {
        execute_bmi2(op, second);
        return;
      }
      const auto m = modrm(second); require_memory(m.rm);
      const auto address = segment_linear(m.rm.segment, operand_offset(m.rm), bytes + 2, Access::Read);
      const auto value = read_linear(address, bytes); const auto segment = std::uint16_t(read_linear(address + bytes, 2));
      load_segment(op == 0xc4 ? ES : DS, segment); put_reg(m.reg, bytes, value); return;
    }
    case 0xc6: case 0xc7: {
      const auto m = modrm();
      if (m.group != 0) fail("reserved MOV immediate encoding", FaultCode::InvalidInstruction);
      const unsigned w = (op & 1U) ? bytes : 1; put(m.rm, w, arithmetic_immediate(w)); return;
    }
    case 0xc8: {
      const auto allocation = std::uint16_t(immediate(2));
      const auto nesting = unsigned(immediate(1)) & 31U;
      enter_frame(allocation, nesting, stack_bytes); return;
    }
    case 0xc9:
      put_reg(ESP, stack_address_width(), get_reg(EBP, stack_address_width()));
      put_reg(EBP, stack_bytes, pop(stack_bytes)); return;
    case 0xca: case 0xcb: {
      const auto adjustment = op == 0xca ? std::uint16_t(immediate(2)) : std::uint16_t{0};
      far_return(bytes, adjustment); return;
    }
    case 0xcc: interrupt(3); return;
    case 0xf1: pending_icebp_ = true; return;  // INT1 (ICEBP): #DB once it retires, no gate DPL check.
    case 0xcd: { const auto vector = fetch8(); interrupt(vector); return; }
    case 0xce: if (flag(OF)) interrupt(4); return;
    case 0xcf: {
      // IRET unblocks NMI even if returning to the saved context faults.
      nmi_blocked_ = false;
      if (is_real_mode()) {
        const auto target = pop(bytes); const auto cs = std::uint16_t(pop(bytes)); const auto flags = pop(bytes);
        if (flags & 0x20000U) fail("IRET virtual-8086 transition is not implemented", FaultCode::UnsupportedState);
        far_transfer(cs, target, bytes); restore_flags(std::uint32_t(flags), bytes); return;
      }
      const bool long_return = is_long_mode();
      const auto n = bytes;
      if (eflags & 0x4000U) {
        if (efer & 0x400U) fail("IRET with NT set in IA-32e mode", FaultCode::ProtectionFault);
        fail("nested-task IRET is not implemented", FaultCode::UnsupportedState);
      }
      const auto original_cpl = cpl();
      const auto target = pop(n);
      const auto selector = std::uint16_t(pop(n));
      const auto flags = pop(n);
      if ((flags & 0x20000U) && !(efer & 0x400U) && original_cpl == 0)
        fail("IRET virtual-8086 transition is not implemented", FaultCode::UnsupportedState);
      const auto target_cpl = unsigned(selector & 3U);
      const auto selector_error = selector & 0xfffcU;
      if (target_cpl < original_cpl || (target_cpl != 0 && target_cpl != 3))
        fail("IRET cannot elevate privilege or return to an unmodeled ring",
             FaultCode::ProtectionFault, selector_error);
      const auto code_desc = descriptor_for_transfer(selector);
      const auto& code = code_desc.segment;
      if (!code.code || (code.conforming ? code.dpl > target_cpl : code.dpl != target_cpl))
        fail("IRET code selector DPL/RPL/type mismatch", FaultCode::ProtectionFault, selector_error);
      check_transfer_descriptor_present(code_desc);
      const bool outer = target_cpl > original_cpl;
      std::uint64_t saved_rsp = 0;
      std::uint16_t saved_ss = 0;
      SegmentCache saved_stack{};
      if (long_return || outer) {
        saved_rsp = pop(n);
        saved_ss = std::uint16_t(pop(n));
        if (saved_ss == 0 && long_return && target_cpl == 0 && code.long_code) {
          saved_stack = null_stack_cache(saved_ss);
        } else {
          if ((saved_ss & 3U) != target_cpl)
            fail("IRET SS selector RPL differs from return CPL", FaultCode::ProtectionFault, saved_ss & 0xfffcU);
          const auto stack_desc = descriptor_for_transfer(saved_ss, true);
          saved_stack = stack_desc.segment;
          if (saved_stack.code || !saved_stack.writable || saved_stack.dpl != target_cpl)
            fail("IRET stack selector DPL/type mismatch", FaultCode::ProtectionFault, saved_ss & 0xfffcU);
          check_transfer_descriptor_present(stack_desc);
          commit_transfer_descriptor(stack_desc);
        }
      }
      // The IRET instruction is still executing at its originating CPL.
      // Restore privileged IF/IOPL before switching the CS CPL to ring3.
      restore_flags(std::uint32_t(flags), n);
      if (n >= 4) {
        const auto extra_flags = original_cpl == 0 ? 0x190000U : 0x10000U;
        eflags = (eflags & ~extra_flags) | (std::uint32_t(flags) & extra_flags);
      }
      commit_transfer_descriptor(code_desc);
      segments[CS] = selector;
      cache_[CS] = code;
      if (long_return || outer) {
        segments[SS] = saved_ss;
        cache_[SS] = saved_stack;
        put_reg(ESP, n == 8 ? 8U : 4U, saved_rsp);
      }
      if (outer) invalidate_outer_data_segments(target_cpl);
      jump(target, n);
      return;
    }
    case 0xd8: case 0xd9: case 0xda: case 0xdb:
    case 0xdc: case 0xdd: case 0xde: case 0xdf:
      execute_x87(op);
      return;
    case 0xd7: {
      const auto address = (index(EBX) + reg8(EAX)) & mask(address_width());
      set_reg8(EAX, std::uint8_t(read_segment(data_segment(), address, 1))); return;
    }
    case 0xe0: case 0xe1: case 0xe2: case 0xe3: {
      const auto disp = signed_value(immediate(1), 1);
      bool take;
      if (op == 0xe3) take = index(ECX) == 0;
      else {
        put_index(ECX, index(ECX) - 1);
        take = index(ECX) != 0 && (op == 0xe2 || (op == 0xe1 ? flag(ZF) : !flag(ZF)));
      }
      if (take) relative(disp, bytes);
      return;
    }
    case 0xe4: case 0xe5: case 0xec: case 0xed: {
      const auto port = std::uint16_t(op < 0xec ? immediate(1) : reg16(EDX));
      const unsigned w = (op & 1U) ? (op32_ ? 4 : 2) : 1; put_reg(EAX, w, port_in(port, w)); return;
    }
    case 0xe6: case 0xe7: case 0xee: case 0xef: {
      const auto port = std::uint16_t(op < 0xee ? immediate(1) : reg16(EDX));
      const unsigned w = (op & 1U) ? (op32_ ? 4 : 2) : 1; port_out(port, w, get_reg(EAX, w)); return;
    }
    case 0xe8: {
      // 66 66 48 E8 is the x86-64 TLS general-dynamic call to __tls_get_addr:
      // 66h is ignored here (rel32, 64-bit return address).
      const unsigned n = is_long_mode() ? 4 : bytes, target_bytes = is_long_mode() ? 8 : bytes;
      const auto disp = signed_value(immediate(n), n);
      near_call(cursor_ + std::uint64_t(disp), target_bytes);
      return;
    }
    case 0xe9: { const unsigned n = is_long_mode() ? 4 : bytes; const auto disp = signed_value(immediate(n), n); relative(disp, bytes); return; }
    case 0xea: {
      const auto target = immediate(bytes); const auto cs = std::uint16_t(immediate(2));
      far_transfer(cs, target, bytes); return;
    }
    case 0xeb: { const auto disp = signed_value(immediate(1), 1); relative(disp, bytes); return; }
    case 0xf4:
      if (cpl() != 0) fail("HLT requires CPL0", FaultCode::ProtectionFault);
      halted = true; return;
    case 0xf5: set_flag(CF, !flag(CF)); return;
    case 0xf6: case 0xf7: { const auto m = modrm(); group3(m, (op & 1U) ? bytes : 1); return; }
    case 0xf8: set_flag(CF, false); return;
    case 0xf9: set_flag(CF, true); return;
    case 0xfa:
      if (cpl() > ((eflags >> 12) & 3U)) fail("CLI requires IOPL", FaultCode::ProtectionFault);
      set_flag(IF, false); return;
    case 0xfb:
      if (cpl() > ((eflags >> 12) & 3U)) fail("STI requires IOPL", FaultCode::ProtectionFault);
      interrupt_shadow_=!flag(IF);
      set_flag(IF, true); return;
    case 0xfc: set_flag(DF, false); return;
    case 0xfd: set_flag(DF, true); return;
    case 0xfe: case 0xff: {
      const auto m = modrm(); const unsigned w = op == 0xfe ? 1 : bytes;
      require_lock_destination(m.rm, m.group < 2);
      if (m.group < 2) {
        const bool old_cf = flag(CF);
        modify_operand(m.rm, w, [&](std::uint64_t old) { return alu(m.group == 0 ? 0 : 5, old, 1, w); });
        set_flag(CF, old_cf);
        return;
      }
      if (op == 0xfe || m.group == 7) fail("reserved group-4/group-5 encoding", FaultCode::InvalidInstruction);
      if (m.group == 6) { const auto value = get(m.rm, stack_bytes); push(value, stack_bytes); return; }
      if (m.group == 2 || m.group == 4) {
        // 66 48 FF 15 is that TLS call through the GOT (-fno-plt), as in the
        // musl build of OpenCode (Bun): 66h is ignored in 64-bit mode.
        const unsigned n = is_long_mode() ? 8 : bytes;
        const auto target = get(m.rm, n);
        if (m.group == 2) near_call(target, n);
        else jump(target, n);
        return;
      }
      indirect_far_branch(m.rm, bytes, m.group == 3);
      return;
    }
    default: fail("opcode is not implemented", FaultCode::UnsupportedOpcode);
  }
}

}  // namespace cosmic_pc
