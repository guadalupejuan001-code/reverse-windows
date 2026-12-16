#pragma once

// The common domain of representations of Mundo X.
//
// A Rule says what a run of bytes IS, not where a copy of it lives. Every
// component of the machine (QRAM, QSSD, VRAM, a device) can hold the same
// Rule: the value is immutable, so handing it over shares identity and
// version instead of translating or transporting bytes. Bytes exist only when
// somebody observes them through read().
//
//   Const      one byte value repeated
//   Pattern    a short period repeated
//   Seed       the deterministic stream ether_seed_word_v1(seed, word)
//   Ref        an interval of an immutable Source; the offset names the version
//   Slice      an interval of another rule (always folded into the sliced form)
//   Concat     a persistent, balanced sequence of rules
//   Delta      a rule with sparse exceptions
//   Transform  an exact transformation of another rule (byte-wise XOR with a mask)
//   Raw        arbitrary content, when nothing cheaper says the same
//
// Nodes are shared and never modified. assign() and with_bytes() return a new
// rule that reuses every untouched node of the old one, so a region of any
// size changes in O(log leaves) and old versions stay exact for whoever still
// holds them. Constructors simplify: equal neighbours merge, slices fold,
// masks compose, and a form that costs more than its bytes becomes Raw.

#include "mundo_x/ether_seed_page.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

namespace mundo_x::state {

// Bytes that never change for a given (authority, offset). A component that
// can promise this (an append-only journal, mounted read-only media) exposes
// it once; rules then cite intervals of it instead of copying them.
class Source {
 public:
  virtual ~Source() = default;
  virtual std::uint64_t authority() const noexcept = 0;
  virtual std::uint64_t bytes() const noexcept = 0;
  // Exact projection. Returning false means the bytes could not be produced;
  // it is never an approximation.
  virtual bool read(std::uint64_t offset, std::uint8_t* output, std::size_t count) const = 0;
};

class Rule {
 public:
  enum class Kind : std::uint8_t { Const, Pattern, Seed, Ref, Slice, Concat, Delta, Transform, Raw };
  static constexpr std::size_t kMaxPattern = 64;      // longest period kept as a pattern
  static constexpr std::size_t kSmallRaw = 64;        // neighbours this small merge into one buffer
  static constexpr std::size_t kMaxDeltaRuns = 128;   // exceptions kept on one Delta
  static constexpr std::size_t kMaxDeltaBytes = 1024;
  static constexpr unsigned kMaxNesting = 4;          // Delta/Transform layers before materializing
  static constexpr std::uint64_t kMaterializeLimit = 1 << 20;

  struct Run {
    std::uint64_t offset;
    std::vector<std::uint8_t> bytes;
  };

  Rule() = default;
  std::uint64_t length() const noexcept { return node_ ? node_->length : 0; }
  bool empty() const noexcept { return !node_; }
  Kind kind() const noexcept { return node_ ? node_->kind : Kind::Raw; }
  // Structural identity: equal rules built the same way have equal identities.
  std::uint64_t identity() const noexcept { return node_ ? node_->identity : 0; }
  unsigned depth() const noexcept { return node_ ? node_->depth : 0; }
  unsigned nesting() const noexcept { return node_ ? node_->nesting : 0; }
  std::uint64_t leaves() const noexcept { return node_ ? node_->leaves : 0; }
  // What it costs to keep this rule, against length() bytes for its content.
  std::uint64_t metadata_bytes() const noexcept { return node_ ? node_->metadata : 0; }
  bool same(const Rule& other) const noexcept { return node_ == other.node_; }

  std::uint8_t const_value() const noexcept { return node_->value; }
  const std::vector<std::uint8_t>& pattern_bytes() const noexcept { return node_->bytes; }
  std::uint64_t seed_value() const noexcept { return node_->a; }
  std::uint64_t seed_first_byte() const noexcept { return node_->b; }
  const std::shared_ptr<const Source>& ref_source() const noexcept { return node_->source; }
  std::uint64_t ref_offset() const noexcept { return node_->a; }
  const std::vector<Run>& delta_runs() const noexcept { return node_->runs; }
  Rule child() const noexcept { return Rule(node_->left); }
  Rule mask() const noexcept { return Rule(node_->right); }

  static Rule constant(std::uint8_t value, std::uint64_t length) {
    if (!length) return {};
    auto node = make(Kind::Const, length);
    node->value = value;
    return seal(std::move(node));
  }

