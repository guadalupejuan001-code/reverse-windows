#include "qssd_ahci.hpp"
#include "qssd_nvme_installer.hpp"
#include "qssd_usb_storage.hpp"

#include <iostream>
#include <string_view>

namespace {
using namespace reverse_windows;

void check(bool condition,const char* message) {
    if (!condition) throw std::runtime_error(message);
}

class TestDisk final : public BlockDisk {
public:
    std::uint64_t bytes() const noexcept override { return 4096; }
    std::uint64_t sectors() const noexcept override { return 8; }
    bool read_bytes(std::uint64_t,std::uint8_t*,std::size_t) override { return false; }
    bool read(std::uint64_t,std::uint16_t,std::uint8_t*) override { return false; }
    bool write(std::uint64_t,std::uint16_t,const std::uint8_t*) override { return false; }
    bool flush() override { return true; }
};

template<typename Buffer>
void put(Buffer& buffer,std::size_t position,std::uint64_t value,unsigned size) {
    for (unsigned i=0; i<size; ++i) buffer.at(position+i)=static_cast<std::uint8_t>(value >> (i*8));
}

struct TestRam {
    std::vector<std::uint8_t> ram=std::vector<std::uint8_t>(0x5000);

    auto reader() {
        return [this](std::uint64_t offset,std::uint8_t* out,std::size_t size) {
            if (offset > ram.size() || size > ram.size()-offset) return false;
            std::copy_n(ram.begin()+offset,size,out);
            return true;
        };
    }
    auto writer() {
        return [this](std::uint64_t offset,const std::uint8_t* in,std::size_t size) {
            if (offset > ram.size() || size > ram.size()-offset) return false;
            std::copy_n(in,size,ram.begin()+offset);
            return true;
        };
    }
};

void nvme_trace() {
    TestDisk disk;
    TestRam ram;
    std::vector<PrimeStorageTraceEvent> events;
    QssdNvme controller(disk,ram.reader(),ram.writer());
    controller.set_storage_trace([&](const auto& event) { events.push_back(event); });
    controller.set_config(4,4,6);
    const auto reg = [&](unsigned offset,unsigned width,std::uint64_t value) {
        controller.write_mmio(QssdNvme::initial_bar+offset,width,value);
    };
    reg(0x24,4,0x00030003);
    reg(0x28,8,0x1000);
    reg(0x30,8,0x2000);
    reg(0x14,4,1);
    ram.ram.at(0x1000)=0x0a;
    put(ram.ram,0x1002,7,2);
    put(ram.ram,0x1028,0xd0,4);
    ram.ram.at(0x1040)=0x0a;
    put(ram.ram,0x1042,8,2);
    put(ram.ram,0x1068,0x04,4);
    reg(0x1000,4,2);
    check(events.size() == 2 && events[0].opcode == 0x0a && events[0].detail == 0xd0 &&
          events[0].tag == 7 && events[0].status == 2 && events[0].rejected,
          "NVMe identifies the unadvertised feature and Status Code two");
    check(events[1].opcode == 0x0a && events[1].detail == 4 && events[1].status == 0 &&
          !events[1].rejected && controller.evidence().commands == 2 && controller.evidence().errors == 1,
          "NVMe distinguishes success without changing command counts");
}

void ahci_trace() {
    TestDisk disk;
    TestRam ram;
    std::vector<PrimeStorageTraceEvent> events;
    QssdAhci controller(disk,ram.reader(),ram.writer());
    controller.set_storage_trace([&](const auto& event) { events.push_back(event); });
    controller.set_config(4,4,6);
    const auto reg = [&](unsigned offset,std::uint32_t value) {
        controller.write_mmio(QssdAhci::initial_bar+offset,4,value);
    };
    reg(0x100,0x1000);
    reg(0x108,0x2000);
    reg(0x118,17);
    put(ram.ram,0x1000,5,1);
    put(ram.ram,0x1002,1,2);
    put(ram.ram,0x1008,0x3000,8);
    put(ram.ram,0x3000,0x27,1);
    put(ram.ram,0x3001,0x80,1);
    put(ram.ram,0x3080,0x4000,8);
    put(ram.ram,0x308c,511,4);
    const auto issue = [&](unsigned opcode,unsigned feature = 0,unsigned count = 0) {
        put(ram.ram,0x3002,opcode,1);
        put(ram.ram,0x3003,feature,1);
        put(ram.ram,0x300c,count,2);
        reg(0x138,1);
    };
    const auto identify_word = [&](unsigned word) {
        const auto offset = 0x4000 + word * 2;
        return ram.ram.at(offset) | (unsigned(ram.ram.at(offset + 1)) << 8);
    };

    issue(0xe7);
    check(events.front().opcode == 0xe7 && events.front().status == 0x50 && events.front().detail == 0 &&
          !events.front().rejected && !events.front().ata_set_features,
          "AHCI traces a successful flush");

    issue(0xef,3,1);
    const auto pio = events.back();
    check(!pio.rejected && pio.status == 0x50 && pio.ata_set_features &&
          pio.ata_set_features->feature == 3 && pio.ata_set_features->count == 1,
          "SATA accepts the default PIO mode with IORDY disabled and traces both selectors");
    issue(0xec);
    check(identify_word(49) == 0x0f00 && (identify_word(53) & 6U) == 6U && identify_word(64) == 3 &&
          identify_word(65) == 120 && identify_word(66) == 120 && identify_word(67) == 120 && identify_word(68) == 120 &&
          identify_word(63) == 7 && identify_word(88) == 0x7f,
          "SATA IDENTIFY reports compatibility timing fields and PIO leaves DMA selections clear");

    issue(0xef,3,0x21);
    issue(0xec);
    check(identify_word(63) == 0x0207 && identify_word(88) == 0x007f,
          "SATA IDENTIFY reports the selected multiword DMA mode exclusively");
    issue(0xef,3,0x44);
    issue(0xec);
    check(identify_word(63) == 0x0007 && identify_word(88) == 0x107f,
          "SATA IDENTIFY reports the selected Ultra DMA mode exclusively");

    put(ram.ram,0x3004,0x332211,3);
    put(ram.ram,0x3007,0x40,1);
    put(ram.ram,0x3008,0x665544,3);
    put(ram.ram,0x300b,0xaa,1);
    issue(0xef,0x10,0x5503);
    const auto unsupported = events.back();
    check(unsupported.rejected && unsupported.status == 0x51 && unsupported.detail == 4 &&
          unsupported.ata_set_features && unsupported.ata_set_features->feature == 0x10 &&
          unsupported.ata_set_features->feature_exp == 0xaa && unsupported.ata_set_features->count == 0x5503 &&
          unsupported.ata_set_features->device == 0x40 && unsupported.ata_set_features->lba == 0x665544332211ULL,
          "AHCI retains the task-file inputs for an unsupported SATA feature");
    reg(0x118,16);
    reg(0x118,17);
    issue(0xff);
    const auto unknown = events.back();
    check(events.size() == 9 && unknown.opcode == 0xff && unknown.status == 0x51 && unknown.detail == 4 &&
          unknown.rejected && !unknown.ata_set_features && controller.evidence().commands == 9 && controller.evidence().errors == 2,
          "AHCI distinguishes ATA status and error registers");
}

void usb_trace() {
    TestDisk disk;
    std::vector<PrimeStorageTraceEvent> events;
    QssdUsbStorage controller(disk);
    controller.set_storage_trace([&](const auto& event) { events.push_back(event); });
    const std::array<std::uint8_t,8> configure{0,9,1,0,0,0,0,0};
    check(!controller.control(configure,nullptr,0).stall,"USB configuration completes");
    std::array<std::uint8_t,31> wrapper{};
    std::array<std::uint8_t,13> status{};
    put(wrapper,0,0x43425355,4);
    put(wrapper,4,42,4);
    wrapper[14]=16;
    wrapper[15]=0xff;
    check(!controller.bulk_out(wrapper.data(),wrapper.size()).stall &&
          controller.bulk_in(status.data(),status.size()).bytes == status.size(),
          "USB Bulk-Only Transport delivers a status wrapper");
    check(events.size() == 2 && std::string_view(events[0].phase) == "control" &&
          events[0].opcode == 9 && events[1].opcode == 0xff && events[1].tag == 42 &&
          events[1].status == 1 && events[1].detail == 0x20 && events[1].rejected,
          "USB traces the SCSI command and its ASC");
    wrapper[15]=0;
    check(!controller.bulk_out(wrapper.data(),wrapper.size()).stall,"USB request remains pending");
    controller.finish_storage_trace();
    check(events.size() == 3 && std::string_view(events.back().phase) == "scsi-unfinished" &&
          events.back().opcode == 0 && !events.back().status && !events.back().rejected,
          "Stopping an observation does not manufacture a guest failure");
}
} // namespace

int main() try {
    nvme_trace();
    ahci_trace();
    usb_trace();
    std::cout << "PRIME_STORAGE_TRACE_PASS nvme=2 ahci=9 usb=3 unchanged_counters=1\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
