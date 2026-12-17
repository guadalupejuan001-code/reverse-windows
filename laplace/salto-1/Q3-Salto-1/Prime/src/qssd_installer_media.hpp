#pragma once

#include "block_disk.hpp"
#include "kd_winpe_bcd.hpp"
#include "qssd_exfat_view.hpp"
#include "windows_iso_probe.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <utility>
#include <zlib.h>

namespace reverse_windows {

// A read-only GPT disk assembled from the original bytes. Its ESP points to
// the EFI entry. The data partition exposes the ISO's files over exFAT when
// a portable filesystem is present in the original.
class QssdInstallerMedia final : public BlockDisk {
public:
    using Reader = cosmic_pc::WindowsIsoProbe::Reader;
    static constexpr std::uint64_t sector_size = 512;
    static constexpr std::uint64_t esp_lba = 2048;

    QssdInstallerMedia(std::uint64_t iso_bytes, Reader reader, bool raw=false)
        : reader_(std::move(reader)), source_bytes_(iso_bytes) {
        if (!reader_ || source_bytes_ > (1ULL << 48))
            throw std::invalid_argument("Tamaño o lector de ISO inválido.");
        if (raw) {
            if (!source_bytes_ || source_bytes_%sector_size) throw std::invalid_argument("Medio USB incompleto.");
            original_=true;
            disk_sectors_=source_bytes_/sector_size;
            return;
        }
        const auto catalog = cosmic_pc::WindowsIsoProbe(source_bytes_, reader_).inspect();
        if (!catalog.uefi_entry) throw std::runtime_error("La ISO no contiene una entrada EFI El Torito.");
        efi_offset_ = std::uint64_t(catalog.uefi_lba) * 2048;
        std::array<std::uint8_t,512> bpb{};
        if (bpb.size() > source_bytes_ - efi_offset_ || !reader_(efi_offset_, bpb.data(), bpb.size()))
            throw std::runtime_error("No se pudo leer el volumen EFI original.");
        const auto bytes_per_sector = read16(bpb.data() + 11);
        const auto total16 = read16(bpb.data() + 19);
        const auto total = total16 != 0 ? total16 : read32(bpb.data() + 32);
        if (bpb[510] != 0x55 || bpb[511] != 0xaa ||
            (bytes_per_sector != 512 && bytes_per_sector != 1024 &&
             bytes_per_sector != 2048 && bytes_per_sector != 4096) ||
            !bpb[13] || !read16(bpb.data() + 14) || !bpb[16] || !total)
            throw std::runtime_error("El medio EFI carece de un BPB FAT válido.");
        efi_bytes_ = std::uint64_t(bytes_per_sector) * total;
        if (efi_bytes_ > source_bytes_ - efi_offset_ || efi_bytes_ > (256ULL << 20))
            throw std::runtime_error("El volumen EFI excede los límites de la ISO.");
        iso_lba_ = align(esp_lba + efi_bytes_ / sector_size, 2048);
        files_ = std::make_unique<QssdIsoFiles>(source_bytes_, [this](auto offset,auto* out,auto count) {
            return read_source(offset,out,count);
        });
        if (!files_->entries().empty()) filesystem_ = std::make_unique<QssdExfatView>(*files_,iso_lba_);
        const auto data_sectors = filesystem_ ? filesystem_->sectors() : align(source_bytes_, sector_size) / sector_size;
        disk_sectors_ = align(iso_lba_ + data_sectors + 33, 2048);
        make_gpt(data_sectors, catalog.uefi_lba);
    }

    void enable_kd_bcd() {
        if (original_) throw std::invalid_argument("La imagen USB se conserva intacta.");
        const auto index=files_->find(u"/efi/microsoft/boot/bcd");
        if(!index) throw std::invalid_argument("El medio EFI no tiene BCD para activar KD de WinPE.");
        const auto size=files_->entries()[*index].bytes;
        if(!size || size>(2U<<20)) throw std::invalid_argument("Tamaño de BCD EFI no admitido.");
        std::vector<std::uint8_t> bytes(size);
        if(!files_->read(*index,0,bytes.data(),bytes.size())) throw std::runtime_error("No se pudo leer el BCD EFI.");
        KdWinpeBcd::configure(bytes);
        files_->replace_session_file(*index,std::move(bytes));
    }

