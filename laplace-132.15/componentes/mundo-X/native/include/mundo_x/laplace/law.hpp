#pragma once
// Laplace: the universal form of a law.
//
// A law says what one operation does to the universe: which places it reads,
// what it leaves in each place it writes, what it stores in memory and in what
// order, whether its final branch is taken, what architectural effects it can
// have and how much guest work it stands for. Every component describes its
// operations in this one form. Values are typed bit vectors held in a shared
// expression graph, so a result is written once however many laws use it.
//
// Composition is substitution: the second law's inputs become the first law's
// results, and the graph simplifies as it is built. Nothing here knows x86,
// a disk or a GPU. An operation whose meaning is not yet spelled out in the
// graph is still a law: an opaque node with its operands and its width keeps
// its dependencies exact, and such a law is resolved canonically. A law that
// could not be expressed at all is marked incomplete and is a barrier.
#include <algorithm>
#include <cstdint>
#include <unordered_map>
#include <utility>
#include <vector>

namespace mundo_x::laplace {

// The components of the universe a place can belong to.
enum class Space : std::uint8_t {
  Register, Flags, Vector, Float, Control, Memory, Storage, Video, Device, Time, Event, Count
};

// One named cell: general register 3, flags, vector register 7, a device register, the clock.
struct Place {
  Space space = Space::Register;
  std::uint16_t index = 0;
  std::uint16_t bits = 64;
  constexpr std::uint64_t key() const noexcept {
    return (std::uint64_t(space) << 32) | (std::uint64_t(bits) << 16) | index;
  }
  static constexpr Place from_key(std::uint64_t key) noexcept {
    return {Space(key >> 32), std::uint16_t(key), std::uint16_t(key >> 16)};
  }
  friend constexpr bool operator==(const Place& a, const Place& b) noexcept { return a.key() == b.key(); }
};

enum class Op : std::uint8_t {
  Const, Input,                       // a literal; the value of a place when the law starts
  Add, Sub, Mul,                      // modulo 2^bits
  And, Or, Xor, Not,
  Shl, Shr, Sar, Rol, Ror,            // b is the amount; a shift by bits or more empties the value
  Extract, Concat, ZeroExtend, SignExtend,
  Eq, Ult, Slt,                       // one bit
  Select,                             // a ? b : c
  Load,                               // memory at address a, after imm earlier stores of the same law
  Opaque                              // an operation kept by name (imm) with its operands
};

using Ref = std::uint32_t;
inline constexpr Ref kNone = 0xffffffffU;

struct Node {
  Op op = Op::Const;
  std::uint16_t bits = 0;
  Ref a = kNone, b = kNone, c = kNone;
  std::uint64_t imm = 0;
};

constexpr std::uint64_t low_mask(unsigned bits) noexcept {
  return bits >= 64 ? ~std::uint64_t{0} : (std::uint64_t{1} << bits) - 1;
}

// The meaning of every operation on values of up to 64 bits. The graph folds
// constants with it and the evaluator computes with it, so they cannot differ.
inline std::uint64_t compute(Op op, unsigned bits, unsigned a_bits, unsigned b_bits, std::uint64_t x,
                             std::uint64_t y, std::uint64_t z, std::uint64_t imm) noexcept {
  const auto mask = low_mask(bits);
  const auto sign_of = [](std::uint64_t value, unsigned width) { return (value >> (width - 1)) & 1U; };
  switch (op) {
    case Op::Add: return (x + y) & mask;
    case Op::Sub: return (x - y) & mask;
    case Op::Mul: return (x * y) & mask;
    case Op::And: return x & y;
    case Op::Or: return x | y;
    case Op::Xor: return x ^ y;
    case Op::Not: return ~x & mask;
    case Op::Shl: return y >= bits ? 0 : (x << y) & mask;
    case Op::Shr: return y >= bits ? 0 : x >> y;
    case Op::Sar: {
      const bool negative = sign_of(x, bits);
      if (y >= bits) return negative ? mask : 0;
      return y ? (x >> y) | (negative ? mask & ~(mask >> y) : 0) : x;
    }
    case Op::Rol: { const auto n = y % bits; return n ? ((x << n) | (x >> (bits - n))) & mask : x; }
    case Op::Ror: { const auto n = y % bits; return n ? ((x >> n) | (x << (bits - n))) & mask : x; }
    case Op::Extract: return (x >> imm) & mask;
    case Op::Concat: return ((x << b_bits) | y) & mask;
    case Op::ZeroExtend: return x;
    case Op::SignExtend: return sign_of(x, a_bits) ? (x | (mask & ~low_mask(a_bits))) : x;
    case Op::Eq: return x == y;
    case Op::Ult: return x < y;
    case Op::Slt: return (x ^ (std::uint64_t{1} << (a_bits - 1))) < (y ^ (std::uint64_t{1} << (a_bits - 1)));
    case Op::Select: return x ? y : z;
    default: return 0;
  }
}

// Shared expressions. A node is created once; building simplifies. When a
// budget is spent the builders return kNone and the law is abandoned.
class Graph {
 public:
  struct Budget {
    std::uint32_t nodes = 384;
    std::uint16_t depth = 96;
  };
  Graph() = default;
  explicit Graph(Budget budget) : budget_(budget) {}

