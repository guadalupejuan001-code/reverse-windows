// Laplace 11: the composer and its mathematics, with no processor in sight.
//
//  1. The original demon (mundo-X 3d29556): a universe of 16 cells under two
//     layers of controlled-NOT. Its 33 observed states, with and without the
//     intervention at tick 9, and a million generations from 0xA142 to
//     0x9104, come out of the same composer that resolves x86 loops.
//  2. InfiniteCore resolves the composed law itself: the million-generation
//     map as one reversible circuit on its own state. Result and cost are
//     compared with the direct product.
//  3. Composition is exact for laws of any shape: random laws with arithmetic,
//     bit operations, comparisons, memory reads and stores, composed and then
//     evaluated, against evaluating one after the other.
//  4. The solvers against plain counting on a small ring.
#include "mundo_x/infinite_core.hpp"
#include "mundo_x/laplace/algebra.hpp"
#include "mundo_x/laplace/law.hpp"
#include "mundo_x/laplace/plan.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace mundo_x::laplace;
std::uint64_t checks = 0;
void require(bool ok, const std::string& what) {
  ++checks;
  if (!ok) throw std::runtime_error(what);
}
struct Random {
  std::uint64_t state;
  std::uint64_t next() noexcept {
    state ^= state >> 12; state ^= state << 25; state ^= state >> 27;
    return state * 0x2545f4914f6cdd1dULL;
  }
  std::uint64_t below(std::uint64_t bound) noexcept { return next() % bound; }
};
double micros(std::chrono::steady_clock::time_point start) {
  return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count();
}

// ---- 1. The original demon ------------------------------------------------
constexpr unsigned kCells = 16, kTicks = 32, kEventTick = 9, kEventSite = 3;
constexpr std::uint64_t kInitial = 0xA142;
std::uint64_t oracle_step(std::uint64_t state) {
  for (unsigned i = 0; i < kCells; i += 2) if (state >> i & 1) state ^= 1ULL << ((i + 1) % kCells);
  for (unsigned i = 1; i < kCells; i += 2) if (state >> i & 1) state ^= 1ULL << ((i + 1) % kCells);
  return state;
}
constexpr Place kUniverse{Space::Register, 0, 64}, kClock{Space::Register, 1, 64};
// One layer as a law of its own: cells of one parity flip their right neighbour.
Law layer(bool odd) {
  Composer c;
  auto& g = c.graph();
  const auto cells = g.extract(c.value(kUniverse), 0, kCells);
  const auto controls = g.binary(Op::And, cells, g.constant(odd ? 0xAAAA : 0x5555, kCells));
  const auto targets = g.binary(Op::Rol, controls, g.constant(1, 8));
  c.assign(kUniverse, g.extend(Op::ZeroExtend, g.binary(Op::Xor, cells, targets), 64));
  return c.finish();
}
// A generation counter that ends the evolution: the horizon.
Law tick() {
  Composer c;
  auto& g = c.graph();
  const auto left = g.binary(Op::Sub, c.value(kClock), g.constant(1, 64));
  c.assign(kClock, left);
  c.branch(g.invert(g.compare(Op::Eq, left, g.constant(0, 64))));
  c.work(1);
  return c.finish();
}
// Resolve `generations` of the universe from `state` with the plan; the last one runs canonically.
std::uint64_t evolve(const Plan& plan, std::uint64_t state, std::uint64_t generations) {
  if (!generations) return state;
  std::array<std::uint64_t, 2> now{state, generations}, after = now;
  const auto rounds = plan.resolve(
      [&](Place place, std::uint64_t& value) { value = now[place.index]; return place.space == Space::Register && place.index < 2; },
      [&](Place place, std::uint64_t value) { after[place.index] = value; }, unsigned(generations), 2, nullptr, 1000000);
  if (!rounds) {  // too few generations to be worth a power: the canonical way
    for (std::uint64_t i = 0; i < generations; ++i) state = oracle_step(state);
    return state;
  }
  require(rounds == generations && after[1] == 1, "the horizon of the universe was not reached exactly");
  return oracle_step(after[0]);
}