    std::uint64_t sectors() const noexcept override { return disk_sectors_; }
    std::uint64_t bytes() const noexcept override { return disk_sectors_ * sector_size; }
    bool writable() const noexcept override { return false; }
    std::uint64_t iso_lba() const noexcept { return iso_lba_; }
    std::uint64_t iso_bytes() const noexcept { return source_bytes_; }
    std::uint64_t efi_bytes() const noexcept { return efi_bytes_; }
    std::uint64_t source_reads() const noexcept { return source_reads_; }
    bool original() const noexcept { return original_; }
    const QssdIsoFiles& files() const {
        if (!files_) throw std::logic_error("Este medio conserva su GPT original.");
        return *files_;
    }
    const QssdExfatView* filesystem() const noexcept { return filesystem_.get(); }
    std::optional<std::uint64_t> source_offset(std::uint64_t offset,std::size_t bytes) const {
        if (original_) {
            if (offset>source_bytes_ || bytes>source_bytes_-offset) return std::nullopt;
            return offset;
        }
        const auto start = iso_lba_ * sector_size;
        if (!filesystem_ || offset < start) return std::nullopt;
        return filesystem_->source_offset(offset - start,bytes);
    }

    bool read(std::uint64_t lba, std::uint16_t count, std::uint8_t* out) override {
        if (lba >= sectors() || count > sectors() - lba) return false;
        return read_bytes(lba * sector_size, out, count * sector_size);
    }

    bool read_bytes(std::uint64_t offset, std::uint8_t* out, std::size_t count) override {
        if (offset > bytes() || count > bytes() - offset || (count && !out)) return false;
        if (original_) return !count || read_source(offset,out,count);
        const auto end = offset + count;
        while (offset < end) {
            std::uint64_t until = end;
            const Region* from = nullptr;
            for (const auto& region : regions_) {
                if (offset >= region.begin && offset < region.end) {
                    from = &region;
                    until = std::min(end, region.end);
                    break;
                }
                if (offset < region.begin) until = std::min(until, region.begin);
            }
            const auto n = static_cast<std::size_t>(until - offset);
            if (!from) {
                std::memset(out, 0, n);
            } else if (from->memory) {
                std::memcpy(out, from->memory + (offset - from->begin), n);
            } else if (from->filesystem) {
                if (!from->filesystem->read_bytes(offset - from->begin, out, n)) return false;
            } else {
                if (!read_source(from->source + (offset - from->begin), out, n)) return false;
            }
            out += n;
            offset = until;
        }
        return true;
    }

    bool write(std::uint64_t, std::uint16_t, const std::uint8_t*) override { return false; }
    bool flush() override { return true; }

    QssdInstallerMedia(const QssdInstallerMedia&) = delete;
    QssdInstallerMedia& operator=(const QssdInstallerMedia&) = delete;

private:
    struct Region {
        std::uint64_t begin = 0, end = 0, source = 0;
        const std::uint8_t* memory = nullptr;
        const QssdExfatView* filesystem = nullptr;
    };
    using Sector = std::array<std::uint8_t, sector_size>;
    using Guid = std::array<std::uint8_t,16>;
    // GPT GUID bytes are stored little-endian in their first three fields.
    static constexpr Guid esp_type{0x28,0x73,0x2a,0xc1,0x1f,0xf8,0xd2,0x11,0xba,0x4b,0x00,0xa0,0xc9,0x3e,0xc9,0x3b};
    static constexpr Guid data_type{0xa2,0xa0,0xd0,0xeb,0xe5,0xb9,0x33,0x44,0x87,0xc0,0x68,0xb6,0xb7,0x26,0x99,0xc7};
    Reader reader_;
    std::uint64_t source_bytes_, efi_offset_ = 0, efi_bytes_ = 0, iso_lba_ = 0, disk_sectors_ = 0;
    std::uint64_t source_reads_ = 0;
    bool original_=false;
    std::unique_ptr<QssdIsoFiles> files_;
    std::unique_ptr<QssdExfatView> filesystem_;
    Sector mbr_{}, primary_{}, backup_{};
    std::array<std::uint8_t, 128 * 128> entries_{};
    std::array<Region,7> regions_{};

