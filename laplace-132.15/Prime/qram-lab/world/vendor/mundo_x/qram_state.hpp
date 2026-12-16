#pragma once

#include "infinite_address.hpp"
#include "pauli_observer.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <map>

namespace mundo_x_qram {

struct QramLayout {
  std::vector<std::string> address;
  std::string bus;
  std::vector<std::string> cells;
  std::vector<std::string> bus_extension;
  std::vector<std::string> cell_extension;

  std::size_t word_bits() const { return 1 + bus_extension.size(); }

  const std::string& bus_site(std::size_t lane) const {
    return lane == 0 ? bus : bus_extension.at(lane - 1);
  }

  const std::string& cell_site(std::size_t word, std::size_t lane) const {
    if (lane == 0) return cells.at(word);
    if (word >= cells.size() || lane >= word_bits())
      throw std::out_of_range("QRAM word or lane is outside the bank");
    return cell_extension.at(word * bus_extension.size() + lane - 1);
  }

  const std::string& memory_site(std::size_t bit) const {
    return cell_site(bit / word_bits(), bit % word_bits());
  }
};

class QramIndeterminate : public std::runtime_error {
 public:
  explicit QramIndeterminate(std::size_t bit)
      : std::runtime_error("QRAM memory bit has no deterministic Z value"), bit_(bit) {}

  std::size_t bit_offset() const { return bit_; }

 private:
  std::size_t bit_;
};

// A finite set of nonzero configurations in the native world's raw frame.
// The addresses keep their world identities even when their representation changes.
class QramState {
 public:
  static constexpr std::size_t max_sites = 1024;
  using Bits = std::array<std::uint64_t, max_sites / 64>;
  using Complex = std::complex<double>;
  using Configurations = std::map<Bits, Complex>;
  struct Word { Bits x{}, z{}; unsigned phase = 0; };
  struct InitialState { Bits seed{}; std::vector<Word> translations; };

  explicit QramState(std::size_t limit) : limit_(limit) {
    if (!limit_) throw std::length_error("QRAM configuration budget is zero");
    entries_.emplace(Bits{}, 1.);
  }

  bool contains(const std::string& id) const { return indices_.count(id) != 0; }
  std::size_t sites() const { return indices_.size(); }
  std::size_t configurations() const { return entries_.size(); }

  void add_site(const std::string& id) {
    if (contains(id)) throw std::logic_error("Duplicate QRAM world site");
    if (sites() == max_sites) throw std::length_error("QRAM site budget exceeded");
    const auto index = sites();
    indices_.emplace(id, index);
  }

  void add_bell(InitialState& seed, const std::string& first, const std::string& second) const {
    Word xx;
    set(xx.x, indices_.at(first));
    set(xx.x, indices_.at(second));
    seed.translations.push_back(xx);
  }

  // X pivots describe the affine support. The remaining signed Z rows fix
  // a representative. Acting with each X pivot recovers its relative phase.
  void add_stabilizers(InitialState& result, const std::vector<std::string>& ids,
                       const CompactCore& core) const {
    using Pauli = mundo_x_qram_bridge::Pauli;
    const auto n = ids.size();
    std::vector<Pauli> rows;
    std::vector<std::size_t> target;
    rows.reserve(n);
    target.reserve(n);
    for (std::size_t q = 0; q < n; ++q) {
      auto g = core.generator_packed(q);
      rows.push_back({std::move(g.x), std::move(g.z), g.phase});
      target.push_back(indices_.at(ids[q]));
    }

    std::size_t rank = 0;
    const auto eliminate = [&](std::size_t column) {
      auto pivot = rank;
      while (pivot < n && !rows[pivot].bit(column, n)) ++pivot;
      if (pivot == n) return false;
      std::swap(rows[pivot], rows[rank]);
      for (std::size_t i = rank + 1; i < n; ++i)
        if (rows[i].bit(column, n)) rows[i].multiply_right(rows[rank]);
      ++rank;
      return true;
    };
    for (std::size_t q = 0; q < n && rank < n; ++q) eliminate(q);
    const auto x_rank = rank;
    std::vector<std::size_t> z_pivots;
    for (std::size_t q = 0; q < n && rank < n; ++q) {
      if (eliminate(n + q)) z_pivots.push_back(q);
    }
    if (rank != n) throw std::logic_error("QRAM import lost stabilizer rank");

    for (std::size_t i = z_pivots.size(); i-- > 0;) {
      const auto& constraint = rows[x_rank + i];
      bool one = (constraint.phase & 2U) != 0;
      for (std::size_t q = z_pivots[i] + 1; q < n; ++q)
        one ^= constraint.bit(n + q, n) && bit(result.seed, target[q]);
      if (one) set(result.seed, target[z_pivots[i]]);
    }
    for (std::size_t i = 0; i < x_rank; ++i) {
      Word word;
      word.phase = rows[i].phase;
      for (std::size_t q = 0; q < n; ++q) {
        if (rows[i].bit(q, n)) set(word.x, target[q]);
        if (rows[i].bit(n + q, n)) set(word.z, target[q]);
      }
      result.translations.push_back(word);
    }
  }

