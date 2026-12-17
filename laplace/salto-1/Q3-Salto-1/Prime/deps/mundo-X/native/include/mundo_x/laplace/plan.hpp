#pragma once
// Laplace: resolving a law applied many times.
//
// compile() takes the law of one round of a loop, as composed from whatever
// its operations were, and finds out how its places evolve:
//   - a place nothing reads from one round to the next is transient: the last
//     round, which always runs canonically, leaves it right;
//   - a place whose new value is an affine function of affine places (modulo
//     a power of two) evolves by a matrix, raised to the number of rounds;
//   - a place whose new value is a linear function over GF(2) of such places
//     evolves by a bit matrix, raised the same way;
//   - any other place leaves the law unresolved, and the loop runs as before.
// The exit is solved over a compared value that moves by a fixed step. No
// operation is recognised by its shape: the analysis reads the composed
// expressions, so a new arrangement of known operations is a new law.
//
// Memory is part of the same law. A read at an address that stays put gives
// a value that does not change while no store of the law reaches it, so it
// is one more quantity the law depends on. A store at an address that moves
// by a fixed step, of a value that does not change, is a region filled with
// a pattern; of a value some read of the same round brought, a region
// copied. The plan states those regions in the addresses the law uses; the
// owner of the memory says how many rounds it can make effective now and
// makes them effective. What the plan cannot state this way it does not
// resolve.
//
// resolve() answers for one state: how many rounds can be taken at once, and
// the places after all of them but the last. It reads the universe, changes
// nothing unless it answers, and answers only what it has proved.
#include "algebra.hpp"
#include "law.hpp"
#include "lanes.hpp"
#include <type_traits>

#include <algorithm>
#include <array>
#include <cstdint>
#include <utility>
#include <vector>

namespace mundo_x::laplace {

class Plan {
 public:
  static constexpr unsigned kMaxPlaces = 16, kMaxNodes = 384, kMaxAccesses = 32, kMaxPeriod = 128;
  enum class Reject : std::uint8_t {
    None,
    Incomplete,     // the law has a barrier or passed its budget
    NoBranch,       // it does not end in a branch
    Memory,         // an address is not affine, or a stored value is neither fixed nor brought by a read
    Effects,        // it has architectural effects beyond touching memory
    Untracked,      // a place carried between rounds is not a 64-bit register
    NoDomain,       // a place evolves in no domain with a closed power
    NoExit,         // the branch condition is not a comparison of affine values
    TooLarge,
    MemoryCarried,  // a place carried between rounds depends on what memory holds along the way
    MemoryExit,     // the exit depends on what memory holds along the way
    Count
  };
  enum class Decline : std::uint8_t {
    None, Unreadable, MovingBound, NotFixedStep, FewRounds, NotWorth,
    Layout,  // for this state the stores do not tile a region, or a region meets another
    Guard,   // the owner of the memory cannot make enough rounds effective now
    Count
  };

  // One access of the law as the rounds make it. The owner of the memory validates in this order.
  struct Span {
    std::uint64_t first = 0;  // its address in the first round
    std::int64_t step = 0;    // bytes it moves each round
    std::uint16_t bytes = 0;
    bool store = false;
  };
  // A validated prefix of the guest search, including its first stopping word.
  struct SearchResult { unsigned rounds = 0; bool found = false; };
  // What the rounds taken at once leave in memory, in the addresses the law uses.
  struct Region {
    enum Kind : std::uint8_t { Fill, Copy, Read };
    Kind kind = Read;
    bool folded_word = false;  // A single proven store, after composing all prior updates to its word.
    std::uint64_t address = 0, bytes = 0;  // lowest address and length; of the destination for a copy
    std::uint64_t from = 0;                // Copy: lowest address of the source
    std::uint16_t period = 0;              // Fill: the pattern repeats from `address`
    std::array<std::uint8_t, kMaxPeriod> pattern{};
  };
  // The memory of a law that has none.
  struct NoMemory {
    bool load(std::uint64_t, unsigned, std::uint64_t&) const noexcept { return false; }
    unsigned admit(const Span*, unsigned, unsigned) const noexcept { return 0; }
    bool collapse(const Region*, unsigned) const noexcept { return false; }
    bool sum_words(const Region&, unsigned, std::uint64_t&) const noexcept { return false; }
  };

  // All participants must refer to this exact register law. Neither the
  // register views nor their round counts change on a declined wave.
  using RegisterView = std::array<std::uint64_t, 16>;
  struct Wave {
    std::array<RegisterView, AffineLanes::width> states;
    std::array<unsigned, AffineLanes::width> rounds{};
    unsigned squares = 0, independent_squares = 0, levels = 0;
    std::uint32_t mask = 0;
  };
  bool resolve_lanes(Wave& wave, unsigned count, unsigned limit, unsigned cost = 24,
                     unsigned* declined_lane = nullptr) const;

  static Plan compile(Law law);
  bool resolvable() const noexcept { return reject_ == Reject::None; }
  Reject reject() const noexcept { return reject_; }
  const Law& law() const noexcept { return law_; }
  unsigned affine_places() const noexcept { return unsigned(affine_.size()); }
  bool uses_binary_doubling() const noexcept { return binary_doubling_; }
  unsigned bit_places() const noexcept { return unsigned(bit_.size()); }
  unsigned transient_places() const noexcept { return transient_; }
  bool touches_memory() const noexcept { return !loads_.empty() || !stores_.empty(); }
  unsigned memory_loads() const noexcept { return unsigned(loads_.size()); }
  unsigned memory_stores() const noexcept { return unsigned(stores_.size()); }
  bool scans_memory() const noexcept { return !sums_.empty(); }
  bool sums_multiple_registers() const noexcept { return sums_.size() > 1; }
  bool searches_memory() const noexcept { return search_key_ != kNone; }
  bool folds_fixed_word() const noexcept { return word_operand_ != kNone; }
  bool can_run_ordered() const noexcept { return ordered_; }

  // Both evaluators leave the last iteration to the architectural CPU.
  // The reference evaluator remains usable for differential tests.
  bool has_circuit() const noexcept { return circuit_.ready; }
  unsigned live_operations() const noexcept { return unsigned(circuit_.body.size()); }
  template<class Registers, class Memory>
  unsigned execute_circuit(Registers&, Memory&, unsigned, unsigned, Decline&, unsigned* = nullptr) const;

  // For FewRounds, short_exit_rounds is the known guest horizon, or zero if
  // the grant was too short to ask the branch. Neither case retires a step.
  // Advance through proven rounds while staging writes in the memory owner.
  // The last validated round still runs canonically.
  template <class Registers, class Memory>
  unsigned resolve_ordered(Registers& tail, Memory& memory, unsigned limit, unsigned minimum,
                           Decline& why, unsigned* short_exit_rounds = nullptr) const;

  // read(place, value) -> bool and write(place, value). Returns the rounds
  // resolved, the last of which the caller must still run canonically from
  // the state written; zero when nothing was written.
  // `canonical_cost` is what one guest instruction costs on the path this
  // would replace, in nanoseconds: about one for translated code, tens for
  // an interpreter. A resolution that would cost more than the rounds it
  // replaces is declined.
  //
  // `memory` is the memory the law reads and stores, as its owner sees it:
  //   load(address, bits, value) -> bool     what is there now, read without any effect;
  //   admit(spans, count, rounds) -> rounds  how many of the first rounds touch only memory that can be read
  //                                          and written now without a fault or any effect but the write itself
  //                                          (the last of them is the round the caller runs as written);
  //   collapse(regions, count) -> bool       makes the regions effective. False: nothing was made effective that
  //                                          running the rounds one by one would not write identically.
  //   sum_words(region, word_bytes, sum) -> bool   scans an admitted read-only region
  //                                                as unsigned little-endian words.
  // Registers are written only after memory took its regions.
  template <class Read, class Write, class Memory>
  unsigned resolve(Read&& read, Write&& write, Memory&& memory, unsigned limit, unsigned minimum, Decline* why,
                   unsigned canonical_cost, unsigned* short_exit_rounds = nullptr) const;
  template <class Read, class Write>
  unsigned resolve(Read&& read, Write&& write, unsigned limit, unsigned minimum, Decline* why = nullptr,
                   unsigned canonical_cost = 1, unsigned* short_exit_rounds = nullptr) const {
    return resolve(read, write, NoMemory{}, limit, minimum, why, canonical_cost, short_exit_rounds);
  }

