// Laplace's own decoders for the formats Windows unpacks itself with:
// XPRESS Huffman (MS-XCA LZ77+Huffman: WIM "fast", CompactOS) and LZX (WIM
// "maximum", boot.wim and install.wim). Written from the published formats;
// checked byte for byte against wimlib. Each call decodes one independent
// chunk, as WIM and CompactOS store them. Returns false on any malformed
// input (the caller then lets the guest's own code run).
#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace laplace_codecs {

// One canonical prefix table builder for XPRESS, LZX and LZMS. The bit
// readers keep their original prefetch widths. Only the lookup uses the
// longest code actually present (often 8-10 bits instead of 15 or 16).
template<unsigned tag_bits, unsigned max_bits, std::uint16_t invalid>
inline bool build_prefix_table(const std::uint8_t* lengths, unsigned count,
                               std::vector<std::uint16_t>& table, unsigned& bits) {
  std::array<unsigned, max_bits + 1> counts{}, next{};
  bits = 1;
  for (unsigned i = 0; i < count; ++i) {
    const unsigned n = lengths[i];
    if (n > max_bits) return false;
    if (n) { ++counts[n]; bits = std::max(bits, n); }
  }
  unsigned used = 0;
  const unsigned capacity = 1U << bits;
  for (unsigned n = 1; n <= bits; ++n) {
    next[n] = used;
    used += counts[n] << (bits - n);
    if (used > capacity) return false;  // oversubscribed
  }
  table.resize(capacity);
  std::fill(table.begin() + used, table.end(), invalid);  // includes empty codes
  for (unsigned s = 0; s < count; ++s) {
    const unsigned n = lengths[s];
    if (!n) continue;
    const unsigned width = 1U << (bits - n);
    std::fill_n(table.data() + next[n], width, std::uint16_t((s << tag_bits) | n));
    next[n] += width;
  }
  return true;
}

// A back-reference repeats its seed, including when it overlaps the output.
// Callers check distance and the chunk boundary first. Each memcpy reads
// only a fully materialized, disjoint prefix. Delta matches stay separate.
inline void expand_match(std::uint8_t* dest, std::size_t distance, std::size_t n) {
  const auto* seed = dest - distance;
  if (n < 16) {
    for (std::size_t i = 0; i < n; ++i) dest[i] = seed[i];
    return;
  }
  if (distance == 1) { std::memset(dest, *seed, n); return; }
  while (distance < n) {
    std::memcpy(dest, seed, distance);
    dest += distance;
    n -= distance;
    distance *= 2;
  }
  std::memcpy(dest, seed, n);
}

// ---------------------------------------------------------------- XPRESS
inline bool xpress_huffman_decode(const std::uint8_t* in, std::size_t in_size,
                                  std::uint8_t* out, std::size_t out_size) {
  std::size_t ip = 0, op = 0;
  std::vector<std::uint16_t> table;
  unsigned bits;
  auto rd16 = [&](std::uint32_t& v) {
    if (ip + 2 > in_size) { v = 0; ip += 2; return; }  // reads past the end feed zeros
    v = std::uint32_t(in[ip]) | (std::uint32_t(in[ip + 1]) << 8);
    ip += 2;
  };
  while (op < out_size) {
    if (ip + 256 > in_size) return false;
    std::uint8_t lengths[512];
    for (unsigned i = 0; i < 256; ++i) {
      lengths[2 * i] = in[ip + i] & 15;
      lengths[2 * i + 1] = in[ip + i] >> 4;
    }
    ip += 256;
    if (!build_prefix_table<4, 15, 0>(lengths, 512, table, bits)) return false;
    std::uint32_t w0, w1;
    rd16(w0); rd16(w1);
    std::uint32_t next = (w0 << 16) | w1;
    int extra = 16;
    const std::size_t block_end = op + 65536 < out_size ? op + 65536 : out_size;
    auto consume = [&](unsigned n) {
      next = n == 32 ? 0 : next << n;
      extra -= int(n);
      if (extra < 0) {
        std::uint32_t w; rd16(w);
        next |= w << (-extra);
        extra += 16;
      }
    };
    while (op < block_end) {
      const auto e = table[next >> (32 - bits)];
      if (!e) return false;
      const unsigned sym = e >> 4, len = e & 15;
      consume(len);
      if (sym < 256) { out[op++] = std::uint8_t(sym); continue; }
      unsigned length = (sym - 256) & 15, obits = (sym - 256) >> 4;
      if (length == 15) {
        if (ip >= in_size) return false;
        length = in[ip++];
        if (length == 255) {
          if (ip + 2 > in_size) return false;
          length = unsigned(in[ip]) | (unsigned(in[ip + 1]) << 8);
          ip += 2;
          if (length < 15) return false;
          length -= 15;
        }
        length += 15;
      }
      length += 3;
      std::uint32_t offset = obits ? (next >> (32 - obits)) : 0;
      offset += 1U << obits;
      if (obits) consume(obits);
      if (offset > op || length > out_size - op) return false;
      expand_match(out + op, offset, length);
      op += length;
    }
    // A following block starts on a 16-bit boundary after its last word.
  }
  return true;
}

}  // namespace laplace_codecs

