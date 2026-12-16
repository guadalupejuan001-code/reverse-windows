#pragma once
#include "mundo_x/ether_seed_page.hpp"
#include "mundo_x/state/rule.hpp"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace reverse_windows {
class RepeatingPage;
class DmaDigests;
// Windows sees sector-accurate bytes, independent of the host storage backend.
class BlockDisk {
 public:
  struct SeedHint {
    // Offset in the captured write operand, not in guest RAM or the disk.
    std::size_t offset = 0;
    mundo_x::EtherSeedPageV1 page;
  };
  using SeedHints = std::vector<SeedHint>;
  virtual ~BlockDisk() = default;
  virtual std::uint64_t bytes() const noexcept = 0;
  virtual std::uint64_t sectors() const noexcept = 0;
  virtual bool writable() const noexcept { return true; }
  // Zero denotes a backend without a modeled device clock.
  virtual std::uint64_t clock_hz() const noexcept { return 0; }
  virtual bool read_bytes(std::uint64_t offset, std::uint8_t* dest, std::size_t size) = 0;
  virtual bool read(std::uint64_t lba, std::uint16_t count, std::uint8_t* dest) = 0;
  virtual bool write(std::uint64_t lba, std::uint16_t count, const std::uint8_t* source) = 0;
  virtual bool write_bytes(std::uint64_t offset, std::size_t size, const std::uint8_t* source) {
    constexpr std::size_t sector = 512;
    return size && !(offset % sector) && !(size % sector) && size / sector <= UINT16_MAX &&
           write(offset / sector,static_cast<std::uint16_t>(size / sector),source);
  }
  // A complete, owned operand, not a hint. A rejected commit is final.
  virtual bool accepts_repeated_page() const noexcept { return false; }
  virtual bool write_repeated(std::uint64_t, std::size_t, const RepeatingPage&) { return false; }
  virtual bool accepts_seed_hints() const noexcept { return false; }
  // Source bytes remain authoritative. A derived backend can use a hint only
  // after checking its complete projection against that captured operand.
  virtual bool write_bytes_hinted(std::uint64_t offset, std::size_t size,
                                 const std::uint8_t* source, const SeedHints& hints) {
    (void)hints;
    return write_bytes(offset, size, source);
  }
  // The optional scratch belongs to the bus owner for this call only.
  // Generic disks and backends without a content digest ignore it.
  virtual bool write_captured(std::uint64_t offset,std::size_t bytes,const std::uint8_t* data,
                              const SeedHints* hints,DmaDigests*) {
    return hints && !hints->empty() ? write_bytes_hinted(offset,bytes,data,*hints)
                                   : write_bytes(offset,bytes,data);
  }
  // What [offset, offset + size) is, in the common state domain of Mundo X,
  // without producing its bytes: constants, patterns, seeds and references to
  // this disk's immutable records. Everything a read would validate has been
  // validated when this returns a rule. nullopt: the backend has no
  // description for that interval and the caller reads bytes.
  virtual std::optional<mundo_x::state::Rule> describe(std::uint64_t offset, std::size_t size) {
    (void)offset; (void)size;
    return std::nullopt;
  }
  // The immutable source that described rules cite, if the backend has one.
  virtual std::shared_ptr<const mundo_x::state::Source> immutable_source() const { return {}; }
  // Complete a guest FLUSH CACHE with the host backend's real sync barrier.
  virtual bool flush() = 0;
};
}  // namespace reverse_windows
