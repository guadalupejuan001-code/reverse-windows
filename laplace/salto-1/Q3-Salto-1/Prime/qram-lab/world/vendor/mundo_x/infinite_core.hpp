#pragma once

#include "infinite_address.hpp"
#include "pauli_observer.hpp"
#include "ether_core.hpp"
#include "qram_state.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace mundo_x_qram {

// A rule-defined register with finite Clifford modifications. Addresses are
// decimal strings, not a fixed-width integer domain. Untouched sites follow
// |0> or independent Bell pairs (2k,2k+1), and finite Pauli queries on that
// background are evaluated analytically without allocating those sites.
//
// Each materialized component owns the user's CompactCore. Tensor products
// join current states directly; no growing gate history, statevector, external
// simulator, branch pruning, or numerical tolerance is used. "Exact" refers
// to signed stabilizer algebra, which represents a pure state up to global
// phase. A shared Ether frame defines |Psi> = U_Ether |phi>: components store
// finite modifications of phi and physical operations are conjugated into
// that frame. Only the supported global Clifford layers have infinite support;
// this does not provide arbitrary non-Clifford states or infinite resources.
class InfiniteCore {
 public:
  enum class Background { Zero, BellPairs };

  struct Limits {
    std::size_t max_active_qubits = 4096;
    std::size_t max_component_qubits = 1024;
    // Sum of committed CompactCore::state_bytes() payloads. Not process RAM:
    // indices, strings, allocator/capacity overhead, observer scratch, and
    // transactional copies and tensor temporaries are excluded.
    std::size_t max_state_bytes = std::size_t{64} * 1024 * 1024;
    std::size_t max_address_digits = 4096;
    std::size_t max_query_terms = 4096;
    // Independent finite work budgets for the global frame and its local cone.
    // Fixed-size probz/measurement bypass max_query_terms, but not these caps.
    std::size_t max_ether_rules = 4096;
    std::size_t max_ether_query_sites = 4096;
    std::size_t max_qram_configurations = 4096;
  };

  // C=CX, D=CZ. H/S/X/Y/Z are single-qubit operations with an empty second
  // address. T promotes its finite support into the QRAM world region.
  struct Gate { char op; std::string first, second; };
  struct Term { std::string address; char axis; };
  struct Stats {
    std::size_t active_qubits = 0;
    std::size_t components = 0;
    std::size_t largest_component = 0;
    std::size_t tableau_bytes = 0;
    // Logical canonical address text counted once per active id, excluding
    // the separate copies held by component/index containers and their RAM.
    std::size_t address_bytes = 0;
    std::uint64_t revision = 0;
    std::size_t ether_rules = 0;
    std::size_t qram_sites = 0, qram_configurations = 0;

    bool operator==(const Stats& other) const {
      return active_qubits == other.active_qubits &&
             components == other.components &&
             largest_component == other.largest_component &&
             tableau_bytes == other.tableau_bytes &&
             address_bytes == other.address_bytes && revision == other.revision &&
             ether_rules == other.ether_rules && qram_sites == other.qram_sites &&
             qram_configurations == other.qram_configurations;
    }
    bool operator!=(const Stats& other) const { return !(*this == other); }
  };

  // Snapshot text is an ASCII MXI1: (empty frame) or MXI2: (nonempty frame)
  // envelope around a little-endian current state. MXI2 adds an Ether rule
  // count and rule bytes after the portable RNG, before the components.
  // Limits are deliberately not imported: the receiving owner sets them.
  static constexpr std::size_t max_snapshot_bytes = std::size_t{16} * 1024 * 1024;

  explicit InfiniteCore(Background background = Background::Zero)
      : InfiniteCore(background, Limits{}) {}

  InfiniteCore(Background background, const Limits& limits)
      : background_(background), limits_(limits) {
    if (background != Background::Zero && background != Background::BellPairs)
      throw std::invalid_argument("unknown infinite-register background");
    if (limits.max_address_digits == 0)
      throw std::invalid_argument("address digit budget must be positive");
    // Zero materialization/query budgets are allowed: the background still
    // has a definition, and supported fixed-size queries can still read it.
    state_ = std::make_shared<State>();
  }

  // Copies share immutable committed states. Writers detach their metadata
  // and only the components they mutate; independent copies retain their RNG.
  InfiniteCore(const InfiniteCore&) = default;
  InfiniteCore& operator=(const InfiniteCore&) = default;
  InfiniteCore(InfiniteCore&&) noexcept = default;
  InfiniteCore& operator=(InfiniteCore&&) noexcept = default;

  Background background() const { return background_; }
  const Limits& limits() const { return limits_; }
  std::size_t ether_rule_count() const noexcept { return state_->ether.rule_count(); }
  EtherCore::Stats ether_stats() const {
    auto out = ether_query_stats_;
    out.rules = ether_rule_count();
    return out;
  }
  void h_all() { apply_global_rule(EtherCore::Rule::HAll); }
  void cz_neighbors() { apply_global_rule(EtherCore::Rule::CZNeighbors); }

  Stats stats() const {
    Stats out;
    out.active_qubits = state_->locations.size();
    out.components = state_->components.size();
    for (const auto& component : state_->components)
      out.largest_component = std::max(out.largest_component, component->ids.size());
    out.tableau_bytes = state_->tableau_bytes;
    out.address_bytes = state_->address_bytes;
    out.revision = state_->revision;
    out.ether_rules = state_->ether.rule_count();
    if (state_->qram) {
      out.qram_sites = state_->qram->sites();
      out.qram_configurations = state_->qram->configurations();
      out.active_qubits += out.qram_sites;
      out.largest_component = std::max(out.largest_component, out.qram_sites);
      ++out.components;
    }
    return out;
  }

  std::string snapshot() const {
    if (state_->qram) throw std::logic_error("MXI1/MXI2 cannot encode the active QRAM region");
    std::size_t bytes = 1 + 8 + 8 + 8 + PortableRng::word_count * 8;
    const bool framed = ether_rule_count() != 0;
    if (framed) {
      bytes = checked_add(bytes, 8, "snapshot Ether dimensions overflow");
      bytes = checked_add(bytes, ether_rule_count(), "snapshot Ether dimensions overflow");
    }
    for (const auto& component : state_->components) {
      bytes = checked_add(bytes, 8, "snapshot dimensions overflow");
      for (const auto& id : component->ids) {
        bytes = checked_add(bytes, 8, "snapshot dimensions overflow");
        bytes = checked_add(bytes, id.size(), "snapshot dimensions overflow");
      }
      bytes = checked_add(bytes, component->core.state_bytes(),
                          "snapshot dimensions overflow");
    }
    if (bytes > (max_snapshot_bytes - 5) / 2)
      throw std::length_error("snapshot exceeds 16 MiB transport budget");
    HexWriter out(bytes, framed);
    out.byte(background_ == Background::Zero ? 0 : 1);
    out.u64(state_->revision);
    out.u64(state_->components.size());
    out.u64(state_->rng.position);
    for (const auto word : state_->rng.words) out.u64(word);
    if (framed) {
      out.u64(ether_rule_count());
      for (const auto rule : state_->ether.rules()) out.byte(static_cast<std::uint8_t>(rule));
    }
    for (const auto& component : state_->components) {
      out.u64(component->ids.size());
      for (const auto& id : component->ids) {
        out.u64(id.size());
        for (const auto ch : id) out.byte(static_cast<std::uint8_t>(ch));
      }
      const auto packed = component->core.packed_state();
      for (const auto sign : packed.signs) out.byte(sign);
      for (const auto word : packed.x) out.u64(word);
      for (const auto word : packed.z) out.u64(word);
    }
    return std::move(out.text);
  }

