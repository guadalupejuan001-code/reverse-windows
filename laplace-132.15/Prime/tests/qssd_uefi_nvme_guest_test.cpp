#include "android_boot_session.hpp"

#include <fstream>
#include <iostream>
#include <numeric>
#include <string>

namespace {
using reverse_windows::PcMotherboardC06;
using reverse_windows::QssdInstallerMedia;
using reverse_windows::QssdNvmeInstaller;
using reverse_windows::QssdUsb3Installer;
using reverse_windows::QssdUefiEntry;
using reverse_windows::QssdUefiMemory;
using reverse_windows::QssdUefiServices;
using cosmic_pc::PcMachine;
using Bytes = std::vector<std::uint8_t>;
constexpr auto large_iso_offset = 1ULL << 32;
// Preserve the original low-RAM/63-page fixtures; the 1 MiB limit and page
// crossings are covered independently by qssd_nvme_dma_test.
constexpr unsigned fixture_nvme_transfer = 256U << 10;
constexpr std::array<std::uint8_t,16> storage_security_guid{
    0x6d,0x0b,0x8b,0xc8,0xfc,0x0d,0xa7,0x49,0x9c,0xb4,0x49,0x07,0x4b,0x4c,0x3a,0x78
};

void need(bool yes, const char* message) { if (!yes) throw std::runtime_error(message); }
void put(std::uint8_t* p, std::uint64_t value, unsigned count) {
    for (unsigned i = 0; i < count; ++i) p[i] = std::uint8_t(value >> (8 * i));
}
std::uint64_t get(const std::uint8_t* p, unsigned count) {
    std::uint64_t value = 0;
    for (unsigned i = 0; i < count; ++i) value |= std::uint64_t(p[i]) << (8 * i);
    return value;
}

Bytes efi_fixture(bool guest_doorbell,std::uint64_t image_base=0x100000) {
    Bytes pe(1024);
    auto* p = pe.data();
    put(p, 0x5a4d, 2); put(p + 0x3c, 0x80, 4);
    const unsigned header = 0x80, optional = header + 24, text = optional + 0xf0;
    put(p + header, 0x4550, 4); put(p + header + 4, 0x8664, 2);
    put(p + header + 6, 1, 2); put(p + header + 20, 0xf0, 2);
    put(p + optional, 0x20b, 2); put(p + optional + 16, 0x1000, 4);
    put(p + optional + 24, image_base, 8); put(p + optional + 32, 0x1000, 4);
    put(p + optional + 36, 512, 4); put(p + optional + 56, 0x2000, 4);
    put(p + optional + 60, 512, 4); put(p + optional + 68, 10, 2);
    std::memcpy(p + text,".text",5); put(p + text + 8, 512, 4);
    put(p + text + 12, 0x1000, 4); put(p + text + 16, 512, 4);
    put(p + text + 20, 512, 4); put(p + text + 36, 0x60000020U, 4);

    // EFI AMD64 ABI. Verify the system table, call ConOut.OutputString and return.
    const Bytes code{0x48,0xb8,0x49,0x42,0x49,0x20,0x53,0x59,0x53,0x54,
                     0x48,0x39,0x02,0x75,0x16,
                     0x48,0x8b,0x4a,0x40,0x48,0x8b,0x41,0x08,
                     0x48,0x8d,0x15,0x00,0x00,0x00,0x00,
                     0x48,0x83,0xec,0x28,0xff,0xd0,0x48,0x83,0xc4,0x28,0xc3,
                     0xb0,0x21,0xe6,0xe9,0xf4};
    const Bytes io_code{0x48,0xb8,0x08,0x10,0x00,0xe1,0,0,0,0,0xc7,0x00,1,0,0,0};
    if (guest_doorbell) std::copy(io_code.begin(),io_code.end(),p + 512);
    else std::fill_n(p + 512,io_code.size(),0x90);
    const auto start = 512 + io_code.size();
    std::copy(code.begin(),code.end(),p + start);
    p[start + 14] = 41 - 15;
    put(p + start + 26, 0x100 - 30 - io_code.size(), 4);
    constexpr char16_t message[] = u"UEFI-QSSD-OK";
    for (unsigned i = 0; i < sizeof(message) / sizeof(message[0]); ++i)
        put(p + 512 + 0x100 + i * 2, message[i], 2);
    return pe;
}

Bytes iso_fixture(bool guest_doorbell=true,std::uint64_t image_base=0x100000) {
    constexpr unsigned block = 2048, image = 32, fat_sectors = 48;
    Bytes iso(256 * block);
    auto* p = iso.data();
    for (unsigned n : {16U,17U,18U}) {
        std::memcpy(p + n * block + 1,"CD001",5);
        p[n * block + 6] = 1;
    }
    p[16 * block] = 1;
    p[18 * block] = 255;
    std::memcpy(p + 17 * block + 7,"EL TORITO SPECIFICATION",23);
    put(p + 17 * block + 0x47,19,4);
    auto* catalog = p + 19 * block;
    catalog[0] = 1; catalog[1] = 0xef; catalog[30] = 0x55; catalog[31] = 0xaa;
    unsigned checksum = 0;
    for (unsigned n = 0; n < 32; n += 2) checksum += get(catalog + n, 2);
    put(catalog + 28, 0x10000 - (checksum & 0xffff), 2);
    catalog[32] = 0x88;
    put(catalog + 38, fat_sectors, 2); put(catalog + 40, image, 4);

    auto* fat = p + image * block;
    put(fat + 11,512,2); fat[13] = 1; put(fat + 14,1,2); fat[16] = 1;
    put(fat + 17,16,2); put(fat + 19,fat_sectors,2); fat[21] = 0xf8; put(fat + 22,1,2);
    fat[510] = 0x55; fat[511] = 0xaa;
    auto* table = fat + 512;
    put(table,0xfffff8,3);
    for (const auto [id, next] : std::array<std::pair<unsigned,unsigned>,4>{{{2,0xfff},{3,0xfff},{4,5},{5,0xfff}}}) {
        const auto offset = id * 3 / 2, shift = (id & 1) * 4;
        put(table + offset,(get(table + offset,2) & ~(0xfffU << shift)) | (next << shift),2);
    }
    const auto directory = [&](unsigned sector, const char* name, unsigned attr, unsigned cluster, unsigned size) {
        auto* dir = fat + sector * 512;
        std::memcpy(dir,name,11); dir[11] = attr; put(dir + 26,cluster,2); put(dir + 28,size,4);
    };
    directory(2,"EFI        ",16,2,0);
    directory(3,"BOOT       ",16,3,0);
    auto pe = efi_fixture(guest_doorbell,image_base);
    directory(4,"BOOTX64 EFI",0,4,pe.size());
    std::copy(pe.begin(),pe.end(),fat + 5 * 512);
    for (unsigned i = 56 * block; i < iso.size(); ++i) p[i] = std::uint8_t(i * 13 + i / 311);
    return iso;
}

struct UdfInstaller {
    static constexpr std::uint64_t block = 2048, iso_size = 5827438592ULL;
    static constexpr std::uint64_t wim_start = 1024 * block;
    static constexpr std::uint64_t wim_size = (5ULL << 30) + block;
    static constexpr unsigned partition = 300;
    Bytes header = iso_fixture(false);

    explicit UdfInstaller(bool guest_doorbell = false,bool reboot = false) {
        header.resize(512 * block);
        for (unsigned i = 0; i < 3; ++i) {
            auto* vrs = sector(20 + i);
            std::memcpy(vrs + 1,std::array{"BEA01","NSR02","TEA01"}[i],5);
            vrs[6] = 1;
        }
        auto* anchor = sector(256);
        put(anchor + 16,3 * block,4); put(anchor + 20,257,4);
        tag(anchor,2,256,block);
        auto* pd = sector(257);
        put(pd + 20,1,2); std::memcpy(pd + 25,"+NSR02",6);
        put(pd + 184,1,4); put(pd + 188,partition,4);
        put(pd + 192,iso_size / block - partition,4);
        tag(pd,5,257,block);
        auto* lvd = sector(258);
        put(lvd + 212,block,4); lvd[216] = 0;
        std::memcpy(lvd + 217,"*OSTA UDF Compliant",19); put(lvd + 240,0x0102,2);
        address(lvd + 248,0);
        put(lvd + 264,6,4); put(lvd + 268,1,4);
        lvd[440] = 1; lvd[441] = 6; put(lvd + 442,1,2);
        tag(lvd,6,258,block);
        tag(sector(259),8,259,block);
        auto* fsd = sector(partition);
        address(fsd + 400,1); tag(fsd,256,0,block);
        directory(1,{{"EFI",2,true},{"SOURCES",4,true}});
        directory(2,{{"BOOT",3,true}});
        directory(3,{{"BOOTX64.EFI",5,false},{"NEXT.EFI",7,false}});
        directory(4,{{"INSTALL.WIM",6,false}});
        auto efi = efi_fixture(guest_doorbell);
        if (reboot) {
            const Bytes request{0xb0,0x03,0xe6,0x92,0xf4}; // Request platform restart.
            std::copy(request.begin(),request.end(),efi.begin() + 512);
        }
        embedded(5,false,efi);
        auto child = efi;
        put(child.data() + 0x80 + 24 + 24,0x200000,8);
        const Bytes next{0x48,0x89,0x0c,0x25,0x00,0x40,0x04,0x00,
                         0xb8,0x21,0x43,0x00,0x00,0xc3};
        std::copy(next.begin(),next.end(),child.begin() + 512);
        embedded(7,false,child);
        auto* wim = sector(partition + 6);
        wim[27] = 5; put(wim + 56,wim_size,8);
        unsigned pos = 176;
        for (std::uint64_t written = 0; written < wim_size; pos += 8) {
            const auto span = std::min<std::uint64_t>((1ULL << 30) - block,wim_size - written);
            put(wim + pos,span,4);
            put(wim + pos + 4,(wim_start + written) / block - partition,4);
            written += span;
        }
        put(wim + 172,pos - 176,4);
        tag(wim,261,6,block);
    }

    static std::uint8_t pattern(std::uint64_t offset) {
        return std::uint8_t((offset / 263) ^ (offset * 53) ^ (offset >> 32));
    }
    bool read(std::uint64_t offset,std::uint8_t* out,std::size_t count) const {
        if (offset > iso_size || count > iso_size - offset) return false;
        const auto copied = std::min<std::uint64_t>(count,offset < header.size() ? header.size() - offset : 0);
        if (copied) std::copy_n(header.data() + offset,copied,out);
        for (auto i = copied; i < count; ++i) out[i] = pattern(offset + i);
        return true;
    }

