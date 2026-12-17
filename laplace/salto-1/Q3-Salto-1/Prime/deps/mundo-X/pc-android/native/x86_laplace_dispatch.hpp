#pragma once
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include "x86_retirement_family.hpp"
#include "x86_laplace_governor.hpp"

namespace cosmic_pc {

// Per processor. Only the scheduler's current owner writes this table. Hints
// select which existing, guarded operation gets the next live grant first.
// They contain no guest data, executable code, register values or RAM pointers.
class LaplaceDispatch {
 public:
  enum Route : unsigned { Counter, Packed, Memory, Native, Registers, Count };
  enum Path : unsigned { Boot, Secondary, Lane, Paths };
  static constexpr unsigned bit(Route r) noexcept { return 1U << r; }
  struct Result { unsigned steps = 0; Route route = Count; unsigned attempted = 0; };
  struct Sample {
    std::uint64_t attempts = 0, hits = 0, steps = 0, samples = 0, ns = 0, measured_steps = 0, deferred = 0;
    void add(const Sample& o) noexcept {
      attempts += o.attempts; hits += o.hits; steps += o.steps; samples += o.samples;
      ns += o.ns; measured_steps += o.measured_steps; deferred += o.deferred;
    }
  };
  struct Scalar {
    std::uint64_t samples = 0, ns = 0, slow = 0;
  };
  static_assert(Paths == 3);
  LaplaceGovernor governor;
  struct Stats {
    LaplaceGovernor::Totals control;
    std::array<Scalar, retirement::size> scalar{};
    std::uint64_t early_laws = 0, projected_law_steps = 0, dual_limit_steps = 0, lane_fill_bytes = 0;
    std::uint64_t sized_rep_batches = 0, sized_rep_elements = 0;
    std::array<Sample, Count> routes{};
    std::array<std::uint64_t, Paths> decisions{}, retired{};
    std::uint64_t reranked = 0, trials = 0, fallback = 0, missed_handoffs = 0, avoided_handoffs = 0;
    std::uint64_t cached_declines = 0, secondary_copies = 0, extra_counters = 0;
    void add(const Stats& o) noexcept {
      control.add(o.control);
      early_laws += o.early_laws;
      projected_law_steps += o.projected_law_steps;
      dual_limit_steps += o.dual_limit_steps;
      lane_fill_bytes += o.lane_fill_bytes;
      sized_rep_batches += o.sized_rep_batches;
      sized_rep_elements += o.sized_rep_elements;
      for (unsigned i = 0; i < retirement::size; ++i) {
        scalar[i].samples += o.scalar[i].samples;
        scalar[i].ns += o.scalar[i].ns;
        scalar[i].slow += o.scalar[i].slow;
      }
      for (unsigned i = 0; i < Count; ++i) routes[i].add(o.routes[i]);
      for (unsigned i = 0; i < Paths; ++i) { decisions[i] += o.decisions[i]; retired[i] += o.retired[i]; }
      reranked += o.reranked; trials += o.trials; fallback += o.fallback;
      missed_handoffs += o.missed_handoffs; avoided_handoffs += o.avoided_handoffs;
      cached_declines += o.cached_declines; secondary_copies += o.secondary_copies;
      extra_counters += o.extra_counters;
    }
  } stats;

  // Take a whole number of elements and avoid stranding a single scalar
  // element at the end of a grant. No grant is carried across an interrupt.
  static unsigned lane_elements(unsigned available, unsigned width, std::size_t max_bytes) noexcept {
    if (!width) return 0;
    const auto fit = max_bytes / width;
    if (fit >= available) return available;
    if (fit < 2) return 0;
    return unsigned(fit - (available == fit + 1 && fit > 2));
  }

  // Vary the interval to avoid sampling the same instruction of a loop
  // forever. The clock runs only around one in about 512 scalar instructions.
  std::uint64_t start_scalar() noexcept {
    if (--countdown_) return 0;
    random_ = random_ * 1664525U + 1013904223U;
    countdown_ = 257 + (random_ >> 23);
    return now();
  }
  void scalar(unsigned family, std::uint64_t ns, std::uint64_t ip, std::uint64_t root,
              unsigned cs, std::uint64_t seq) noexcept {
    auto& s = stats.scalar[family];
    ++s.samples; s.ns += ns;
    // A preemption is a poor estimate of instruction cost. Bound its weight
    // and never use a long scheduler stall as a reason to promote a loop.
    if (average_ && ns > 2 * average_ && ns < 100000) {
      ++s.slow;
      slow_ = {ip, root, seq, cs, true};
    }
    const auto capped = std::min<std::uint64_t>(10000, ns);
    average_ = average_ ? (15 * average_ + capped + 8) / 16 : capped;
  }
  bool contains_slow(std::uint64_t start, std::uint64_t end, std::uint64_t root,
                     unsigned cs, std::uint64_t seq) const noexcept {
    return slow_.valid && seq - slow_.seq <= 1024 && slow_.root == root && slow_.cs == cs &&
           start <= slow_.ip && slow_.ip < end;
  }

