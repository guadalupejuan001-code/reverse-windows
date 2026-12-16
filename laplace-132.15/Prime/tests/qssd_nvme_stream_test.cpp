#include "qssd_nvme_installer.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {
using reverse_windows::QssdNvme;
constexpr auto bar = QssdNvme::initial_bar;
constexpr unsigned admin_sq = 0x1000, admin_cq = 0x2000;
constexpr unsigned io_cq = 0x4000, sq1 = 0x5000, sq2 = 0x6000;
constexpr unsigned admin_depth = 16, cq_depth = 32;
constexpr unsigned queue_requests = 20, requests = queue_requests * 2;
constexpr unsigned block = 128 * 1024, physical_page = 4096;
constexpr unsigned data_start = 0x100000, data_stride = block + physical_page;
constexpr unsigned list_start = 0x10000, list_stride = 2 * physical_page;

void require(bool condition,const char* message) {
    if (!condition) throw std::runtime_error(message);
}

std::uint8_t sector_byte(std::uint64_t offset) {
    return static_cast<std::uint8_t>((offset * 19) ^ (offset >> 8) ^ (offset >> 17));
}

class SequentialDisk final : public reverse_windows::BlockDisk {
public:
    unsigned reads = 0;
    std::uint64_t total = 0;

    std::uint64_t bytes() const noexcept override { return 2'000'000'000'000ULL; }
    std::uint64_t sectors() const noexcept override { return bytes() / 512; }
    bool read_bytes(std::uint64_t offset,std::uint8_t* target,std::size_t size) override {
        require(size == block && offset == total,"The host disk did not receive a single sequential read");
        for (std::size_t i = 0; i < size; ++i) target[i] = sector_byte(offset + i);
        ++reads;
        total += size;
        return true;
    }
    bool read(std::uint64_t lba,std::uint16_t count,std::uint8_t* target) override {
        return read_bytes(lba * 512,target,count * 512U);
    }
    bool write(std::uint64_t,std::uint16_t,const std::uint8_t*) override { return false; }
    bool flush() override { return true; }
};

void put(std::vector<std::uint8_t>& ram,unsigned address,std::uint64_t value,unsigned bytes) {
    for (unsigned i = 0; i < bytes; ++i) ram[address+i] = static_cast<std::uint8_t>(value >> (i*8));
}

unsigned get16(const std::vector<std::uint8_t>& ram,unsigned address) {
    return ram[address] | (unsigned(ram[address+1]) << 8);
}

