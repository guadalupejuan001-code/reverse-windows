#pragma once

#include <array>
#include <cstdint>
#include <optional>

namespace reverse_windows {

// NVMe PCIe Transport, sections 3.5.2 and 3.8.4. The table and the PBA
// occupy separate 4 KiB regions of BAR0, beyond the NVMe doorbells.
class QssdNvmeMsix final {
public:
    static constexpr unsigned capability = 0x60, table_offset = 0x2000, pba_offset = 0x3000;
    static constexpr unsigned vectors = 17, entry_bytes = 16;

    struct Evidence {
        bool enabled, function_mask;
        std::uint32_t vector_mask, pending;
        std::uint64_t signaled, delivered, rejected;
    };

    bool enabled() const noexcept { return enabled_; }
    Evidence evidence() const noexcept {
        std::uint32_t mask = 0;
        for (unsigned i = 0; i < vectors; ++i)
            mask |= (table_[i][3] & 1U) << i;
        return {enabled_, function_mask_, mask, pending_, signaled_, delivered_, rejected_};
    }

    std::uint32_t capability_word(unsigned offset) const noexcept {
        switch (offset) {
        case capability:
            return 0x11U | ((vectors - 1U) << 16) |
                   (function_mask_ ? 1U << 30 : 0) | (enabled_ ? 1U << 31 : 0);
        case capability + 4: return table_offset; // BAR indicator is zero.
        case capability + 8: return pba_offset;
        default: return 0;
        }
    }

    bool set_control(unsigned offset, unsigned width, std::uint32_t value) noexcept {
        const auto end = offset + width;
        if (offset > capability + 3 || end <= capability + 3) return false;
        const auto high = (value >> (8U * (capability + 3 - offset))) & 0xffU;
        const bool enable = (high & 0x80U) != 0, mask = (high & 0x40U) != 0;
        const bool changed = enable != enabled_ || mask != function_mask_;
        enabled_ = enable;
        function_mask_ = mask;
        return changed;
    }

    std::optional<std::uint64_t> read(std::uint64_t offset, unsigned width) const noexcept {
        if (!aligned_access(offset,width)) return std::nullopt;
        if (pba_region(offset)) return extract(pending_,offset - pba_offset,width);
        if (!table_region(offset)) return std::nullopt;
        const auto relative = offset - table_offset;
        const auto& entry = table_[relative / entry_bytes];
        const auto within = unsigned(relative % entry_bytes);
        const auto index = within / 4;
        if (width == 8) return entry[index] | (std::uint64_t(entry[index + 1]) << 32);
        return extract(entry[index],within & 3U,width);
    }

    bool write(std::uint64_t offset, unsigned width, std::uint64_t value) noexcept {
        if (!table_region(offset)) return pba_region(offset); // PBA is read-only.
        if (!aligned_access(offset,width)) return true;
        const auto relative = offset - table_offset;
        auto& entry = table_[relative / entry_bytes];
        const auto within = unsigned(relative % entry_bytes);
        const auto word = within / 4;
        if (width == 8) {
            set_table_word(entry,word,static_cast<std::uint32_t>(value));
            set_table_word(entry,word + 1,static_cast<std::uint32_t>(value >> 32));
        } else {
            const auto shift = (within & 3U) * 8;
            const auto mask = static_cast<std::uint32_t>(width_mask(width)) << shift;
            const auto updated = (entry[word] & ~mask) | ((static_cast<std::uint32_t>(value) << shift) & mask);
            set_table_word(entry,word,updated);
        }
        return true;
    }

    void raise(unsigned vector) noexcept { pending_ |= 1U << vector; }
    void clear_pending() noexcept { pending_ = 0; }

    template <class Send>
    void deliver(Send&& send) {
        if (!enabled_ || function_mask_ || !pending_) return;
        for (unsigned i = 0; i < vectors; ++i) {
            const auto bit = 1U << i;
            const auto& entry = table_[i];
            if (!(pending_ & bit) || (entry[3] & 1U)) continue;
            const auto address = entry[0] | (std::uint64_t(entry[1]) << 32);
            ++signaled_;
            if (entry[2] <= UINT16_MAX && send(address,static_cast<std::uint16_t>(entry[2]))) {
                pending_ &= ~bit;
                ++delivered_;
            } else {
                ++rejected_;
            }
        }
    }

private:
    using Entry = std::array<std::uint32_t,4>;
    std::array<Entry,vectors> table_ = [] {
        std::array<Entry,vectors> table{};
        for (auto& entry : table) entry[3] = 1;
        return table;
    }();
    std::uint32_t pending_ = 0;
    std::uint64_t signaled_ = 0, delivered_ = 0, rejected_ = 0;
    bool enabled_ = false, function_mask_ = false;

    static bool aligned_access(std::uint64_t offset,unsigned width) noexcept {
        return (width == 1 || width == 2 || width == 4 || width == 8) && !(offset & (width - 1));
    }
    static bool table_region(std::uint64_t offset) noexcept {
        return offset >= table_offset && offset < table_offset + vectors * entry_bytes;
    }
    static bool pba_region(std::uint64_t offset) noexcept {
        return offset >= pba_offset && offset < pba_offset + 8;
    }
    static std::uint64_t width_mask(unsigned width) noexcept {
        return UINT64_MAX >> (64 - width * 8);
    }
    static std::uint64_t extract(std::uint64_t value,std::uint64_t offset,unsigned width) noexcept {
        return (value >> (offset * 8)) & width_mask(width);
    }
    static void set_table_word(Entry& entry,unsigned index,std::uint32_t value) noexcept {
        // The low address bits and unused Vector Control bits are reserved.
        const auto mask = index == 0 ? ~3U : index == 3 ? 1U : UINT32_MAX;
        entry[index] = value & mask;
    }
};

} // namespace reverse_windows
