#pragma once

#include "memory_fabric.hpp"
#include "qssd_ahci.hpp"
#include "qssd_disk.hpp"
#include "qssd_nvme_installer.hpp"

#include <chrono>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>

namespace qram_qssd_test {

using Bytes = std::vector<std::uint8_t>;
using reverse_windows::QssdDisk;
using reverse_windows::QssdAhci;
using reverse_windows::QssdNvme;
using reverse_windows::ReadSeedPage;
using reverse_windows::SeedDmaStats;
constexpr std::size_t page = mundo_x::EtherSeedPageV1::page_bytes;
constexpr std::uint64_t capacity = 2'000'000'000'000ULL;
constexpr std::uint64_t ram_capacity = 64ULL << 30;
constexpr std::uint64_t source_base = 0x100200000ULL;
constexpr std::uint64_t disk_base = capacity - 256ULL * 1024 * 1024;
constexpr auto disk_seed = reverse_windows::qssd_seed::system_seed;

inline void need(bool condition, const std::string& reason) {
    if (!condition) throw std::runtime_error(reason);
}

struct TempDirectory {
    std::filesystem::path path;
    TempDirectory() {
        auto name = (std::filesystem::temp_directory_path() / "qram-qssd-dma-XXXXXX").string();
        const auto* result = ::mkdtemp(name.data());
        if (!result) throw std::runtime_error("Create QRAM/QSSD DMA fixture directory");
        path = result;
    }
    ~TempDirectory() {
        std::error_code error;
        std::filesystem::remove_all(path, error);
    }
};

enum class Bus { Ahci, Nvme };
inline const char* name(Bus bus) { return bus == Bus::Ahci ? "ahci" : "nvme"; }
enum class Data { Zero, Seed, Sparse, Dense, Repeated, RepeatedExisting };
inline const char* name(Data data) {
    switch (data) {
    case Data::Zero: return "zero";
    case Data::Seed: return "seed";
    case Data::Sparse: return "sparse";
    case Data::Dense: return "dense";
    case Data::Repeated: return "repeated";
    case Data::RepeatedExisting: return "repeated_existing";
    }
    return "invalid";
}
struct Span { std::uint64_t address; std::size_t bytes; };

inline Bytes bytes(cosmic_pc::MemoryFabric& memory, std::uint64_t address, std::size_t size) {
    Bytes result(size);
    memory.read_block(address, result.data(), result.size());
    return result;
}

inline void prepare(cosmic_pc::MemoryFabric& memory, Data data,
                    std::uint64_t address, std::size_t pages) {
    if (data == Data::Seed) return; // Unmodified coordinate field; no host byte buffer.
    if (data == Data::Repeated || data == Data::RepeatedExisting) {
        for (std::size_t i = 1; i < pages; ++i)
            need(memory.try_copy_compact_page(address, address + i * page),
                 "Fixture copies original coordinate through existing compact RAM path");
        return;
    }
    if (data == Data::Zero) { memory.fill(address, 0, pages * page); return; }
    if (data == Data::Sparse) {
        for (std::size_t i = 0; i < pages; ++i) {
            const auto first = address + i * page;
            for (const auto offset : {13U, 1009U, 2017U, 3901U})
                memory.write_byte(first + offset, memory.read_byte(first + offset) ^ 0x5a);
        }
        return;
    }
    Bytes data_bytes(pages * page);
    std::uint64_t state = address ^ UINT64_C(0x3141592653589793);
    for (auto& value : data_bytes) {
        state ^= state << 13; state ^= state >> 7; state ^= state << 17;
        value = static_cast<std::uint8_t>(state >> 24);
    }
    memory.write_block(address, data_bytes.data(), data_bytes.size());
}

inline void read_exact(QssdDisk& disk, std::uint64_t offset, const Bytes& expected,
                       const std::string& label) {
    Bytes actual(expected.size());
    need(disk.read_bytes(offset, actual.data(), actual.size()) && actual == expected, label);
}

// Uses actual PCI command enable, controller registers, command queues/PRDT,
// MemoryFabric DMA callbacks and QssdDisk durability. Fixture setup and the
// optional differential readback are excluded by the benchmark timer.
class Dma {
public:
    // Optional shared fabric for stateful GPU/QRAM/storage differential tests.
    std::unique_ptr<cosmic_pc::MemoryFabric> owned;
    cosmic_pc::MemoryFabric& memory;
    std::uint64_t dma_read_bytes = 0;

