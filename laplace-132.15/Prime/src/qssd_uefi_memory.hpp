#pragma once

#include "c06_acpi.hpp"
#include "pc_machine.hpp"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <vector>

namespace reverse_windows {

// Boot-time identity mapped pages. Keep the motherboard's physical holes
// outside allocatable memory and issue a new map key on every change.
class QssdUefiMemory final {
 public:
    static constexpr std::uint64_t page = 4096;
    static constexpr std::uint64_t low_ram_start = 0x70000;
    static constexpr std::uint64_t runtime_data = 0x80000, smbios_data = 0x89000, runtime_code = 0x8c000;
    static constexpr std::uint64_t runtime_attribute = 1ULL << 63;
    enum Type : std::uint32_t {
        Reserved = 0, LoaderCode = 1, LoaderData = 2, BootCode = 3, BootData = 4,
        RuntimeCode = 5, RuntimeData = 6, Conventional = 7,
        AcpiReclaim = 9, AcpiNvs = 10, Mmio = 11
    };
    enum class Owned : std::uint8_t { Fixed, Pages, Pool };
    struct Range {
        std::uint64_t first, end;
        std::uint32_t type;
        Owned owner = Owned::Fixed;
    };

    void reset(const cosmic_pc::PcMachine& pc, std::uint64_t image_base,
               std::uint64_t image_end, std::uint64_t tables_end) {
        using Pc = cosmic_pc::PcMachine;
        ranges_.clear();
        ram_ = down(pc.cpu.memory.size());
        key_ = 1;
        append(0,low_ram_start,Reserved);
        // A free conventional range below 1 MiB for OS startup code.
        append(low_ram_start,runtime_data,Conventional);
        append(runtime_data,runtime_data + page,RuntimeData);
        append(runtime_data + page,smbios_data,Reserved);
        append(smbios_data,smbios_data + page,AcpiNvs);
        append(smbios_data + page,runtime_code,Reserved);
        append(runtime_code,runtime_code + page,RuntimeCode);
        append(runtime_code + page,AcpiC06::reclaim_start,Reserved);
        append(AcpiC06::reclaim_start,AcpiC06::reclaim_end,AcpiReclaim);
        append(AcpiC06::facs_address,AcpiC06::nvs_end,AcpiNvs);
        append(AcpiC06::nvs_end,Pc::kExtendedRamStart,Reserved);
        append(Pc::kExtendedRamStart,image_base,Conventional);
        append(image_base,image_end,LoaderCode);
        append(image_end,tables_end,Reserved);
        auto next = tables_end;
        const auto hole = [&](std::uint64_t start,std::uint64_t end) {
            if (start >= ram_) return;
            append(next,start,Conventional);
            append(start,std::min(end,ram_),Mmio);
            next = std::min(end,ram_);
        };
        using Video = cosmic_pc::PcVideo;
        if (Video::available(pc.cpu.memory))
            hole(Video::kFramebufferAddress,Video::kFramebufferAddress + Video::kApertureBytes);
        if (pc.pci_mmio_reserved())
            hole(Pc::kPciMmioBase,Pc::kPciMmioBase + Pc::kPciMmioBytes);
        // This aperture is decoded even on small RAM configurations. Leave
        // the gap above installed RAM undescribed and reserve the MMIO
        // aperture independently, including HPET, LAPIC, TPM and PCI ECAM.
        append(next,std::min(ram_,Pc::kIoApicAddress),Conventional);
        append(Pc::kIoApicAddress,Pc::kLegacyPhysicalLimit,Mmio);
        append(Pc::kLegacyPhysicalLimit,ram_,Conventional);
    }

    std::uint64_t key() const noexcept { return key_; }
    const std::vector<Range>& ranges() const noexcept { return ranges_; }
    static constexpr bool is_runtime(std::uint32_t type) noexcept {
        return type == RuntimeCode || type == RuntimeData;
    }
    static constexpr std::uint64_t attributes(std::uint32_t type) noexcept {
        if (type == Mmio) return 1;
        if (type == Reserved) return 0;
        return 8 | (is_runtime(type) ? runtime_attribute : 0);
    }
    static std::uint64_t up(std::uint64_t address) noexcept { return (address + page - 1) & ~(page - 1); }
    static std::uint64_t down(std::uint64_t address) noexcept { return address & ~(page - 1); }