void original_demon() {
  // The law of a generation is the composition of its two layers and the tick.
  const auto generation = compose(compose(layer(false), layer(true)), tick());
  const auto plan = Plan::compile(generation);
  require(plan.resolvable() && plan.bit_places() == 1 && plan.affine_places() == 1,
          "the universe must evolve by a binary law beside its clock");

  // The 33 observed states, without and with the intervention.
  for (const bool intervention : {false, true}) {
    std::uint64_t walked = kInitial;
    for (unsigned t = 0; t <= kTicks; ++t) {
      std::uint64_t resolved;
      if (!intervention || t < kEventTick) {
        resolved = evolve(plan, kInitial, t);
      } else {
        // The intervention is not predicted: evolution is resolved up to it,
        // it becomes part of the conditions, and evolution goes on from there.
        resolved = evolve(plan, evolve(plan, kInitial, kEventTick) ^ (1ULL << kEventSite), t - kEventTick);
      }
      require(resolved == walked, "tick " + std::to_string(t) + (intervention ? " with" : " without") +
                                      " the intervention differs from the original universe");
      walked = oracle_step(walked);
      if (intervention && t + 1 == kEventTick) walked ^= 1ULL << kEventSite;
    }
  }
  // A million generations.
  constexpr std::uint64_t million = 1000000;
  std::uint64_t walked = kInitial;
  const auto walk_start = std::chrono::steady_clock::now();
  for (std::uint64_t i = 0; i < million; ++i) walked = oracle_step(walked);
  const auto walk_us = micros(walk_start);
  const auto resolve_start = std::chrono::steady_clock::now();
  const auto resolved = evolve(plan, kInitial, million);
  const auto resolve_us = micros(resolve_start);
  require(walked == 0x9104 && resolved == 0x9104, "a million generations from 0xA142 must reach 0x9104");
  std::cout << "LAPLACE_ORIGINAL states=66 million_generations=0x" << std::hex << resolved << std::dec
            << " walked_us=" << walk_us << " composed_us=" << resolve_us << '\n';
}

// ---- 2. InfiniteCore resolves the composed law ----------------------------
void infinite_core() {
  using mundo_x::InfiniteCore;
  BitMap generation(kCells);
  for (unsigned i = 0; i < kCells; ++i) generation.image(i)[0] = oracle_step(1ULL << i);
  const auto address = [](unsigned cell) { return std::to_string(1000 + cell); };
  const auto read = [&](const InfiniteCore& core) {
    std::uint64_t state = 0;
    for (unsigned i = 0; i < kCells; ++i) {
      const auto p = core.probability_one(address(i));
      require(p == 0.0 || p == 1.0, "InfiniteCore left a cell undetermined");
      if (p == 1.0) state |= 1ULL << i;
    }
    return state;
  };
  const auto prepare = [&](InfiniteCore& core) {
    std::vector<InfiniteCore::Gate> gates;
    for (unsigned i = 0; i < kCells; ++i) if (kInitial >> i & 1) gates.push_back({'X', address(i), {}});
    core.apply(gates);
  };
  // The original way: every generation as its own gates, 32 ticks.
  {
    InfiniteCore core;
    prepare(core);
    std::uint64_t walked = kInitial;
    for (unsigned t = 0; t < kTicks; ++t) {
      std::vector<InfiniteCore::Gate> gates;
      for (unsigned i = 0; i < kCells; i += 2) gates.push_back({'C', address(i), address((i + 1) % kCells)});
      for (unsigned i = 1; i < kCells; i += 2) gates.push_back({'C', address(i), address((i + 1) % kCells)});
      core.apply(gates);
      walked = oracle_step(walked);
      require(read(core) == walked, "InfiniteCore and the universe differ at tick " + std::to_string(t + 1));
    }
  }
  // The composed way: the law of a million generations, then one circuit.
  constexpr std::uint64_t million = 1000000;
  const auto compose_start = std::chrono::steady_clock::now();
  const auto power = generation.power(million);
  const auto compose_us = micros(compose_start);
  std::uint64_t direct = 0;
  const std::uint64_t initial = kInitial;
  const auto direct_start = std::chrono::steady_clock::now();
  power.apply(&initial, &direct);
  const auto direct_us = micros(direct_start);
  const auto circuit = power.reversible_circuit();
  require(bool(circuit), "the law of the universe is reversible and must have a circuit");
  InfiniteCore core;
  prepare(core);
  std::vector<InfiniteCore::Gate> gates;
  for (const auto& gate : *circuit) {
    if (!gate.swap) { gates.push_back({'C', address(gate.first), address(gate.second)}); continue; }
    gates.push_back({'C', address(gate.first), address(gate.second)});
    gates.push_back({'C', address(gate.second), address(gate.first)});
    gates.push_back({'C', address(gate.first), address(gate.second)});
  }
  const auto core_start = std::chrono::steady_clock::now();
  core.apply(gates);
  const auto resolved = read(core);
  const auto core_us = micros(core_start);
  require(direct == 0x9104 && resolved == 0x9104, "InfiniteCore must reach 0x9104 through the composed law");
  const auto stats = core.stats();
  require(stats.active_qubits <= kCells, "InfiniteCore used more qubits than the universe has cells");
  std::cout << "LAPLACE_INFINITECORE million_generations=0x" << std::hex << resolved << std::dec << " gates="
            << gates.size() << " active_qubits=" << stats.active_qubits << " tableau_bytes=" << stats.tableau_bytes
            << " composing_the_law_us=" << compose_us << " infinitecore_us=" << core_us << " direct_product_us="
            << direct_us << '\n';
}