  void extend(const InitialState& seed) {
    auto size = entries_.size();
    for (std::size_t i = 0; i < seed.translations.size(); ++i) {
      if (size > limit_ / 2) throw std::length_error("QRAM configuration budget exceeded");
      size *= 2;
    }
    Configurations next;
    for (const auto& [configuration, amplitude] : entries_)
      next.emplace(exclusive_or(configuration, seed.seed), amplitude);
    for (const auto& word : seed.translations) {
      Configurations expanded;
      for (const auto& [configuration, amplitude] : next) {
        const auto half = amplitude * root_half;
        expanded.emplace(configuration, half);
        expanded.emplace(exclusive_or(configuration, word.x), half * factor(word, configuration));
      }
      next.swap(expanded);
    }
    entries_.swap(next);
  }

  template<class Terms> Word word(const Terms& terms, int sign = 1) const {
    Word result;
    result.phase = sign == -1 ? 2 : 0;
    for (const auto& term : terms) {
      if (term.axis == 'I') continue;
      const auto q = indices_.at(term.address);
      if (term.axis != 'Z') set(result.x, q);
      if (term.axis != 'X') set(result.z, q);
      if (term.axis == 'Y') ++result.phase;
    }
    return result;
  }

  double expectation(const Word& observable) const {
    Complex answer{};
    for (const auto& [configuration, amplitude] : entries_) {
      const auto paired = entries_.find(exclusive_or(configuration, observable.x));
      if (paired != entries_.end())
        answer += std::conj(paired->second) * amplitude * factor(observable, configuration);
    }
    return std::clamp(answer.real() / norm(entries_), -1., 1.);
  }

  double probability_one(const std::string& id) const {
    double one = 0, zero = 0;
    const auto q = indices_.at(id);
    for (const auto& [configuration, amplitude] : entries_)
      (bit(configuration, q) ? one : zero) += std::norm(amplitude);
    return one / (one + zero);
  }

  void apply(char gate, const std::string& first, const std::string& second) {
    const auto q = indices_.at(first);
    const auto r = second.empty() ? q : indices_.at(second);
    Configurations next;
    for (const auto& [configuration, amplitude] : entries_) {
      auto key = configuration;
      auto value = amplitude;
      const auto one = bit(key, q);
      switch (gate) {
        case 'H':
          if (one) flip(key, q);
          add(next, key, value * root_half);
          flip(key, q);
          value *= one ? -root_half : root_half;
          break;
        case 'X': flip(key, q); break;
        case 'Y': flip(key, q); value *= one ? Complex{0, -1} : Complex{0, 1}; break;
        case 'Z': if (one) value = -value; break;
        case 'S': if (one) value *= Complex{0, 1}; break;
        case 'C': if (one) flip(key, r); break;
        case 'D': if (one && bit(key, r)) value = -value; break;
        default: throw std::logic_error("Invalid sparse world gate");
      }
      add(next, key, value);
    }
    entries_.swap(next);
  }

  std::size_t exchange(const QramLayout& bank, std::size_t fixed, std::size_t variable) {
    const auto width = bank.word_bits();
    std::vector<std::size_t> bus;
    bus.reserve(width);
    for (std::size_t lane = 0; lane < width; ++lane)
      bus.push_back(indices_.at(bank.bus_site(lane)));
    std::vector<std::vector<std::size_t>> routes(bank.cells.size());
    for (std::size_t word = fixed; word < routes.size(); ++word) {
      if ((word & ~variable) != fixed) continue;
      auto& route = routes[word];
      route.reserve(width);
      for (std::size_t lane = 0; lane < width; ++lane)
        route.push_back(indices_.at(bank.cell_site(word, lane)));
    }
    std::vector<std::pair<std::size_t, std::size_t>> controls;
    for (std::size_t bit = 0; bit < bank.address.size(); ++bit) {
      const auto mask = std::size_t{1} << bit;
      if (variable & mask) controls.emplace_back(indices_.at(bank.address[bit]), mask);
    }
    std::vector<bool> visited(bank.cells.size(), false);
    Configurations next;
    for (const auto& [configuration, amplitude] : entries_) {
      auto address = fixed;
      for (const auto& [index, mask] : controls)
        if (bit(configuration, index)) address |= mask;
      auto key = configuration;
      if (address < bank.cells.size()) {
        visited[address] = true;
        const auto& route = routes[address];
        for (std::size_t lane = 0; lane < width; ++lane) {
          if (bit(key, bus[lane]) == bit(key, route[lane])) continue;
          flip(key, bus[lane]);
          flip(key, route[lane]);
        }
      }
      next.emplace(key, amplitude);
    }
    entries_.swap(next);
    return std::count(visited.begin(), visited.end(), true);
  }

