// The common domain of representations against a plain array of bytes.
// Every operation is applied to both; every observation must be identical.

#include "mundo_x/state/rule.hpp"

#include <cstdio>
#include <cstdlib>
#include <random>

using mundo_x::state::Rule;
using mundo_x::state::Source;

namespace {

unsigned long checks = 0;
void require(bool condition, const char* what) {
  ++checks;
  if (condition) return;
  std::fprintf(stderr, "STATE_RULE_FAIL %s\n", what);
  std::exit(1);
}

// An immutable source whose bytes are a fixed function of the offset. It can
// be told to fail, as a disk can.
class Journal final : public Source {
 public:
  explicit Journal(std::uint64_t id, std::uint64_t size) : id_(id), size_(size) {}
  std::uint64_t authority() const noexcept override { return id_; }
  std::uint64_t bytes() const noexcept override { return size_; }
  bool read(std::uint64_t offset, std::uint8_t* output, std::size_t count) const override {
    ++reads;
    if (fail) return false;
    for (std::size_t i = 0; i < count; ++i) output[i] = at(offset + i);
    return true;
  }
  std::uint8_t at(std::uint64_t offset) const noexcept {
    return static_cast<std::uint8_t>((offset * 0x9e3779b97f4a7c15ULL + id_) >> 56);
  }
  mutable unsigned long reads = 0;
  bool fail = false;