    Dma(QssdDisk& disk, Bus bus, bool hints, ReadSeedPage custom = {},
        cosmic_pc::MemoryFabric* shared = nullptr, QssdAhci* board_ahci=nullptr,
        QssdNvme* board_nvme=nullptr)
        : owned(shared ? nullptr : std::make_unique<cosmic_pc::MemoryFabric>(ram_capacity, 32ULL << 20)),
          memory(shared ? *shared : *owned), bus_(bus) {
        static_assert(cosmic_pc::MemoryFabric::kUsesStateRam, "Test must use production QRAM authority");
        if (!shared) memory.configure_seeded_field(0, 1ULL << 20, true);
        const auto read = [this](std::uint64_t address, std::uint8_t* target, std::size_t size) {
            if (address > memory.size() || size > memory.size() - address) return false;
            try { memory.read_block(address, target, size); dma_read_bytes += size; return true; }
            catch (const std::exception&) { return false; }
        };
        const auto write = [this](std::uint64_t address, const std::uint8_t* source, std::size_t size) {
            if (address > memory.size() || size > memory.size() - address) return false;
            try { memory.write_block(address, source, size); return true; }
            catch (const std::exception&) { return false; }
        };
        ReadSeedPage provider;
        if (hints) provider = custom ? std::move(custom) : ReadSeedPage([this](std::uint64_t address) {
            return memory.seed_page_snapshot(address);
        });
        if (bus == Bus::Ahci) {
            if(!board_ahci) own_ahci_ = std::make_unique<QssdAhci>(disk, read, write, QssdAhci::Interrupt{}, nullptr,
                                               std::move(provider));
            ahci_ = board_ahci?board_ahci:own_ahci_.get();
            ahci_->set_config(4, 2, 6);
            areg(0x18, 0); areg(0, ahci_list, 8); areg(8, ahci_fis, 8);
            areg(0x18, 0x10); areg(0x2c, 1); areg(0x2c, 0);
            areg(0x30, 1U << 16); areg(0x10, UINT32_MAX); areg(0x18, 0x11);
        } else {
            if(!board_nvme) own_nvme_ = std::make_unique<QssdNvme>(disk, read, write, QssdNvme::Interrupt{},
                QssdNvme::DmaReference{}, QssdNvme::Access::ReadWrite, nullptr, std::move(provider));
            nvme_ = board_nvme?board_nvme:own_nvme_.get();
            nvme_->set_config(4, 2, 6);
            nreg(0x24, ((depth - 1) << 16) | (depth - 1));
            nreg(0x28, admin_sq, 8); nreg(0x30, admin_cq, 8); nreg(0x14, 0x00460001);
            need(nvme_->evidence().ready, "NVMe fixture controller becomes ready");
            ncommand(0, 5, 0, io_cq, 0, ((depth - 1) << 16) | 1, 1, 0);
            ncommand(0, 1, 0, io_sq, 0, ((depth - 1) << 16) | 1, (1U << 16) | 1, 0);
        }
    }

    void write(std::uint64_t destination, std::initializer_list<Span> source) {
        write(destination, std::vector<Span>(source));
    }
    void write(std::uint64_t destination, const std::vector<Span>& source) {
        std::size_t total = 0;
        for (const auto& span : source) {
            need(span.bytes && span.address <= memory.size() && span.bytes <= memory.size() - span.address,
                 "DMA fixture source range");
            total += span.bytes;
        }
        need(total && !(destination % 512) && !(total % 512), "DMA fixture sector alignment");
        if (bus_ == Bus::Ahci) write_ahci(destination, source, total);
        else write_nvme(destination, source, total);
    }

    SeedDmaStats stats() const { return ahci_ ? ahci_->evidence().seed_hints : nvme_->evidence().seed_hints; }

private:
    Bus bus_;
    std::unique_ptr<QssdAhci> own_ahci_;
    QssdAhci* ahci_=nullptr;
    std::unique_ptr<QssdNvme> own_nvme_;
    QssdNvme* nvme_=nullptr;
    static constexpr std::uint64_t ahci_list = 0x20000, ahci_fis = 0x21000, ahci_table = 0x22000;
    static constexpr std::uint64_t admin_sq = 0x1000, admin_cq = 0x2000, io_cq = 0x3000, io_sq = 0x4000;
    static constexpr std::uint64_t prp_list = 0x10000;
    static constexpr unsigned depth = 16;
    std::array<std::uint64_t, 2> next_{};