// ------------------------------------------------------------------- LZX
// WIM flavour: 32 KiB window, each chunk independent, no E8 header bit and
// E8 call translation always undone with the fixed size 12 000 000.
namespace laplace_codecs {
namespace lzx {
// Bit reader with the exact refill points of the reference decoders: 16-bit
// little-endian words, most significant bit first, zeros past the end.
struct Bits {
  const std::uint8_t* in; std::size_t size, pos = 0;
  std::uint32_t buf = 0; unsigned left = 0;
  void ensure(unsigned n) {
    while (left < n) {
      std::uint32_t w = 0;
      if (pos + 2 <= size) w = std::uint32_t(in[pos]) | (std::uint32_t(in[pos + 1]) << 8);
      pos += 2;
      buf |= w << (16 - left);
      left += 16;
    }
  }
  std::uint32_t peek(unsigned n) { return n ? buf >> (32 - n) : 0; }
  void drop(unsigned n) { buf = n == 32 ? 0 : buf << n; left -= n; }
  std::uint32_t read(unsigned n) {
    if (!n) return 0;
    if (n > 16) { const auto hi = read(n - 16); return (hi << 16) | read(16); }
    ensure(n); const auto v = peek(n); drop(n); return v;
  }
};
struct Table {
  std::vector<std::uint16_t> t; unsigned bits = 0;
  bool build(const std::uint8_t* lens, unsigned count) {
    return build_prefix_table<5, 16, 0xffff>(lens, count, t, bits);
  }
  bool decode(Bits& b, unsigned& sym) const {
    b.ensure(16);
    const auto e = t[b.peek(bits)];
    if (e == 0xffff) return false;
    sym = e >> 5; b.drop(e & 31);
    return true;
  }
};
constexpr unsigned kChars = 256, kSlots = 30, kMainSyms = kChars + 8 * kSlots, kLenSyms = 249;
inline unsigned extra_bits(unsigned slot) { return slot < 4 ? 0 : ((slot - 2) / 2 > 17 ? 17 : (slot - 2) / 2); }
inline std::uint32_t slot_base(unsigned slot) {
  static const auto bases = [] {
    std::array<std::uint32_t, 51> b{};
    for (unsigned s = 1; s < b.size(); ++s) b[s] = b[s - 1] + (1U << extra_bits(s - 1));
    return b;
  }();
  return bases[slot];
}
inline bool read_lens(Bits& b, std::uint8_t* lens, unsigned count) {
  std::uint8_t pre[20];
  for (auto& l : pre) l = std::uint8_t(b.read(4));
  Table pt;
  if (!pt.build(pre, 20)) return false;
  std::uint8_t* p = lens;
  std::uint8_t* const end = lens + count;
  do {
    unsigned presym;
    if (!pt.decode(b, presym)) return false;
    if (presym < 17) {
      int len = int(*p) - int(presym);
      if (len < 0) len += 17;
      *p++ = std::uint8_t(len);
    } else {
      unsigned run; int len;
      if (presym == 17) { run = 4 + b.read(4); len = 0; }
      else if (presym == 18) { run = 20 + b.read(5); len = 0; }
      else {
        run = 4 + b.read(1);
        if (!pt.decode(b, presym) || presym > 17) return false;
        len = int(*p) - int(presym);
        if (len < 0) len += 17;
      }
      do *p++ = std::uint8_t(len); while (--run);  // valid streams never pass `end`
    }
  } while (p < end);
  return true;
}
inline void undo_e8(std::uint8_t* data, std::size_t size) {
  if (size <= 10) return;
  constexpr std::int32_t kFile = 12000000;
  for (std::size_t i = 0; i < size - 10;) {
    // Skip bytes that cannot start a relative CALL, leaving the final
    // ten bytes alone as the WIM filter requires.
    const auto* hit = static_cast<const std::uint8_t*>(std::memchr(data + i, 0xe8, size - 10 - i));
    if (!hit) break;
    i = std::size_t(hit - data);
    std::int32_t abs;
    std::memcpy(&abs, data + i + 1, 4);
    const auto pos = std::int32_t(i);
    std::int32_t rel = abs; bool w = false;
    if (abs >= 0) { if (abs < kFile) { rel = abs - pos; w = true; } }
    else if (abs >= -pos) { rel = abs + kFile; w = true; }
    if (w) std::memcpy(data + i + 1, &rel, 4);
    i += 5;
  }
}
}  // namespace lzx

inline bool lzx_wim_decode(const std::uint8_t* in, std::size_t in_size,
                           std::uint8_t* out, std::size_t out_size) {
  using namespace lzx;
  Bits b{in, in_size};
  // 64 bytes of slack after each length array absorb a run that overshoots.
  std::uint8_t main_lens[kMainSyms + 64] = {}, len_lens[kLenSyms + 64] = {}, aligned_lens[8] = {};
  std::uint32_t recent[3] = {1, 1, 1};
  Table main_t, len_t, aligned_t;
  std::size_t op = 0;
  while (op < out_size) {
    b.ensure(4);
    const unsigned type = b.read(3);
    std::uint32_t block = b.read(1) ? 32768 : b.read(16);
    if (block < 1 || block > out_size - op) return false;
    if (type == 3) {
      b.ensure(1);
      b.buf = 0; b.left = 0;  // align: 1 to 16 bits
      for (auto& r : recent) {
        if (b.pos + 4 > in_size) return false;
        std::memcpy(&r, in + b.pos, 4);
        b.pos += 4;
        if (!r) return false;
      }
      if (b.pos + block > in_size) return false;
      std::memcpy(out + op, in + b.pos, block);
      b.pos += block + (block & 1);
      op += block;
      continue;
    }
    if (type != 1 && type != 2) return false;
    if (type == 2) for (auto& l : aligned_lens) l = std::uint8_t(b.read(3));
    if (!read_lens(b, main_lens, kChars) || !read_lens(b, main_lens + kChars, kMainSyms - kChars) ||
        !read_lens(b, len_lens, kLenSyms))
      return false;
    if (!main_t.build(main_lens, kMainSyms) || !len_t.build(len_lens, kLenSyms)) return false;
    if (type == 2 && !aligned_t.build(aligned_lens, 8)) return false;
    const unsigned min_aligned = type == 2 ? 8 : 1000;
    const std::size_t end = op + block;
    while (op < end) {
      unsigned sym;
      if (!main_t.decode(b, sym)) return false;
      if (sym < kChars) { out[op++] = std::uint8_t(sym); continue; }
      sym -= kChars;
      unsigned length = sym % 8;
      const unsigned slot = sym / 8;
      if (length == 7) {
        unsigned l;
        if (!len_t.decode(b, l)) return false;
        length += l;
      }
      length += 2;
      std::uint32_t offset;
      if (slot < 3) {
        offset = recent[slot];
        recent[slot] = recent[0];
      } else {
        const unsigned nbits = extra_bits(slot);
        std::uint32_t extra;
        if (slot >= min_aligned) {
          extra = b.read(nbits - 3) << 3;
          unsigned a;
          if (!aligned_t.decode(b, a)) return false;
          extra += a;
        } else {
          extra = b.read(nbits);
        }
        offset = slot_base(slot) + extra - 2;
        recent[2] = recent[1];
        recent[1] = recent[0];
      }
      recent[0] = offset;
      if (length > end - op || offset > op || offset == 0) return false;
      expand_match(out + op, offset, length);
      op += length;
    }
  }
  undo_e8(out, out_size);
  return true;
}
}  // namespace laplace_codecs