// ---- 3. Composition is exact for laws of any shape ------------------------
constexpr unsigned kPlaces = 5;
struct Universe {
  std::array<std::uint64_t, kPlaces> places{};
  std::map<std::uint64_t, std::uint8_t> memory;
  std::uint8_t byte(std::uint64_t address) const {
    const auto found = memory.find(address);
    return found != memory.end() ? found->second : std::uint8_t(address * 0x9d + (address >> 7));
  }
  bool operator==(const Universe& other) const {
    if (places != other.places) return false;
    for (const auto& [address, value] : memory) if (other.byte(address) != value) return false;
    for (const auto& [address, value] : other.memory) if (byte(address) != value) return false;
    return true;
  }
};
// What a law does to a universe, by the evaluator. Stores take effect in their order; a read sees those before it.
bool apply(const Law& law, Universe& universe, bool* taken = nullptr) {
  std::vector<std::uint64_t> value(law.graph.size());
  std::vector<char> ok(law.graph.size());
  std::size_t stored = 0;
  auto memory = universe.memory;
  const auto store_until = [&](std::size_t count) {
    for (; stored < count; ++stored) {
      const auto& item = law.stores[stored];
      for (unsigned b = 0; b < item.bits / 8U; ++b) memory[value[item.address] + b] = std::uint8_t(value[item.value] >> (8 * b));
    }
  };
  law.graph.evaluate(
      [&](Place place, std::uint64_t& out) { out = universe.places[place.index]; return true; },
      [&](std::uint64_t address, unsigned bits, std::uint32_t earlier, std::uint64_t& out) {
        store_until(earlier);
        out = 0;
        for (unsigned b = 0; b < bits / 8; ++b) {
          const auto found = memory.find(address + b);
          out |= std::uint64_t(found != memory.end() ? found->second : universe.byte(address + b)) << (8 * b);
        }
        return true;
      },
      value.data(), reinterpret_cast<bool*>(ok.data()));
  store_until(law.stores.size());
  for (const auto& item : law.assigns) {
    if (!ok[item.value]) return false;
    universe.places[item.place.index] = value[item.value];
  }
  universe.memory = std::move(memory);
  if (taken && law.taken != kNone) *taken = value[law.taken] != 0;
  return true;
}
Law random_law(Random& random) {
  Composer c(Graph::Budget{4096, 200});
  auto& g = c.graph();
  const auto place = [&] { return Place{Space::Register, std::uint16_t(random.below(kPlaces)), 64}; };
  const auto narrow = [&](Ref value) {
    static constexpr unsigned widths[]{8, 16, 32, 64};
    return g.extract(value, 0, widths[random.below(4)]);
  };
  const unsigned operations = 1 + unsigned(random.below(7));
  for (unsigned i = 0; i < operations; ++i) {
    auto a = narrow(c.value(place()));
    const unsigned bits = g.bits(a);
    auto b = random.below(3) ? g.extract(c.value(place()), 0, bits) : g.constant(random.next(), bits);
    Ref result;
    switch (random.below(16)) {
      case 0: result = g.binary(Op::Add, a, b); break;
      case 1: result = g.binary(Op::Sub, a, b); break;
      case 2: result = g.binary(Op::Mul, a, b); break;
      case 3: result = g.binary(Op::And, a, b); break;
      case 4: result = g.binary(Op::Or, a, b); break;
      case 5: result = g.binary(Op::Xor, a, b); break;
      case 6: result = g.invert(a); break;
      case 7: result = g.binary(Op::Shl, a, g.constant(random.below(bits + 3), 8)); break;
      case 8: result = g.binary(Op::Shr, a, g.extract(b, 0, 8)); break;
      case 9: result = g.binary(Op::Sar, a, g.constant(random.below(bits + 3), 8)); break;
      case 10: result = g.binary(random.below(2) ? Op::Rol : Op::Ror, a, g.extract(b, 0, 8)); break;
      case 11: result = g.select(g.compare(random.below(2) ? Op::Ult : Op::Slt, a, b), a, b); break;
      case 12: result = g.extend(Op::SignExtend, g.extract(a, 0, 8), bits); break;
      case 13: {  // a read of memory at an address made of the places
        const auto address = g.binary(Op::And, c.value(place()), g.constant(0x3f8, 64));
        result = g.extract(g.extend(Op::ZeroExtend, c.load(address, bits), 64), 0, bits);
        break;
      }
      case 14: {  // a store
        const auto address = g.binary(Op::And, c.value(place()), g.constant(0x3f8, 64));
        c.store(address, a, bits);
        result = a;
        break;
      }
      default: result = g.compare(Op::Eq, a, b); result = g.extend(Op::ZeroExtend, result, bits); break;
    }
    const auto target = place();
    const auto old = c.value(target);
    c.assign(target, bits == 64 ? result : random.below(2) ? g.extend(Op::ZeroExtend, result, 64)
                                                           : g.concat(g.extract(old, bits, 64 - bits), result));
  }
  c.work(operations);
  return c.finish();
}
void composition_is_exact() {
  Random random{0xC0FFEE1234ULL};
  unsigned compared = 0, with_memory = 0;
  for (unsigned i = 0; i < 20000; ++i) {
    const auto first = random_law(random), second = random_law(random), third = random_law(random);
    const auto both = compose(compose(first, second, Graph::Budget{8192, 400}), third, Graph::Budget{8192, 400});
    if (!both.complete) continue;
    require(both.steps == first.steps + second.steps + third.steps, "composition lost guest work");
    Universe start;
    for (auto& value : start.places) value = random.below(4) ? random.next() : random.below(1024);
    auto composed = start, sequential = start;
    require(apply(both, composed), "a composed law could not be evaluated");
    require(apply(first, sequential) && apply(second, sequential) && apply(third, sequential),
            "an elementary law could not be evaluated");
    require(composed == sequential, "T = C o B o A differs from applying A, then B, then C (law " + std::to_string(i) + ")");
    ++compared;
    with_memory += !both.stores.empty() || !both.loads.empty();
  }
  require(compared > 15000 && with_memory > 5000, "too few compositions were compared");
  std::cout << "LAPLACE_COMPOSITION laws_composed=" << compared << " with_memory=" << with_memory << '\n';
}