  // bytes[0] is the byte at offset 0. The period is reduced to its minimum.
  static Rule pattern(const std::uint8_t* bytes, std::size_t period, std::uint64_t length) {
    if (!length) return {};
    if (!bytes || !period || period > kMaxPattern) throw std::invalid_argument("Rule pattern period");
    std::size_t least = period;
    for (std::size_t candidate = 1; candidate < period; ++candidate) {
      if (period % candidate) continue;
      bool repeats = true;
      for (std::size_t i = candidate; i < period && repeats; ++i) repeats = bytes[i] == bytes[i - candidate];
      if (repeats) { least = candidate; break; }
    }
    if (least == 1) return constant(bytes[0], length);
    auto node = make(Kind::Pattern, length);
    node->bytes.assign(bytes, bytes + least);
    return seal(std::move(node));
  }

  // The byte at offset i is byte (first_byte + i) of the little-endian stream
  // of ether_seed_word_v1(seed, 0), ether_seed_word_v1(seed, 1), ...
  static Rule seed(std::uint64_t seed, std::uint64_t first_byte, std::uint64_t length) {
    if (!length) return {};
    if (first_byte > UINT64_MAX - length) throw std::invalid_argument("Rule seed coordinate");
    auto node = make(Kind::Seed, length);
    node->a = seed;
    node->b = first_byte;
    return seal(std::move(node));
  }

  static Rule ref(std::shared_ptr<const Source> source, std::uint64_t offset, std::uint64_t length) {
    if (!length) return {};
    if (!source || offset > source->bytes() || length > source->bytes() - offset)
      throw std::invalid_argument("Rule reference outside its source");
    auto node = make(Kind::Ref, length);
    node->source = std::move(source);
    node->a = offset;
    return seal(std::move(node));
  }

  static Rule raw(std::shared_ptr<const std::vector<std::uint8_t>> buffer, std::uint64_t offset,
                  std::uint64_t length) {
    if (!length) return {};
    if (!buffer || offset > buffer->size() || length > buffer->size() - offset)
      throw std::invalid_argument("Rule raw interval");
    auto node = make(Kind::Raw, length);
    node->buffer = std::move(buffer);
    node->a = offset;
    return seal(std::move(node));
  }
  static Rule raw(const std::uint8_t* bytes, std::uint64_t length) {
    if (!length) return {};
    return raw(std::make_shared<const std::vector<std::uint8_t>>(bytes, bytes + length), 0, length);
  }

  // Exact bytes of [offset, offset + count). false only if a Source failed.
  bool read(std::uint64_t offset, std::uint8_t* output, std::size_t count) const {
    if (offset > length() || count > length() - offset) throw std::out_of_range("Rule read");
    return count ? read_node(node_.get(), offset, output, count) : true;
  }

  Rule slice(std::uint64_t offset, std::uint64_t count) const {
    if (offset > length() || count > length() - offset) throw std::out_of_range("Rule slice");
    if (!count) return {};
    if (!offset && count == length()) return *this;
    const auto& n = *node_;
    switch (n.kind) {
      case Kind::Const: return constant(n.value, count);
      case Kind::Pattern: {
        std::array<std::uint8_t, kMaxPattern> turned;
        const auto period = n.bytes.size();
        for (std::size_t i = 0; i < period; ++i) turned[i] = n.bytes[(offset + i) % period];
        return pattern(turned.data(), period, count);
      }
      case Kind::Seed: return seed(n.a, n.b + offset, count);
      case Kind::Ref: return ref(n.source, n.a + offset, count);
      case Kind::Raw: return raw(n.buffer, n.a + offset, count);
      case Kind::Concat: {
        const auto left = n.left->length;
        if (offset + count <= left) return Rule(n.left).slice(offset, count);
        if (offset >= left) return Rule(n.right).slice(offset - left, count);
        return concat(Rule(n.left).slice(offset, left - offset), Rule(n.right).slice(0, offset + count - left));
      }
      case Kind::Delta: {
        std::vector<Run> kept;
        for (const auto& run : n.runs) {
          const auto first = std::max(run.offset, offset);
          const auto end = std::min(run.offset + run.bytes.size(), offset + count);
          if (first >= end) continue;
          kept.push_back({first - offset, {run.bytes.begin() + (first - run.offset),
                                           run.bytes.begin() + (end - run.offset)}});
        }
        return delta(Rule(n.left).slice(offset, count), std::move(kept));
      }
      case Kind::Transform:
        return Rule(n.left).slice(offset, count).xored(Rule(n.right).slice(offset, count));
      case Kind::Slice: break;
    }
    throw std::logic_error("Rule slice form");
  }

