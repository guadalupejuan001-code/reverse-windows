#pragma once

#include "qssd_installer_media.hpp"
#include "qssd_uefi_pe_measurement.hpp"
#include "qssd_uefi_secure_boot.hpp"

#include <string_view>
#include <vector>

namespace reverse_windows {

struct QssdEfiImage {
    std::vector<std::uint8_t> memory;
    std::uint64_t base = 0, entry = 0, link_address = 0;
    std::optional<QssdUefiDigest> digest = std::nullopt;
};

// Resolves the standard x64 EFI path from the ESP and maps its PE32+ image.
// A firmware runtime must supply the system table and protocols on entry.
class QssdUefiImage final {
public:
    static QssdEfiImage executable(const std::vector<std::uint8_t>& file,std::uint64_t address=0) {
        return map_pe(file,address);
    }

    static QssdEfiImage boot_image(QssdInstallerMedia& disk, std::uint64_t address,bool measure=false,
                                  const QssdUefiSecureBoot* secure_boot=nullptr) {
        if (!disk.filesystem()) return QssdUefiImage(disk).load(address,true,measure,secure_boot);
        return boot_image(disk.files(),u"\\EFI\\BOOT\\BOOTX64.EFI",address,measure,secure_boot);
    }

    static QssdEfiImage boot_image(const QssdFileTree& files,std::u16string_view name,std::uint64_t address,
                                   bool measure=false,const QssdUefiSecureBoot* secure_boot=nullptr) {
        const auto file = files.find(name);
        require(file && !files.entries()[*file].directory,"Falta el cargador en el volumen EFI.");
        const auto bytes = files.entries()[*file].bytes;
        require(bytes >= 0x100 && bytes <= (16U << 20),"Tamaño del cargador EFI inválido.");
        std::vector<std::uint8_t> file_data(bytes);
        require(files.read(*file,0,file_data.data(),file_data.size()),"No se pudo leer el cargador EFI.");
        require_trusted(file_data,secure_boot);
        return map_pe(file_data,address,true,measure);
    }

    explicit QssdUefiImage(QssdInstallerMedia& disk) : disk_(disk) {
        std::array<std::uint8_t,512> bpb{};
        read(0, bpb.data(), bpb.size());
        sector_ = number(bpb.data() + 11, 2);
        cluster_sectors_ = bpb[13];
        reserved_ = number(bpb.data() + 14, 2);
        const auto copies = bpb[16];
        const auto root_entries = number(bpb.data() + 17, 2);
        const auto total16 = number(bpb.data() + 19, 2);
        const auto total = total16 ? total16 : number(bpb.data() + 32, 4);
        const auto fat16 = number(bpb.data() + 22, 2);
        fat_sectors_ = fat16 ? fat16 : number(bpb.data() + 36, 4);
        require(total * sector_ == disk_.efi_bytes() && cluster_sectors_ <= 128 &&
                !(cluster_sectors_ & (cluster_sectors_ - 1)) && reserved_ && copies <= 2 && fat_sectors_,
                "Geometría FAT EFI inválida.");
        root_sector_ = reserved_ + copies * fat_sectors_;
        root_bytes_ = root_entries * 32;
        data_sector_ = root_sector_ + (root_bytes_ + sector_ - 1) / sector_;
        require(data_sector_ < total, "Área FAT de datos inválida.");
        cluster_count_ = (total - data_sector_) / cluster_sectors_;
        format_ = cluster_count_ < 4085 ? 12 : cluster_count_ < 65525 ? 16 : 32;
        root_ = format_ == 32 ? number(bpb.data() + 44, 4) & 0x0fffffff : 0;
        require((format_ != 32 && root_entries) || (format_ == 32 && valid_cluster(root_)),
                "Directorio raíz EFI inválido.");
    }

