// First chain of the inversion: QSSD -> QRAM -> CPU by relation.
//
// A real NVMe controller reads from a real QSSD journal into production QRAM.
// With rule transfer on, the disk says what the blocks are and RAM adopts it;
// with it off the same commands move bytes. Everything the guest can observe
// must be identical, and the bytes that were not produced are counted.

#include "qram_qssd_dma_fixture.hpp"

#include "mundo_x/state/immutable_space.hpp"
#include "mundo_x/state/transformation.hpp"

#include <fcntl.h>
#include <unistd.h>

using namespace qram_qssd_test;
using mundo_x::state::Authority;
using mundo_x::state::ImmutableSpace;
using mundo_x::state::Rule;

namespace {

unsigned long checks = 0;
void require(bool condition, const std::string& what) {
    ++checks;
    if (!condition) throw std::runtime_error(what);
}

class Machine {
public:
    cosmic_pc::MemoryFabric memory{ram_capacity, 32ULL << 20};
    Authority mundo;
    std::uint64_t ram_authority = mundo.new_authority();
    std::shared_ptr<ImmutableSpace> space;

    Machine(QssdDisk& disk, bool by_rule) {
        memory.configure_seeded_field(0, 1ULL << 20, true);
        space = std::make_shared<ImmutableSpace>(mundo.new_authority());
        space->mount(disk.immutable_source());
        require(memory.attach_readonly_media(space->bytes(), [space = space](auto offset, auto* data, auto count) {
            return space->read(offset, data, count);
        }), "RAM accepts the immutable space");
        memory.set_immutable_space(space);
        const auto read = [this](std::uint64_t address, std::uint8_t* target, std::size_t size) {
            try { memory.read_block(address, target, size); return true; } catch (const std::exception&) { return false; }
        };
        const auto write = [this](std::uint64_t address, const std::uint8_t* source, std::size_t size) {
            try { memory.write_block(address, source, size); return true; } catch (const std::exception&) { return false; }
        };
        nvme_ = std::make_unique<QssdNvme>(disk, read, write, QssdNvme::Interrupt{}, QssdNvme::DmaReference{},
            QssdNvme::Access::ReadWrite, nullptr,
            ReadSeedPage([this](std::uint64_t address) { return memory.seed_page_snapshot(address); }));
        if (by_rule)
            nvme_->enable_rule_transfer([this](std::uint64_t address, const Rule& rule) {
                return memory.assign_ram(address, rule);
            }, &mundo, ram_authority, [this] { return ++instant_; });
        nvme_->set_config(4, 2, 6);
        reg(0x24, ((depth - 1) << 16) | (depth - 1));
        reg(0x28, admin_sq, 8); reg(0x30, admin_cq, 8); reg(0x14, 0x00460001);
        require(nvme_->evidence().ready, "controller ready");
        require(!command(0, 5, 0, io_cq, 0, ((depth - 1) << 16) | 1, 1, 0), "create I/O completion queue");
        require(!command(0, 1, 0, io_sq, 0, ((depth - 1) << 16) | 1, (1U << 16) | 1, 0), "create I/O submission queue");
    }