  // Collisions can only change the order of attempts. A fresh decode or the
  // original code-version/permission guards are mandatory on every attempt.
  static std::uint64_t key(std::uint64_t ip, std::uint64_t root, unsigned cs, unsigned opcode,
                           unsigned span, Path path, unsigned grant) noexcept {
    const unsigned size = grant < 8 ? 0 : grant < 32 ? 1 : grant < 128 ? 2 : grant < 1024 ? 3 : 4;
    const auto identity = ip ^ (root * 0x9e3779b185ebca87ULL) ^ (std::uint64_t(cs) << 48) ^
                          (std::uint64_t(opcode) << 32) ^ (std::uint64_t(span) << 20) ^
                          (std::uint64_t(size + 8 * path) << 12);
    return identity * 0xd6e8feb86659fd93ULL;
  }

  // The first two successes and trials are timed, then one visit in 64. Probe another
  // eligible route on a later visit, never by replaying committed work.
  // A failed attempt consumes its slot but must have no guest effects.
  template<class Execute, class Now>
  Result run(std::uint64_t tag, Path path, unsigned mask, bool act, Execute execute, Now now) {
    Result result;
    ++stats.decisions[path];
    auto& s = sites_[tag >> 57];
    if (s.tag != tag) { s = {}; s.tag = tag; }
    const unsigned visit = ++s.visits;
    unsigned ready = mask;
    if (act) {
      for (unsigned bits = mask; bits; bits &= bits - 1) {
        const auto r = first(bits);
        auto& a = s.arm[r];
        if (a.wait) {
          --a.wait;
          ready &= ~bit(r);
          ++stats.routes[r].deferred;
        } else if ((r == Counter || r == Registers) &&
                   !governor.yield[path][r == Registers].allow(stats.control, a.samples != 0)) {
          ready &= ~bit(r);
          ++stats.routes[r].deferred;
        }
      }
    }
    bool trial = false;
    Route preferred = ready ? first(ready) : Count;
    if (act && (ready & (ready - 1U))) {
      const bool explore = (visit <= 8 && visit % 2 == 0) || (visit % 64 == 0);
      if (explore) {
        // Rotate exploration among the *available* alternatives.
        const unsigned choice = s.next++ % unsigned(__builtin_popcount(ready));
        unsigned b = ready;
        for (unsigned i = 0; i < choice; ++i) b &= b - 1;
        preferred = first(b);
        ++stats.trials;
        trial = true;
      } else {
        const auto previous = s.best;
        if (previous < Count && (ready & bit(previous))) preferred = previous;
        for (unsigned bits = ready; bits; bits &= bits - 1) {
          const auto r = first(bits);
          const auto& candidate = s.arm[r];
          const auto& incumbent = s.arm[preferred];
          // Do not displace an established path on a single lucky sample.
          if (candidate.samples >= 2 && (incumbent.samples == 0 ||
              std::uint64_t(candidate.cost) * 8 < std::uint64_t(incumbent.cost) * 7)) preferred = r;
        }
        if (s.arm[preferred].samples >= 2) s.best = preferred;
      }
      if (preferred != first(ready)) ++stats.reranked;
    }
    while (ready) {
      const auto r = preferred;
      ready &= ~bit(r);
      result.attempted |= bit(r);
      auto& a = s.arm[r];
      auto& record = stats.routes[r];
      ++record.attempts;
      // Cold paths used to read two clocks on every rejection. After
      // two misses take periodic samples; the first success reopens timing.
      const bool sample = trial || (a.samples < 2 && a.misses < 2) || (++a.tick & 63U) == 0;
      const auto start = sample ? now() : 0;
      const auto steps = unsigned(execute(r));
      if (act && (r == Counter || r == Registers))
        governor.yield[path][r == Registers].finish(stats.control, steps != 0);
      trial = false;
      if (sample) {
        const auto elapsed = now() - start;
        ++record.samples;
        record.ns += elapsed;
        record.measured_steps += steps;
        if (steps) {
          // ns / equivalent instruction. Limit the weight of scheduler stalls.
          auto cost = unsigned(std::min<std::uint64_t>(elapsed / steps + 1, 1000000));
          if (a.samples) {
            cost = std::clamp(cost, a.cost / 4, a.cost * 4);
            cost = (3 * a.cost + cost + 2) / 4;
          }
          a.cost = cost;
          if (a.samples < 2) ++a.samples;
        }
      }
      if (steps) {
        a.misses = a.wait = 0;
        ++record.hits;
        record.steps += steps;
        stats.retired[path] += steps;
        if (r == Counter && path != Boot) stats.extra_counters += steps;
        result.route = r; result.steps = steps;
        return result;
      }
      if (act) {
        if (a.misses < 7) ++a.misses;
        if (a.misses >= 2) {
          a.wait = (1U << (a.misses - 1)) - 1;
          a.samples = 0;
          if (s.best == r) s.best = Count;
        }
      }
      if (ready) preferred = first(ready);
    }
    ++stats.fallback;
    return result;
  }
  static std::uint64_t now() noexcept {
    using namespace std::chrono;
    return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
  }