 private:
  // This private binding reuses exactly the scalar exit and cost proof.
  // It stages only the inputs. No guest write occurs in this pass.
  bool project_bit_lanes(Wave&, const AffineLanes&, unsigned) const;
  struct Binding : NoMemory {
    AffineLanes columns;
    Affine linear;
    unsigned lane = 0;
  };
  struct Linear {
    std::array<std::uint64_t, kMaxPlaces> c{};
    std::array<std::uint8_t, kMaxPlaces> read{};          // bits read of each tracked place
    std::uint64_t k = 0;
    std::vector<std::pair<std::uint64_t, Ref>> symbols;   // coefficient x a node that does not change between rounds
  };
  enum class Upper : std::uint8_t { Whole, Zero, Keep };
  struct Tracked {
    Place place;
    Ref update = kNone;
    Linear form;
    std::uint8_t bits = 64;
    Upper upper = Upper::Whole;
  };
  struct Exit {
    Op op = Op::Eq;
    bool negate = false;
    std::uint8_t bits = 64;
    Linear left, right;
  };
  struct Analysis {
    const Graph& graph;
    const std::vector<char>& variant;
    const std::vector<int>& slot;  // by node: the tracked slot of an Input, or -1
    unsigned visits = 0;
  };
  // out += scale x (the low `bits` bits of ref), if that is affine in the tracked places.
  static bool affine(Analysis& a, Ref ref, unsigned bits, std::uint64_t scale, Linear& out) {
    if (++a.visits > 4096) return false;
    const auto& node = a.graph[ref];
    if (node.bits < bits) return false;
    if (!a.variant[ref]) {
      if (node.op == Op::Const) out.k += scale * node.imm;
      else if (scale) out.symbols.push_back({scale, ref});
      return true;
    }
    switch (node.op) {
      case Op::Input: {
        const auto s = unsigned(a.slot[ref]);
        out.c[s] += scale;
        out.read[s] = std::max<std::uint8_t>(out.read[s], std::uint8_t(bits));
        return true;
      }
      case Op::Add: return affine(a, node.a, bits, scale, out) && affine(a, node.b, bits, scale, out);
      case Op::Sub: return affine(a, node.a, bits, scale, out) && affine(a, node.b, bits, 0 - scale, out);
      case Op::Mul:
        return a.graph.is_const(node.b) && affine(a, node.a, bits, scale * a.graph[node.b].imm, out);
      case Op::Shl: {
        if (!a.graph.is_const(node.b)) return false;
        const auto amount = a.graph[node.b].imm;
        return amount >= 64 || affine(a, node.a, bits, scale << amount, out);
      }
      case Op::Not:  // -x - 1
        out.k -= scale;
        return affine(a, node.a, bits, 0 - scale, out);
      case Op::Extract: return node.imm == 0 && affine(a, node.a, bits, scale, out);
      case Op::ZeroExtend: case Op::SignExtend:
        return bits <= a.graph[node.a].bits && affine(a, node.a, bits, scale, out);
      case Op::Concat: return bits <= a.graph[node.b].bits && affine(a, node.b, bits, scale, out);
      default: return false;
    }
  }

  // One access to memory each round.
  struct Access {
    Linear address;
    Ref value = kNone;       // a store of a value that does not change between rounds
    int carried = -1;        // a store of what this read of the same round brought, as it brought it
    std::uint16_t bits = 0;
  };
  using Row = std::array<std::uint64_t, kMaxPlaces + 1>;
  Decline lay_out(const Span* spans, std::uint64_t rounds, const std::uint64_t* value, const bool* ok, Region* out,
                  unsigned& count) const;

  Law law_;
  Reject reject_ = Reject::Incomplete;
  std::vector<Tracked> affine_, bit_;
  std::vector<Access> loads_, stores_;
  struct Sum {
    Place place;
    unsigned bits, load;
  };
  std::vector<Sum> sums_;
  Exit exit_;
  Ref word_operand_ = kNone;    // invariant operand of the sole in-place update
  Op word_update_ = Op::Add;
  unsigned transient_ = 0;
  bool binary_doubling_ = false;
  Ref search_key_ = kNone;
  // Topological program over the existing Law. Slot zero is the literal
  // zero for missing operands. No pointer into the graph survives compilation.
  struct Circuit {
    using Slot = std::uint16_t;
    struct Gate {
      Slot dest, a, b, c;
      Op op;
      std::uint8_t bits, a_bits, b_bits;
      std::uint64_t imm;
    };
    struct Bind { Slot reg, slot; };
    struct Constant { Slot slot; std::uint64_t value; };
    struct Write { Slot address, value, bytes; };
    std::vector<Bind> inputs, outputs;
    std::vector<Constant> fixed;
    std::vector<Gate> setup, body;
    std::vector<Write> stores;
    Slot taken = 0;
    bool ready = false;
    void build(const Law&);
  } circuit_;
  bool ordered_ = false;

