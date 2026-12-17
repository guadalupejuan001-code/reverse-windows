#pragma once

#include <cstddef>
#include <cstdint>

namespace reverse_windows {

// A non-prefetchable 32-bit memory BAR in the C06 PCI memory aperture.
template<std::uint32_t Size>
class PciMemoryBar {
    static_assert(Size >= 16 && (Size & (Size - 1)) == 0);
    static constexpr std::uint32_t mask = ~(Size - 1U);
    std::uint32_t bits_, address_;

public:
    // Like a guest write, an initial address outside the aperture decodes nothing.
    explicit constexpr PciMemoryBar(std::uint32_t address) noexcept
        : bits_(address & mask), address_(inside(bits_) ? bits_ : 0) {}
    static constexpr bool inside(std::uint32_t base) noexcept {
        return base >= 0xe0000000U && base <= 0xe2000000U - Size;
    }

    std::uint32_t address() const noexcept { return address_; }
    std::uint32_t config() const noexcept { return bits_ == mask ? mask : address_; }
    bool claims(std::uint64_t start,std::size_t length) const noexcept {
        return bits_ != mask && address_ && length && start < std::uint64_t(address_) + Size &&
               (start >= address_ || length > address_ - start);
    }

    // A byte-wise probe or move can temporarily put the BAR outside the aperture.
    // Keep those lanes while config reads zero and MMIO decoding stays disabled.
    bool write(unsigned offset,unsigned width,std::uint32_t value) noexcept {
        if ((width != 1 && width != 2 && width != 4) || width > 4 - (offset & 3U)) return false;
        const unsigned shift = (offset & 3U) * 8;
        const auto lanes = (UINT32_MAX >> ((4 - width) * 8)) << shift;
        const auto prior = bits_;
        bits_ = ((bits_ & ~lanes) | ((value << shift) & lanes)) & mask;
        if (bits_ == mask) return prior != mask || width == 4; // Keep the last address in telemetry.
        address_ = inside(bits_) ? bits_ : 0;
        return false;
    }
};

} // namespace reverse_windows
