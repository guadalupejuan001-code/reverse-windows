#pragma once

#include "block_disk.hpp"
#include "pc_boot_order.hpp"
#include "qssd_fat_files.hpp"
#include "qssd_installer_media.hpp"

#include <memory>

namespace reverse_windows {

struct QssdEfiVolume {
    enum class Transport { Disk, Nvme, Usb3, Sata };
    static constexpr std::array<std::uint8_t,16> esp_guid{
        0x28,0x73,0x2a,0xc1,0x1f,0xf8,0xd2,0x11,0xba,0x4b,0x00,0xa0,0xc9,0x3e,0xc9,0x3b};
    BlockDisk* disk = nullptr;
    const QssdFileTree* files = nullptr;
    std::uint64_t lba = 0, sectors = 0;
    std::uint32_t partition = 0;
    std::array<std::uint8_t,16> identifier{};
    std::u16string_view loader;
    Transport transport = Transport::Disk;
    const QssdInstallerMedia* source_media = nullptr;
    bool writable = false;
    std::array<std::uint8_t,128> gpt_entry{};

    bool is_system_partition() const noexcept {
        return partition && std::equal(esp_guid.begin(),esp_guid.end(),gpt_entry.begin());
    }

    static QssdEfiVolume installer(QssdInstallerMedia& media,Transport transport) {
        if (!media.filesystem()) return {};
        std::array<std::uint8_t,512> sector{};
        if (!media.read(2,1,sector.data())) throw std::runtime_error("No se pudo leer la partición del instalador.");
        QssdEfiVolume volume{&media,&media.files(),media.iso_lba(),media.filesystem()->sectors(),2,{},
                             u"\\EFI\\BOOT\\BOOTX64.EFI",transport,&media};
        std::copy_n(sector.data() + 128,volume.gpt_entry.size(),volume.gpt_entry.begin());
        std::copy_n(sector.data() + 128 + 16,16,volume.identifier.begin());
        return volume;
    }
};

// The installed disk owns its GPT and FAT ESP. The protective MBR is never
// executed or used as a bootability test.
class QssdSystemEsp final {
 public:
    static std::unique_ptr<QssdSystemEsp> locate(BlockDisk& disk) {
        return find(disk,true);
    }
    static std::unique_ptr<QssdSystemEsp> discover(BlockDisk& disk) {
        return find(disk,false);
    }

    static std::unique_ptr<QssdSystemEsp> removable(BlockDisk& disk) {
        const std::vector<PcBootTarget> fallback;
        return find(disk,true,&fallback);
    }
    static std::unique_ptr<QssdSystemEsp> select(BlockDisk& disk,QssdUefiVariables& vars) {
        auto order = PcBootTarget::order(vars);
        return find(disk,true,&order);
    }

    QssdEfiVolume volume() const noexcept { return view_; }
    QssdSystemEsp(const QssdSystemEsp&) = delete;
    QssdSystemEsp& operator=(const QssdSystemEsp&) = delete;

 private:
    static std::unique_ptr<QssdSystemEsp> find(BlockDisk& disk,bool require_loader,
                    const std::vector<PcBootTarget>* order=nullptr) {
        std::unique_ptr<QssdSystemEsp> best;
        std::size_t rank=order ? order->size()+1 : 0;
        if (disk.sectors() < 68 || disk.bytes() / 512 != disk.sectors() || disk.bytes() % 512)
            return nullptr;
        for (const auto header : {std::uint64_t(1),disk.sectors() - 1}) {
            const auto gpt = read_gpt(disk,header);
            if (!gpt) continue;
            for (std::size_t entry = 0; entry < gpt->entries.size(); entry += gpt->stride) {
                const auto* p = gpt->entries.data() + entry;
                if (!std::equal(QssdEfiVolume::esp_guid.begin(),QssdEfiVolume::esp_guid.end(),p) ||
                    (p[48] & 2)) continue; // GPT No Block IO attribute.
                const auto first = get(p + 32,8), last = get(p + 40,8);
                if (first < gpt->first || last > gpt->last || first > last) continue;
                auto result = std::unique_ptr<QssdSystemEsp>(new QssdSystemEsp(
                    disk,first,last - first + 1,entry / gpt->stride + 1,p));
                if (!order) {
                    if (!require_loader || !result->view_.loader.empty()) return result;
                    continue;
                }
                if (!result->files_) continue;
                for (std::size_t i=0;i<rank;++i) {
                    const bool fallback=i==order->size();
                    if (!fallback && (*order)[i].partition &&
                        *(*order)[i].partition!=result->view_.identifier) continue;
                    const auto path=fallback ? std::u16string_view(u"\\EFI\\BOOT\\BOOTX64.EFI")
                                             : std::u16string_view((*order)[i].path);
                    const auto file=result->files_->find(path);
                    if (!file || result->files_->entries()[*file].directory) continue;
                    result->selected_=path;
                    result->view_.loader=result->selected_;
                    best=std::move(result);
                    if (i==0) return best;
                    rank=i;
                    break;
                }
            }
            return best;
        }
        return nullptr;
    }