 private:
    struct Child { const char* name; unsigned locator; bool directory; };
    std::uint8_t* sector(unsigned index) { return header.data() + index * block; }
    static void address(std::uint8_t* into,unsigned locator) {
        put(into,block,4); put(into + 4,locator,4);
    }
    static void tag(std::uint8_t* into,unsigned kind,unsigned location,unsigned size) {
        put(into,kind,2); put(into + 2,2,2); put(into + 6,1,2);
        put(into + 10,size - 16,2); put(into + 12,location,4);
        unsigned crc = 0;
        for (unsigned n = 16; n < size; ++n) {
            crc ^= unsigned(into[n]) << 8;
            for (unsigned bit = 0; bit < 8; ++bit)
                crc = ((crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0)) & 65535;
        }
        put(into + 8,crc,2);
        into[4] = std::accumulate(into,into + 16,0U);
    }
    void embedded(unsigned locator,bool directory,const Bytes& data) {
        auto* entry = sector(partition + locator);
        entry[27] = directory ? 4 : 5;
        put(entry + 34,3,2); put(entry + 56,data.size(),8);
        put(entry + 172,data.size(),4);
        std::copy(data.begin(),data.end(),entry + 176);
        tag(entry,261,locator,block);
    }
    void directory(unsigned locator,std::initializer_list<Child> children) {
        Bytes data;
        for (const auto& child : children) {
            const auto name_bytes = std::strlen(child.name);
            const auto start = data.size();
            const auto size = (38 + 1 + name_bytes + 3) & ~3U;
            data.resize(start + size);
            auto* fid = data.data() + start;
            put(fid + 16,1,2); fid[18] = child.directory ? 2 : 0; fid[19] = name_bytes + 1;
            address(fid + 20,child.locator);
            fid[38] = 8; std::memcpy(fid + 39,child.name,name_bytes);
            tag(fid,257,locator,size);
        }
        embedded(locator,true,data);
    }
};

void check_gpt(QssdInstallerMedia& media) {
    std::array<std::uint8_t,512> first{}, mirror{};
    std::array<std::uint8_t,16384> entries{}, second{};
    need(media.read(1,1,first.data()) && media.read(media.sectors()-1,1,mirror.data()),"read GPT");
    for (auto* header : {first.data(), mirror.data()}) {
        need(!std::memcmp(header,"EFI PART",8),"GPT signature");
        const auto checksum = get(header + 16,4);
        put(header + 16,0,4);
        need(checksum == crc32(0,header,92),"GPT header CRC");
    }
    need(media.read(2,32,entries.data()) && media.read(media.sectors()-33,32,second.data()),"read GPT entries");
    need(entries == second && get(first.data() + 88,4) == crc32(0,entries.data(),entries.size()),"GPT mirror and CRC");
    need(get(entries.data() + 32,8) == QssdInstallerMedia::esp_lba &&
         get(entries.data() + 128 + 32,8) == media.iso_lba(),"GPT ESP and ISO positions");
}

void read_via_nvme(PcMachine& pc,PcMotherboardC06& board,QssdInstallerMedia& media,
                   std::uint64_t lba,const std::uint8_t* expected) {
    auto& cpu = pc.cpu;
    constexpr auto bar = QssdNvmeInstaller::initial_bar;
    auto select = [&](unsigned offset) {
        return cpu.out_hook(0xcf8,4,0x80000000U | (QssdNvmeInstaller::pci_device << 11) | offset);
    };
    need(select(8) && cpu.in_hook(0xcfc,4).value_or(0) >> 8 == 0x010802,"PCI NVMe class");
    need(select(0x10) && cpu.out_hook(0xcfc,4,UINT32_MAX) &&
         cpu.in_hook(0xcfc,4).value_or(0) == ~(QssdNvmeInstaller::bar_bytes - 1U) &&
         cpu.out_hook(0xcfc,4,bar),"PCI BAR probe and restore");
    need(select(4) && cpu.out_hook(0xcfc,2,6),"PCI memory and bus mastering");
    need(!board.attached_atapi() && board.attached_installer_nvme(),"NVMe installer with no ATAPI device");
    auto reg = [&](unsigned offset,std::uint32_t value) {
        need(cpu.mmio_write32_hook(bar + offset,value).value_or(false),"NVMe MMIO register");
    };
    auto store = [&](std::uint32_t address, const auto& bytes) {
        cpu.memory.write_block(address,bytes.data(),bytes.size());
    };
    auto fetch = [&](std::uint32_t address, auto& bytes) {
        cpu.memory.read_block(address,bytes.data(),bytes.size());
    };
    reg(0x24,0x70007);
    cpu.write64(bar + 0x28,0x20000);
    cpu.write64(bar + 0x30,0x21000);
    need(cpu.read64(bar + 0x28) == 0x20000 && cpu.read64(bar + 0x30) == 0x21000,
         "Guest 64-bit MMIO writes set queue addresses");
    reg(0x14,0x00460001);
    need(cpu.mmio_read32_hook(bar + 0x1c).value_or(0) == 1,"NVMe controller ready");
    unsigned admin_tail = 0;
    auto submit_admin = [&](unsigned op,std::uint64_t addr,unsigned a,unsigned b) {
        std::array<std::uint8_t,64> command{};
        command[0] = op; put(command.data() + 2,admin_tail + 1,2);
        put(command.data() + 24,addr,8); put(command.data() + 40,a,4); put(command.data() + 44,b,4);
        store(0x20000 + admin_tail * 64,command);
        reg(0x1000,admin_tail + 1);
        std::array<std::uint8_t,16> cq{};
        fetch(0x21000 + admin_tail * 16,cq);
        need(get(cq.data() + 12,2) == admin_tail + 1 && get(cq.data() + 14,2) == 1,"admin completion");
        reg(0x1004,++admin_tail);
    };
    submit_admin(6,0x24000,1,0);
    submit_admin(5,0x22000,0x70001,1);
    submit_admin(1,0x23000,0x70001,0x10001);
    std::array<std::uint8_t,4096> list{};
    for (unsigned i = 0; i < 64; ++i) put(list.data() + i * 8,0x32000 + i * 4096,8);
    store(0x28000,list);
    std::array<std::uint8_t,64> command{};
    command[0] = 2; put(command.data() + 2,77,2); put(command.data() + 4,1,4);
    put(command.data() + 24,0x30200,8); put(command.data() + 32,0x28000,8);
    put(command.data() + 40,lba,8);
    put(command.data() + 48,511,2);
    store(0x23000,command);
    auto reads = media.source_reads();
    // The EFI application rings the I/O queue via an actual guest x64 store.
    std::array<std::uint8_t,4096> pd{};
    put(pd.data() + ((bar >> 21) & 511) * 8,std::uint64_t(bar) | 0x83,8);
    store(0x4000,pd);
    cpu.write64(0x2000 + (bar >> 30) * 8,0x4003);
    cpu.memory.invalidate_page_tables();
    board.run(1024);
    if (cpu.fault) throw std::runtime_error(cpu.fault->describe());
    std::array<std::uint8_t,16> io{};
    fetch(0x22000,io);
    need(get(io.data() + 12,2) == 77 && get(io.data() + 14,2) == 1,"I/O completion");
    std::array<std::uint8_t,fixture_nvme_transfer> data{};
    cpu.memory.read_block(0x30200,data.data(),3584);
    for (std::size_t offset = 3584, i = 0; offset < data.size(); ++i) {
        const auto size = std::min<std::size_t>(4096,data.size() - offset);
        cpu.memory.read_block(0x32000 + i * 4096,data.data() + offset,size);
        offset += size;
    }
    need(std::equal(data.begin(),data.end(),expected),"byte-exact ISO through multi-page PRP");
    need(media.source_reads() == reads + 1,"one original-file read for 512 logical sectors");
    reg(0x100c,1);
    command[0] = 1; put(command.data() + 2,78,2);
    store(0x23040,command); reg(0x1008,2);
    fetch(0x22010,io);
    need(get(io.data() + 14,2) >> 1 == 0x20,"immutable installer disk");
    const auto evidence = board.attached_installer_nvme()->evidence();
    need(evidence.reads == 1 && evidence.bytes == data.size() && evidence.errors == 1,"NVMe counters");
}

struct TempDirectory {
    std::filesystem::path path;
    TempDirectory() {
        auto name = (std::filesystem::temp_directory_path() / "prime-uefi-nvme-XXXXXX").string();
        need(::mkdtemp(name.data()) != nullptr,"session fixture directory");
        path = name;
    }
    ~TempDirectory() { std::error_code error; std::filesystem::remove_all(path,error); }
};

struct Descriptor {
    int fd;
    ~Descriptor() { if (fd >= 0) ::close(fd); }
};

void write_fixture(const UdfInstaller& image,const std::filesystem::path& path) {
    std::ofstream iso(path,std::ios::binary);
    iso.write(reinterpret_cast<const char*>(image.header.data()),image.header.size());
    iso.seekp(image.iso_size - 1);
    iso.put(char(UdfInstaller::pattern(image.iso_size - 1)));
    iso.close();
    need(bool(iso),"session ISO file");
}

void check_session_entry() {
    using Session = reverse_windows::AndroidBootSession;
    TempDirectory temporary;
    const UdfInstaller image;
    const auto path = temporary.path / "setup.iso";
    write_fixture(image,path);
    Descriptor iso{::open(path.c_str(),O_RDONLY | O_CLOEXEC)};
    need(iso.fd >= 0,"session ISO descriptor");
    constexpr auto ram = 64U << 20;
    const auto readiness = Session::check_hardware({},iso.fd,image.iso_size,{}, {ram,ram},{},{},true);
    need(readiness.find("\"pci_usb3\":true") != std::string::npos &&
         readiness.find("\"pci_nvme\":true") != std::string::npos &&
         readiness.find("\"vga\":true") != std::string::npos &&
         readiness.find("\"ram\":true") != std::string::npos &&
         readiness.find("\"iso_boot\":true") != std::string::npos,
         "Android hardware readiness checks native UEFI and PCI xHCI");
    Session session(temporary.path / "destino.rqvd",0,Session::BootSource::UefiNvmeInstaller,
                    iso.fd,image.iso_size,{ram,ram},{},{},{},{},false,
                    PcMotherboardC06::CpuClock::Standard,2'000'000'000'000ULL);
    const auto outcome = session.step(2048);
    need(outcome == Session::Step::Halted,"native session EFI guest returned");
    const auto diagnostic = session.diagnostic(false);
    const auto guest = session.guest_diagnostic(false);
    need(guest.find("\"schema\":\"reverse-windows-guest-session-v1\"") != std::string::npos &&
         guest.find("\"source\":\"uefi-nvme\"") != std::string::npos &&
         guest.find("\"memory_backend\":\"qram-packed\"") != std::string::npos &&
         guest.find("\"guest_supervisor\":") != std::string::npos,
         "compact guest report exposes the QRAM metrics expected by Android");
    need(diagnostic.find("\"source\":\"uefi-nvme\"") != std::string::npos &&
         diagnostic.find("\"boot_kind\":\"qssd-uefi\"") != std::string::npos &&
         diagnostic.find("\"transport\":\"nvme\"") != std::string::npos &&
         diagnostic.find("\"guest_filesystem\":\"exfat\"") != std::string::npos &&
         diagnostic.find("qram-packed") != std::string::npos &&
         diagnostic.find("\"iso_bytes\":5827438592") != std::string::npos &&
         diagnostic.find("\"logical_bytes\":2000000000000") != std::string::npos,
         "native session boots installer through UEFI and retains distinct 2 TB target");
    Bytes saved(image.header.size());
    std::ifstream backing(path,std::ios::binary);
    backing.read(reinterpret_cast<char*>(saved.data()),saved.size());
    need(bool(backing) && saved == image.header && std::filesystem::file_size(path) == image.iso_size,
         "original ISO bytes and 64-bit size remain intact");
    std::array<std::uint8_t,4000> buffer{};
    need(session.copy_text(buffer.data(),buffer.size()) == buffer.size(),"native guest framebuffer");
    std::string output;
    for (unsigned i = 0; i < 12; ++i) output.push_back(char(buffer[i * 2]));
    need(output == "UEFI-QSSD-OK","native EFI application used the supplied system table");
}

void put_vfat(std::uint8_t* row,const char* short_name,std::u16string_view long_name,
              unsigned attribute,unsigned cluster,unsigned bytes) {
    need(long_name.size() < 13,"test name fits in one VFAT entry");
    std::fill_n(row,32,0xff);
    row[0] = 0x41; row[11] = 15; row[12] = row[26] = row[27] = 0;
    unsigned sum = 0;
    for (unsigned i = 0; i < 11; ++i) sum = (((sum & 1) << 7) + (sum >> 1) + short_name[i]) & 255;
    row[13] = std::uint8_t(sum);
    constexpr std::array<unsigned,13> offsets{1,3,5,7,9,14,16,18,20,22,24,28,30};
    for (unsigned i = 0; i < long_name.size(); ++i) put(row + offsets[i],long_name[i],2);
    put(row + offsets[long_name.size()],0,2);
    row += 32;
    std::memcpy(row,short_name,11); row[11] = attribute;
    put(row + 26,cluster,2); put(row + 28,bytes,4);
}

void write_system_esp(const std::filesystem::path& path,std::uint64_t capacity=1ULL << 30,
                      std::uint64_t image_base=0x100000) {
    using reverse_windows::QssdDisk;
    auto bytes = iso_fixture(false);
    auto* fat = bytes.data() + 32 * 2048;
    put(fat + 5 * 512 + 0x80 + 24 + 24,image_base,8); // PE ImageBase.
    // Keep both a standard fallback and the Windows directory with a VFAT long name.
    put_vfat(fat + 3 * 512 + 32,"MICROS~1   ",u"Microsoft",16,6,0);
    std::memcpy(fat + 7 * 512,"BOOT       ",11);
    fat[7 * 512 + 11] = 16;
    put(fat + 7 * 512 + 26,7,2);
    put_vfat(fat + 8 * 512,"BOOTMG~1EFI",u"bootmgfw.efi",0,4,1024);
    put(fat + 512 + 9,0xffffff,3); // Clusters 6 and 7 end their chains.
    QssdInstallerMedia media(bytes.size(),[&](auto offset,auto* into,auto count) {
        if (offset > bytes.size() || count > bytes.size() - offset) return false;
        std::copy_n(bytes.data() + offset,count,into);
        return true;
    });
    QssdDisk::create_bytes(path,capacity);
    QssdDisk disk(path);
    std::array<std::uint8_t,512> mbr{}, primary{}, backup{};
    std::array<std::uint8_t,16384> entries{};
    need(media.read(0,1,mbr.data()) && media.read(1,1,primary.data()) &&
         media.read(2,32,entries.data()),"GPT fixture is readable");
    std::fill_n(entries.data() + 128,128,0);
    put(mbr.data() + 458,disk.sectors()-1,4);
    put(primary.data() + 32,disk.sectors()-1,8);
    put(primary.data() + 48,disk.sectors()-34,8);
    put(primary.data() + 88,crc32(0,entries.data(),entries.size()),4);
    put(primary.data() + 16,0,4);
    put(primary.data() + 16,crc32(0,primary.data(),92),4);
    backup = primary;
    put(backup.data() + 24,disk.sectors()-1,8);
    put(backup.data() + 32,1,8);
    put(backup.data() + 72,disk.sectors()-33,8);
    put(backup.data() + 16,0,4);
    put(backup.data() + 16,crc32(0,backup.data(),92),4);
    primary[16] ^= 1; // Deliberately select the valid backup GPT.
    constexpr auto esp = QssdInstallerMedia::esp_lba;
    const auto esp_blocks = media.efi_bytes()/512;
    Bytes partition(media.efi_bytes());
    need(media.read(esp,esp_blocks,partition.data()) && disk.write(0,1,mbr.data()) &&
         disk.write(1,1,primary.data()) && disk.write(2,32,entries.data()) &&
         disk.write(disk.sectors()-33,32,entries.data()) &&
         disk.write(disk.sectors()-1,1,backup.data()) && disk.write(esp,esp_blocks,partition.data()) &&
         disk.flush(),"write synthetic installed system to QSSD");
    const auto target = reverse_windows::QssdSystemEsp::locate(disk);
    need(target && target->volume().loader == u"\\EFI\\Microsoft\\Boot\\bootmgfw.efi",
         "backup GPT and the installed Microsoft VFAT loader are both resolved");
}

void check_installed_session() {
    using Session = reverse_windows::AndroidBootSession;
    TempDirectory temporary;
    const auto target = temporary.path / "sistema.rqvd";
    write_system_esp(target);
    constexpr auto ram = 64U << 20;
    {
        Session session(target,0,Session::BootSource::UefiDisk,-1,0,{ram,ram});
        need(session.step(1024) == Session::Step::Halted,"installed EFI loader runs without an ISO");
        const auto report = session.diagnostic(false);
        need(report.find("\"boot_kind\":\"qssd-uefi-installed\"") != std::string::npos &&
             report.find("\"legacy_bios\":false") != std::string::npos &&
             report.find("\"iso_bytes\":0") != std::string::npos,
             "installed QSSD uses native UEFI");
    }
    {
        Session session({},0,Session::BootSource::UefiCheck,-1,0,{ram,ram});
        need(session.step(1024) == Session::Step::Halted,"native EFI self-test reaches its return");
        std::array<std::uint8_t,4000> screen{};
        need(session.copy_text(screen.data(),screen.size()) == screen.size() &&
             screen[0] == 'U' && screen[2] == 'E',"native EFI self-test uses the console");
    }
    const UdfInstaller setup(false,true);
    const auto iso_path = temporary.path / "setup.iso";
    write_fixture(setup,iso_path);
    Descriptor iso{::open(iso_path.c_str(),O_RDONLY | O_CLOEXEC)};
    need(iso.fd >= 0,"installer descriptor");
    for (auto source : {Session::BootSource::UefiNvmeInstaller,Session::BootSource::UefiUsbInstaller}) {
        Session session(target,0,source,iso.fd,setup.iso_size,{ram,ram});
        for (unsigned i = 0; i < 3; ++i) {
            const auto outcome = session.step(1024);
            if (outcome == Session::Step::Halted) break;
        }
        const auto report = session.diagnostic(false);
        need(report.find("\"source\":\"uefi-qssd\"") != std::string::npos &&
             report.find("\"boot_kind\":\"qssd-uefi-installed\"") != std::string::npos,
             "Installer restart selects the target EFI partition");
        if (source == Session::BootSource::UefiUsbInstaller)
            need(report.find("\"transport\":\"usb3\"") != std::string::npos &&
                 report.find("\"atapi\":") == std::string::npos,"Installer retains USB after target reboot");
    }
}

void check_runtime_on_secondary(PcMachine& pc,PcMotherboardC06& board,QssdUefiEntry& firmware,
                                std::uint64_t get_time) {
    auto& bsp = pc.cpu;
    constexpr std::uint64_t startup=0x7000, code_address=0x91000, stack=0x98600;
    constexpr std::uint64_t pml4=0x68000, result=0x65000, time=0x64000, ap_alias=1ULL << 39;
    std::array<std::uint8_t,4096> tables{};
    bsp.memory.read_block(bsp.cr3,tables.data(),tables.size());
    bsp.memory.write_block(pml4,tables.data(),tables.size());
    bsp.write64(pml4+8,bsp.read64(bsp.cr3)); // The AP can also see low RAM through PML4[1].
    bsp.memory.invalidate_page_tables();
    bsp.write64(result,UINT64_MAX);
    bsp.write64(time,0);
    need(!bsp.firmware_ram_page(ap_alias+time,8,true),"AP argument is unmapped on the BSP");

    Bytes code{0xb8}; // MOV EAX,pml4
    const auto append = [&](std::uint64_t value,unsigned width) {
        const auto offset = code.size();
        code.resize(offset+width);
        put(code.data()+offset,value,width);
    };
    append(pml4,4);
    code.insert(code.end(),{0x0f,0x22,0xd8,0xbc}); // MOV CR3,RAX; MOV ESP,stack
    append(stack,4);
    code.insert(code.end(),{0x48,0xb9}); // MOV RCX,time buffer in the AP mapping
    append(ap_alias+time,8);
    code.insert(code.end(),{0x31,0xd2,0x48,0xb8}); // Optional capabilities pointer is NULL.
    append(get_time,8);
    code.insert(code.end(),{0xff,0xd0,0x48,0xa3}); // CALL RAX; save returned status
    append(result,8);
    code.push_back(0xf4);
    bsp.memory.write_block(code_address,code.data(),code.size());

    // Reuse the native reset trampoline on the AP and change its long-mode destination.
    std::array<std::uint8_t,128> reset{};
    bsp.memory.read_block(startup,reset.data(),reset.size());
    constexpr std::array<std::uint8_t,4> jump{0x0f,0x22,0xc0,0xea};
    const auto found = std::search(reset.begin(),reset.end(),jump.begin(),jump.end());
    need(found != reset.end(),"Native firmware startup has the long-mode far jump");
    bsp.write32(startup + std::distance(reset.begin(),found) + jump.size(),code_address);
    std::vector<reverse_windows::PrimeUefiTraceEvent> trace;
    firmware.set_trace([&](const auto& event) { trace.push_back(event); });
    constexpr auto lapic = PcMachine::kLocalApicAddress;
    bsp.write32(lapic+0x300,0x000cc500); // INIT to the AP.
    bsp.write32(lapic+0x300,0x000c0607); // SIPI at 7000h.
    const auto registers = bsp.regs;
    board.run(256);
    firmware.set_trace({});
    need(!board.faulted_cpu() && board.processors_started() == 2 &&
         bsp.read64(result) == 0 && bsp.read16(time) >= 1900 && bsp.regs == registers,
         "Runtime GetTime uses the AP registers and CR3 while preserving all BSP registers");
    need(trace.size() == 1 && trace.front().apic_id == 1 && trace.front().runtime &&
         trace.front().rip == get_time + 12 && trace.front().status == 0,
         "Runtime trace records the issuing AP and its actual OUT instruction");
    std::cout << "QSSD_UEFI_RUNTIME_AP_PASS apic=1 ap_cr3=1 bsp_preserved=1 result=0\n";
}

void check_installer_chain() {
    UdfInstaller source(true);
    QssdInstallerMedia media(source.iso_size,[&](auto offset,auto* into,auto count) {
        return source.read(offset,into,count);
    });
    check_gpt(media);
    const auto* volume = media.filesystem();
    need(volume && std::string(media.files().format()) == "udf","UDF parsed and exposed as a filesystem");
    const auto wim = media.files().find(u"\\sources\\install.wim");
    need(wim && media.files().entries()[*wim].bytes == source.wim_size &&
         media.files().entries()[*wim].extents.size() == 1,"over 4 GiB UDF file and adjacent extents");
    const auto base = media.iso_lba() * 512;
    std::array<std::uint8_t,24 * 512> boot{};
    need(media.read_bytes(base,boot.data(),boot.size()) &&
         !std::memcmp(boot.data()+3,"EXFAT   ",8) &&
         std::equal(boot.begin(),boot.begin()+12*512,boot.begin()+12*512),
         "exFAT boot and backup sectors");
    for (const auto region_offset : {0U,12U * 512}) {
        const auto* region = boot.data() + region_offset;
        need(std::all_of(region + 120,region + 510,[](auto byte) { return byte == 0xf4; }),
             "exFAT main and backup sectors use HLT for unused BootCode");
        std::uint32_t checksum = 0;
        for (unsigned i = 0; i < 11 * 512; ++i)
            if (i != 106 && i != 107 && i != 112)
                checksum = ((checksum >> 1) | (checksum << 31)) + region[i];
        for (unsigned i = 0; i < 512; i += 4)
            need(get(region + 11 * 512 + i,4) == checksum,
                 "exFAT Boot Checksum sector accounts for BootCode");
    }
    const auto heap = get(boot.data() + 88,4) * 512;
    const auto root = get(boot.data() + 96,4);
    std::array<std::uint8_t,512> directory{};
    need(media.read_bytes(base + heap + (root - 2) * 32768,directory.data(),directory.size()) &&
         directory[0] == 0x83 && directory[32] == 0x81 && directory[64] == 0x82 &&
         directory[192] == 0x85,"exFAT root lists the installer directories");
    const auto sources = get(directory.data() + 224 + 20,4);
    need(media.read_bytes(base + heap + (sources - 2) * 32768,directory.data(),directory.size()) &&
         directory[0] == 0x85 && directory[32] == 0xc0 && get(directory.data() + 56,8) == source.wim_size,
         "exFAT stream reports the full 64-bit WIM size");
    const auto wim_cluster = get(directory.data() + 52,4);
    const auto wim_offset = (5ULL << 30) - 256;
    const auto wim_disk = heap + (wim_cluster - 2) * 32768;
    need(wim_disk == volume->data_offset(*wim),"filesystem references the original WIM bytes");
    std::array<std::uint8_t,512> expected{}, from_disk{};
    need(source.read(source.wim_start + wim_offset,expected.data(),expected.size()) &&
         media.read_bytes(base + wim_disk + wim_offset,from_disk.data(),from_disk.size()) &&
         expected == from_disk,"file data above 4 GiB is byte-exact in the exFAT partition");

    PcMachine pc(32ULL << 20);
    pc.cpu.memory.configure_qram_packed();
    QssdUefiEntry firmware(pc);
    firmware.boot(media);
    need(pc.firmware_active() && pc.cpu.is_long_mode() && pc.cpu.instructions < 96 &&
         !pc.cpu.interrupt_hook(pc.cpu,0x15) && pc.cpu.read16(0x7dfe) == 0 &&
         pc.cpu.read8(0x449) == 0 && pc.disk_reads == 0,
         "native EFI reset enters x64 without the BIOS dispatcher, BDA, or a boot sector");
    need(pc.cpu.memory.attach_readonly_media(source.iso_size,[&](auto offset,auto* target,auto count) {
        return source.read(offset,target,count);
    }),"packed QRAM attaches the unmodified ISO source after EFI reset");
    PcMotherboardC06 board(pc,nullptr,{},0,{},nullptr,{2,1},false,{},
                            PcMotherboardC06::CpuClock::Standard,&media,
                            [&](auto address,auto offset,const auto* bytes,auto count) {
        if (const auto original = media.source_offset(offset,count))
            pc.defer_media_reference(address,*original,bytes,count);
    });
    constexpr auto transfer = fixture_nvme_transfer;
    constexpr auto wim_guest_read = (5ULL << 30) - transfer;
    std::array<std::uint8_t,transfer> expected_guest{};
    need(source.read(source.wim_start + wim_guest_read,expected_guest.data(),expected_guest.size()),
         "fixture reads the WIM at an offset above 4 GiB");
    read_via_nvme(pc,board,media,media.iso_lba() + (wim_disk + wim_guest_read) / 512,expected_guest.data());
    const auto mapped = pc.cpu.memory.media_reference_pages();
    need(mapped == 63,"NVMe leaves all full DMA pages as references to the original ISO");
    const auto original = expected_guest[3584];
    pc.cpu.write8(0x32000,original ^ 0x55);
    need(pc.cpu.read8(0x32000) == (original ^ 0x55) &&
         pc.cpu.memory.media_reference_pages() == mapped - 1 &&
         source.pattern(source.wim_start + wim_guest_read + 3584) == original,
         "a guest write materializes a private page without changing the ISO");
    need(pc.cpu.halted && !pc.cpu.fault && pc.cpu.read8(0xb8000) == 'U',"UEFI starts the PE from the file tree");
    auto& cpu = pc.cpu;
    const auto bs_slot = [&](unsigned index) {
        return cpu.read64(QssdUefiServices::boot_services + 24 + index * 8);
    };
    const auto call = [&](std::uint64_t procedure,std::uint64_t a=0,std::uint64_t b=0,
                          std::uint64_t c=0,std::uint64_t d=0,std::uint64_t e=0,std::uint64_t f=0) {
        constexpr auto code=0x90000, stack=0x98000;
        const std::array<std::uint8_t,3> guest{0xff,0xd0,0xf4}; // CALL RAX; HLT
        cpu.memory.write_block(code,guest.data(),guest.size());
        cpu.write64(stack + 32,e);
        cpu.write64(stack + 40,f);
        cpu.regs[0] = procedure;
        cpu.regs[1] = a;
        cpu.regs[2] = b;
        cpu.regs[8] = c;
        cpu.regs[9] = d;
        cpu.regs[4] = stack;
        cpu.eip = code;
        cpu.halted = false;
        board.run(32);
        if (cpu.fault) throw std::runtime_error(cpu.fault->describe());
        need(cpu.halted,"guest EFI call returned");
        return cpu.regs[0];
    };
    constexpr std::uint64_t error=1ULL << 63;
    constexpr std::uint64_t out=0x40000, size=out+8, key=out+16, desc_size=out+24, version=out+32;
    constexpr std::uint64_t path=0x41000, read_buffer=0x42000, memory_map=0x45000;
    cpu.memory.write_block(path,storage_security_guid.data(),storage_security_guid.size());
    need(call(bs_slot(16),QssdUefiServices::installer_disk_handle,path,out) == (error | 3),
         "Storage Security is scoped to the USB installer");
    constexpr std::uint64_t low_loader_page=0x180000;
    cpu.write64(out,low_loader_page);
    need(!call(bs_slot(2),2,2,1,out) && cpu.read64(out)==low_loader_page &&
         !call(bs_slot(3),low_loader_page,1),"EFI leaves fixed low pages available to the boot application");
    cpu.write64(out,0x000fffff);
    need(!call(bs_slot(2),1,QssdUefiMemory::LoaderData,1,out),"EFI allocates a page below 1 MiB");
    const auto startup_page = cpu.read64(out);
    need(startup_page == QssdUefiMemory::runtime_data - QssdUefiMemory::page &&
         !call(bs_slot(3),startup_page,1),"The low allocation stays outside firmware runtime data");
    cpu.write64(out,0);
    need(call(bs_slot(2),2,QssdUefiMemory::LoaderData,1,out) == (error|9),"The null page remains reserved");
    const auto get_time = cpu.read64(QssdUefiServices::runtime_services + 24);
    need(!call(get_time,out,out+16) && cpu.read16(out)>=1900 &&
         cpu.read8(out+2)>=1 && cpu.read8(out+2)<=12 && cpu.read32(out+16)==1,
         "EFI runtime returns the UTC calendar");
    const auto set_path = [&](const char16_t* name) {
        for (unsigned i = 0;; ++i) {
            cpu.write16(path+i*2,name[i]);
            if (!name[i]) break;
        }
    };
    constexpr std::array<std::uint8_t,16> block_guid{0x21,0x5b,0x4e,0x96,0x59,0x64,0xd2,0x11,
                                                     0x8e,0x39,0x00,0xa0,0xc9,0x69,0x72,0x3b};
    cpu.memory.write_block(path,block_guid.data(),block_guid.size());
    need(!call(bs_slot(16),QssdUefiServices::volume_handle,path,out),"EFI installer exposes partition block reads");
    const auto blocks = cpu.read64(out);
    constexpr auto wim_read_bytes=1U << 20;
    constexpr auto wim_target=0x400000;
    const auto wim_read_offset = (5ULL << 30) - wim_read_bytes;
    const auto block_references = cpu.memory.media_reference_pages();
    need(!call(cpu.read64(blocks+24),blocks,1,(wim_disk+wim_read_offset)/512,wim_read_bytes,wim_target) &&
         cpu.memory.media_reference_pages() == block_references + (wim_read_bytes/4096) &&
         cpu.read8(wim_target + wim_read_bytes - 1) ==
            source.pattern(source.wim_start + wim_read_offset + wim_read_bytes - 1),
         "A one MiB EFI read preserves all original WIM pages in packed QRAM");
    std::array<std::uint8_t,16> simple_fs{0x22,0x5b,0x4e,0x96,0x59,0x64,0xd2,0x11,0x8e,0x39,0,0xa0,0xc9,0x69,0x72,0x3b};
    cpu.memory.write_block(path,simple_fs.data(),simple_fs.size());
    need(!call(bs_slot(37),path,0,out),"guest firmware locates EFI SimpleFileSystem");
    const auto fs = cpu.read64(out);
    need(!call(cpu.read64(fs + 8),fs,out),"guest firmware opens the exFAT volume");
    const auto root_handle = cpu.read64(out);
    set_path(u"\\sources\\install.wim");
    need(!call(cpu.read64(root_handle + 8),root_handle,out,path,1),"guest opens the original install.wim");
    const auto file = cpu.read64(out);
    need(!call(cpu.read64(file + 56),file,wim_offset),"guest seeks beyond 4 GiB");
    cpu.write64(size,expected.size());
    need(!call(cpu.read64(file + 32),file,size,read_buffer) && cpu.read64(size) == expected.size(),"guest reads WIM bytes");
    std::array<std::uint8_t,512> payload{};
    cpu.memory.read_block(read_buffer,payload.data(),payload.size());
    need(payload == expected,"EFI file read matches source above 4 GiB");
    const auto prior = pc.cpu.memory.media_reference_pages();
    need(!call(cpu.read64(file + 56),file,wim_guest_read),"guest resets its WIM offset");
    cpu.write64(size,4096);
    need(!call(cpu.read64(file + 32),file,size,0x74000) &&
         pc.cpu.memory.media_reference_pages() == prior + 1,
         "EFI file reads preserve QRAM references as well");
    need(call(cpu.read64(file + 40),file,size,read_buffer) == (error | 8),"UEFI media is immutable");
    need(!call(cpu.read64(file + 16),file) && !call(cpu.read64(root_handle + 16),root_handle),"guest closes file handles");
    constexpr char16_t next_path[]=u"\\EFI\\BOOT\\NEXT.EFI";
    cpu.write32(path,4U | (4U << 8) | ((4U + sizeof(next_path)) << 16));
    for (unsigned i = 0; i < sizeof(next_path) / 2; ++i) cpu.write16(path + 4 + i * 2,next_path[i]);
    cpu.write32(path + 4 + sizeof(next_path),0x0004ff7f);
    need(!call(bs_slot(22),0,1,path,0,0,out),"EFI loads a second PE32+ from the installer");
    const auto child = cpu.read64(out);
    need(call(bs_slot(23),child,size,key) == 0x4321 && cpu.read64(0x44000) == child &&
         !cpu.read64(size) && !cpu.read64(key),"EFI invokes the second image with the proper ABI and returns");
    need(!call(bs_slot(25),child),"EFI unload releases the second image");
    cpu.write64(size,0);
    need(call(bs_slot(4),size,0,key,desc_size,version) == (error|5) && cpu.read64(desc_size)==40 &&
         cpu.read32(version)==1,"UEFI memory map size negotiation");
    cpu.write64(size,4096);
    need(!call(bs_slot(4),size,memory_map,key,desc_size,version),"guest fetches the memory map");
    const auto old_key = cpu.read64(key);
    need(!call(bs_slot(5),4,7000,out),"guest allocates real EFI pool pages");
    const auto allocated = cpu.read64(out);
    need(allocated >= PcMachine::kExtendedRamStart,"Normal EFI pools preserve low startup RAM");
    need(!call(bs_slot(42),allocated,7000,0x6b) && cpu.read8(allocated + 6999) == 0x6b,
         "EFI SetMem writes in the guest");
    constexpr auto system_table=QssdUefiServices::system_table;
    constexpr auto runtime=QssdUefiServices::runtime_services;
    const auto check_crc = [&](auto address, auto bytes) {
        Bytes table(bytes);
        cpu.memory.read_block(address,table.data(),table.size());
        const auto checksum = get(table.data()+16,4);
        put(table.data()+16,0,4);
        return checksum == crc32(0,table.data(),table.size());
    };
    constexpr std::array<unsigned,7> boot_pointers{40,48,56,64,72,80,96};
    std::array<std::uint8_t,120> before_exit{}, after_stale_exit{};
    cpu.memory.read_block(system_table,before_exit.data(),before_exit.size());
    need(call(bs_slot(26),1,old_key) == (error|2),"stale memory map key rejected");
    cpu.memory.read_block(system_table,after_stale_exit.data(),after_stale_exit.size());
    need(before_exit == after_stale_exit,"stale map key leaves EFI System Table intact for the retry");
    need(!call(bs_slot(6),allocated),"guest releases firmware pages");
    cpu.write64(size,4096);
    need(!call(bs_slot(4),size,memory_map,key,desc_size,version) &&
         !call(bs_slot(26),1,cpu.read64(key)),"fresh key terminates EFI boot services");
    for (const auto offset : boot_pointers)
        need(get(before_exit.data()+offset,8) && !cpu.read64(system_table+offset),
             "successful exit clears the EFI console and BootServices pointers");
    need(cpu.read64(system_table+88)==runtime && cpu.read64(runtime+24)==get_time && check_crc(system_table,120),
         "successful exit preserves RuntimeServices and recomputes the System Table CRC");
    using reverse_windows::AcpiC06;
    using reverse_windows::HpetC06;
    using reverse_windows::PrimePciEcam;
    const auto configuration=cpu.read64(system_table+112);
    const auto rsdp=cpu.read64(configuration+16);
    const auto acpi_checksum=[&](std::uint64_t address,std::size_t bytes){
        Bytes table(bytes);
        cpu.memory.read_block(address,table.data(),table.size());
        return (std::accumulate(table.begin(),table.end(),0U)&255U)==0;
    };
    need(cpu.read64(system_table+104)==2 && cpu.read64(configuration)==0x11d3e4f18868e871ULL &&
         cpu.read64(configuration+8)==0x81883cc7800022bcULL &&
         rsdp==AcpiC06::rsdp_address && rsdp%16==0 &&
         cpu.read64(rsdp)==0x2052545020445352ULL && acpi_checksum(rsdp,20) && acpi_checksum(rsdp,36),
         "EFI ACPI 2.0 entry survives ExitBootServices and points to a valid aligned RSDP");
    const auto rsdt=cpu.read32(rsdp+16);
    const auto xsdt=cpu.read64(rsdp+24);
    need(rsdt==AcpiC06::rsdt_address && xsdt==AcpiC06::xsdt_address &&
         cpu.read32(rsdt+4)==56 && cpu.read32(xsdt+4)==76 &&
         cpu.read32(rsdt+48)==AcpiC06::mcfg_address && cpu.read64(xsdt+60)==AcpiC06::mcfg_address &&
         cpu.read32(rsdt+52)==AcpiC06::hpet_address && cpu.read64(xsdt+68)==AcpiC06::hpet_address &&
         acpi_checksum(rsdt,56) && acpi_checksum(xsdt,76),
         "UEFI exposes checksum-valid ACPI roots with both PCI Express and HPET");
    constexpr auto mcfg=AcpiC06::mcfg_address;
    need(cpu.read32(mcfg)==0x4746434d && cpu.read32(mcfg+4)==60 &&
         cpu.read64(mcfg+36)==0 && cpu.read64(mcfg+44)==PrimePciEcam::base &&
         cpu.read16(mcfg+52)==PrimePciEcam::segment &&
         cpu.read8(mcfg+54)==PrimePciEcam::start_bus && cpu.read8(mcfg+55)==PrimePciEcam::end_bus &&
         acpi_checksum(mcfg,60),
         "MCFG must publish the real ECAM segment, bus range and MMIO address");
    need(firmware.evidence().exited && firmware.evidence().file_bytes == expected.size() + 4096 &&
         firmware.evidence().unsupported == 0,"native firmware evidence records actual guest service calls");
    need(!board.attached_atapi() && board.attached_installer_nvme(),"installer is attached without ATAPI");

    constexpr std::uint64_t alias_base=0xffffa00000000000ULL, runtime_map=0x46ff0;
    const auto set_virtual = cpu.read64(runtime + 56);
    constexpr unsigned stride=40;
    unsigned map_bytes=0;
    bool low_ram_available=false, tables_reclaim=false, facs_nvs=false, smbios_nvs=false, devices_mmio=false;
    for (std::uint64_t at=memory_map; at<memory_map+cpu.read64(size); at+=stride) {
        const auto type=cpu.read32(at);
        const auto physical=cpu.read64(at+8), pages=cpu.read64(at+24);
        const auto extent=pages*QssdUefiMemory::page;
        if (physical == QssdUefiMemory::low_ram_start) {
            const auto startup_pages=(QssdUefiMemory::runtime_data-QssdUefiMemory::low_ram_start)/QssdUefiMemory::page;
            low_ram_available=type==QssdUefiMemory::Conventional && pages==startup_pages;
        }
        tables_reclaim |= type==QssdUefiMemory::AcpiReclaim && physical==AcpiC06::reclaim_start &&
            physical+extent==AcpiC06::reclaim_end;
        facs_nvs |= type==QssdUefiMemory::AcpiNvs && physical==AcpiC06::facs_address &&
            physical+extent==AcpiC06::nvs_end;
        smbios_nvs |= type==QssdUefiMemory::AcpiNvs && physical==QssdUefiMemory::smbios_data &&
            extent==QssdUefiMemory::page;
        devices_mmio |= type==QssdUefiMemory::Mmio && physical<=HpetC06::base &&
            physical+extent>=PrimePciEcam::base+PrimePciEcam::bytes;
        if (!(cpu.read64(at+32) & reverse_windows::QssdUefiMemory::runtime_attribute)) continue;
        std::array<std::uint8_t,stride> descriptor{};
        cpu.memory.read_block(at,descriptor.data(),descriptor.size());
        put(descriptor.data()+16,alias_base+get(descriptor.data()+8,8),8);
        cpu.memory.write_block(runtime_map+map_bytes,descriptor.data(),descriptor.size());
        map_bytes += stride;
    }
    need(low_ram_available,"The final EFI map publishes a free startup range below 1 MiB");
    need(tables_reclaim && facs_nvs && smbios_nvs && devices_mmio &&
         cpu.read32(AcpiC06::fadt_address+36)==AcpiC06::facs_address &&
         cpu.read64(AcpiC06::fadt_address+132)==AcpiC06::facs_address,
         "EFI map reserves ACPI tables, separate FACS NVS and HPET/ECAM even beyond installed RAM");
    need(map_bytes == 2 * stride,"EFI reports both runtime code and runtime data to the loader");
    need(call(set_virtual,stride,stride,1,runtime_map) == (error|17) &&
         !firmware.evidence().runtime_virtual && cpu.read64(runtime+24) == get_time,
         "EFI rejects an incomplete runtime map before changing any pointers");
    need(call(set_virtual,map_bytes,stride,1,alias_base+runtime_map) == (error|2) &&
         !firmware.evidence().runtime_virtual,"EFI rejects an unmapped descriptor buffer");
    cpu.write64(0x1000 + ((alias_base >> 39) & 511) * 8,0x5003);
    cpu.write64(0x5000,0x6003);
    cpu.write64(0x6000,0x83); // High virtual mapping of the low physical 2 MiB.
    cpu.memory.invalidate_page_tables();
    need(!call(set_virtual,map_bytes,stride,1,alias_base+runtime_map) && firmware.evidence().runtime_virtual &&
         firmware.evidence().runtime_descriptors == 2,"EFI applies a complete runtime virtual map");
    need(cpu.read64(QssdUefiServices::system_table + 88) == alias_base + runtime &&
         cpu.read64(runtime+24) == alias_base + get_time && cpu.read64(runtime+56) == set_virtual,
         "Runtime functions and data relocate while SetVirtualAddressMap keeps its physical entry");
    need(check_crc(QssdUefiServices::system_table,120) && check_crc(runtime,136),"EFI updates both table CRCs");
    const auto smbios=cpu.read64(configuration+40);
    need(cpu.read64(system_table+112)==alias_base+configuration && smbios==QssdUefiMemory::smbios_data &&
         cpu.read64(smbios+16)==reverse_windows::QssdUefiSmbios::structures && acpi_checksum(smbios,24),
         "SetVirtualAddressMap must leave both SMBIOS physical addresses intact");
    cpu.write64(out,0);
    need(!call(cpu.read64(runtime+24),alias_base+out,alias_base+out+16) && cpu.read16(out)>=1900,
         "The virtual runtime thunk writes through the guest page tables");
    need(call(set_virtual,map_bytes,stride,1,runtime_map) == (error|3),"EFI rejects a second virtual map");
    check_runtime_on_secondary(pc,board,firmware,cpu.read64(runtime+24));
    std::cout << "QSSD_UEFI_RUNTIME_MAP_PASS descriptors=2 reject_incomplete=1 crc=1 virtual_get_time=1\n";
}
class UsbGuest {
public:
    static constexpr auto bar = QssdUsb3Installer::initial_bar;
    static constexpr unsigned event_ring=0x22000, response=0x29000, data=0x40000, tag=0xdecafbad;
    static constexpr unsigned success=1, short_packet=13;
    using Cdb = std::array<std::uint8_t,16>;

