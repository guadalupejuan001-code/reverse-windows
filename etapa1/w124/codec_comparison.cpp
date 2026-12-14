// Both versions decode the same 24 wimlib chunks, with the same compiler
// and runner. Check every result, alternate order, report median wall time.
// Timing is diagnostic, byte equivalence is mandatory.
#include "codec-ref.hpp"
#include "laplace_codecs.hpp"
#include <chrono>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
using Byte = std::uint8_t;
using Buffer = std::vector<Byte>;
using Decoder = bool (*)(const Byte*, std::size_t, Byte*, std::size_t);
constexpr Decoder versions[2][3] = {
  {reference_codecs::xpress_huffman_decode, reference_codecs::lzx_wim_decode, reference_codecs::lzms_decode},
  {laplace_codecs::xpress_huffman_decode, laplace_codecs::lzx_wim_decode, laplace_codecs::lzms_decode}
};
struct Chunk { unsigned format; Buffer plain, packed; };
void check(bool ok) { if (!ok) throw std::runtime_error("codec differential failed"); }
void boundaries() {
  std::vector<std::uint16_t> table;
  unsigned bits = 0;
  const Byte lengths[] = {1, 2, 2, 2, 16, 17};
  check(!laplace_codecs::build_prefix_table<4,15,0>(lengths, 4, table, bits));
  check(!laplace_codecs::build_prefix_table<4,15,0>(lengths + 4, 1, table, bits));
  check(!laplace_codecs::build_prefix_table<5,16,0xffff>(lengths + 5, 1, table, bits));
  check(laplace_codecs::build_prefix_table<5,16,0xffff>(lengths, 3, table, bits));
  check(bits == 2 && table == std::vector<std::uint16_t>({1, 1, 34, 66}));
  check(laplace_codecs::build_prefix_table<5,16,0xffff>(lengths, 2, table, bits));
  check(table.back() == 0xffff);
  check(laplace_codecs::build_prefix_table<4,15,0>(lengths, 0, table, bits));
  check(bits == 1 && !table[0] && !table[1]);
  unsigned checks = 0;
  for (unsigned dist = 1; dist <= 257; ++dist)
    for (unsigned n : {1U, 2U, 3U, 15U, 16U, 17U, dist - 1, dist, dist + 1, 2 * dist,
                       2 * dist + 1, 4095U, 4096U, 4097U, 65536U}) {
      Buffer ref(dist + n + 16, 0xa5);
      for (unsigned i = 0; i < dist; ++i) ref[i] = Byte(19 + 71 * i + i / 3);
      Buffer actual(ref);
      for (unsigned i = 0; i < n; ++i) ref[dist + i] = ref[i];
      laplace_codecs::expand_match(actual.data() + dist, dist, n);
      check(actual == ref);
      ++checks;
    }
  std::cout << "LAPLACE_CODEC_BOUNDARIES_PASS matches=" << checks << " prefix_checks=8\n";
}
}  // namespace

int main(int argc, char** argv) {
  check(argc == 2);
  boundaries();
  std::ifstream file(argv[1], std::ios::binary);
  auto word = [&]() {
    std::uint32_t n;
    check(bool(file.read(reinterpret_cast<char*>(&n), 4)));
    return n;
  };
  check(word() == 24);
  std::array<Chunk, 24> cases;
  unsigned counts[3] = {};
  for (auto& c : cases) {
    c.format = word();
    check(c.format >= 1 && c.format <= 3);
    ++counts[c.format - 1];
    const unsigned size = word(), packed = word();
    check(size > 0 && size <= 32768 && packed > 0 && packed <= size);
    c.plain.resize(size);
    c.packed.resize(packed);
    for (auto* data : {&c.plain, &c.packed})
      check(bool(file.read(reinterpret_cast<char*>(data->data()), data->size())));
  }
  auto measure = [&](unsigned version, unsigned fmt, int repeat) {
    Buffer result;
    const auto start = std::chrono::steady_clock::now();
    for (int r = 0; r < repeat; ++r) for (const auto& c : cases) if (c.format == fmt) {
      result.resize(c.plain.size());
      check(versions[version][fmt - 1](c.packed.data(), c.packed.size(), result.data(), result.size()));
      check(result == c.plain);
    }
    return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count() / repeat;
  };
  for (unsigned fmt : {1, 2, 3}) {
    check(counts[fmt - 1] == 8);
    for (int k : {0, 1}) measure(k, fmt, 3);
    std::vector<double> times[2];
    for (int i = 0; i < 11; ++i) for (int k : {i % 2, 1 - i % 2})
      times[k].push_back(measure(k, fmt, fmt == 3 ? 6 : 80));
    for (auto& t : times) std::sort(t.begin(), t.end());
    std::cout << "LAPLACE_CODEC_COMPARE_PASS format=" << fmt << " chunks=8 old_us=" << times[0][5]
              << " new_us=" << times[1][5] << " ratio=" << times[0][5] / times[1][5] << '\n';
  }
}