    void put(std::uint64_t address, std::uint64_t value, unsigned size) {
        std::array<std::uint8_t, 8> raw{};
        for (unsigned i = 0; i < size; ++i) raw[i] = static_cast<std::uint8_t>(value >> (i * 8));
        memory.write_block(address, raw.data(), size);
    }
    std::uint64_t get(std::uint64_t address, unsigned size) {
        std::array<std::uint8_t, 8> raw{};
        memory.read_block(address, raw.data(), size);
        std::uint64_t value = 0;
        for (unsigned i = 0; i < size; ++i) value |= std::uint64_t(raw[i]) << (i * 8);
        return value;
    }
    void areg(unsigned offset, std::uint64_t value, unsigned size = 4) {
        ahci_->write_mmio(std::uint64_t(QssdAhci::initial_bar) + 0x100 + offset, size, value);
    }
    void nreg(unsigned offset, std::uint64_t value, unsigned size = 4) {
        nvme_->write_mmio(std::uint64_t(QssdNvme::initial_bar) + offset, size, value);
    }
    void write_ahci(std::uint64_t destination, const std::vector<Span>& spans, std::size_t total) {
        need(spans.size() <= 65535 && total / 512 <= 65536, "AHCI fixture command size");
        const auto lba = destination / 512;
        memory.fill(ahci_list, 0, 32);
        memory.fill(ahci_table, 0, 128 + spans.size() * 16);
        put(ahci_list, 5 | 64 | (spans.size() << 16), 4);
        put(ahci_list + 8, ahci_table, 8);
        put(ahci_table, 0x00358027, 4);
        put(ahci_table + 4, 0x40000000U | (lba & 0xffffffU), 4);
        put(ahci_table + 8, lba >> 24, 4);
        put(ahci_table + 12, total / 512, 2);
        for (std::size_t i = 0; i < spans.size(); ++i) {
            need(spans[i].bytes <= 4ULL * 1024 * 1024, "AHCI fixture PRDT length");
            put(ahci_table + 128 + i * 16, spans[i].address, 8);
            put(ahci_table + 140 + i * 16, 0x80000000U | (spans[i].bytes - 1), 4);
        }
        areg(0x38, 1);
        const auto ev = ahci_->evidence();
        need(!ev.errors && !ev.command_issue[0] && ev.task_file[0] == 0x50 &&
             get(ahci_list + 4, 4) == total, "AHCI real DMA write completion");
        areg(0x10, UINT32_MAX);
    }
    void ncommand(unsigned qid, unsigned opcode, unsigned nsid, std::uint64_t prp1,
                  std::uint64_t prp2, std::uint32_t dword10, std::uint32_t dword11,
                  std::uint32_t dword12) {
        const auto sequence = next_[qid]++;
        const auto slot = sequence % depth;
        const auto head = (slot + 1) % depth;
        const auto cid = static_cast<std::uint16_t>(sequence + 1);
        const auto cmd = (qid ? io_sq : admin_sq) + slot * 64;
        memory.fill(cmd, 0, 64);
        put(cmd, opcode, 1); put(cmd + 2, cid, 2); put(cmd + 4, nsid, 4);
        put(cmd + 24, prp1, 8); put(cmd + 32, prp2, 8);
        put(cmd + 40, dword10, 4); put(cmd + 44, dword11, 4); put(cmd + 48, dword12, 4);
        nreg(0x1000 + qid * 8, head);
        const auto cqe = (qid ? io_cq : admin_cq) + slot * 16;
        const auto status = get(cqe + 14, 2);
        need(!(status >> 1) && (status & 1) == (1 ^ ((sequence / depth) & 1)) &&
             get(cqe + 12, 2) == cid && get(cqe + 10, 2) == qid && get(cqe + 8, 2) == head,
             "NVMe real queue completion status=" + std::to_string(status));
        nreg(0x1004 + qid * 8, head);
    }
    void write_nvme(std::uint64_t destination, const std::vector<Span>& spans, std::size_t total) {
        need(total <= QssdNvme::max_transfer, "NVMe fixture transfer size");
        std::vector<std::uint64_t> pages;
        std::size_t done = 0;
        for (const auto& span : spans) {
            std::size_t offset = 0;
            while (offset < span.bytes) {
                const auto address = span.address + offset;
                need(pages.empty() || !(address % page), "NVMe fixture continuation alignment");
                const auto count = std::min(span.bytes - offset, page - std::size_t(address % page));
                need(count == page - address % page || done + count == total,
                     "NVMe fixture PRP boundary");
                pages.push_back(address); offset += count; done += count;
            }
        }
        std::uint64_t second = 0;
        if (pages.size() == 2) second = pages[1];
        else if (pages.size() > 2) {
            second = prp_list;
            for (std::size_t i = 1; i < pages.size(); ++i) put(prp_list + (i - 1) * 8, pages[i], 8);
        }
        const auto lba = destination / 512;
        ncommand(1, 1, 1, pages.front(), second, static_cast<std::uint32_t>(lba),
                 static_cast<std::uint32_t>(lba >> 32), static_cast<std::uint32_t>(total / 512 - 1));
    }
};

} // namespace qram_qssd_test