  static Rule concat(const Rule& left, const Rule& right) {
    if (left.empty()) return right;
    if (right.empty()) return left;
    const auto last = left.edge(false), first = right.edge(true);
    if (auto merged = merge(last, first); !merged.empty())
      return join(join(left.without_edge(false), merged), right.without_edge(true));
    return join(left, right);
  }

  // The region with [offset, offset + value.length()) replaced by value.
  Rule assign(std::uint64_t offset, const Rule& value) const {
    if (offset > length() || value.length() > length() - offset) throw std::out_of_range("Rule assign");
    if (value.empty()) return *this;
    const auto end = offset + value.length();
    return concat(concat(slice(0, offset), value), slice(end, length() - end));
  }

  // A partial write. Small writes become exceptions on this rule; larger ones
  // splice a Raw leaf. Writing what is already there changes nothing.
  Rule with_bytes(std::uint64_t offset, const std::uint8_t* bytes, std::size_t count) const {
    if (offset > length() || count > length() - offset) throw std::out_of_range("Rule write");
    if (!count) return *this;
    if (count <= kSmallRaw) {
      std::array<std::uint8_t, kSmallRaw> present;
      if (read(offset, present.data(), count) && !std::memcmp(present.data(), bytes, count)) return *this;
    }
    if (count == length()) return raw(bytes, count);
    const bool exception_host = node_->kind != Kind::Concat && node_->kind != Kind::Raw;
    if (count <= kSmallRaw && exception_host) {
      std::vector<Run> runs;
      Rule base = *this;
      if (node_->kind == Kind::Delta) { runs = node_->runs; base = Rule(node_->left); }
      overlay(runs, offset, bytes, count);
      std::size_t total = 0;
      for (const auto& run : runs) total += run.bytes.size();
      if (runs.size() <= kMaxDeltaRuns && total <= kMaxDeltaBytes) return delta(base, std::move(runs));
    }
    return assign(offset, raw(bytes, count));
  }

  // Byte-wise XOR with a mask of the same length. Masks compose: two
  // transformations of one rule are one transformation.
  Rule xored(const Rule& mask) const {
    if (mask.length() != length()) throw std::invalid_argument("Rule mask length");
    if (empty()) return {};
    const auto& n = *node_;
    const auto& m = *mask.node_;
    if (m.kind == Kind::Const && !m.value) return *this;
    if (n.kind == Kind::Const && !n.value) return mask;
    if (n.kind == Kind::Const && m.kind == Kind::Const) return constant(n.value ^ m.value, n.length);
    if (n.kind == Kind::Transform) return Rule(n.left).xored(Rule(n.right).xored(mask));
    if (node_ == mask.node_) return constant(0, n.length);
    const auto simple = [](const Node& x) { return x.kind == Kind::Const || x.kind == Kind::Pattern; };
    if (simple(n) && simple(m)) {
      const auto pa = n.kind == Kind::Const ? 1 : n.bytes.size(), pb = m.kind == Kind::Const ? 1 : m.bytes.size();
      auto period = pa;
      while (period % pb) period += pa;
      if (period <= kMaxPattern) {
        std::array<std::uint8_t, kMaxPattern> mixed;
        for (std::size_t i = 0; i < period; ++i)
          mixed[i] = (n.kind == Kind::Const ? n.value : n.bytes[i % pa]) ^
                     (m.kind == Kind::Const ? m.value : m.bytes[i % pb]);
        return pattern(mixed.data(), period, n.length);
      }
    }
    const auto nesting = std::max(n.nesting, m.nesting) + 1;
    if ((n.kind == Kind::Raw && m.kind == Kind::Raw && n.length <= kMaterializeLimit) ||
        (nesting > kMaxNesting && n.length <= kMaterializeLimit)) {
      auto bytes = std::make_shared<std::vector<std::uint8_t>>(n.length);
      std::vector<std::uint8_t> other(n.length);
      if (read(0, bytes->data(), n.length) && mask.read(0, other.data(), n.length)) {
        for (std::size_t i = 0; i < other.size(); ++i) (*bytes)[i] ^= other[i];
        return raw(std::shared_ptr<const std::vector<std::uint8_t>>(std::move(bytes)), 0, n.length);
      }
    }
    auto node = make(Kind::Transform, n.length);
    node->left = node_;
    node->right = mask.node_;
    return seal(std::move(node));
  }

