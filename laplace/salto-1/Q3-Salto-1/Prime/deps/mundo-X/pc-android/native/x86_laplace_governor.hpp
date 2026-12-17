#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

namespace cosmic_pc {

// Only deterministic, independent blocks of a verified codec are eligible.
// This is a host memo of pure outputs. No guest pointers are dereferenced here.
// The tag admits candidates. Only a byte-for-byte comparison authorizes reuse.
class LaplaceResults {
 public:
  using Bytes = std::vector<std::uint8_t>;
  static constexpr std::size_t capacity = 640U << 10;
  struct Key {
    std::uint64_t root, target;
    unsigned format;
    std::size_t size;
  };
  struct Probe { const Bytes* bytes = nullptr; bool admit = false; };
  Probe lookup(Key k, const Bytes& in) noexcept {
    if (!k.size || in.size() < 8 || k.size > capacity || in.size() > capacity - k.size) return {};
    // Eight boundary bytes suffice for admission. Collisions merely cost
    // extra comparisons. A new fingerprint does not retain the body.
    std::uint32_t first, last;
    std::memcpy(&first, in.data(), 4);
    std::memcpy(&last, in.data() + in.size() - 4, 4);
    const auto hint = (((std::uint64_t(first) << 32) | last) ^
                       (in.size() * 0x9e3779b185ebca87ULL) ^ k.size ^ k.format) | 1ULL;
    for (const auto& e : entries_)
      if (e.key.target == k.target && e.key.root == k.root && e.key.format == k.format &&
          e.key.size == k.size && e.in == in) return {&e.out, false};
    const bool seen = std::find(recent_.begin(), recent_.end(), hint) != recent_.end();
    recent_[cursor_++ % recent_.size()] = hint;
    return {nullptr, seen};
  }
  // Transfer the decoder's existing buffers only after its output commits.
  bool remember(Key k, Bytes&& in, Bytes&& out) noexcept {
    if (in.empty() || !k.size || out.size() != k.size ||
        out.capacity() > capacity || in.capacity() > capacity - out.capacity()) return false;
    const auto cost = in.capacity() + out.capacity();
    while (size_ == entries_.size() || used_ + cost > capacity) {
      auto& oldest = entries_[head_];
      used_ -= oldest.in.capacity() + oldest.out.capacity();
      oldest = {};
      head_ = (head_ + 1) % entries_.size();
      --size_;
    }
    entries_[(head_ + size_) % entries_.size()] = {k, std::move(in), std::move(out)};
    ++size_; used_ += cost;
    return true;
  }
  std::size_t allocated() const noexcept { return used_; }
  void clear() noexcept {
    entries_ = {}; recent_ = {}; size_ = head_ = used_ = cursor_ = 0;
  }

