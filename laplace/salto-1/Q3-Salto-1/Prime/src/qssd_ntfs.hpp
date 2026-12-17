#pragma once
#include "host_media.hpp"

#include "qssd_disk.hpp"

#include <cstdlib>
#include <fstream>
#include <string_view>
#include <zlib.h>

namespace reverse_windows {

// Provides a new GPT disk with a verified empty NTFS partition. The seed
// contains only the metadata of a fixed-geometry volume created by mkntfs.
// Its sectors go through QssdDisk, which applies its normal Éter records.
class QssdNtfs final {
public:
    static constexpr std::uint64_t disk_bytes = 2'000'000'000'000ULL;
    static constexpr std::uint64_t sector_bytes = QssdDisk::kSectorSize;
    static constexpr std::uint64_t first_lba = 1'048'576, end_lba = 3'904'151'552;
    static constexpr std::uint64_t partition_offset = first_lba * sector_bytes;
    static constexpr std::uint64_t partition_bytes = (end_lba - first_lba) * sector_bytes;
    static constexpr std::uint64_t esp_offset = 1U << 20, esp_bytes = 300U << 20, msr_bytes = 16U << 20;
    static constexpr std::size_t max_seed_bytes = 16U << 20;
    struct FileRegion { int fd; std::uint64_t offset, bytes; };

    static void create(const std::filesystem::path& path,FileRegion ntfs_file,FileRegion esp_file) {
        if (path.empty() || path.extension() != ".rqvd")
            throw std::invalid_argument("El QSSD nuevo debe utilizar la extensión .rqvd.");
        struct stat old{};
        if (::lstat(path.c_str(),&old) == 0)
            throw std::system_error(EEXIST,std::generic_category(),"El QSSD seleccionado ya existe");
        if (errno != ENOENT) fail_errno("Comprobar el destino del QSSD");
        const auto ntfs = read_seed(ntfs_file);
        const auto esp = read_seed(esp_file);
        const auto ntfs_extents = parse(ntfs,ntfs_geometry);
        const auto esp_extents = parse(esp,esp_geometry);
        const auto identity = new_identity();
        Staging staging(path);
        QssdDisk::create_bytes(staging.file,disk_bytes);
        {
            QssdDisk disk(staging.file,QssdDisk::Access::ReadWrite,{},qssd_seed::system_seed);
            write_gpt(disk,identity);
            import_volume(disk,ntfs,ntfs_extents,ntfs_geometry,partition_bytes - sector_bytes,
                          [&](auto* block) { patch_ntfs(block,identity); });
            import_volume(disk,esp,esp_extents,esp_geometry,6 * sector_bytes,
                          [&](auto* block) { patch_esp(block,identity); });
            verify_mft(disk);
            verify_fats(disk);
            if (!disk.flush()) throw std::runtime_error("No se pudo sincronizar el QSSD NTFS.");
        }
        staging.publish(path);
    }

private:
    static std::vector<std::uint8_t> read_seed(FileRegion file) {
        const auto [seed_fd,offset,bytes] = file;
        if (seed_fd < 0 || bytes < seed_header_size || bytes > max_seed_bytes ||
            offset > static_cast<std::uint64_t>(std::numeric_limits<off_t>::max()) - bytes)
            throw std::invalid_argument("Semilla NTFS fuera del intervalo admitido.");
        struct stat st{};
        if (!host_media::readonly_source(seed_fd,st) ||
            offset > static_cast<std::uint64_t>(st.st_size) ||
            bytes > static_cast<std::uint64_t>(st.st_size)-offset)
            throw std::invalid_argument("La plantilla NTFS o ESP debe estar dentro de un archivo normal de solo lectura.");
        std::vector<std::uint8_t> seed(static_cast<std::size_t>(bytes));
        for (std::size_t done = 0; done < seed.size();) {
            const auto count = ::pread(seed_fd,seed.data() + done,seed.size() - done,static_cast<off_t>(offset + done));
            if (count < 0 && errno == EINTR) continue;
            if (count <= 0) throw std::runtime_error("La semilla NTFS está incompleta o no se puede leer.");
            done += static_cast<std::size_t>(count);
        }
        return seed;
    }

    static constexpr std::uint64_t disk_sectors = disk_bytes / sector_bytes;
    static constexpr std::uint64_t primary_entries_lba = 2;
    static constexpr std::uint64_t entry_array_sectors = 32;
    static constexpr std::uint64_t secondary_entries_lba = disk_sectors - entry_array_sectors - 1;
    static constexpr std::size_t seed_header_size = 36, extent_header_size = 24;
    static constexpr std::uint64_t serial_offset = 0x48;
    using Guid = std::array<std::uint8_t,16>;
    struct Identity { Guid disk,ntfs,esp,msr; std::array<std::uint8_t,8> serial; std::array<std::uint8_t,4> esp_serial; };
    struct Extent { std::uint64_t offset; std::uint32_t size,stored,checksum; std::size_t payload; };
    struct Geometry { const char* magic; std::uint64_t start,bytes; };
    static constexpr Geometry ntfs_geometry{"RWNTFS01",partition_offset,partition_bytes};
    static constexpr Geometry esp_geometry{"RWFAT032",esp_offset,esp_bytes};