void run(unsigned waves) {
    std::vector<std::uint8_t> ram(8 * 1024 * 1024);
    std::fill(ram.begin() + data_start,ram.end(),0xa5);
    SequentialDisk disk;
    unsigned data_dma_writes = 0, irqs = 0;
    QssdNvme controller(disk,
        [&](std::uint64_t address,std::uint8_t* target,std::size_t size) {
            if (address > ram.size() || size > ram.size() - address) return false;
            std::memcpy(target,ram.data()+address,size);
            return true;
        },
        [&](std::uint64_t address,const std::uint8_t* data,std::size_t size) {
            if (address > ram.size() || size > ram.size() - address) return false;
            if (address >= data_start) ++data_dma_writes;
            std::memcpy(ram.data()+address,data,size);
            return true;
        },
        [&](std::uint64_t address,std::uint16_t data) {
            require(address == 0xfee00000 && data == 0x52,"Invalid MSI destination");
            ++irqs;
            return true;
        });
    const auto mmio = [&](unsigned offset,unsigned value) { controller.write_mmio(bar+offset,4,value); };
    controller.set_config(4,2,6);
    controller.set_config(0x54,4,0xfee00000);
    controller.set_config(0x5c,2,0x52);
    controller.set_config(0x52,2,1);
    mmio(0x24,(admin_depth-1) << 16 | (admin_depth-1));
    mmio(0x28,admin_sq);
    mmio(0x30,admin_cq);
    mmio(0x14,0x00460001);
    require(controller.evidence().ready,"Controller did not start");

    unsigned admin_index = 0;
    const auto admin = [&](unsigned opcode,unsigned cdw10,unsigned cdw11,unsigned address) {
        const auto entry = admin_sq + 64 * admin_index;
        const auto completion = admin_cq + 16 * admin_index;
        ram[entry] = static_cast<std::uint8_t>(opcode);
        put(ram,entry+2,admin_index+1,2);
        put(ram,entry+24,address,8);
        put(ram,entry+40,cdw10,4);
        put(ram,entry+44,cdw11,4);
        mmio(0x1000,++admin_index);
        require(get16(ram,completion+14) == 1,"Administration command failed");
        mmio(0x1004,admin_index);
    };
    admin(9,7,1,0);  // Two SQs, one CQ.
    admin(5,(cq_depth-1) << 16 | 1,3,io_cq);
    admin(1,(cq_depth-1) << 16 | 1,0x10001,sq1);
    admin(1,(cq_depth-1) << 16 | 2,0x10001,sq2);
    const unsigned admin_irqs = irqs;
    controller.enable_cooperative_io();

    unsigned completed = 0;
    unsigned slices = 0;
    const auto drain = [&] {
        while (controller.has_pending_io()) {
            const auto count = controller.service_pending_io();
            require(count && count <= QssdNvme::io_service_quantum,"Invalid dispatcher quota");
            ++slices;
            for (unsigned j = 0; j < count; ++j,++completed) {
                const auto completion = io_cq + 16 * (completed % cq_depth);
                require(get16(ram,completion+8) == (completed/2+1)%cq_depth &&
                        get16(ram,completion+10) == completed%2+1 &&
                        get16(ram,completion+12) == completed+1 &&
                        get16(ram,completion+14) == (1U ^ ((completed/cq_depth) & 1U)),
                        "CQE must preserve SQ ID, CID, phase, status and order");
            }
        }
    };
    std::chrono::steady_clock::duration service_time{};
    for (unsigned wave = 0; wave < waves; ++wave) {
        const auto previous = wave * requests;
        for (unsigned i = 0; i < requests; ++i) {
            const auto entry = (i % 2 ? sq2 : sq1) + 64 * ((wave*queue_requests+i/2)%cq_depth);
            const auto first = data_start + i*data_stride+512;
            const auto list = list_start + i*list_stride;
            // Reserve the last slot to link to the next PRP list page.
            const auto link_slot = list + physical_page-8;
            put(ram,link_slot,list+physical_page,8);
            for (unsigned n = 0; n < block/physical_page; ++n)
                put(ram,list+physical_page+8*n,first-512+physical_page*(n+1),8);
            ram[entry] = 2;
            put(ram,entry+2,previous+i+1,2);
            put(ram,entry+4,1,4);
            put(ram,entry+24,first,8);
            put(ram,entry+32,link_slot,8);
            put(ram,entry+40,std::uint64_t(previous+i)*block/512,8);
            put(ram,entry+48,block/512-1,2);
        }
        const auto start = std::chrono::steady_clock::now();
        const auto tail = ((wave+1)*queue_requests)%cq_depth;
        mmio(0x1008,tail);
        mmio(0x1010,tail);
        require(disk.reads == previous && controller.has_pending_io(),
                "Doorbells must not perform synchronous data I/O");
        drain();
        require(completed == previous+cq_depth-1 && disk.reads == previous+cq_depth-1,
                "CQ backpressure must stop before overflow");
        mmio(0x100c,completed%cq_depth);
        drain();
        require(completed == previous+requests && disk.reads == previous+requests,
                "CQ head doorbell failed to resume queued work");
        mmio(0x100c,completed%cq_depth);
        service_time += std::chrono::steady_clock::now()-start;
        for (unsigned i = 0; i < requests; ++i) {
            const auto addr = data_start+i*data_stride+512;
            require(ram[addr-1] == 0xa5 && ram[addr+block] == 0xa5,"DMA changed a guard byte");
            for (unsigned n = 0; n < block; ++n)
                require(ram[addr+n] == sector_byte(std::uint64_t(previous+i)*block+n),
                        "Read bytes differ from backing disk");
        }
    }
    require(irqs == admin_irqs + slices,"Each nonempty I/O slice must notify through MSI");
    require(data_dma_writes == requests*waves,"Contiguous PRPs must use one data DMA call per command");
    const auto evidence = controller.evidence();
    require(evidence.io_completed == requests*waves && evidence.io_queue_depth == 0 &&
            evidence.io_queue_depth_peak == requests && evidence.io_service_max_commands == QssdNvme::io_service_quantum,
            "Device metrics did not capture correct completion volume and bounded scheduling");
    std::cout << "PCI_NVME_SEQUENTIAL_STREAM_PASS bytes=" << disk.total
              << " reads=" << disk.reads << " sq=2 cq=1 batch_max=" << evidence.io_service_max_commands
              << " slices=" << slices << " dma=" << data_dma_writes << " msi=" << (irqs-admin_irqs)
              << " service_us=" << std::chrono::duration_cast<std::chrono::microseconds>(service_time).count() << '\n';
}
} // namespace

int main(int argc,char** argv) {
    const bool stress = argc == 2 && std::string_view(argv[1]) == "--stress";
    if (argc != 1 && !stress) return 2;
    try { run(stress ? 103 : 1); }
    catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