    struct Gpt {
        std::uint64_t first, last, stride;
        std::vector<std::uint8_t> entries;
    };
    std::unique_ptr<QssdFatFiles> files_;
    QssdEfiVolume view_;
    std::u16string selected_;

    QssdSystemEsp(BlockDisk& disk,std::uint64_t lba,std::uint64_t sectors,
                  std::uint32_t index,const std::uint8_t* entry)
        : view_{&disk,nullptr,lba,sectors,index,{},{},QssdEfiVolume::Transport::Nvme} {
        view_.writable = disk.writable();
        std::copy_n(entry,view_.gpt_entry.size(),view_.gpt_entry.begin());
        std::copy_n(entry + 16,view_.identifier.size(),view_.identifier.begin());
        try {
            files_ = std::make_unique<QssdFatFiles>(sectors * 512,[&disk,lba](auto offset,auto* data,auto bytes) {
                return disk.read_bytes(lba * 512 + offset,data,bytes);
            });
        } catch (const std::runtime_error&) {
            // The GPT child can be exposed before its filesystem is formatted.
            return;
        }
        view_.files = files_.get();
        for (const auto path : {u"\\EFI\\Microsoft\\Boot\\bootmgfw.efi",u"\\EFI\\BOOT\\BOOTX64.EFI"}) {
            const auto file = files_->find(path);
            if (!file || files_->entries()[*file].directory) continue;
            view_.loader = path;
            break;
        }
    }

    static std::uint64_t get(const std::uint8_t* data,unsigned width) {
        std::uint64_t value = 0;
        for (unsigned i = 0; i < width; ++i) value |= std::uint64_t(data[i]) << (i * 8);
        return value;
    }
    static std::optional<Gpt> read_gpt(BlockDisk& disk,std::uint64_t lba) {
        std::array<std::uint8_t,512> sector{};
        if (!disk.read(lba,1,sector.data()) || std::memcmp(sector.data(),"EFI PART",8)) return std::nullopt;
        auto* p = sector.data();
        const auto length = get(p + 12,4), expected = get(p + 16,4), current = get(p + 24,8);
        const auto peer = get(p + 32,8), first = get(p + 40,8), last = get(p + 48,8);
        const auto table = get(p + 72,8), count = get(p + 80,4), stride = get(p + 84,4);
        const auto expected_peer = lba == 1 ? disk.sectors() - 1 : 1;
        if (length < 92 || length > sector.size() || current != lba || peer != expected_peer ||
            first < 2 || first > last || last >= disk.sectors() - 1 || table < 2 ||
            table >= disk.sectors() || !count || count > 1024 || stride < 128 || stride > 512 ||
            (stride & (stride - 1))) return std::nullopt;
        std::fill_n(p + 16,4,0);
        if (crc32(0,p,length) != expected) return std::nullopt;
        const auto entries_bytes = count * stride;
        const auto end_table = table + (entries_bytes + 511) / 512;
        if (lba == 1 ? end_table > first : table <= last || end_table > lba) return std::nullopt;
        Gpt result{first,last,stride,std::vector<std::uint8_t>(entries_bytes)};
        if (!disk.read_bytes(table * 512,result.entries.data(),result.entries.size()) ||
            crc32(0,result.entries.data(),result.entries.size()) != get(p + 88,4)) return std::nullopt;
        return result;
    }
};

} // namespace reverse_windows