  std::size_t size() const noexcept { return nodes_.size(); }
  const Node& operator[](Ref ref) const noexcept { return nodes_[ref]; }
  bool exhausted() const noexcept { return exhausted_; }
  unsigned bits(Ref ref) const noexcept { return nodes_[ref].bits; }
  bool is_const(Ref ref) const noexcept { return ref != kNone && nodes_[ref].op == Op::Const; }

  Ref constant(std::uint64_t value, unsigned bits) {
    return intern({Op::Const, std::uint16_t(bits), kNone, kNone, kNone, value & low_mask(bits)});
  }
  Ref input(Place place) { return intern({Op::Input, place.bits, kNone, kNone, kNone, place.key()}); }

  // Add, Sub, Mul, And, Or, Xor on equal widths; shifts and rotates with b as the amount.
  Ref binary(Op op, Ref a, Ref b) {
    if (a == kNone || b == kNone) return kNone;
    const unsigned bits = nodes_[a].bits;
    const bool shift = op == Op::Shl || op == Op::Shr || op == Op::Sar || op == Op::Rol || op == Op::Ror;
    if (!shift && nodes_[b].bits != bits) return fail();
    if (bits <= 64 && is_const(a) && is_const(b))
      return constant(compute(op, bits, bits, nodes_[b].bits, nodes_[a].imm, nodes_[b].imm, 0, 0), bits);
    const bool commutes = op == Op::Add || op == Op::Mul || op == Op::And || op == Op::Or || op == Op::Xor;
    if (commutes && (is_const(a) || (!is_const(b) && a > b))) std::swap(a, b);
    if (is_const(b) && bits <= 64) {
      const auto value = nodes_[b].imm, mask = low_mask(bits);
      // A subtraction of a literal is the addition of its negative: one form for both.
      if (op == Op::Sub) return binary(Op::Add, a, constant(0 - value, bits));
      if (value == 0 && (op == Op::Add || op == Op::Or || op == Op::Xor || shift)) return a;
      if (value == 0 && (op == Op::Mul || op == Op::And)) return b;
      if (value == 1 && op == Op::Mul) return a;
      if (value == mask && op == Op::And) return a;
      if (value == mask && op == Op::Or) return b;
      // Literals of a chain of additions (or of XORs, ANDs, ORs) meet in one literal.
      if ((op == Op::Add || op == Op::Xor || op == Op::And || op == Op::Or) && nodes_[a].op == op &&
          is_const(nodes_[a].b))
        return binary(op, nodes_[a].a, constant(compute(op, bits, bits, bits, nodes_[nodes_[a].b].imm, value, 0, 0), bits));
    }
    if (a == b) {
      if (op == Op::Sub || op == Op::Xor) return constant(0, bits);
      if (op == Op::And || op == Op::Or) return a;
    }
    return intern({op, std::uint16_t(bits), a, b, kNone, 0});
  }
  Ref invert(Ref a) {
    if (a == kNone) return kNone;
    const auto& node = nodes_[a];
    if (node.op == Op::Not) return node.a;
    if (is_const(a) && node.bits <= 64) return constant(~node.imm, node.bits);
    return intern({Op::Not, node.bits, a, kNone, kNone, 0});
  }
  Ref extract(Ref a, unsigned low, unsigned bits) {
    if (a == kNone) return kNone;
    const auto node = nodes_[a];
    if (!bits || low + bits > node.bits) return fail();
    if (low == 0 && bits == node.bits) return a;
    if (is_const(a) && node.bits <= 64) return constant(node.imm >> low, bits);
    if (node.op == Op::Extract) return extract(node.a, unsigned(node.imm) + low, bits);
    if ((node.op == Op::ZeroExtend || node.op == Op::SignExtend) && low + bits <= nodes_[node.a].bits)
      return extract(node.a, low, bits);
    if (node.op == Op::ZeroExtend && low >= nodes_[node.a].bits) return constant(0, bits);
    if (node.op == Op::Concat) {
      const unsigned low_bits = nodes_[node.b].bits;
      if (low + bits <= low_bits) return extract(node.b, low, bits);
      if (low >= low_bits) return extract(node.a, low - low_bits, bits);
    }
    return intern({Op::Extract, std::uint16_t(bits), a, kNone, kNone, low});
  }
  Ref concat(Ref high, Ref low) {
    if (high == kNone || low == kNone) return kNone;
    const auto h = nodes_[high], l = nodes_[low];
    const unsigned bits = h.bits + l.bits;
    if (bits <= 64 && is_const(high) && is_const(low)) return constant((h.imm << l.bits) | l.imm, bits);
    if (is_const(high) && h.imm == 0 && h.bits <= 64) return extend(Op::ZeroExtend, low, bits);
    // The two halves of one value, put back together, are that value.
    if (h.op == Op::Extract && l.op == Op::Extract && h.a == l.a && h.imm == l.imm + l.bits)
      return extract(h.a, unsigned(l.imm), bits);
    return intern({Op::Concat, std::uint16_t(bits), high, low, kNone, 0});
  }
  Ref extend(Op op, Ref a, unsigned bits) {
    if (a == kNone) return kNone;
    const auto node = nodes_[a];
    if (bits < node.bits) return fail();
    if (bits == node.bits) return a;
    if (is_const(a) && bits <= 64) return constant(compute(op, bits, node.bits, 0, node.imm, 0, 0, 0), bits);
    if (op == Op::ZeroExtend && node.op == Op::ZeroExtend) return extend(op, node.a, bits);
    return intern({op, std::uint16_t(bits), a, kNone, kNone, 0});
  }
  Ref compare(Op op, Ref a, Ref b) {
    if (a == kNone || b == kNone) return kNone;
    const unsigned bits = nodes_[a].bits;
    if (nodes_[b].bits != bits) return fail();
    if (bits <= 64 && is_const(a) && is_const(b))
      return constant(compute(op, 1, bits, bits, nodes_[a].imm, nodes_[b].imm, 0, 0), 1);
    if (a == b) return constant(op == Op::Eq, 1);
    if (op == Op::Eq && a > b) std::swap(a, b);
    return intern({op, 1, a, b, kNone, 0});
  }
  Ref select(Ref condition, Ref a, Ref b) {
    if (condition == kNone || a == kNone || b == kNone) return kNone;
    if (nodes_[a].bits != nodes_[b].bits) return fail();
    if (is_const(condition)) return nodes_[condition].imm ? a : b;
    if (a == b) return a;
    return intern({Op::Select, nodes_[a].bits, condition, a, b, 0});
  }
  Ref load(Ref address, unsigned bits, std::uint32_t earlier_stores) {
    if (address == kNone) return kNone;
    return intern({Op::Load, std::uint16_t(bits), address, kNone, kNone, earlier_stores});
  }
  Ref opaque(std::uint32_t kind, unsigned bits, Ref a = kNone, Ref b = kNone, Ref c = kNone) {
    return intern({Op::Opaque, std::uint16_t(bits), a, b, c, kind});
  }