 private:
  struct Entry { Key key{}; Bytes in, out; };
  std::array<Entry, 32> entries_{};
  std::array<std::uint64_t, 64> recent_{};
  std::size_t size_ = 0, head_ = 0, used_ = 0, cursor_ = 0;
};

// Owned by the vCPU. Hints can change the order or the frequency of an
// optional attempt. Device completions and guest RAM pointers are never cached.
class LaplaceGovernor {
 public:
  LaplaceResults results;
  enum Work : unsigned { Rep, Scan, Shift, Zero, Copy, Stream, Affine, Checksum,
                         Sha, Mulx, CiRow, Projection, Counted, NativeBlock, Series, Works };
  inline static constexpr const char* names[Works] = {
      "rep","scan","shift","zero","copy","movntdq","affine","pe","sha256",
      "mulx_adx","ci_row","projection","counted","native_block","series"};
  struct Meter {
    std::uint64_t attempts = 0, hits = 0, steps = 0, deferred = 0;
    void add(const Meter& o) noexcept {
      attempts += o.attempts; hits += o.hits; steps += o.steps; deferred += o.deferred;
    }
  };
  struct Totals {
    std::array<Meter, Works> work{};
    std::uint64_t cold_skips = 0, probes = 0, recovered = 0, codec_priority = 0, codec_decodes = 0;
    std::uint64_t lane_retries = 0, lane_reentries = 0, bus_limits = 0, pressure = 0;
    std::uint64_t io_slices = 0, io_commands = 0, io_backlog = 0, io_limits = 0, io_stalls = 0;
    struct SeriesStats {
      std::uint64_t learned=0, compiled=0, reused=0, rechecked=0, guards=0;
      std::uint64_t products=0, adx=0, sha=0, vectors=0, other=0, reads=0, writes=0;
      std::array<std::uint64_t,3> paths{};
      std::array<std::uint64_t,2> rings{};
      std::uint64_t eligible_sites=0,predictions=0,deferred_once=0;
      std::uint64_t feedbacks=0,trained=0,recovered_delays=0,extended_steps=0;
      std::uint64_t fp_declines=0,folds=0,fold_steps=0;
      std::uint64_t fold_outputs=0,fold_xors=0;
      void add(const SeriesStats& s) noexcept {
        eligible_sites+=s.eligible_sites; predictions+=s.predictions;
        deferred_once+=s.deferred_once; feedbacks+=s.feedbacks; trained+=s.trained;
        recovered_delays+=s.recovered_delays; extended_steps+=s.extended_steps;
        fp_declines+=s.fp_declines; folds+=s.folds;
        fold_steps+=s.fold_steps; fold_outputs+=s.fold_outputs;
        fold_xors+=s.fold_xors;
        learned+=s.learned; compiled+=s.compiled; reused+=s.reused; rechecked+=s.rechecked;
        guards+=s.guards; products+=s.products; adx+=s.adx; sha+=s.sha; vectors+=s.vectors;
        other+=s.other; reads+=s.reads; writes+=s.writes;
        for(unsigned i=0;i<3;++i) paths[i]+=s.paths[i];
        for(unsigned i=0;i<2;++i) rings[i]+=s.rings[i];
      }
    } series;
    std::uint64_t simd_extra = 0;
    std::uint64_t reuse_hits = 0, reuse_bytes = 0, reuse_stores = 0;
    std::uint64_t windows = 0, overruns = 0, split_windows = 0, early_polls = 0;
    void add(const Totals& o) noexcept {
      series.add(o.series);
      for (unsigned i = 0; i < Works; ++i) work[i].add(o.work[i]);
      reuse_hits += o.reuse_hits; reuse_bytes += o.reuse_bytes; reuse_stores += o.reuse_stores;
      windows += o.windows; overruns += o.overruns;
      split_windows += o.split_windows; early_polls += o.early_polls;
      cold_skips += o.cold_skips; probes += o.probes; recovered += o.recovered;
      codec_priority += o.codec_priority; codec_decodes += o.codec_decodes;
      lane_retries += o.lane_retries; lane_reentries += o.lane_reentries;
      bus_limits += o.bus_limits; pressure += o.pressure;
      io_slices += o.io_slices; io_commands += o.io_commands; io_backlog += o.io_backlog;
      io_limits += o.io_limits; io_stalls += o.io_stalls; simd_extra += o.simd_extra;
    }
  };

  // Per-path history across sites. A site with
  // positive evidence always competes. Periodic probes reopen a cold class.
  struct Yield {
    unsigned misses = 0, tick = 0;
    bool allow(Totals& t, bool proven) noexcept {
      if (proven || misses < 64) return true;
      if ((++tick & 7U) == 0) { ++t.probes; return true; }
      ++t.cold_skips;
      return false;
    }
    void finish(Totals& t, bool hit) noexcept {
      if (hit) {
        if (misses == 64) ++t.recovered;
        misses = tick = 0;
      } else if (misses < 64) ++misses;
    }
  };
  std::array<std::array<Yield, 2>, 3> yield{};