  // The same content as one Raw leaf. Empty if a Source could not be read.
  Rule materialized() const {
    if (empty() || node_->kind == Kind::Raw) return *this;
    auto bytes = std::make_shared<std::vector<std::uint8_t>>(length());
    if (!read(0, bytes->data(), bytes->size())) return {};
    return raw(std::shared_ptr<const std::vector<std::uint8_t>>(std::move(bytes)), 0, length());
  }

  // Visit, in order, the pieces of [offset, offset + count) that are not
  // sequences: visit(piece, position_inside_the_request) -> bool to continue.
  template <class Visit>
  bool segments(std::uint64_t offset, std::uint64_t count, Visit&& visit) const {
    if (offset > length() || count > length() - offset) throw std::out_of_range("Rule segments");
    return count ? walk(*this, offset, count, 0, visit) : true;
  }

  // Every interval of an immutable Source this rule depends on:
  // visit(source, offset, length).
  template <class Visit>
  void dependencies(Visit&& visit) const {
    if (!node_) return;
    if (node_->kind == Kind::Ref) { visit(node_->source, node_->a, node_->length); return; }
    if (node_->left) Rule(node_->left).dependencies(visit);
    if (node_->right) Rule(node_->right).dependencies(visit);
  }

 private:
  struct Node {
    Kind kind = Kind::Raw;
    std::uint8_t value = 0;
    unsigned depth = 1, nesting = 0;
    std::uint64_t length = 0, identity = 0, metadata = 0, leaves = 1;
    std::uint64_t a = 0, b = 0;
    std::vector<std::uint8_t> bytes;                         // Pattern
    std::shared_ptr<const Source> source;                    // Ref
    std::shared_ptr<const std::vector<std::uint8_t>> buffer;  // Raw
    std::shared_ptr<const Node> left, right;                 // Concat; Delta/Transform child, mask
    std::vector<Run> runs;                                   // Delta
  };
  using NodePtr = std::shared_ptr<const Node>;
  NodePtr node_;
  explicit Rule(NodePtr node) noexcept : node_(std::move(node)) {}

  static std::shared_ptr<Node> make(Kind kind, std::uint64_t length) {
    auto node = std::make_shared<Node>();
    node->kind = kind;
    node->length = length;
    return node;
  }
  static std::uint64_t mix(std::uint64_t hash, std::uint64_t value) noexcept {
    hash ^= value + UINT64_C(0x9e3779b97f4a7c15) + (hash << 6) + (hash >> 2);
    return hash * UINT64_C(0xbf58476d1ce4e5b9);
  }
  static Rule seal(std::shared_ptr<Node> node) {
    auto hash = mix(static_cast<std::uint64_t>(node->kind) + 1, node->length);
    node->metadata = sizeof(Node);
    switch (node->kind) {
      case Kind::Const: hash = mix(hash, node->value); break;
      case Kind::Pattern:
        for (auto byte : node->bytes) hash = mix(hash, byte);
        node->metadata += node->bytes.size();
        break;
      case Kind::Seed: hash = mix(mix(hash, node->a), node->b); break;
      case Kind::Ref: hash = mix(mix(hash, node->source->authority()), node->a); break;
      case Kind::Raw: {
        // Content identity, sampled for large buffers: equal identities are a
        // hint for sharing, never a proof of equality.
        const auto* data = node->buffer->data() + node->a;
        const auto step = std::max<std::uint64_t>(1, node->length / 64);
        for (std::uint64_t i = 0; i < node->length; i += step) hash = mix(hash, data[i]);
        hash = mix(hash, data[node->length - 1]);
        node->metadata += node->length;
        break;
      }
      case Kind::Delta:
        for (const auto& run : node->runs) {
          hash = mix(hash, run.offset);
          for (auto byte : run.bytes) hash = mix(hash, byte);
          node->metadata += sizeof(Run) + run.bytes.size();
        }
        [[fallthrough]];
      case Kind::Concat:
      case Kind::Transform:
      case Kind::Slice: break;
    }
    if (node->left) {
      hash = mix(hash, node->left->identity);
      node->metadata += node->left->metadata;
    }
    if (node->right) {
      hash = mix(hash, node->right->identity);
      node->metadata += node->right->metadata;
    }
    if (node->kind == Kind::Concat) {
      node->depth = std::max(node->left->depth, node->right->depth) + 1;
      node->nesting = std::max(node->left->nesting, node->right->nesting);
      node->leaves = node->left->leaves + node->right->leaves;
    } else if (node->kind == Kind::Delta || node->kind == Kind::Transform) {
      node->nesting = std::max(node->left->nesting, node->right ? node->right->nesting : 0) + 1;
    }
    node->identity = hash;
    return Rule(std::move(node));
  }

