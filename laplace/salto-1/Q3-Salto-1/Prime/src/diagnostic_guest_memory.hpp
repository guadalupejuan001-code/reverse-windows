#pragma once

#include "x86_cpu.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <new>
#include <vector>

namespace reverse_windows {

// Host inspection only. The owner MUST stop all processors and DMA writers
// before constructing this object, and retain that exclusion until read ends.
// Copying paging registers alone does not make live RAM a coherent snapshot.
enum class GuestReadError {
  None, InvalidRange, TooLarge, AddressOverflow, UnsupportedPaging,
  FiveLevelUnsupported, A20Disabled, InvalidPhysicalWidth, InvalidCr3,
  NonCanonical, StateChanged, NotPresent, ReservedEntry, Unsupported1GiB,
  PhysicalReadFailed, AllocationFailed
};

inline const char* guest_read_error_name(GuestReadError error) noexcept {
  switch (error) {
    case GuestReadError::None: return "ok";
    case GuestReadError::InvalidRange: return "invalid_range";
    case GuestReadError::TooLarge: return "read_too_large";
    case GuestReadError::AddressOverflow: return "address_overflow";
    case GuestReadError::UnsupportedPaging: return "unsupported_paging";
    case GuestReadError::FiveLevelUnsupported: return "five_level_paging_unsupported";
    case GuestReadError::A20Disabled: return "a20_disabled";
    case GuestReadError::InvalidPhysicalWidth: return "invalid_physical_width";
    case GuestReadError::InvalidCr3: return "invalid_cr3";
    case GuestReadError::NonCanonical: return "noncanonical_address";
    case GuestReadError::StateChanged: return "paging_state_changed";
    case GuestReadError::NotPresent: return "page_not_present";
    case GuestReadError::ReservedEntry: return "reserved_page_entry";
    case GuestReadError::Unsupported1GiB: return "one_gib_page_unsupported";
    case GuestReadError::PhysicalReadFailed: return "physical_read_failed";
    case GuestReadError::AllocationFailed: return "host_allocation_failed";
  }
  return "unknown";
}

struct GuestPagingSnapshot {
  std::uint32_t cr0 = 0, cr4 = 0;
  std::uint64_t cr3 = 0, efer = 0;
  bool a20 = false, one_gib_pages = false;
  unsigned physical_bits = 0;
};

struct GuestReadSpan {
  std::uint64_t va = 0, gpa = 0;
  std::size_t length = 0;
  std::uint64_t page_size = 0;
};

struct GuestTranslation {
  bool success = false;
  GuestReadError error = GuestReadError::None;
  cosmic_pc::DiagnosticReadStatus physical_status = cosmic_pc::DiagnosticReadStatus::Ok;
  std::uint64_t va = 0, gpa = 0, page_size = 0, bytes_left = 0, entry_address = 0;
  unsigned level = 0;
};

struct GuestReadResult {
  bool success = false;
  GuestReadError error = GuestReadError::None;
  cosmic_pc::DiagnosticReadStatus physical_status = cosmic_pc::DiagnosticReadStatus::Ok;
  // Number of bytes inspected successfully before a failure, NOT valid output
  // bytes. The output buffer is only committed after the entire read succeeds.
  std::size_t bytes_read = 0;
  std::uint64_t fault_va = 0, entry_address = 0;
  unsigned level = 0;
  std::vector<GuestReadSpan> spans;
};

class DiagnosticGuestMemory {
 public:
  static constexpr std::size_t kMaxReadBytes = 64 * 1024;

  explicit DiagnosticGuestMemory(const cosmic_pc::Cpu& cpu) noexcept
      : cpu_(cpu), snapshot_{cpu.cr0, cpu.cr4, cpu.cr3, cpu.efer,
          cpu.a20_enabled, cpu.windows_x64_profile(), cpu.diagnostic_physical_address_bits()} {}

  const GuestPagingSnapshot& snapshot() const noexcept { return snapshot_; }

  bool state_unchanged() const noexcept {
    return snapshot_.cr0 == cpu_.cr0 && snapshot_.cr3 == cpu_.cr3 &&
        snapshot_.cr4 == cpu_.cr4 && snapshot_.efer == cpu_.efer &&
        snapshot_.a20 == cpu_.a20_enabled &&
        snapshot_.one_gib_pages == cpu_.windows_x64_profile() &&
        snapshot_.physical_bits == cpu_.diagnostic_physical_address_bits();
  }

  static bool canonical(std::uint64_t address) noexcept {
    return (address >> 47) == 0 || (address >> 47) == 0x1ffff;
  }