  // Decoding checks sizes and the consumer's budgets before each allocation,
  // then validates signs, unused bits, commutation, rank, unique canonical
  // addresses, complete Bell pairs, and the complete portable RNG state.
  static InfiniteCore from_snapshot(const std::string& saved, const Limits& limits) {
    HexReader input(saved);
    const auto background = input.byte();
    if (background > 1) throw std::invalid_argument("invalid snapshot background");
    InfiniteCore result(background == 0 ? Background::Zero : Background::BellPairs, limits);
    auto& state = *result.state_;
    state.revision = input.u64();
    const auto count = input.size();
    if (count > limits.max_active_qubits)
      throw std::length_error("snapshot exceeds active qubit materialization budget");
    state.rng.position = input.size();
    for (auto& word : state.rng.words) word = input.u64();
    state.rng.validate();
    if (input.framed) {
      const auto rules = input.size();
      if (rules == 0) throw std::invalid_argument("MXI2 requires a nonempty Ether frame");
      if (rules > limits.max_ether_rules)
        throw std::length_error("snapshot Ether rule budget exceeded");
      input.require(rules);
      EtherCore::Rule first = EtherCore::Rule::HAll;
      for (std::size_t i = 0; i < rules; ++i) {
        const auto value = input.byte();
        if (value > 1) throw std::invalid_argument("unknown snapshot Ether rule");
        if (i == 0) first = static_cast<EtherCore::Rule>(value);
        else if (value != (static_cast<unsigned>(first) ^ (i & 1U)))
          throw std::invalid_argument("Ether snapshot contains uncancelled adjacent rules");
      }
      state.ether.restore_rule_run(first, rules, limits.max_ether_rules);
    }
    // Every component needs at least its count, one address length/digit,
    // and one 17-byte tableau. This check precedes metadata reservation.
    if (count > input.remaining() / 34)
      throw std::invalid_argument("truncated snapshot components");
    state.components.reserve(count);
    for (std::size_t index = 0; index < count; ++index) {
      const auto n = input.size();
      if (n == 0) throw std::invalid_argument("snapshot component is empty");
      const auto active = checked_add(state.locations.size(), n, "snapshot qubit count overflow");
      const auto payload = checked_add(state.tableau_bytes, tableau_bytes(n),
                                       "snapshot tableau size overflow");
      result.check_resources(active, n, payload);
      // Bounds below are independent of any advertised vector dimensions.
      input.require(checked_add(tableau_bytes(n), n * 8, "snapshot size overflow"));
      std::vector<std::string> ids;
      ids.reserve(n);
      for (std::size_t q = 0; q < n; ++q) {
        const auto digits = input.size();
        if (digits == 0 || digits > limits.max_address_digits)
          throw std::length_error("snapshot address digit budget exceeded");
        auto id = input.string(digits);
        if (result.canonical(id) != id)
          throw std::invalid_argument("snapshot address is not canonical");
        if (!state.locations.emplace(id, Location{index, q}).second)
          throw std::invalid_argument("snapshot contains duplicate addresses");
        state.address_bytes = checked_add(state.address_bytes, digits,
                                          "snapshot address text overflows");
        ids.push_back(std::move(id));
      }
      const auto words = n / 64 + (n % 64 != 0);
      input.require(tableau_bytes(n));
      CompactCore::PackedState packed;
      packed.qubits = n;
      packed.signs.resize(n);
      packed.x.resize(n * words);
      packed.z.resize(n * words);
      for (auto& sign : packed.signs) sign = input.byte();
      for (auto& word : packed.x) word = input.u64();
      for (auto& word : packed.z) word = input.u64();
      auto core = CompactCore::from_packed_state(packed);
      state.components.push_back(std::make_shared<Component>(std::move(ids), std::move(core)));
      state.tableau_bytes = payload;
    }
    if (input.remaining() != 0)
      throw std::invalid_argument("snapshot has trailing data");
    if (result.background_ == Background::BellPairs) {
      for (const auto& item : state.locations) {
        const auto partner = state.locations.find(infinite_detail::partner_address(item.first));
        if (partner == state.locations.end() ||
            partner->second.component != item.second.component)
          throw std::invalid_argument("snapshot splits an implicit Bell pair");
      }
    }
    return result;
  }

  void restore(const std::string& saved) {
    auto candidate = from_snapshot(saved, limits_);
    *this = std::move(candidate);
  }

  // A whole batch commits once. Any bad syntax, unsupported operation,
  // impossible allocation, or exceeded budget discards all candidate changes.
  // Successful batches do not retain the input or a replay history.
  void apply(const std::vector<Gate>& gates) {
    if (gates.empty()) return;
    const auto normalized = normalize_gates(gates);
    require_next_revision();
    auto candidate = std::make_shared<State>(*state_);
    for (const auto& gate : normalized) apply_physical_gate(*candidate, gate);
    ++candidate->revision;
    state_.swap(candidate);
  }

  // Finite Hermitian Pauli products only. Duplicate canonical addresses are
  // rejected rather than silently interpreting noncommuting X/Y products.
  // All input is validated before an early zero result is returned. Queries
  // create only temporary observer data and never materialize the background.
  double expectation(const std::vector<Term>& terms, int sign = 1) const {
    return expectation_cached(terms, sign, nullptr);
  }

 private:
  // Scoped to one locked observation. No cache survives mutation, restore or
  // a failed request, and independent owners never share mutable observers.
  struct ObserverCache {
    std::vector<std::unique_ptr<mundo_x_qram_bridge::PauliObserver>> slots;
    std::size_t builds = 0, payload_bytes = 0;
  };
  friend class InfiniteSession;

  double expectation_cached(const std::vector<Term>& terms, int sign,
                            ObserverCache* observers) const {
    if (sign != 1 && sign != -1)
      throw std::invalid_argument("Pauli sign must be +1 or -1");
    if (terms.size() > limits_.max_query_terms)
      throw std::length_error("Pauli query term budget exceeded");
    if (ether_rule_count() != 0) {
      // Ether validates every axis/address/alias before evaluation. Do not
      // allocate a second normalized input tree that this route never reads.
      const auto pulled = pull_pauli(*state_, terms, sign);
      const auto answer = frame_expectation(*state_, pulled, observers);
      ether_query_stats_ = pulled.stats;
      return answer;
    }
    TermMap normalized;
    for (const auto& term : terms) {
      if (term.axis != 'I' && term.axis != 'X' && term.axis != 'Y' && term.axis != 'Z')
        throw std::invalid_argument("Pauli axis must be I, X, Y or Z");
      auto address = canonical(term.address);
      if (!normalized.emplace(std::move(address), term.axis).second)
        throw std::invalid_argument("duplicate canonical address in Pauli query");
    }

    return raw_expectation(*state_, normalized, sign, observers);
  }

