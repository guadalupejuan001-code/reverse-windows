#pragma once

#include "qram.hpp"

#include <array>
#include <limits>

namespace mundo_x_qram {

// Physical-address view for a VM. CPU loads observe definite Z values, and
// CPU stores preserve transaction boundaries on the same world as QRAM swaps.
class QramVmMemory {
 public:
  static constexpr std::size_t page_bytes = 4096;
  static constexpr std::size_t word_bytes = 8;

  QramVmMemory(InfiniteSession& world, std::uint64_t physical_base, std::string first_site,
               std::size_t bytes = page_bytes)
      : physical_base_(physical_base),
        bank_(world, std::move(first_site), word_count(physical_base, bytes), word_bytes * 8) {}

  std::uint64_t physical_base() const { return physical_base_; }
  std::size_t size_bytes() const { return bank_.size_bytes(); }
  const QramLayout& layout() const { return bank_.layout(); }
  std::size_t exchange_word() { return bank_.exchange(); }

  std::uint64_t load(std::uint64_t address, std::size_t width) const {
    check_width(width);
    std::array<std::uint8_t, word_bytes> bytes{};
    read_bytes(address, bytes.data(), width);
    std::uint64_t value = 0;
    for (std::size_t n = 0; n < width; ++n)
      value |= std::uint64_t{bytes[n]} << (n * 8);
    return value;
  }

  void store(std::uint64_t address, std::size_t width, std::uint64_t value) {
    check_width(width);
    std::array<std::uint8_t, word_bytes> bytes{};
    for (std::size_t n = 0; n < width; ++n)
      bytes[n] = static_cast<std::uint8_t>(value >> (n * 8));
    write_bytes(address, bytes.data(), width);
  }

  void read_bytes(std::uint64_t address, std::uint8_t* output, std::size_t size) const {
    bank_.read_bytes(offset(address), output, size);
  }

  void write_bytes(std::uint64_t address, const std::uint8_t* input, std::size_t size) {
    bank_.write_bytes(offset(address), input, size);
  }

 private:
  static std::size_t word_count(std::uint64_t base, std::size_t bytes) {
    if (bytes == 0 || bytes % word_bytes != 0)
      throw std::invalid_argument("VM bank size must be a positive multiple of eight bytes");
    if (bytes - 1 > std::numeric_limits<std::uint64_t>::max() - base)
      throw std::out_of_range("VM bank would overflow the physical address space");
    return bytes / word_bytes;
  }

  static void check_width(std::size_t width) {
    if (width != 1 && width != 2 && width != 4 && width != 8)
      throw std::invalid_argument("VM access width must be 1, 2, 4 or 8 bytes");
  }

  std::size_t offset(std::uint64_t address) const {
    if (address < physical_base_ || address - physical_base_ > size_bytes())
      throw std::out_of_range("VM physical address is outside the QRAM bank");
    return static_cast<std::size_t>(address - physical_base_);
  }

  std::uint64_t physical_base_;
  Qram bank_;
};

}  // namespace mundo_x_qram