// ------------------------------------------------------------------ LZMS
// The format of install.esd and solid WIM resources. Written for Laplace from
// the format: a range coder for the decisions (from the front of the chunk),
// a backward bitstream of adaptive Huffman codes (from the end), LZ and
// delta matches with repeat queues, and the x86 call-address filter undone
// at the end. Every rule below is a property of the format; the decoded
// bytes are checked against wimlib, used only as a referee.
namespace laplace_codecs {
namespace lzms {
constexpr unsigned kLiteralSyms = 256, kLengthSyms = 54, kPowerSyms = 8, kMaxOffsetSyms = 799, kMaxCodeLen = 15;

struct Slots {
  std::array<std::uint32_t, kMaxOffsetSyms + 1> offset_base{};
  std::array<std::uint8_t, kMaxOffsetSyms> offset_bits{};
  std::array<std::uint32_t, kLengthSyms + 1> length_base{};
  std::array<std::uint8_t, kLengthSyms> length_bits{};
};
// Slot sizes as runs of (extra bits, how many slots); bases start at 1.
inline const Slots& slots() {
  static const Slots t = [] {
    Slots s;
    static const std::uint16_t offset_runs[][2] = {
        {0, 8}, {2, 9}, {3, 7}, {4, 10}, {5, 15}, {6, 15}, {7, 20}, {8, 20}, {9, 30}, {10, 33}, {11, 40},
        {12, 42}, {13, 45}, {14, 60}, {15, 73}, {16, 80}, {17, 85}, {18, 95}, {19, 105}, {20, 6}, {30, 1}};
    unsigned k = 0;
    for (const auto& r : offset_runs)
      for (unsigned n = 0; n < r[1]; ++n) s.offset_bits[k++] = std::uint8_t(r[0]);
    s.offset_base[0] = 1;
    for (unsigned i = 0; i < kMaxOffsetSyms; ++i) s.offset_base[i + 1] = s.offset_base[i] + (1U << s.offset_bits[i]);
    static const std::uint8_t length_runs[][2] = {{0, 26}, {1, 4}, {2, 6}, {3, 4}, {4, 5}, {5, 2}, {6, 1},
                                                  {7, 1}, {8, 1}, {9, 1}, {10, 1}, {16, 1}, {30, 1}};
    k = 0;
    for (const auto& r : length_runs)
      for (unsigned n = 0; n < r[1]; ++n) s.length_bits[k++] = r[0];
    s.length_base[0] = 1;
    for (unsigned i = 0; i < kLengthSyms; ++i) s.length_base[i + 1] = s.length_base[i] + (1U << s.length_bits[i]);
    return s;
  }();
  return t;
}

inline std::uint16_t le16(const std::uint8_t* p) { return std::uint16_t(p[0] | (p[1] << 8)); }

// An adaptive probability: how many of the last 64 decisions were 0.
struct Probability {
  std::uint32_t zeros = 48;
  std::uint64_t history = 0x55555555ULL;
  std::uint32_t value() const {
    std::uint32_t p = zeros;
    if (p == 0) p = 1;   // never certain
    if (p == 64) p = 63;
    return p;
  }
  void update(unsigned bit) {
    zeros = zeros + std::uint32_t(int(history >> 63)) - bit;
    history = (history << 1) | bit;
  }
};

struct RangeDecoder {
  std::uint32_t range = 0xffffffffU, code = 0;
  const std::uint8_t* next = nullptr;
  const std::uint8_t* end = nullptr;
  unsigned bit(std::uint32_t& state, std::uint32_t states, Probability* probs) {
    Probability& p = probs[state];
    state = (state << 1) & (states - 1);
    const auto prob = p.value();
    if (!(range & 0xffff0000U)) {
      range <<= 16;
      code <<= 16;
      if (next != end) { code |= le16(next); next += 2; }
    }
    const std::uint32_t bound = (range >> 6) * prob;
    if (code < bound) { range = bound; p.update(0); return 0; }
    range -= bound; code -= bound; p.update(1); state |= 1;
    return 1;
  }
};

// Bits read backwards from the end of the chunk, 16-bit words, high bit first.
struct BackwardBits {
  std::uint64_t buf = 0;
  unsigned left = 0;
  const std::uint8_t* next = nullptr;
  const std::uint8_t* begin = nullptr;
  void ensure(unsigned n) {
    while (left < n) {
      std::uint64_t w = 0;
      if (next != begin) { next -= 2; w = le16(next); }
      buf |= w << (48 - left);
      left += 16;
    }
  }
  std::uint32_t peek(unsigned n) const { return n ? std::uint32_t(buf >> (64 - n)) : 0; }
  void drop(unsigned n) { buf = n ? buf << n : buf; left -= n; }
  std::uint32_t read(unsigned n) { ensure(n); const auto v = peek(n); drop(n); return v; }
};

// A Huffman code rebuilt from symbol counts every `period` symbols, with the
// lengths limited to 15 bits the way the format requires.
struct AdaptiveCode {
  unsigned syms = 0, period = 0, until = 0;
  std::vector<std::uint32_t> freq;
  std::vector<std::uint8_t> len;
  std::vector<std::uint16_t> table;  // (symbol << 4) | length
  unsigned lookup_bits = 1;