 public:
  // Fixed-size Z queries bypass max_query_terms. The empty-frame fast path
  // avoids sparse-term allocation; a frame still enforces cone/address caps.
  double probability_one(const std::string& address) const {
    const auto id = canonical(address);
    if (ether_rule_count() == 0) return probability_one(*state_, id);
    const auto pulled = pull_pauli(*state_, {{id, 'Z'}});
    const auto answer = (1.0 - frame_expectation(*state_, pulled)) * 0.5;
    ether_query_stats_ = pulled.stats;
    return answer;
  }

  CompactCore::ZMeasurement measure_z(const std::string& address) {
    const auto id = canonical(address);
    if (state_->qram) return measure_qram(id, false, false);
    if (ether_rule_count() != 0) return measure_framed(id, false, false);
    const double probability = probability_one(*state_, id);
    if (probability != 0.5)
      return {probability == 1.0, 1.0, false};
    require_next_revision();
    auto candidate = std::make_shared<State>(*state_); // Includes an RNG copy.
    const auto location = materialize(*candidate, id);
    auto& component = mutable_component(*candidate, location.component);
    const bool outcome_one = (candidate->rng() & 1U) != 0;
    component.core.measure_z_forced(location.qubit, outcome_one);
    const CompactCore::ZMeasurement outcome{outcome_one, 0.5, true};
    ++candidate->revision;
    state_.swap(candidate); // RNG is consumed only by a committed projection.
    return outcome;
  }

  // Return the requested branch's probability before projection. An impossible
  // branch throws, deterministic possible branches are no-ops, and no forced
  // measurement consumes RNG output.
  double force_measure_z(const std::string& address, bool outcome_one) {
    const auto id = canonical(address);
    if (state_->qram) return measure_qram(id, true, outcome_one).probability;
    if (ether_rule_count() != 0) return measure_framed(id, true, outcome_one).probability;
    const double one = probability_one(*state_, id);
    const double probability = outcome_one ? one : 1.0 - one;
    if (probability == 0.0)
      throw std::invalid_argument("requested Z measurement outcome is impossible");
    if (probability == 1.0) return 1.0;
    require_next_revision();
    auto candidate = std::make_shared<State>(*state_);
    const auto location = materialize(*candidate, id);
    mutable_component(*candidate, location.component).core.measure_z_forced(
        location.qubit, outcome_one);
    ++candidate->revision;
    state_.swap(candidate);
    return probability;
  }

  void seed(std::uint64_t value) {
    auto candidate = std::make_shared<State>(*state_);
    candidate->rng.seed(value);
    state_.swap(candidate); // Seeding is not a quantum-state revision.
  }

  // Release complete components only when their state equals the selected
  // background exactly (all independent background generators have +1
  // expectation). No approximate split or reset is performed. Return the
  // number of released qubits; physical observables and RNG remain unchanged.
  std::size_t compact_background() {
    std::vector<bool> release(state_->components.size(), false);
    std::size_t released = 0;
    for (std::size_t i = 0; i < state_->components.size(); ++i) {
      if (matches_background(*state_, i)) {
        release[i] = true;
        released += state_->components[i]->ids.size();
      }
    }
    if (released == 0) return 0;
    require_next_revision();
    auto candidate = std::make_shared<State>(*state_);
    for (std::size_t i = release.size(); i-- > 0;) {
      if (!release[i]) continue;
      const auto& component = candidate->components[i];
      candidate->tableau_bytes -= component->core.state_bytes();
      for (const auto& id : component->ids) {
        candidate->address_bytes -= id.size();
        candidate->locations.erase(id);
      }
      erase_slot(*candidate, i);
    }
    ++candidate->revision;
    state_.swap(candidate);
    return released;
  }

 private:
  // Same MT19937-64 algorithm and seed/output sequence as std::mt19937_64.
  // Its explicit state makes snapshots portable between libstdc++ and libc++
  // without relying on their implementation-dependent stream representations.
  struct PortableRng {
    using Standard = std::mt19937_64;
    static constexpr std::size_t word_count = Standard::state_size;
    std::array<std::uint64_t, word_count> words{};
    std::size_t position = word_count;
    PortableRng() { seed(42); }
    void seed(std::uint64_t value) {
      words[0] = value;
      for (std::size_t i = 1; i < word_count; ++i)
        words[i] = Standard::initialization_multiplier *
            (words[i - 1] ^ (words[i - 1] >> (Standard::word_size - 2))) + i;
      position = word_count;
    }
    void validate() const {
      if (position > word_count)
        throw std::invalid_argument("snapshot RNG position is invalid");
      std::uint64_t any = 0;
      for (const auto word : words) any |= word;
      if (any == 0) throw std::invalid_argument("snapshot RNG state is zero");
    }
    std::uint64_t operator()() {
      if (position == word_count) {
        constexpr auto lower = (std::uint64_t{1} << Standard::mask_bits) - 1;
        for (std::size_t i = 0; i < word_count; ++i) {
          const auto joined = (words[i] & ~lower) |
                              (words[(i + 1) % word_count] & lower);
          words[i] = words[(i + Standard::shift_size) % word_count] ^
                     (joined >> 1) ^ ((joined & 1) ? Standard::xor_mask : 0);
        }
        position = 0;
      }
      auto value = words[position++];
      value ^= (value >> Standard::tempering_u) & Standard::tempering_d;
      value ^= (value << Standard::tempering_s) & Standard::tempering_b;
      value ^= (value << Standard::tempering_t) & Standard::tempering_c;
      value ^= value >> Standard::tempering_l;
      return value;
    }
  };

  struct HexWriter {
    std::string text;
    explicit HexWriter(std::size_t bytes, bool framed)
        : text(framed ? "MXI2:" : "MXI1:") { text.reserve(5 + 2 * bytes); }
    void byte(std::uint8_t value) {
      constexpr char digits[] = "0123456789abcdef";
      text.push_back(digits[value >> 4]); text.push_back(digits[value & 15]);
    }
    void u64(std::uint64_t value) {
      for (unsigned i = 0; i < 8; ++i) { byte(static_cast<std::uint8_t>(value)); value >>= 8; }
    }
  };