    QssdEfiImage load(std::uint64_t address = 0,bool allow_fixed = false,bool measure=false,
                      const QssdUefiSecureBoot* secure_boot=nullptr) {
        const auto efi = find(root_, "EFI        ", true);
        const auto boot = find(efi.cluster, "BOOT       ", true);
        const auto file = find(boot.cluster, "BOOTX64 EFI", false);
        require(file.bytes >= 0x100 && file.bytes <= (16U << 20), "Tamaño de BOOTX64.EFI inválido.");
        std::vector<std::uint8_t> bytes(file.bytes);
        auto cluster = file.cluster;
        const auto cluster_bytes = cluster_sectors_ * sector_;
        for (std::size_t pos = 0; pos < bytes.size();) {
            require(valid_cluster(cluster), "Cadena FAT de BOOTX64.EFI incompleta.");
            auto last = cluster;
            auto following = next(last);
            auto size = std::min<std::size_t>(cluster_bytes, bytes.size() - pos);
            while (size < bytes.size() - pos && valid_cluster(following) && following == last + 1) {
                last = following;
                size += std::min<std::size_t>(cluster_bytes, bytes.size() - pos - size);
                following = next(last);
            }
            read(cluster_offset(cluster), bytes.data() + pos, size);
            pos += size;
            cluster = following;
        }
        const auto end = format_ == 12 ? 0xff8U : format_ == 16 ? 0xfff8U : 0x0ffffff8U;
        require(cluster >= end, "Cadena FAT de BOOTX64.EFI excesiva o inválida.");
        require_trusted(bytes,secure_boot);
        return map_pe(bytes,address,allow_fixed,measure);
    }

private:
    struct File { std::uint64_t cluster, bytes; };
    QssdInstallerMedia& disk_;
    std::uint64_t sector_, cluster_sectors_, cluster_count_, reserved_, fat_sectors_;
    std::uint64_t root_sector_, root_bytes_, data_sector_, root_;
    std::array<std::uint8_t,4099> fat_cache_{};
    std::uint64_t fat_cache_offset_ = UINT64_MAX;
    unsigned format_;

    static void require(bool yes, const char* message) { if (!yes) throw std::runtime_error(message); }
    static void require_trusted(const std::vector<std::uint8_t>& file,const QssdUefiSecureBoot* secure_boot) {
        if (secure_boot && secure_boot->verify(file) != QssdUefiSecureBoot::Result::allowed)
            throw std::runtime_error("Secure Boot rechazó el cargador EFI.");
    }
    static std::uint64_t number(const std::uint8_t* p, unsigned size) {
        std::uint64_t value = 0;
        for (unsigned i = 0; i < size; ++i) value |= std::uint64_t(p[i]) << (8 * i);
        return value;
    }
    void read(std::uint64_t relative, std::uint8_t* out, std::size_t size) {
        require(relative <= disk_.efi_bytes() && size <= disk_.efi_bytes() - relative &&
                disk_.read_bytes(QssdInstallerMedia::esp_lba * 512 + relative, out, size),
                "Lectura fuera de la partición EFI.");
    }
    bool valid_cluster(std::uint64_t cluster) const noexcept {
        return cluster >= 2 && cluster - 2 < cluster_count_;
    }
    std::uint64_t cluster_offset(std::uint64_t cluster) const {
        return (data_sector_ + (cluster - 2) * cluster_sectors_) * sector_;
    }
    std::uint64_t next(std::uint64_t cluster) {
        const auto bytes = format_ == 32 ? 4U : 2U;
        const auto offset = cluster * format_ / 8;
        const auto table_bytes = fat_sectors_ * sector_;
        require(offset + bytes <= table_bytes, "Entrada FAT fuera de la tabla.");
        const auto window = offset & ~4095ULL;
        if (window != fat_cache_offset_) {
            const auto count = std::min<std::uint64_t>(fat_cache_.size(), table_bytes - window);
            read(reserved_ * sector_ + window, fat_cache_.data(), count);
            fat_cache_offset_ = window;
        }
        const auto value = number(fat_cache_.data() + offset - window, bytes);
        if (format_ == 12) return (value >> ((cluster & 1) ? 4 : 0)) & 4095;
        return value & (format_ == 32 ? 0x0fffffffU : 0xffffU);
    }

    File find(std::uint64_t cluster, std::string_view name, bool folder) {
        const auto span = cluster ? cluster_sectors_ * sector_ : root_bytes_;
        std::vector<std::uint8_t> buf(span);
        for (std::uint64_t i = 0; i <= cluster_count_; ++i) {
            if (cluster && !valid_cluster(cluster)) break;
            read(cluster ? cluster_offset(cluster) : root_sector_ * sector_, buf.data(), buf.size());
            for (std::size_t pos = 0; pos + 32 <= buf.size(); pos += 32) {
                const auto* p = buf.data() + pos;
                if (p[0] == 0) throw std::runtime_error("Falta EFI/BOOT/BOOTX64.EFI en la ESP.");
                if (p[0] == 0xe5 || (p[11] & 8) || bool(p[11] & 16) != folder ||
                    std::memcmp(p, name.data(), 11)) continue;
                const auto start = (format_ == 32 ? number(p + 20, 2) << 16 : 0) | number(p + 26, 2);
                require(valid_cluster(start), "Primer clúster EFI inválido.");
                return {start, number(p + 28, 4)};
            }
            if (!cluster) break;
            cluster = next(cluster);
        }
        throw std::runtime_error("Ruta estándar x64 ausente en la ESP.");
    }