    // Transfers whole pages of RAM starting at `address` (which may sit
    // inside a page) to or from the disk. Returns the NVMe status code.
    unsigned transfer(bool write, std::uint64_t disk_offset, std::uint64_t address, std::size_t bytes) {
        std::vector<std::uint64_t> pages;
        for (std::size_t done = 0; done < bytes;) {
            const auto at = address + done;
            pages.push_back(at);
            done += std::min(bytes - done, page - std::size_t(at % page));
        }
        std::uint64_t second = 0;
        if (pages.size() == 2) second = pages[1];
        else if (pages.size() > 2) {
            second = prp_list;
            for (std::size_t i = 1; i < pages.size(); ++i) put(prp_list + (i - 1) * 8, pages[i], 8);
        }
        const auto lba = disk_offset / 512;
        return command(1, write ? 1 : 2, 1, pages.front(), second, static_cast<std::uint32_t>(lba),
                       static_cast<std::uint32_t>(lba >> 32), static_cast<std::uint32_t>(bytes / 512 - 1));
    }
    auto evidence() const { return nvme_->evidence(); }

private:
    std::unique_ptr<QssdNvme> nvme_;
    static constexpr std::uint64_t admin_sq = 0x1000, admin_cq = 0x2000, io_cq = 0x3000, io_sq = 0x4000;
    static constexpr std::uint64_t prp_list = 0x10000;
    static constexpr unsigned depth = 16;
    std::array<std::uint64_t, 2> next_{};
    std::uint64_t instant_ = 0;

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
    void reg(unsigned offset, std::uint64_t value, unsigned size = 4) {
        nvme_->write_mmio(std::uint64_t(QssdNvme::initial_bar) + offset, size, value);
    }
    unsigned command(unsigned qid, unsigned opcode, unsigned nsid, std::uint64_t prp1, std::uint64_t prp2,
                     std::uint32_t dword10, std::uint32_t dword11, std::uint32_t dword12) {
        const auto sequence = next_[qid]++;
        const auto slot = sequence % depth;
        const auto head = (slot + 1) % depth;
        const auto cid = static_cast<std::uint16_t>(sequence + 1);
        const auto cmd = (qid ? io_sq : admin_sq) + slot * 64;
        memory.fill(cmd, 0, 64);
        put(cmd, opcode, 1); put(cmd + 2, cid, 2); put(cmd + 4, nsid, 4);
        put(cmd + 24, prp1, 8); put(cmd + 32, prp2, 8);
        put(cmd + 40, dword10, 4); put(cmd + 44, dword11, 4); put(cmd + 48, dword12, 4);
        reg(0x1000 + qid * 8, head);
        const auto cqe = (qid ? io_cq : admin_cq) + slot * 16;
        const auto status = get(cqe + 14, 2);
        require((status & 1) == (1 ^ ((sequence / depth) & 1)) && get(cqe + 12, 2) == cid, "completion posted");
        reg(0x1004 + qid * 8, head);
        return static_cast<unsigned>(status >> 1);
    }
};

constexpr std::size_t region_pages = 8, region_bytes = region_pages * page;
struct Region { const char* name; std::uint64_t disk; Bytes expected; };

// Content of every kind the disk has a record for, written through the real
// write path of a byte-moving machine.
std::vector<Region> populate(QssdDisk& disk) {
    Machine machine(disk, false);
    auto& memory = machine.memory;
    std::vector<Region> regions;
    std::uint64_t ram = source_base, at = disk_base;
    const auto store = [&](const char* name) {
        require(!machine.transfer(true, at, ram, region_bytes), std::string("write ") + name);
        regions.push_back({name, at, bytes(memory, ram, region_bytes)});
        ram += 4 * region_bytes; at += 4 * region_bytes;
    };
    prepare(memory, Data::Zero, ram, region_pages); store("zero");
    store("seed");
    prepare(memory, Data::Sparse, ram, region_pages); store("seed with exceptions");
    prepare(memory, Data::Dense, ram, region_pages); store("dense");
    memory.fill(ram, 0xab, region_bytes); store("one byte");
    {
        Bytes pattern(region_bytes);
        for (std::size_t i = 0; i < pattern.size(); ++i) pattern[i] = static_cast<std::uint8_t>(0x10 + i % 8);
        memory.write_block(ram, pattern.data(), pattern.size()); store("period eight");
        for (std::size_t i = 0; i < pattern.size(); ++i) pattern[i] = static_cast<std::uint8_t>(0x40 + i % 3);
        memory.write_block(ram, pattern.data(), pattern.size()); store("period three");
    }
    memory.write_block(ram, regions[3].expected.data(), region_bytes); store("dense again");
    {
        // One region mixing every kind, page by page.
        for (std::size_t i = 0; i < region_pages; ++i)
            memory.write_block(ram + i * page, regions[i % regions.size()].expected.data() + i * page, page);
        store("mixed");
    }
    for (const auto& region : regions) read_exact(disk, region.disk, region.expected, std::string("disk holds ") + region.name);
    return regions;
}

void chain(const std::filesystem::path& file, const std::vector<Region>& regions) {
    QssdDisk disk(file, QssdDisk::Access::ReadWrite, {}, disk_seed);
    Machine rules(disk, true), canonical(disk, false);
    std::uint64_t target = 0x200000000ULL;
    int told = 0;
    rules.mundo.bridge().depend(rules.ram_authority, target, 64 * region_bytes, mundo_x::state::BridgeX::Coherence,
        [&](const mundo_x::state::Event& event) {
            require(event.effect == mundo_x::state::Effect::Assigned && event.length, "the consequence is an assignment");
            ++told;
        });
    for (const auto& region : regions) {
        // The destination holds other content first: adoption must replace it.
        prepare(rules.memory, Data::Dense, target, region_pages);
        const auto before = rules.memory.adopt_stats();
        require(!rules.transfer(false, region.disk, target, region_bytes), std::string("read by rule: ") + region.name);
        require(!canonical.transfer(false, region.disk, target, region_bytes), std::string("read bytes: ") + region.name);
        require(bytes(rules.memory, target, region_bytes) == region.expected, std::string("rule content: ") + region.name);
        require(bytes(canonical.memory, target, region_bytes) == region.expected, std::string("canonical content: ") + region.name);
        const auto after = rules.memory.adopt_stats();
        const auto produced = after.materialized_bytes - before.materialized_bytes;
        const auto adopted = after.adopted_bytes() - before.adopted_bytes();
        std::cout << "  " << region.name << ": adopted " << adopted << " produced " << produced << "\n";
        require(adopted + produced == region_bytes, std::string("every byte accounted: ") + region.name);
        if (std::string(region.name) != "period three" && std::string(region.name) != "mixed")
            require(produced == 0, std::string("no byte produced: ") + region.name);
        target += 4 * region_bytes;
    }
    const auto evidence = rules.evidence();
    require(evidence.rule_reads == regions.size() && evidence.rule_read_bytes == regions.size() * region_bytes &&
            evidence.dma_write_bytes < regions.size() * page, "the reads did not cross the link as bytes");
    require(told == int(regions.size()), "Bridge X told the dependent of every publication");
    const auto law = rules.mundo.stats(mundo_x::state::Law::StorageToMemory);
    require(law.outcomes[0] == regions.size() && law.canonical_cost == 2 * regions.size() * region_bytes &&
            law.cost < law.canonical_cost / 8, "Mundo X kept the account of the law");

    // Independence. The disk changes afterwards: RAM keeps what it read.
    const auto& dense = regions[3];
    const auto adopted_at = 0x200000000ULL + 3 * 4 * region_bytes;
    prepare(rules.memory, Data::Zero, source_base, region_pages);
    require(!rules.transfer(true, dense.disk, source_base, region_bytes), "overwrite the disk region");
    require(bytes(rules.memory, adopted_at, region_bytes) == dense.expected, "RAM keeps the version it read");
    Bytes zeros(region_bytes, 0);
    read_exact(disk, dense.disk, zeros, "the disk has the new content");
    // RAM changes afterwards: the disk keeps its own.
    const auto& again = regions[7];
    const auto again_at = 0x200000000ULL + 7 * 4 * region_bytes;
    auto changed = again.expected;
    for (std::size_t i = 100; i < 5000; i += 7) changed[i] ^= 0xff;
    rules.memory.write_block(again_at + 100, changed.data() + 100, 4900);
    require(bytes(rules.memory, again_at, region_bytes) == changed, "a store on adopted pages lands exactly");
    read_exact(disk, again.disk, again.expected, "a store in RAM does not reach the disk");

    // A buffer that starts inside a page: nothing lines up, everything is still exact.
    const auto& mixed = regions.back();
    require(!rules.transfer(false, mixed.disk, target + 0x200, region_bytes), "unaligned read by rule");
    require(bytes(rules.memory, target + 0x200, region_bytes) == mixed.expected, "unaligned content");

    // An instruction in flight holds its stores: RAM declines, bytes take over.
    {
        const auto pins = rules.memory.pin_writes();
        require(!rules.memory.assign_ram(target, Rule::constant(0, page)), "no relation while a store is pinned");
    }
    std::cout << "  disk: zero=" << disk.describe_stats().zero_blocks << " pattern=" << disk.describe_stats().pattern_blocks
              << " seeded=" << disk.describe_stats().seeded_blocks << " raw=" << disk.describe_stats().raw_blocks
              << " reference=" << disk.describe_stats().reference_blocks << "\n";
}

// A record damaged after it was written is reported by the command that
// reads it: no completion with wrong content, and nothing adopted.
void damaged(const std::filesystem::path& file) {
    QssdDisk disk(file, QssdDisk::Access::ReadWrite, {}, disk_seed);
    Machine rules(disk, true);
    const auto at = disk_base + 200 * region_bytes, source = source_base + 64 * region_bytes;
    prepare(rules.memory, Data::Dense, source, region_pages);
    require(!rules.transfer(true, at, source, region_bytes), "write the region to damage");
    std::array<std::uint64_t, region_pages> records{};
    require(disk.block_versions(at / page, region_pages, records.data()), "locate the records");
    const int fd = ::open(file.c_str(), O_RDWR);
    require(fd >= 0, "open the journal");
    for (const auto record : records) {
        std::uint8_t byte = 0;
        require(record && ::pread(fd, &byte, 1, record + 1000) == 1, "read a stored byte");
        byte ^= 0x5a;
        require(::pwrite(fd, &byte, 1, record + 1000) == 1, "damage a stored byte");
    }
    ::close(fd);
    const auto target = 0x300000000ULL;
    prepare(rules.memory, Data::Zero, target, region_pages);
    const auto before = rules.memory.adopt_stats().adopted_bytes();
    const auto status = rules.transfer(false, at, target, region_bytes);
    // The disk may still hold the verified bytes it was given and serve them;
    // otherwise the command fails. What cannot happen is a completion with
    // other content, or RAM citing a record that no longer checks.
    const auto now = bytes(rules.memory, target, region_bytes);
    require(status ? now == Bytes(region_bytes, 0) : now == bytes(rules.memory, source, region_bytes),
            "a damaged record gives an error or the original bytes, never other content");
    require(rules.evidence().rule_reads == 0 && rules.evidence().rule_undescribed == 1 &&
            rules.memory.adopt_stats().adopted_bytes() == before, "a damaged record is never adopted");
    std::cout << "  damaged record: declined by the disk, status " << status << "\n";
}

}  // namespace

int main() {
    try {
        TempDirectory directory;
        const auto file = directory.path / "chain.rqvd";
        QssdDisk::create_bytes(file, capacity);
        std::vector<Region> regions;
        {
            QssdDisk disk(file, QssdDisk::Access::ReadWrite, {}, disk_seed);
            regions = populate(disk);
        }
        chain(file, regions);
        damaged(file);
        std::cout << "RULE_TRANSFER_CHAIN_PASS checks=" << checks << " regions=" << regions.size() << "\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "RULE_TRANSFER_CHAIN_FAIL " << error.what() << "\n";
        return 1;
    }
}