// Integer arithmetic embedded in a binary (rotate/XOR) recurrence.
void binary_integer_forms() {
  for (unsigned bits : {8U, 16U, 32U, 64U}) {
    for (unsigned form = 0; form < 5; ++form) {
      Composer c;
      auto& g = c.graph();
      const auto x = g.extract(c.value(kUniverse), 0, bits);
      const auto y = g.binary(Op::Rol, x, g.constant(3, 8));
      const auto term = form == 0 ? g.binary(Op::Add, x, x) :
                        form == 1 ? g.binary(Op::Mul, x, g.constant(1ULL << (bits - 1), bits)) :
                        form == 2 ? g.binary(Op::Add, x, y) :
                        form == 3 ? g.binary(Op::Mul, x, g.constant(3, bits)) : g.binary(Op::Mul, x, x);
      c.assign(kUniverse, g.extend(Op::ZeroExtend, g.binary(Op::Xor, term, y), 64));
      c.work(1);
      auto plan = Plan::compile(compose(c.finish(), tick()));
      require(plan.resolvable() == (form < 2), "binary domain accepted a carry or rejected a shift");
      if (form >= 2) continue;
      Random random{0xb121};
      const auto mask = low_mask(bits);
      for (unsigned i = 0; i < 10; ++i) {
        const unsigned turns = 32 + random.below(200);
        std::array<std::uint64_t, 2> inputs{random.next() & mask, turns}, outputs = inputs;
        const auto run = plan.resolve(
            [&](Place place, std::uint64_t& value) { value = inputs[place.index]; return true; },
            [&](Place place, std::uint64_t value) { outputs[place.index] = value; }, turns, 2, nullptr, 1000000);
        auto walked = inputs[0];
        for (unsigned t = 1; t < turns; ++t) {
          const auto rotate = ((walked << 3) | (walked >> (bits - 3))) & mask;
          walked = (rotate ^ (walked << (form == 0 ? 1 : bits - 1))) & mask;
        }
        require(run == turns && outputs[0] == walked && outputs[1] == 1, "binary power disagrees with scalar recurrence");
      }
    }
  }
}

