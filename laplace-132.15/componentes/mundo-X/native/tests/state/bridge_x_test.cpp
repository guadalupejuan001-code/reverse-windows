// Bridge X and the transformation contract: every event reaches exactly the
// dependents it touches, most urgent first, and nothing is published on a
// stale version.

#include "mundo_x/state/transformation.hpp"

#include <cstdio>
#include <cstdlib>
#include <random>
#include <set>

using namespace mundo_x::state;

namespace {

unsigned long checks = 0;
void require(bool condition, const char* what) {
  ++checks;
  if (condition) return;
  std::fprintf(stderr, "BRIDGE_X_FAIL %s\n", what);
  std::exit(1);
}

void inverse_index() {
  std::mt19937_64 rng(11);
  BridgeX bridge;
  struct Wanted { std::uint64_t authority, first, length; BridgeX::Id id; bool live; };
  std::vector<Wanted> wanted;
  std::set<BridgeX::Id> told;
  for (unsigned round = 0; round < 6000; ++round) {
    const auto authority = 1 + rng() % 3;
    const auto first = rng() % 5000, length = 1 + rng() % (rng() % 9 ? 60 : 3000);
    switch (rng() % 4) {
      case 0: case 1: {
        Wanted w{authority, first, length, 0, true};
        w.id = bridge.depend(authority, first, length, BridgeX::Coherence,
                             [&told, slot = wanted.size(), &wanted](const Event&) { told.insert(wanted[slot].id); });
        wanted.push_back(w);
        break;
      }
      case 2:
        if (!wanted.empty()) {
          auto& w = wanted[rng() % wanted.size()];
          if (w.live) { bridge.release(w.id); w.live = false; }
        }
        break;
      default: {
        told.clear();
        const auto delivered = bridge.emit({Component::Memory, Effect::Written, authority, round, first, length, round});
        std::set<BridgeX::Id> expected;
        for (const auto& w : wanted)
          if (w.live && w.authority == authority && w.first < first + length && first < w.first + w.length)
            expected.insert(w.id);
        require(told == expected && delivered == expected.size(), "an event reached the wrong dependents");
        require(bridge.dependents(authority, first, length) == expected.size(), "dependents count");
      }
    }
  }
  std::size_t live = 0;
  for (const auto& w : wanted) live += w.live;
  require(bridge.live_dependencies() == live, "released dependencies are forgotten");
  const auto stats = bridge.stats();
  require(stats.events && stats.untouched && stats.deliveries, "statistics are kept");
}

void urgency_and_reentry() {
  BridgeX bridge;
  std::vector<int> order;
  BridgeX::Id self = 0;
  bridge.depend(9, 0, 100, BridgeX::Background, [&](const Event&) { order.push_back(2); });
  bridge.depend(9, 0, 100, BridgeX::Unblocks, [&](const Event&) { order.push_back(0); });
  self = bridge.depend(9, 50, 10, BridgeX::Coherence, [&](const Event& event) {
    order.push_back(1);
    bridge.release(self);  // a consumer may stop depending while it is being told
    if (event.effect == Effect::Retiring)
      bridge.emit({Component::Memory, Effect::Assigned, 9, 2, 55, 1, event.instant});
  });
  bridge.emit({Component::Storage, Effect::Retiring, 9, 1, 40, 30, 7});
  require((order == std::vector<int>{0, 1, 0, 2, 2}), "most urgent first, and events emitted inside are delivered");
  order.clear();
  bridge.emit({Component::Storage, Effect::Completed, 9, 3, 55, 1, 8});
  require((order == std::vector<int>{0, 2}), "a released consumer is not told again");
  require(bridge.emit({Component::Storage, Effect::Written, 9, 4, 100, 5, 9}) == 0, "outside every interval");
  require(bridge.emit({Component::Storage, Effect::Written, 8, 4, 0, 50, 9}) == 0, "another state");
  require(bridge.stats().urgent_deliveries == 3, "urgent deliveries are counted");
}

void contract() {
  Authority mundo;
  std::uint64_t disk_serial = 5;
  int published = 0, notified = 0;
  const auto ram = mundo.new_authority();
  require(ram != mundo.new_authority(), "authorities are distinct");
  mundo.bridge().depend(ram, 4096, 4096, BridgeX::Coherence, [&](const Event& event) {
    require(event.effect == Effect::Assigned && event.instant == 77, "the consequence carries its instant");
    ++notified;
  });
  Transformation t;
  t.law = Law::StorageToMemory;
  t.inputs.push_back({1, 5, [&] { return disk_serial; }});
  t.writes.push_back({Component::Memory, ram, 0, 8192});
  t.instant = 77;
  t.cost = 16;
  t.canonical_cost = 8192;
  t.publish = [&] { ++published; return true; };
  require(mundo.resolve(t) == Outcome::Published && published == 1 && notified == 1, "published and propagated");
  disk_serial = 6;
  require(mundo.resolve(t) == Outcome::Stale && published == 1 && notified == 1, "a moved version publishes nothing");
  disk_serial = 5;
  t.valid = [] { return false; };
  require(mundo.resolve(t) == Outcome::Invalid && published == 1, "an invalid condition publishes nothing");
  t.valid = {};
  t.cost = 9000;
  require(mundo.resolve(t) == Outcome::Costlier && published == 1, "a rule dearer than its bytes takes the canonical route");
  t.cost = 16;
  t.publish = [] { return false; };
  require(mundo.resolve(t) == Outcome::Failed && notified == 1, "a failed publication tells nobody");
  const auto stats = mundo.stats(Law::StorageToMemory);
  require(stats.outcomes[static_cast<std::size_t>(Outcome::Published)] == 1 &&
          stats.outcomes[static_cast<std::size_t>(Outcome::Stale)] == 1 &&
          stats.outcomes[static_cast<std::size_t>(Outcome::Costlier)] == 1 &&
          stats.canonical_cost == 8192 && stats.cost == 16, "each law keeps its own account");
  require(mundo.stats(Law::Evolution).outcomes[0] == 0, "laws do not share accounts");
}

}  // namespace

int main() {
  inverse_index();
  urgency_and_reentry();
  contract();
  std::printf("BRIDGE_X_PASS checks=%lu\n", checks);
  return 0;
}
