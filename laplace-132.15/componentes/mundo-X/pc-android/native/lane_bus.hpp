#pragma once

// Carriles (lanes) of the virtual board.
//
// A real PC has no single lock for everything. Each core reads and writes RAM
// through its own caches; only devices, interrupts and changes to the memory
// map need coordination. This header gives the emulator the same split:
//
//  * RAM lane: a processor that is running "on its lane" does not hold the bus.
//    It may read and write RAM pages that are dense, privately owned and dirty
//    (see EtherStateRam::lane_read/lane_write). Any other access throws
//    LaneEscalation before it changes guest state; the instruction is rolled
//    back and repeated under the bus.
//  * Control bus (BusMutex): devices, interrupts, page materialization,
//    compaction, page-table and code watches. Taking it waits until no
//    processor is on its lane, so structural changes never race with a lane.
//
// Lanes poll BusMutex::held() between instructions and blocks and leave
// promptly, so the wait for the bus is short.

#include <atomic>
#include <cstdint>
#include <exception>
#include <mutex>
#include <thread>

namespace cosmic_pc {

// Thrown by a processor on its RAM lane when an access needs the control bus.
// Derives from std::exception so native-block callbacks (which catch
// std::exception and decline) fall back to the interpreter without effects.
struct LaneEscalation : std::exception {
  const char* what() const noexcept override { return "RAM lane needs the control bus"; }
};

// True while this host thread runs a processor on its RAM lane.
inline thread_local bool tls_ram_lane = false;
// Set when a noexcept memory operation could not run on the lane. The
// interpreter checks it after the instruction and escalates.
inline thread_local bool tls_lane_violation = false;
// Page (address + 1) whose representation stopped a lane write: the bus path
// may make it lane-writable once (MemoryFabric::promote_lane_page).
inline thread_local std::uint64_t tls_lane_miss = 0;

// Memory order on the lane. x86 guests expect TSO: loads are not reordered
// with loads, stores not with stores. ARM64 needs explicit ordering when two
// lanes run at once; x86 hosts already provide it.
inline void lane_before_store() noexcept {
#if defined(__aarch64__)
  std::atomic_thread_fence(std::memory_order_release);
#else
  std::atomic_signal_fence(std::memory_order_release);
#endif
}
inline void lane_after_load() noexcept {
#if defined(__aarch64__)
  std::atomic_thread_fence(std::memory_order_acquire);
#else
  std::atomic_signal_fence(std::memory_order_acquire);
#endif
}

// A pause hint for a spin loop: it delays the thread a little without
// leaving the core (ISB on ARM64, PAUSE on x86).
inline void cpu_relax() noexcept {
#if defined(__aarch64__)
  asm volatile("isb" ::: "memory");
#elif defined(__x86_64__) || defined(__i386__)
  __builtin_ia32_pause();
#endif
}

// Waits while busy() holds. A bus turn lasts microseconds: spin on the core
// first, and only then give the host core away. Each sched_yield is a system
// call; the profile on ARM64 showed a third of the time in them.
template <class Busy>
inline void lane_wait(Busy&& busy) noexcept {
  for (unsigned spins = 0; busy(); ++spins) {
    if (spins < 2048) cpu_relax();
    else std::this_thread::yield();
  }
}

class BusMutex {
 public:
  void lock() {
    mutex_.lock();
    held_.store(true, std::memory_order_seq_cst);
    wait_for_lanes();
  }
  bool try_lock() {
    if (!mutex_.try_lock()) return false;
    held_.store(true, std::memory_order_seq_cst);
    wait_for_lanes();
    return true;
  }
  void unlock() {
    held_.store(false, std::memory_order_release);
    mutex_.unlock();
  }

  // A processor enters its lane only while nobody holds the bus. Both sides
  // publish first and then look (seq_cst), so at least one sees the other.
  bool enter_lane() noexcept {
    lanes_.fetch_add(1, std::memory_order_seq_cst);
    if (held_.load(std::memory_order_seq_cst)) {
      lanes_.fetch_sub(1, std::memory_order_seq_cst);
      return false;
    }
    return true;
  }
  void leave_lane() noexcept { lanes_.fetch_sub(1, std::memory_order_seq_cst); }
  // Safepoint poll for processors on their lanes.
  bool held() const noexcept { return held_.load(std::memory_order_relaxed); }
  std::uint64_t lane_waits() const noexcept { return lane_waits_.load(std::memory_order_relaxed); }

 private:
  void wait_for_lanes() noexcept {
    if (lanes_.load(std::memory_order_seq_cst) == 0) return;
    lane_waits_.fetch_add(1, std::memory_order_relaxed);
    lane_wait([this] { return lanes_.load(std::memory_order_seq_cst) != 0; });
  }
  std::mutex mutex_;
  std::atomic<bool> held_{false};
  std::atomic<int> lanes_{0};
  std::atomic<std::uint64_t> lane_waits_{0};
};

// Marks this thread as running on its RAM lane for the scope's lifetime.
class RamLaneScope {
 public:
  RamLaneScope() noexcept : previous_(tls_ram_lane) {
    tls_ram_lane = true;
    tls_lane_violation = false;
    tls_lane_miss = 0;
  }
  ~RamLaneScope() {
    tls_ram_lane = previous_;
    tls_lane_violation = false;
  }
  RamLaneScope(const RamLaneScope&) = delete;
  RamLaneScope& operator=(const RamLaneScope&) = delete;

 private:
  bool previous_;
};

}  // namespace cosmic_pc