  // Speculative handoffs are distinct from real LaneEscalation, IRQ and
  // device work. The latter always return to the bus. A declined operator
  // only costs its own site up to 15 visits before it is tried again.
  bool request_bus(std::uint64_t tag, std::uint64_t seq) noexcept {
    auto& h = handoffs_[tag >> 59];
    if (h.tag != tag) { h = {}; h.tag = tag; }
    if (h.wait) { --h.wait; ++stats.avoided_handoffs; return false; }
    pending_ = {tag, seq, true};
    return true;
  }
  void accept_pending() noexcept {
    if (pending_.valid) finish_bus(pending_.tag, pending_.seq, 0, true);
  }
  bool pending() const noexcept { return pending_.valid; }
  void finish_bus(std::uint64_t tag, std::uint64_t seq, unsigned grant, bool accepted) noexcept {
    if (!pending_.valid) return;
    const auto p = pending_;
    pending_.valid = false;
    if (p.tag != tag || p.seq != seq) return;
    auto& h = handoffs_[tag >> 59];
    if (accepted) { h.misses = h.wait = 0; return; }
    if (grant < 32) return;
    ++stats.missed_handoffs;
    if (h.misses < 6) ++h.misses;
    if (h.misses >= 3) h.wait = (1U << (h.misses - 2)) - 1;
  }
  void clear_hints() noexcept {
    governor.clear();
    slow_ = {}; average_ = 0; countdown_ = 257;
    sites_ = {}; handoffs_ = {}; pending_ = {}; rejected_ = {};
  }
  // Fast filter before the more expensive check of the cache, CR3, CPL
  // and code version. No instruction is ever executed from this filter.
  bool declined(std::uint64_t ip) const noexcept { return rejected_[ip & 255U] == (ip | 1U); }
  void note_decline(std::uint64_t ip) noexcept { rejected_[ip & 255U] = ip | 1U; }
  void forget_decline(std::uint64_t ip) noexcept { rejected_[ip & 255U] = 0; }

 private:
  static Route first(unsigned bits) noexcept { return Route(__builtin_ctz(bits)); }
  struct Slow { std::uint64_t ip = 0, root = 0, seq = 0; unsigned cs = 0; bool valid = false; } slow_;
  unsigned countdown_ = 257, random_ = 0x5cc11002U;
  std::uint64_t average_ = 0;
  struct Arm { unsigned cost = 0; std::uint8_t samples = 0, misses = 0, wait = 0, tick = 0; };
  struct Site {
    std::uint64_t tag = 0;
    unsigned visits = 0;
    std::uint8_t next = 0;
    Route best = Count;
    std::array<Arm,Count> arm{};
  };
  struct Handoff { std::uint64_t tag = 0; unsigned misses = 0, wait = 0; };
  struct Pending { std::uint64_t tag = 0, seq = 0; bool valid = false; } pending_;
  std::array<Site,128> sites_{};
  std::array<Handoff,32> handoffs_{};
  std::array<std::uint64_t,256> rejected_{};
};
}  // namespace cosmic_pc