    UsbGuest(PcMachine& pc,PcMotherboardC06& board) : cpu_(pc.cpu),board_(board) {
        const auto select = [&](unsigned reg,unsigned device=QssdUsb3Installer::pci_device) {
            need(cpu_.out_hook(0xcf8,4,0x80000000U | (device << 11) | reg),"PCI config select");
        };
        select(8);
        need(cpu_.in_hook(0xcfc,4).value_or(0) >> 8 == QssdUsb3Installer::pci_class,"PCI xHCI class");
        select(0x60);
        need(cpu_.out_hook(0xcfc,1,0) && cpu_.in_hook(0xcfc,1) == 0x30,
             "PCI reports a read-only USB 3.0 serial bus release number");
        select(0,QssdNvmeInstaller::pci_device);
        need(cpu_.in_hook(0xcfc,4).value_or(0) == UINT32_MAX,"USB installer exposes no NVMe function");
        select(0x10);
        need(cpu_.out_hook(0xcfc,4,UINT32_MAX) &&
             cpu_.in_hook(0xcfc,4).value_or(0) == ~(QssdUsb3Installer::bar_bytes - 1U) &&
             cpu_.out_hook(0xcfc,4,bar),"PCI probes xHCI BAR");
        select(4);
        need(cpu_.out_hook(0xcfc,2,6),"Enable PCI MMIO and bus master");
        select(0x54);
        need(cpu_.out_hook(0xcfc,4,0xfee00000),"MSI address");
        select(0x58);
        need(cpu_.out_hook(0xcfc,2,0x51),"MSI vector");
        select(0x50);
        need(cpu_.out_hook(0xcfe,2,1),"MSI enable");
        cpu_.write32(PcMachine::kLocalApicAddress + 0xf0,0x1ff);
        need(!(cpu_.read16(reverse_windows::AcpiC06::fadt_address + 109) & 8),"ACPI permits xHCI MSI");
        need(cpu_.read32(bar + 0x3000) == 0x03000002 && ((cpu_.read32(bar + 0x440) >> 10) & 15) == 4,
             "USB 3.0 protocol and SuperSpeed port");
        constexpr unsigned port_status=0x440, connected=1U, enabled=1U << 1, reset=1U << 4,
            power=1U << 9, csc=1U << 17, wrc=1U << 19, prc=1U << 21, warm_reset=1U << 31;
        constexpr unsigned attached = power | connected | enabled;
        need(!(cpu_.read32(bar + 0x10) & (1U << 3)),"The xHCI port is always powered");
        reg(port_status,csc);
        need((cpu_.read32(bar + port_status) & (attached | csc)) == attached,
             "Acknowledging CSC without PP preserves the medium and clears CSC");
        reg(0x40,2);
        need(cpu_.read32(bar + 0x44) == 1,"Reset stops xHCI without losing PCI configuration");
        cpu_.write64(0x21000,event_ring);
        cpu_.write32(0x21008,16);
        cpu_.write64(0x26008,0x28000);
        cpu_.write64(bar + 0x58,command_ring | 1);
        cpu_.write64(bar + 0x70,0x26000);
        reg(0x78,1);
        reg(0x2028,1);
        cpu_.write64(bar + 0x2030,0x21000);
        cpu_.write64(bar + 0x2038,event_ring);
        reg(0x2020,2);
        reg(0x40,5);
        need(take(34,success) == (1U << 24) && board_.interrupt_state().pending == 0x51,
             "Port connection event delivered through LAPIC MSI");
        reg(port_status,power | csc | reset);
        need(take(34,success) == (1U << 24) && (cpu_.read32(bar + port_status) & (wrc | prc)) == prc,
             "SuperSpeed root port completes reset");
        reg(port_status,prc);
        reg(port_status,warm_reset | power);
        need(take(34,success) == (1U << 24) &&
             (cpu_.read32(bar + port_status) & (warm_reset | reset | wrc | prc)) == (wrc | prc),
             "SuperSpeed port warm reset publishes both completion bits with the event");
        reg(port_status,prc);
        need((cpu_.read32(bar + port_status) & (wrc | prc)) == wrc,"PRC can be acknowledged separately");
        reg(port_status,wrc);
        need((cpu_.read32(bar + port_status) & (attached | wrc | prc)) == attached,
             "WRC can be acknowledged separately without disturbing the port");
        command(9,0,0);
        for (const auto request : {2U,4U}) {
            need(cpu_.read32(bar + 0x58) == 8,"The command ring is running after a doorbell");
            reg(0x58,request);
            need(cpu_.read32(bar + 0x58) == 0 && take(33,24) == command_ring + commands_ * 16,
                 "Command Stop and idle Command Abort publish the stopped dequeue pointer");
            command(23,0,0); // No Op starts at the saved dequeue pointer.
        }
        cpu_.write32(0x27004,3);
        cpu_.write32(0x27020,(1U << 27) | (4U << 20));
        cpu_.write32(0x27024,1U << 16);
        endpoint_context(1,4,512);
        command(11,0x27000);
        need(cpu_.read32(0x2800c) == 0x10000001,"Address Device writes guest slot state");
    }

    void configure_storage() {
        constexpr unsigned get_descriptor=6;
        control({0x80,get_descriptor,0,1,0,0,18,0});
        need(cpu_.read16(response + 2) == 0x0300 && cpu_.read8(response + 7) == 9,
             "USB 3.0 device descriptor and 512-byte EP0");
        control({0x80,get_descriptor,0,2,0,0,255,0},short_packet);
        need(cpu_.read16(response + 2) == 44 && cpu_.read8(response + 16) == 0x50 &&
             cpu_.read16(response + 22) == 1024 && cpu_.read8(response + 26) == 0x30,
             "SCSI BOT interface with SuperSpeed bulk endpoint and companion");
        control({0x80,get_descriptor,0,15,0,0,22,0});
        need(cpu_.read16(response + 16) == 8,"BOS advertises SuperSpeed");
        cpu_.write32(0x27004,13);
        endpoint_context(2,2,1024);
        endpoint_context(3,6,1024);
        command(12,0x27000);
        need(cpu_.read32(0x2800c) == 0x18000001,"xHCI configures both bulk endpoints");
        control({0,9,1,0,0,0,0,0});
        control({0xa1,0xfe,0,0,0,0,1,0});
        need(cpu_.read8(response) == 0,"Mass storage reports one LUN");
    }

    void split_control_stages() {
        constexpr unsigned second_buffer = response + 0x100;
        constexpr std::uint64_t data_event = 0x123456789abcdef0ULL, status_event = 0xfedcba9876543210ULL;
        constexpr unsigned chain = 1U << 4, ioc = 1U << 5, direction_in = 1U << 16;
        const std::array<std::uint8_t,8> setup{0x80,6,0,1,0,0,25,0};
        cpu_.write8(second_buffer + 11,0xff);
        const auto setup_trb = enqueue(1,2,get(setup.data(),8),8,(1U << 6) | (3U << 16) | ioc);
        guest_ring(1);
        need(take(32,success,1) == setup_trb,"Control Setup completes before Data is available");

        enqueue(1,3,response,7,direction_in | chain);
        enqueue(1,1,second_buffer,18,chain);
        enqueue(1,7,data_event,0,ioc);
        guest_ring(1);
        need(take(32,short_packet,1,true) == data_event && event_bytes_ == 18,
             "Scatter control data reports the short descriptor in its own Event Data completion");
        need(cpu_.read16(response + 2) == 0x0300 && cpu_.read8(second_buffer) == 9 &&
             cpu_.read8(second_buffer + 10) == 1 && cpu_.read8(second_buffer + 11) == 0xff,
             "Control descriptor crosses DMA buffers without copying the untransferred bytes");

        const auto previous_events = board_.attached_installer_usb3()->evidence().transfer_events;
        enqueue(1,4,0,0,chain);
        guest_ring(1);
        need(board_.attached_installer_usb3()->evidence().transfer_events == previous_events,
             "Control Status waits for its chained Event Data to be made available");
        enqueue(1,7,status_event,0,ioc);
        guest_ring(1);
        need(take(32,success,1,true) == status_event && event_bytes_ == 0,
             "Control Status reports its own cookie and zero data after the short Data Stage");
    }

    void wrapper(std::uint32_t size,bool input,const Cdb& cdb,unsigned length,unsigned address=0x2a000) {
        std::array<std::uint8_t,31> usb{};
        put(usb.data(),0x43425355,4); put(usb.data() + 4,tag,4); put(usb.data() + 8,size,4);
        usb[12] = input ? 0x80 : 0; usb[14] = length;
        std::copy(cdb.begin(),cdb.end(),usb.begin() + 15);
        cpu_.memory.write_block(address,usb.data(),usb.size());
        bulk(2,address,usb.size());
    }

    void bulk(unsigned endpoint,unsigned address,unsigned length) {
        const auto trb = enqueue(endpoint,1,address,length,1U << 5);
        guest_ring(endpoint);
        need(take(32,success,endpoint) == trb && event_bytes_ == 0,"Bulk transfer completes the whole TRB");
    }

    void scatter_read(std::initializer_list<std::pair<unsigned,unsigned>> buffers,
                      unsigned completed,unsigned completion=success) {
        constexpr unsigned event_data = 0xabcdef0;
        for (const auto& [address,length] : buffers) enqueue(3,1,address,length,1U << 4);
        enqueue(3,7,event_data,0,1U << 5);
        guest_ring(3);
        need(take(32,completion,3,true) == event_data && event_bytes_ == completed,
             "Chained TRBs report completed bytes with Event Data");
    }

    void bulk_noop() {
        const auto address = enqueue(3,8,0,0,1U << 5);
        guest_ring(3);
        need(take(32,success,3) == address && event_bytes_ == 0,"Bulk No-op completes without consuming BOT data");
    }
    void reinterrupt_unconsumed_event() {
        const auto interrupts = [&] { return board_.attached_installer_usb3()->evidence().interrupts; };
        const auto before = interrupts();
        const auto first = enqueue(3,8,0,0,1U << 5);
        guest_ring(3);
        need(interrupts() == before + 1,"First transfer event signals MSI");
        reg(0x44,8);
        reg(0x2020,3);
        const auto second = enqueue(3,8,0,0,1U << 5);
        guest_ring(3);
        need(interrupts() == before + 1,"A busy event handler coalesces the second MSI");
        need(take(32,success,3) == first,"The handler consumes the first event");
        need(interrupts() == before + 2,"Clearing EHB reasserts MSI for the queued event");
        need(take(32,success,3) == second,"The handler consumes the remaining event");
        need(interrupts() == before + 2 && !(cpu_.read32(bar + 0x2038) & 8),
             "Clearing EHB with a drained ring does not generate another MSI");
    }
    void zero_length_bulk_in() {
        const auto address = enqueue(3,1,UINT64_MAX,0,(1U << 5) | (1U << 6));
        guest_ring(3);
        need(take(32,success,3) == address && event_bytes_ == 0,
             "A zero-length Bulk TRB ignores its data buffer and Immediate Data flag");
    }

    void short_scatter_with_events() {
        constexpr unsigned chain = 1U << 4, ioc = 1U << 5;
        constexpr std::uint64_t intermediate = 0x1122334455667788ULL, last = 0x8877665544332211ULL;
        enqueue(3,1,data,32768,chain);
        enqueue(3,7,intermediate,0,chain | ioc);
        enqueue(3,1,data + 65536,65536,chain);
        enqueue(3,7,last,0,ioc);
        guest_ring(3);
        need(take(32,success,3,true) == intermediate && event_bytes_ == 32768,
             "Intermediate Bulk Event Data reports the first fragment");
        need(take(32,short_packet,3,true) == last && event_bytes_ == 32768,
             "Final Bulk Event Data reports the short second fragment without accumulated bytes");
    }

    void invalid_destination(unsigned address) {
        enqueue(3,1,data,32768,1U << 4);
        const auto invalid = enqueue(3,1,address,32768,1U << 5);
        guest_ring(3);
        need(take(32,2,3) == invalid && event_bytes_ == 32768,
             "USB DMA errors report the failing TRB and exact residue");
    }

    void status(unsigned expected=0,unsigned residue=0) {
        bulk(3,response,13);
        need(cpu_.read32(response) == 0x53425355 && cpu_.read32(response + 4) == tag &&
             cpu_.read32(response + 8) == residue && cpu_.read8(response + 12) == expected,
             "SCSI command status wrapper and residue");
    }

    unsigned events() const noexcept { return events_; }

private:
    static constexpr unsigned command_ring=0x20000;
    static constexpr std::array<unsigned,4> rings{0,0x23000,0x24000,0x25000};
    cosmic_pc::Cpu& cpu_;
    PcMotherboardC06& board_;
    std::array<unsigned,4> tail_{};
    unsigned commands_ = 0, events_ = 0, event_bytes_ = 0;