    static QssdEfiImage map_pe(const std::vector<std::uint8_t>& file,std::uint64_t address,
                               bool allow_fixed=false,bool measure=false) {
        const auto* data = file.data();
        auto of = [&](std::uint64_t offset, unsigned size) {
            require(offset <= file.size() && size <= file.size() - offset, "Cabecera PE EFI truncada.");
            return number(data + offset, size);
        };
        require(of(0, 2) == 0x5a4d, "BOOTX64.EFI carece de firma MZ.");
        const auto pe = of(0x3c, 4), opt = pe + 24;
        require(of(pe, 4) == 0x4550 && of(pe + 4, 2) == 0x8664 &&
                of(opt, 2) == 0x20b && of(opt + 68, 2) == 10, "Se requiere una aplicación EFI PE32+ AMD64.");
        const auto sections = of(pe + 6, 2), opt_size = of(pe + 20, 2);
        const auto image_size = of(opt + 56, 4), headers = of(opt + 60, 4);
        const auto entry = of(opt + 16, 4), preferred = of(opt + 24, 8);
        require(sections && sections <= 96 && opt_size >= 112 && image_size <= (32U << 20) &&
                headers <= file.size() && headers <= image_size && entry && entry < image_size &&
                opt + opt_size + sections * 40 <= headers, "Distribución PE EFI inválida.");
        const bool relocations = opt_size >= 160 && of(opt + 108,4) >= 6 && of(opt + 116 + 5 * 8,4) != 0;
        // ImageBase 0 can never be honored (page zero is not mapped). An image that asks for it,
        // has no base relocations and does not mark them stripped is position independent (the
        // Linux EFI stub): load it where the firmware chose, with nothing to relocate, as EDK2 does.
        const bool position_independent = preferred == 0 && !relocations && !(of(pe + 22, 2) & 1);
        QssdEfiImage loaded;
        loaded.link_address = preferred;
        if (measure) loaded.digest = qssd_uefi_measure_pe(file);
        loaded.base = address && (relocations || position_independent || !allow_fixed) ? address : preferred;
        require(loaded.base <= UINT64_MAX - image_size && !(loaded.base & 4095), "Base EFI inválida.");
        loaded.entry = loaded.base + entry;
        loaded.memory.resize(image_size);
        std::copy_n(data, headers, loaded.memory.data());
        bool entry_is_code = false;
        for (unsigned i = 0; i < sections; ++i) {
            const auto section = opt + opt_size + i * 40;
            const auto size = of(section + 16, 4), rva = of(section + 12, 4), raw = of(section + 20, 4);
            const auto virtual_size = std::max(size, of(section + 8, 4));
            require(rva >= headers && rva <= image_size && virtual_size <= image_size - rva &&
                    raw <= file.size() && size <= file.size() - raw, "Sección EFI fuera de rango.");
            if (size) std::copy_n(data + raw, size, loaded.memory.data() + rva);
            entry_is_code |= entry >= rva && entry - rva < size && (of(section + 36, 4) & 0x20000000U);
        }
        require(entry_is_code, "La entrada EFI debe apuntar a código.");
        if (loaded.base != preferred && !position_independent) {
            require(relocations,"Imagen EFI sin reubicaciones.");
            const auto rva = of(opt + 112 + 5 * 8, 4), size = of(opt + 116 + 5 * 8, 4);
            require(rva && size >= 8 && rva <= image_size && size <= image_size - rva, "Tabla EFI de reubicaciones inválida.");
            relocate(loaded.memory, rva, size, loaded.base - preferred);
        }
        return loaded;
    }

    static void relocate(std::vector<std::uint8_t>& data, std::uint64_t table, std::uint64_t bytes,
                         std::uint64_t delta) {
        // A separate copy keeps subsequent entries stable even for bad input.
        const std::vector<std::uint8_t> reloc(data.begin() + table, data.begin() + table + bytes);
        for (std::uint64_t pos = 0; pos < bytes;) {
            require(bytes - pos >= 8, "Bloque de reubicaciones EFI truncado.");
            const auto page = number(reloc.data() + pos, 4), size = number(reloc.data() + pos + 4, 4);
            require(size >= 8 && size <= bytes - pos && !(size % 2), "Bloque de reubicaciones EFI inválido.");
            for (std::uint64_t i = 8; i < size; i += 2) {
                const auto fix = number(reloc.data() + pos + i, 2), type = fix >> 12;
                if (!type) continue;
                const auto rva = page + (fix & 4095);
                require(type == 10 && rva <= data.size() && data.size() - rva >= 8,
                        "Reubicación EFI distinta de DIR64 o fuera de rango.");
                const auto value = number(data.data() + rva, 8) + delta;
                for (unsigned b = 0; b < 8; ++b) data[rva + b] = std::uint8_t(value >> (8 * b));
            }
            pos += size;
        }
    }
};

} // namespace reverse_windows