  // Owners without this optional operation still support their existing plans.
  template<class Memory>
  static auto search(Memory& memory, const Span& span, std::uint64_t key, bool equal, unsigned limit, int)
      -> decltype(memory.find_word(span, key, equal, limit)) {
    return memory.find_word(span, key, equal, limit);
  }
  template<class Memory>
  static SearchResult search(Memory&, const Span&, std::uint64_t, bool, unsigned, long) { return {}; }

};

inline void Plan::Circuit::build(const Law& law) {
  // A dead flag expression may disappear. Even a discarded load can
  // fault, so all memory reads and their original store order are roots.
  const auto& g=law.graph;
  std::array<bool,kMaxNodes> live{}, changing{};
  std::array<bool,16> feedback{};
  live[law.taken]=true;
  for (auto r:law.loads) live[r]=true;
  for (const auto& s:law.stores) live[s.address]=live[s.value]=true;
  for (const auto& w:law.assigns) if (w.place.space==Space::Register) {
    if (feedback[w.place.index]) return;
    feedback[w.place.index]=true;
    live[w.value]=true;
  }
  for (Ref i=Ref(g.size());i-- > 0;) if(live[i])
    for(auto r:{g[i].a,g[i].b,g[i].c}) if(r!=kNone) live[r]=true;
  std::array<Slot,kMaxNodes> slots{};
  const auto slot=[&](Ref r)->Slot { return r==kNone ? 0 : slots[r]; };
  const auto width=[&](Ref r)->std::uint8_t {return r==kNone ? 0 : std::uint8_t(g.bits(r));};
  unsigned loads=0;
  for(Ref i=0;i<g.size();++i) {
    const auto& n=g[i];
    if(!live[i]) { if(n.op==Op::Load) return; continue; }
    if(!n.bits || n.bits>64 || n.op==Op::Opaque) return;
    slots[i]=Slot(i+1);
    if(n.op==Op::Input) {
      const auto r=Place::from_key(n.imm);
      if(r.space!=Space::Register || r.index>=16 || r.bits!=64) return;
      changing[i]=feedback[r.index];
      inputs.push_back({r.index,slot(i)});
      continue;
    }
    if(n.op==Op::Const) { fixed.push_back({slot(i),n.imm & low_mask(n.bits)}); continue; }
    if(n.op==Op::Load) {
      if(loads>=law.loads.size() || law.loads[loads++]!=i || n.imm>law.stores.size()) return;
      for(std::size_t w=0;w<n.imm;++w)
        if(law.stores[w].address>=i || law.stores[w].value>=i) return;
      changing[i]=true;
    }
    for(auto r:{n.a,n.b,n.c}) if(r!=kNone) changing[i]|=changing[r];
    if(n.op==Op::ZeroExtend) { slots[i]=slot(n.a); continue; }
    (changing[i]?body:setup).push_back({slot(i),slot(n.a),slot(n.b),slot(n.c),n.op,
                                      width(i),width(n.a),width(n.b),n.imm});
  }
  if(loads!=law.loads.size()) return;
  for(const auto& s:law.stores) stores.push_back({slot(s.address),slot(s.value),Slot(s.bits/8)});
  for(const auto& w:law.assigns) if(w.place.space==Space::Register)
    outputs.push_back({w.place.index,slot(w.value)});
  taken=slot(law.taken);
  ready=true;
}

template<class Registers,class Memory>
unsigned Plan::execute_circuit(Registers& tail,Memory& memory,unsigned limit,unsigned minimum,
                               Decline& why,unsigned* short_exit) const {
  const auto& c=circuit_;
  if(!c.ready || tail.size()<16) return resolve_ordered(tail,memory,limit,minimum,why,short_exit);
  limit=std::min(limit,256U);
  const auto few=[&](unsigned n){
    if(short_exit) *short_exit=n;
    why=Decline::FewRounds;
    return 0U;
  };
  const auto reject=[&](){why=Decline::Guard;return 0U;};
  if(limit<minimum || !limit) return few(0);
  std::array<std::uint64_t,kMaxNodes+1> v;
  v[0]=0;
  for(auto b:c.fixed) v[b.slot]=b.value;
  auto state=tail;
  auto previous=state;
  const auto bind=[&](){ for(auto b:c.inputs) v[b.slot]=state[b.reg]; };
  const auto gate=[&](const Circuit::Gate& n) {
    v[n.dest]=compute(n.op,n.bits,n.a_bits,n.b_bits,v[n.a],v[n.b],v[n.c],n.imm)&low_mask(n.bits);
  };
  bind();
  for(const auto& n:c.setup) gate(n);
  const bool mem=!c.stores.empty() || !law_.loads.empty();
  std::size_t previous_prefix=0;
  for(unsigned round=0;round<limit;++round) {
    const auto prefix=memory.size();
    if(round) bind();
    if(!mem) {
      for(const auto& n:c.body) gate(n);
    } else {
      unsigned stored=0;
      const auto stage=[&](unsigned end){
        while(stored<end) {
          const auto& s=c.stores[stored++];
          if(!memory.store(v[s.address],s.bytes,v[s.value])) return false;
        }
        return true;
      };
      bool ok=true;
      for(const auto& n:c.body) {
        if(n.op!=Op::Load) gate(n);
        else {
          std::uint64_t x=0;
          if(!stage(unsigned(n.imm)) || !memory.load(v[n.a],n.bits/8,x)) { ok=false;break; }
          v[n.dest]=x&low_mask(n.bits);
        }
      }
      if(!ok || !stage(unsigned(c.stores.size()))) {
        if(round<minimum || !round || !memory.commit(previous_prefix)) return reject();
        tail=previous;
        return round;
      }
      previous=state;
      previous_prefix=prefix;
    }
    if(round+1==limit || !v[c.taken]) {
      if(round+1<minimum) return few(round+1);
      if(!memory.commit(prefix)) return reject();
      tail=state;
      return round+1;
    }
    // Snapshot inputs and separate output slots preserve simultaneous
    // assignment, even for swaps and cross-register recurrences.
    for(auto b:c.outputs) state[b.reg]=v[b.slot];
  }
  return few(0);
}

inline Plan Plan::compile(Law law) {
  Plan plan;
  plan.law_ = std::move(law);
  const auto& l = plan.law_;
  const auto& g = l.graph;
  const auto refuse = [&plan](Reject reason) {
    plan.reject_ = reason;
    return std::move(plan);
  };
  if (!l.complete || g.exhausted()) return refuse(Reject::Incomplete);
  if (l.taken == kNone) return refuse(Reject::NoBranch);
  if (l.effects & ~effect::MayFault) return refuse(Reject::Effects);
  if (g.size() > kMaxNodes || l.loads.size() + l.stores.size() > kMaxAccesses) return refuse(Reject::TooLarge);

  // What each round reads of the previous one: the inputs reachable from any
  // result, from the branch, or from what the round reads and stores in memory.
  std::vector<char> reached(g.size(), 0);
  for (const auto& item : l.assigns) reached[item.value] = 1;
  for (const auto& item : l.stores) reached[item.address] = reached[item.value] = 1;
  for (const auto ref : l.loads) reached[ref] = 1;
  reached[l.taken] = 1;
  for (Ref i = Ref(g.size()); i-- > 0;) {
    if (!reached[i]) continue;
    for (const auto child : {g[i].a, g[i].b, g[i].c})
      if (child != kNone) reached[child] = 1;
  }
  // Architectural data and the branch may depend only on computable graph
  // nodes. Flag outputs need no value here: the final canonical round makes
  // them, and any earlier use of an unavailable flag makes its consumer
  // ineligible.
  std::vector<char> computable(g.size(), 0), reads_flags(g.size(), 0);
  for (Ref i = 0; i < g.size(); ++i) {
    const auto& node = g[i];
    bool exact = node.bits <= 64 && node.op != Op::Opaque;
    if (node.op == Op::Input) {
      const auto place = Place::from_key(node.imm);
      reads_flags[i] = place.space == Space::Flags;
      exact = exact && place.space == Space::Register && place.index < 16 && place.bits == 64;
    }
    if (node.op == Op::Load)
      exact = exact && node.bits >= 8 && !(node.bits & (node.bits - 1));
    for (const auto child : {node.a, node.b, node.c})
      if (child != kNone) {
        exact = exact && computable[child];
        reads_flags[i] |= reads_flags[child];
      }
    computable[i] = exact;
  }
  plan.ordered_ = computable[l.taken] &&
      std::all_of(l.loads.begin(), l.loads.end(), [&](Ref ref) { return computable[ref]; }) &&
      std::all_of(l.stores.begin(), l.stores.end(), [&](const Store& store) {
        return store.bits >= 8 && store.bits <= 64 && !(store.bits & (store.bits - 1)) &&
            computable[store.address] && computable[store.value];
      }) &&
      std::all_of(l.assigns.begin(), l.assigns.end(), [&](const Assign& item) {
        return (item.place.space == Space::Flags && !reads_flags[item.value]) ||
            (item.place.space == Space::Register && item.place.index < 16 && item.place.bits == 64 &&
             computable[item.value]);
      });

  if (plan.ordered_) plan.circuit_.build(l);

  // How many times each value is used: by other values, and as a result,
  // an address, a stored value or the branch.
  std::vector<std::uint32_t> uses(g.size(), 0);
  for (Ref i = 0; i < g.size(); ++i) {
    if (!reached[i]) continue;
    for (const auto child : {g[i].a, g[i].b, g[i].c})
      if (child != kNone) ++uses[child];
  }
  for (const auto& item : l.assigns) ++uses[item.value];
  for (const auto& item : l.stores) ++uses[item.address], ++uses[item.value];
  for (const auto ref : l.loads) ++uses[ref];
  ++uses[l.taken];
  // A write of the low bits of a place that keeps the rest, when the only
  // thing read of the place is that rest to keep it: the rest never changes,
  // and the low bits are written every round before anything reads them.
  const auto keeps_its_rest = [&](const Assign& item) {
    const auto& update = g[item.value];
    if (update.op != Op::Concat || g[update.a].op != Op::Extract) return false;
    const auto& rest = g[update.a];
    return g[rest.a].op == Op::Input && g[rest.a].imm == item.place.key() && rest.imm == g[update.b].bits &&
        uses[rest.a] == 1 && uses[update.a] == 1;
  };
  std::vector<Tracked> tracked;
  for (const auto& item : l.assigns) {
    bool read_back = false;
    for (Ref i = 0; i < g.size() && !read_back; ++i)
      read_back = reached[i] && g[i].op == Op::Input && g[i].imm == item.place.key();
    if (!read_back || keeps_its_rest(item)) { ++plan.transient_; continue; }
    if (item.place.space != Space::Register || item.place.bits != 64) return refuse(Reject::Untracked);
    Tracked entry;
    entry.place = item.place;
    entry.update = item.value;
    tracked.push_back(std::move(entry));
  }
  const unsigned n = unsigned(tracked.size());
  if (n > kMaxPlaces) return refuse(Reject::TooLarge);

  // A node is variant when its value can differ from one round to the next.
  // A read at an address that stays put is not: resolve() requires that no
  // store of the law reaches it. from_memory marks what depends on a read
  // whose address moves.
  std::vector<int> slot(g.size(), -1);
  std::vector<char> variant(g.size(), 0), from_memory(g.size(), 0);
  for (Ref i = 0; i < g.size(); ++i) {
    const auto& node = g[i];
    if (node.op == Op::Input) {
      for (unsigned s = 0; s < n; ++s)
        if (tracked[s].place.key() == node.imm) slot[i] = int(s);
      variant[i] = slot[i] >= 0;
    } else if (node.op == Op::Opaque) {
      variant[i] = 1;
    } else if (node.op == Op::Load) {
      variant[i] = from_memory[i] = variant[node.a];
    } else {
      for (const auto child : {node.a, node.b, node.c})
        if (child != kNone && variant[child]) variant[i] = 1;
    }
    for (const auto child : {node.a, node.b, node.c})
      if (child != kNone && from_memory[child]) from_memory[i] = 1;
  }
  Analysis analysis{g, variant, slot};

  // Affine places. A dword write clears the upper half and a byte or word
  // write keeps it: such a place is affine in its low bits only.
  std::vector<char> in_affine(n, 0);
  for (unsigned s = 0; s < n; ++s) {
    auto& entry = tracked[s];
    const auto& update = g[entry.update];
    Linear form;
    analysis.visits = 0;
    if (affine(analysis, entry.update, 64, 1, form)) {
      entry.bits = 64;
      entry.upper = Upper::Whole;
    } else if (form = Linear{}; update.op == Op::ZeroExtend && affine(analysis, update.a, g[update.a].bits, 1, form)) {
      entry.bits = std::uint8_t(g[update.a].bits);
      entry.upper = Upper::Zero;
    } else if (form = Linear{}; update.op == Op::Concat && g[update.a].op == Op::Extract &&
               g[g[update.a].a].op == Op::Input && g[g[update.a].a].imm == entry.place.key() &&
               g[update.a].imm == g[update.b].bits && affine(analysis, update.b, g[update.b].bits, 1, form)) {
      entry.bits = std::uint8_t(g[update.b].bits);
      entry.upper = Upper::Keep;
    } else {
      continue;
    }
    entry.form = std::move(form);
    in_affine[s] = 1;
  }
  const auto reads_only_affine = [&](const Linear& form) {
    for (unsigned q = 0; q < n; ++q)
      if (form.read[q] && (!in_affine[q] || form.read[q] > tracked[q].bits)) return false;
    return true;
  };
  for (bool changed = true; changed;) {
    changed = false;
    for (unsigned s = 0; s < n; ++s)
      if (in_affine[s] && !reads_only_affine(tracked[s].form)) in_affine[s] = 0, changed = true;
  }

  // Places linear over GF(2): every operation on the way keeps XOR.
  std::vector<signed char> linear(g.size(), -1);
  std::vector<char> uses_doubling(g.size(), 0);
  std::vector<std::uint32_t> needs(g.size(), 0);
  for (Ref i = 0; i < g.size(); ++i) {
    const auto& node = g[i];
    if (!variant[i]) { linear[i] = 1; continue; }
    const auto good = [&](Ref ref) { return linear[ref] == 1; };
    bool ok = false;
    switch (node.op) {
      case Op::Input: ok = true; needs[i] = 1U << slot[i]; break;
      // At fixed width, doubling and multiplying by a power of two are
      // shifts. Other integer sums and products can carry between bits.
      case Op::Add: ok = node.a == node.b && good(node.a); break;
      case Op::Mul:
        ok = good(node.a) && g.is_const(node.b) && g[node.b].imm != 0 &&
             (g[node.b].imm & (g[node.b].imm - 1)) == 0;
        break;
      case Op::Xor: case Op::Concat: ok = good(node.a) && good(node.b); break;
      case Op::Not: case Op::Extract: case Op::ZeroExtend: case Op::SignExtend: ok = good(node.a); break;
      case Op::And: case Op::Or: ok = good(node.a) && good(node.b) && (!variant[node.a] || !variant[node.b]); break;
      case Op::Shl: case Op::Shr: case Op::Sar: case Op::Rol: case Op::Ror: ok = good(node.a) && !variant[node.b]; break;
      case Op::Select: ok = !variant[node.a] && good(node.b) && good(node.c); break;
      default: break;
    }
    linear[i] = ok;
    uses_doubling[i] = ok && (node.op == Op::Add || node.op == Op::Mul);
    for (const auto child : {node.a, node.b, node.c}) {
      if (child == kNone) continue;
      needs[i] |= needs[child];
      uses_doubling[i] |= uses_doubling[child];
    }
  }
  std::uint32_t in_bits = 0;
  for (unsigned s = 0; s < n; ++s)
    if (!in_affine[s] && linear[tracked[s].update] == 1) in_bits |= 1U << s;
  for (bool changed = true; changed;) {
    changed = false;
    for (unsigned s = 0; s < n; ++s)
      if ((in_bits >> s & 1) && (needs[tracked[s].update] & ~in_bits)) in_bits &= ~(1U << s), changed = true;
  }
  for (unsigned s = 0; s < n; ++s) {
    if (in_affine[s] || (in_bits >> s & 1)) continue;
    const auto& entry = tracked[s];
    if (!from_memory[entry.update]) return refuse(Reject::NoDomain);
    const auto& assignment = g[entry.update];
    const auto& update = assignment.op == Op::ZeroExtend ? g[assignment.a] : assignment;
    if (!l.stores.empty() || update.op != Op::Add ||
        (update.bits != 64 && (assignment.op != Op::ZeroExtend || update.bits != 32)))
      return refuse(Reject::MemoryCarried);
    const auto previous_value = [&](Ref ref) {
      const auto& node = g[ref];
      if (update.bits == 32) {
        if (node.op != Op::Extract || node.imm != 0 || node.bits != 32) return false;
        ref = node.a;
      }
      return slot[ref] == int(s);
    };
    auto previous = update.a, addend = update.b;
    if (previous_value(addend)) std::swap(previous, addend);
    const auto load = std::find(l.loads.begin(), l.loads.end(), addend);
    if (!previous_value(previous) || load == l.loads.end() || g[addend].bits != update.bits)
      return refuse(Reject::MemoryCarried);
    // The previous value must belong to this very register. Other sums may
    // share a read, but an accumulator feeding another cannot enter here.
    plan.sums_.push_back({entry.place, update.bits, unsigned(load - l.loads.begin())});
  }

  // The exit: a comparison of two affine values.
  auto condition = l.taken;
  bool negate = false;
  while (g[condition].op == Op::Not) condition = g[condition].a, negate = !negate;
  const auto& test = g[condition];
  const auto no_exit = from_memory[condition] ? Reject::MemoryExit : Reject::NoExit;
  if (test.op != Op::Eq && test.op != Op::Ult && test.op != Op::Slt) return refuse(no_exit);
  plan.exit_.op = test.op;
  plan.exit_.negate = negate;
  plan.exit_.bits = std::uint8_t(g[test.a].bits);
  analysis.visits = 0;
  // A single moving read compared with a round-invariant operand can supply
  // the stopping round. Register and address recurrences still need their
  // ordinary proofs below. Loads used by a carried accumulator keep their own path.
  if (test.op == Op::Eq && l.loads.size() == 1 && l.stores.empty() && !plan.scans_memory()) {
    const auto load = l.loads.front();
    if (variant[load]) {
      if (test.a == load && !variant[test.b]) plan.search_key_ = test.b;
      if (test.b == load && !variant[test.a]) plan.search_key_ = test.a;
    }
  }
  if (!plan.searches_memory() && (g[test.a].bits > 64 || !affine(analysis, test.a, g[test.a].bits, 1, plan.exit_.left) ||
      !affine(analysis, test.b, g[test.b].bits, 1, plan.exit_.right) || !reads_only_affine(plan.exit_.left) ||
      !reads_only_affine(plan.exit_.right)))
    return refuse(no_exit);

  // Memory. Every address must be affine in the places that are; a stored
  // value must not change between rounds, or be exactly what one read of the
  // round brought. A moving read can also feed the read-only accumulator
  // recognized above.
  const auto address_of = [&](Ref address, Linear& form) {
    analysis.visits = 0;
    return affine(analysis, address, 64, 1, form) && reads_only_affine(form);
  };
  for (const auto ref : l.loads) {
    Access access;
    access.bits = g[ref].bits;
    if (access.bits > 64 || access.bits % 8 || !address_of(g[ref].a, access.address)) return refuse(Reject::Memory);
    plan.loads_.push_back(std::move(access));
  }
  for (const auto& item : l.stores) {
    Access access;
    access.bits = item.bits;
    if (access.bits > 64 || access.bits % 8 || !address_of(item.address, access.address)) return refuse(Reject::Memory);
    if (!variant[item.value]) {
      access.value = item.value;
    } else {
      const auto found = std::find(l.loads.begin(), l.loads.end(), item.value);
      if (found == l.loads.end() || g[item.value].bits != item.bits) return refuse(Reject::Memory);
      access.carried = int(found - l.loads.begin());
    }
    plan.stores_.push_back(std::move(access));
  }

  // Fold a recurrence on ordinary memory itself. The composed graph must
  // identify one invariant address, its old value and an invariant operand.
  // No loop-carried register or exit may consume any intermediate word.
  if (l.stores.size() == 1 && l.loads.size() == 1 && plan.ordered_) {
    const auto load_ref = l.loads.front();
    const auto& load = g[load_ref];
    const auto& store = l.stores.front();
    const auto& update = g[store.value];
    const bool commutative = update.op == Op::Add || update.op == Op::Xor ||
                             update.op == Op::And || update.op == Op::Or;
    const auto operand = update.a == load_ref ? update.b : commutative && update.b == load_ref ? update.a : kNone;
    if ((commutative || update.op == Op::Sub) && operand != kNone && !variant[operand] &&
        load.imm == 0 && load.a == store.address && !variant[load.a] &&
        load.bits == store.bits && update.bits == store.bits) {
      std::array<bool, kMaxNodes> reads_word{};
      for (Ref i = 0; i < g.size(); ++i) {
        reads_word[i] = i == load_ref;
        for (const auto child : {g[i].a, g[i].b, g[i].c})
          if (child != kNone) reads_word[i] |= reads_word[child];
      }
      if (!reads_word[operand] && !reads_word[l.taken] &&
          std::none_of(tracked.begin(), tracked.end(), [&](const Tracked& place) { return reads_word[place.update]; })) {
        plan.word_update_ = update.op;
        plan.word_operand_ = operand;
      }
    }
  }

  // Renumber the forms over the affine places alone.
  std::vector<int> position(n, -1);
  for (unsigned s = 0; s < n; ++s)
    if (in_affine[s]) position[s] = int(plan.affine_.size()), plan.affine_.push_back(tracked[s]);
    else if (in_bits >> s & 1) {
      plan.bit_.push_back(tracked[s]);
      plan.binary_doubling_ |= uses_doubling[tracked[s].update] != 0;
    }
  const auto renumber = [&](Linear& form) {
    Linear out;
    out.k = form.k;
    out.symbols = std::move(form.symbols);
    for (unsigned s = 0; s < n; ++s)
      if (position[s] >= 0) out.c[position[s]] = form.c[s], out.read[position[s]] = form.read[s];
    form = std::move(out);
  };
  for (auto& entry : plan.affine_) renumber(entry.form);
  for (auto& access : plan.loads_) renumber(access.address);
  for (auto& access : plan.stores_) renumber(access.address);
  renumber(plan.exit_.left);
  renumber(plan.exit_.right);
  plan.reject_ = Reject::None;
  return plan;
}

// The regions `rounds` rounds leave, from where each access starts and how it
// moves. Stores that move together and tile one period are one region; every
// region a store writes must be apart from every other region and from every
// byte the law reads, so the order of the rounds stops mattering.
inline Plan::Decline Plan::lay_out(const Span* spans, std::uint64_t rounds, const std::uint64_t* value, const bool* ok,
                                   Region* out, unsigned& count) const {
  count = 0;
  if (!rounds) return Decline::FewRounds;
  const unsigned load_count = unsigned(loads_.size()), store_count = unsigned(stores_.size());
  constexpr auto top = ~std::uint64_t{0};
  const auto stride_of = [](const Span& span) {
    return span.step < 0 ? 0 - std::uint64_t(span.step) : std::uint64_t(span.step);
  };
  // Lowest address and length of what a stream of `bytes` wide accesses touches.
  const auto extent = [&](const Span& span, std::uint64_t bytes, std::uint64_t& low, std::uint64_t& length) {
    const auto travel = static_cast<unsigned __int128>(stride_of(span)) * (rounds - 1);
    if (travel > top - bytes) return false;
    length = std::uint64_t(travel) + bytes;
    if (span.step < 0 && span.first < std::uint64_t(travel)) return false;
    low = span.step < 0 ? span.first - std::uint64_t(travel) : span.first;
    return low <= top - length;
  };
  for (unsigned i = 0; i < load_count; ++i) {
    Region region;
    region.kind = Region::Read;
    if (!extent(spans[i], spans[i].bytes, region.address, region.bytes)) return Decline::Layout;
    out[count++] = region;
  }
  if (folds_fixed_word()) {
    const auto load = law_.loads.front();
    const auto& read = spans[0];
    const auto& store = spans[1];
    if (read.first != store.first || read.step || store.step || read.bytes != store.bytes ||
        read.first % read.bytes) return Decline::Layout;
    if (!ok[load] || !ok[word_operand_]) return Decline::Unreadable;
    const auto operand = value[word_operand_];
    auto word = value[load];
    switch (word_update_) {
      case Op::Add: word += operand * rounds; break;
      case Op::Sub: word -= operand * rounds; break;
      case Op::Xor: if (rounds & 1) word ^= operand; break;
      case Op::And: word &= operand; break;
      case Op::Or:  word |= operand; break;
      default: return Decline::Layout;
    }
    auto& result = out[0];
    result.kind = Region::Fill;
    result.folded_word = true;
    result.period = read.bytes;
    for (unsigned i = 0; i < read.bytes; ++i) result.pattern[i] = std::uint8_t(word >> (8 * i));
    return Decline::None;
  }
  std::array<unsigned, kMaxAccesses> moving;
  unsigned moving_count = 0;
  for (unsigned i = 0; i < store_count; ++i) {
    const auto& span = spans[load_count + i];
    const auto& access = stores_[i];
    if (span.step) { moving[moving_count++] = i; continue; }
    // The same bytes every round: one store of them is all the rounds.
    if (access.carried >= 0) return Decline::Layout;
    if (!ok[access.value]) return Decline::Unreadable;
    Region region;
    region.kind = Region::Fill;
    region.period = span.bytes;
    for (unsigned b = 0; b < span.bytes; ++b) region.pattern[b] = std::uint8_t(value[access.value] >> (8 * b));
    if (!extent(span, span.bytes, region.address, region.bytes)) return Decline::Layout;
    out[count++] = region;
  }
  std::sort(moving.begin(), moving.begin() + moving_count, [&](unsigned a, unsigned b) {
    const auto& x = spans[load_count + a];
    const auto& y = spans[load_count + b];
    return x.step != y.step ? x.step < y.step : x.first < y.first;
  });
  for (unsigned i = 0; i < moving_count;) {
    const auto& head = spans[load_count + moving[i]];
    const auto stride = stride_of(head);
    if (stride > kMaxPeriod) return Decline::Layout;
    const bool fill = stores_[moving[i]].carried < 0;
    Region region;
    region.kind = fill ? Region::Fill : Region::Copy;
    region.period = std::uint16_t(stride);
    std::uint64_t width = 0, shift = 0;
    for (const unsigned start = i; i < moving_count && width < stride; ++i) {
      const auto& span = spans[load_count + moving[i]];
      const auto& access = stores_[moving[i]];
      // The next store of the group must begin where the last one ended, with the same kind of value.
      if (span.step != head.step || span.first != head.first + width || (access.carried < 0) != fill ||
          span.bytes > stride - width)
        return Decline::Layout;
      if (fill) {
        if (!ok[access.value]) return Decline::Unreadable;
        for (unsigned b = 0; b < span.bytes; ++b)
          region.pattern[width + b] = std::uint8_t(value[access.value] >> (8 * b));
      } else {
        const auto& source = spans[access.carried];
        if (source.step != span.step || source.bytes != span.bytes) return Decline::Layout;
        if (i != start && span.first - source.first != shift) return Decline::Layout;
        shift = span.first - source.first;
      }
      width += span.bytes;
    }
    if (width != stride) return Decline::Layout;
    if (!extent(head, stride, region.address, region.bytes)) return Decline::Layout;
    if (!fill) {
      region.from = region.address - shift;
      if (region.from > top - region.bytes) return Decline::Layout;
    }
    out[count++] = region;
  }
  const auto meet = [](std::uint64_t a, std::uint64_t a_bytes, std::uint64_t b, std::uint64_t b_bytes) {
    return a < b + b_bytes && b < a + a_bytes;
  };
  for (unsigned s = 0; s < count; ++s) {
    const auto& store = out[s];
    if (store.kind == Region::Read) continue;
    if (store.kind == Region::Copy && meet(store.address, store.bytes, store.from, store.bytes)) return Decline::Layout;
    for (unsigned t = 0; t < count; ++t) {
      if (t == s) continue;
      const auto& other = out[t];
      if (meet(store.address, store.bytes, other.address, other.bytes)) return Decline::Layout;
      if (other.kind == Region::Copy && meet(store.address, store.bytes, other.from, other.bytes)) return Decline::Layout;
    }
  }
  return Decline::None;
}

template <class Read, class Write, class Memory>
unsigned Plan::resolve(Read&& read, Write&& write, Memory&& memory, unsigned limit, unsigned minimum, Decline* why,
                       unsigned canonical_cost, unsigned* short_exit_rounds) const {
  const auto decline = [why](Decline cause) {
    if (why) *why = cause;
    return 0U;
  };
  if (reject_ != Reject::None) return 0;
  if (limit < minimum) {
    if (short_exit_rounds) *short_exit_rounds = 0;
    return decline(Decline::FewRounds);
  }
  const auto& g = law_.graph;
  std::array<std::uint64_t, kMaxNodes> value;
  std::array<bool, kMaxNodes> ok;
  // Memory as it is now. A read that stays put keeps this value for every round; one that moves is not used.
  const auto now_in_memory = [&](std::uint64_t address, unsigned bits, std::uint32_t, std::uint64_t& out) {
    return memory.load(address, bits, out);
  };
  g.evaluate([&](Place place, std::uint64_t& out) { return read(place, out); }, now_in_memory, value.data(), ok.data());

  const unsigned n = unsigned(affine_.size());
  bool readable = true;
  const auto constant_of = [&](const Linear& form) {
    auto k = form.k;
    for (const auto& [scale, ref] : form.symbols) readable = readable && ok[ref], k += scale * value[ref];
    return k;
  };
  auto step_map = Affine::identity(n);
  std::array<std::uint64_t, kMaxPlaces + 1> x{};
  for (unsigned i = 0; i < n; ++i) {
    for (unsigned j = 0; j < n; ++j) step_map.at(i, j) = affine_[i].form.c[j];
    step_map.at(i, n) = constant_of(affine_[i].form);
    readable = readable && read(affine_[i].place, x[i]);
  }
  x[n] = 1;

  // The compared values as rows over the state, their change per round, and the change of that change.
  const auto row_of = [&](const Linear& form) {
    Row row{};
    for (unsigned j = 0; j < n; ++j) row[j] = form.c[j];
    row[n] = constant_of(form);
    return row;
  };
  const auto change = [&](const Row& row) {
    Row out{};
    for (unsigned c = 0; c <= n; ++c) {
      auto sum = c == n ? row[n] : 0;
      for (unsigned r = 0; r < n; ++r) sum += row[r] * step_map.at(r, c);
      out[c] = sum - row[c];
    }
    return out;
  };
  const auto at_state = [&](const Row& row) {
    std::uint64_t sum = 0;
    for (unsigned j = 0; j <= n; ++j) sum += row[j] * x[j];
    return sum;
  };
  const auto left = row_of(exit_.left), right = row_of(exit_.right);
  if (!readable) return decline(Decline::Unreadable);
  const auto mask = low_mask(exit_.bits);
  const auto left_step = change(left), right_step = change(right);
  for (const auto& row : {change(left_step), change(right_step)})
    for (unsigned c = 0; c <= n; ++c)
      if (row[c] & mask) return decline(Decline::NotFixedStep);
  const auto lv = at_state(left) & mask, ls = at_state(left_step) & mask;
  const auto rv = at_state(right) & mask, rs = at_state(right_step) & mask;

  constexpr auto forever = ~std::uint64_t{0};
  std::uint64_t taken = 0;
  if (searches_memory()) {
    taken = forever;  // the memory owner bounds the grant at the first stopping word below
  } else if (exit_.op == Op::Eq) {
    const auto gap = (lv - rv) & mask, closing = (ls - rs) & mask;
    if (!exit_.negate) {
      taken = gap ? 0 : closing ? 1 : forever;
    } else {
      const auto rounds = first_multiple(closing, 0 - gap, exit_.bits);
      taken = rounds ? *rounds : forever;
    }
  } else {
    if (ls && rs) return decline(Decline::MovingBound);
    const bool is_signed = exit_.op == Op::Slt;
    // left < right, read from whichever side moves.
    if (!rs) taken = rounds_in_order(exit_.negate ? Order::AboveOrEqual : Order::Below, is_signed, lv, ls, rv, exit_.bits);
    else taken = rounds_in_order(exit_.negate ? Order::BelowOrEqual : Order::Above, is_signed, rv, rs, lv, exit_.bits);
  }
  auto rounds = unsigned(std::min<std::uint64_t>(taken == forever ? taken : taken + 1, limit));
  if (rounds < minimum) {
    // limit already passed the minimum: the guest branch fixes the short horizon.
    if (short_exit_rounds) *short_exit_rounds = rounds;
    return decline(Decline::FewRounds);
  }

  // Memory: where each access starts and how it moves, how many rounds its
  // owner can make effective now, and the regions those rounds leave.
  std::array<Region, kMaxAccesses> regions;
  unsigned region_count = 0;
  std::uint64_t region_bytes = 0;
  bool stores_memory = false;
  if (touches_memory()) {
    std::array<Span, kMaxAccesses> spans;
    unsigned span_count = 0;
    for (const auto* list : {&loads_, &stores_})
      for (const auto& access : *list) {
        const auto row = row_of(access.address);
        const auto step = change(row);
        const auto bend = change(step);
        for (unsigned c = 0; c <= n; ++c)
          if (bend[c]) return decline(Decline::NotFixedStep);
        spans[span_count++] = {at_state(row), std::int64_t(at_state(step)), std::uint16_t(access.bits / 8), list == &stores_};
      }
    if (!readable) return decline(Decline::Unreadable);
    for (const auto& sum : sums_) {
      const auto& span = spans[sum.load];
      if (span.step != span.bytes && span.step != -std::int64_t(span.bytes))
        return decline(Decline::Layout);
    }
    if (searches_memory()) {
      const auto& span = spans[0];
      if (span.step != span.bytes && span.step != -std::int64_t(span.bytes)) return decline(Decline::Layout);
      if (!ok[search_key_]) return decline(Decline::Unreadable);
      const auto answer = search(memory, span, value[search_key_], exit_.negate, rounds, 0);
      if (answer.rounds < minimum) {
        if (!answer.found) return decline(Decline::Guard);
        if (short_exit_rounds) *short_exit_rounds = answer.rounds;
        return decline(Decline::FewRounds);
      }
      rounds = answer.rounds;
    }
    // The last round runs as written and must be among the admitted ones: it
    // is the round that leaves the flags and the temporaries right, so it has
    // to complete. A round that would fault is then entered by ordinary
    // execution, with everything as the round before it left it.
    const auto admitted = memory.admit(spans.data(), span_count, rounds);
    if (admitted < minimum) return decline(Decline::Guard);
    rounds = std::min(rounds, admitted);
    if (const auto cause = lay_out(spans.data(), rounds - 1, value.data(), ok.data(), regions.data(), region_count);
        cause != Decline::None)
      return decline(cause);
    for (unsigned i = 0; i < region_count; ++i) {
      region_bytes += regions[i].bytes;
      stores_memory = stores_memory || regions[i].kind != Region::Read;
    }
  }
  const std::uint64_t skipped = rounds - 1;

  // A power costs squarings; the rounds it replaces must cost more. The
  // estimate is in nanoseconds of this code as measured (see the scalability
  // test): reading the law, then one matrix product per squaring; for memory,
  // each region, each page of it and its bytes.
  const unsigned bit_width = unsigned(bit_.size()) * 64;
  const std::uint64_t squarings = 2 * (64 - unsigned(__builtin_clzll(skipped | 1)));
  const std::uint64_t cost = 250 + 12 * g.size() + std::uint64_t(n + 1) * (n + 1) * (n + 1) * squarings +
      (bit_width ? std::uint64_t(bit_width + 1) * g.size() * 3 + std::uint64_t(bit_width) * bit_width * (bit_width / 64) * squarings / 4 : 0) +
      (region_count ? 200 + 120 * std::uint64_t(region_count) + region_bytes / 4096 * 60 + region_bytes / 8 : 0) +
      2 * skipped * sums_.size();
  if (cost > skipped * std::max<std::uint32_t>(law_.steps, 1) * canonical_cost) return decline(Decline::NotWorth);

  if constexpr (std::is_same_v<std::decay_t<Memory>, Binding>) {
    // c[j] for j<n is fixed by this immutable plan. Only the last
    // column depends on the state bound to the lane.
    const auto lane = memory.lane;
    for (unsigned i = 0; i < n; ++i) {
      memory.columns.x[i][lane] = x[i];
      memory.columns.delta[i][lane] = step_map.at(i, n);
      step_map.at(i, n) = 0;
    }
    if (!lane) memory.linear = step_map;
    return rounds;
  }

  std::array<std::uint64_t, kMaxPlaces> after{};
  if (n) step_map.power(skipped).apply(x.data(), after.data());

  std::array<std::uint64_t, kMaxPlaces> bits_after{};
  if (bit_width) {
    // The map is linear by construction; its matrix is read off the law
    // itself, one basis bit at a time, with everything that stays at its value.
    std::array<std::uint64_t, kMaxPlaces> probe{}, base{}, image{};
    const auto run = [&](std::uint64_t* out) {
      g.evaluate([&](Place place, std::uint64_t& result) {
                   for (unsigned i = 0; i < bit_.size(); ++i)
                     if (bit_[i].place == place) { result = probe[i]; return true; }
                   return read(place, result);
                 }, now_in_memory, value.data(), ok.data());
      bool good = true;
      for (unsigned i = 0; i < bit_.size(); ++i) good = good && ok[bit_[i].update], out[i] = value[bit_[i].update];
      return good;
    };
    BitMap round(bit_width);
    if (!run(base.data())) return decline(Decline::Unreadable);
    for (unsigned i = 0; i < bit_.size(); ++i) round.constant()[i] = base[i];
    for (unsigned b = 0; b < bit_width; ++b) {
      probe[b / 64] = std::uint64_t{1} << (b % 64);
      if (!run(image.data())) return decline(Decline::Unreadable);
      probe[b / 64] = 0;
      for (unsigned i = 0; i < bit_.size(); ++i) round.image(b)[i] = image[i] ^ base[i];
    }
    std::array<std::uint64_t, kMaxPlaces> now{};
    for (unsigned i = 0; i < bit_.size(); ++i)
      if (!read(bit_[i].place, now[i])) return decline(Decline::Unreadable);
    round.power(skipped).apply(now.data(), bits_after.data());
  }

  // Stage all values before publishing any. A later unreadable stream can
  // still refuse after an earlier stream has already yielded its sum.
  std::array<std::uint64_t, kMaxPlaces> sums_after;
  for (unsigned i = 0; i < sums_.size(); ++i) {
    const auto& sum = sums_[i];
    std::uint64_t initial = 0, amount = 0;
    if (!read(sum.place, initial) || !memory.sum_words(regions[sum.load], sum.bits / 8, amount))
      return decline(Decline::Unreadable);
    sums_after[i] = (initial + amount) & low_mask(sum.bits);
  }

  // Memory first: if its owner does not take the regions, no register moves.
  if (stores_memory && !memory.collapse(regions.data(), region_count)) return decline(Decline::Guard);

  for (unsigned i = 0; i < n; ++i) {
    const auto low = low_mask(affine_[i].bits);
    const auto result = affine_[i].upper == Upper::Whole ? after[i]
        : affine_[i].upper == Upper::Zero ? after[i] & low : (x[i] & ~low) | (after[i] & low);
    write(affine_[i].place, result);
  }
  for (unsigned i = 0; i < bit_.size(); ++i) write(bit_[i].place, bits_after[i]);
  for (unsigned i = 0; i < sums_.size(); ++i) write(sums_[i].place, sums_after[i]);
  return rounds;
}

// The scalar plan already proved that bit_ is closed and linear over GF(2)
// up to a constant. Require equality of every external input in its backward
// slice. In particular, masks and variable shift counts may not differ. This
// lets one matrix serve the entire group, including different exit rounds.
inline bool Plan::project_bit_lanes(Wave& w, const AffineLanes& columns, unsigned count) const {
  if (bit_.empty() || bit_.size()>2 || !columns.levels) return false;
  const auto& g = law_.graph;
  const unsigned words = unsigned(bit_.size()), width = 64 * words;
  std::array<bool,kMaxNodes> used{};
  for (const auto& b:bit_) {
    if (b.place.space!=Space::Register || b.place.index>=16 || b.place.bits!=64) return false;
    used[b.update]=true;
  }
  for (unsigned i=unsigned(g.size());i--;) if (used[i]) {
    const auto& node=g[i];
    for (auto child:{node.a,node.b,node.c}) if (child!=kNone) used[child]=true;
    if (node.op!=Op::Input) continue;
    const auto p=Place::from_key(node.imm);
    if (p.space!=Space::Register || p.index>=16) return false;
    bool projected=false;
    for (const auto& b:bit_) projected|=p==b.place;
    if (projected) continue;
    for (const auto& b:bit_) if (p.index==b.place.index) return false;
    for (const auto& a:affine_) if (p.index==a.place.index) return false;
    for (unsigned j=1;j<count;++j)
      if (w.states[j][p.index]!=w.states[0][p.index]) return false;
  }
  using Pair=std::array<std::uint64_t,2>;
  std::array<std::uint64_t,kMaxNodes> values{};
  std::array<bool,kMaxNodes> ok{};
  Pair probe{},base{},image{};
  const auto evaluate=[&](Pair& out) {
    g.evaluate([&](Place p,std::uint64_t& dest){
      if(p.space!=Space::Register || p.index>=16) return false;
      for(unsigned i=0;i<words;++i)
        if(p==bit_[i].place){dest=probe[i];return true;}
      dest=w.states[0][p.index];return true;
    },[](auto,auto,auto,auto&){return false;},values.data(),ok.data());
    for(unsigned i=0;i<words;++i) {
      if(!ok[bit_[i].update])return false;
      out[i]=values[bit_[i].update];
    }
    return true;
  };
  if(!evaluate(base))return false;
  BitMap square(width);
  for(unsigned i=0;i<words;++i)square.constant()[i]=base[i];
  for(unsigned b=0;b<width;++b) {
    probe[b/64]=std::uint64_t{1}<<(b%64);
    if(!evaluate(image))return false;
    probe[b/64]=0;
    for(unsigned i=0;i<words;++i)square.image(b)[i]=image[i]^base[i];
  }
  std::array<Pair,AffineLanes::width> state{};
  for(unsigned j=0;j<count;++j)
    for(unsigned i=0;i<words;++i)state[j][i]=w.states[j][bit_[i].place.index];
  for(unsigned level=0;level<columns.levels;++level) {
    for(unsigned j=0;j<count;++j) if(((columns.rounds[j]-1)>>level)&1u) {
      Pair tmp{};
      square.apply(state[j].data(),tmp.data());
      state[j]=tmp;
    }
    if(level+1<columns.levels)square=square.after(square);
  }
  for(unsigned j=0;j<count;++j)
    for(unsigned i=0;i<words;++i)w.states[j][bit_[i].place.index]=state[j][i];
  return true;
}

inline bool Plan::resolve_lanes(Wave& w, unsigned count, unsigned limit, unsigned cost,
                                unsigned* declined_lane) const {
  if (declined_lane) *declined_lane = count;
  if (count < 2 || count > AffineLanes::width || limit < 4 || !resolvable() ||
      touches_memory() || !sums_.empty() || bit_.size()>2 || affine_.empty()) return false;
  for (const auto& a : affine_)
    if (a.place.space != Space::Register || a.place.index >= 16) return false;
  Binding b;
  auto& c = b.columns;
  for (unsigned j = 0; j < count; ++j) {
    b.lane = j;
    const auto read = [&](Place p, std::uint64_t& value) {
      if (p.space != Space::Register || p.index >= 16) return false;
      value = w.states[j][p.index];
      return true;
    };
    c.rounds[j] = resolve(read, [](Place, std::uint64_t){}, b, limit, 4, nullptr, cost);
    if (!c.rounds[j]) {
      // Binding has not projected any state yet. The caller can retry a subset.
      if (declined_lane) *declined_lane = j;
      return false;
    }
  }
  if (!c.project(b.linear, count)) return false;
  if (!bit_.empty()) {
    if (!project_bit_lanes(w,c,count)) return false;
    // The affine and the bit maps each have one square per level.
    c.squares *= 2;
    c.independent_squares *= 2;
  }
  for (unsigned i = 0; i < affine_.size(); ++i) {
    const auto& a = affine_[i];
    const auto low = low_mask(a.bits);
    for (unsigned j = 0; j < count; ++j) {
      auto& x = w.states[j][a.place.index];
      x = a.upper == Upper::Whole ? c.x[i][j] :
          (a.upper == Upper::Keep ? x & ~low : 0) | (c.x[i][j] & low);
    }
  }
  w.rounds = c.rounds;
  w.mask = c.mask;
  w.squares = c.squares;
  w.independent_squares = c.independent_squares;
  w.levels = c.levels;
  return true;
}

template <class Registers, class Memory>
unsigned Plan::resolve_ordered(Registers& tail, Memory& memory, unsigned limit, unsigned minimum,
                               Decline& why, unsigned* short_exit_rounds) const {
  const auto decline = [&](Decline reason) {
    why = reason;
    return 0U;
  };
  // Keep staging and the work before the next scheduler boundary bounded.
  constexpr unsigned max_rounds = 256;
  limit = std::min(limit, max_rounds);
  if (!ordered_ || limit < minimum) {
    if (short_exit_rounds) *short_exit_rounds = 0;
    return decline(Decline::FewRounds);
  }

  auto current = tail;
  auto previous = current;
  std::size_t previous_prefix = 0;
  std::array<std::uint64_t, kMaxNodes> values;
  std::array<bool, kMaxNodes> ok;
  for (unsigned round = 0; round < limit; ++round) {
    const auto prefix = memory.size();
    unsigned stored = 0;
    bool stores_valid = true;
    const auto store_until = [&](unsigned end) {
      while (stores_valid && stored < end) {
        const auto& store = law_.stores[stored++];
        if (!ok[store.address] || !ok[store.value] ||
            !memory.store(values[store.address], store.bits / 8, values[store.value]))
          stores_valid = false;
      }
      return stores_valid;
    };
    law_.graph.evaluate(
        [&](Place place, std::uint64_t& out) {
          if (place.space != Space::Register || place.index >= current.size()) return false;
          out = current[place.index];
          return true;
        },
        [&](std::uint64_t address, unsigned bits, unsigned earlier_stores, std::uint64_t& out) {
          return store_until(earlier_stores) && memory.load(address, bits / 8, out);
        },
        values.data(), ok.data());
    if (!ok[law_.taken] ||
        std::any_of(law_.loads.begin(), law_.loads.end(), [&](Ref ref) { return !ok[ref]; }) ||
        !store_until(unsigned(law_.stores.size())) ||
        std::any_of(law_.assigns.begin(), law_.assigns.end(), [&](const Assign& item) {
          return item.place.space == Space::Register && !ok[item.value];
        })) {
      // The previous validated round can still be run canonically, leaving
      // the first failing round to the interpreter after this dispatch.
      if (round < minimum || !memory.commit(previous_prefix)) return decline(Decline::Guard);
      tail = previous;
      return round;
    }
    if (round + 1 == limit || !values[law_.taken]) {
      if (round + 1 < minimum) {
        if (short_exit_rounds) *short_exit_rounds = round + 1;
        return decline(Decline::FewRounds);
      }
      if (!memory.commit(prefix)) return decline(Decline::Guard);
      tail = current;
      return round + 1;
    }
    previous = current;
    previous_prefix = prefix;
    for (const auto& item : law_.assigns)
      if (item.place.space == Space::Register) current[item.place.index] = values[item.value];
  }
  return decline(Decline::FewRounds);
}

}  // namespace mundo_x::laplace
