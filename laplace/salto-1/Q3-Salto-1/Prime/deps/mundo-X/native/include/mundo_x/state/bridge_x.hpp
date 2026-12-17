#pragma once

// Bridge X: the causal fabric of Mundo X.
//
// Nothing scans the machine. Whoever changes a state emits one event at the
// origin of the change: which component, which state and version, which
// region, at which virtual instant and what kind of effect. Whoever depends
// on a region says so once; an inverse index of dependencies then hands each
// event only to the consumers whose regions it touches, most urgent first.
//
// Bridge X gathers and propagates. It never resolves a transformation.

#include <algorithm>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <vector>

namespace mundo_x::state {

enum class Component : std::uint8_t { Cpu, Memory, Storage, Graphics, Vram, Device, Time, Count };

// What happened to the region.
enum class Effect : std::uint8_t {
  Assigned,   // the region now is a rule (a relation changed; no bytes travelled)
  Written,    // bytes were stored in the region
  Retiring,   // the version is about to stop being available: dependents must stop citing it
  Completed,  // a device finished work the guest is waiting for
  Count
};

struct Event {
  Component component = Component::Memory;
  Effect effect = Effect::Written;
  std::uint64_t authority = 0;  // identity of the state (a RAM, a journal, a VRAM)
  std::uint64_t version = 0;    // its version after the change
  std::uint64_t first = 0, length = 0;
  std::uint64_t instant = 0;    // virtual time of the change
};

class BridgeX {
 public:
  using Consumer = std::function<void(const Event&)>;
  using Id = std::uint64_t;
  // Dependencies that unblock a waiting processor go before bookkeeping.
  enum Priority : std::uint8_t { Unblocks = 0, Coherence = 1, Background = 2 };

  struct Stats {
    std::uint64_t events = 0, deliveries = 0, untouched = 0;  // events nobody depended on
    std::uint64_t dependencies = 0, released = 0, largest_fanout = 0;
    std::uint64_t by_component[static_cast<std::size_t>(Component::Count)] = {};
    std::uint64_t by_effect[static_cast<std::size_t>(Effect::Count)] = {};
    std::uint64_t urgent_deliveries = 0;  // deliveries made at priority Unblocks
  };

  // "I depend on [first, first + length) of this state." The consumer is
  // called for every later event that touches the interval, until release().
  Id depend(std::uint64_t authority, std::uint64_t first, std::uint64_t length, Priority priority,
            Consumer consumer) {
    if (!length || !consumer) return 0;
    std::lock_guard<std::mutex> hold(mutex_);
    const auto id = ++next_;
    auto& index = index_[authority];
    index.by_first.emplace(first, Entry{id, first, length, priority, std::move(consumer)});
    index.longest = std::max(index.longest, length);
    where_[id] = {authority, first};
    ++stats_.dependencies;
    return id;
  }

  void release(Id id) {
    std::lock_guard<std::mutex> hold(mutex_);
    const auto found = where_.find(id);
    if (found == where_.end()) return;
    const auto [authority, first] = found->second;
    where_.erase(found);
    const auto state = index_.find(authority);
    if (state == index_.end()) return;
    auto& entries = state->second.by_first;
    for (auto [it, end] = entries.equal_range(first); it != end; ++it)
      if (it->second.id == id) { entries.erase(it); break; }
    if (entries.empty()) index_.erase(state);
    ++stats_.released;
  }

  // Deliver the event to the dependents it touches. Consumers run outside the
  // lock, so they may depend, release or emit themselves. Returns how many
  // consumers were told.
  std::size_t emit(const Event& event) {
    std::vector<Entry> touched;
    {
      std::lock_guard<std::mutex> hold(mutex_);
      ++stats_.events;
      ++stats_.by_component[static_cast<std::size_t>(event.component)];
      ++stats_.by_effect[static_cast<std::size_t>(event.effect)];
      const auto state = index_.find(event.authority);
      if (state != index_.end() && event.length) {
        const auto& index = state->second;
        // Only entries that start before the event ends and within the
        // longest registered length before it starts can intersect it.
        const auto reach = index.longest > event.first ? 0 : event.first - index.longest + 1;
        const auto end = event.first + event.length;
        for (auto it = index.by_first.lower_bound(reach); it != index.by_first.end() && it->first < end; ++it)
          if (it->second.first + it->second.length > event.first) touched.push_back(it->second);
      }
      if (touched.empty()) ++stats_.untouched;
      stats_.deliveries += touched.size();
      stats_.largest_fanout = std::max<std::uint64_t>(stats_.largest_fanout, touched.size());
      for (const auto& entry : touched) stats_.urgent_deliveries += entry.priority == Unblocks;
    }
    std::stable_sort(touched.begin(), touched.end(),
                     [](const Entry& a, const Entry& b) { return a.priority < b.priority; });
    for (const auto& entry : touched) entry.consumer(event);
    return touched.size();
  }

  // How many dependencies currently touch the interval, without telling them.
  std::size_t dependents(std::uint64_t authority, std::uint64_t first, std::uint64_t length) const {
    std::lock_guard<std::mutex> hold(mutex_);
    const auto state = index_.find(authority);
    if (state == index_.end() || !length) return 0;
    const auto& index = state->second;
    const auto reach = index.longest > first ? 0 : first - index.longest + 1;
    std::size_t count = 0;
    for (auto it = index.by_first.lower_bound(reach); it != index.by_first.end() && it->first < first + length; ++it)
      count += it->second.first + it->second.length > first;
    return count;
  }

  Stats stats() const {
    std::lock_guard<std::mutex> hold(mutex_);
    return stats_;
  }
  std::size_t live_dependencies() const {
    std::lock_guard<std::mutex> hold(mutex_);
    return where_.size();
  }

 private:
  struct Entry {
    Id id;
    std::uint64_t first, length;
    Priority priority;
    Consumer consumer;
  };
  struct Index {
    std::multimap<std::uint64_t, Entry> by_first;
    std::uint64_t longest = 0;
  };
  mutable std::mutex mutex_;
  std::map<std::uint64_t, Index> index_;
  std::map<Id, std::pair<std::uint64_t, std::uint64_t>> where_;
  Id next_ = 0;
  Stats stats_;
};

}  // namespace mundo_x::state
