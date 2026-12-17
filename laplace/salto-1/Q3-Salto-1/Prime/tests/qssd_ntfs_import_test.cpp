#include "qssd_ntfs.hpp"
#include "qssd_efi_volume.hpp"

#include <iostream>

namespace {
using reverse_windows::QssdDisk;
using reverse_windows::QssdNtfs;

void need(bool condition,const char* message) {
    if (!condition) throw std::runtime_error(message);
}

std::uint64_t get(const std::uint8_t* data,unsigned width) {
    std::uint64_t value = 0;
    for (unsigned i = 0; i < width; ++i) value |= std::uint64_t(data[i]) << (8 * i);
    return value;
}

class Seed {
public:
    explicit Seed(const char* path) : fd_(::open(path,O_RDONLY | O_CLOEXEC)) {
        if (fd_ < 0) throw std::system_error(errno,std::generic_category(),"open seed");
        struct stat st{};
        if (::fstat(fd_,&st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0) {
            ::close(fd_);
            throw std::runtime_error("Invalid seed file");
        }
        bytes_ = static_cast<std::uint64_t>(st.st_size);
    }
    ~Seed() { ::close(fd_); }
    Seed(const Seed&) = delete;
    Seed& operator=(const Seed&) = delete;
    QssdNtfs::FileRegion region() const { return {fd_,0,bytes_}; }
private:
    int fd_;
    std::uint64_t bytes_;
};

void verify(const std::filesystem::path& output,bool require_seeds=false) {
    QssdDisk disk(output,QssdDisk::Access::ReadOnly);
    need(disk.bytes() == QssdNtfs::disk_bytes,"QSSD must be 2 TB logical");
    need(disk.stats().commits > 2 && disk.stats().physical_bytes < disk.bytes(),
         "Filesystem sectors must be replayed from the QSSD journal");
    need(!require_seeds || (disk.stats().seeds.records > 0 && disk.stats().seeds.blocks > 0),
         "New NTFS/ESP disks persist seeded QSSD rules from creation");
    constexpr auto sector_bytes = QssdDisk::kSectorSize;
    using Sector = std::array<std::uint8_t,sector_bytes>;
    const auto read = [&](std::uint64_t offset) {
        Sector data{};
        need(disk.read_bytes(offset,data.data(),data.size()),"Read prepared guest sector");
        return data;
    };
    const auto mbr = read(0);
    need(mbr[450] == 0xee && get(mbr.data() + 454,4) == 1 && get(mbr.data() + 510,2) == 0xaa55,
         "Protective MBR is missing");
    const auto header = [&](std::uint64_t lba,std::uint64_t alternate) {
        auto data = read(lba * sector_bytes);
        need(!std::memcmp(data.data(),"EFI PART",8) && get(data.data() + 12,4) == 92 &&
             get(data.data() + 24,8) == lba && get(data.data() + 32,8) == alternate,"GPT header geometry is invalid");
        const auto checksum = get(data.data() + 16,4);
        std::fill_n(data.begin() + 16,4,0);
        need(::crc32(0,data.data(),92) == checksum,"GPT header checksum is invalid");
        return data;
    };
    const auto primary = header(1,disk.sectors() - 1);
    const auto backup = header(disk.sectors() - 1,1);
    std::array<std::uint8_t,16384> entries{}, mirror{};
    need(disk.read_bytes(get(primary.data() + 72,8) * sector_bytes,entries.data(),entries.size()) &&
         disk.read_bytes(get(backup.data() + 72,8) * sector_bytes,mirror.data(),mirror.size()) &&
         entries == mirror && ::crc32(0,entries.data(),entries.size()) == get(primary.data() + 88,4) &&
         get(primary.data() + 88,4) == get(backup.data() + 88,4),"GPT entry arrays must agree");
    need(get(entries.data() + 32,8) * sector_bytes == QssdNtfs::esp_offset &&
         (get(entries.data() + 40,8) + 1) * sector_bytes == QssdNtfs::esp_offset + QssdNtfs::esp_bytes &&
         get(entries.data() + 128 + 32,8) * sector_bytes == QssdNtfs::esp_offset + QssdNtfs::esp_bytes &&
         (get(entries.data() + 128 + 40,8) + 1) * sector_bytes == QssdNtfs::esp_offset + QssdNtfs::esp_bytes + QssdNtfs::msr_bytes &&
         get(entries.data() + 256 + 32,8) == QssdNtfs::first_lba &&
         get(entries.data() + 256 + 40,8) + 1 == QssdNtfs::end_lba,"GPT partitions must match the signed geometry");
    const auto esp = read(QssdNtfs::esp_offset);
    const auto fsinfo = read(QssdNtfs::esp_offset + sector_bytes);
    need(!std::memcmp(esp.data() + 82,"FAT32   ",8) &&
         esp == read(QssdNtfs::esp_offset + 6 * sector_bytes) &&
         get(fsinfo.data(),4) == 0x41615252 && get(fsinfo.data() + 484,4) == 0x61417272,
         "EFI System Partition must contain FAT32 and FSInfo, including a backup boot sector");
    const auto discovered = reverse_windows::QssdSystemEsp::discover(disk);
    need(discovered && discovered->volume().is_system_partition() && discovered->volume().files &&
         discovered->volume().lba * sector_bytes == QssdNtfs::esp_offset &&
         discovered->volume().sectors * sector_bytes == QssdNtfs::esp_bytes,
         "Mount the prepared 300 MiB FAT32 partition without a loader");
    need(!discovered->volume().writable && discovered->volume().loader.empty() &&
         !reverse_windows::QssdSystemEsp::locate(disk),
         "The mount respects access mode and only treats a real loader as bootable");
    const auto vbr = read(QssdNtfs::partition_offset);
    need(!std::memcmp(vbr.data() + 3,"NTFS    ",8) &&
         vbr == read(QssdNtfs::partition_offset + QssdNtfs::partition_bytes - sector_bytes),
         "The NTFS partition must expose mutually consistent primary and backup VBR");
    for (unsigned field : {48,56}) {
        const auto mft = read(QssdNtfs::partition_offset + get(vbr.data() + field,8) * QssdDisk::kBlockSize);
        need(!std::memcmp(mft.data(),"FILE",4),"The NTFS MFT and mirror must be real filesystem records");
    }
    std::cout << "QSSD_NTFS_IMPORT_PASS bytes=" << disk.bytes() << " journal_bytes=" << disk.stats().physical_bytes
              << " commits=" << disk.stats().commits << " gpt=2 fat32=1 msr=1 ntfs=1 mft=2 esp_mount=1\n";
}
} // namespace

int main(int argc,char** argv) {
    try {
        if (argc == 5 && std::string_view(argv[1]) == "--create") {
            const Seed ntfs(argv[3]), esp(argv[4]);
            QssdNtfs::create(argv[2],ntfs.region(),esp.region());
            verify(argv[2],true);
            return 0;
        }
        if (argc == 3 && std::string_view(argv[1]) == "--verify") {
            verify(argv[2]);
            return 0;
        }
        std::cerr << "Usage: qssd-ntfs-native --create NEW.rqvd NTFS.rwntfs ESP.rwfat or --verify DISK.rqvd\n";
        return 2;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