  void phase(const Word& z, double angle) {
    const Complex e{std::cos(angle), std::sin(angle)};
    Configurations next;
    accumulate(next, entries_, Word{}, (1. + e) * .5);
    accumulate(next, entries_, z, (1. - e) * .5);
    entries_.swap(next);
  }

  void project(const Word& observable, bool negative) {
    auto candidate = projected(entries_, observable, negative);
    const auto length = std::sqrt(norm(candidate));
    if (!(length > 0)) throw std::invalid_argument("Requested QRAM outcome is impossible");
    for (auto& item : candidate) item.second /= length;
    entries_.swap(candidate);
  }

  struct FramedCell { std::size_t address; std::vector<std::array<Word, 3>> lanes; };
  std::size_t framed_exchange(const std::vector<FramedCell>& candidates,
                              const std::vector<std::pair<Word, std::size_t>>& controls) {
    auto next = entries_;
    std::size_t visited = 0;
    for (const auto& cell : candidates) {
      auto branch = entries_;
      for (const auto& [observable, mask] : controls) {
        branch = projected(branch, observable, (cell.address & mask) != 0);
        if (branch.empty()) break;
      }
      if (branch.empty()) continue;
      ++visited;
      accumulate(next, branch, Word{}, -1.);
      for (const auto& operators : cell.lanes) {
        Configurations swapped;
        accumulate(swapped, branch, Word{}, .5);
        for (const auto& word : operators) accumulate(swapped, branch, word, .5);
        branch.swap(swapped);
      }
      accumulate(next, branch, Word{}, 1.);
    }
    entries_.swap(next);
    return visited;
  }

 private:
  static constexpr double root_half = 0.707106781186547524400844362105;
  static bool bit(const Bits& key, std::size_t q) { return (key[q / 64] >> (q % 64)) & 1U; }
  static void set(Bits& key, std::size_t q) { key[q / 64] |= std::uint64_t{1} << (q % 64); }
  static void flip(Bits& key, std::size_t q) { key[q / 64] ^= std::uint64_t{1} << (q % 64); }
  static Bits exclusive_or(Bits key, const Bits& mask) {
    for (std::size_t i = 0; i < key.size(); ++i) key[i] ^= mask[i];
    return key;
  }
  static Complex factor(const Word& word, const Bits& configuration) {
    unsigned negative = 0;
    for (std::size_t i = 0; i < configuration.size(); ++i)
      negative ^= mundo_x_qram_bridge::parity64(word.z[i] & configuration[i]);
    constexpr std::array<Complex, 4> phases{{{1, 0}, {0, 1}, {-1, 0}, {0, -1}}};
    return phases[(word.phase + 2U * negative) & 3U];
  }

  static double norm(const Configurations& states) {
    double answer = 0;
    for (const auto& item : states) answer += std::norm(item.second);
    return answer;
  }

  void add(Configurations& output, const Bits& key, Complex amplitude) const {
    if (amplitude == Complex{}) return;
    auto it = output.find(key);
    if (it != output.end()) {
      it->second += amplitude;
      if (it->second == Complex{}) output.erase(it);
      return;
    }
    if (output.size() >= limit_) throw std::length_error("QRAM configuration budget exceeded");
    output.emplace(key, amplitude);
  }

  void accumulate(Configurations& output, const Configurations& input,
                  const Word& word, Complex scale) const {
    for (const auto& [configuration, amplitude] : input)
      add(output, exclusive_or(configuration, word.x), scale * amplitude * factor(word, configuration));
  }

  Configurations projected(const Configurations& input, const Word& word, bool negative) const {
    Configurations output;
    accumulate(output, input, Word{}, .5);
    accumulate(output, input, word, negative ? -.5 : .5);
    return output;
  }

  std::size_t limit_;
  std::map<std::string, std::size_t, infinite_detail::AddressLess> indices_;
  Configurations entries_;
};

}  // namespace mundo_x_qram
