#include "c08_guest_gpu.hpp"
#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

namespace {
using reverse_windows::GpuVram;
using reverse_windows::GuestGpuC08;
using cosmic_pc::PcMachine;
std::uint64_t checks = 0;
void require(bool ok, const char* why) {
  ++checks;
  if (!ok) throw std::runtime_error(why);
}
struct Temporary {
  std::filesystem::path path;
  Temporary() {
    auto s = (std::filesystem::temp_directory_path() / "vram-v3-contract-XXXXXX").string();
    require(::mkdtemp(s.data()) != nullptr, "temporary directory");
    path = s;
  }
  ~Temporary() { std::error_code ec; std::filesystem::remove_all(path, ec); }
};
struct Guarded {
  void* mapping = MAP_FAILED;
  std::size_t mapped = 0;
  std::uint8_t* data = nullptr;
  explicit Guarded(std::size_t bytes) {
    const auto page = std::size_t(::sysconf(_SC_PAGESIZE));
    const auto usable = std::max(page, (bytes + page - 1) / page * page);
    mapped = usable + 2 * page;
    mapping = ::mmap(nullptr, mapped, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    require(mapping != MAP_FAILED, "guard mapping");
    auto* p = static_cast<std::uint8_t*>(mapping);
    require(::mprotect(p, page, PROT_NONE) == 0 &&
            ::mprotect(p + page + usable, page, PROT_NONE) == 0, "guard protection");
    data = p + page + usable - bytes;
  }
  ~Guarded() { if (mapping != MAP_FAILED) ::munmap(mapping, mapped); }
};
void pattern(std::uint8_t* p, std::size_t n, std::uint64_t seed) {
  for (std::size_t i = 0; i < n; ++i) {
    seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17;
    p[i] = std::uint8_t(seed >> 19);
  }
}
void read_exact(GpuVram& vram, std::uint64_t address, const std::uint8_t* expected,
                std::size_t count) {
  Guarded target(count + 19);
  std::memset(target.data, 0xa6, count + 19);
  require(vram.read(address, target.data + 19, count) == GpuVram::Result::Complete, "read failed");
  require(std::equal(target.data + 19, target.data + 19 + count, expected), "VRAM bytes differ");
  require(std::all_of(target.data, target.data + 19, [](auto b) { return b == 0xa6; }), "prefix overwritten");
}
void bounded_and_durable() {
  Temporary tmp;
  const auto path = tmp.path / "bounded.rqvd";
  constexpr std::uint64_t base = 0x100000;
  std::vector<std::uint8_t> reference((1U << 20) + 16384);
  std::vector<std::size_t> sizes{0,1,8,16,31,32,64,65,127,128,129,4095,4096,4097,1U << 20};
  for (std::size_t n = 33; n < 64; ++n) sizes.push_back(n);
  {
    GpuVram vram(path);
    for (const auto n : sizes) for (const auto misalign : {0U,1U,7U,4093U}) {
      const std::size_t at = 64 + misalign;
      Guarded source(n);
      pattern(source.data, n, 0x53f6e197bf1ULL + n * 13 + misalign);
      const auto before = vram.commits();
      require(vram.write(base + at, source.data, n) == GpuVram::Result::Complete, "bounded write");
      require(vram.commits() == before + (n != 0), "write durability changed");
      std::copy_n(source.data, n, reference.data() + at);
      read_exact(vram, base + at - 17, reference.data() + at - 17, n + 34);
      vram.reset();
      read_exact(vram, base + at - 17, reference.data() + at - 17, n + 34);
    }
    std::array<std::uint8_t,64> tail{};
    pattern(tail.data(), tail.size(), 0xbadc0ffee);
    require(vram.write(GpuVram::kBytes - tail.size(), tail.data(), tail.size()) == GpuVram::Result::Complete,
            "logical end write rejected");
    read_exact(vram, GpuVram::kBytes - tail.size(), tail.data(), tail.size());
    const auto commits = vram.commits();
    require(vram.write(GpuVram::kBytes - 31, tail.data(), 32) == GpuVram::Result::InvalidRange,
            "out-of-range write accepted");
    require(vram.write(UINT64_MAX - 3, tail.data(), 8) == GpuVram::Result::InvalidRange,
            "overflow write accepted");
    require(vram.write(0, nullptr, 1) == GpuVram::Result::InvalidRange, "null write accepted");
    require(vram.commits() == commits, "rejected write committed");
    Guarded untouched(64); std::memset(untouched.data, 0x91, 64);
    require(vram.read(GpuVram::kBytes - 31, untouched.data, 32) == GpuVram::Result::InvalidRange,
            "out-of-range read accepted");
    require(std::all_of(untouched.data, untouched.data + 64, [](auto b) { return b == 0x91; }),
            "rejected read touched output");
  }
  GpuVram reopened(path);
  read_exact(reopened, base, reference.data(), reference.size());
}
void cache_intervals_and_alias() {
  Temporary tmp;
  GpuVram vram(tmp.path / "cache.rqvd");
  constexpr std::uint64_t a = 0x20000, b = a + GpuVram::kResidentBytes;
  std::vector<std::uint8_t> page(GpuVram::kPageBytes), other(page.size());
  pattern(page.data(), page.size(), 0x91a3); pattern(other.data(), other.size(), 0x71ad);
  require(vram.write(a, page.data(), page.size()) == GpuVram::Result::Complete, "first cache page");
  require(vram.write(b, other.data(), other.size()) == GpuVram::Result::Complete, "colliding cache page");
  require(vram.resident_read(a, 1) == nullptr, "cache slot collision retained stale tag");
  read_exact(vram, a, page.data(), page.size());
  read_exact(vram, b, other.data(), other.size());
  vram.reset();
  read_exact(vram, a + 17, page.data() + 17, 33);
  read_exact(vram, a + 101, page.data() + 101, 31);
  require(vram.resident_read(a + 50, 51) == nullptr, "disjoint cache writes marked the gap valid");
  read_exact(vram, a, page.data(), page.size());
  // A public resident view is valid at call entry. The durable source must be
  // consumed before replacing its aliased cache slot; reopen checks qSSD too.
  const auto* source = vram.resident_read(a, page.size());
  require(source != nullptr, "resident source missing");
  require(vram.write(a + 17, source, page.size() - 17) == GpuVram::Result::Complete,
          "cache-source overlap write rejected");
  std::memmove(page.data() + 17, page.data(), page.size() - 17);
  read_exact(vram, a, page.data(), page.size());
  vram.reset();
  read_exact(vram, a, page.data(), page.size());
}

void borrowed_target_alias() {
  Temporary tmp;
  GpuVram vram(tmp.path / "borrowed-target.rqvd");
  constexpr std::uint64_t a = 0x20000, b = a + GpuVram::kResidentBytes;
  std::vector<std::uint8_t> first(GpuVram::kPageBytes), second(first.size());
  pattern(first.data(), first.size(), 0x56ed3); pattern(second.data(), second.size(), 0x149a);
  require(vram.write(a, first.data(), first.size()) == GpuVram::Result::Complete, "alias first write");
  require(vram.write(b, second.data(), second.size()) == GpuVram::Result::Complete, "alias second write");
  for (const bool draw : {false,true}) {
    read_exact(vram, a, first.data(), first.size());
    auto* destination = const_cast<std::uint8_t*>(vram.resident_read(a, first.size()));
    require(destination != nullptr, "borrowed target missing");
    const auto result = draw ? vram.read_draw(b, destination, second.size())
                             : vram.read(b, destination, second.size());
    require(result == GpuVram::Result::Complete && std::equal(second.begin(), second.end(), destination),
            "borrowed destination read changed bytes");
    require(vram.resident_read(a, first.size()) == nullptr, "borrowed target kept stale source tag");
    vram.reset(); read_exact(vram, a, first.data(), first.size());
  }
  for (const auto count : {33U,64U}) {
    read_exact(vram, a, first.data(), first.size());
    auto* destination = const_cast<std::uint8_t*>(vram.resident_read(a, first.size()));
    require(vram.read(a, destination + 7, count) == GpuVram::Result::Complete,
            "resident overlapping read rejected");
    require(std::equal(first.data(), first.data() + count, destination + 7), "resident read lost overlap snapshot");
    require(vram.resident_read(a, first.size()) == nullptr, "overlap destination retained stale tag");
    vram.reset(); read_exact(vram, a, first.data(), first.size());
  }
  auto* pointer = const_cast<std::uint8_t*>(vram.resident_read(a, first.size()));
  auto* end = pointer + GpuVram::kResidentBytes - (a % GpuVram::kResidentBytes);
  require(vram.read(a, end - 1, 2) == GpuVram::Result::InvalidRange, "borrowed target overrun accepted");
}

#if REVERSE_WINDOWS_GPU_READ_VIEW
void read_view_contract() {
  Temporary tmp;
  const auto path = tmp.path / "view.rqvd";
  GpuVram vram(path);
  using View = GpuVram::ReadViewStatus;
  constexpr std::uint64_t at = 0x200007;
  std::vector<std::uint8_t> bytes(8193);
  pattern(bytes.data(), bytes.size(), 0xbee333);
  require(vram.write(at, bytes.data(), bytes.size()) == GpuVram::Result::Complete, "view setup");
  vram.reset();
  const std::uint8_t* output = reinterpret_cast<const std::uint8_t*>(1);
  require(vram.prepare_read_view(at, bytes.size(), output) == View::Ready && output,
          "cold read view not provided");
  require(std::equal(bytes.begin(), bytes.end(), output), "cold view differs");
  const auto commits = vram.commits(), backend = vram.backend_reads();
  const std::uint8_t* again = nullptr;
  require(vram.prepare_read_view(at, bytes.size(), again) == View::Ready && again == output,
          "warm view moved");
  require(vram.backend_reads() == backend && vram.commits() == commits, "warm view accessed backing");
  require(vram.prepare_read_view(GpuVram::kBytes - 1, 2, output) == View::InvalidRange && !output,
          "invalid view leaked old pointer");
  output = again;
  require(vram.prepare_read_view(at, 0, output) == View::NotCacheable && !output, "empty view pointer");
  require(vram.prepare_read_view(GpuVram::kResidentBytes - 7, 64, output) == View::NotCacheable && !output,
          "ring-wrapping view returned contiguous memory");
  vram.set_cache_enabled(false);
  require(vram.prepare_read_view(at, 64, output) == View::NotCacheable && !output, "disabled cache view");
  vram.set_cache_enabled(true);
  require(vram.prepare_read_view(at, 64, output) == View::Ready && output, "cache re-enable view");
  // Force real backing failure on an aligned RAW run after filling its
  // colliding slot and evicting QSSD's decoded-block cache with a 1 MiB write.
  // Cached immutable data may remain readable after external truncation; the
  // original run must be absent from both caches to force an actual I/O error.
  const auto broken_path = tmp.path / "broken-view.rqvd";
  GpuVram broken(broken_path);
  constexpr auto failing_at = std::uint64_t(0x400000);
  const auto alias = failing_at + GpuVram::kResidentBytes;
  std::vector<std::uint8_t> raw(64U << 10);
  pattern(raw.data(), raw.size(), 0x18b5dc);
  require(broken.write(failing_at, raw.data(), raw.size()) == GpuVram::Result::Complete, "failure original setup");
  std::vector<std::uint8_t> eviction(1U << 20);
  pattern(eviction.data(), eviction.size(), 0x25b8c1);
  require(broken.write(alias, eviction.data(), eviction.size()) == GpuVram::Result::Complete, "failure alias setup");
  require(::truncate(broken_path.c_str(), 0) == 0, "truncate private I/O fixture");
  output = reinterpret_cast<const std::uint8_t*>(1);
  require(broken.prepare_read_view(failing_at, raw.size(), output) == View::Unavailable && !output,
          "failed backing read published cache view");
  require(broken.resident_read(failing_at, raw.size()) == nullptr && broken.resident_read(alias, raw.size()) == nullptr,
          "failed fill left damaged slot readable");
}
#endif

void write_view_contract() {
  Temporary tmp;
  GpuVram vram(tmp.path / "write-view.rqvd");
  using Status = GpuVram::WriteViewStatus;
  constexpr std::uint64_t at = 0x300007;
  std::vector<std::uint8_t> original(8193), changed(original.size());
  pattern(original.data(), original.size(), 0x456789);
  pattern(changed.data(), changed.size(), 0x987654);
  require(vram.write(at, original.data(), original.size()) == GpuVram::Result::Complete, "write view setup");
  const auto commits = vram.commits(), journal = vram.journal_bytes();
  unsigned calls = 0;
  const auto reader = [&](std::uint8_t* p, std::size_t n) {
    ++calls; require(n == changed.size(), "writer asked for bytes beyond count");
    std::memcpy(p, changed.data(), n); return true;
  };
  require(vram.write_from(at, 0, reader) == Status::Complete && calls == 0, "empty writer called reader");
  require(vram.write_from(GpuVram::kBytes - 1, 2, reader) == Status::InvalidRange && calls == 0,
          "invalid writer called reader");
  require(vram.write_from(GpuVram::kResidentBytes - 7, 64, reader) == Status::NotCacheable && calls == 0,
          "ring-wrapping writer ran callback");
#if REVERSE_WINDOWS_GPU_WRITE_VIEW
  for (const bool throws : {false,true}) {
    require(vram.write_from(at, changed.size(), [&](std::uint8_t* p, std::size_t n) {
      std::memcpy(p, changed.data(), n / 2);
      if (throws) throw std::runtime_error("injected RAM read failure");
      return false;
    }) == Status::Unavailable, "reader failure was accepted");
    require(vram.commits() == commits && vram.journal_bytes() == journal, "reader failure persisted prefix");
    require(vram.resident_read(at, original.size()) == nullptr, "reader failure published prefix");
    read_exact(vram, at, original.data(), original.size());
  }
  require(vram.write_from(at, changed.size(), reader) == Status::Complete && calls == 1,
          "write view did not consume exactly one snapshot");
  require(vram.commits() == commits + 1, "write view changed transaction count");
  read_exact(vram, at, changed.data(), changed.size());
  vram.reset(); read_exact(vram, at, changed.data(), changed.size());
  // Complete cached pages retain their untouched bytes across a short view
  // upload; exact valid intervals must not turn into holes or fabricated data.
  constexpr std::uint64_t whole = 0x400000;
  std::vector<std::uint8_t> page(GpuVram::kPageBytes);
  pattern(page.data(), page.size(), 0x724ac);
  require(vram.write(whole, page.data(), page.size()) == GpuVram::Result::Complete, "edge setup");
  for (const auto n : {1U,33U}) {
    const auto inside = n == 1 ? 3U : 4090U;
    if (inside + n > page.size()) {
      // Seed the following page so both edges start with authoritative data.
      page.resize(2 * GpuVram::kPageBytes);
      pattern(page.data() + GpuVram::kPageBytes, GpuVram::kPageBytes, 0x81cda);
      require(vram.write(whole + GpuVram::kPageBytes, page.data() + GpuVram::kPageBytes,
                         GpuVram::kPageBytes) == GpuVram::Result::Complete, "second edge setup");
    }
    require(vram.write_from(whole + inside, n, [&](std::uint8_t* p, std::size_t count) {
      require(count == n, "short upload count changed"); std::memset(p, 0x68, count); return true;
    }) == Status::Complete, "short view upload");
    std::fill_n(page.data() + inside, n, 0x68);
    const auto* current = vram.resident_read(whole, page.size());
    require(current && std::equal(page.begin(), page.end(), current), "partial view lost cached page edges");
  }
#else
  require(vram.write_from(at, changed.size(), reader) == Status::NotCacheable && calls == 0,
          "disabled write view consumed callback");
  read_exact(vram, at, original.data(), original.size());
#endif
}

// Independent scalar oracle for the persistent format, deliberately avoiding
// QssdDisk's optimized digest helpers for both encoded and decoded checksums.
std::uint64_t scalar_fnv(const std::uint8_t* p, std::size_t n) {
  std::uint64_t h = 14695981039346656037ULL;
  for (std::size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 1099511628211ULL; }
  return h;
}
std::uint64_t little(const std::uint8_t* p, std::size_t n) {
  std::uint64_t value = 0;
  for (std::size_t i = 0; i < n; ++i) value |= std::uint64_t(p[i]) << (8 * i);
  return value;
}
void scalar_journal_oracle() {
  Temporary tmp;
  for (const auto pages : {4U,5U,7U,8U,9U,15U,16U,17U}) {
    const auto path = tmp.path / (std::to_string(pages) + ".rqvd");
    std::vector<std::uint8_t> data(pages * GpuVram::kPageBytes);
    pattern(data.data(), data.size(), 0x432910ULL + pages);
    {
      GpuVram vram(path);
      require(vram.write(0, data.data(), data.size()) == GpuVram::Result::Complete, "digest fixture write");
    }
    std::ifstream file(path, std::ios::binary);
    std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    require(bytes.size() >= 64 && std::memcmp(bytes.data(), "RQVD0001", 8) == 0, "journal header");
    require(little(bytes.data() + 32, 8) == scalar_fnv(bytes.data(), 32), "header hash differs from scalar");
    std::size_t at = 64, raw = 0, commits = 0;
    while (at < bytes.size()) {
      require(bytes.size() - at >= 56, "short record");
      const auto* header = bytes.data() + at;
      const auto kind = little(header + 4, 4), len = little(header + 16, 4);
      require(std::memcmp(header, "QBLK", 4) == 0 && len <= GpuVram::kPageBytes &&
              len + 56 <= bytes.size() - at, "record bounds");
      const auto* footer = header + 40 + len;
      require(std::memcmp(footer, "QEND", 4) == 0 && little(footer + 4, 4) == len + 56,
              "record footer");
      require(little(footer + 8, 8) == scalar_fnv(header, 40 + len), "encoded hash differs from scalar");
      if (kind == 1) {
        const auto block = little(header + 8, 8);
        require(len == GpuVram::kPageBytes && block < pages, "RAW bounds");
        require(little(header + 24, 8) == scalar_fnv(header + 40, len), "payload hash differs from scalar");
        require(std::equal(header + 40, header + 40 + len, data.data() + block * len), "RAW data changed");
        ++raw;
      } else {
        require(kind == 5 && len == 0, "dense distinct fixture unexpectedly compressed"); ++commits;
      }
      at += 56 + len;
    }
    require(raw == pages && commits == 1 && at == bytes.size(), "raw/commit record inventory");
    GpuVram reopened(path); read_exact(reopened, 0, data.data(), data.size());
  }
}

struct Device {
  Temporary tmp;
  PcMachine pc{PcMachine::high_ram_address_space(64ULL << 30, true), 32U << 20};
  GuestGpuC08 gpu{pc, tmp.path / "device.rqvd", [](std::uint32_t, std::uint16_t) { return true; }};
  Device() { gpu.reset(); gpu.config_write(4, 2, 6); }
  void put(unsigned reg, unsigned value) { require(gpu.write32(RWGPU_BAR_DEFAULT + reg, value), "MMIO write"); }
  unsigned command(unsigned op, std::uint64_t from, std::uint64_t into, std::size_t count) {
    put(RWGPU_REG_OFFSET_LO, unsigned(from)); put(RWGPU_REG_OFFSET_HI, unsigned(from >> 32));
    put(RWGPU_REG_AUX_LO, unsigned(into)); put(RWGPU_REG_AUX_HI, unsigned(into >> 32));
    put(RWGPU_REG_LENGTH, unsigned(count)); put(RWGPU_REG_LENGTH_HI, 0);
    auto ticket = gpu.read32(RWGPU_BAR_DEFAULT + RWGPU_REG_COMPLETED) + 1; if (!ticket) ++ticket;
    put(RWGPU_REG_TICKET, ticket); put(RWGPU_REG_DOORBELL, op);
    require(gpu.read32(RWGPU_BAR_DEFAULT + RWGPU_REG_COMPLETED) == ticket, "command did not complete");
    return gpu.read32(RWGPU_BAR_DEFAULT + RWGPU_REG_STATUS);
  }
};
std::uint64_t device_counter(const Device& d, const char* key) {
  std::ostringstream out;
  d.gpu.write_json(out);
  const auto text = out.str(), token = std::string("\"") + key + "\":";
  const auto at = text.find(token);
  require(at != std::string::npos, "GPU route counter missing from diagnostics");
  return std::stoull(text.substr(at + token.size()));
}
void public_view_routing_contract() {
  Device d;
  constexpr std::uint64_t source = 0x600003, target = 0x800007, address = 0x1000017;
  std::vector<std::uint8_t> input(8193);
  pattern(input.data(), input.size(), 0x2198df);
  d.pc.cpu.memory.write_block(source, input.data(), input.size());
  const auto download = [&](std::uint64_t from, std::size_t bytes) {
    std::vector<std::uint8_t> output(bytes + 32, 0x5a);
    d.pc.cpu.memory.write_block(target - 16, output.data(), output.size());
    require(d.command(RWGPU_DOWNLOAD, from, target, bytes) == RWGPU_OK, "routing download failed");
    d.pc.cpu.memory.read_block(target - 16, output.data(), output.size());
    require(std::equal(input.begin(), input.begin() + bytes, output.begin() + 16), "routing download payload");
    require(std::all_of(output.begin(), output.begin() + 16, [](auto b) { return b == 0x5a; }) &&
            std::all_of(output.end() - 16, output.end(), [](auto b) { return b == 0x5a; }), "routing guards");
  };
  require(device_counter(d, "vram_write_view_bytes") == 0 &&
          device_counter(d, "vram_read_view_bytes") == 0, "fresh device has route bytes");
  require(d.command(RWGPU_UPLOAD, source, address, input.size()) == RWGPU_OK, "routing upload failed");
  const auto write_bytes = REVERSE_WINDOWS_GPU_WRITE_VIEW ? input.size() : 0;
  require(device_counter(d, "vram_write_view_bytes") == write_bytes,
          "public upload did not use the configured write view route");
  d.gpu.set_vram_cache_enabled(false);
  d.gpu.set_vram_cache_enabled(true);
  download(address, input.size());
  const auto read_bytes = REVERSE_WINDOWS_GPU_READ_VIEW ? input.size() : 0;
  require(device_counter(d, "vram_read_view_bytes") == read_bytes,
          "cold public download did not use the configured read view route");
  const auto resident_before = d.gpu.resident_download_bytes();
  download(address, input.size());
  require(device_counter(d, "vram_read_view_bytes") == read_bytes &&
          d.gpu.resident_download_bytes() == resident_before + input.size(),
          "resident download was incorrectly counted as a cache fill view");

  // Neither new path may claim bytes when its cache window is unavailable.
  d.gpu.set_vram_cache_enabled(false);
  require(d.command(RWGPU_UPLOAD, source, address, input.size()) == RWGPU_OK, "cache-disabled upload");
  download(address, input.size());
  require(device_counter(d, "vram_write_view_bytes") == write_bytes &&
          device_counter(d, "vram_read_view_bytes") == read_bytes, "disabled cache claimed view bytes");
  d.gpu.set_vram_cache_enabled(true);
  constexpr auto wraps = std::uint64_t(GpuVram::kResidentBytes - 7);
  require(d.command(RWGPU_UPLOAD, source, wraps, 64) == RWGPU_OK, "ring-wrap upload");
  d.gpu.set_vram_cache_enabled(false);
  d.gpu.set_vram_cache_enabled(true);
  download(wraps, 64);
  require(device_counter(d, "vram_write_view_bytes") == write_bytes &&
          device_counter(d, "vram_read_view_bytes") == read_bytes, "ring-wrap fallback claimed view bytes");
}
void public_transfer_contract() {
  Device d;
  constexpr std::uint64_t source = 0x200003, target = 0x400007, address = 0x1000017;
  std::vector<std::uint8_t> reference(8192), output(reference.size() + 32, 0x9b);
  pattern(reference.data(), reference.size(), 0x3a45b66);
  d.pc.cpu.memory.write_block(source, reference.data(), reference.size());
  require(d.command(RWGPU_UPLOAD, source, address, reference.size()) == RWGPU_OK, "public upload");
  for (const bool reverse : {false,true}) {
    const auto from = reverse ? address + 17 : address;
    const auto into = reverse ? address : address + 17;
    require(d.command(RWGPU_COPY, from, into, reference.size() - 17) == RWGPU_OK, "overlapping copy");
    std::memmove(reference.data() + (reverse ? 0 : 17), reference.data() + (reverse ? 17 : 0),
                 reference.size() - 17);
    d.pc.cpu.memory.write_block(target - 16, output.data(), output.size());
    require(d.command(RWGPU_DOWNLOAD, address, target, reference.size()) == RWGPU_OK, "public download");
    d.pc.cpu.memory.read_block(target - 16, output.data(), output.size());
    require(std::equal(reference.begin(), reference.end(), output.begin() + 16), "overlap COPY lost snapshot");
    require(std::all_of(output.begin(), output.begin() + 16, [](auto b) { return b == 0x9b; }) &&
            std::all_of(output.end() - 16, output.end(), [](auto b) { return b == 0x9b; }), "DMA guards");
    std::fill(output.begin(), output.end(), 0x9b);
  }
  // The claimed device range intersects only the final byte. Preflight must
  // reject the complete command before reading a source or writing a prefix.
  const auto denied = target + reference.size() - 1;
  d.pc.cpu.mmio_range_claim_hook = [denied](std::uint64_t p, std::size_t n) {
    return p <= denied && n > denied - p;
  };
  const auto stats = d.gpu.pcie_endpoint().stats();
  const auto journal = d.gpu.vram_journal_bytes();
  d.pc.cpu.memory.write_block(target - 16, output.data(), output.size());
  require(d.command(RWGPU_DOWNLOAD, address, target, reference.size()) == RWGPU_INVALID,
          "claimed tail download accepted");
  require(d.command(RWGPU_UPLOAD, target, address, reference.size()) == RWGPU_INVALID,
          "claimed tail upload accepted");
  d.pc.cpu.memory.read_block(target - 16, output.data(), output.size());
  require(std::all_of(output.begin(), output.end(), [](auto b) { return b == 0x9b; }),
          "rejected DMA modified destination prefix");
  require(d.gpu.pcie_endpoint().stats().read_bytes == stats.read_bytes &&
          d.gpu.pcie_endpoint().stats().write_bytes == stats.write_bytes &&
          d.gpu.vram_journal_bytes() == journal, "rejected DMA touched payload or durable data");
}
}
int main() {
  try {
    bounded_and_durable(); cache_intervals_and_alias(); borrowed_target_alias(); public_transfer_contract();
    public_view_routing_contract(); write_view_contract(); scalar_journal_oracle();
#if REVERSE_WINDOWS_GPU_READ_VIEW
    read_view_contract();
#endif
    std::cout << "VRAM_TRANSPORT_CONTRACT_PASS checks=" << checks << '\n';
  } catch (const std::exception& e) {
    std::cerr << "VRAM_TRANSPORT_CONTRACT_FAIL " << e.what() << '\n'; return 1;
  }
}