  GuestTranslation walk(std::uint64_t va) const noexcept {
    GuestTranslation result;
    result.va = va;
    const auto fail = [&](GuestReadError error) {
      result.error = error;
      return result;
    };
    if (!state_unchanged()) return fail(GuestReadError::StateChanged);
    if (!(snapshot_.cr0 & 0x80000000U) || !(snapshot_.cr0 & 1U) ||
        !(snapshot_.cr4 & 0x20U) || !(snapshot_.efer & 0x400U))
      return fail(GuestReadError::UnsupportedPaging);
    if (snapshot_.cr4 & (1U << 12)) return fail(GuestReadError::FiveLevelUnsupported);
    if (!snapshot_.a20) return fail(GuestReadError::A20Disabled);
    if (snapshot_.physical_bits < 32 || snapshot_.physical_bits > 52)
      return fail(GuestReadError::InvalidPhysicalWidth);
    if (!canonical(va)) return fail(GuestReadError::NonCanonical);

    constexpr std::uint64_t physical_field = 0x000ffffffffff000ULL;
    const auto address_mask = ((std::uint64_t{1} << snapshot_.physical_bits) - 1) & ~std::uint64_t{4095};
    const auto cr3_allowed = address_mask | ((snapshot_.cr4 & (1U << 17)) ? 0xfffULL : 0x18ULL);
    if (snapshot_.cr3 & ~cr3_allowed) return fail(GuestReadError::InvalidCr3);
    std::uint64_t table = snapshot_.cr3 & address_mask;
    for (unsigned level = 4; level != 0; --level) {
      const unsigned shift = 12 + 9 * (level - 1);
      const auto entry_address = table + (((va >> shift) & 511) * 8);
      result.entry_address = entry_address;
      result.level = level;
      std::array<std::uint8_t, 8> bytes{};
      result.physical_status = cpu_.diagnostic_read_physical(entry_address, bytes.data(), bytes.size());
      if (result.physical_status != cosmic_pc::DiagnosticReadStatus::Ok)
        return fail(GuestReadError::PhysicalReadFailed);
      std::uint64_t entry = 0;
      for (unsigned i = 0; i < bytes.size(); ++i) entry |= std::uint64_t{bytes[i]} << (8 * i);
      if (!(entry & 1)) return fail(GuestReadError::NotPresent);
      if ((entry & (physical_field & ~address_mask)) ||
          ((entry >> 63) && !(snapshot_.efer & 0x800U)) ||
          (level == 4 && (entry & 0x80U)))
        return fail(GuestReadError::ReservedEntry);
      const bool large = (level == 3 || level == 2) && (entry & 0x80U);
      if (large && level == 3 && !snapshot_.one_gib_pages)
        return fail(GuestReadError::Unsupported1GiB);
      const auto page_size = large ? std::uint64_t{1} << shift : std::uint64_t{4096};
      const auto offset_mask = page_size - 1;
      // Bit 12 is PAT for large leaves. Bits 13 through the leaf's offset
      // width are reserved; bit 7 in a 4-KiB PTE is PAT, not PS.
      if (large && (entry & (offset_mask & ~std::uint64_t{0x1fff})))
        return fail(GuestReadError::ReservedEntry);
      if (large || level == 1) {
        result.gpa = (entry & address_mask & ~offset_mask) | (va & offset_mask);
        result.page_size = page_size;
        result.bytes_left = page_size - (va & offset_mask);
        if (!state_unchanged()) return fail(GuestReadError::StateChanged);
        result.success = true;
        return result;
      }
      table = entry & address_mask;
    }
    return fail(GuestReadError::ReservedEntry);
  }

  GuestReadResult read(std::uint64_t va, std::uint8_t* output, std::size_t bytes) const {
    GuestReadResult result;
    result.fault_va = va;
    if (bytes > kMaxReadBytes) { result.error = GuestReadError::TooLarge; return result; }
    if (bytes && !output) { result.error = GuestReadError::InvalidRange; return result; }
    if (bytes) std::fill_n(output, bytes, std::uint8_t{0});
    if (!state_unchanged()) { result.error = GuestReadError::StateChanged; return result; }
    if (bytes && va > UINT64_MAX - (bytes - 1)) {
      result.error = GuestReadError::AddressOverflow; return result;
    }
    if (!bytes) { result.success = true; return result; }
    try {
      std::vector<std::uint8_t> temporary(bytes);
      result.spans.reserve(bytes / 4096 + 2);
      while (result.bytes_read < bytes) {
        const auto address = va + result.bytes_read;
        const auto mapping = walk(address);
        result.fault_va = address;
        result.entry_address = mapping.entry_address;
        result.level = mapping.level;
        result.physical_status = mapping.physical_status;
        if (!mapping.success) { result.error = mapping.error; return result; }
        // Split even huge mappings at 4 KiB so every backing representation,
        // MMIO aperture and high-memory boundary is checked independently.
        const auto count = std::min<std::size_t>({bytes - result.bytes_read,
            std::size_t(mapping.bytes_left), std::size_t(4096 - (address & 4095))});
        result.physical_status = cpu_.diagnostic_read_physical(mapping.gpa,
            temporary.data() + result.bytes_read, count);
        if (result.physical_status != cosmic_pc::DiagnosticReadStatus::Ok) {
          result.error = GuestReadError::PhysicalReadFailed; return result;
        }
        result.spans.push_back({address, mapping.gpa, count, mapping.page_size});
        result.bytes_read += count;
      }
      if (!state_unchanged()) { result.error = GuestReadError::StateChanged; return result; }
      std::memcpy(output, temporary.data(), bytes);
      result.success = true;
      result.fault_va = 0;
      result.entry_address = 0;
      result.level = 0;
      return result;
    } catch (const std::bad_alloc&) {
      result.error = GuestReadError::AllocationFailed;
      return result;
    }
  }

 private:
  const cosmic_pc::Cpu& cpu_;
  const GuestPagingSnapshot snapshot_;
};

}  // namespace reverse_windows