    static std::uint64_t align(std::uint64_t value, std::uint64_t multiple) noexcept {
        return (value + multiple - 1) / multiple * multiple;
    }
    static unsigned read16(const std::uint8_t* p) noexcept { return p[0] | (unsigned(p[1]) << 8); }
    static std::uint32_t read32(const std::uint8_t* p) noexcept {
        return read16(p) | (std::uint32_t(read16(p + 2)) << 16);
    }
    static void put(std::uint8_t* p, std::uint64_t value, unsigned bytes) noexcept {
        for (unsigned i = 0; i < bytes; ++i) p[i] = std::uint8_t(value >> (8 * i));
    }
    static std::uint32_t crc(const std::uint8_t* p, unsigned n) noexcept { return crc32(0, p, n); }
    bool read_source(std::uint64_t offset, std::uint8_t* out, std::size_t count) {
        if (!reader_(offset,out,count)) return false;
        ++source_reads_;
        return true;
    }

    void entry(unsigned index, const Guid& type, Guid identity, std::uint64_t first,
               std::uint64_t count, const char* name) {
        auto* p = entries_.data() + index * 128;
        identity[15] ^= std::uint8_t(index + 1);
        std::copy(type.begin(), type.end(), p);
        std::copy(identity.begin(), identity.end(), p + 16);
        put(p + 32, first, 8);
        put(p + 40, first + count - 1, 8);
        for (unsigned i = 0; name[i] && i < 36; ++i) p[56 + i * 2] = std::uint8_t(name[i]);
    }

    void header(Sector& buf, std::uint64_t current, std::uint64_t peer,
                std::uint64_t table, const Guid& identity) {
        auto* p = buf.data();
        std::memcpy(p, "EFI PART", 8);
        put(p + 8, 0x10000, 4);
        put(p + 12, 92, 4);
        put(p + 24, current, 8);
        put(p + 32, peer, 8);
        put(p + 40, 34, 8);
        put(p + 48, disk_sectors_ - 34, 8);
        std::copy(identity.begin(), identity.end(), p + 56);
        put(p + 72, table, 8);
        put(p + 80, 128, 4);
        put(p + 84, 128, 4);
        put(p + 88, crc(entries_.data(), entries_.size()), 4);
        put(p + 16, crc(p, 92), 4);
    }

    void make_gpt(std::uint64_t data_sectors, std::uint64_t efi_lba) {
        Guid id{0x51,0x53,0x53,0x44,0x49,0x53,0x4f,0x40,0x80};
        put(id.data() + 9, source_bytes_ ^ (efi_lba << 24), 7);
        entry(0, esp_type, id, esp_lba, efi_bytes_ / sector_size, "QSSD EFI");
        entry(1, data_type, id, iso_lba_, data_sectors, filesystem_ ? "QSSD Install" : "ISO original");
        header(primary_, 1, disk_sectors_ - 1, 2, id);
        header(backup_, disk_sectors_ - 1, 1, disk_sectors_ - 33, id);
        auto* mbr = mbr_.data();
        mbr[447] = 0x00; mbr[448] = 0x02; mbr[449] = 0x00;
        mbr[450] = 0xee; mbr[451] = 0xff; mbr[452] = 0xff; mbr[453] = 0xff;
        put(mbr + 454, 1, 4);
        put(mbr + 458, std::min<std::uint64_t>(disk_sectors_ - 1, UINT32_MAX), 4);
        mbr[510] = 0x55; mbr[511] = 0xaa;
        const auto esp = esp_lba * sector_size;
        const auto iso = iso_lba_ * sector_size;
        const auto tail = (disk_sectors_ - 33) * sector_size;
        regions_ = {{{0, 512, 0, mbr_.data()}, {512,1024,0,primary_.data()},
                    {1024,1024 + entries_.size(),0,entries_.data()},
                    {esp,esp + efi_bytes_,efi_offset_,nullptr},
                    {iso,iso + (filesystem_ ? filesystem_->bytes() : source_bytes_),0,nullptr,filesystem_.get()},
                    {tail,tail + entries_.size(),0,entries_.data()},
                    {bytes() - 512,bytes(),0,backup_.data()}}};
    }
};

} // namespace reverse_windows