  struct HexReader {
    const std::string& text;
    std::size_t cursor = 5;
    const bool framed;
    explicit HexReader(const std::string& value)
        : text(value), framed(value.compare(0, 5, "MXI2:") == 0) {
      if (value.size() > max_snapshot_bytes)
        throw std::length_error("snapshot exceeds 16 MiB transport budget");
      if (value.size() < 5 || (!framed && value.compare(0, 5, "MXI1:") != 0) ||
          (value.size() - 5) % 2)
        throw std::invalid_argument("unsupported or malformed infinite snapshot");
    }
    std::size_t remaining() const { return (text.size() - cursor) / 2; }
    void require(std::size_t bytes) const {
      if (bytes > remaining()) throw std::invalid_argument("truncated infinite snapshot");
    }
    static unsigned nibble(char value) {
      if (value >= '0' && value <= '9') return static_cast<unsigned>(value - '0');
      if (value >= 'a' && value <= 'f') return static_cast<unsigned>(value - 'a' + 10);
      throw std::invalid_argument("snapshot contains invalid hexadecimal text");
    }
    std::uint8_t byte() {
      require(1);
      const auto value = static_cast<std::uint8_t>((nibble(text[cursor]) << 4) |
                                                  nibble(text[cursor + 1]));
      cursor += 2;
      return value;
    }
    std::uint64_t u64() {
      require(8);
      std::uint64_t value = 0;
      for (unsigned i = 0; i < 8; ++i) value |= std::uint64_t{byte()} << (8 * i);
      return value;
    }
    std::size_t size() {
      const auto value = u64();
      if (value > std::numeric_limits<std::size_t>::max())
        throw std::length_error("snapshot size exceeds this platform");
      return static_cast<std::size_t>(value);
    }
    std::string string(std::size_t bytes) {
      require(bytes);
      std::string value(bytes, '\0');
      for (auto& ch : value) ch = static_cast<char>(byte());
      return value;
    }
  };

  struct Location { std::size_t component, qubit; };
  struct Component {
    std::vector<std::string> ids;
    CompactCore core;
    Component(std::vector<std::string> addresses, CompactCore state)
        : ids(std::move(addresses)), core(std::move(state)) {}
  };
  using LocationMap = std::map<std::string, Location, infinite_detail::AddressLess>;
  using TermMap = std::map<std::string, char, infinite_detail::AddressLess>;
  struct State {
    std::vector<std::shared_ptr<Component>> components;
    LocationMap locations;
    std::size_t tableau_bytes = 0, address_bytes = 0;
    std::uint64_t revision = 0;
    PortableRng rng;
    EtherCore ether;
    std::shared_ptr<QramState> qram;
  };

  static std::size_t checked_add(std::size_t a, std::size_t b, const char* message) {
    if (b > std::numeric_limits<std::size_t>::max() - a)
      throw std::length_error(message);
    return a + b;
  }

  // Mirrors CompactCore's packed logical payload formula, without allocating
  // any tableau. Arithmetic and budgets are checked before materialization or
  // tensor construction; the core also applies its own vector-capacity guard.
  static std::size_t tableau_bytes(std::size_t qubits) {
    if (qubits == 0) return 0;
    const auto words = qubits / 64 + (qubits % 64 != 0);
    const auto maximum = std::numeric_limits<std::size_t>::max();
    const auto entries = (maximum - qubits) / (2 * sizeof(std::uint64_t));
    if (qubits > entries / words)
      throw std::length_error("tableau dimensions exceed addressable storage");
    return qubits * words * (2 * sizeof(std::uint64_t)) + qubits;
  }

  void check_resources(std::size_t active, std::size_t component,
                       std::size_t bytes) const {
    if (active > limits_.max_active_qubits)
      throw std::length_error("active qubit materialization budget exceeded");
    if (component > limits_.max_component_qubits)
      throw std::length_error("component qubit budget exceeded");
    if (bytes > limits_.max_state_bytes)
      throw std::length_error("tableau payload byte budget exceeded");
  }

  void require_next_revision() const {
    if (state_->revision == std::numeric_limits<std::uint64_t>::max())
      throw std::overflow_error("infinite-register revision overflow");
  }

  void apply_global_rule(EtherCore::Rule rule) {
    const auto& rules = state_->ether.rules();
    const bool cancels = !rules.empty() && rules.back() == rule;
    if (!cancels && rules.size() >= limits_.max_ether_rules)
      throw std::length_error("Ether rule budget exceeded");
    require_next_revision();
    auto candidate = std::make_shared<State>(*state_);
    if (rule == EtherCore::Rule::HAll) candidate->ether.h_all();
    else candidate->ether.cz_neighbors();
    ++candidate->revision;
    state_.swap(candidate);
    ether_query_stats_ = EtherCore::Stats{};
  }

  std::string canonical(const std::string& address) const {
    return infinite_detail::canonical_address(address, limits_.max_address_digits);
  }

  std::vector<Gate> normalize_gates(const std::vector<Gate>& gates) const {
    std::vector<Gate> normalized;
    normalized.reserve(gates.size());
    for (const auto& gate : gates) {
      const bool pair = gate.op == 'C' || gate.op == 'D';
      if (!pair && gate.op != 'H' && gate.op != 'S' && gate.op != 'X' &&
          gate.op != 'Y' && gate.op != 'Z' && gate.op != 'T')
        throw std::invalid_argument("unsupported gate: only H/S/T/X/Y/Z/CX/CZ");
      auto first = canonical(gate.first);
      std::string second;
      if (pair) {
        second = canonical(gate.second);
        if (first == second)
          throw std::invalid_argument("two-qubit gate requires distinct addresses");
      } else if (!gate.second.empty()) {
        throw std::invalid_argument("single-qubit gate has a second address");
      }
      normalized.push_back({gate.op, std::move(first), std::move(second)});
    }
    return normalized;
  }

  static mundo_x_qram_bridge::Pauli identity_pauli(std::size_t qubits) {
    mundo_x_qram_bridge::Pauli out;
    const auto words = qubits / 64 + (qubits % 64 != 0);
    out.x.assign(words, 0);
    out.z.assign(words, 0);
    return out;
  }

  static void set_axis(mundo_x_qram_bridge::Pauli& p, std::size_t q, char axis) {
    const auto word = q / 64;
    const auto bit = std::uint64_t{1} << (q % 64);
    if (axis == 'X' || axis == 'Y') p.x[word] |= bit;
    if (axis == 'Z' || axis == 'Y') p.z[word] |= bit;
    if (axis == 'Y') p.phase = (p.phase + 1U) & 3U;
  }

  EtherCore::Observable pull_pauli(const State& state, const std::vector<Term>& terms,
                                   int sign = 1) const {
    std::vector<EtherCore::Term> physical;
    physical.reserve(terms.size());
    for (const auto& term : terms) physical.push_back({term.address, term.axis});
    EtherCore::QueryLimits work;
    work.max_sites = limits_.max_ether_query_sites;
    work.max_address_digits = limits_.max_address_digits;
    return state.ether.pullback(physical, sign, work);
  }

  double frame_expectation(const State& state, const EtherCore::Observable& pulled,
                           ObserverCache* observers = nullptr) const {
    TermMap terms;
    for (const auto& term : pulled.terms) terms.emplace(term.address, term.axis);
    return raw_expectation(state, terms, pulled.sign, observers);
  }