  static bool read_node(const Node* n, std::uint64_t offset, std::uint8_t* output, std::size_t count) {
    for (;;) {
      switch (n->kind) {
        case Kind::Const: std::memset(output, n->value, count); return true;
        case Kind::Pattern: {
          const auto period = n->bytes.size();
          auto at = static_cast<std::size_t>(offset % period);
          for (std::size_t i = 0; i < count; ++i) {
            output[i] = n->bytes[at];
            if (++at == period) at = 0;
          }
          return true;
        }
        case Kind::Seed: {
          auto position = n->b + offset;
          std::size_t done = 0;
          while (done < count) {
            const auto word = ether_seed_word_v1(n->a, position / 8);
            const auto inside = static_cast<unsigned>(position % 8);
            const auto take = std::min<std::size_t>(8 - inside, count - done);
            for (std::size_t i = 0; i < take; ++i)
              output[done + i] = static_cast<std::uint8_t>(word >> ((inside + i) * 8));
            done += take;
            position += take;
          }
          return true;
        }
        case Kind::Ref: return n->source->read(n->a + offset, output, count);
        case Kind::Raw: std::memcpy(output, n->buffer->data() + n->a + offset, count); return true;
        case Kind::Concat: {
          const auto left = n->left->length;
          if (offset >= left) { offset -= left; n = n->right.get(); continue; }
          if (offset + count <= left) { n = n->left.get(); continue; }
          const auto head = static_cast<std::size_t>(left - offset);
          if (!read_node(n->left.get(), offset, output, head)) return false;
          output += head; count -= head; offset = 0; n = n->right.get();
          continue;
        }
        case Kind::Delta: {
          if (!read_node(n->left.get(), offset, output, count)) return false;
          for (const auto& run : n->runs) {
            const auto first = std::max(run.offset, offset);
            const auto end = std::min<std::uint64_t>(run.offset + run.bytes.size(), offset + count);
            if (first < end)
              std::memcpy(output + (first - offset), run.bytes.data() + (first - run.offset), end - first);
          }
          return true;
        }
        case Kind::Transform: {
          if (!read_node(n->left.get(), offset, output, count)) return false;
          std::array<std::uint8_t, 4096> other;
          for (std::size_t done = 0; done < count;) {
            const auto take = std::min(other.size(), count - done);
            if (!read_node(n->right.get(), offset + done, other.data(), take)) return false;
            for (std::size_t i = 0; i < take; ++i) output[done + i] ^= other[i];
            done += take;
          }
          return true;
        }
        case Kind::Slice: break;
      }
      throw std::logic_error("Rule read form");
    }
  }

  static void overlay(std::vector<Run>& runs, std::uint64_t offset, const std::uint8_t* bytes,
                      std::size_t count) {
    // Merge the new run with every run it touches or overlaps, newest bytes win.
    auto first = offset, end = offset + count;
    std::vector<Run> kept;
    std::vector<const Run*> touched;
    for (const auto& run : runs) {
      if (run.offset + run.bytes.size() < offset || run.offset > end) kept.push_back(run);
      else {
        touched.push_back(&run);
        first = std::min(first, run.offset);
        end = std::max<std::uint64_t>(end, run.offset + run.bytes.size());
      }
    }
    Run merged{first, std::vector<std::uint8_t>(end - first)};
    for (const auto* run : touched)
      std::memcpy(merged.bytes.data() + (run->offset - first), run->bytes.data(), run->bytes.size());
    std::memcpy(merged.bytes.data() + (offset - first), bytes, count);
    kept.push_back(std::move(merged));
    std::sort(kept.begin(), kept.end(), [](const Run& x, const Run& y) { return x.offset < y.offset; });
    runs = std::move(kept);
  }
  static Rule delta(const Rule& base, std::vector<Run> runs) {
    if (runs.empty()) return base;
    auto node = make(Kind::Delta, base.length());
    node->left = base.node_;
    node->runs = std::move(runs);
    return seal(std::move(node));
  }