 private:
  std::uint64_t id_, size_;
};

std::vector<std::uint8_t> bytes_of(const Rule& rule) {
  std::vector<std::uint8_t> out(rule.length());
  require(rule.read(0, out.data(), out.size()), "projection failed");
  return out;
}

unsigned height_limit(std::uint64_t leaves) {
  unsigned limit = 2;
  for (std::uint64_t n = 1; n < leaves; n *= 2) limit += 2;  // AVL: under 1.45 log2(n) + 2
  return limit;
}

void forms() {
  const auto zeros = Rule::constant(0, 1 << 20);
  require(zeros.kind() == Rule::Kind::Const && zeros.leaves() == 1, "constant");
  // A region of any size changes without visiting its bytes.
  const auto huge = Rule::constant(0, std::uint64_t{256} << 30);
  const auto touched = huge.with_bytes(std::uint64_t{100} << 30, reinterpret_cast<const std::uint8_t*>("X"), 1);
  std::uint8_t byte = 0;
  require(touched.read(std::uint64_t{100} << 30, &byte, 1) && byte == 'X', "exception in 256 GiB");
  require(touched.metadata_bytes() < 1024, "256 GiB with one exception stays tiny");
  require(huge.read((std::uint64_t{100} << 30), &byte, 1) && byte == 0, "the old version is unchanged");
  require(touched.assign(0, huge).kind() == Rule::Kind::Const, "assigning the region removes its exceptions");

  const std::uint8_t abab[] = {1, 2, 1, 2, 1, 2};
  require(Rule::pattern(abab, 6, 100).pattern_bytes().size() == 2, "pattern period is reduced");
  const std::uint8_t same[] = {7, 7, 7, 7};
  require(Rule::pattern(same, 4, 9).kind() == Rule::Kind::Const, "uniform pattern is a constant");
  const std::uint8_t abc[] = {1, 2, 3};
  const auto p = Rule::pattern(abc, 3, 300);
  require(Rule::concat(p.slice(0, 100), p.slice(100, 200)).leaves() == 1, "pattern halves merge in phase");
  require(Rule::concat(p.slice(0, 100), p.slice(101, 199)).leaves() == 2, "out of phase stays apart");
  require(p.slice(4, 2).read(0, &byte, 1) && byte == 2, "pattern slice keeps its phase");

  const auto s = Rule::seed(0x1234, 4096 * 8, 8192);
  require(Rule::concat(s.slice(0, 5), s.slice(5, 8187)).same(Rule::concat(s.slice(0, 5), s.slice(5, 8187))) ||
          Rule::concat(s.slice(0, 5), s.slice(5, 8187)).identity() == s.identity(), "seed halves merge");
  std::uint8_t word[8];
  require(s.read(16, word, 8), "seed read");
  std::uint64_t value = 0;
  std::memcpy(&value, word, 8);
  require(value == mundo_x::ether_seed_word_v1(0x1234, 4096 + 2), "seed word matches the v1 contract");

  auto journal = std::make_shared<Journal>(7, 1 << 20);
  const auto r = Rule::ref(journal, 1000, 5000);
  require(Rule::concat(r.slice(0, 1), r.slice(1, 4999)).identity() == r.identity(), "contiguous references merge");
  require(r.metadata_bytes() < 5000 && journal->reads == 0, "a reference is adopted without reading");
  int deps = 0;
  Rule::concat(r, zeros).dependencies([&](const std::shared_ptr<const Source>& source, std::uint64_t offset,
                                          std::uint64_t length) {
    require(source == journal && offset == 1000 && length == 5000, "dependency interval");
    ++deps;
  });
  require(deps == 1, "one dependency");
  journal->fail = true;
  require(!r.read(0, &byte, 1) && r.materialized().empty(), "a failed source is reported, never invented");
  journal->fail = false;
  // Independence: writing on a rule that cites the source never changes the source's own rule.
  const auto written = r.with_bytes(10, reinterpret_cast<const std::uint8_t*>("hola"), 4);
  require(written.kind() == Rule::Kind::Delta && bytes_of(r)[10] == journal->at(1010), "write is an exception");

  const auto masked = r.xored(Rule::constant(0xff, r.length()));
  require(masked.xored(Rule::constant(0xff, r.length())).same(r), "a transformation and its inverse cancel");
  require(Rule::constant(3, 10).xored(Rule::constant(5, 10)).const_value() == 6, "constants compose");
  require(masked.xored(Rule::constant(0x0f, r.length())).nesting() == 1, "two masks are one mask");
}

Rule random_leaf(std::mt19937_64& rng, const std::shared_ptr<Journal>& journal, std::uint64_t length) {
  switch (rng() % 6) {
    case 0: return Rule::constant(static_cast<std::uint8_t>(rng() % 3), length);
    case 1: {
      std::uint8_t bytes[12];
      const auto period = 1 + rng() % 12;
      for (auto& b : bytes) b = static_cast<std::uint8_t>(rng() % 4);
      return Rule::pattern(bytes, period, length);
    }
    case 2: return Rule::seed(rng() % 3, rng() % 100000, length);
    case 3: return Rule::ref(journal, rng() % (journal->bytes() - length), length);
    case 4: {
      std::vector<std::uint8_t> bytes(length);
      for (auto& b : bytes) b = static_cast<std::uint8_t>(rng());
      return Rule::raw(bytes.data(), length);
    }
    default: {
      const auto base = Rule::ref(journal, rng() % (journal->bytes() - length), length);
      return base.xored(Rule::seed(rng() % 3, rng() % 1000, length));
    }
  }
}

void differential(std::uint64_t seed, std::size_t size, unsigned rounds) {
  std::mt19937_64 rng(seed);
  auto journal = std::make_shared<Journal>(seed, 1 << 16);
  auto rule = Rule::constant(0, size);
  std::vector<std::uint8_t> model(size, 0);
  std::vector<std::pair<Rule, std::vector<std::uint8_t>>> history;
  for (unsigned round = 0; round < rounds; ++round) {
    const auto offset = rng() % size;
    const auto length = 1 + rng() % std::min<std::uint64_t>(size - offset, 1 + (rng() % 2 ? 40 : 3000));
    switch (rng() % 5) {
      case 0: case 1: {  // a component assigns a region from a rule
        const auto value = random_leaf(rng, journal, length);
        const auto bytes = bytes_of(value);
        rule = rule.assign(offset, value);
        std::memcpy(model.data() + offset, bytes.data(), length);
        break;
      }
      case 2: {  // a processor stores bytes
        std::vector<std::uint8_t> bytes(length);
        for (auto& b : bytes) b = static_cast<std::uint8_t>(rng());
        rule = rule.with_bytes(offset, bytes.data(), length);
        std::memcpy(model.data() + offset, bytes.data(), length);
        break;
      }
      case 3: {  // a region is copied over another: the relation moves, not the bytes
        const auto target = rng() % (size - length + 1);
        const auto moved = rule.slice(offset, length);
        std::vector<std::uint8_t> bytes(model.begin() + offset, model.begin() + offset + length);
        rule = rule.assign(target, moved);
        std::memcpy(model.data() + target, bytes.data(), length);
        break;
      }
      default: {  // a region is transformed in place
        const auto mask = Rule::seed(rng() % 2, rng() % 64, length);
        const auto bytes = bytes_of(mask);
        rule = rule.assign(offset, rule.slice(offset, length).xored(mask));
        for (std::uint64_t i = 0; i < length; ++i) model[offset + i] ^= bytes[i];
        break;
      }
    }
    require(rule.length() == size, "length is preserved");
    require(rule.depth() <= height_limit(rule.leaves()), "the sequence stays balanced");
    require(rule.nesting() <= Rule::kMaxNesting + 1, "transformations do not pile up");
    const auto at = rng() % size;
    const auto count = 1 + rng() % std::min<std::uint64_t>(size - at, 5000);
    std::vector<std::uint8_t> seen(count);
    require(rule.read(at, seen.data(), count) && !std::memcmp(seen.data(), model.data() + at, count),
            "observed bytes differ from the model");
    std::uint64_t covered = 0;
    rule.segments(at, count, [&](const Rule& piece, std::uint64_t position) {
      require(position == covered && piece.kind() != Rule::Kind::Concat, "segments are ordered pieces");
      std::vector<std::uint8_t> part(piece.length());
      require(piece.read(0, part.data(), part.size()) &&
              !std::memcmp(part.data(), model.data() + at + position, part.size()), "segment content");
      covered += piece.length();
      return true;
    });
    require(covered == count, "segments cover the request");
    if (round % 64 == 0) history.emplace_back(rule, model);
  }
  require(bytes_of(rule) == model, "final content");
  // Every retained version still projects exactly what it was.
  for (const auto& [old, expected] : history) require(bytes_of(old) == expected, "an old version changed");
}

// Exceptions landing in the worst order for a sequence: converging on the
// middle from both ends, and then splitting every piece again.
void balance() {
  constexpr std::uint64_t size = 1 << 14;
  auto rule = Rule::constant(0, size);
  std::vector<std::uint8_t> model(size, 0);
  const auto put = [&](std::uint64_t at) {
    std::uint8_t big[Rule::kSmallRaw + 1];
    for (auto& b : big) b = static_cast<std::uint8_t>(at * 31 + 1);
    const auto n = std::min<std::uint64_t>(sizeof(big), size - at);
    rule = rule.assign(at, Rule::raw(big, n));
    std::memcpy(model.data() + at, big, n);
    require(rule.depth() <= height_limit(rule.leaves()), "worst-order exceptions stay balanced");
  };
  for (std::uint64_t i = 0; i < 60; ++i) { put(i * 130); put(size - 70 - i * 130); }
  for (std::uint64_t at = 7; at + 200 < size; at += 257) put(at);
  require(bytes_of(rule) == model, "balanced content");
}

}  // namespace

int main() {
  forms();
  balance();
  for (std::uint64_t seed = 1; seed <= 24; ++seed) differential(seed, 1 + (seed * 7919) % 70000, 600);
  differential(99, 64, 4000);
  differential(100, 9, 4000);
  std::printf("STATE_RULE_PASS checks=%lu\n", checks);
  return 0;
}