  void start(unsigned n, unsigned every) {
    syms = n; period = every;
    freq.assign(n, 1);
    build();
  }
  void lengths() {
    len.assign(syms, 0);
    std::vector<unsigned> order;
    order.reserve(syms);
    for (unsigned s = 0; s < syms; ++s) if (freq[s]) order.push_back(s);
    std::stable_sort(order.begin(), order.end(), [&](unsigned a, unsigned b) { return freq[a] < freq[b]; });
    const unsigned used = unsigned(order.size());
    if (used == 0) return;
    if (used == 1) { len[0] = 1; len[order[0] ? order[0] : (syms > 1 ? 1 : 0)] = 1; return; }
    // Two queues: leaves in order, internal nodes in creation order. Ties go
    // to two leaves first, then to two internal nodes only if strictly lighter.
    std::vector<std::uint64_t> node(used - 1);
    std::vector<unsigned> parent(used - 1, 0), depth(used - 1, 0);
    auto leaf = [&](unsigned i) { return std::uint64_t(freq[order[i]]); };
    unsigned i = 0, b = 0;
    for (unsigned e = 0; e + 1 < used; ++e) {
      std::uint64_t f;
      if (i + 1 < used && (b == e || leaf(i + 1) <= node[b])) { f = leaf(i) + leaf(i + 1); i += 2; }
      else if (b + 2 <= e && (i >= used || node[b + 1] < leaf(i))) {
        f = node[b] + node[b + 1]; parent[b] = e; parent[b + 1] = e; b += 2;
      } else { f = leaf(i) + node[b]; parent[b] = e; ++i; ++b; }
      node[e] = f;
    }
    // Leaves per length, from the depths of the internal nodes; a node that
    // would reach 15 bits takes the deepest shorter length still free.
    unsigned count[kMaxCodeLen + 2] = {};
    count[1] = 2;
    for (int n = int(used) - 3; n >= 0; --n) {
      depth[n] = depth[parent[n]] + 1;
      unsigned l = depth[n];
      if (l >= kMaxCodeLen) { l = kMaxCodeLen; do --l; while (!count[l]); }
      --count[l];
      count[l + 1] += 2;
    }
    unsigned k = 0;
    for (unsigned l = kMaxCodeLen; l >= 1; --l)
      for (unsigned c = count[l]; c; --c) len[order[k++]] = std::uint8_t(l);
  }
  void build() {
    lengths();
    if (!build_prefix_table<4, kMaxCodeLen, 0>(len.data(), syms, table, lookup_bits)) {
      lookup_bits = 1;
      table.assign(2, 0);  // invalid code: decode declines, no partial table
    }
    until = period;
  }
  bool decode(BackwardBits& bits, unsigned& sym) {
    bits.ensure(kMaxCodeLen);
    const auto e = table[bits.peek(lookup_bits)];
    if (!(e & 15)) return false;
    sym = e >> 4;
    bits.drop(e & 15);
    ++freq[sym];
    if (--until == 0) {
      build();
      for (auto& f : freq) f = (f >> 1) + 1;
    }
    return true;
  }
};

inline unsigned offset_slot(std::uint32_t value) {
  const auto& b = slots().offset_base;
  return unsigned(std::upper_bound(b.begin(), b.end(), value) - b.begin()) - 1;
}

// x86 call and RIP-relative addresses were made absolute by the compressor;
// put them back, with the format's own rule for which ones it touched.
inline void undo_x86(std::uint8_t* data, std::int32_t size) {
  if (size <= 17) return;
  std::vector<std::int32_t> last_use(65536, -65536);
  std::int32_t last_x86 = -1024;
  const std::int32_t tail = size - 16;
  std::int32_t i = 1;
  while (i < tail) {
    const std::uint8_t op = data[i];
    unsigned nbytes = 0;
    std::int32_t max_offset = 1023;
    if (op == 0xFF) { if (data[i + 1] == 0x15) nbytes = 2; }
    else if (op == 0xF0) { if (data[i + 1] == 0x83 && data[i + 2] == 0x05) nbytes = 3; }
    else if (op == 0x48 || op == 0x4C) {
      if ((data[i + 2] & 7) == 5 &&
          (data[i + 1] == 0x8D || (data[i + 1] == 0x8B && !(op & 4) && !(data[i + 2] & 0xF0))))
        nbytes = 3;
    } else if (op == 0xE8) { nbytes = 1; max_offset >>= 1; }
    else if (op == 0xE9) { i += 5; continue; }
    if (!nbytes) { ++i; continue; }
    std::uint8_t* p = data + i + nbytes;
    if (i - last_x86 <= max_offset) {
      std::uint32_t n; std::memcpy(&n, p, 4);
      n -= std::uint32_t(i);
      std::memcpy(p, &n, 4);
    }
    const std::uint16_t target = std::uint16_t(std::uint32_t(i) + le16(p));
    const std::int32_t at = i + std::int32_t(nbytes) + 3;
    if (at - last_use[target] <= 65535) last_x86 = at;
    last_use[target] = at;
    i += std::int32_t(nbytes) + 4;
  }
}
}  // namespace lzms

inline bool lzms_decode(const std::uint8_t* in, std::size_t in_size, std::uint8_t* out, std::size_t out_size) {
  using namespace lzms;
  if ((in_size & 1) || in_size < 4 || out_size > (1U << 30)) return false;
  const auto& tab = slots();
  RangeDecoder rd;
  rd.code = (std::uint32_t(le16(in)) << 16) | le16(in + 2);
  rd.next = in + 4; rd.end = in + in_size;
  BackwardBits bits;
  bits.next = in + in_size; bits.begin = in;
  Probability p_main[16], p_match[32], p_lz[64], p_delta[64], p_lz_rep[2][64], p_delta_rep[2][64];
  const unsigned offset_slots = out_size < 2 ? 0 : 1 + offset_slot(std::uint32_t(out_size - 1));
  AdaptiveCode literal, lz_offset, length, delta_offset, delta_power;
  literal.start(kLiteralSyms, 1024);
  lz_offset.start(offset_slots, 1024);
  length.start(kLengthSyms, 512);
  delta_offset.start(offset_slots, 1024);
  delta_power.start(kPowerSyms, 512);
  std::uint32_t lz[4] = {1, 2, 3, 4};
  std::uint64_t delta[4] = {1, 2, 3, 4};
  unsigned prev = 0;
  std::uint32_t s_main = 0, s_match = 0, s_lz = 0, s_delta = 0, s_lz_rep[2] = {}, s_delta_rep[2] = {};
  auto read_length = [&](std::uint32_t& value) {
    unsigned slot;
    if (!length.decode(bits, slot)) return false;
    value = tab.length_base[slot] + (tab.length_bits[slot] ? bits.read(tab.length_bits[slot]) : 0);
    return true;
  };
  std::size_t op = 0;
  while (op < out_size) {
    if (!rd.bit(s_main, 16, p_main)) {
      unsigned sym;
      if (!literal.decode(bits, sym)) return false;
      out[op++] = std::uint8_t(sym);
      prev = 0;
    } else if (!rd.bit(s_match, 32, p_match)) {
      std::uint32_t offset;
      if (!rd.bit(s_lz, 64, p_lz)) {
        unsigned slot;
        if (!lz_offset.decode(bits, slot)) return false;
        offset = tab.offset_base[slot] + bits.read(tab.offset_bits[slot]);
        lz[3] = lz[2]; lz[2] = lz[1]; lz[1] = lz[0];
      } else {
        const unsigned q = prev & 1;
        if (!rd.bit(s_lz_rep[0], 64, p_lz_rep[0])) { offset = lz[0 + q]; lz[0 + q] = lz[0]; }
        else if (!rd.bit(s_lz_rep[1], 64, p_lz_rep[1])) { offset = lz[1 + q]; lz[1 + q] = lz[1]; lz[1] = lz[0]; }
        else { offset = lz[2 + q]; lz[2 + q] = lz[2]; lz[2] = lz[1]; lz[1] = lz[0]; }
      }
      lz[0] = offset;
      prev = 1;
      std::uint32_t n;
      if (!read_length(n) || !offset || offset > op || n > out_size - op) return false;
      expand_match(out + op, offset, n);
      op += n;
    } else {
      std::uint64_t pair;
      if (!rd.bit(s_delta, 64, p_delta)) {
        unsigned power, slot;
        if (!delta_power.decode(bits, power) || !delta_offset.decode(bits, slot)) return false;
        const std::uint32_t raw = tab.offset_base[slot] + bits.read(tab.offset_bits[slot]);
        pair = (std::uint64_t(power) << 32) | raw;
        delta[3] = delta[2]; delta[2] = delta[1]; delta[1] = delta[0];
      } else {
        const unsigned q = prev >> 1;
        if (!rd.bit(s_delta_rep[0], 64, p_delta_rep[0])) { pair = delta[0 + q]; delta[0 + q] = delta[0]; }
        else if (!rd.bit(s_delta_rep[1], 64, p_delta_rep[1])) {
          pair = delta[1 + q]; delta[1 + q] = delta[1]; delta[1] = delta[0];
        } else { pair = delta[2 + q]; delta[2 + q] = delta[2]; delta[2] = delta[1]; delta[1] = delta[0]; }
      }
      delta[0] = pair;
      prev = 2;
      std::uint32_t n;
      if (!read_length(n)) return false;
      const std::uint32_t power = std::uint32_t(pair >> 32), raw = std::uint32_t(pair);
      if (power >= 32) return false;
      const std::uint32_t span = 1U << power, offset = raw << power;
      if ((offset >> power) != raw || offset + span < offset || offset + span > op || n > out_size - op) return false;
      for (std::uint32_t k = 0; k < n; ++k, ++op)
        out[op] = std::uint8_t(out[op - offset] + out[op - span] - out[op - offset - span]);
    }
  }
  undo_x86(out, std::int32_t(out_size));
  return true;
}
}  // namespace laplace_codecs