    struct Staging {
        std::filesystem::path directory,file;
        explicit Staging(const std::filesystem::path& destination) {
            auto parent = destination.parent_path();
            if (parent.empty()) parent = ".";
            auto name = (parent / ".prime-ntfs-XXXXXX").string();
            if (!::mkdtemp(name.data())) fail_errno("Crear directorio temporal para QSSD NTFS");
            directory = name;
            file = directory / "nuevo.rqvd";
        }
        ~Staging() {
            if (!file.empty()) (void)::unlink(file.c_str());
            if (!directory.empty()) (void)::rmdir(directory.c_str());
        }
        Staging(const Staging&) = delete;
        Staging& operator=(const Staging&) = delete;
        void publish(const std::filesystem::path& destination) const {
            if (::link(file.c_str(),destination.c_str()) != 0) fail_errno("Publicar QSSD sin reemplazar");
            auto parent = destination.parent_path();
            if (parent.empty()) parent = ".";
            const int fd = ::open(parent.c_str(),O_RDONLY | O_DIRECTORY | O_CLOEXEC);
            if (fd < 0) fail_errno("QSSD creado, no se pudo abrir su directorio para sincronizar");
            const auto sync = ::fsync(fd);
            const auto error = errno;
            ::close(fd);
            if (sync != 0)
                throw std::system_error(error,std::generic_category(),"QSSD creado, directorio sin sincronizar");
        }
    };
    [[noreturn]] static void fail_errno(const char* message) {
        const auto error = errno;
        throw std::system_error(error,std::generic_category(),message);
    }
    static std::uint64_t get(const std::uint8_t* first,unsigned width) {
        std::uint64_t result = 0;
        for (unsigned i = 0; i < width; ++i) result |= std::uint64_t(first[i]) << (8 * i);
        return result;
    }
    static void put(std::uint8_t* first,std::uint64_t value,unsigned width) {
        for (unsigned i = 0; i < width; ++i) first[i] = static_cast<std::uint8_t>(value >> (8 * i));
    }
    static std::uint32_t crc(const std::uint8_t* data,std::size_t size) {
        return static_cast<std::uint32_t>(::crc32(0,data,static_cast<uInt>(size)));
    }
    static std::vector<Extent> parse(const std::vector<std::uint8_t>& seed,Geometry volume) {
        const auto* header = seed.data();
        if (std::memcmp(header,volume.magic,8) || get(header + 8,8) != disk_bytes ||
            get(header + 16,8) != volume.start || get(header + 24,8) != volume.bytes)
            throw std::invalid_argument("La semilla no coincide con la geometría de 2 TB.");
        const auto count = get(header + 32,4);
        if (!count || count > 4096 || count > (seed.size() - seed_header_size) / extent_header_size)
            throw std::invalid_argument("Número de rangos NTFS inválido.");
        std::vector<Extent> result;
        result.reserve(count);
        std::size_t cursor = seed_header_size;
        std::uint64_t end = 0, expanded = 0;
        for (std::uint64_t record = 0; record < count; ++record) {
            if (seed.size() - cursor < extent_header_size)
                throw std::invalid_argument("Cabecera de rango NTFS truncada.");
            const auto* data = seed.data() + cursor;
            cursor += extent_header_size;
            const auto offset = get(data,8);
            const auto length = static_cast<std::uint32_t>(get(data + 8,4));
            const auto stored = static_cast<std::uint32_t>(get(data + 12,4));
            if (offset < end || offset >= volume.bytes || offset % QssdDisk::kBlockSize ||
                !length || length > QssdDisk::kMaxBulkTransactionBytes || length % QssdDisk::kBlockSize ||
                length > volume.bytes - offset || !stored || stored > seed.size() - cursor ||
                get(data + 20,4) || expanded + length > (256U << 20))
                throw std::invalid_argument("Rango NTFS inválido en la semilla.");
            result.push_back({offset,length,stored,static_cast<std::uint32_t>(get(data + 16,4)),cursor});
            end = offset + length;
            expanded += length;
            cursor += stored;
        }
        if (cursor != seed.size()) throw std::invalid_argument("Datos sobrantes al final de la semilla NTFS.");
        return result;
    }
    static Identity new_identity() {
        Identity id{};
        const auto fill = [&](auto& data) {
            if (!host_media::os_random(data.data(),data.size()))
                throw std::runtime_error("No se pudo generar una identidad única para el QSSD.");
        };
        for (auto* guid : {&id.disk,&id.ntfs,&id.esp,&id.msr}) {
            fill(*guid);
            (*guid)[7] = ((*guid)[7] & 0x0f) | 0x40;
            (*guid)[8] = ((*guid)[8] & 0x3f) | 0x80;
        }
        fill(id.serial);
        fill(id.esp_serial);
        return id;
    }
    static void write_gpt(QssdDisk& disk,const Identity& identity) {
        std::array<std::uint8_t,entry_array_sectors * sector_bytes> entries{};
        constexpr Guid
            efi_system{0x28,0x73,0x2a,0xc1,0x1f,0xf8,0xd2,0x11,0xba,0x4b,0x00,0xa0,0xc9,0x3e,0xc9,0x3b},
            ms_reserved{0x16,0xe3,0xc9,0xe3,0x5c,0x0b,0xb8,0x4d,0x81,0x7d,0xf9,0x2d,0xf0,0x02,0x15,0xae},
            ms_basic_data{0xa2,0xa0,0xd0,0xeb,0xe5,0xb9,0x33,0x44,0x87,0xc0,0x68,0xb6,0xb7,0x26,0x99,0xc7};
        const auto part = [&](unsigned slot,const Guid& type,const Guid& id,
                              std::uint64_t offset,std::uint64_t bytes,std::u16string_view name) {
            auto* entry = entries.data() + slot * 128;
            std::copy(type.begin(),type.end(),entry);
            std::copy(id.begin(),id.end(),entry + 16);
            put(entry + 32,offset / sector_bytes,8);
            put(entry + 40,(offset + bytes) / sector_bytes - 1,8);
            for (std::size_t i = 0; i < name.size(); ++i) put(entry + 56 + i * 2,name[i],2);
        };
        part(0,efi_system,identity.esp,esp_offset,esp_bytes,u"EFI System");
        part(1,ms_reserved,identity.msr,esp_offset + esp_bytes,msr_bytes,u"Microsoft reserved");
        part(2,ms_basic_data,identity.ntfs,partition_offset,partition_bytes,u"Windows");
        const auto entries_crc = crc(entries.data(),entries.size());
        const auto header = [&](std::uint64_t current,std::uint64_t alternate,std::uint64_t start) {
            std::array<std::uint8_t,sector_bytes> sector{};
            std::memcpy(sector.data(),"EFI PART",8);
            put(sector.data() + 8,0x10000,4);
            put(sector.data() + 12,92,4);
            put(sector.data() + 24,current,8);
            put(sector.data() + 32,alternate,8);
            put(sector.data() + 40,primary_entries_lba + entry_array_sectors,8);
            put(sector.data() + 48,secondary_entries_lba - 1,8);
            std::copy(identity.disk.begin(),identity.disk.end(),sector.begin() + 56);
            put(sector.data() + 72,start,8);
            put(sector.data() + 80,128,4);
            put(sector.data() + 84,128,4);
            put(sector.data() + 88,entries_crc,4);
            put(sector.data() + 16,crc(sector.data(),92),4);
            return sector;
        };
        std::array<std::uint8_t,sector_bytes * (2 + entry_array_sectors)> front{};
        auto* mbr = front.data() + 446;
        mbr[2] = 2; mbr[4] = 0xee; mbr[5] = mbr[6] = mbr[7] = 0xff;
        put(mbr + 8,1,4);
        put(mbr + 12,disk_sectors - 1,4);
        put(front.data() + 510,0xaa55,2);
        const auto primary = header(1,disk_sectors - 1,primary_entries_lba);
        std::copy(primary.begin(),primary.end(),front.begin() + sector_bytes);
        std::copy(entries.begin(),entries.end(),front.begin() + sector_bytes * primary_entries_lba);
        std::array<std::uint8_t,sector_bytes * (entry_array_sectors + 1)> back{};
        std::copy(entries.begin(),entries.end(),back.begin());
        const auto secondary = header(disk_sectors - 1,1,secondary_entries_lba);
        std::copy(secondary.begin(),secondary.end(),back.begin() + entries.size());
        if (!disk.write_bytes(0,front.size(),front.data()) ||
            !disk.write_bytes(secondary_entries_lba * sector_bytes,back.size(),back.data()))
            throw std::runtime_error("No se pudieron escribir las dos tablas GPT en el diario QSSD.");
    }
    static void patch_ntfs(std::uint8_t* sector,const Identity& identity) {
        if (std::memcmp(sector + 3,"NTFS    ",8) || get(sector + 11,2) != sector_bytes || sector[13] != 8 ||
            get(sector + 28,4) != first_lba || get(sector + 40,8) != end_lba - first_lba - 1 ||
            get(sector + 510,2) != 0xaa55)
            throw std::invalid_argument("Sector de arranque NTFS incompatible con el QSSD de 2 TB.");
        std::copy(identity.serial.begin(),identity.serial.end(),sector + serial_offset);
    }
    static void patch_esp(std::uint8_t* sector,const Identity& identity) {
        if (std::memcmp(sector + 82,"FAT32   ",8) || get(sector + 11,2) != sector_bytes ||
            get(sector + 28,4) != esp_offset / sector_bytes || get(sector + 32,4) != esp_bytes / sector_bytes ||
            get(sector + 50,2) != 6 || get(sector + 510,2) != 0xaa55)
            throw std::invalid_argument("Sector de arranque FAT32 incompatible con la partición EFI.");
        std::copy(identity.esp_serial.begin(),identity.esp_serial.end(),sector + 67);
    }
    template<typename Patch>
    static void import_volume(QssdDisk& disk,const std::vector<std::uint8_t>& seed,const std::vector<Extent>& extents,
                              Geometry volume,std::uint64_t backup,const Patch& patch) {
        bool primary_written = false, backup_written = false;
        std::vector<std::uint8_t> data;
        for (const auto& entry : extents) {
            data.resize(entry.size);
            z_stream stream{};
            stream.next_in = const_cast<Bytef*>(seed.data() + entry.payload);
            stream.avail_in = entry.stored;
            stream.next_out = data.data();
            stream.avail_out = entry.size;
            if (::inflateInit(&stream) != Z_OK)
                throw std::runtime_error("No se pudo iniciar la lectura de metadatos NTFS.");
            const auto result = ::inflate(&stream,Z_FINISH);
            const auto end = ::inflateEnd(&stream);
            if (result != Z_STREAM_END || end != Z_OK || stream.total_in != entry.stored ||
                stream.total_out != entry.size || crc(data.data(),data.size()) != entry.checksum)
                throw std::invalid_argument("La integridad de los metadatos NTFS no coincide.");
            if (!entry.offset) {
                patch(data.data());
                primary_written = true;
            }
            if (entry.offset <= backup && backup - entry.offset < entry.size) {
                patch(data.data() + (backup - entry.offset));
                backup_written = true;
            }
            if (!disk.write_bytes(volume.start + entry.offset,data.size(),data.data()))
                throw std::runtime_error("No se pudieron publicar los metadatos mediante el diario QSSD.");
        }
        if (!primary_written || !backup_written)
            throw std::invalid_argument("Falta un sector de arranque de la semilla del sistema de archivos.");
    }
    static void verify_mft(QssdDisk& disk) {
        std::array<std::uint8_t,sector_bytes> boot{};
        if (!disk.read_bytes(partition_offset,boot.data(),boot.size()))
            throw std::invalid_argument("No se pudo releer el sector de arranque de NTFS.");
        const auto has_record = [&](std::uint64_t cluster) {
            if (!cluster || cluster >= partition_bytes / QssdDisk::kBlockSize) return false;
            std::array<std::uint8_t,sector_bytes> sector{};
            return disk.read_bytes(partition_offset + cluster * QssdDisk::kBlockSize,sector.data(),sector.size()) &&
                !std::memcmp(sector.data(),"FILE",4);
        };
        if (!has_record(get(boot.data() + 48,8)) || !has_record(get(boot.data() + 56,8)))
            throw std::invalid_argument("La semilla no contiene una MFT de NTFS recuperable y su espejo.");
    }
    static void verify_fats(QssdDisk& disk) {
        std::array<std::uint8_t,sector_bytes> boot{}, fat{}, mirror{};
        if (!disk.read_bytes(esp_offset,boot.data(),boot.size()))
            throw std::invalid_argument("No se pudo releer el sector de arranque de la partición EFI.");
        const auto start = get(boot.data() + 14,2);
        const auto size = get(boot.data() + 36,4);
        if (boot[16] != 2 || get(boot.data() + 44,4) != 2 || !start || !size ||
            start + 2 * size >= esp_bytes / sector_bytes ||
            !disk.read_bytes(esp_offset + start * sector_bytes,fat.data(),fat.size()) ||
            !disk.read_bytes(esp_offset + (start + size) * sector_bytes,mirror.data(),mirror.size()) ||
            fat != mirror || (get(fat.data(),4) & 0x0fffffff) < 0x0ffffff8 ||
            (get(fat.data() + 4,4) & 0x0fffffff) < 0x0ffffff8 ||
            (get(fat.data() + 8,4) & 0x0fffffff) < 0x0ffffff8)
            throw std::invalid_argument("La semilla EFI no contiene las dos FAT válidas y el clúster raíz.");
    }
};

} // namespace reverse_windows