  // Most operators have one admissible implementation. Never cool a real
  // string operation, a CI row, zeroing, a counter (can contain a CI row) or
  // the primary JIT. They have their own grant, refusal and invalidation rules.
  template<Work kind, class Fn>
  auto offer(Totals& t, std::uint64_t tag, std::uint64_t grant, Fn run) -> decltype(run()) {
    auto& m = t.work[kind];
    constexpr bool optional = kind != Rep && kind != Zero && kind != CiRow &&
                              kind != Counted && kind != NativeBlock;
    Slot* slot = nullptr;
    if constexpr (optional) {
      if (grant >= 32) {
        // A larger grant is fresh evidence even for a previously cold site.
        slot = &sites_[(tag >> 58) ^ kind];
        if (slot->tag != tag || slot->kind != kind || grant > slot->grant)
          *slot = {tag, grant, kind, 0, 0};
        if (slot->wait) { --slot->wait; ++m.deferred; return 0; }
      }
    }
    ++m.attempts;
    const auto steps = run();
    if (steps) { ++m.hits; m.steps += steps; }
    if constexpr (optional) {
      if (slot) {
        if (steps) slot->misses = slot->wait = 0;
        else {
          if (slot->misses < 6) ++slot->misses;
          if (slot->misses >= 3) slot->wait = (1U << (slot->misses - 2)) - 1;
        }
      }
    }
    return steps;
  }

  // Each successful lane has already dropped the lock when this is called.
  // Busy peers are an indirect signal. Shorten only ordinary turns after a
  // sustained run of useful lane work interrupted by requests for the bus.
  void lane_result(Totals& t, unsigned ran, bool gave_way) noexcept {
    if (gave_way && ran >= 16) {
      if (heat_ < 12) ++heat_;
      if (heat_ >= 8) ++t.pressure;
    } else if (heat_) --heat_;
  }
  unsigned bus_limit(Totals& t, unsigned offered) noexcept {
    if (heat_ < 8 || offered <= 32) return offered;
    heat_ -= 4;
    ++t.bus_limits;
    return std::max(32U, offered / 2);
  }

  // Called by the board coordinator only between grants. A full DMA queue
  // needs another service opportunity, never a larger command/byte quota.
  // A stalled queue can need guest CQ processing: remove the cap immediately.
  void io_result(Totals& t, unsigned commands, bool pending) noexcept {
    ++t.io_slices; t.io_commands += commands;
    if (pending) ++t.io_backlog;
    if (pending && !commands) ++t.io_stalls;
    backlog_ = pending && commands ? std::min(3U, backlog_ + 1) : 0;
  }
  unsigned io_limit(Totals& t, unsigned offered, unsigned cpus) const noexcept {
    if (!backlog_) return offered;
    const auto limit = std::max(1U, cpus) * (512U >> (backlog_ - 1));
    if (offered > limit) ++t.io_limits;
    return std::min(offered, limit);
  }
  // Wall-time feedback catches costs outside every known instruction or
  // device family. One extra checkpoint at most, with the SAME deadline.
  // A slow host call already in progress cannot be preempted here.
  void window_result(Totals& t, std::uint64_t target, std::uint64_t elapsed,
                     std::uint64_t retired) noexcept {
    ++t.windows;
    if (!retired || !target || !elapsed) { late_ = estimate_ = 0; return; }
    if (elapsed > target + target / 8) {
      ++t.overruns;
      if (late_ < 4) ++late_;
    } else if (late_) --late_;
    // Engine windows are at most 8 ms. Bound both factors independently.
    const auto rate = std::min<std::uint64_t>(retired, 0x7fffffff) *
                      std::min<std::uint64_t>({target, elapsed, 8000000}) / elapsed;
    estimate_ = unsigned(estimate_ ? (3ULL * estimate_ + rate) / 4 : rate);
  }
  unsigned window_limit(Totals& t, unsigned offered) const noexcept {
    if (late_ < 2 || !estimate_) return offered;
    const auto cap = std::max(1024U, estimate_ / 2);
    if (cap < offered) ++t.split_windows;
    return std::min(offered, cap);
  }
  void clear() noexcept {
    results.clear(); sites_ = {}; yield = {}; heat_ = backlog_ = late_ = estimate_ = 0;
  }

 private:
  struct Slot {
    std::uint64_t tag = 0, grant = 0;
    Work kind = Works;
    unsigned misses = 0, wait = 0;
  };
  std::array<Slot, 64> sites_{};
  unsigned heat_ = 0, backlog_ = 0, late_ = 0, estimate_ = 0;
};
}  // namespace cosmic_pc