  bool leaf() const noexcept { return node_->kind != Kind::Concat; }
  Rule edge(bool first) const {
    auto node = node_;
    while (node->kind == Kind::Concat) node = first ? node->left : node->right;
    return Rule(std::move(node));
  }
  Rule without_edge(bool first) const {
    if (leaf()) return {};
    return first ? join(Rule(node_->left).without_edge(true), Rule(node_->right))
                 : join(Rule(node_->left), Rule(node_->right).without_edge(false));
  }
  // Two neighbouring pieces that say the same thing become one piece.
  static Rule merge(const Rule& left, const Rule& right) {
    const auto& l = *left.node_;
    const auto& r = *right.node_;
    if (l.kind == Kind::Raw && r.kind == Kind::Raw) {
      if (l.buffer == r.buffer && l.a + l.length == r.a) return raw(l.buffer, l.a, l.length + r.length);
      if (l.length + r.length <= kSmallRaw) {
        auto bytes = std::make_shared<std::vector<std::uint8_t>>(l.length + r.length);
        std::memcpy(bytes->data(), l.buffer->data() + l.a, l.length);
        std::memcpy(bytes->data() + l.length, r.buffer->data() + r.a, r.length);
        return raw(std::shared_ptr<const std::vector<std::uint8_t>>(std::move(bytes)), 0, l.length + r.length);
      }
      return {};
    }
    if (l.kind != r.kind) return {};
    switch (l.kind) {
      case Kind::Const: return l.value == r.value ? constant(l.value, l.length + r.length) : Rule{};
      case Kind::Pattern: {
        const auto period = l.bytes.size();
        if (r.bytes.size() != period) return {};
        const auto turn = static_cast<std::size_t>(l.length % period);
        for (std::size_t i = 0; i < period; ++i)
          if (r.bytes[i] != l.bytes[(turn + i) % period]) return {};
        return pattern(l.bytes.data(), period, l.length + r.length);
      }
      case Kind::Seed:
        return l.a == r.a && l.b + l.length == r.b ? seed(l.a, l.b, l.length + r.length) : Rule{};
      case Kind::Ref:
        return l.source == r.source && l.a + l.length == r.a ? ref(l.source, l.a, l.length + r.length) : Rule{};
      default: return {};
    }
  }
  static Rule pair(const Rule& left, const Rule& right) {
    auto node = make(Kind::Concat, left.length() + right.length());
    node->left = left.node_;
    node->right = right.node_;
    return seal(std::move(node));
  }
  // Height-balanced join of two sequences that do not merge at the seam.
  static Rule join(const Rule& left, const Rule& right) {
    if (left.empty()) return right;
    if (right.empty()) return left;
    if (left.depth() > right.depth() + 1)
      return balance(Rule(left.node_->left), join(Rule(left.node_->right), right));
    if (right.depth() > left.depth() + 1)
      return balance(join(left, Rule(right.node_->left)), Rule(right.node_->right));
    return pair(left, right);
  }
  static Rule balance(const Rule& left, const Rule& right) {
    if (left.depth() > right.depth() + 1) {
      const Rule ll(left.node_->left), lr(left.node_->right);
      if (ll.depth() >= lr.depth()) return pair(ll, pair(lr, right));
      return pair(pair(ll, Rule(lr.node_->left)), pair(Rule(lr.node_->right), right));
    }
    if (right.depth() > left.depth() + 1) {
      const Rule rl(right.node_->left), rr(right.node_->right);
      if (rr.depth() >= rl.depth()) return pair(pair(left, rl), rr);
      return pair(pair(left, Rule(rl.node_->left)), pair(Rule(rl.node_->right), rr));
    }
    return pair(left, right);
  }

  template <class Visit>
  static bool walk(const Rule& rule, std::uint64_t offset, std::uint64_t count, std::uint64_t position,
                   Visit& visit) {
    const auto& n = *rule.node_;
    if (n.kind != Kind::Concat) return visit(rule.slice(offset, count), position);
    const auto left = n.left->length;
    if (offset < left) {
      const auto head = std::min(count, left - offset);
      if (!walk(Rule(n.left), offset, head, position, visit)) return false;
      if (head == count) return true;
      return walk(Rule(n.right), 0, count - head, position + head, visit);
    }
    return walk(Rule(n.right), offset - left, count, position, visit);
  }
};

}  // namespace mundo_x::state
