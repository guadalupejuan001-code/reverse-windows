#include "ram_bus.hpp"
#include "vram_bus512.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <vector>
#include <sys/mman.h>
#include <unistd.h>

namespace ram = cosmic_pc::ram_bus;
namespace vram = reverse_windows::vram_bus;
namespace {
std::uint64_t checks = 0;
void require(bool ok, const char* message) {
  ++checks;
  if (!ok) throw std::runtime_error(message);
}
void fill(std::uint8_t* p, std::size_t n, unsigned seed) {
  for (std::size_t i = 0; i < n; ++i) p[i] = std::uint8_t(i * 79 + (i >> 3) * 31 + seed);
}
using Copy = void(*)(std::uint8_t*, const std::uint8_t*, std::size_t);
void copy_ram(std::uint8_t* d, const std::uint8_t* s, std::size_t n) { ram::transfer(d, s, n); }
// The 512-bit path in every build, whatever width the build selected.
void copy_ram512(std::uint8_t* d, const std::uint8_t* s, std::size_t n) { ram::transfer_width<64>(d, s, n); }
void copy_vram(std::uint8_t* d, const std::uint8_t* s, std::size_t n) { vram::transfer_payload(d, s, n); }
void copy_vram_off(std::uint8_t* d, const std::uint8_t* s, std::size_t n) { vram::transfer_payload(d, s, n, false); }

class Guarded {
 public:
  const std::size_t page = std::size_t(sysconf(_SC_PAGESIZE));
  const std::size_t bytes = page * 2;
  std::uint8_t* area;
  std::uint8_t* data;
  Guarded() {
    area = static_cast<std::uint8_t*>(mmap(nullptr, page * 4, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    if (area == MAP_FAILED) throw std::runtime_error("guard mmap failed");
    data = area + page;
    if (mprotect(data, bytes, PROT_READ | PROT_WRITE)) throw std::runtime_error("guard mprotect failed");
  }
  ~Guarded() { munmap(area, page * 4); }
  Guarded(const Guarded&) = delete;
  Guarded& operator=(const Guarded&) = delete;
};

void disjoint_and_overlap(Copy copy) {
  for (std::size_t n = 0; n <= 257; ++n) {
    for (std::size_t a = 0; a < 32; ++a) for (std::size_t b = 0; b < 32; b += 3) {
      std::vector<std::uint8_t> source(384), got(384, 0xa7), expected = got;
      fill(source.data(), source.size(), unsigned(n + a));
      std::memmove(expected.data() + b, source.data() + a, n);
      copy(got.data() + b, source.data() + a, n);
      require(got == expected, "disjoint copy or out-of-count write");
    }
    for (int delta = -129; delta <= 129; ++delta) {
      std::vector<std::uint8_t> got(640), expected;
      fill(got.data(), got.size(), unsigned(n)); expected = got;
      const std::size_t from = 192, to = std::size_t(192 + delta);
      std::memmove(expected.data() + to, expected.data() + from, n);
      copy(got.data() + to, got.data() + from, n);
      require(got == expected, "short overlapping copy differs from memmove");
    }
  }
  for (const auto n : {511U, 512U, 513U, 1023U, 1024U, 4095U, 4096U, 8191U, 8192U}) {
    for (int delta = -129; delta <= 129; ++delta) {
      std::vector<std::uint8_t> got(n + 512), expected;
      fill(got.data(), got.size(), n); expected = got;
      const std::size_t from = 192, to = std::size_t(192 + delta);
      std::memmove(expected.data() + to, expected.data() + from, n);
      copy(got.data() + to, got.data() + from, n);
      require(got == expected, "bulk overlap direction or tail differs from memmove");
    }
  }
}

void guards(Copy copy) {
  Guarded source, target;
  fill(source.data, source.bytes, 19);
  require(mprotect(source.data, source.bytes, PROT_READ) == 0, "source read-only protection");
  std::vector<std::size_t> sizes;
  for (std::size_t n = 0; n <= 257; ++n) sizes.push_back(n);
  for (const auto n : {511U, 512U, 513U, 1023U, 4095U, 4096U, 8191U, 8192U}) sizes.push_back(n);
  for (const auto n : sizes) for (bool source_end : {false, true}) for (bool target_end : {false, true}) {
    if (n > source.bytes) continue;
    std::memset(target.data, 0xa6, target.bytes);
    const auto* s = source_end ? source.data + source.bytes - n : source.data;
    auto* d = target_end ? target.data + target.bytes - n : target.data;
    std::vector<std::uint8_t> expected(target.bytes, 0xa6);
    std::memcpy(expected.data() + (d - target.data), s, n);
    copy(d, s, n);
    require(std::equal(expected.begin(), expected.end(), target.data), "guarded copy mismatch or extra write");
  }
  // Source and destination overlap in a guarded region. Place the union at
  // either edge so underreads, overreads and oversized stores fault as well.
  for (std::size_t n = 1; n <= 257; ++n) {
    for (const auto delta : {1U, 3U, 7U, 15U, 31U, 32U, 33U, 63U, 64U, 65U}) {
      for (bool end : {false, true}) for (bool backward : {false, true}) {
        fill(target.data, target.bytes, unsigned(n + delta));
        std::vector<std::uint8_t> expected(target.data, target.data + target.bytes);
        const auto start = end ? target.bytes - n - delta : 0;
        const auto from = start + (backward ? 0 : delta);
        const auto to = start + (backward ? delta : 0);
        std::memmove(expected.data() + to, expected.data() + from, n);
        copy(target.data + to, target.data + from, n);
        require(std::equal(expected.begin(), expected.end(), target.data), "guarded overlapping copy");
      }
    }
  }
}

void basis_contract() {
  Guarded source, basis, target;
  fill(source.data, source.bytes, 37); fill(basis.data, basis.bytes, 81);
  require(mprotect(source.data, source.bytes, PROT_READ) == 0, "XOR source protection");
  require(mprotect(basis.data, basis.bytes, PROT_READ) == 0, "XOR basis protection");
  for (std::size_t n = 0; n <= 257; ++n) {
    for (bool se : {false, true}) for (bool be : {false, true}) for (bool de : {false, true}) {
      const auto* s = se ? source.data + source.bytes - n : source.data;
      const auto* b = be ? basis.data + basis.bytes - n : basis.data;
      auto* d = de ? target.data + target.bytes - n : target.data;
      std::memset(target.data, 0x9b, target.bytes);
      std::vector<std::uint8_t> expected(target.bytes, 0x9b);
      for (std::size_t i = 0; i < n; ++i) expected[std::size_t(d - target.data) + i] = s[i] ^ b[i];
      ram::transfer_with_basis(d, s, b, n);
      require(std::equal(expected.begin(), expected.end(), target.data), "guarded XOR source/basis/destination");
    }
    // The public XOR contract allows identical source/destination, and
    // disjoint coefficient storage; it does not promise arbitrary XOR alias.
    std::vector<std::uint8_t> got(n + 64), b(n + 64), expected;
    fill(got.data(), got.size(), 43); fill(b.data(), b.size(), 17); expected = got;
    for (std::size_t i = 0; i < n; ++i) expected[13 + i] ^= b[7 + i];
    ram::transfer_with_basis(got.data() + 13, got.data() + 13, b.data() + 7, n);
    require(got == expected, "in-place XOR remainder");
  }
}

void accounting() {
  std::array<std::uint8_t, 1024> source{}, enabled{}, disabled{};
  fill(source.data(), source.size(), 7);
  vram::Stats on, off;
  std::uint64_t calls = 0, bytes = 0;
  for (std::size_t n = 0; n <= 768; ++n) {
    vram::transfer(enabled.data(), source.data(), n, on, true);
    vram::transfer(disabled.data(), source.data(), n, off, false);
    require(enabled == disabled, "accounted ON/OFF payload differs");
    calls += n != 0; bytes += n;
  }
  require(on.calls == calls && off.calls == calls && on.bytes == bytes && off.bytes == bytes,
          "matched ON/OFF accounting differs");
  for (const auto* stats : {&on, &off})
    require(stats->bytes == stats->beat512_bytes + stats->tail_bytes + stats->bulk_bytes +
              stats->overlap_bytes + stats->baseline_bytes, "logical byte accounting not conserved");
}
}

int main() {
  try {
    // The limit only chooses between the bulk mover and the host's copy, so
    // every case must hold wherever it is put, including inside a transfer
    // size the cases cross.
    unsigned limits = 0;
    for (const std::size_t limit : {ram::kBulk512Unlimited, std::size_t{128}, std::size_t{160}, std::size_t{208},
                                    std::size_t{600}, std::size_t{4096}}) {
      ram::bulk512_limit.store(limit);
      vram::bulk512_limit.store(limit);
      for (auto copy : {copy_ram, copy_ram512, copy_vram, copy_vram_off}) { disjoint_and_overlap(copy); guards(copy); }
      basis_contract(); accounting();
      ++limits;
    }
    ram::bulk512_limit.store(ram::kBulk512Unlimited);
    vram::bulk512_limit.store(vram::kBulk512Unlimited);
    std::cout << "TRANSPORT512_BOUNDARY_PASS checks=" << checks << " limits=" << limits
              << " ram_bits=" << MUNDO_X_RAM_BUS_BITS
              << " ram_refined=" << ram::kRefined512 << " ram_bulk=" << ram::kBulk512
              << " vram_refined=" << vram::kRefined512 << " vram_bulk=" << vram::kBulk512 << '\n';
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "TRANSPORT512_BOUNDARY_FAIL " << error.what() << '\n'; return 1;
  }
}