  // Evaluate a Pauli on phi, without applying U a second time. Untouched
  // coordinates still use the original Zero/BellPairs analytic background.
  double raw_expectation(const State& state, const TermMap& normalized, int sign,
                         ObserverCache* observers = nullptr) const {
    std::map<std::size_t, mundo_x_qram_bridge::Pauli> active;
    std::vector<Term> qram_terms;
    double answer = static_cast<double>(sign);
    for (const auto& term : normalized) {
      const auto& address = term.first;
      const char axis = term.second;
      if (axis == 'I') continue;
      if (state.qram && state.qram->contains(address)) {
        qram_terms.push_back({address, axis});
        continue;
      }
      const auto found = state.locations.find(address);
      if (found != state.locations.end()) {
        const auto location = found->second;
        auto query = active.find(location.component);
        if (query == active.end())
          query = active.emplace(location.component,
              identity_pauli(state.components[location.component]->ids.size())).first;
        set_axis(query->second, location.qubit, axis);
      } else if (background_ == Background::Zero) {
        if (axis != 'Z') return 0.0;
      } else {
        const auto partner = infinite_detail::partner_address(address);
        const auto other = normalized.find(partner);
        if (other == normalized.end() || other->second != axis) return 0.0;
        if (!infinite_detail::is_odd(address) && axis == 'Y') answer = -answer;
      }
    }
    for (auto& query : active) {
      if (observers) {
        if (observers->slots.empty()) observers->slots.resize(state.components.size());
        auto& observer = observers->slots[query.first];
        if (!observer) {
          observer = std::make_unique<mundo_x_qram_bridge::PauliObserver>(state.components[query.first]->core);
          ++observers->builds;
          observers->payload_bytes += observer->payload_bytes();
        }
        answer *= observer->expectation(std::move(query.second));
      } else {
        const mundo_x_qram_bridge::PauliObserver observer(state.components[query.first]->core);
        answer *= observer.expectation(std::move(query.second));
      }
      if (answer == 0.0) return 0.0;
    }
    return qram_terms.empty() ? answer :
        answer * state.qram->expectation(state.qram->word(qram_terms));
  }

  // B maps the unsigned product P to Z on the first site. Y uses S^-1 then
  // H; parity CNOTs collect all Z factors at the pivot. The inverse is exact,
  // including Y phases, and leaves no history in the component state.
  void parity_basis(State& state, const EtherCore::Observable& p, bool inverse) const {
    if (p.terms.empty()) return;
    const auto& pivot = p.terms.front().address;
    if (!inverse) {
      for (const auto& term : p.terms) {
        if (term.axis == 'Y')
          for (unsigned i = 0; i < 3; ++i) apply_gate(state, {'S', term.address, {}});
        if (term.axis == 'X' || term.axis == 'Y')
          apply_gate(state, {'H', term.address, {}});
      }
      for (std::size_t i = 1; i < p.terms.size(); ++i)
        apply_gate(state, {'C', p.terms[i].address, pivot});
    } else {
      for (std::size_t i = p.terms.size(); i-- > 1;)
        apply_gate(state, {'C', p.terms[i].address, pivot});
      for (auto it = p.terms.rbegin(); it != p.terms.rend(); ++it) {
        if (it->axis == 'X' || it->axis == 'Y')
          apply_gate(state, {'H', it->address, {}});
        if (it->axis == 'Y') apply_gate(state, {'S', it->address, {}});
      }
    }
  }

  // R_P(k*pi/2) = exp(-i*k*pi*P/4), up to unobservable global phase.
  // Signed pullbacks reverse the quarter turn, not the observable's sites.
  void rotate_pauli(State& state, const EtherCore::Observable& p, unsigned turns) const {
    turns &= 3U;
    if (p.sign < 0) turns = (4U - turns) & 3U;
    if (turns == 0 || p.terms.empty()) return;
    if (turns == 2) {
      // A half turn is a product of local Paulis; do not merge components
      // unnecessarily merely to apply this separable operation.
      for (const auto& term : p.terms) apply_gate(state, {term.axis, term.address, {}});
      return;
    }
    parity_basis(state, p, false);
    const auto& pivot = p.terms.front().address;
    for (unsigned i = 0; i < turns; ++i) apply_gate(state, {'S', pivot, {}});
    parity_basis(state, p, true);
  }

  void apply_physical_gate(State& state, const Gate& gate) const {
    if (gate.op == 'T') {
      const auto z = pull_pauli(state, {{gate.first, 'Z'}});
      std::set<std::string> sites;
      for (const auto& term : z.terms) sites.insert(term.address);
      auto& qram = activate_qram(state, sites);
      qram.phase(qram.word(z.terms, z.sign), std::acos(-1.) / 4.);
      return;
    }
    if (state.ether.rule_count() == 0) { apply_gate(state, gate); return; }
    const auto rotate = [&](std::vector<Term> terms, unsigned turns) {
      rotate_pauli(state, pull_pauli(state, terms), turns);
    };
    switch (gate.op) {
      case 'X': case 'Y': case 'Z': rotate({{gate.first, gate.op}}, 2); break;
      case 'S': rotate({{gate.first, 'Z'}}, 1); break;
      case 'H':
        // H = R_Y(pi/2) Z up to a global phase: apply Z first.
        rotate({{gate.first, 'Z'}}, 2);
        rotate({{gate.first, 'Y'}}, 1);
        break;
      case 'D':
        // CZ = R_Za(pi/2) R_Zb(pi/2) R_ZaZb(-pi/2), up to phase.
        rotate({{gate.first, 'Z'}}, 1);
        rotate({{gate.second, 'Z'}}, 1);
        rotate({{gate.first, 'Z'}, {gate.second, 'Z'}}, 3);
        break;
      case 'C':
        apply_physical_gate(state, {'H', gate.second, {}});
        apply_physical_gate(state, {'D', gate.first, gate.second});
        apply_physical_gate(state, {'H', gate.second, {}});
        break;
      default: throw std::logic_error("unvalidated physical gate");
    }
  }

  CompactCore::ZMeasurement measure_framed(const std::string& id, bool forced,
                                           bool requested) {
    const auto p = pull_pauli(*state_, {{id, 'Z'}});
    const double one = (1.0 - frame_expectation(*state_, p)) * 0.5;
    if (one != 0.5) {
      const bool outcome = one == 1.0;
      if (forced && outcome != requested)
        throw std::invalid_argument("requested Z measurement outcome is impossible");
      ether_query_stats_ = p.stats;
      return {outcome, 1.0, false};
    }
    if (p.terms.empty()) throw std::logic_error("random identity Pauli measurement");
    require_next_revision();
    auto candidate = std::make_shared<State>(*state_);
    parity_basis(*candidate, p, false);
    const auto location = materialize(*candidate, p.terms.front().address);
    const bool physical_outcome = forced ? requested : (candidate->rng() & 1U) != 0;
    const bool pivot_outcome = physical_outcome != (p.sign < 0);
    auto& component = mutable_component(*candidate, location.component);
    if (!component.core.measure_z_forced(location.qubit, pivot_outcome))
      throw std::logic_error("pulled Pauli measurement lost its random branch");
    parity_basis(*candidate, p, true);
    ++candidate->revision;
    state_.swap(candidate);
    ether_query_stats_ = p.stats;
    return {physical_outcome, 0.5, !forced};
  }