    void reg(unsigned offset,std::uint32_t word) {
        need(cpu_.mmio_write32_hook(bar + offset,word).value_or(false),"Guest xHCI MMIO register");
    }
    void trb(unsigned address,unsigned type,std::uint64_t param,unsigned length,unsigned flags) {
        cpu_.write64(address,param);
        cpu_.write32(address + 8,length);
        cpu_.write32(address + 12,1 | (type << 10) | flags);
    }
    unsigned enqueue(unsigned endpoint,unsigned type,std::uint64_t param,unsigned length,unsigned flags=0) {
        const auto address = rings[endpoint] + 16 * tail_[endpoint]++;
        trb(address,type,param,length,flags);
        return address;
    }
    void guest_ring(unsigned endpoint) {
        constexpr unsigned code_address=0x91000;
        std::array<std::uint8_t,16> code{0x48,0xb8,0,0,0,0,0,0,0,0,0xc7,0x00,0,0,0,0};
        put(code.data() + 2,bar + (endpoint ? 0x1004 : 0x1000),8);
        put(code.data() + 12,endpoint,4);
        cpu_.memory.write_block(code_address,code.data(),code.size());
        const auto ip = cpu_.eip, ax = cpu_.regs[cosmic_pc::Cpu::EAX];
        const auto halted = cpu_.halted;
        cpu_.eip = code_address;
        cpu_.halted = false;
        board_.run(2);
        if (cpu_.fault) throw std::runtime_error(cpu_.fault->describe());
        need(cpu_.eip == code_address + code.size(),"AMD64 guest wrote the xHCI doorbell");
        cpu_.eip = ip;
        cpu_.regs[cosmic_pc::Cpu::EAX] = ax;
        cpu_.halted = halted;
    }
    std::uint64_t take(unsigned type,unsigned completion,unsigned endpoint=0,bool event_data=false) {
        const auto address = event_ring + (events_ % 16) * 16;
        const auto control = cpu_.read32(address + 12);
        const auto status = cpu_.read32(address + 8);
        need((control & 1) == (1U ^ ((events_ / 16) & 1)) && (control >> 10 & 63) == type,
             "Event ring reports correct TRB type and cycle");
        need(status >> 24 == completion && (control >> 16 & 31) == endpoint &&
             (type != 32 || bool(control & 4) == event_data),"xHCI completion status and endpoint");
        const auto parameter = cpu_.read64(address);
        event_bytes_ = status & 0xffffff;
        ++events_;
        reg(0x44,24);
        reg(0x2020,3);
        cpu_.write64(bar + 0x2038,(event_ring + (events_ % 16) * 16) | 8U);
        return parameter;
    }
    void command(unsigned type,std::uint64_t parameter,unsigned slot=1) {
        const auto address = command_ring + commands_++ * 16;
        trb(address,type,parameter,0,slot << 24);
        guest_ring(0);
        need(take(33,success) == address,"xHCI command completion points to submitted TRB");
    }
    void endpoint_context(unsigned dci,unsigned type,unsigned packet) {
        const auto ctx = 0x27000 + (dci + 1) * 32;
        cpu_.write32(ctx + 4,(packet << 16) | (type << 3) | (3U << 1));
        cpu_.write64(ctx + 8,rings[dci] | 1);
    }
    void control(std::array<std::uint8_t,8> setup,unsigned completion=success) {
        const auto length = get(setup.data() + 6,2);
        enqueue(1,2,get(setup.data(),8),8,(1U << 6) | (length ? 3U << 16 : 0U));
        if (length) enqueue(1,3,response,length,1U << 16);
        const auto status = enqueue(1,4,0,0,(1U << 5) | (length ? 0 : 1U << 16));
        guest_ring(1);
        need(take(32,completion,1) == status,"xHCI Control Transfer reached status stage");
    }
};

void check_uefi_console_input() {
    PcMachine pc(32ULL << 20);
    QssdUefiEntry firmware(pc);
    firmware.self_test();
    auto& cpu = pc.cpu;
    const auto table = QssdUefiServices::system_table;
    const auto input = cpu.read64(table + 48);
    need(cpu.read64(table + 40) == QssdUefiServices::console_handle &&
         input == QssdUefiServices::console_input,"EFI system table supplies ConsoleInHandle and ConIn");
    const auto thunk = [&](unsigned id) { return cpu.read64(QssdUefiServices::boot_services + 24 + 8 * id); };
    const auto run = [&](std::uint64_t method,std::uint64_t a,std::uint64_t b=0,std::uint64_t c=0,std::uint64_t d=0) {
        constexpr unsigned code=0x90000, stack=0x98000;
        const std::array<std::uint8_t,3> guest{0xff,0xd0,0xf4};
        cpu.memory.write_block(code,guest.data(),guest.size());
        cpu.regs[0]=method; cpu.regs[1]=a; cpu.regs[2]=b; cpu.regs[8]=c; cpu.regs[9]=d; cpu.regs[4]=stack;
        cpu.eip=code; cpu.halted=false;
        pc.run(64);
        if (cpu.fault) throw std::runtime_error(cpu.fault->describe());
        return cpu.regs[0];
    };
    constexpr unsigned buffer=0x60000, event_address=0x60008, index=0x60010;
    constexpr std::uint64_t not_ready=0x8000'0000'0000'0006ULL;
    firmware.key('X',0x2d);
    need(!run(cpu.read64(input),input,0) && firmware.evidence().keyboard_resets == 1,
         "EFI guest calls ConIn.Reset through the function pointer");
    need(run(cpu.read64(input+8),input,buffer) == not_ready,"Reset clears queued text input");
    const auto event = cpu.read64(input+16);
    need(event && run(thunk(12),event) == not_ready,"Unsignaled WaitForKey event");
    cpu.write64(event_address,event);
    cpu.write64(index,23);
    run(thunk(9),1,event_address,index);
    need(pc.waiting_key && !cpu.halted && cpu.read64(index) == 23,"WaitForEvent yields the virtual CPU");
    firmware.key(0,0xe048);
    pc.run(64);
    need(!pc.waiting_key && cpu.halted && cpu.regs[0] == 0 && cpu.read64(index) == 0,
         "Input completes the suspended EFI call");
    need(!run(thunk(12),event) && !run(cpu.read64(input+8),input,buffer) && cpu.read32(buffer) == 1,
         "The arrow reaches the guest as an EFI scan code");
    firmware.key('X',0x2d);
    need(!run(cpu.read64(input+8),input,buffer) && cpu.read32(buffer) == ('X' << 16) &&
         firmware.evidence().keyboard_reads == 2,"EFI text input returns a Unicode character");

    constexpr auto guid_address = 0x60100, protocol_address = 0x60110, data = 0x60120;
    const auto locate = [&](const std::array<std::uint8_t,16>& guid) {
        cpu.memory.write_block(guid_address,guid.data(),guid.size());
        need(!run(thunk(37),guid_address,0,protocol_address),"LocateProtocol returns virtual firmware interface");
        return cpu.read64(protocol_address);
    };
    const auto extended = locate({0x34,0x75,0x9e,0xdd,0x62,0x77,0x98,0x46,0x8c,0x14,0xf5,0x85,0x17,0xa6,0x25,0xaa});
    firmware.key(0,0x2a,true);
    firmware.key('X',0x2d,true);
    need(!run(cpu.read64(extended+8),extended,data) && cpu.read32(data)==('X'<<16) &&
         cpu.read32(data+4)==0x80000002U && cpu.read8(data+8)==0x80,"Extended input includes modifier and toggle state");
    firmware.key(0,0x2a,false);
    firmware.key('x',0x2d,true);
    need(!run(cpu.read64(extended+8),extended,data) && cpu.read32(data+4)==0x80000000U,
         "Key release clears the virtual EFI modifier");

    const auto output=cpu.read64(table+64);
    need(!run(cpu.read64(output+24),output,0,data,data+8) && cpu.read64(data)==80 && cpu.read64(data+8)==25,
         "Text QueryMode returns the real 80 by 25 VGA console");
    need(!run(cpu.read64(output+56),output,4,2),"Text console cursor position is writable");
    cpu.write16(data,'A'); cpu.write16(data+2,0);
    need(!run(cpu.read64(output+8),output,data) && cpu.read16(0xb8000+(80*2+4)*2)==0x0741,
         "Text console renders at the requested cursor");

#if defined(__linux__)
    const auto rng = locate({0xa5,0xbc,0x52,0x31,0xde,0xea,0x3d,0x43,0x86,0x2e,0xc0,0x1c,0xdc,0x29,0x1f,0x44});
    constexpr auto small=0x8000'0000'0000'0005ULL;
    cpu.write64(buffer,0);
    need(run(cpu.read64(rng),rng,buffer,0)==small && cpu.read64(buffer)==16,
         "RNG reports the required algorithm buffer size");
    need(!run(cpu.read64(rng),rng,buffer,guid_address),"RNG returns the supported host algorithm GUID");
    need(!run(cpu.read64(rng+8),rng,0,32,data) && !run(cpu.read64(rng+8),rng,guid_address,32,data+32),
         "RNG fills buffers by explicit and default algorithms");
    std::array<std::uint8_t,64> randomness{};
    cpu.memory.read_block(data,randomness.data(),randomness.size());
    need(!std::equal(randomness.begin(),randomness.begin()+32,randomness.begin()+32),
         "Independent EFI RNG requests return fresh bytes");
#else
    constexpr auto small=0x8000'0000'0000'0005ULL;
#endif

    const auto boot_mode = locate({0x46,0x49,0x46,0xbe,0x87,0x97,0xeb,0x4f,0xbd,0x71,0x14,0xc1,0xc5,0x2d,0x69,0xd1});
    need(cpu.read32(boot_mode)==0x10000,"EFI reports the boot mode protocol ABI revision");
    cpu.write32(data,7); cpu.write32(data+4,0);
    need(run(cpu.read64(boot_mode+16),boot_mode,data,data+4,0)==small && cpu.read32(data+4)==1,
         "Boot mode profile probe reports the capacity for an empty UTF-16 string");
    cpu.write16(data+8,1);
    need(!run(cpu.read64(boot_mode+16),boot_mode,data,data+4,data+8) &&
         cpu.read32(data)==0 && cpu.read32(data+4)==1 && cpu.read16(data+8)==0,
         "Prime reports its normal OS boot mode and empty profile");
    need(!run(cpu.read64(boot_mode+8),boot_mode,data,0,0),"Setting the supported Full OS boot mode succeeds");
    cpu.write32(data,1);
    need(run(cpu.read64(boot_mode+8),boot_mode,data,0,0)==0x8000'0000'0000'0002ULL,
         "Prime does not activate an unavailable manufacturing mode");
    std::cout << "QSSD_UEFI_CONSOLE_INPUT_PASS reset=1 wait=1 scan=1 unicode=1 extended=1 text=1 boot_mode=1\n";
}

void check_usb3_link_features(QssdInstallerMedia& media) {
    reverse_windows::QssdUsbStorage storage(media);
    std::array<std::uint8_t,18> reply{};
    const auto request = [&](std::uint8_t type,std::uint8_t code,std::uint16_t value=0,
                             std::uint16_t index=0,std::uint16_t length=0) {
        std::array<std::uint8_t,8> setup{type,code};
        put(setup.data() + 2,value,2);
        put(setup.data() + 4,index,2);
        put(setup.data() + 6,length,2);
        return storage.control(setup,reply.data(),length);
    };
    const auto status = [&](unsigned expected) {
        const auto result = request(0x80,0,0,0,2);
        return !result.stall && result.bytes == 2 && reply[0] == expected && reply[1] == 0;
    };
    need(status(1) && request(0,3,48).stall && request(0,1,49).stall,
         "An unconfigured SuperSpeed device cannot change U1 or U2 permission");
    need(!request(0,9,1).stall && !request(0,3,48).stall && status(5) &&
         !request(0,3,49).stall && status(13),"Set Feature enables each link permission in Device Status");
    need(request(0,1,48,1).stall && request(0,1,49,0,1).stall && request(1,1,49).stall &&
         request(0,3,50).stall && status(13),"Invalid link feature requests preserve existing permissions");
    need(!request(0x21,0xff).stall && status(13),"A Bulk-Only Transport reset preserves USB link permissions");
    need(!request(0,1,48).stall && status(9) && !request(0,1,49).stall && status(1),
         "Clear Feature only disables the selected link permission");
    need(!request(0,3,49).stall && !request(0,9,0).stall && status(1) && request(0,3,49).stall,
         "Deconfiguration clears the link permissions");
    need(!request(0,9,1).stall && !request(0,3,48).stall && status(5),"Configuration permits link features again");
    storage.reset();
    need(status(1) && request(0,3,48).stall,"Reset clears configuration and link permissions");
    need(request(0x80,6,0x03ee,0,18).stall,"Absent Microsoft OS string descriptor still reports STALL");
}

void check_usb3_installer() {
    check_uefi_console_input();
    const UdfInstaller source;
    QssdInstallerMedia media(source.iso_size,[&](auto offset,auto* into,auto count) {
        return source.read(offset,into,count);
    });
    check_usb3_link_features(media);
    check_gpt(media);
    PcMachine pc(32ULL << 20);
    pc.cpu.memory.configure_qram_packed();
    QssdUefiEntry firmware(pc);
    firmware.boot(media,true);
    need(pc.firmware_active() && pc.cpu.is_long_mode() && pc.cpu.read8(0x81120 + 17) == 6 &&
         pc.cpu.read32(0x81120 + 18) == 0x00060503 && pc.cpu.read8(0x81304) == 1,
         "UEFI exposes the removable USB device path");
    need(pc.cpu.memory.attach_readonly_media(source.iso_size,[&](auto offset,auto* into,auto count) {
        return source.read(offset,into,count);
    }),"QRAM uses the original ISO file");
    PcMotherboardC06 board(pc,nullptr,{},0,{},nullptr,{},false,{},PcMotherboardC06::CpuClock::Standard,&media,
                           [&](auto target,auto offset,const auto* bytes,auto count) {
        if (const auto original = media.source_offset(offset,count))
            pc.defer_media_reference(target,*original,bytes,count);
    },true);
    need(board.attached_installer_usb3() && !board.attached_atapi() && !board.attached_installer_nvme(),
         "The installer has a single USB 3.0 transport");
    board.run(1024);
    need(pc.cpu.halted && !pc.cpu.fault && pc.cpu.read8(0xb8000) == 'U',"Native AMD64 UEFI installer ran");
    UsbGuest guest(pc,board);
    guest.split_control_stages();
    guest.configure_storage();
    guest.reinterrupt_unconsumed_event();

    UsbGuest::Cdb capacity{0x25};
    guest.wrapper(8,true,capacity,10);
    guest.bulk(3,UsbGuest::response,8);
    const auto read_be = [&](unsigned address,unsigned bytes) {
        std::uint64_t value = 0;
        for (unsigned i = 0; i < bytes; ++i) value = (value << 8) | pc.cpu.read8(address + i);
        return value;
    };
    need(read_be(UsbGuest::response,4) == media.sectors() - 1 && read_be(UsbGuest::response + 4,4) == 512,
         "SCSI sees the projected disk with 512-byte blocks");
    guest.status();

    UsbGuest::Cdb format_capacities{0x23,0,0,0,0,0,0,0,12,0};
    guest.wrapper(12,true,format_capacities,10);
    guest.bulk(3,UsbGuest::response,12);
    need(read_be(UsbGuest::response,4) == 8 && read_be(UsbGuest::response + 4,4) == media.sectors() &&
         pc.cpu.read8(UsbGuest::response + 8) == 2 && read_be(UsbGuest::response + 9,3) == 512,
         "SCSI reports only the current formatted, 512-byte capacity");
    guest.status();
    format_capacities[8] = 4;
    guest.wrapper(4,true,format_capacities,10);
    guest.bulk(3,UsbGuest::response,4);
    need(read_be(UsbGuest::response,4) == 8,"Truncated format capacities preserves the descriptor list length");
    guest.status();

    UsbGuest::Cdb security_in{0xa2,0,0,0,0,0,0,0,0,9};
    guest.wrapper(9,true,security_in,12);
    guest.bulk(3,UsbGuest::response,9);
    need(read_be(UsbGuest::response,8) == 1 && pc.cpu.read8(UsbGuest::response + 8) == 0,
         "USB Security Protocol In reports only Security Protocol Information");
    guest.status();
    security_in[3] = 1;
    security_in[9] = 4;
    guest.wrapper(4,true,security_in,12);
    guest.bulk(3,UsbGuest::response,4);
    need(pc.cpu.read32(UsbGuest::response) == 0,"The USB certificate page reports no certificates");
    guest.status();

    const auto file = media.files().find(u"\\SOURCES\\INSTALL.WIM");
    need(file.has_value(),"UDF installer file");
    constexpr unsigned read_bytes = 65536, large_read = 4 * read_bytes;
    constexpr auto above_4gib = (5ULL << 30) - large_read;
    const auto offset = media.iso_lba() * 512 + media.filesystem()->data_offset(*file) + above_4gib;
    const auto lba = offset / 512;
    UsbGuest::Cdb read16{0x88};
    for (unsigned i = 0; i < 8; ++i) read16[9 - i] = lba >> (8 * i);
    read16[13] = read_bytes / 512;
    Bytes expected(read_bytes), actual(read_bytes);
    need(source.read(source.wim_start + above_4gib,expected.data(),expected.size()),"Read original WIM fixture");
    const auto source_reads = media.source_reads();
    std::vector<reverse_windows::PrimeStorageTraceEvent> dma_trace;
    board.set_storage_trace([&](const auto& event) {
        if (event.xhci_buffer_offset) dma_trace.push_back(event);
    });
    constexpr unsigned crossing_buffer = 0x4f000, crossing_wrapper = 0x6fff0;
    guest.wrapper(read_bytes,true,read16,16,crossing_wrapper);
    guest.zero_length_bulk_in();
    guest.bulk(3,crossing_buffer,read_bytes);
    guest.status();
    pc.cpu.memory.read_block(crossing_buffer,actual.data(),actual.size());
    need(actual == expected && media.source_reads() == source_reads + 1,
         "A crossing 64 KiB buffer completes as one Bulk transaction and original ISO read");
    need(pc.cpu.memory.media_reference_pages() == 16,"USB DMA preserves the 16 QRAM ISO reference pages");
    pc.cpu.write8(crossing_buffer,expected[0] ^ 0x55);
    need(pc.cpu.read8(crossing_buffer) == (expected[0] ^ 0x55) && pc.cpu.memory.media_reference_pages() == 15,
         "Guest writes materialize a private QRAM page");
    guest.wrapper(read_bytes,true,read16,16);
    guest.scatter_read({{UsbGuest::data,32768},{UsbGuest::data + 65536,32768}},read_bytes);
    guest.status();
    pc.cpu.memory.read_block(UsbGuest::data,actual.data(),32768);
    pc.cpu.memory.read_block(UsbGuest::data + 65536,actual.data() + 32768,32768);
    need(actual == expected && media.source_reads() == source_reads + 3,
         "Two separate DMA buffers receive the exact source bytes");

    auto large_cdb = read16;
    large_cdb[12] = 2; large_cdb[13] = 0;
    constexpr std::array<unsigned,4> destinations{0x200000,0x280000,0x240000,0x2a0000};
    Bytes large_expected(large_read), large_actual(large_read);
    need(source.read(source.wim_start + above_4gib,large_expected.data(),large_read),
         "Read the original WIM range above 4 GiB");
    guest.wrapper(large_read,true,large_cdb,16);
    guest.scatter_read({{destinations[0],read_bytes},{destinations[1],read_bytes},
                        {destinations[2],read_bytes},{destinations[3],read_bytes}},large_read);
    guest.status();
    for (std::size_t n = 0; n < destinations.size(); ++n)
        pc.cpu.memory.read_block(destinations[n],large_actual.data() + n * read_bytes,read_bytes);
    need(large_actual == large_expected && media.source_reads() == source_reads + 7,
         "Four separate DMA buffers deliver an exact 256 KiB");

    guest.wrapper(read_bytes + 32768,true,read16,16);
    guest.bulk_noop();
    guest.short_scatter_with_events();
    guest.status(0,32768);

    UsbGuest::Cdb write10{0x2a,0,0,0,0,0,0,0,1};
    guest.wrapper(512,false,write10,10);
    guest.bulk(2,UsbGuest::data,512);
    guest.status(1,512);
    UsbGuest::Cdb request_sense{3,0,0,0,18};
    guest.wrapper(18,true,request_sense,6);
    guest.bulk(3,UsbGuest::response,18);
    need(pc.cpu.read8(UsbGuest::response + 2) == 7 && pc.cpu.read8(UsbGuest::response + 12) == 0x27,
         "The USB installer rejects writes with SCSI data-protect status");
    guest.status();

    const auto stats = board.attached_installer_usb3()->evidence();
    need(stats.configured && stats.addressed && stats.running && stats.reads == 9 &&
         stats.bytes == large_read + 3 * read_bytes &&
         stats.errors == 1 && stats.controller_errors == 0 && stats.interrupts + 1 >= guest.events() && guest.events() > 16,
         "USB telemetry, MSI delivery and event ring wrap");
    guest.wrapper(read_bytes,true,read16,16);
    constexpr unsigned outside_ram = (32U << 20) - 8192;
    constexpr std::uint32_t sentinel = 0x5a765432;
    pc.cpu.write32(outside_ram,sentinel);
    guest.invalid_destination(outside_ram);
    const auto failed = board.attached_installer_usb3()->evidence();
    need(failed.reads == stats.reads + 1 && failed.bytes == stats.bytes + 32768 && failed.controller_errors == 1 &&
         pc.cpu.read32(outside_ram) == sentinel,"A USB DMA range extending past RAM is rejected before its first copy or read");
    board.set_storage_trace({});
    need(dma_trace.size() == 3 && std::string_view(dma_trace[0].phase) == "bulk-boundary-buffer" &&
         dma_trace[0].unit == 2 && dma_trace[0].detail == 31 && dma_trace[0].xhci_buffer_offset == 0xfff0 &&
         std::string_view(dma_trace[1].phase) == "bulk-boundary-buffer" && dma_trace[1].unit == 3 &&
         dma_trace[1].detail == read_bytes && dma_trace[1].xhci_buffer_offset == 0xf000 &&
         std::string_view(dma_trace[2].phase) == "bulk-dma-range" && dma_trace[2].rejected &&
         dma_trace[2].detail == 32768 && dma_trace[2].xhci_buffer_offset == 0xe000,
         "Accepted and rejected Bulk buffers report only their low address bits and lengths");

    using Session = reverse_windows::AndroidBootSession;
    TempDirectory temporary;
    const auto path = temporary.path / "usb-installer.iso";
    write_fixture(source,path);
    Descriptor iso{::open(path.c_str(),O_RDONLY | O_CLOEXEC)};
    need(iso.fd >= 0,"Session USB ISO descriptor");
    constexpr auto ram = 64U << 20;
    Session session(temporary.path / "destino.rqvd",0,Session::BootSource::UefiUsbInstaller,
                    iso.fd,source.iso_size,{ram,ram},{},{},{},{},false,
                    PcMotherboardC06::CpuClock::Standard,2'000'000'000'000ULL);
    need(session.step(2048) == Session::Step::Halted,"Android session runs x64 EFI application over USB media");
    const auto report = session.diagnostic();
    const auto guest_report = session.guest_diagnostic(false);
    constexpr std::string_view polling_not_requested =
        "\"windows_polling_d0\":{\"requests\":0,\"successes\":0,\"last_status\":null,\"last_result\":0}";
    need(report.find(polling_not_requested) != std::string::npos &&
         guest_report.find(polling_not_requested) != std::string::npos,
         "Both diagnostic exports distinguish an unrequested polling query from success");
    need(report.find("\"source\":\"uefi-usb3\"") != std::string::npos &&
         report.find("\"legacy_bios\":false") != std::string::npos &&
         report.find("\"boot_progress\":{\"handed_off\":false") != std::string::npos &&
         report.find("\"transport\":\"nvme\"") != std::string::npos &&
         report.find("\"qssd_nvme\":{\"attached\":true") != std::string::npos &&
         report.find("\"loader_returned\":true") != std::string::npos &&
         report.find("\"logical_bytes\":2000000000000") != std::string::npos &&
         report.find("\"atapi\":") == std::string::npos &&
         report.find("\"ata\":") == std::string::npos &&
         guest_report.find("\"transport\":\"usb3\"") != std::string::npos &&
         guest_report.find("\"transport\":\"nvme\"") != std::string::npos &&
         guest_report.find("\"memory_backend\":\"qram-packed\"") != std::string::npos,
         "Android diagnostics report the USB route, packed QRAM and separate QSSD destination");
    const auto disk_check = Session::check_hardware({},-1,0,{},{ram,ram},{},{},true);
    need(disk_check.find("\"pci_nvme\":true") != std::string::npos,
         "Android preflight enumerates USB and NVMe together");
    const auto custom = Session::ram_profile(4ULL << 30,256ULL << 20,false,true,512ULL << 20);
    Session configured({},0,Session::BootSource::UefiCheck,-1,0,custom,{},{},{},{4,2});
    configured.sample_ram_pressure(5ULL << 30,256ULL << 20,false);
    configured.maintain_ram_budget();
    const auto configured_report = configured.diagnostic();
    need(configured_report.find("\"cores\":4,\"threads_per_core\":2,\"logical_processors\":8") != std::string::npos &&
         configured_report.find("\"usable_bytes\":68719476736") != std::string::npos &&
         configured_report.find("\"resident_ceiling_bytes\":536870912") != std::string::npos &&
         configured_report.find("\"resident_budget_bytes\":536870912") != std::string::npos &&
         configured_report.find("\"populated_virtual_bytes\":") != std::string::npos,
         "Advanced topology and physical ceiling leave all 64 GiB visible and survive Android pressure sampling");
    std::cout << "QSSD_UEFI_USB3_PASS native_uefi=1 pci_xhci=1 superspeed=1 atapi=absent install_transport=usb3"
                 " exact_iso_bytes=65536 source_reads=1 offset_above_4gib=1 qram_reference_pages=16"
                 " checked_large_td_bytes=262144"
                 " short_packet=1 dma_residue=1 status_write_protect=1 event_ring_wrap=1 msi=1 android_session=1\n";
}

std::uint64_t call_efi(PcMachine& pc,PcMotherboardC06& board,std::uint64_t function,
                       std::uint64_t a,std::uint64_t b=0,std::uint64_t c=0,std::uint64_t d=0,
                       std::initializer_list<std::uint64_t> extra_args={}) {
    auto& cpu = pc.cpu;
    constexpr unsigned code=0x90000, stack=0x98000;
    const std::array<std::uint8_t,3> guest{0xff,0xd0,0xf4};
    cpu.memory.write_block(code,guest.data(),guest.size());
    unsigned offset = 32;
    for (const auto value : extra_args) { cpu.write64(stack + offset,value); offset += 8; }
    cpu.regs[0]=function; cpu.regs[1]=a; cpu.regs[2]=b; cpu.regs[8]=c; cpu.regs[9]=d; cpu.regs[4]=stack;
    cpu.eip=code; cpu.halted=false;
    board.run(32);
    if (cpu.fault) throw std::runtime_error(cpu.fault->describe());
    need(cpu.halted,"x64 EFI helper returned");
    return cpu.regs[0];
}

void check_uefi_variables() {
    using Vars = reverse_windows::QssdUefiVariables;
    TempDirectory dir;
    const auto backing = dir.path / "variables.rqvd";
    constexpr Vars::Guid windows{0xbd,0x9a,0xfa,0x77,0x59,0x03,0x32,0x4d,
                                 0xbd,0x60,0x28,0xf4,0xe7,0x8f,0x78,0x4b};
    constexpr unsigned name=0x50000, vendor=0x50100, size=0x50200, data=0x50300, attrs=0x50400;
    constexpr std::uint64_t error=1ULL << 63;
    const auto boot = [&](bool restart) {
        PcMachine pc(32ULL << 20);
        QssdUefiEntry firmware(pc,backing);
        firmware.self_test();
        PcMotherboardC06 board(pc);
        auto& cpu = pc.cpu;
        const auto procedure = [&](unsigned slot) {
            return cpu.read64(QssdUefiServices::runtime_services + 24 + slot * 8);
        };
        const auto call = [&](unsigned slot,std::uint64_t a,std::uint64_t b=0,std::uint64_t c=0,
                              std::uint64_t d=0,std::initializer_list<std::uint64_t> extra={}) {
            return call_efi(pc,board,procedure(slot),a,b,c,d,extra);
        };
        const auto select = [&](std::u16string_view value,const Vars::Guid& guid) {
            for (std::size_t i = 0; i < value.size(); ++i) cpu.write16(name+i*2,value[i]);
            cpu.write16(name+value.size()*2,0);
            cpu.memory.write_block(vendor,guid.data(),guid.size());
        };
        const auto read = [&](unsigned capacity,std::optional<unsigned> destination={}) {
            cpu.write64(size,capacity);
            return call(6,name,vendor,attrs,size,{destination.value_or(data)});
        };
        select(u"WindowsBootChainSvnCheckStatus",windows);
        if (restart) {
            need(!read(8) && cpu.read32(attrs) == 7 && cpu.read32(data) == 0x71563412,
                 "UEFI QSSD variable survives recreating the firmware and CPU");
            select(u"BootOrder",Vars::global_guid);
            need(!read(8) && cpu.read64(size) == 2 && cpu.read16(data) == 2,"Windows boot order persists");
            select(u"Transient",windows);
            need(read(8) == (error | 14),"only nonvolatile variables persist");
            select(u"WindowsBootChainSvnCheckStatus",windows);
            need(!call(8,name,vendor,0,0,{0}) && read(8) == (error | 14),"zero-length update deletes NV variable");
            return;
        }
        need(read(8) == (error | 14),"UEFI returns NOT_FOUND for an absent Windows variable");
        cpu.write32(data,0x71563412);
        need(!call(8,name,vendor,7,4,{data}),"Windows variable is durably written");
        need(read(0,0) == (error | 5) && cpu.read64(size) == 4 && cpu.read32(attrs) == 7 &&
             !read(4) && cpu.read32(data) == 0x71563412,"GetVariable negotiates size and returns precise bytes");
        need(call(8,name,vendor,0x27,4,{data}) == (error | 26),
             "authenticated updates require genuine authorization");
        select(u"BootOrder",Vars::global_guid);
        cpu.write16(data,2);
        need(!call(8,name,vendor,7,2,{data}),"standard BootOrder is writable");
        select(u"SecureBoot",Vars::global_guid);
        cpu.write8(data,1);
        need(call(8,name,vendor,7,1,{data}) == (error | 8) && !read(8) && !cpu.read8(data),
             "the guest cannot spoof Secure Boot status");
        select(u"db",Vars::image_security_guid);
        need(call(8,name,vendor,7,1,{data}) == (error | 8) && read(8) == (error | 14),
             "an unenrolled Secure Boot database stays absent");
        select(u"",windows);
        cpu.write64(size,2);
        need(call(7,size,name,vendor) == (error | 5) && cpu.read64(size) > 2,
             "GetNextVariableName negotiates the UTF-16 name length");
        cpu.write64(size,256);
        need(!call(7,size,name,vendor) && cpu.read16(name) != 0,"UEFI enumerates actual variables");
        need(!call(13,7,size,size+8,size+16) && cpu.read64(size) > cpu.read64(size+8) &&
             cpu.read64(size+16) == Vars::max_data,"UEFI QueryVariableInfo returns actual quota and use");
        select(u"Transient",windows);
        need(!call(8,name,vendor,2,1,{data}) && !read(8),"boot access supports volatile variables");
        const auto bs = [&](unsigned index) { return cpu.read64(QssdUefiServices::boot_services+24+index*8); };
        cpu.write64(size,4096);
        need(!call_efi(pc,board,bs(4),size,0x52000,attrs,attrs+8,{attrs+16}) &&
             !call_efi(pc,board,bs(26),QssdUefiServices::image_handle,cpu.read64(attrs)),
             "UEFI variable fixture exits boot services");
        need(read(8) == (error | 14),"runtime hides boot-only variables");
        select(u"WindowsBootChainSvnCheckStatus",windows);
        need(!read(8) && cpu.read32(data) == 0x71563412,"runtime retains NV variable visibility");
    };
    boot(false);
    boot(true);
    std::cout << "QSSD_UEFI_VARIABLES_PASS get=1 set=1 enumerate=1 query=1 persistence=1 policy=1 runtime=1\n";
}

void check_uefi_reset() {
    for (const auto type : {0U,1U,2U,3U}) {
        PcMachine pc(32ULL << 20);
        QssdUefiEntry firmware(pc);
        firmware.self_test();
        PcMotherboardC06 board(pc);
        pc.enable_guest_restart();
        auto& cpu = pc.cpu;
        constexpr unsigned guest_address=0x90000;
        const std::array<std::uint8_t,3> guest{0xff,0xd0,0xf4};
        cpu.memory.write_block(guest_address,guest.data(),guest.size());
        cpu.regs[0]=cpu.read64(QssdUefiServices::runtime_services + 24 + 10 * 8);
        cpu.regs[1]=type;
        cpu.regs[4]=0x98000;
        cpu.eip=guest_address;
        cpu.halted=false;
        board.run(32);
        need(!cpu.fault && cpu.eip != guest_address + 3,
             "ResetSystem stops execution before returning to its caller");
        if (type == 2) need(pc.status() == "powered_off","ResetSystem shutdown reaches C06 S5");
        else need(pc.guest_restart() == PcMachine::GuestRestart::A20Port,
                  "ResetSystem requests a full platform restart");
    }
    std::cout << "QSSD_UEFI_RESET_PASS cold=1 warm_fallback=1 shutdown=1 platform_fallback=1\n";
}

#if defined(PRIME_HAVE_OPENSSL) && PRIME_HAVE_OPENSSL
void check_secure_boot(const std::filesystem::path& profile_file,bool ahci,
                       const std::filesystem::path& disk_seed) {
    using Trust = reverse_windows::QssdUefiSecureBoot;
    using Vars = reverse_windows::QssdUefiVariables;
    const auto size = std::filesystem::file_size(profile_file);
    need(size > 0 && size <= Trust::max_profile_bytes,"profile file size");
    Bytes raw(static_cast<std::size_t>(size));
    std::ifstream input(profile_file,std::ios::binary);
    need(bool(input.read(reinterpret_cast<char*>(raw.data()),raw.size())),"read the archived profile");
    const auto legacy = Trust::parse(raw);
    need(bool(legacy),"parse the archived Microsoft profile");
    const auto original = iso_fixture(false);
    auto child = efi_fixture(false);
    put(child.data() + 0x98 + 24,0x120000,8);
    const auto main_digest = reverse_windows::qssd_uefi_measure_pe(efi_fixture(false));
    const auto child_digest = reverse_windows::qssd_uefi_measure_pe(child);
    need(main_digest && child_digest,"measure both test applications");

    auto databases = legacy->databases();
    // Make a separate test policy for the two locally generated applications.
    const std::array<std::uint8_t,16> sha256{0x26,0x16,0xc4,0xc1,0x4c,0x50,0x92,0x40,
                                            0xac,0xa9,0x41,0xf9,0x36,0x93,0x43,0x28};
    auto& db = databases[2];
    db.assign(28 + 48 * 2,0);
    std::copy(sha256.begin(),sha256.end(),db.begin());
    put(db.data()+16,db.size(),4);
    put(db.data()+24,48,4);
    std::copy(main_digest->begin(),main_digest->end(),db.begin()+44);
    std::copy(child_digest->begin(),child_digest->end(),db.begin()+92);
    Bytes test_profile(raw.begin(),raw.begin()+24);
    for (std::size_t i = 0; i < databases.size(); ++i) {
        put(test_profile.data()+8+i*4,databases[i].size(),4);
        test_profile.insert(test_profile.end(),databases[i].begin(),databases[i].end());
    }
    auto trust = Trust::parse(test_profile);
    need(bool(trust),"parse the test-only profile");

    QssdInstallerMedia media(original.size(),[&](auto offset,auto* into,auto count) {
        if (offset > original.size() || count > original.size()-offset) return false;
        std::copy_n(original.data()+offset,count,into);
        return true;
    });
    {
        PcMachine pc(32ULL << 20);
        QssdUefiEntry firmware(pc,{},nullptr,legacy);
        bool blocked = false;
        try { firmware.boot(media); } catch (const std::runtime_error&) { blocked = true; }
        need(blocked && !pc.firmware_active(),"an unauthorized initial image never enters guest memory");
    }
    TempDirectory trial;
    const auto target = trial.path / "qssd.rqvd";
    if (disk_seed.empty()) reverse_windows::QssdDisk::create(target,1);
    else std::filesystem::copy_file(disk_seed,target);
    reverse_windows::QssdDisk disk(target);
    PcMachine pc(32ULL << 20);
    QssdUefiEntry firmware(pc,{},nullptr,std::move(trust));
    using Bus = PcMotherboardC06::QssdBus;
    using Transport = reverse_windows::QssdEfiVolume::Transport;
    firmware.boot(media,true,&disk,ahci ? Transport::Sata : Transport::Nvme);
    PcMotherboardC06 board(pc,&disk,{},0,{},nullptr,{},false,{},
                          PcMotherboardC06::CpuClock::Standard,&media,{},true,ahci ? Bus::Ahci : Bus::Nvme);
    need((board.attached_qssd_ahci() != nullptr) == ahci &&
         (board.attached_qssd_nvme() != nullptr) != ahci,"expected QSSD controller attached");
    std::vector<reverse_windows::PrimeUefiTraceEvent> trace;
    firmware.set_trace([&](const auto& event) { trace.push_back(event); });
    board.run(1024);
    need(firmware.secure_boot_enabled() && firmware.evidence().returned,
         "the authorized initial application runs under Secure Boot");
    auto& cpu = pc.cpu;
    constexpr unsigned name=0x50000, vendor=0x50100, data=0x60000;
    constexpr unsigned capacity=0x50200, attributes=0x50208, handle=0x50210;
    constexpr std::uint64_t error=1ULL << 63;
    const auto runtime = [&](unsigned slot) {
        return cpu.read64(QssdUefiServices::runtime_services + 24 + slot * 8);
    };
    const auto read = [&](std::u16string_view key,const Vars::Guid& guid) {
        for (std::size_t i = 0; i < key.size(); ++i) cpu.write16(name+i*2,key[i]);
        cpu.write16(name+key.size()*2,0);
        cpu.memory.write_block(vendor,guid.data(),guid.size());
        cpu.write64(capacity,0);
        need(call_efi(pc,board,runtime(6),name,vendor,attributes,capacity,{0}) == (error|5),
             "probe size of provisioned variable");
        need(!call_efi(pc,board,runtime(6),name,vendor,attributes,capacity,{data}),"read provisioned variable");
        Bytes value(cpu.read64(capacity));
        cpu.memory.read_block(data,value.data(),value.size());
        return value;
    };
    constexpr Vars::Guid image_database{0xcb,0xb2,0x19,0xd7,0x3a,0x3d,0x96,0x45,
                                       0xa3,0xbc,0xda,0xd0,0x0e,0x67,0x65,0x6f};
    need(read(u"SecureBoot",Vars::global_guid) == Bytes{1} &&
         read(u"SetupMode",Vars::global_guid) == Bytes{0},"EFI reports active, provisioned Secure Boot");
    const auto open_protocol = cpu.read64(QssdUefiServices::boot_services + 24 + 32 * 8);
    constexpr auto qssd = QssdUefiServices::target_handle;
    cpu.memory.write_block(vendor,storage_security_guid.data(),storage_security_guid.size());
    const auto open_security = [&] {
        return call_efi(pc,board,open_protocol,qssd,vendor,handle,QssdUefiServices::image_handle,{0,2});
    };
    if (ahci) {
        need(open_security() == (error | 3) && !cpu.read64(handle),
             "Storage Security is published on the NVMe target only");
    } else {
        std::uint64_t security = 0;
        for (unsigned attempt = 0; attempt < 3; ++attempt) {
            need(!open_security() && cpu.read64(handle),"Each x64 OpenProtocol probe on the QSSD succeeds");
            if (!attempt) security = cpu.read64(handle);
            const auto& opened = trace.back();
            need(cpu.read64(handle) == security && opened.status == 0 && opened.handle == qssd &&
                 opened.guid == storage_security_guid && opened.secure_boot && !opened.runtime,
                 "Secure Boot trace identifies the target protocol and each successful open");
        }
        cpu.memory.fill(data,0xaa,16);
        need(!call_efi(pc,board,cpu.read64(security),security,1,0,0,{0,16,data,capacity}) &&
             cpu.read64(capacity) == 9 && cpu.read64(data) == (1ULL << 56) &&
             cpu.read8(data+8) == 0 && cpu.read8(data+9) == 0xaa,
             "The protected guest receives the advertised list from the NVMe QSSD");
        const auto& response = trace.back();
        need(response.status == 0 && response.handle == qssd && response.secure_boot &&
             response.size_requested == 16 && response.size_returned == 9 &&
             response.storage_security && response.storage_security->media_id == 1 &&
             response.storage_security->protocol == 0 && response.storage_security->page == 0,
             "Trace records the Security Receive request and exact transfer");
        std::cout << "QSSD_UEFI_NVME_STORAGE_SECURITY_PASS handle=" << qssd
                  << " open_count=3 open_status=0 receive_status=0 bytes=9 secure_boot=1"
                  << " qssd_bytes=" << disk.bytes() << '\n';
    }
    need(read(u"PK",Vars::global_guid) == databases[0] &&
         read(u"KEK",Vars::global_guid) == databases[1] &&
         read(u"db",image_database) == databases[2] &&
         read(u"dbx",image_database) == databases[3],"EFI exposes the four exact provisioned databases");
    need(cpu.read32(attributes) == 0x27 &&
         call_efi(pc,board,runtime(8),name,vendor,0,0,{0}) == (error|8),
         "the guest cannot delete the host trust database");
    constexpr Vars::Guid private_vendor{0xbd,0x9a,0xfa,0x77,0x59,0x03,0x32,0x4d,
                                        0xbd,0x60,0x28,0xf4,0xe7,0x8f,0x78,0x4b};
    constexpr std::u16string_view platform_name = u"SecureBootPlatformID";
    for (std::size_t i = 0; i < platform_name.size(); ++i)
        cpu.write16(name+i*2,platform_name[i]);
    cpu.write16(name+platform_name.size()*2,0);
    cpu.memory.write_block(vendor,private_vendor.data(),private_vendor.size());
    cpu.write64(capacity,16);
    need(call_efi(pc,board,runtime(6),name,vendor,attributes,capacity,{data}) == (error|14) &&
         cpu.read64(capacity) == 16,"unprovisioned platform identity stays absent");
    const auto& observation = trace.back();
    need(observation.service == 70 && observation.status == (error|14) &&
         observation.variable == platform_name && observation.guid == private_vendor &&
         observation.size_requested == 16 && !observation.size_returned &&
         observation.data_buffer == true && observation.attributes_buffer == true &&
         !observation.attributes && observation.secure_boot && !observation.runtime,
         "trace records platform query metadata without reading the variable value");
    need(std::any_of(trace.begin(),trace.end(),[&](const auto& event) {
        return event.variable == u"dbx" && event.status == (error|5) &&
               event.size_requested == 0 && event.size_returned == databases[3].size();
    }),"trace records the size negotiation for the protected database");
    std::cout << "SYNTHETIC_PLATFORM_ID transport=" << (ahci ? "AHCI" : "NVMe")
              << " secure_boot=1 service=70 status=0x" << std::hex << observation.status << std::dec
              << " test_capacity=" << *observation.size_requested << " captured=1\n";

    const auto load_image = cpu.read64(QssdUefiServices::boot_services + 24 + 22 * 8);
    const auto load = [&] {
        cpu.memory.write_block(data,child.data(),child.size());
        return call_efi(pc,board,load_image,0,QssdUefiServices::image_handle,0,data,{child.size(),handle});
    };
    cpu.write64(handle,0x5a);
    child.back() ^= 1;
    need(load() == (error|26) && cpu.read64(handle) == 0x5a,"modified child cannot receive a loaded image handle");
    child.back() ^= 1;
    need(!load() && cpu.read64(handle) >= 0x100,"allowed child obtains a real loaded image handle");
    std::cout << "QSSD_UEFI_SECURE_BOOT_PASS initial=1 load_image=1 immutable=1 guid=1 legacy_profile=1\n";
}
#endif

#if defined(PRIME_HAVE_LIBTPMS) && PRIME_HAVE_LIBTPMS
void check_uefi_tcg2() {
    using reverse_windows::PrimeTpm;
    using reverse_windows::QssdUefiTcg2;
    TempDirectory dir;
    PrimeTpm tpm(dir.path / "tpm.state");
    need(tpm.ready() && tpm.sha256_only(),"Real TPM 2.0 has one activated SHA-256 bank");
    // Match the original Windows loader's placement in extended RAM.
    const auto original = iso_fixture(true,16ULL << 20);
    QssdInstallerMedia media(original.size(),[&](auto offset,auto* into,auto count) {
        if (offset > original.size() || count > original.size() - offset) return false;
        std::copy_n(original.data() + offset,count,into);
        return true;
    });
    PcMachine pc(32ULL << 20);
    QssdUefiEntry firmware(pc,{},&tpm);
    firmware.boot(media);
    PcMotherboardC06 board(pc);
    auto& cpu = pc.cpu;
    constexpr std::uint64_t id=0x50000,out=0x50100,command=0x50200,response=0x50300,
                            event=0x51000,data=0x51100,size=0x51200,map=0x52000,key=0x53000;
    const auto service = [&](unsigned slot) { return cpu.read64(QssdUefiServices::boot_services + 24 + slot * 8); };
    constexpr std::uint64_t windows_loader_page = 0x102000;
    cpu.write64(out,windows_loader_page);
    need(!call_efi(pc,board,service(2),2,QssdUefiMemory::LoaderData,1,out) &&
         cpu.read64(out) == windows_loader_page,"The TPM log leaves the Windows loader's fixed page available");
    need(!call_efi(pc,board,service(3),windows_loader_page,1),"The loader can release its fixed page");
    cpu.memory.write_block(id,QssdUefiTcg2::guid.data(),QssdUefiTcg2::guid.size());
    need(!call_efi(pc,board,service(37),id,0,out),"UEFI locates TPM 2.0 protocol");
    const auto interface = cpu.read64(out);
    const auto call = [&](unsigned slot,std::uint64_t b=0,std::uint64_t c=0,std::uint64_t d=0,
                          std::initializer_list<std::uint64_t> extra={}) {
        return call_efi(pc,board,cpu.read64(interface + slot * 8),interface,b,c,d,extra);
    };
    cpu.write8(out,1);
    need(call(0,out) == ((1ULL << 63) | 5) && cpu.read8(out) == 28,"TCG2 capability negotiates buffer size");
    cpu.write8(out,36);
    need(!call(0,out) && cpu.read8(out+16) == 1 && cpu.read32(out+24) == tpm.manufacturer() &&
         cpu.read32(out+28) == 1 && cpu.read32(out+32) == 2,"TCG2 reflects real TPM capabilities");
    need(!call(1,2,out,out+8,{out+16}) && !cpu.read8(out+16),"TCG2 retrieves full crypto-agile log");
    const auto first = cpu.read64(out), last = cpu.read64(out+8);
    need(first == firmware.tpm_event_log_address() && cpu.read32(first+4) == 3 &&
         cpu.read32(first+65) == 0 && cpu.read32(first+69) == 7 && last > first+65 &&
         cpu.read32(last) == 4 && cpu.read32(last+4) == 0x80000003,
         "Measured reset program, policy and loaded image create a standard event log");

    std::array<std::uint8_t,22> get_capability{
        0x80,1,0,0,0,22,0,0,1,0x7a,0,0,0,6,0,0,1,5,0,0,0,1};
    cpu.memory.write_block(command,get_capability.data(),get_capability.size());
    need(!call(3,get_capability.size(),command,64,{response}) && cpu.read8(response)==0x80 &&
         cpu.read32(response+6)==0,"TCG2 submits a genuine TPM2_GetCapability");
    const std::array<std::uint8_t,3> measured{'a','b','c'};
    cpu.memory.write_block(data,measured.data(),measured.size());
    std::array<std::uint8_t,19> input{19,0,0,0,14,0,0,0,1,0,6,0,0,0,0x07,0,0,0,0x5a};
    cpu.memory.write_block(event,input.data(),input.size());
    need(!call(2,0,data,measured.size(),{event}),"TCG2 HashLogExtendEvent accepted a guest event");
    const auto final = first + QssdUefiTcg2::log_capacity;
    const auto config=cpu.read64(QssdUefiServices::system_table+112);
    std::array<std::uint8_t,16> smbios_guid{},final_guid{};
    cpu.memory.read_block(config+24,smbios_guid.data(),smbios_guid.size());
    cpu.memory.read_block(config+48,final_guid.data(),final_guid.size());
    need(cpu.read64(QssdUefiServices::system_table+104)==3 &&
         smbios_guid==reverse_windows::QssdUefiSmbios::guid && cpu.read64(config+40)==reverse_windows::QssdUefiSmbios::entry &&
         final_guid==QssdUefiTcg2::final_events_guid && cpu.read64(config+64)==final,
         "ACPI, SMBIOS and TPM final events must occupy distinct EFI configuration entries");
    need(cpu.read64(final) == 1 && cpu.read64(final+8) == 1 && cpu.read32(final +16) == 6 &&
         cpu.read8(final +16+50) == 0x5a,"Events after GetEventLog are appended to the Final Events Table");
    const auto input_digest = PrimeTpm::sha256(measured.data(),measured.size());
    need(bool(input_digest),"Host SHA-256 produces the expected digest");
    std::array<std::uint8_t,64> expected{};
    std::copy(input_digest->begin(),input_digest->end(),expected.begin() + 32);
    const auto pcr_digest = PrimeTpm::sha256(expected.data(),expected.size());
    const std::array<std::uint8_t,20> pcr_read{0x80,1,0,0,0,20,0,0,1,0x7e,0,0,0,1,0,0x0b,3,0x40,0,0};
    cpu.memory.write_block(command,pcr_read.data(),pcr_read.size());
    need(!call(3,pcr_read.size(),command,64,{response}) && !cpu.read32(response+6),
         "TPM PCR 6 is readable");
    std::array<std::uint8_t,32> actual{};
    cpu.memory.read_block(response+30,actual.data(),actual.size());
    need(pcr_digest && actual == *pcr_digest,"EFI measurement extends the real TPM PCR");
    cpu.write64(size,4096);
    need(!call_efi(pc,board,service(4),size,map,key,key+8,{key+16}) &&
         !call_efi(pc,board,service(26),QssdUefiServices::image_handle,cpu.read64(key)) &&
         cpu.read64(final+8) == 3,"UEFI exit handoff is measured in the final log");
    std::cout << "QSSD_UEFI_TCG2_PASS real_tpm=1 capabilities=1 original_pe=1 log=1 pcr=1 handoff=1\n";
}
#endif

void check_hsti_report(PcMachine& pc,PcMotherboardC06& board) {
    using Hsti = reverse_windows::QssdUefiHsti;
    auto& cpu = pc.cpu;
    constexpr unsigned guid=0x60200, out=0x60210, count=0x60218, size=0x60220;
    constexpr std::uint64_t error=1ULL << 63;
    const auto thunk = [&](unsigned slot) { return cpu.read64(QssdUefiServices::boot_services + 24 + slot * 8); };
    const auto call = [&](std::uint64_t function,std::uint64_t a,std::uint64_t b=0,
                          std::uint64_t c=0,std::uint64_t d=0,std::initializer_list<std::uint64_t> extra={}) {
        return call_efi(pc,board,function,a,b,c,d,extra);
    };
    cpu.memory.write_block(guid,Hsti::adapter_guid.data(),Hsti::adapter_guid.size());
    need(!call(thunk(36),2,guid,0,count,{out}) && cpu.read64(count)==1,
         "LocateHandleBuffer enumerates the EFI HSTI provider");
    const auto handles = cpu.read64(out);
    const auto handle = cpu.read64(handles);
    need(!call(thunk(6),handles),"HSTI provider handle list uses the caller-owned boot pool");
    need(!call(thunk(32),handle,guid,out,1,{0,2}),"EFI guest opens Adapter Information");
    const auto adapter = cpu.read64(out);
    need(!call(cpu.read64(adapter+16),adapter,out,count) && cpu.read64(count)==1,
         "Adapter Information reports a platform security type");
    const auto types = cpu.read64(out);
    std::array<std::uint8_t,16> type{};
    cpu.memory.read_block(types,type.data(),type.size());
    need(type==Hsti::security_guid,"The provider exposes the Microsoft platform security GUID");
    need(!call(thunk(6),types),"Adapter supported types belong to the caller");
    cpu.memory.write_block(guid,type.data(),type.size());
    need(!call(cpu.read64(adapter),adapter,guid,out,size),"HSTI fills an independently readable report");
    const auto report=cpu.read64(out);
    const auto length=cpu.read64(size);
    need(length>Hsti::errors_offset+2 && cpu.read32(report)==3 && cpu.read32(report+4)==3 &&
         cpu.read32(report+Hsti::feature_size_offset)==Hsti::features_size,"HSTI v3 uses the virtual OEM role and checked layout");
    need(cpu.read16(report+Hsti::required_offset)==0 && cpu.read16(report+Hsti::implemented_offset)==1 &&
         cpu.read16(report+Hsti::verified_offset)==0,"Disabled Secure Boot must not advertise passing verification");
    std::u16string errors;
    for (auto i=std::uint64_t(Hsti::errors_offset); i+2<length; i+=2) errors.push_back(cpu.read16(report+i));
    need(cpu.read16(report+length-2)==0 && errors.find(u"disabled")!=std::u16string::npos &&
         errors.find(u"not verified")!=std::u16string::npos,"HSTI reports real limitations and a terminated error list");
    need(call(cpu.read64(adapter+8),adapter,guid,report,length)==(error|8) &&
         !call(thunk(6),report),"The HSTI report is read-only and returned from the caller-owned boot pool");
    cpu.write8(guid,0);
    need(call(cpu.read64(adapter),adapter,guid,out,size)==(error|3),"Adapter Information rejects unknown info types");
    std::cout << "QSSD_UEFI_HSTI_PASS locate=1 get=1 report=1 verified=0 write_protected=1 pool=1\n";
}

void check_storage_security(PcMachine& pc,PcMotherboardC06& board) {
    auto& cpu = pc.cpu;
    constexpr unsigned guid=0x60100, out=0x60110, count=0x60118, data=0x60120;
    constexpr auto usb=QssdUefiServices::installer_disk_handle;
    constexpr std::uint64_t error=1ULL << 63;
    const auto thunk = [&](unsigned slot) { return cpu.read64(QssdUefiServices::boot_services + 24 + slot * 8); };
    cpu.memory.write_block(guid,storage_security_guid.data(),storage_security_guid.size());
    need(!call_efi(pc,board,thunk(32),usb,guid,out,1,{0,2}),"EFI guest opens Storage Security on the USB disk");
    const auto security = cpu.read64(out);
    need(security && !call_efi(pc,board,thunk(32),usb,guid,0,1,{0,4}),
         "EFI can test Storage Security without an output pointer");
    need(!call_efi(pc,board,thunk(37),guid,0,out) && cpu.read64(out) == security,
         "EFI locates the same USB Storage Security interface");
    constexpr auto target=QssdUefiServices::target_handle;
    cpu.write64(count,16);
    need(!call_efi(pc,board,thunk(19),2,guid,0,count,{data}) && cpu.read64(count) == 16 &&
         cpu.read64(data) == usb && cpu.read64(data+8) == target,
         "The two whole-disk handles publish independent Storage Security interfaces");
    need(!call_efi(pc,board,thunk(32),target,guid,out,1,{0,2}) &&
         !call_efi(pc,board,thunk(32),target,guid,0,1,{0,4}),
         "EFI opens and tests Storage Security on the NVMe disk");
    const auto target_security = cpu.read64(out);
    need(target_security && target_security != security,"NVMe and USB have separate protocol instances");
    const auto target_receive = cpu.read64(target_security);
    const auto target_send = cpu.read64(target_security + 8);
    cpu.memory.fill(data,0xaa,16);
    need(call_efi(pc,board,target_receive,target_security,1,0,0,{0,8,data,count}) == 4 &&
         cpu.read64(count) == 8 && cpu.read64(data) == (1ULL << 56) && cpu.read8(data+8) == 0xaa,
         "The NVMe protocol reports an undersized destination and writes only within its capacity");
    need(!call_efi(pc,board,target_receive,target_security,1,0,0,{0x0100,16,data,count}) &&
         cpu.read64(count) == 4 && cpu.read32(data) == 0,
         "The NVMe protocol returns the four-byte certificate list header");
    cpu.write64(data,0xaabbccdd);
    cpu.write64(count,0x55);
    need(call_efi(pc,board,target_receive,target_security,2,0,0,{0,16,data,count}) == (error | 13) &&
         call_efi(pc,board,target_receive,target_security,1,0,1,{0,16,data,count}) == (error | 7) &&
         call_efi(pc,board,target_send,target_security,1,0,0,{0,16,data}) == (error | 7) &&
         cpu.read64(count) == 0x55 && cpu.read64(data) == 0xaabbccdd,
         "NVMe rejects stale media and unsupported security operations without touching their buffers");

    const auto receive = cpu.read64(security), send = cpu.read64(security + 8);
    cpu.memory.fill(data,0xaa,16);
    need(!call_efi(pc,board,receive,security,1,0,0,{0,16,data,count}) &&
         cpu.read64(count) == 9 && cpu.read64(data) == (1ULL << 56) &&
         cpu.read8(data + 8) == 0 && cpu.read8(data + 9) == 0xaa,
         "EFI receives the exact SCSI protocol list and byte count");
    cpu.memory.fill(data,0xaa,16);
    need(call_efi(pc,board,receive,security,1,0,0,{0,8,data,count}) == 4 &&
         cpu.read64(count) == 8 && cpu.read64(data) == (1ULL << 56) && cpu.read8(data + 8) == 0xaa,
         "EFI returns truncated discovery data with EFI_WARN_BUFFER_TOO_SMALL");
    need(!call_efi(pc,board,receive,security,1,0,0,{0x0100,16,data,count}) &&
         cpu.read64(count) == 4 && cpu.read32(data) == 0,
         "EFI decodes the big-endian certificate page and returns an empty certificate list");
    need(call_efi(pc,board,receive,security,2,0,0,{0,16,data,count}) == (error | 13),
         "EFI rejects a stale MediaId");
    need(call_efi(pc,board,receive,security,1,0,0,{0,16,0,count}) == (error | 2) &&
         call_efi(pc,board,receive,security,1,0,0,{0,16,data,0}) == (error | 2),
         "EFI rejects missing guest buffers");
    need(call_efi(pc,board,receive,security,1,0,1,{0,16,data,count}) == (error | 7) &&
         call_efi(pc,board,send,security,1,0,0,{0,16,data}) == (error | 7),
         "Unadvertised security protocols and security writes fail at the device");
    std::cout << "QSSD_USB_STORAGE_SECURITY_PASS open=1 test=1 locate=1 list=9 certificate=4 truncated=8 media_id=1\n";
}

void check_target_esp() {
    using reverse_windows::QssdDisk;
    using reverse_windows::QssdEfiVolume;
    constexpr auto capacity = 2'000'000'000'000ULL;
    const UdfInstaller fixture;
    QssdInstallerMedia installer(fixture.iso_size,[&](auto offset,auto* data,auto size) {
        return fixture.read(offset,data,size);
    });
    constexpr std::array<std::uint8_t,16> info_guid{
        0x2c,0xf6,0xf2,0x8c,0x9b,0xbc,0x21,0x48,0x80,0x8d,0xec,0x9e,0xc4,0x21,0xa1,0xa0};
    constexpr std::array<std::uint8_t,16> path_guid{
        0x91,0x6e,0x57,0x09,0x3f,0x6d,0xd2,0x11,0x8e,0x39,0x00,0xa0,0xc9,0x69,0x72,0x3b};
    constexpr std::array<std::uint8_t,16> block_guid{
        0x21,0x5b,0x4e,0x96,0x59,0x64,0xd2,0x11,0x8e,0x39,0x00,0xa0,0xc9,0x69,0x72,0x3b};
    constexpr std::array<std::uint8_t,16> fs_guid{
        0x22,0x5b,0x4e,0x96,0x59,0x64,0xd2,0x11,0x8e,0x39,0x00,0xa0,0xc9,0x69,0x72,0x3b};
    constexpr std::array<std::uint8_t,16> loaded_guid{
        0xa1,0x31,0x1b,0x5b,0x62,0x95,0xd2,0x11,0x8e,0x3f,0x00,0xa0,0xc9,0x69,0x72,0x3b};
    constexpr std::uint64_t error = 1ULL << 63;
    constexpr unsigned guid=0x60000, out=0x60020, size=0x60028, handle_out=0x60030,
        path_ptr=0x60038, buffer=0x61000, path=0x62000, name=0x63000;
    constexpr auto esp = QssdUefiServices::target_esp_handle;
    constexpr std::u16string_view loader = u"\\EFI\\Microsoft\\Boot\\bootmgfw.efi";
    for (const auto bus : {PcMotherboardC06::QssdBus::Ahci,PcMotherboardC06::QssdBus::Nvme}) {
        TempDirectory temp;
        const auto system = temp.path / "qssd.rqvd";
        write_system_esp(system,capacity,0x400000);
        QssdDisk disk(system);
        PcMachine pc(64ULL << 20);
        pc.cpu.memory.configure_qram_packed();
        QssdUefiEntry firmware(pc);
        const bool sata = bus == PcMotherboardC06::QssdBus::Ahci;
        firmware.boot(installer,true,&disk,sata ? QssdEfiVolume::Transport::Sata : QssdEfiVolume::Transport::Nvme);
        PcMotherboardC06 board(pc,&disk,{},0,{},nullptr,{},false,{},PcMotherboardC06::CpuClock::Standard,
                               &installer,{},true,bus);
        board.run(1024);
        need(pc.cpu.halted && !pc.cpu.fault && firmware.evidence().esp_partition == 1,
             "Firmware mounts the system ESP while booting the USB installer");
        auto& cpu = pc.cpu;
        const auto thunk = [&](unsigned n) { return cpu.read64(QssdUefiServices::boot_services + 24 + 8 * n); };
        const auto call = [&](std::uint64_t function,std::uint64_t a=0,std::uint64_t b=0,std::uint64_t c=0,
                              std::uint64_t d=0,std::initializer_list<std::uint64_t> stack={}) {
            return call_efi(pc,board,function,a,b,c,d,stack);
        };
        const auto select = [&](const auto& value) { cpu.memory.write_block(guid,value.data(),value.size()); };
        const auto open = [&](std::uint64_t handle,const auto& protocol) {
            select(protocol);
            need(!call(thunk(16),handle,guid,out),"Open a real UEFI protocol on the published device");
            return cpu.read64(out);
        };

        const auto loaded = open(QssdUefiServices::image_handle,loaded_guid);
        cpu.write64(out,0);
        need(!call(thunk(37),guid,0,out) && loaded && cpu.read64(out) == loaded,
             "LocateProtocol returns the loaded image published by HandleProtocol");
        cpu.write64(size,0);
        need(call(thunk(19),2,guid,0,size,{0}) == (error | 5) && cpu.read64(size) == 8 &&
             !call(thunk(19),2,guid,0,size,{handle_out}) && cpu.read64(handle_out) == QssdUefiServices::image_handle,
             "The loaded image is discoverable by the size-probe and retry sequence");
        constexpr std::array<std::uint8_t,16> unknown_guid{};
        select(unknown_guid);
        cpu.write64(out,loaded);
        need(call(thunk(37),guid,0,out) == (error | 14) && !cpu.read64(out) &&
             call(thunk(37),guid,0,0) == (error | 2),
             "Absent protocol clears a stale interface and validates the output pointer");
        need(call(thunk(36),2,guid,0,0,{out}) == (error | 2) &&
             call(thunk(36),2,guid,0,size,{0}) == (error | 2),
             "LocateHandleBuffer validates both outputs even for an absent protocol");
        select(QssdEfiVolume::esp_guid);
        cpu.write64(size,8);
        need(!call(thunk(19),2,guid,0,size,{handle_out}) && cpu.read64(size) == 8 && cpu.read64(handle_out) == esp,
             "LocateHandle enumerates the ESP by the GPT partition type");
        need(open(esp,QssdEfiVolume::esp_guid) == 0,"The ESP GUID is installed as a marker protocol");
        const auto info = open(esp,info_guid);
        std::array<std::uint8_t,512> mirror{};
        std::array<std::uint8_t,128> reported{};
        need(disk.read(disk.sectors() - 33,1,mirror.data()),"Read the backup GPT at the end of the 2 TB disk");
        cpu.memory.read_block(info + 16,reported.data(),reported.size());
        need(cpu.read32(info) == 0x1000 && cpu.read32(info + 4) == 2 && cpu.read8(info + 8) == 1 &&
             std::equal(reported.begin(),reported.end(),mirror.begin()),"Partition Info is the exact GPT entry");

        const auto published_path = open(esp,path_guid);
        const unsigned transport_size = sata ? 28 : 34;
        const unsigned prefix_size = transport_size + 42;
        const unsigned node_size = 6 + 2 * loader.size();
        Bytes full_path(prefix_size + node_size + 4);
        cpu.memory.read_block(published_path,full_path.data(),prefix_size);
        auto* node = full_path.data() + prefix_size;
        node[0] = 4; node[1] = 4; put(node + 2,node_size,2);
        for (unsigned i = 0; i < loader.size(); ++i) put(node + 4 + 2 * i,loader[i],2);
        node[node_size] = 0x7f; node[node_size + 1] = 0xff; node[node_size + 2] = 4;
        cpu.memory.write_block(path,full_path.data(),full_path.size());
        cpu.write64(path_ptr,path);
        select(block_guid);
        need(full_path[19] == (sata ? 18 : 23) && get(full_path.data() + transport_size + 4,4) == 1 &&
             !call(thunk(20),guid,path_ptr,handle_out) && cpu.read64(handle_out) == esp &&
             cpu.read64(path_ptr) == path + prefix_size,
             "LocateDevicePath resolves the partition before the whole disk");

        const auto blocks = open(esp,block_guid);
        const auto media = cpu.read64(blocks + 8);
        const auto sectors = get(mirror.data() + 40,8) - get(mirror.data() + 32,8) + 1;
        const auto read = cpu.read64(blocks + 24);
        need(cpu.read8(media + 6) && !cpu.read8(media + 7) && cpu.read64(media + 24) == sectors - 1 &&
             !call(read,blocks,1,0,512,{buffer}) && cpu.read16(buffer + 510) == 0xaa55 &&
             call(read,blocks,1,sectors,512,{buffer}) == (error | 2),
             "Partition Block I/O reads the FAT boot sector and enforces the partition boundary");
        cpu.memory.fill(buffer,0x5a,512);
        const auto esp_last_lba = get(mirror.data() + 40,8);
        need(!call(cpu.read64(blocks + 32),blocks,1,sectors-1,512,{buffer}) &&
             disk.read(esp_last_lba,1,mirror.data()) &&
             std::all_of(mirror.begin(),mirror.end(),[](auto byte) { return byte == 0x5a; }),
             "Partition Block I/O writes to exactly the corresponding LBA of the writable QSSD");

        const auto filesystem = open(esp,fs_guid);
        need(!call(cpu.read64(filesystem + 8),filesystem,out),"Open the ESP root independently of the installer");
        const auto root = cpu.read64(out);
        for (unsigned i = 0; i < loader.size(); ++i) cpu.write16(name + 2 * i,loader[i]);
        cpu.write16(name + 2 * loader.size(),0);
        need(!call(cpu.read64(root + 8),root,out,name,1,{0}),"Open the actual VFAT loader on the QSSD");
        const auto file = cpu.read64(out);
        cpu.write64(size,1024);
        need(!call(cpu.read64(file + 32),file,size,buffer) && cpu.read64(size) == 1024 &&
             cpu.read16(buffer) == 0x5a4d,"Read the real loader bytes from the mounted ESP");
        need(!call(thunk(22),0,1,path,0,{0,handle_out}),"LoadImage reads the ESP identified by the device path");
        const auto first_image = cpu.read64(handle_out);
        need(cpu.read64(open(first_image,loaded_guid) + 24) == esp,
             "Loaded Image identifies the QSSD ESP as its device");
        need(!call(thunk(25),first_image),"Release the fixed-base fixture before loading it again");

        full_path.resize(prefix_size);
        for (const auto part : {std::u16string_view(u"\\EFI\\Microsoft"), std::u16string_view(u"Boot\\bootmgfw.efi")}) {
            const auto start = full_path.size();
            const auto bytes = 6 + 2 * part.size();
            full_path.resize(start + bytes);
            auto* segment = full_path.data() + start;
            segment[0] = 4; segment[1] = 4; put(segment + 2,bytes,2);
            for (std::size_t i = 0; i < part.size(); ++i) put(segment + 4 + 2 * i,part[i],2);
        }
        full_path.insert(full_path.end(),{0x7f,0xff,4,0});
        cpu.memory.write_block(path,full_path.data(),full_path.size());
        reverse_windows::PrimeUefiTraceEvent image_load;
        firmware.set_trace([&](const auto& event) { if (event.service == 22) image_load = event; });
        need(!call(thunk(22),0,1,path,0,{0,handle_out}),
             "LoadImage resolves both File Path nodes of a real ESP loader");
        need(cpu.read64(open(cpu.read64(handle_out),loaded_guid) + 24) == esp,
             "A multi-node file path keeps the target ESP identity");
        need(image_load.status == 0 && image_load.file_path == loader && image_load.device_handle == esp,
             "The EFI trace retains the resolved file and partition");
    }

    PcMachine pc(32ULL << 20);
    QssdUefiEntry firmware(pc);
    firmware.self_test();
    PcMotherboardC06 board(pc);
    const auto exit = pc.cpu.read64(QssdUefiServices::boot_services + 24 + 24 * 8);
    need(call_efi(pc,board,exit,QssdUefiServices::image_handle,error | 14) == (error | 14) &&
         firmware.evidence().returned && firmware.evidence().boot_return_status == (error | 14) &&
         pc.host_error.find("EFI_NOT_FOUND") != std::string::npos,
         "An initial EFI application exit retains the terminal not-found status");
    std::cout << "QSSD_UEFI_ESP_PASS bytes=2000000000000 ahci=1 nvme=1 backup_gpt=1 file_read=1"
                 " load_image=1 multipath=1 terminal_exit=1\n";
}

void check_writable_ahci() {
    using reverse_windows::QssdAhci;
    using reverse_windows::QssdDisk;
    using reverse_windows::QssdEfiVolume;
    TempDirectory temp;
    const auto system = temp.path / "system.rqvd", data = temp.path / "data.rqvd";
    constexpr auto system_bytes = 2'000'000'000'000ULL, data_bytes = 8ULL << 50;
    QssdDisk::create_bytes(system,system_bytes);
    QssdDisk::create_bytes(data,data_bytes);
    const UdfInstaller fixture;
    QssdInstallerMedia installer(fixture.iso_size,[&](auto offset,auto* out,auto size) {
        return fixture.read(offset,out,size);
    });
    std::array<std::uint8_t,1024> pattern{};
    for (unsigned i = 0; i < pattern.size(); ++i) pattern[i] = UdfInstaller::pattern(i + 4096);
    constexpr auto lba = system_bytes / 512 - 4, data_lba = data_bytes / 512 - 1;
    {
        const auto seed = reverse_windows::qssd_seed::system_seed;
        QssdDisk disk(system,QssdDisk::Access::ReadWrite,{},seed);
        QssdDisk extra(data,QssdDisk::Access::ReadWrite,{},seed);
        PcMachine pc(5ULL << 30,96ULL << 20);
        pc.cpu.memory.configure_qram_packed();
        QssdUefiEntry firmware(pc);
        firmware.boot(installer,true,&disk,QssdEfiVolume::Transport::Sata);
        std::vector<reverse_windows::PrimeStorageTraceEvent> traced;
        PcMotherboardC06 board(pc,&disk,{},0,{},&extra,{},false,{},
                              PcMotherboardC06::CpuClock::Standard,&installer,{},true,PcMotherboardC06::QssdBus::Ahci);
        board.set_storage_trace([&](const auto& entry) { traced.push_back(entry); });
        const auto* ahci = board.attached_qssd_ahci();
        need(ahci && !board.attached_ata() && !board.attached_qssd_nvme() && board.attached_installer_usb3(),
             "AHCI and xHCI are the SATA system controller and USB installer");
        auto& cpu = pc.cpu;
        board.run(1024);
        need(cpu.halted && !cpu.fault && firmware.evidence().returned,"EFI test app starts in AHCI mode");
        constexpr unsigned guid = 0x60000, out = 0x60020, sample = 0x61000;
        const auto handle_protocol = cpu.read64(QssdUefiServices::boot_services + 24 + 16 * 8);
        const auto locate_protocol = cpu.read64(QssdUefiServices::boot_services + 24 + 37 * 8);
        cpu.memory.write_block(guid,QssdEfiVolume::esp_guid.data(),QssdEfiVolume::esp_guid.size());
        need(call_efi(pc,board,locate_protocol,guid,0,out) == (1ULL << 63 | 14),
             "An unpartitioned target does not publish an ESP");
        constexpr std::array<std::uint8_t,16> path_guid{0x91,0x6e,0x57,0x09,0x3f,0x6d,0xd2,0x11,
                                                        0x8e,0x39,0x00,0xa0,0xc9,0x69,0x72,0x3b};
        constexpr std::array<std::uint8_t,32> sata_path{2,1,12,0,0xd0,0x41,0x03,0x0a,0,0,0,0,
                                                       1,1,6,0,0,5,3,18,10,0,0,0,0xff,0xff,0,0,0x7f,0xff,4,0};
        cpu.memory.write_block(guid,path_guid.data(),path_guid.size());
        need(!call_efi(pc,board,handle_protocol,QssdUefiServices::target_handle,guid,out),"UEFI exposes target path");
        std::array<std::uint8_t,sata_path.size()> path{};
        cpu.memory.read_block(cpu.read64(out),path.data(),path.size());
        need(path == sata_path,"UEFI SATA path identifies PCI 00:05.0 and direct port 0");
        constexpr std::array<std::uint8_t,16> block_guid{0x21,0x5b,0x4e,0x96,0x59,0x64,0xd2,0x11,
                                                         0x8e,0x39,0x00,0xa0,0xc9,0x69,0x72,0x3b};
        cpu.memory.write_block(guid,block_guid.data(),block_guid.size());
        need(!call_efi(pc,board,handle_protocol,QssdUefiServices::target_handle,guid,out),"UEFI exposes target Block I/O");
        const auto blocks = cpu.read64(out);
        cpu.memory.write_block(sample,pattern.data(),512);
        need(!call_efi(pc,board,cpu.read64(blocks+32),blocks,1,lba-1,512,{sample}),
             "UEFI writes a sector through the real QSSD");

        const auto select = [&](unsigned offset) {
            return cpu.out_hook(0xcf8,4,0x80000000U | (QssdAhci::pci_device << 11) | offset);
        };
        const auto config = [&](unsigned offset,unsigned width,unsigned value) {
            return select(offset & ~3U) && cpu.out_hook(0xcfc + (offset & 3U),width,value);
        };
        constexpr auto bar = QssdAhci::initial_bar, port0 = bar + 0x100, port1 = port0 + 0x80;
        need(config(0x24,2,0xffff) && config(0x26,2,0xffff) && cpu.in_hook(0xcfc,4)==0xfffff000 &&
             config(0x25,1,0x40) && config(0x24,1,0) && config(0x26,2,0xe110) &&
             cpu.in_hook(0xcfc,4)==0xe1104000 && config(4,2,6) &&
             cpu.read32(0xe1104010)==0x00010301 && !ahci->owns(bar) && config(4,2,0),
             "AHCI BAR5 accepts individual PCI lanes and relocates the live HBA");
        need(select(8) && cpu.in_hook(0xcfc,4).value_or(0) >> 8 == QssdAhci::pci_class &&
             config(0x24,4,UINT32_MAX) && cpu.in_hook(0xcfc,4) == 0xfffff000 &&
             config(0x24,4,bar) && config(4,2,6),"PCI exposes a 4 KiB BAR5 and writable command register");
        need(cpu.read32(bar + 0x0c) == 3 && cpu.read32(bar + 0x10) == 0x00010301 &&
             (cpu.read32(bar) & (1U << 31)) && !(cpu.read32(bar) & (1U << 30)),
             "AHCI advertises two SATA ports and 64-bit DMA");
        cpu.write32(bar + 4,1);
        need(cpu.read32(bar + 4) == 0x80000000 && ahci->evidence().hba_resets == 1,"HBA reset self clears");
        cpu.write32(0xfee000f0,0x1ff);
        cpu.write32(0xfee000d0,0x01000000);
        need(config(0x54,4,0xfee3f00c) && config(0x58,4,0) && config(0x5c,2,0x4980) && config(0x52,2,1),
             "AHCI accepts the 64-bit logical MSI address and data captured from Windows");
        cpu.write32(bar + 4,0x80000002);
        constexpr std::uint64_t list = 0x20000, fis = 0x21000, table = 0x22000,
                                first = 0x100024000ULL, second = 0x25000;
        auto init_port = [&](std::uint64_t port) {
            cpu.write32(port + 0x18,0);
            cpu.write64(port,list);
            cpu.write64(port + 8,fis);
            cpu.write32(port + 0x18,0x10);
            cpu.write32(port + 0x2c,1);
            need((cpu.read32(port + 0x28) & 15) == 1,"COMRESET drops the SATA link");
            cpu.write32(port + 0x2c,0);
            need(cpu.read32(port + 0x28) == 0x133 && cpu.read32(port + 0x24) == 0x101 &&
                 cpu.read8(fis + 0x40) == 0x34,"COMRESET restores the ATA signature and FIS");
            need((cpu.read32(port + 0x18) & 6U) == 6U,"A direct SATA port reports power and spin-up");
            cpu.write32(port + 0x10,UINT32_MAX);
            need(cpu.read32(port + 0x10) & (1U << 22),"PhyRdy status survives a PxIS acknowledgement");
            cpu.write32(port + 0x30,1U << 16);
            need(!(cpu.read32(port + 0x10) & (1U << 22)),"Clearing SERR.DIAG.N clears PhyRdy status");
            cpu.write32(port + 0x14,UINT32_MAX);
            cpu.write32(port + 0x18,0x11);
        };
        auto command = [&](std::uint64_t port,unsigned opcode,std::uint64_t sector,unsigned sectors,
                           bool write,std::initializer_list<std::uint64_t> buffers,unsigned slot=0) {
            const auto header = list + slot * 32;
            cpu.memory.fill(header,0,32);
            cpu.memory.fill(table,0,160);
            cpu.write32(header,5 | (write ? 64U : 0U) | (static_cast<unsigned>(buffers.size()) << 16));
            cpu.write64(header + 8,table);
            cpu.write32(table,0x8027U | (opcode << 16));
            cpu.write32(table + 4,0x40000000U | (sector & 0xffffffU));
            cpu.write32(table + 8,sector >> 24);
            cpu.write16(table + 12,sectors);
            unsigned offset = 0x80;
            for (const auto address : buffers) {
                cpu.write64(table + offset,address);
                cpu.write32(table + offset + 12,0x800001ff);
                offset += 16;
            }
            cpu.write32(port + 0x38,1U << slot);
        };
        auto complete = [&](std::uint64_t port,unsigned bytes) {
            need(!cpu.read32(port + 0x38) && cpu.read32(list + 4) == bytes &&
                 cpu.read32(port + 0x20) == 0x50 && (cpu.read32(port + 0x10) & 1U),
                 "AHCI posts completion, D2H FIS and transferred byte count");
            cpu.write32(port + 0x10,UINT32_MAX);
            cpu.write32(bar + 8,3);
        };
        init_port(port0);
        command(port0,0xec,0,0,false,{first});
        need(cpu.read64(first + 200) == disk.sectors() && cpu.read8(first + 510) == 0xa5 &&
             cpu.read8(fis + 0x20) == 0x5f && cpu.read32(bar + 8) == 1 &&
             (cpu.read32(0xfee00240) & 1U) && ahci->evidence().interrupts == 1,
             "IDENTIFY uses DMA above 4 GiB and queues the captured MSI vector 0x80");
        need(std::any_of(traced.begin(),traced.end(),[](const auto& event) {
            return std::string_view(event.phase) == "msi" && event.unit == 0xfee3f00c &&
                   event.tag == 0x4980 && event.opcode == 0x80 && !event.rejected;
        }),"capture observes the delivered Windows-pattern AHCI MSI");
        complete(port0,512);
        command(port0,0x25,lba-1,1,false,{first});
        need(cpu.read8(first) == pattern[0],"AHCI sees the sector written by UEFI");
        complete(port0,512);

        cpu.memory.write_block(first,pattern.data(),512);
        cpu.memory.write_block(second,pattern.data()+512,512);
        const auto commits = disk.stats().commits;
        const auto system_rules = disk.stats().seeds.records;
        const auto data_rules = extra.stats().seeds.records;
        command(port0,0x35,lba,2,true,{first,bar},7);
        need(disk.stats().commits == commits && (cpu.read32(port0 + 0x10) & (1U << 30)) &&
             cpu.read32(port0 + 0x38) == (1U << 7) && ((cpu.read32(port0 + 0x18) >> 8) & 31U) == 7,
             "A DMA into MMIO retains the failed slot and cannot commit a partial disk write");
        init_port(port0);
        cpu.write32(bar + 8,3);
        command(port0,0x35,lba,2,true,{first,second});
        complete(port0,1024);
        cpu.memory.fill(first,0,512);
        cpu.memory.fill(second,0,512);
        command(port0,0x25,lba,2,false,{first,second});
        complete(port0,1024);
        std::array<std::uint8_t,1024> received{};
        cpu.memory.read_block(first,received.data(),512);
        cpu.memory.read_block(second,received.data()+512,512);
        need(received == pattern,"AHCI DMA scatters and gathers the exact data");
        command(port0,0xea,0,0,false,{});
        complete(port0,0);
        cpu.write32(port0 + 0x18,0);
        init_port(port1);
        command(port1,0xec,0,0,false,{first});
        need(cpu.read64(first + 200) == extra.sectors(),"The optional disk reports its full LBA48 size");
        complete(port1,512);
        cpu.memory.write_block(first,pattern.data(),512);
        command(port1,0x35,data_lba,1,true,{first});
        complete(port1,512);
        command(port1,0xea,0,0,false,{});
        complete(port1,0);
        const auto stats = ahci->evidence();
        need(stats.identifies == 2 && stats.errors == 1 && stats.read_sectors[0] == 3 &&
             stats.written_sectors == std::array<std::uint64_t,2>{2,1} &&
             stats.flushes == std::array<std::uint64_t,2>{1,1},"AHCI evidence accounts for both ports");
        need(disk.stats().seeds.records == system_rules + 1 && extra.stats().seeds.records == data_rules + 1,
             "AHCI writes publish seeded corrections on both ports");
    }
    {
        QssdDisk disk(system,QssdDisk::Access::ReadOnly), extra(data,QssdDisk::Access::ReadOnly);
        std::array<std::uint8_t,1024> recovered{};
        std::array<std::uint8_t,512> last{};
        need(disk.read(lba,2,recovered.data()) && recovered == pattern &&
             extra.read(data_lba,1,last.data()) && std::equal(last.begin(),last.end(),pattern.begin()),
             "Both original QSSD journals replay the persisted AHCI writes");
    }
    using Session = reverse_windows::AndroidBootSession;
    const auto report = Session::check_hardware(system,-1,0,{}, {64ULL<<20,64ULL<<20},{},{},true,true);
    need(report.find("\"pci_ahci\":true") != std::string::npos && report.find("\"qssd_ahci\":true") != std::string::npos,
         "Android's AHCI preflight verifies both the PCI class and disk capacity");
    const auto installed = temp.path / "installed.rqvd";
    write_system_esp(installed);
    constexpr auto ram = 64ULL << 20;
    Session session(installed,0,Session::BootSource::UefiDisk,-1,0,{ram,ram},{},{},{},{},false,
                    PcMotherboardC06::CpuClock::Standard,0,Session::OpticalAccess::Direct,true);
    need(session.step(1024) == Session::Step::Halted, "Boot the installed EFI loader");
    const auto diagnostics = session.diagnostic(false);
    need(diagnostics.find("\"transport\":\"ahci\"") != std::string::npos &&
         diagnostics.find("\"seeded_storage\":{\"write_enabled\":true") != std::string::npos,
         "An installed QSSD boots its EFI loader with SATA selected");
    std::cout << "QSSD_AHCI_PASS sata_path=1 system_bytes=" << system_bytes << " data_bytes=" << data_bytes
              << " dma_above_4gib=1 prdt_write_read=1 msi=1 persisted=1 installed_efi=1 seeded_both_ports=1\n";
}

void check_writable_nvme_and_gop() {
    using reverse_windows::GuestGpuC08;
    using reverse_windows::GuestVbeFabric;
    using reverse_windows::QssdDisk;
    using reverse_windows::QssdNvme;
    using reverse_windows::QssdUefiGop;
    TempDirectory temp;
    const auto system = temp.path / "system.rqvd", data = temp.path / "data.rqvd";
    constexpr auto system_bytes = 2'000'000'000'000ULL;
    constexpr auto data_bytes = 8ULL << 50;
    QssdDisk::create_bytes(system,system_bytes);
    QssdDisk::create_bytes(data,data_bytes);
    const UdfInstaller fixture;
    QssdInstallerMedia installer(fixture.iso_size,[&](auto offset,auto* out,auto size) {
        return fixture.read(offset,out,size);
    });
    Bytes payload(fixture_nvme_transfer);
    for (std::size_t i = 0; i < payload.size(); ++i) payload[i] = UdfInstaller::pattern(i + 4096);
    std::fill_n(payload.begin()+QssdNvme::page*16,QssdNvme::page*8,0x5a);
    const std::uint64_t lba = 0x80000200;
    constexpr auto bytes_per_block = 512;
    {
        QssdDisk disk(system,QssdDisk::Access::ReadWrite,{},reverse_windows::qssd_seed::system_seed);
        QssdDisk extra(data);
        PcMachine pc(1200ULL << 20,96ULL << 20);
        pc.cpu.memory.configure_qram_packed();
        GuestVbeFabric scanout(pc);
        QssdUefiEntry firmware(pc);
        firmware.boot(installer,true,&disk);
        std::vector<reverse_windows::PrimeStorageTraceEvent> traced;
        PcMotherboardC06 board(pc,&disk,{},0,temp.path / "vram.rqvd",&extra,{},false,{},
                                PcMotherboardC06::CpuClock::Standard,&installer,{},true,PcMotherboardC06::QssdBus::Nvme);
        board.set_storage_trace([&](const auto& entry) { traced.push_back(entry); });
        need(board.attached_qssd_nvme() && board.attached_installer_usb3() &&
             !board.attached_atapi() && !board.attached_ata() && !board.attached_data_ata(),
             "Modern profile attaches USB installer and two NVMe namespaces");
        auto& cpu = pc.cpu;
        board.run(1024);
        need(cpu.halted && !cpu.fault && firmware.evidence().returned &&
             firmware.evidence().boot_return_status == 0,"Record real EFI loader return status");
        auto thunk = [&](unsigned n) { return cpu.read64(QssdUefiServices::boot_services + 24 + n * 8); };
        const auto call = [&](std::uint64_t function,std::uint64_t a,std::uint64_t b=0,
                              std::uint64_t c=0,std::uint64_t d=0,std::initializer_list<std::uint64_t> extra_args={}) {
            return call_efi(pc,board,function,a,b,c,d,extra_args);
        };
        constexpr unsigned guid=0x60000, out=0x60020, size=0x60028, info=0x60030;
        constexpr unsigned sample=0x61000;
        cpu.memory.write_block(guid,QssdUefiGop::guid.data(),QssdUefiGop::guid.size());
        need(!call(thunk(37),guid,0,out),"Real EFI guest locates GOP");
        const auto gop=cpu.read64(out);
        need(gop==QssdUefiGop::interface && pc.video_info().graphics,"GOP activates guest framebuffer");
        need(board.attached_gpu() && !board.attached_gpu()->claims(RWGPU_SCANOUT_BAR_DEFAULT) &&
             !board.attached_gpu()->framebuffer_mmio_writes(), "Firmware GOP does not require PCI scanout decoding");
        const auto verify_edid = [&](const QssdUefiGop::Guid& id) {
            cpu.memory.write_block(guid,id.data(),id.size());
            need(!call(thunk(32),QssdUefiGop::handle,guid,0,0,{0,4}),
                 "EFI_OPEN_PROTOCOL_TEST_PROTOCOL accepts a null interface buffer for EDID");
            need(!call(thunk(16),QssdUefiGop::handle,guid,out),"GOP handle publishes its virtual display EDID");
            const auto descriptor=cpu.read64(out);
            need(cpu.read32(descriptor)==128,"EDID has a complete base block");
            std::array<std::uint8_t,128> bytes{};
            cpu.memory.read_block(cpu.read64(descriptor+8),bytes.data(),bytes.size());
            need(bytes[0]==0 && bytes[1]==0xff && bytes[7]==0 &&
                 (std::accumulate(bytes.begin(),bytes.end(),0U)&0xff)==0,
                 "Virtual EDID has the specified header and checksum");
            need((bytes[56]|((bytes[58]&0xf0)<<4))==1024 && (bytes[59]|((bytes[61]&0xf0)<<4))==768,
                 "Virtual EDID describes Prime's 1024 by 768 preferred GOP mode");
        };
        verify_edid(QssdUefiGop::edid_discovered_guid);
        verify_edid(QssdUefiGop::edid_active_guid);
        need(!call(cpu.read64(gop),gop,2,size,info) && cpu.read64(size)==36 &&
             cpu.read32(cpu.read64(info)+4)==1280,"EFI QueryMode publishes a supported mode");
        need(!call(cpu.read64(gop+8),gop,2),"EFI SetMode selects 1280 x 720");
        const auto screen=pc.video_info();
        need(screen.width==1280 && screen.height==720 && !cpu.read32(screen.physical_address),
             "GOP mode is visible to the Android framebuffer presenter");
        cpu.write32(sample,0x003d70aa);
        need(!call(cpu.read64(gop+16),gop,sample,0,0,{0,4,3,7,5,0}),
             "EFI Blt paints into the actual guest framebuffer");
        need(cpu.read32(screen.physical_address + 3*screen.pitch + 4*4)==0x003d70aa &&
             cpu.read32(screen.physical_address + 7*screen.pitch + 10*4)==0x003d70aa,
             "GOP leaves the guest's exact pixels in the framebuffer");
        need(!scanout.capture(screen.width,screen.height).empty(), "Firmware frame reaches scanout");
        constexpr std::array<std::uint8_t,16> block_guid{0x21,0x5b,0x4e,0x96,0x59,0x64,0xd2,0x11,0x8e,0x39,
                                                         0x00,0xa0,0xc9,0x69,0x72,0x3b};
        cpu.memory.write_block(guid,block_guid.data(),block_guid.size());
        cpu.write64(size,24);
        need(!call(thunk(19),2,guid,0,size,{sample}) && cpu.read64(size)==24,
             "EFI enumerates the whole USB, its partition and the QSSD");
        need(!call(thunk(16),QssdUefiServices::installer_disk_handle,guid,out),"EFI exposes the entire USB disk");
        const auto usb_blocks=cpu.read64(out), usb_media=cpu.read64(usb_blocks+8);
        need(!cpu.read8(usb_media+6) && cpu.read8(usb_media+7) &&
             !call(cpu.read64(usb_blocks+24),usb_blocks,1,1,bytes_per_block,{sample}) &&
             cpu.read64(sample)==0x5452415020494645ULL && firmware.evidence().block_reads==1,
             "EFI reads the USB GPT through its read-only parent device");
        check_storage_security(pc,board);
        check_hsti_report(pc,board);
        need(!call(thunk(16),QssdUefiServices::target_handle,guid,out),"UEFI exposes the writable QSSD");
        const auto blocks=cpu.read64(out), disk_media=cpu.read64(blocks+8);
        need(!cpu.read8(disk_media+6) && !cpu.read8(disk_media+7) &&
             cpu.read64(disk_media+24)==disk.sectors()-1,"EFI target is the whole 2 TB QSSD");
        cpu.memory.write_block(sample,payload.data(),bytes_per_block);
        need(!call(cpu.read64(blocks+32),blocks,1,lba-1,bytes_per_block,{sample}) &&
             !call(cpu.read64(blocks+40),blocks),"EFI Block I/O writes and flushes to the actual QSSD");
        cpu.memory.fill(sample,0,bytes_per_block);
        need(!call(cpu.read64(blocks+24),blocks,1,lba-1,bytes_per_block,{sample}) &&
             cpu.read8(sample)==payload[0] && firmware.evidence().target_reads==1,
             "EFI Block I/O reads its own persistent sector");
        constexpr std::array<std::uint8_t,16> path_guid{0x91,0x6e,0x57,0x09,0x3f,0x6d,0xd2,0x11,
                                                        0x8e,0x39,0x00,0xa0,0xc9,0x69,0x72,0x3b};
        constexpr std::array<std::uint8_t,38> expected_path{
            2,1,12,0,0xd0,0x41,0x03,0x0a,0,0,0,0, // PCI root PNP0A03, UID 0.
            1,1,6,0,0,5,                         // PCI device 5, function 0.
            3,23,16,0,1,0,0,0,0x02,0x52,0x57,0,0,0,0,1, // NVMe namespace 1 and EUI-64.
            0x7f,0xff,4,0
        };
        cpu.memory.write_block(guid,path_guid.data(),path_guid.size());
        need(!call(thunk(16),QssdUefiServices::target_handle,guid,out),
             "EFI exposes the target QSSD device path");
        std::array<std::uint8_t,expected_path.size()> target_path{};
        cpu.memory.read_block(cpu.read64(out),target_path.data(),target_path.size());
        need(target_path == expected_path,"EFI target identifies PCI 00:05.0 and NVMe namespace 1 with its EUI-64");
        constexpr auto dsdt = reverse_windows::AcpiC06::dsdt_address;
        Bytes aml(cpu.read32(dsdt+4));
        cpu.memory.read_block(dsdt,aml.data(),aml.size());
        constexpr std::uint8_t root_identity[]{'P','C','I','0',
            0x08,'_','H','I','D',0x0c,0x41,0xd0,0x0a,0x08,
            0x08,'_','C','I','D',0x0c,0x41,0xd0,0x0a,0x03,0x08,'_','U','I','D',0};
        need(std::search(aml.begin(),aml.end(),std::begin(root_identity),std::end(root_identity)) != aml.end() &&
             get(target_path.data()+4,4)==0x0a0341d0 && get(target_path.data()+8,4)==0,
             "Firmware PCI0 declares the PNP0A03 compatible ID and UID of the published EFI PciRoot(0)");

        const auto select = [&](unsigned offset,unsigned device=QssdNvme::pci_device) {
            return cpu.out_hook(0xcf8,4,0x80000000U | (device << 11) | offset);
        };
        using reverse_windows::PrimePciEcam;
        constexpr auto nvme_ecam = PrimePciEcam::base + (QssdNvme::pci_device << 15);
        constexpr auto xhci_ecam = PrimePciEcam::base + (QssdUsb3Installer::pci_device << 15);
        constexpr auto bar=QssdNvme::initial_bar;
        constexpr unsigned result=0x62000, guest_pc=0x90000;
        Bytes guest_program;
        const auto operand = [&](std::uint64_t value,unsigned width) {
            const auto at = guest_program.size();
            guest_program.resize(at + width);
            put(guest_program.data() + at,value,width);
        };
        const auto address = [&](std::uint64_t physical) {
            guest_program.insert(guest_program.end(),{0x48,0xb8}); // MOV RAX,imm64
            operand(physical,8);
        };
        const auto read = [&](std::uint64_t physical,unsigned slot) {
            address(physical);
            guest_program.insert(guest_program.end(),{0x8b,0x00,0xa3}); // MOV EAX,[RAX]; MOV [moffs64],EAX
            operand(result+4U*slot,8);
        };
        const auto write = [&](std::uint64_t physical,std::uint32_t value,bool word=false) {
            address(physical);
            if (word) guest_program.push_back(0x66);
            guest_program.insert(guest_program.end(),{0xc7,0x00}); // MOV [RAX],imm32 or imm16
            operand(value,word ? 2 : 4);
        };
        const auto execute = [&] {
            guest_program.push_back(0xf4);
            cpu.memory.write_block(guest_pc,guest_program.data(),guest_program.size());
            cpu.eip=guest_pc; cpu.halted=false;
            board.run(128);
            if (cpu.fault) throw std::runtime_error(cpu.fault->describe());
            need(cpu.halted,"The PCIe/doorbell fixture completed its real AMD64 instructions");
            guest_program.clear();
        };
        constexpr auto preserved_selector = 0x80000008U;
        need(cpu.out_hook(0xcf8,4,preserved_selector),"Save a legacy PCI selector before using ECAM");
        const auto before = board.pci_config_evidence();
        const auto attempts_before = board.pci_config_write_attempts_by_device();
        read(nvme_ecam,0); read(nvme_ecam+8,1);
        read(PrimePciEcam::base+(2U<<15),2); // No legacy IDE in the modern profile.
        read(nvme_ecam+(1U<<12),3);          // Function 1 is absent.
        read(nvme_ecam+(1U<<20),4);          // Bus 1 must not alias bus 0.
        read(nvme_ecam+0x100,5);            // Express function: no extended capability.
        read(xhci_ecam+0x100,12);           // Conventional function: nothing beyond 256 bytes.
        write(nvme_ecam+0x10,UINT32_MAX); read(nvme_ecam+0x10,6);
        write(nvme_ecam+0x10,bar); read(nvme_ecam+0x10,7);
        write(nvme_ecam+4,6,true); read(nvme_ecam+4,8); // Memory Space / Bus Master Enable.
        write(nvme_ecam+(1U<<12)+4,0);
        write(nvme_ecam+0x104,0);           // No alias to the command register.
        read(xhci_ecam,9); write(xhci_ecam+4,6); read(xhci_ecam+4,10);
        read(QssdUsb3Installer::initial_bar,11);
        execute();
        const auto read_result = [&](unsigned slot) { return cpu.read32(result+4U*slot); };
        need(read_result(0)==0x00015257 && read_result(1)>>8==QssdNvme::pci_class &&
             read_result(2)==UINT32_MAX && read_result(3)==UINT32_MAX &&
             read_result(4)==UINT32_MAX && read_result(5)==0 && read_result(12)==UINT32_MAX,
             "Real ECAM reads identify NVMe and keep absent/extended addresses distinct");
        need(read_result(6)==0xffffc000 && read_result(7)==bar && (read_result(8)&0xffff)==6 &&
             read_result(9)==0x00025257 && (read_result(10)&0xffff)==6 && read_result(11)==0x01000040 &&
             board.attached_qssd_nvme()->evidence().pci_command==6,
             "Real ECAM writes configure the 16 KiB NVMe BAR and enable the xHCI BAR");
        const auto ecam_stats = board.pci_config_evidence();
        const auto attempts_after = board.pci_config_write_attempts_by_device();
        need(attempts_after[0] == attempts_before[0] && attempts_after[1] == attempts_before[1] + 5 &&
             attempts_after[2] == attempts_before[2] + 1 && attempts_after[3] == attempts_before[3] + 1,
             "PCI counters include NVMe extended-config rejection and distinguish absent functions");
        need(ecam_stats.ecam_reads-before.ecam_reads==12 && ecam_stats.bus_scan_attempts-before.bus_scan_attempts==5 &&
             ecam_stats.ecam_write_attempts-before.ecam_write_attempts==7 &&
             ecam_stats.ecam_writes_routed-before.ecam_writes_routed==5 &&
             ecam_stats.ecam_writes_rejected-before.ecam_writes_rejected==2 &&
             ecam_stats.absent_function-before.absent_function==1 && ecam_stats.read_only-before.read_only==1 &&
             ecam_stats.first_ecam_read && ecam_stats.first_ecam_read->mmio_address==nvme_ecam &&
             ecam_stats.first_ecam_write && ecam_stats.first_ecam_write->register_offset==0x10,
             "PCI diagnostics separate vendor-ID probes from routed and rejected MMIO writes");
        need(cpu.in_hook(0xcf8,4)==preserved_selector && ecam_stats.selector_writes==before.selector_writes,
             "ECAM must not drive the legacy selector register");
        need(select(4) &&
             cpu.in_hook(0xcfc,2)==6 && cpu.in_hook(0xcf8,4)==(0x80000004U | (QssdNvme::pci_device<<11)),
             "ECAM and CF8/CFC reach the same endpoint while the selector remains independent");
        // Windows can access individual PCI configuration lanes. Exercise the real x86/ECAM
        // split-write path and the legacy mechanism against both devices' live decoders.
        constexpr std::uint32_t moved_nvme = 0xe1104000, moved_usb = 0xe130c000;
        const auto relocated = [&](std::uint64_t ecam,std::uint32_t base) {
            write(ecam+4,0,true);
            write(ecam+0x10,0xffff,true);
            write(ecam+0x12,0xffff,true);
            read(ecam+0x10,12);
            write(ecam+0x10,base & 0xffff,true);
            write(ecam+0x12,base >> 16,true);
            write(ecam+4,6,true);
            read(ecam+0x10,13);
            execute();
            need(read_result(12)==0xffffc000 && read_result(13)==base,
                 "Guest halfword stores must size and relocate BAR0 through ECAM");
        };
        relocated(nvme_ecam,moved_nvme);
        relocated(xhci_ecam,moved_usb);
        need(cpu.read32(xhci_ecam+8)>>8==0x0c0330 && cpu.read32(moved_nvme+8)==0x00010300 &&
             cpu.read32(moved_usb)==0x01000040 &&
             !board.attached_qssd_nvme()->owns(bar) &&
             !board.attached_installer_usb3()->owns(QssdUsb3Installer::initial_bar),
             "The two new BARs decode live controller registers and release the original addresses");
        for (const auto device : {QssdNvme::pci_device,QssdUsb3Installer::pci_device}) {
            const auto restored = device == QssdNvme::pci_device ? bar : QssdUsb3Installer::initial_bar;
            auto current = device == QssdNvme::pci_device ? moved_nvme : moved_usb;
            need(select(4,device) && cpu.out_hook(0xcfc,2,0) && select(0x10,device),
                 "Disable PCI memory decoding before restoring the BAR");
            need(cpu.out_hook(0xcfc,4,UINT32_MAX) && cpu.in_hook(0xcfc,4)==0xffffc000 &&
                 (device!=QssdNvme::pci_device || board.attached_qssd_nvme()->evidence().bar0==current),
                 "An NVMe size probe retains the previous BAR address in telemetry");
            need(cpu.out_hook(0xcfc,4,current) && cpu.out_hook(0xcff,1,0xd0) && cpu.in_hook(0xcfc,4)==0 &&
                 cpu.out_hook(0xcfe,1,0x08) && cpu.in_hook(0xcfc,4)==0 && cpu.out_hook(0xcff,1,0xe1),
                 "Out-of-window lanes do not expose an invalid MMIO decoder");
            current = 0xe1080000 | (current & 0xffff);
            need(cpu.in_hook(0xcfc,4)==current,"The final byte makes the retained middle lane visible");
            for (unsigned lane=0; lane<4; ++lane) {
                const auto mask = 0xffU << (lane*8);
                current = (current & ~mask) | (restored & mask);
                need(cpu.out_hook(0xcfc+lane,1,(restored>>(lane*8)) & 0xff) && cpu.in_hook(0xcfc,4)==current,
                     "BAR0 reflects each restored PCI byte lane and retains its neighbors");
            }
            need(cpu.in_hook(0xcfc,4)==restored && select(4,device) && cpu.out_hook(0xcfc,2,6),
                 "Legacy PCI byte writes restore each controller before performing I/O");
        }
        std::cout << "PCI_STORAGE_BAR_LANES_PASS nvme=1 xhci=1 apertures=2 acpi_root_uid=0 legacy_efi_path=1\n";
        constexpr unsigned asq=0x20000, acq=0x24000, sq=0x25000, cq=0x26000, ns=0x27000, prp=0x28000;
        constexpr unsigned buffer=0x100000 + 0x20000, admin_depth=256, io_depth=16;
        constexpr auto aqa=((admin_depth-1) << 16) | (admin_depth-1);
        cpu.memory.fill(asq,0,prp + QssdNvme::page - asq);
        cpu.write32(bar+0x24,aqa);
        cpu.write64(bar+0x28,asq+1); cpu.write64(bar+0x30,acq);
        cpu.write32(bar+0x14,1);
        const auto rejected=board.attached_qssd_nvme()->evidence();
        need(cpu.read32(bar+0x1c)==2 && rejected.csts==2 && rejected.enable_attempts==1 &&
             rejected.enable_rejections==1 && std::string_view(rejected.last_fault)=="invalid_admin_queue_addresses",
             "An unaligned admin SQ base produces a controller fatal status");
        cpu.write32(bar+0x14,0);
        need(cpu.read32(bar+0x1c)==0,"Disabling NVMe clears the controller fatal status");
        cpu.write64(bar+0x28,asq); cpu.write64(bar+0x30,acq);
        cpu.write32(bar+0x24,aqa); cpu.write32(bar+0x14,1);
        need(cpu.read32(bar+0x24)==aqa && cpu.read32(bar+0x14)==1 && cpu.read32(bar+0x1c)==1,
             "NVMe enables a 256-entry admin pair before I/O entry sizes are set");
        unsigned tail[2]{};
        const auto enqueue = [&](bool admin,unsigned cmd,unsigned nsid,std::uint64_t addr,
                                 std::uint64_t list,std::uint64_t cdw10,unsigned cdw12) {
            const auto index = unsigned(!admin);
            const auto depth = admin ? admin_depth : io_depth;
            const auto number = tail[index]++;
            const auto slot = number % depth;
            std::array<std::uint8_t,64> request{};
            request[0] = cmd;
            put(request.data()+2,number+1,2); put(request.data()+4,nsid,4);
            put(request.data()+24,addr,8); put(request.data()+32,list,8);
            put(request.data()+40,cdw10,8); put(request.data()+48,cdw12,4);
            cpu.memory.write_block((admin?asq:sq)+slot*64,request.data(),request.size());
            if (admin && number==0) {
                write(bar+0x1000,(slot+1)%depth); // First Identify doorbell from the same guest CPU.
                execute();
            } else cpu.write32(bar+0x1000+index*8,(slot+1)%depth);
            return number;
        };
        const auto submit = [&](bool admin,unsigned cmd,unsigned nsid,std::uint64_t addr,
                                std::uint64_t list,std::uint64_t cdw10,unsigned cdw12,unsigned status=0) {
            const auto number = enqueue(admin,cmd,nsid,addr,list,cdw10,cdw12);
            const auto index = unsigned(!admin);
            const auto depth = admin ? admin_depth : io_depth;
            const auto slot = number % depth;
            const auto next = (slot+1) % depth;
            const auto completion=(admin?acq:cq)+slot*16;
            need(cpu.read16(completion+8)==next && cpu.read16(completion+10)==index &&
                 cpu.read16(completion+12)==number+1 &&
                 cpu.read16(completion+14) == ((status<<1) | (1U ^ ((number/depth)&1U))),
                 "AMD64 NVMe command completed with the exact queue head, status and phase");
            cpu.write32(bar+0x1004+index*8,next);
        };
        submit(true,6,0,ns,0,1,0);
        need(cpu.read16(ns)==0x5257 && cpu.read8(ns+512)==0x66 && cpu.read8(ns+513)==0x44,
             "Identify Controller works before the guest sets I/O entry sizes");
        need(cpu.read32(ns+516)==2 && !(cpu.read16(ns+520)&16) && !cpu.read8(ns+525),
             "Both namespaces use current feature values and have no volatile write cache");
        std::cout << "PCI_ECAM_NVME_IDENTIFY_PASS vendor_probes=5 routed=5 rejected=2 xhci_mmio=1\n";
        const auto revision = cpu.read64(ns + 64);
        need(cpu.read8(ns + 260) == 3 && !(cpu.read16(ns + 256) & 4) && revision == 0x2020202020312e30ULL,
             "Identify advertises one read-only firmware slot with no firmware download support");
        submit(true,2,0,ns,0,(127U << 16) | 3,0);
        need(cpu.read8(ns) == 1 && cpu.read64(ns + 8) == revision && !cpu.read64(ns + 16),
             "The active firmware slot and revision match Identify Controller");
        for (unsigned i=0;i<63;++i) cpu.write64(prp+i*8,buffer+(i+1)*QssdNvme::page);
        constexpr auto log_bytes = fixture_nvme_transfer;
        constexpr unsigned firmware_log_id = 3, revision_offset = 8;
        const auto log_dword10 = ((log_bytes / 4 - 1) << 16) | firmware_log_id;
        cpu.memory.fill(buffer,0xa5,log_bytes);
        submit(true,2,0,buffer,prp,log_dword10,revision_offset);
        Bytes firmware_log(log_bytes), expected_firmware_log(log_bytes);
        cpu.memory.read_block(buffer,firmware_log.data(),firmware_log.size());
        put(expected_firmware_log.data(),revision,8);
        need(firmware_log == expected_firmware_log,
             "Get Log Page reads a valid offset and pads the original 256 KiB request across multiple PRPs");
        need(traced.back().nvme_log && traced.back().nvme_log->lid == firmware_log_id &&
             traced.back().nvme_log->bytes == log_bytes && traced.back().nvme_log->offset == revision_offset,
             "The trace identifies the log page, requested bytes and offset");
        submit(true,2,0,ns,0,(127U << 16) | firmware_log_id,516,2);
        need(traced.back().rejected && traced.back().nvme_log && traced.back().nvme_log->offset == 516,
             "Offsets beyond the natural end of the log are rejected and traced");
        submit(true,6,0,ns,0,1,0);
        need(cpu.read8(ns + 261) == 4 && (cpu.read16(ns + 256) & 1),
             "Identify advertises the implemented log pages and Security Send/Receive commands");
        cpu.memory.fill(ns,0xaa,513);
        submit(true,0x82,0,ns,0,512ULL << 32,0);
        const auto& security_trace = traced.back();
        need(security_trace.nvme_security && security_trace.status == 0 &&
             security_trace.nvme_security->bytes == 512 && security_trace.nvme_security->protocol == 0 &&
             security_trace.nvme_security->page == 0 && security_trace.nvme_security->namespace_id == 0,
             "The NVMe trace identifies the security request and successful completion");
        Bytes discovery(512), expected_discovery(512);
        expected_discovery[7] = 1;
        cpu.memory.read_block(ns,discovery.data(),discovery.size());
        need(discovery == expected_discovery && cpu.read8(ns+512) == 0xaa,
             "NVMe Security Receive returns the padded discovery list and observes the transfer boundary");
        cpu.memory.fill(ns,0xaa,5);
        submit(true,0x82,0,ns,0,(4ULL << 32) | (1U << 8),0);
        need(cpu.read32(ns) == 0 && cpu.read8(ns+4) == 0xaa,
             "NVMe Security Receive returns the certificate list header for SPSP 0001h");
        submit(true,0x82,0,ns,0,(512ULL << 32) | (1U << 24),0,2);
        submit(true,0x81,0,ns,0,512ULL << 32,0,2);
        need(traced.back().rejected && traced.back().nvme_security && traced.back().opcode == 0x81,
             "The NVMe trace captures rejected Security Send commands");
        std::cout << "QSSD_NVME_SECURITY_ADMIN_PASS oacs=1 discovery=512 certificates=4 unsupported=2\n";
        submit(true,6,0,ns,0,2,0);
        need(cpu.read32(ns)==1 && cpu.read32(ns+4)==2,"Both QSSD namespaces are in the active namespace list");
        const auto system_eui=get(target_path.data()+26,8);
        submit(true,6,1,ns,0,0,0);
        need(!(cpu.read8(ns+24)&4),"The system namespace does not advertise deallocated-block errors");
        need(cpu.read64(ns)==disk.sectors() && cpu.read64(ns+8)==disk.sectors() &&
             cpu.read64(ns+16)==disk.sectors() && !cpu.read8(ns+99) && cpu.read8(ns+130)==9 &&
             cpu.read64(ns+120)==system_eui,"NSID 1 reports the writable capacity and EFI device-path EUI-64");
        submit(true,6,1,ns,0,3,0);
        need(cpu.read32(ns)==0x801 && cpu.read64(ns+4)==system_eui && !cpu.read32(ns+12),
             "The NSID 1 descriptor list reports the same EUI-64 as Identify Namespace");
        submit(true,6,2,ns,0,0,0);
        need(!(cpu.read8(ns+24)&4),"The data namespace does not advertise deallocated-block errors");
        need(cpu.read64(ns)==extra.sectors() && !cpu.read8(ns+99),"Data QSSD full 64-bit capacity is writable");
        while (tail[0]<=admin_depth) submit(true,0x0a,0,0,0,7,0);
        const auto& features = board.attached_qssd_nvme()->feature_history();
        need(features.count == 8, "Feature history remains bounded across admin queue wrap");
        for (std::size_t i = 0; i < features.count; ++i) {
            const auto& query = features.oldest_first(i);
            need(query.cid == tail[0] - features.count + i + 1 && query.opcode == 0x0a &&
                 query.cdw10 == 7 && query.cdw11 == 0 && query.status == 0,
                 "Recent Features are ordered by the completion seen by the guest");
        }
        cpu.write32(bar+0x14,0x460001);
        need(cpu.read32(bar+0x14)==0x460001 && cpu.read32(bar+0x1c)==1,
             "The guest can set I/O entry sizes while keeping the admin pair Ready");
        constexpr auto io_queue=((io_depth-1) << 16) | 1;
        submit(true,5,0,cq,0,(1ULL<<32) | io_queue,0);
        submit(true,1,0,sq,0,(0x10001ULL<<32) | io_queue,0);
        const auto check_address = [&](unsigned opcode, unsigned nsid, std::uint64_t sector,
                                       unsigned sectors, unsigned status) {
            const auto event = std::find_if(traced.rbegin(),traced.rend(),[](const auto& row) {
                return row.nvme_io.has_value();
            });
            need(event != traced.rend() && event->opcode == opcode && event->status == status &&
                 event->nvme_io->namespace_id == nsid && event->nvme_io->lba == sector &&
                 event->nvme_io->sectors == sectors,
                 "Trace preserves the address, namespace and count of the NVMe I/O");
        };
        cpu.memory.write_block(buffer,payload.data(),payload.size());
        submit(false,1,1,buffer,prp,lba,payload.size()/512-1);
        check_address(1,1,lba,payload.size()/512,0);
        submit(false,0,0xffffffff,0,0,0,0);
        cpu.memory.fill(buffer,0,payload.size());
        submit(false,2,1,buffer,prp,lba,payload.size()/512-1);
        check_address(2,1,lba,payload.size()/512,0);
        Bytes readback(payload.size());
        cpu.memory.read_block(buffer,readback.data(),readback.size());
        need(readback==payload,"NVMe reads the exact 256 KiB previously written through PRPs");
        need(disk.stats().seeds.blocks>=8,"NVMe writes the repeated range through seeded QSSD storage");
        submit(false,1,2,buffer,0,extra.sectors()-1,0);
        check_address(1,2,extra.sectors()-1,1,0);
        submit(false,2,1,buffer,0,disk.sectors(),0,0x80);
        check_address(2,1,disk.sectors(),1,0x80);
        const auto counters=board.attached_qssd_nvme()->evidence();
        need(counters.written_sectors[0]==512 && counters.read_sectors[0]==512 &&
             counters.written_sectors[1]==1 && counters.flushes[0]==1 && counters.flushes[1]==1 &&
             counters.errors==4 && disk.stats().commits==2 && extra.stats().commits==1,
             "QSSD NVMe counts confirmed transactions and rejected log, security and LBA requests");
        need(counters.pci_config_reads && counters.pci_config_writes && counters.pci_id_reads && counters.bar_probes &&
             counters.mmio_reads && counters.mmio_writes && counters.status_reads &&
             counters.doorbell_writes >= 2 * (tail[0] + tail[1]) &&
             counters.enable_attempts==2 && counters.enable_rejections==1 &&
             counters.admin_received==tail[0] && counters.io_received==tail[1],
             "NVMe diagnostics distinguish enumeration, MMIO, enable retry, and command queues");

        unsigned admin_completion = tail[0];
        const auto deferred = acq + (admin_completion % admin_depth) * 16;
        const std::array old_completion{cpu.read64(deferred),cpu.read64(deferred+8)};
        const auto pending_aer_cid = enqueue(true,0x0c,0,0,0,0,0) + 1;
        need(board.attached_qssd_nvme()->evidence().async_request_pending &&
             cpu.read64(deferred)==old_completion[0] && cpu.read64(deferred+8)==old_completion[1],
             "The controller holds an asynchronous event request without posting a completion");
        const auto consume_admin = [&](unsigned cid,unsigned status,std::uint32_t result=0) {
            const auto number = admin_completion++;
            const auto slot = number % admin_depth;
            const auto completion = acq + slot * 16;
            const auto phase = 1U ^ ((number/admin_depth)&1U);
            need(cpu.read32(completion)==result && !cpu.read16(completion+10) && cpu.read16(completion+12)==cid &&
                 cpu.read16(completion+14)==((status<<1) | phase),
                 "The admin completion reports the exact command, result and status");
            cpu.write32(bar+0x1004,(slot+1)%admin_depth);
        };
        const auto excess_aer_cid = enqueue(true,0x0c,0,0,0,0,0) + 1;
        consume_admin(excess_aer_cid,0x105);
        need(board.attached_qssd_nvme()->evidence().async_request_pending,
             "The controller preserves the first event request when it rejects a second");
        const auto abort_cid = enqueue(true,0x08,0,0,0,pending_aer_cid << 16,0) + 1;
        consume_admin(abort_cid,0);
        consume_admin(pending_aer_cid,0x07);
        need(!board.attached_qssd_nvme()->evidence().async_request_pending,
             "Aborting the pending event request releases the async slot");
        consume_admin(enqueue(true,6,0,ns,0,1,0) + 1,0);
        enqueue(true,0x0c,0,0,0,0,0);
        need(board.attached_qssd_nvme()->evidence().async_request_pending,
             "A new event request can use the released async slot");
        constexpr auto msi_capability_word = 0x00800005U | (reverse_windows::QssdNvmeMsix::capability << 8);
        need(select(0x50) && cpu.in_hook(0xcfc,4) == msi_capability_word &&
             select(0x54) && cpu.out_hook(0xcfc,4,0xfee3f00c) &&
             select(0x58) && cpu.out_hook(0xcfc,4,1) && cpu.in_hook(0xcfc,4) == 1 &&
             select(0x5c) && cpu.out_hook(0xcfc,2,0x4980) && cpu.in_hook(0xcfc,2) == 0x4980 &&
             select(0x50) && cpu.out_hook(0xcfe,2,1),"Configure NVMe MSI vector");
        cpu.write32(PcMachine::kLocalApicAddress + 0xf0,0x1ff);
        cpu.write32(PcMachine::kLocalApicAddress + 0xd0,0x01000000);
        cpu.write32(bar+0x0c,1);
        cpu.memory.fill(ns,0xaa,13);
        const auto masked_cid = enqueue(true,0x0a,0,ns,0,0xd0,0) + 1;
        need(board.interrupt_state().pending != 0x80,"INTMS masks the completion message");
        cpu.write32(bar+0x10,1);
        need(board.interrupt_state().pending != 0x80,"An MSI address above 4 GiB must not alias the local APIC");
        cpu.write32(bar+0x0c,1);
        need(select(0x58) && cpu.out_hook(0xcfc,4,0),"Route the message to the virtual xAPIC");
        cpu.write32(bar+0x10,1);
        need(board.interrupt_state().pending == 0x80,"INTMC delivers the captured Windows MSI after unmasking");
        const auto has_msi = [&](bool rejected) {
            return std::any_of(traced.begin(),traced.end(),[&](const auto& event) {
                return std::string_view(event.phase) == "msi" && event.unit == 0xfee3f00c &&
                       event.tag == 0x4980 && event.opcode == 0x80 && event.rejected == rejected;
            });
        };
        need(has_msi(true) && has_msi(false),"capture distinguishes rejected and delivered NVMe MSI");
        consume_admin(masked_cid,0,0x4e504345);
        need(features.oldest_first(features.count - 1).completion_dw0 == 0x4e504345,
             "Feature diagnostic preserves the actual vendor response DW0");
        const auto polling_success = board.attached_qssd_nvme()->evidence();
        need(polling_success.windows_polling_requests == 1 &&
             polling_success.windows_polling_successes == 1 &&
             polling_success.windows_polling_last_status == 0 &&
             polling_success.windows_polling_last_result == 0x4e504345,
             "NVMe diagnostics record the completed Windows polling query");
        need(cpu.read16(ns)==0x0100 && !cpu.read16(ns+2) && !cpu.read32(ns+4) && !cpu.read32(ns+8) &&
             cpu.read8(ns+12)==0xaa,"Get Features D0 returns the exact 12-byte Windows polling configuration");
        consume_admin(enqueue(true,0x0a,0,0,0,0xd0,0) + 1,2);
        consume_admin(enqueue(true,0x0a,1,ns,0,0x12345678000000d0ULL,0) + 1,2);
        const auto& rejected_feature = features.oldest_first(features.count - 1);
        const auto trace_feature = std::find_if(traced.rbegin(),traced.rend(),
            [](const auto& event) { return event.nvme_feature.has_value(); });
        need(rejected_feature.namespace_id == 1 && rejected_feature.cdw11 == 0x12345678 &&
             rejected_feature.cdw10 == 0xd0 && rejected_feature.status == 2 &&
             trace_feature != traced.rend() && trace_feature->nvme_feature->cid == rejected_feature.cid &&
             trace_feature->nvme_feature->cdw11 == rejected_feature.cdw11 &&
             trace_feature->nvme_feature->completion_dw0 == 0,
             "Phone diagnostics and the ISO trace expose the rejected command's original operands");
        consume_admin(enqueue(true,0x0a,0,ns,0,0x1d0,0) + 1,2);
        consume_admin(enqueue(true,0x09,0,ns,0,0xd0,0) + 1,2);
        consume_admin(enqueue(true,0x0a,0,ns+1,0,0xd0,0) + 1,4);
        const auto polling_failure = board.attached_qssd_nvme()->evidence();
        need(polling_failure.windows_polling_requests == 5 &&
             polling_failure.windows_polling_successes == 1 &&
             polling_failure.windows_polling_last_status == 4 &&
             polling_failure.windows_polling_last_result == 0,
             "NVMe diagnostics distinguish rejected queries and exclude Set Features");
        std::cout << "QSSD_NVME_WINDOWS_POLLING_PASS fid=0xd0 result=0x4e504345 revision=0x0100 bytes=12 msi=0x80\n";

        const auto feature = [&](unsigned opcode,unsigned nsid,unsigned fid,unsigned value,
                                 unsigned status=0,unsigned expected=0) {
            const auto cid = enqueue(true,opcode,nsid,0,0,(std::uint64_t(value)<<32)|fid,0) + 1;
            consume_admin(cid,status,expected);
        };
        feature(10,1,5,0);
        feature(9,1,5,17);
        feature(10,1,5,0,0,17);
        feature(10,2,5,0);
        feature(9,UINT32_MAX,5,65535);
        feature(10,2,5,0,0,65535);
        feature(9,2,5,0);
        feature(10,2,5,0);
        feature(9,UINT32_MAX,5,0x10000,2); // DULBE is unsupported in both namespaces.
        feature(9,1,5,1U<<17,2);
        feature(9,1,0x80000005U,42,0x10d);
        feature(10,1,0x105,0,2);
        feature(10,UINT32_MAX,5,0,0x0b);
        for (const auto invalid_nsid : {0U,3U}) {
            feature(9,invalid_nsid,5,77,0x0b);
            feature(10,invalid_nsid,5,0,0x0b);
        }
        feature(10,1,5,0,0,65535);
        for (const auto nsid : {0U,1U,UINT32_MAX}) {
            feature(10,nsid,6,0,2);
            feature(9,nsid,6,0,2);
            feature(9,nsid,6,1,2);
        }
        cpu.write32(bar+0x14,0x464001);
        const auto shut_down = board.attached_qssd_nvme()->evidence();
        need(shut_down.csts==9 && shut_down.flushes[0]==2 && shut_down.flushes[1]==2,
             "Normal shutdown completes after flushing both QSSD namespaces");
        cpu.write32(bar+0x14,0x460001);
        enqueue(true,6,0,ns,0,1,0);
        const auto still_shut_down = board.attached_qssd_nvme()->evidence();
        need(still_shut_down.csts==9 && still_shut_down.admin_received==shut_down.admin_received,
             "Clearing CC.SHN does not restart a shut-down controller");
        cpu.write32(bar+0x14,0);
        need(cpu.read32(bar+0x1c)==0 && !board.attached_qssd_nvme()->evidence().async_request_pending,
             "Disabling the controller discards outstanding event requests");
        tail[0]=0;
        cpu.write32(bar+0x14,0x460001);
        submit(true,6,0,ns,0,1,0);
        admin_completion = tail[0];
        feature(10,1,5,0);
        feature(10,2,5,0);
        feature(10,0,6,0,2);
        std::cout << "QSSD_NVME_ERROR_RECOVERY_PASS namespaces=2 tler_max=65535 reset=0 vwc=absent\n";
        cpu.write32(bar+0x14,0x468001);
        need(cpu.read32(bar+0x1c)==9 && board.attached_qssd_nvme()->evidence().flushes==shut_down.flushes,
             "An abrupt shutdown completes without a normal-shutdown flush");
        cpu.write32(bar+0x14,0);

        constexpr unsigned map_key=0x60038, descriptor_size=0x60040, descriptor_version=0x60048;
        cpu.write64(size,4096);
        need(!call(thunk(4),size,0x64000,map_key,descriptor_size,{descriptor_version}) &&
             !call(thunk(26),QssdUefiServices::image_handle,cpu.read64(map_key)) && firmware.evidence().exited,
             "An x64 guest can keep the framebuffer after leaving UEFI");
        constexpr unsigned store_code=0x90000;
        const Bytes store{0xc7,0x00,0xc5,0x9b,0x1a,0x00,0xf4}; // MOV dword [RAX],001A9BC5h; HLT
        cpu.memory.write_block(store_code,store.data(),store.size());
        cpu.regs[0]=screen.physical_address + 3*screen.pitch + 4*4;
        cpu.eip=store_code;
        cpu.halted=false;
        board.run(32);
        need(!cpu.fault && cpu.halted && scanout.capture(screen.width,screen.height)==
             std::vector<std::uint32_t>{1,4,3,1,1,0xff1a9bc5}, "OS framebuffer store reaches the presenter");
        need(scanout.capture(screen.width,screen.height).empty(), "Static screen does not generate false frames");

        constexpr auto gpu=GuestGpuC08::pci_device;
        constexpr auto gpu_bar=RWGPU_BAR_DEFAULT;
        const auto gpu_attempts_before = board.pci_config_write_attempts_by_device()[0];
        need(select(0,gpu) && cpu.in_hook(0xcfc,4)==GuestGpuC08::pci_id &&
             select(8,gpu) && cpu.in_hook(0xcfc,4)==((GuestGpuC08::pci_class << 8) | 1),
             "The guest sees a separate PCI 3D device");
        need(select(4,gpu) && cpu.out_hook(0xcfd,1,4) && cpu.out_hook(0xcfc,1,6) &&
             cpu.in_hook(0xcfc,2)==0x406 && cpu.read32(gpu_bar + RWGPU_REG_MAGIC)==RWGPU_MAGIC,
             "The guest can enable memory decoding, disable INTx and read the GPU ABI");
        need(board.pci_config_write_attempts_by_device()[0] == gpu_attempts_before + 2,
             "PCI counters include the GPU's legacy configuration attempts and exclude CF8 selection");
        std::ostringstream gpu_evidence;
        board.attached_gpu()->write_json(gpu_evidence);
        need(gpu_evidence.str().find("\"id_reads\":1,\"bar_magic_reads\":1") != std::string::npos,
             "GPU telemetry distinguishes PCI enumeration from a live BAR probe");

        constexpr auto gpu_ecam=PrimePciEcam::base + (gpu << 15);
        constexpr auto moved_scanout=RWGPU_SCANOUT_BAR_DEFAULT + RWGPU_SCANOUT_BAR_BYTES;
        constexpr auto moved_control=RWGPU_SCANOUT_BAR_DEFAULT + RWGPU_SCANOUT_BAR_BYTES / 2;
        const auto relocated_offset=113 * screen.pitch + 253 * 4;
        const auto pixels=UINT64_C(0x003d80220017bb30);
        // Move the endpoint into the upper half after temporarily disabling
        // the two storage BARs and moving the GPU control BAR out of the way.
        write(nvme_ecam+4,0,true); write(xhci_ecam+4,0,true);
        write(gpu_ecam+4,0,true);
        write(gpu_ecam+RWGPU_PCI_SCANOUT_BAR,UINT32_MAX);
        read(gpu_ecam+RWGPU_PCI_SCANOUT_BAR,12);
        write(gpu_ecam+RWGPU_PCI_SCANOUT_BAR,moved_scanout);
        write(gpu_ecam+RWGPU_PCI_CONTROL_BAR,moved_control);
        write(gpu_ecam+4,6,true);
        read(gpu_ecam+RWGPU_PCI_SCANOUT_BAR,13);
        read(moved_scanout+3*screen.pitch+4*4,14); // Earlier pixel was written via GOP.
        address(moved_scanout+relocated_offset);
        guest_program.insert(guest_program.end(),{0x48,0xba}); // MOV RDX,imm64
        operand(pixels,8);
        guest_program.insert(guest_program.end(),{0x48,0x89,0x10}); // MOV [RAX],RDX
        read(screen.physical_address+relocated_offset,15);
        read(moved_scanout+relocated_offset+4,16);
        read(moved_scanout+screen.byte_size,17);
        read(moved_control+RWGPU_REG_MAGIC,18);
        execute();
        need(!board.attached_gpu()->claims(RWGPU_SCANOUT_BAR_DEFAULT) &&
             read_result(12)==~(RWGPU_SCANOUT_BAR_BYTES-1U) && read_result(13)==moved_scanout &&
             read_result(14)==0x001a9bc5U && read_result(15)==std::uint32_t(pixels) &&
             read_result(16)==std::uint32_t(pixels>>32) && read_result(17)==UINT32_MAX &&
             read_result(18)==RWGPU_MAGIC && board.attached_gpu()->framebuffer_mmio_writes(),
             "Guest-relocated BAR0 aliases live GOP pixels, with separate BAR1 and unused addresses disabled");
        need(scanout.capture(screen.width,screen.height)==
             std::vector<std::uint32_t>{1,253,113,2,1,0xff17bb30,0xff3d8022},
             "AMD64 BAR0 store publishes only the two exact modified pixels");
        std::cout << "PRIME_C08_GOP_BAR0_PASS aperture=16777216 firmware_decode=0"
                     " relocated=1 gop_direct=1 pixels=2\n";
        write(gpu_ecam+4,0,true);
        write(gpu_ecam+RWGPU_PCI_SCANOUT_BAR,RWGPU_SCANOUT_BAR_DEFAULT);
        write(gpu_ecam+RWGPU_PCI_CONTROL_BAR,RWGPU_BAR_DEFAULT);
        write(gpu_ecam+4,6,true);
        write(nvme_ecam+4,6,true); write(xhci_ecam+4,6,true);
        execute();
#ifdef REVERSE_WINDOWS_GLES_GUEST
        cpu.write32(gpu_bar + RWGPU_REG_WIDTH,screen.width);
        cpu.write32(gpu_bar + RWGPU_REG_HEIGHT,screen.height);
        cpu.write32(gpu_bar + RWGPU_REG_CLEAR_RGBA,0xffae6742);
        cpu.write32(gpu_bar + RWGPU_REG_OFFSET_LO,RWGPU_DRAW_PRESENT_VBE);
        cpu.write32(gpu_bar + RWGPU_REG_TICKET,1);
        cpu.write32(gpu_bar + RWGPU_REG_DOORBELL,RWGPU_DRAW);
        const auto& frame=scanout.capture(screen.width,screen.height);
        need(cpu.read32(gpu_bar + RWGPU_REG_STATUS)==RWGPU_OK && frame.size()>5 &&
             frame[5]==0xff4267ae && frame.back()==0xff4267ae,
             "C08 renders through the actual GOP framebuffer after ExitBootServices");
        std::cout << "PRIME_C08_GOP_PRESENT_PASS firmware_exited=1 pixels=exact\n";
#endif
    }
    {
        QssdDisk disk(system,QssdDisk::Access::ReadOnly), extra(data,QssdDisk::Access::ReadOnly);
        Bytes recovered(payload.size());
        std::array<std::uint8_t,512> last{};
        need(disk.read_bytes(lba*512,recovered.data(),recovered.size()) && recovered==payload &&
             extra.read(extra.sectors()-1,1,last.data()) && std::equal(last.begin(),last.end(),payload.begin()),
             "The same data survives reopening both original QSSD journals");
    }
    const auto diagnostic=reverse_windows::AndroidBootSession::check_hardware(
        system,-1,0,{}, {64ULL<<20,64ULL<<20},{},{},true);
    need(diagnostic.find("\"qssd_nvme\":true") != std::string::npos,
         "Preflight confirms the actual system QSSD through NVMe Identify");
    std::cout << "QSSD_NVME_GOP_PASS usb3=present ide=absent atapi=absent system_bytes=" << system_bytes
              << " data_bytes=" << data_bytes << " nvme_write_read=262144 persisted=1 uefi_target=1"
                 " gop_pixels=1 os_scanout=1 gpu_pci=1\n";
}
} // namespace