    bool can_access(std::uint64_t address, std::uint64_t bytes) const {
        if (!bytes) return true;
        if (address < page || address >= ram_ || bytes > ram_ - address) return false;
        const auto end = address + bytes;
        const auto overlaps = [&](std::uint64_t first,std::uint64_t last) { return address < last && first < end; };
        if (overlaps(0xa0000,0x100000)) return false;
        return std::none_of(ranges_.begin(),ranges_.end(),[&](const Range& range) {
            return range.type == Mmio && overlaps(range.first,range.end);
        });
    }

    // Types a loader may request from AllocatePages/AllocatePool. UEFI allows ACPI
    // reclaim and NVS too: the Linux EFI stub keeps its boot memory map in ACPI reclaim.
    static constexpr bool loader_allocatable(std::uint64_t type) noexcept {
        return (type >= LoaderCode && type <= RuntimeData) || type == AcpiReclaim || type == AcpiNvs;
    }

    std::optional<std::uint64_t> allocate(unsigned mode, std::uint32_t type,
                                          std::uint64_t pages, std::uint64_t address, Owned owner) {
        const bool firmware_nvs = owner == Owned::Fixed && type == AcpiNvs;
        if (mode > 2 || (!firmware_nvs && !loader_allocatable(type)) ||
            !pages || pages > ram_ / page)
            return std::nullopt;
        const auto size = pages * page;
        std::optional<std::pair<std::size_t,std::uint64_t>> chosen;
        for (std::size_t i = 0; i < ranges_.size(); ++i) {
            const auto& range = ranges_[i];
            if (range.type != Conventional || size > range.end - range.first) continue;
            auto first = range.first;
            if (mode == 1) {
                const auto limit = address >= range.end - 1 ? range.end : down(address + 1);
                if (limit < range.first || size > limit - range.first) continue;
                first = limit - size;
            } else if (mode == 2) {
                if (down(address) != address || address < range.first || address > range.end - size) continue;
                first = address;
            }
            // Unconstrained EFI allocations prefer extended RAM so the low
            // range stays available for callers with a physical limit.
            if (mode == 0 && first < cosmic_pc::PcMachine::kExtendedRamStart) {
                if (!chosen) chosen = {{i,first}};
                continue;
            }
            chosen = {{i,first}};
            if (mode != 1) break;
        }
        if (!chosen) return std::nullopt;
        const auto [index,first] = *chosen;
        replace(index,{first,first + size,type,owner});
        return first;
    }
    bool free(std::uint64_t address, std::uint64_t pages, Owned owner) {
        if (down(address) != address || address >= ram_ ||
            (owner == Owned::Pages && (!pages || pages > (ram_ - address) / page))) return false;
        for (std::size_t i = 0; i < ranges_.size(); ++i) {
            const auto& range = ranges_[i];
            if (range.owner != owner || address < range.first || address >= range.end) continue;
            if (owner == Owned::Pool && address != range.first) return false;
            const auto end = owner == Owned::Pool ? range.end : address + pages * page;
            if (end > range.end) return false;
            replace(i,{address,end,Conventional});
            coalesce();
            return true;
        }
        return false;
    }

 private:
    std::uint64_t ram_ = 0, key_ = 0;
    std::vector<Range> ranges_;

    void append(std::uint64_t first,std::uint64_t end,std::uint32_t type) {
        if (first < end) ranges_.push_back({first,end,type});
    }
    void replace(std::size_t index, Range next) {
        const auto old = ranges_[index];
        std::array<Range,3> result{};
        auto count = std::size_t(0);
        if (old.first < next.first) result[count++] = {old.first,next.first,old.type,old.owner};
        result[count++] = next;
        if (next.end < old.end) result[count++] = {next.end,old.end,old.type,old.owner};
        if (count > 1) ranges_.reserve(ranges_.size() + count - 1);
        ranges_[index] = result[0];
        if (count > 1) ranges_.insert(ranges_.begin() + index + 1,result.begin() + 1,result.begin() + count);
        ++key_;
    }
    void coalesce() {
        for (std::size_t i = 1; i < ranges_.size();) {
            auto& preceding = ranges_[i - 1];
            const auto& range = ranges_[i];
            if (preceding.type == Conventional && range.type == Conventional && preceding.end == range.first) {
                preceding.end = range.end;
                ranges_.erase(ranges_.begin() + i);
            } else ++i;
        }
    }
};

} // namespace reverse_windows
