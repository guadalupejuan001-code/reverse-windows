#pragma once

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <chrono>
#include <cstdint>
#include <deque>
#include <exception>
#include <mutex>
#include <new>
#include <system_error>
#include <thread>
#ifdef __ANDROID__
#include <pthread.h>
#include <unistd.h>
#include <vector>
#endif

namespace reverse_windows {

// The caller participates. A lane can execute several independent jobs.
// Nested work can fall back to the caller without dispatching a second pool.
class SmpWorkers {
 public:
  explicit SmpWorkers(unsigned maximum) : maximum_(std::max(1U, maximum)) {}
  ~SmpWorkers() { shutdown(); }

  unsigned size() const noexcept { return live_lanes_.load(std::memory_order_acquire); }

#ifdef __ANDROID__
  // The VM thread runs lane zero. Only include native lanes actually created.
  std::vector<int> android_thread_ids() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<int> ids{gettid()};
    for (auto& worker : workers_) {
      const int tid = pthread_gettid_np(worker.thread.native_handle());
      if (tid > 0) ids.push_back(tid);
    }
    return ids;
  }
#endif

  // Returns zero without executing the task when another dispatch owns the
  // pool or there is only enough capacity for serial work.
  template<class Callable>
  unsigned try_run(unsigned wanted, Callable&& task) {
    // The dispatch joins before returning, so every lane can borrow a stack
    // callable even when its captures would otherwise need a heap allocation.
    const auto invoke = [&task](unsigned lane, unsigned lanes) { task(lane, lanes); };
    return run(wanted, {&invoke, [](const void* callable, unsigned lane, unsigned lanes) {
      (*static_cast<const decltype(invoke)*>(callable))(lane, lanes);
    }});
  }

 private:
  struct Task {
    const void* callable;
    void (*invoke)(const void*, unsigned, unsigned);
  };

  unsigned run(unsigned wanted, const Task& task) {
    if (wanted < 2 || busy_.exchange(true, std::memory_order_acquire)) return 0;
    struct Release {
      std::atomic<bool>& busy;
      ~Release() { busy.store(false, std::memory_order_release); }
    } release{busy_};
    const auto count = prepare(wanted);
    if (count < 2) return 0;
    pending_.store(count - 1, std::memory_order_relaxed);
    joined_.state.store(Signal::Work, std::memory_order_relaxed);
    task_ = &task;
    participants_ = count;
    for (unsigned i = 1; i < count; ++i) workers_[i - 1].publish(Worker::Work);
    const auto began = Clock::now();
    auto error = execute(0, count, task);
    const auto window = handoff_window(count, began);
    // One completion for the whole set of lanes. The last one publishes
    // the union of all prior releases through the acq_rel countdown.
    joined_.until_change(Signal::Work, window);
    for (unsigned i = 1; i < count; ++i) {
      auto& worker = workers_[i - 1];
      if (worker.failure) {
        if (!error) error = worker.failure;
        worker.failure = {};
      }
    }
    task_ = nullptr;
    if (error) std::rethrow_exception(error);
    return count;
  }

  using Clock = std::chrono::steady_clock;
  // A short job can be succeeded immediately by another independent grant.
  // Allow for its peers reaching the rendezvous. A long job has no such
  // evidence and parks straight away. The first use of a slot always sleeps.
  static unsigned handoff_window(unsigned lanes, Clock::time_point began) noexcept {
    if (Clock::now() - began >= std::chrono::microseconds(64)) return 0;
    return std::clamp(320U * (lanes - 1U), 384U, 2048U);
  }

  // Each signal has one waiter. A worker waits for the owner to publish
  // Work. The owner waits for the last worker to publish completion.
  struct alignas(64) Signal {
    enum : unsigned { Idle = 0, Work = 1, Stop = 2, Parked = 4 };
    std::atomic<unsigned> state{Idle};
    std::mutex park;
    std::condition_variable event;

    void publish(unsigned next) {
      if (state.exchange(next, std::memory_order_acq_rel) & Parked) {
        // Pair with the transition into wait(). A waiter either observes
        // the exchange in its CAS or receives the notification under park.
        std::lock_guard<std::mutex> lock(park);
        event.notify_one();
      }
    }
    unsigned until_change(unsigned old, unsigned window) {
      const auto first = state.load(std::memory_order_acquire) & ~Parked;
      if (first != old) return first;
      // Brief handoff only. A long computation, an idle device or an
      // unselected lane blocks in the OS, never in an open polling loop.
      for (unsigned i = 0; i < window; ++i) {
        const auto s = state.load(std::memory_order_acquire) & ~Parked;
        if (s != old) return s;
#if defined(__aarch64__)
        __asm__ __volatile__("yield");
#elif defined(__x86_64__) || defined(__i386__)
        __builtin_ia32_pause();
#else
        break;
#endif
      }
      std::unique_lock<std::mutex> lock(park);
      auto expected = old;
      if (state.compare_exchange_strong(expected, old | Parked, std::memory_order_acq_rel)) {
        event.wait(lock, [&] {
          return (state.load(std::memory_order_acquire) & ~Parked) != old;
        });
      }
      return state.load(std::memory_order_acquire) & ~Parked;
    }
  };

  struct alignas(64) Worker : Signal {
    std::exception_ptr failure;
    std::thread thread;
  };

  unsigned prepare(unsigned wanted) {
    const auto total = std::min(wanted, maximum_);
    if (size() >= total) return total;
    std::lock_guard<std::mutex> lock(mutex_);
    try {
      while (size() < total) {
        const auto index = size();
        auto& lane = workers_.emplace_back();
        try {
          lane.thread = std::thread([this, slot = &lane, index] { run_worker(*slot, index); });
        } catch (...) {
          workers_.pop_back();
          throw;
        }
        live_lanes_.store(index + 1, std::memory_order_release);
      }
    } catch (const std::system_error&) {
      maximum_ = size();
    } catch (const std::bad_alloc&) {
      maximum_ = size();
    }
    return std::min(wanted, size());
  }

  static std::exception_ptr execute(unsigned index, unsigned count, const Task& task) noexcept {
    try {
      task.invoke(task.callable, index, count);
      return {};
    } catch (...) {
      return std::current_exception();
    }
  }
  void run_worker(Worker& lane, unsigned index) {
    unsigned window = 0;
    for (;;) {
      if (lane.until_change(Worker::Idle, window) == Worker::Stop) return;
      const auto began = Clock::now();
      lane.failure = execute(index, participants_, *task_);
      window = handoff_window(participants_, began);
      lane.state.store(Worker::Idle, std::memory_order_relaxed);
      if (pending_.fetch_sub(1, std::memory_order_acq_rel) == 1) joined_.publish(Signal::Idle);
    }
  }
  void shutdown() {
    for (auto& worker : workers_) worker.publish(Worker::Stop);
    for (auto& worker : workers_) worker.thread.join();
  }

  Signal joined_;
  alignas(64) std::atomic<unsigned> pending_{0};
  std::mutex mutex_;
  std::deque<Worker> workers_;
  const Task* task_ = nullptr;
  std::atomic<bool> busy_{false};
  std::atomic<unsigned> live_lanes_{1};
  unsigned maximum_, participants_ = 0;
};

} // namespace reverse_windows