  // The value of every node for one state of the universe. `input` gives the
  // value of a place and `load` reads memory; either may refuse. ok[i] false
  // means node i needs something this evaluation cannot give: an opaque
  // operation, a refused read, a value wider than 64 bits.
  template <class Input, class Load>
  void evaluate(Input&& input, Load&& load, std::uint64_t* value, bool* ok) const {
    for (Ref i = 0; i < nodes_.size(); ++i) {
      const auto& node = nodes_[i];
      bool good = node.bits <= 64;
      std::uint64_t x = 0, y = 0, z = 0;
      unsigned a_bits = 0, b_bits = 0;
      if (node.a != kNone) { good = good && ok[node.a]; x = value[node.a]; a_bits = nodes_[node.a].bits; }
      if (node.b != kNone) { good = good && ok[node.b]; y = value[node.b]; b_bits = nodes_[node.b].bits; }
      if (node.c != kNone) { good = good && ok[node.c]; z = value[node.c]; }
      std::uint64_t result = 0;
      switch (node.op) {
        case Op::Const: result = node.imm; break;
        case Op::Input: good = good && input(Place::from_key(node.imm), result); break;
        case Op::Load: good = good && load(x, unsigned(node.bits), std::uint32_t(node.imm), result); break;
        case Op::Opaque: good = false; break;
        default: if (good) result = compute(node.op, node.bits, a_bits, b_bits, x, y, z, node.imm);
      }
      value[i] = result & low_mask(node.bits);
      ok[i] = good;
    }
  }