  double probability_one(const State& state, const std::string& id) const {
    if (state.qram && state.qram->contains(id)) return state.qram->probability_one(id);
    const auto found = state.locations.find(id);
    if (found == state.locations.end())
      return background_ == Background::Zero ? 0.0 : 0.5;
    const auto location = found->second;
    return state.components[location.component]->core.probability_one_z(location.qubit);
  }

  Location materialize(State& state, const std::string& id) const {
    const auto existing = state.locations.find(id);
    if (existing != state.locations.end()) return existing->second;
    const std::size_t count = background_ == Background::Zero ? 1 : 2;
    const auto projected_active = checked_add(active_sites(state), count,
                                              "active qubit count overflows");
    const auto projected_bytes = checked_add(state.tableau_bytes, tableau_bytes(count),
                                             "tableau payload byte count overflows");
    check_resources(projected_active, count, projected_bytes);

    std::vector<std::string> ids;
    if (count == 1) ids.push_back(id);
    else {
      auto partner = infinite_detail::partner_address(id);
      if (state.locations.find(partner) != state.locations.end())
        throw std::logic_error("partially materialized Bell background pair");
      if (infinite_detail::is_odd(id)) ids = {std::move(partner), id};
      else ids = {id, std::move(partner)};
    }
    auto projected_addresses = state.address_bytes;
    for (const auto& address : ids)
      projected_addresses = checked_add(projected_addresses, address.size(),
                                         "address payload byte count overflows");
    CompactCore core(count);
    if (count == 2) { core.hadamard(0); core.cnot(0, 1); }
    auto component = std::make_shared<Component>(std::move(ids), std::move(core));
    const auto slot = state.components.size();
    for (std::size_t q = 0; q < component->ids.size(); ++q)
      state.locations.emplace(component->ids[q], Location{slot, q});
    state.components.push_back(std::move(component));
    state.tableau_bytes = projected_bytes;
    state.address_bytes = projected_addresses;
    return state.locations.at(id);
  }

  static Component& mutable_component(State& state, std::size_t slot) {
    auto& component = state.components[slot];
    if (!component.unique()) component = std::make_shared<Component>(*component);
    return *component;
  }

  // Slot ids are finite storage indices, unrelated to decimal qubit addresses.
  // Reuse the last slot on removal so an operation history cannot accumulate
  // holes, tombstones, or ever-growing ids in the component container.
  static void erase_slot(State& state, std::size_t slot) {
    const auto last = state.components.size() - 1;
    if (slot != last) {
      state.components[slot] = std::move(state.components[last]);
      const auto& ids = state.components[slot]->ids;
      for (std::size_t q = 0; q < ids.size(); ++q)
        state.locations.at(ids[q]) = {slot, q};
    }
    state.components.pop_back();
  }

  void join(State& state, const std::string& first, const std::string& second) const {
    const auto a = state.locations.at(first), b = state.locations.at(second);
    if (a.component == b.component) return;
    const auto& left = state.components[a.component];
    const auto& right = state.components[b.component];
    const auto width = checked_add(left->ids.size(), right->ids.size(),
                                   "merged component qubit count overflows");
    const auto unchanged_bytes = state.tableau_bytes - left->core.state_bytes() -
                                 right->core.state_bytes();
    const auto projected_bytes = checked_add(unchanged_bytes, tableau_bytes(width),
                                             "merged tableau payload overflows");
    check_resources(active_sites(state), width, projected_bytes);
    std::vector<std::string> ids;
    ids.reserve(width);
    ids.insert(ids.end(), left->ids.begin(), left->ids.end());
    ids.insert(ids.end(), right->ids.begin(), right->ids.end());
    auto joined = std::make_shared<Component>(std::move(ids),
        CompactCore::tensor_product(left->core, right->core));
    state.components[a.component] = std::move(joined);
    const auto& joined_ids = state.components[a.component]->ids;
    for (std::size_t q = 0; q < joined_ids.size(); ++q)
      state.locations.at(joined_ids[q]) = {a.component, q};
    erase_slot(state, b.component);
    state.tableau_bytes = projected_bytes;
  }

  void apply_gate(State& state, const Gate& gate) const {
    const bool first_in_qram = state.qram && state.qram->contains(gate.first);
    const bool second_in_qram = state.qram && !gate.second.empty() && state.qram->contains(gate.second);
    // A zero background site is |0> only if neither representation owns it.
    if (background_ == Background::Zero && (gate.op == 'C' || gate.op == 'D')) {
      if (!first_in_qram && state.locations.find(gate.first) == state.locations.end()) return;
      if (gate.op == 'D' && !second_in_qram && state.locations.find(gate.second) == state.locations.end()) return;
    }
    if (first_in_qram || second_in_qram) {
      std::set<std::string> sites{gate.first};
      if (!gate.second.empty()) sites.insert(gate.second);
      activate_qram(state, sites).apply(gate.op, gate.first, gate.second);
      return;
    }
    materialize(state, gate.first);
    if (gate.op == 'C' || gate.op == 'D') {
      materialize(state, gate.second);
      join(state, gate.first, gate.second);
    }
    const auto first = state.locations.at(gate.first);
    auto& core = mutable_component(state, first.component).core;
    switch (gate.op) {
      case 'H': core.hadamard(first.qubit); break;
      case 'S': core.phase_s(first.qubit); break;
      case 'X': core.pauli_x(first.qubit); break;
      case 'Y': core.pauli_z(first.qubit); core.pauli_x(first.qubit); break;
      case 'Z': core.pauli_z(first.qubit); break;
      case 'C': core.cnot(first.qubit, state.locations.at(gate.second).qubit); break;
      case 'D': core.controlled_z(first.qubit, state.locations.at(gate.second).qubit); break;
      default: throw std::logic_error("unvalidated gate");
    }
  }

  bool matches_background(const State& state, std::size_t slot) const {
    const auto& component = *state.components[slot];
    const mundo_x_qram_bridge::PauliObserver observer(component.core);
    for (std::size_t q = 0; q < component.ids.size(); ++q) {
      if (background_ == Background::Zero) {
        auto z = identity_pauli(component.ids.size());
        set_axis(z, q, 'Z');
        if (observer.expectation(std::move(z)) != 1.0) return false;
      } else {
        if (infinite_detail::is_odd(component.ids[q])) continue;
        const auto partner = infinite_detail::partner_address(component.ids[q]);
        const auto other = state.locations.find(partner);
        if (other == state.locations.end() || other->second.component != slot)
          throw std::logic_error("Bell pair crossed a component boundary");
        for (const char axis : {'X', 'Z'}) {
          auto p = identity_pauli(component.ids.size());
          set_axis(p, q, axis);
          set_axis(p, other->second.qubit, axis);
          if (observer.expectation(std::move(p)) != 1.0) return false;
        }
      }
    }
    return true;
  }