// ---- 4. The mathematics ----------------------------------------------------
void mathematics() {
  Random random{0x5eed};
  // An affine power is the map applied that many times.
  for (unsigned i = 0; i < 300; ++i) {
    const unsigned n = 1 + unsigned(random.below(6));
    auto map = Affine::identity(n);
    for (unsigned r = 0; r < n; ++r)
      for (unsigned c = 0; c <= n; ++c) map.at(r, c) = random.below(3) ? random.below(5) : random.next();
    std::array<std::uint64_t, Affine::kMax> x{}, walked{}, next{}, jumped{};
    for (unsigned r = 0; r < n; ++r) x[r] = random.next();
    const auto times = random.below(2000);
    walked = x;
    for (std::uint64_t t = 0; t < times; ++t) { map.apply(walked.data(), next.data()); walked = next; }
    map.power(times).apply(x.data(), jumped.data());
    for (unsigned r = 0; r < n; ++r) require(walked[r] == jumped[r], "an affine power differs from walking");
  }
  // A binary power likewise, and its circuit performs its linear part.
  for (unsigned i = 0; i < 60; ++i) {
    const unsigned bits = 64 * (1 + unsigned(random.below(3)));
    BitMap map(bits);
    for (unsigned b = 0; b <= bits; ++b)
      for (unsigned w = 0; w < map.words(); ++w) map.image(b)[w] = random.next() & random.next();
    for (unsigned b = 0; b < bits; ++b) map.image(b)[b / 64] |= 1ULL << (b % 64);
    std::array<std::uint64_t, 4> x{}, walked{}, next{}, jumped{};
    for (unsigned w = 0; w < map.words(); ++w) x[w] = random.next();
    const auto times = random.below(300);
    walked = x;
    for (std::uint64_t t = 0; t < times; ++t) { map.apply(walked.data(), next.data()); walked = next; }
    map.power(times).apply(x.data(), jumped.data());
    require(walked == jumped, "a binary power differs from walking");
    if (const auto circuit = map.reversible_circuit()) {
      auto state = x;
      for (const auto& gate : *circuit) {
        const bool first = state[gate.first / 64] >> (gate.first % 64) & 1, second = state[gate.second / 64] >> (gate.second % 64) & 1;
        if (gate.swap ? first != second : first) state[gate.second / 64] ^= 1ULL << (gate.second % 64);
        if (gate.swap && first != second) state[gate.first / 64] ^= 1ULL << (gate.first % 64);
      }
      map.apply(x.data(), next.data(), false);
      require(state == next, "a reversible circuit does not perform its map");
    }
  }
  // The exit solvers against counting, on a ring of 64 values.
  for (unsigned i = 0; i < 300000; ++i) {
    const unsigned bits = 6;
    const auto step = random.below(64), target = random.below(64);
    std::uint64_t truth = 0, at = 0;
    while (truth < 64 && at != target) at = (at + step) & 63, ++truth;
    const auto solved = first_multiple(step, target, bits);
    require(truth == 64 ? !solved : (solved && *solved == truth), "the first multiple of a step is wrong");

    const auto value = random.below(64), bound = random.below(64);
    const auto order = Order(random.below(4));
    const bool is_signed = random.below(2);
    const auto holds = [&](std::uint64_t v) {
      const auto a = is_signed ? v ^ 32 : v, b = is_signed ? bound ^ 32 : bound;
      return order == Order::Below ? a < b : order == Order::BelowOrEqual ? a <= b : order == Order::Above ? a > b : a >= b;
    };
    std::uint64_t taken = 0;
    for (auto v = value; taken < 200 && holds(v); v = (v + step) & 63) ++taken;
    const auto answer = rounds_in_order(order, is_signed, value, step, bound, bits);
    require(answer <= taken || taken == 200, "the solver counted a round that does not hold");
    require((answer == 0) == (taken == 0), "the solver missed a first round that holds, or invented one");
  }
  std::cout << "LAPLACE_MATHEMATICS affine=300 binary=60 solvers=300000\n";
}
}  // namespace

int main() {
  try {
    binary_integer_forms();
    mathematics();
    composition_is_exact();
    original_demon();
    infinite_core();
    std::cout << "LAPLACE_COMPOSER_PASS checks=" << checks << '\n';
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "LAPLACE_COMPOSER_FAIL " << error.what() << '\n';
    return 1;
  }
}