int main(int argc,char* argv[]) try {
#if defined(PRIME_HAVE_OPENSSL) && PRIME_HAVE_OPENSSL
    if ((argc == 3 || argc == 4) && std::string_view(argv[1]) == "--secure-boot") {
        const auto disk_seed = argc == 4 ? std::filesystem::path(argv[3]) : std::filesystem::path{};
        check_secure_boot(argv[2],true,disk_seed);
        check_secure_boot(argv[2],false,disk_seed);
        return 0;
    }
#endif
#if defined(PRIME_HAVE_LIBTPMS) && PRIME_HAVE_LIBTPMS
    if (argc == 2 && std::string_view(argv[1]) == "--tcg2") {
        check_uefi_tcg2();
        return 0;
    }
#endif
    if (argc == 2 && std::string_view(argv[1]) == "--variables") {
        check_uefi_variables();
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--reset") {
        check_uefi_reset();
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--usb3") {
        check_usb3_installer();
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--ahci") {
        check_writable_ahci();
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--esp") {
        check_target_esp();
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--modern") {
        check_writable_nvme_and_gop();
        return 0;
    }
    const auto original = iso_fixture();
    QssdInstallerMedia media(large_iso_offset + original.size(),[&](auto offset, auto* into, auto count) {
        if (offset >= large_iso_offset) offset -= large_iso_offset;
        if (offset > original.size() || count > original.size() - offset) return false;
        std::copy_n(original.data() + offset,count,into);
        return true;
    });
    check_gpt(media);
    PcMachine pc(32ULL << 20);
    QssdUefiEntry firmware(pc);
    firmware.boot(media);
    PcMotherboardC06 board(pc,nullptr,{},0,{},nullptr,{},false,{},
                            PcMotherboardC06::CpuClock::Standard,&media);
    read_via_nvme(pc,board,media,media.iso_lba() + large_iso_offset / 512 + 208,original.data()+208*512);
    std::string text;
    for (unsigned i = 0; i < 12; ++i) text.push_back(char(pc.cpu.read8(0xb8000 + 2 * i)));
    need(pc.cpu.is_long_mode() && pc.cpu.halted && text == "UEFI-QSSD-OK","EFI AMD64 application ran with the firmware table");
    check_session_entry();
    check_installer_chain();
    check_installed_session();
    check_uefi_variables();
    std::cout << "QSSD_UEFI_NVME_PASS gpt_crc=1 efi_amd64=1 atapi=absent exact_iso_bytes=262144"
                 " source_reads=1 offset_above_4gib=1 android_native_mode=1"
                 " udf=1 exfat=1 nvme_wim=1 efi_files=1 efi_chain=1 efi_memory_map=1 exit_boot_services=1"
                 " native_firmware=1 bios_interrupts=disabled installed_qssd_uefi=1"
                 " installer_restart=1 uefi_self_test=1 uefi_hardware_check=1"
                 " qram_packed=1 nvme_reference_pages=63 efi_reference_pages=1 guest_report=1\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