 private:
  struct Key {
    std::uint64_t imm, refs;
    std::uint32_t c, head;
    bool operator==(const Key& other) const noexcept {
      return imm == other.imm && refs == other.refs && c == other.c && head == other.head;
    }
  };
  struct Hash {
    std::size_t operator()(const Key& key) const noexcept {
      auto h = key.imm * 0x9e3779b97f4a7c15ULL ^ key.refs * 0xc2b2ae3d27d4eb4fULL ^ (std::uint64_t(key.c) << 21) ^ key.head;
      return std::size_t(h ^ (h >> 29));
    }
  };
  Ref fail() noexcept {
    exhausted_ = true;
    return kNone;
  }
  Ref intern(const Node& node) {
    const Key key{node.imm, (std::uint64_t(node.a) << 32) | node.b, node.c,
                  (std::uint32_t(node.op) << 16) | node.bits};
    if (const auto found = index_.find(key); found != index_.end()) return found->second;
    std::uint16_t depth = 0;
    for (const auto child : {node.a, node.b, node.c})
      if (child != kNone) depth = std::max<std::uint16_t>(depth, depth_[child] + 1);
    if (nodes_.size() >= budget_.nodes || depth > budget_.depth) return fail();
    const auto ref = Ref(nodes_.size());
    nodes_.push_back(node);
    depth_.push_back(depth);
    index_.emplace(key, ref);
    return ref;
  }

  Budget budget_;
  std::vector<Node> nodes_;
  std::vector<std::uint16_t> depth_;
  std::unordered_map<Key, Ref, Hash> index_;
  bool exhausted_ = false;
};

struct Assign {
  Place place;
  Ref value = kNone;
};
struct Store {
  Ref address = kNone, value = kNone;
  std::uint16_t bits = 0;
};

// What an operation can do beyond the values it computes.
namespace effect {
enum : std::uint32_t {
  MayFault = 1U << 0,    // touches memory: translation, permissions, alignment
  Device = 1U << 1,      // reads or writes a device
  ReadsTime = 1U << 2,   // observes a clock
  Serializes = 1U << 3,  // must be ordered against other processors (atomics, fences)
  Interrupts = 1U << 4,  // changes what interrupts can arrive
  Unknown = 1U << 31     // not described
};
}

struct Law {
  Graph graph;
  std::vector<Assign> assigns;  // each place written, with its value afterwards
  std::vector<Store> stores;    // in the order they happen
  std::vector<Ref> loads;       // the Load nodes, in the order they happen
  Ref taken = kNone;            // one bit: the law ends in a branch, and this is whether it is taken
  std::uint32_t effects = 0;
  std::uint32_t steps = 0;      // guest work it stands for
  bool complete = true;         // false: part of it could not be expressed; it is a barrier

  Ref value_of(Place place) const noexcept {
    for (const auto& assign : assigns)
      if (assign.place == place) return assign.value;
    return kNone;
  }
};

// Builds a law by composition. Each elementary operation reads the current
// value of its places and writes new ones; what it reads is what the earlier
// operations left there. then() composes a whole law the same way.
class Composer {
 public:
  explicit Composer(Graph::Budget budget = {}) { law_.graph = Graph(budget); }
  Graph& graph() noexcept { return law_.graph; }
  bool complete() const noexcept { return law_.complete && !law_.graph.exhausted(); }