  static std::size_t active_sites(const State& state) {
    return state.locations.size() + (state.qram ? state.qram->sites() : 0);
  }

  using ComponentChanges = std::map<std::size_t, std::shared_ptr<Component>>;

  static Component& prepare_component(const State& state, ComponentChanges& changes, std::size_t slot) {
    auto found = changes.find(slot);
    if (found == changes.end())
      found = changes.emplace(slot, std::make_shared<Component>(*state.components[slot])).first;
    return *found->second;
  }

  static void publish_components(State& state, ComponentChanges& changes) {
    for (auto& [slot, component] : changes) state.components[slot].swap(component);
  }

  // The session has already checked each distinct, canonical site in Z under
  // its lock. Stage all allocation and budget work before publishing changes.
  void apply_qram_flips(const std::vector<Gate>& flips) {
    const bool uses_sparse = state_->qram && std::any_of(flips.begin(), flips.end(),
        [&](const Gate& gate) { return state_->qram->contains(gate.first); });
    if (!state_.unique() || ether_rule_count() != 0 || background_ != Background::Zero || uses_sparse) {
      apply(flips);
      return;
    }

    require_next_revision();
    auto& state = *state_;
    ComponentChanges changed;
    LocationMap additions;
    std::vector<std::shared_ptr<Component>> new_components;
    auto address_bytes = state.address_bytes;
    for (const auto& gate : flips) {
      const auto found = state.locations.find(gate.first);
      if (found != state.locations.end()) {
        const auto site = found->second;
        prepare_component(state, changed, site.component).core.pauli_x(site.qubit);
      } else {
        const auto slot = state.components.size() + new_components.size();
        CompactCore one(1);
        one.pauli_x(0);
        new_components.push_back(std::make_shared<Component>(
            std::vector<std::string>{gate.first}, std::move(one)));
        additions.emplace(gate.first, Location{slot, 0});
        address_bytes = checked_add(address_bytes, gate.first.size(), "QRAM address bytes overflow");
      }
    }
    const auto size = state.components.size() + new_components.size();
    const auto bytes = checked_add(state.tableau_bytes, new_components.size() * tableau_bytes(1),
                                   "QRAM tableau bytes overflow");
    check_resources(active_sites(state) + new_components.size(), new_components.empty() ? 0 : 1, bytes);
    if (size > state.components.capacity()) {
      const auto capacity = state.components.capacity();
      const auto extra = std::min(std::max(std::size_t{8}, capacity / 2), limits_.max_active_qubits - capacity);
      state.components.reserve(std::max(size, capacity + extra));
    }

    // Map nodes and pointer slots have already been allocated.
    state.locations.merge(additions);
    publish_components(state, changed);
    for (auto& component : new_components) state.components.push_back(std::move(component));
    state.tableau_bytes = bytes;
    state.address_bytes = address_bytes;
    ++state.revision;
  }

  QramState& activate_qram(State& state, const std::set<std::string>& requested) const {
    if (!state.qram) state.qram = std::make_shared<QramState>(limits_.max_qram_configurations);
    if (!state.qram.unique()) state.qram = std::make_shared<QramState>(*state.qram);
    auto& qram = *state.qram;
    std::set<std::string, infinite_detail::AddressLess> added;
    std::set<std::size_t> slots;
    std::size_t native_sites = 0;
    for (const auto& id : requested) {
      if (qram.contains(id)) continue;
      const auto location = state.locations.find(id);
      if (location == state.locations.end()) {
        added.insert(id);
        if (background_ == Background::BellPairs)
          added.insert(infinite_detail::partner_address(id));
      } else if (slots.insert(location->second.component).second) {
        const auto& ids = state.components[location->second.component]->ids;
        native_sites += ids.size();
        added.insert(ids.begin(), ids.end());
      }
    }
    if (added.empty()) return qram;
    check_resources(active_sites(state) + added.size() - native_sites,
                    qram.sites() + added.size(), state.tableau_bytes);
    for (const auto& id : added) {
      if (state.locations.find(id) == state.locations.end())
        state.address_bytes = checked_add(state.address_bytes, id.size(), "QRAM address bytes overflow");
      qram.add_site(id);
    }
    QramState::InitialState preparation;
    for (auto slot : slots) {
      const auto& part = *state.components[slot];
      qram.add_stabilizers(preparation, part.ids, part.core);
    }
    if (background_ == Background::BellPairs) {
      for (const auto& id : added)
        if (!infinite_detail::is_odd(id) && state.locations.find(id) == state.locations.end())
          qram.add_bell(preparation, id, infinite_detail::partner_address(id));
    }
    qram.extend(preparation);
    for (auto it = slots.rbegin(); it != slots.rend(); ++it) {
      const auto& part = *state.components[*it];
      state.tableau_bytes -= part.core.state_bytes();
      for (const auto& id : part.ids) state.locations.erase(id);
      erase_slot(state, *it);
    }
    return qram;
  }

  static void swap_zero_sites(State& state, const std::string& first, const std::string& second) {
    auto a = state.locations.find(first);
    auto b = state.locations.find(second);
    if (a == state.locations.end() && b == state.locations.end()) return;
    if (a != state.locations.end() && b != state.locations.end()) {
      const auto left = a->second, right = b->second;
      mutable_component(state, left.component).ids[left.qubit] = second;
      mutable_component(state, right.component).ids[right.qubit] = first;
      std::swap(a->second, b->second);
      return;
    }
    auto present = a == state.locations.end() ? b : a;
    const auto& destination = a == state.locations.end() ? first : second;
    const auto location = present->second;
    state.address_bytes = checked_add(state.address_bytes - present->first.size(),
                                      destination.size(), "QRAM address bytes overflow");
    mutable_component(state, location.component).ids[location.qubit] = destination;
    auto node = state.locations.extract(present);
    node.key() = destination;
    state.locations.insert(std::move(node));
  }