  Ref value(Place place) {
    for (const auto& entry : environment_)
      if (entry.place == place) return entry.value;
    return law_.graph.input(place);
  }
  void assign(Place place, Ref value) {
    if (value == kNone) return barrier();
    for (auto& entry : environment_)
      if (entry.place == place) { entry.value = value; return; }
    environment_.push_back({place, value});
  }
  // A read sees the latest store when that store is to the very same address
  // and width. Any other store may overlap it, so the read comes from memory
  // as those stores left it.
  Ref load(Ref address, unsigned bits) {
    if (address == kNone) { barrier(); return kNone; }
    law_.effects |= effect::MayFault;
    if (!law_.stores.empty() && law_.stores.back().address == address && law_.stores.back().bits == bits)
      return law_.stores.back().value;
    const auto node = law_.graph.load(address, bits, std::uint32_t(law_.stores.size()));
    if (node == kNone) { barrier(); return kNone; }
    if (std::find(law_.loads.begin(), law_.loads.end(), node) == law_.loads.end()) law_.loads.push_back(node);
    return node;
  }
  void store(Ref address, Ref value, unsigned bits) {
    if (address == kNone || value == kNone) return barrier();
    law_.effects |= effect::MayFault;
    law_.stores.push_back({address, value, std::uint16_t(bits)});
  }
  void branch(Ref taken) {
    if (taken == kNone) return barrier();
    law_.taken = taken;
  }
  void effect(std::uint32_t bits) noexcept { law_.effects |= bits; }
  void work(std::uint32_t steps) noexcept { law_.steps += steps; }
  void barrier() noexcept { law_.complete = false; }

  // T = next o this: `next` runs on the universe this law leaves.
  void then(const Law& next) {
    std::vector<Ref> image(next.graph.size(), kNone);
    std::size_t stored = 0;
    const auto apply_stores = [&](std::size_t until) {
      for (; stored < until && stored < next.stores.size(); ++stored) {
        const auto& item = next.stores[stored];
        store(image[item.address], image[item.value], item.bits);
      }
    };
    auto& graph = law_.graph;
    const auto at = [&](Ref ref) { return ref == kNone ? kNone : image[ref]; };
    for (Ref i = 0; i < next.graph.size(); ++i) {
      const auto& node = next.graph[i];
      switch (node.op) {
        case Op::Const: image[i] = graph.constant(node.imm, node.bits); break;
        case Op::Input: image[i] = value(Place::from_key(node.imm)); break;
        case Op::Load: apply_stores(std::size_t(node.imm)); image[i] = load(at(node.a), node.bits); break;
        case Op::Opaque: image[i] = graph.opaque(std::uint32_t(node.imm), node.bits, at(node.a), at(node.b), at(node.c)); break;
        case Op::Not: image[i] = graph.invert(at(node.a)); break;
        case Op::Extract: image[i] = graph.extract(at(node.a), unsigned(node.imm), node.bits); break;
        case Op::Concat: image[i] = graph.concat(at(node.a), at(node.b)); break;
        case Op::ZeroExtend: case Op::SignExtend: image[i] = graph.extend(node.op, at(node.a), node.bits); break;
        case Op::Eq: case Op::Ult: case Op::Slt: image[i] = graph.compare(node.op, at(node.a), at(node.b)); break;
        case Op::Select: image[i] = graph.select(at(node.a), at(node.b), at(node.c)); break;
        default: image[i] = graph.binary(node.op, at(node.a), at(node.b));
      }
      if (image[i] == kNone) barrier();
    }
    apply_stores(next.stores.size());
    // Every result of `next` was computed from the universe before it; only now do they replace it.
    std::vector<Assign> results;
    for (const auto& item : next.assigns) results.push_back({item.place, at(item.value)});
    for (const auto& item : results) assign(item.place, item.value);
    law_.taken = at(next.taken);
    if (next.taken != kNone && law_.taken == kNone) barrier();
    law_.effects |= next.effects;
    law_.steps += next.steps;
    law_.complete = law_.complete && next.complete;
  }

  Law finish() {
    law_.assigns.clear();
    for (const auto& entry : environment_)
      if (entry.value != law_.graph.input(entry.place)) law_.assigns.push_back(entry);
    if (law_.graph.exhausted()) law_.complete = false;
    return std::move(law_);
  }

 private:
  Law law_;
  std::vector<Assign> environment_;
};

// T = second o first.
inline Law compose(const Law& first, const Law& second, Graph::Budget budget = {}) {
  Composer composer(budget);
  composer.then(first);
  composer.then(second);
  return composer.finish();
}

}  // namespace mundo_x::laplace