  void swap_qram_word(const QramLayout& bank, std::size_t word) {
    require_next_revision();
    if (!state_.unique()) {
      auto candidate = std::make_shared<State>(*state_);
      for (std::size_t lane = 0; lane < bank.word_bits(); ++lane)
        swap_zero_sites(*candidate, bank.bus_site(lane), bank.cell_site(word, lane));
      ++candidate->revision;
      state_.swap(candidate);
      return;
    }

    auto& state = *state_;
    ComponentChanges changed;
    LocationMap additions;
    std::vector<std::pair<LocationMap::iterator, Location>> reassignments;
    std::vector<LocationMap::iterator> removals;
    auto address_bytes = state.address_bytes;
    for (std::size_t lane = 0; lane < bank.word_bits(); ++lane) {
      const auto& bus_id = bank.bus_site(lane);
      const auto& cell_id = bank.cell_site(word, lane);
      const auto bus = state.locations.find(bus_id);
      const auto cell = state.locations.find(cell_id);
      if (bus == state.locations.end() && cell == state.locations.end()) continue;
      if (bus != state.locations.end() && cell != state.locations.end()) {
        const auto from_bus = bus->second, from_cell = cell->second;
        prepare_component(state, changed, from_bus.component).ids[from_bus.qubit] = cell_id;
        prepare_component(state, changed, from_cell.component).ids[from_cell.qubit] = bus_id;
        reassignments.emplace_back(bus, from_cell);
        reassignments.emplace_back(cell, from_bus);
      } else {
        const auto present = bus == state.locations.end() ? cell : bus;
        const auto& destination = bus == state.locations.end() ? bus_id : cell_id;
        const auto source = present->second;
        prepare_component(state, changed, source.component).ids[source.qubit] = destination;
        additions.emplace(destination, source);
        removals.push_back(present);
        address_bytes = checked_add(address_bytes - present->first.size(),
                                    destination.size(), "QRAM address bytes overflow");
      }
    }

    publish_components(state, changed);
    state.locations.merge(additions);
    for (const auto& [it, site] : reassignments) it->second = site;
    for (const auto& it : removals) state.locations.erase(it);
    state.address_bytes = address_bytes;
    ++state.revision;
  }

  std::size_t exchange_qram(const QramLayout& bank) {
    const auto framed = ether_rule_count() != 0;
    std::size_t fixed = 0, variable = 0;
    for (std::size_t bit = 0; bit < bank.address.size(); ++bit) {
      const auto& id = bank.address[bit];
      const auto one = framed ? probability_one(id) : probability_one(*state_, id);
      const auto mask = std::size_t{1} << bit;
      if (one == 1.) fixed |= mask;
      else if (one != 0.) variable |= mask;
    }
    if (fixed >= bank.cells.size()) return 0;
    if (!framed && variable == 0 && background_ == Background::Zero) {
      bool sparse = false, changed = false;
      for (std::size_t lane = 0; lane < bank.word_bits(); ++lane) {
        const auto& bus = bank.bus_site(lane);
        const auto& site = bank.cell_site(fixed, lane);
        if (state_->qram && (state_->qram->contains(bus) || state_->qram->contains(site))) {
          sparse = true;
          break;
        }
        changed |= state_->locations.count(bus) != 0 || state_->locations.count(site) != 0;
      }
      if (!sparse) {
        if (changed) swap_qram_word(bank, fixed);
        return 1;
      }
    }

    require_next_revision();
    auto candidate = std::make_shared<State>(*state_);
    std::size_t visited = 0;
    if (framed) {
      visited = exchange_qram_framed(*candidate, bank, fixed, variable);
    } else {
      std::set<std::string> sites;
      for (std::size_t lane = 0; lane < bank.word_bits(); ++lane)
        sites.insert(bank.bus_site(lane));
      for (std::size_t bit = 0; bit < bank.address.size(); ++bit)
        if (variable & (std::size_t{1} << bit)) sites.insert(bank.address[bit]);
      for (std::size_t i = fixed; i < bank.cells.size(); ++i) {
        if ((i & ~variable) != fixed) continue;
        for (std::size_t lane = 0; lane < bank.word_bits(); ++lane)
          sites.insert(bank.cell_site(i, lane));
      }
      visited = activate_qram(*candidate, sites).exchange(bank, fixed, variable);
    }
    if (visited != 0) {
      ++candidate->revision;
      state_.swap(candidate);
    }
    return visited;
  }

  std::size_t exchange_qram_framed(State& state, const QramLayout& bank,
                                   std::size_t fixed, std::size_t variable) const {
    std::set<std::string> sites;
    const auto pull = [&](const std::vector<Term>& terms) {
      auto image = pull_pauli(state, terms);
      for (const auto& term : image.terms) sites.insert(term.address);
      return image;
    };
    std::vector<std::pair<EtherCore::Observable, std::size_t>> controls;
    for (std::size_t bit = 0; bit < bank.address.size(); ++bit) {
      const auto mask = std::size_t{1} << bit;
      if (variable & mask) controls.emplace_back(pull({{bank.address[bit], 'Z'}}), mask);
    }
    using Images = std::array<EtherCore::Observable, 3>;
    std::vector<std::pair<std::size_t, std::vector<Images>>> cells;
    for (std::size_t i = fixed; i < bank.cells.size(); ++i) {
      if ((i & ~variable) != fixed) continue;
      std::vector<Images> lanes;
      lanes.reserve(bank.word_bits());
      for (std::size_t lane = 0; lane < bank.word_bits(); ++lane) {
        const auto& bus = bank.bus_site(lane);
        const auto& cell = bank.cell_site(i, lane);
        lanes.push_back({pull({{bus, 'X'}, {cell, 'X'}}),
                         pull({{bus, 'Y'}, {cell, 'Y'}}),
                         pull({{bus, 'Z'}, {cell, 'Z'}})});
      }
      cells.emplace_back(i, std::move(lanes));
    }
    auto& qram = activate_qram(state, sites);
    std::vector<std::pair<QramState::Word, std::size_t>> words;
    for (const auto& [image, mask] : controls)
      words.emplace_back(qram.word(image.terms, image.sign), mask);
    std::vector<QramState::FramedCell> branches;
    for (const auto& [address, lanes] : cells) {
      QramState::FramedCell branch{address, {}};
      branch.lanes.reserve(lanes.size());
      for (const auto& images : lanes)
        branch.lanes.push_back({qram.word(images[0].terms, images[0].sign),
                                qram.word(images[1].terms, images[1].sign),
                                qram.word(images[2].terms, images[2].sign)});
      branches.push_back(std::move(branch));
    }
    return qram.framed_exchange(branches, words);
  }

  CompactCore::ZMeasurement measure_qram(const std::string& id, bool forced, bool requested) {
    const auto observable = pull_pauli(*state_, {{id, 'Z'}});
    const double one = (1. - frame_expectation(*state_, observable)) * .5;
    if (one == 0 || one == 1) {
      const bool result = one == 1;
      if (forced && result != requested) throw std::invalid_argument("Requested QRAM outcome is impossible");
      return {result, 1., false};
    }
    require_next_revision();
    auto candidate = std::make_shared<State>(*state_);
    std::set<std::string> sites;
    for (const auto& term : observable.terms) sites.insert(term.address);
    auto& qram = activate_qram(*candidate, sites);
    const bool result = forced ? requested : one == .5 ? (candidate->rng() & 1U) != 0 :
        std::ldexp(static_cast<double>(candidate->rng() >> 11), -53) < one;
    qram.project(qram.word(observable.terms, observable.sign), result);
    ++candidate->revision;
    state_.swap(candidate);
    return {result, result ? one : 1. - one, !forced};
  }

  Background background_;
  Limits limits_;
  std::shared_ptr<State> state_;
  // Query diagnostics are per-owner, outside the immutable shared State.
  // They never alter the quantum revision or a portable snapshot.
  mutable EtherCore::Stats ether_query_stats_;
};

} // namespace mundo_x_qram
