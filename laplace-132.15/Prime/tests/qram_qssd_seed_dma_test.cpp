#include "qram_qssd_dma_fixture.hpp"

using namespace qram_qssd_test;

namespace {

struct BoundByte final : cosmic_pc::EtherStateRam::QuantumAuthority {
    std::uint64_t address;
    mutable unsigned reads = 0;
    explicit BoundByte(std::uint64_t at) : address(at) {}
    bool contains(std::uint64_t at) const noexcept override { return at == address; }
    std::vector<std::uint64_t> bound_addresses(std::uint64_t first, std::size_t count) const override {
        return address >= first && address - first < count ? std::vector<std::uint64_t>{address}
                                                          : std::vector<std::uint64_t>{};
    }
    std::uint8_t read(std::uint64_t) const override { ++reads; throw std::runtime_error("Unresolved binding"); }
    void write(const std::vector<std::pair<std::uint64_t, std::uint8_t>>&) override {
        throw std::runtime_error("Fixture has no classical quantum writes");
    }
    std::uint64_t revision() const noexcept override { return 1; }
    std::size_t state_bytes() const noexcept override { return sizeof(*this); }
    void reset() noexcept override {}
};

void check_acquisition() {
    cosmic_pc::MemoryFabric memory(ram_capacity, 16ULL << 20);
    need(!memory.seed_page_snapshot(source_base), "Ordinary zero RAM has no seed provenance");
    memory.configure_seeded_field(0, 1ULL << 20, true);
    need(!memory.seed_page_snapshot(0) && !memory.seed_page_snapshot(source_base + 1) &&
         !memory.seed_page_snapshot(ram_capacity), "Reject zero prefix, partial and out of range pages");
    auto original = memory.seed_page_snapshot(source_base);
    need(original && original->valid() && original->corrections.empty() && original->seed != disk_seed &&
         original->first_word == source_base / 8, "Snapshot preserves independent RAM seed and >4 GiB coordinate");
    const auto before = bytes(memory, source_base, page);
    prepare(memory, Data::Sparse, source_base, 1);
    const auto sparse = memory.seed_page_snapshot(source_base);
    need(sparse && sparse->corrections.size() == 4, "Sparse writes export bounded XOR corrections");
    Bytes projected(page);
    need(reverse_windows::qssd_seed::decode(reverse_windows::qssd_seed::from_snapshot(*sparse), projected.data()) &&
         projected == bytes(memory, source_base, page), "Canonical projection reproduces every corrected byte");
    need(reverse_windows::qssd_seed::decode(reverse_windows::qssd_seed::from_snapshot(*original), projected.data()) &&
         projected == before, "Owned snapshot survives mutation without a dangling page pointer");
    const auto dense = source_base + page;
    for (unsigned i = 0; i < mundo_x::EtherSeedPageV1::max_corrections + 1; ++i)
        memory.write_byte(dense + i * 8, memory.read_byte(dense + i * 8) ^ 0x5a);
    need(!memory.seed_page_snapshot(dense), "Over-budget correction list is ineligible before metadata copy");
    prepare(memory, Data::Dense, dense + page, 1);
    need(!memory.seed_page_snapshot(dense + page), "Dense RAM retains ordinary materialized DMA path");
    memory.attach_window(source_base + 4 * page, page, [](auto) { return std::uint8_t(0); }, [](auto, auto) {});
    need(!memory.seed_page_snapshot(source_base + 4 * page), "MMIO/device windows never gain RAM provenance");
    auto bound = std::make_shared<BoundByte>(source_base + 5 * page + 13);
    memory.attach_quantum_authority(bound);
    need(!memory.seed_page_snapshot(source_base + 5 * page) && !bound->reads,
         "Unresolved quantum bindings are excluded without measurement or read");
}

struct Region { std::uint64_t disk; Bytes data; };

std::vector<Region> exercise_dma(QssdDisk& disk, Bus bus, bool enabled) {
    Dma dma(disk, bus, enabled);
    for (unsigned i = 0; i < 4; ++i) prepare(dma.memory, static_cast<Data>(i), source_base + i * page, 1);
    std::vector<Region> expected{{disk_base, bytes(dma.memory, source_base, 4 * page)}};
    dma.write(disk_base, {{source_base, 4 * page}});
    const auto a = source_base + 16 * page, b = source_base + 32 * page;
    prepare(dma.memory, Data::Sparse, b, 1);
    auto combined = bytes(dma.memory, a, page);
    const auto second = bytes(dma.memory, b, page);
    combined.insert(combined.end(), second.begin(), second.end());
    expected.push_back({disk_base + 8 * page, combined});
    dma.write(expected.back().disk, {{a, page}, {b, page}});
    // A later partial write must preserve all unmodified bytes of a Seeded record.
    constexpr auto partial_ram = source_base + 48 * page;
    dma.memory.fill(partial_ram, 0x77, 512);
    dma.write(disk_base + page + 512, {{partial_ram, 512}});
    std::fill_n(expected.front().data.begin() + page + 512, 512, 0x77);
    // Partial destination blocks and source pages deliberately take byte fallback.
    expected.push_back({disk_base + 24 * page + 512, bytes(dma.memory, a, page)});
    dma.write(expected.back().disk, {{a, page}});
    expected.push_back({disk_base + 32 * page, bytes(dma.memory, a + 512, page)});
    dma.write(expected.back().disk, {{a + 512, page}});
    for (const auto& region : expected) read_exact(disk, region.disk, region.data, "DMA byte differential while mounted");
    const auto stats = disk.seed_hint_stats();
    const auto source = dma.stats();
    need(stats.accepted_pages == (enabled ? 4U : 0U) && !stats.invalid_pages && !stats.mismatch_pages,
         "Only four complete eligible pages select the origin recipe");
    need(source.considered_pages == (enabled ? 6U : 0U) && source.acquired_pages == (enabled ? 4U : 0U) &&
         source.unavailable_pages == (enabled ? 1U : 0U) && source.zero_prefix_skips == (enabled ? 1U : 0U) &&
         !source.provider_failures,
         "Source telemetry distinguishes coordinate, zero and dense paths");
    need(disk.io_stats().sync_calls == 5 && disk.stats().commits == 5,
         "Hinted and baseline use identical five commits and fsync calls");
    need(stats.verified_bytes == (enabled ? 4U * page : 0) &&
         stats.record_bytes == stats.recipe_bytes + stats.accepted_pages * 56,
         "Journal counters count stored bytes, including actual record envelope");
    return expected;
}

void check_dma(const std::filesystem::path& directory, Bus bus) {
    std::vector<Region> baseline;
    std::uint64_t baseline_size = 0, hinted_size = 0;
    for (const bool enabled : {false, true}) {
        const auto file = directory / (std::string(name(bus)) + (enabled ? "-hints.rqvd" : "-bytes.rqvd"));
        QssdDisk::create_bytes(file, capacity);
        std::vector<Region> expected;
        {
            QssdDisk disk(file, QssdDisk::Access::ReadWrite, {}, disk_seed);
            expected = exercise_dma(disk, bus, enabled);
            if (enabled) hinted_size = disk.stats().physical_bytes;
            else baseline_size = disk.stats().physical_bytes;
        }
        {
            // Recovery is independent of the configured write seed and RAM lifetime.
            QssdDisk disk(file);
            need(!disk.recovery_stats().used_checkpoint, "Replay the unmodified journal format");
            for (const auto& region : expected) read_exact(disk, region.disk, region.data, "Reopen reconstructs all bytes");
            need(disk.checkpoint(), "Save ordinary v2 checkpoint for origin-coordinate records");
        }
        {
            QssdDisk disk(file, QssdDisk::Access::ReadOnly);
            need(disk.recovery_stats().used_checkpoint, "Reopen origin recipes through standard checkpoint");
            for (const auto& region : expected) read_exact(disk, region.disk, region.data, "Checkpoint byte differential");
        }
        if (!enabled) baseline = expected;
        else {
            need(baseline.size() == expected.size(), "Differential region count");
            for (std::size_t i = 0; i < expected.size(); ++i)
                need(baseline[i].disk == expected[i].disk && baseline[i].data == expected[i].data,
                     "Old byte path and hint path have identical disk-visible content");
        }
    }
    need(hinted_size < baseline_size, "Real DMA mixed workload reduces journal bytes");
    std::cout << "QRAM_QSSD_DMA_CASE bus=" << name(bus) << " baseline_bytes=" << baseline_size
              << " hinted_bytes=" << hinted_size << " fsync_each=5 reopened=1 partial=1\n";
}

void check_rejected_hints(const std::filesystem::path& directory) {
    const auto file = directory / "rejected.rqvd";
    QssdDisk::create_bytes(file, capacity);
    cosmic_pc::MemoryFabric memory(ram_capacity, 16ULL << 20);
    memory.configure_seeded_field(0, 1ULL << 20, true);
    const auto snapshot = *memory.seed_page_snapshot(source_base);
    auto data = bytes(memory, source_base, page);
    std::vector<Region> expected;
    {
        QssdDisk disk(file, QssdDisk::Access::ReadWrite, {}, disk_seed);
        const auto submit = [&](mundo_x::EtherSeedPageV1 hint, Bytes operand, std::size_t hint_offset = 0) {
            const auto offset = disk_base + expected.size() * page;
            need(disk.write_bytes_hinted(offset, operand.size(), operand.data(), {{hint_offset, std::move(hint)}}),
                 "Rejected descriptor preserves a successful exact byte write");
            expected.push_back({offset, std::move(operand)});
        };
        auto bad = snapshot; bad.format += 1; submit(bad, data);
        bad = snapshot; bad.first_word += 1; submit(bad, data);
        bad = snapshot; bad.corrections = {{512, 1}}; submit(bad, data);
        bad = snapshot; bad.corrections = {{1, 1}, {1, 2}}; submit(bad, data);
        bad = snapshot; bad.corrections = {{1, 0}}; submit(bad, data);
        bad = snapshot;
        for (unsigned i = 0; i <= mundo_x::EtherSeedPageV1::max_corrections; ++i)
            bad.corrections.push_back({static_cast<std::uint16_t>(i), 1});
        submit(bad, data);
        submit(snapshot, data, 1); // Not an aligned, complete operand page.
        memory.write_byte(source_base + 213, memory.read_byte(source_base + 213) ^ 0x80);
        submit(snapshot, bytes(memory, source_base, page)); // Snapshot now stale.
        const auto stats = disk.seed_hint_stats();
        need(stats.offered_pages == 8 && stats.invalid_pages == 7 && stats.mismatch_pages == 1 &&
             !stats.accepted_pages && stats.verified_bytes == page,
             "Malformed and stale fallbacks are separately counted, never silently trusted");
        for (const auto& region : expected) read_exact(disk, region.disk, region.data, "Rejected hint exact bytes");
    }
    QssdDisk disk(file, QssdDisk::Access::ReadOnly);
    for (const auto& region : expected) read_exact(disk, region.disk, region.data, "Rejected hint persists exact bytes");
}

void check_provider_failure(const std::filesystem::path& directory, Bus bus) {
    const auto file = directory / (std::string(name(bus)) + "-provider-failure.rqvd");
    QssdDisk::create_bytes(file, capacity);
    QssdDisk disk(file, QssdDisk::Access::ReadWrite, {}, disk_seed);
    Dma dma(disk, bus, true, [](std::uint64_t) -> std::optional<mundo_x::EtherSeedPageV1> {
        throw std::runtime_error("Optional provider unavailable");
    });
    const auto expected = bytes(dma.memory, source_base, page);
    dma.write(disk_base, {{source_base, page}});
    read_exact(disk, disk_base, expected, "Provider failure does not fail ordinary DMA");
    need(dma.stats().provider_failures == 1 && !disk.seed_hint_stats().offered_pages,
         "Provider failure has explicit fallback telemetry");
}

void check_stale_dma(const std::filesystem::path& directory, Bus bus) {
    const auto file = directory / (std::string(name(bus)) + "-stale-dma.rqvd");
    QssdDisk::create_bytes(file, capacity);
    cosmic_pc::MemoryFabric old_ram(ram_capacity, 16ULL << 20);
    old_ram.configure_seeded_field(0, 1ULL << 20, true);
    const auto old_page = old_ram.seed_page_snapshot(source_base);
    QssdDisk disk(file, QssdDisk::Access::ReadWrite, {}, disk_seed);
    Dma dma(disk, bus, true, [old_page](std::uint64_t) { return old_page; });
    prepare(dma.memory, Data::Sparse, source_base, 1);
    const auto expected = bytes(dma.memory, source_base, page);
    dma.write(disk_base, {{source_base, page}});
    read_exact(disk, disk_base, expected, "Stale provenance cannot override authoritative captured DMA bytes");
    need(disk.seed_hint_stats().mismatch_pages == 1 && !disk.seed_hint_stats().accepted_pages,
         "Real DMA stale-descriptor mismatch is counted");
}

void check_ahci_chunk_boundary(const std::filesystem::path& directory) {
    const auto file = directory / "ahci-chunk.rqvd";
    QssdDisk::create_bytes(file, capacity);
    constexpr auto chunk = 4U << 20;
    Bytes expected;
    {
        QssdDisk disk(file, QssdDisk::Access::ReadWrite, {}, disk_seed);
        Dma dma(disk, Bus::Ahci, true);
        const auto second = source_base + chunk * 2;
        expected = bytes(dma.memory, source_base, chunk);
        const auto tail = bytes(dma.memory, second, page);
        expected.insert(expected.end(), tail.begin(), tail.end());
        dma.write(disk_base, {{source_base, chunk}, {second, page}});
        need(disk.stats().commits == 2 && disk.io_stats().sync_calls == 2 &&
             disk.seed_hint_stats().accepted_pages == chunk / page + 1,
             "Large ATA command keeps original two transaction boundaries and rebases every hint");
        read_exact(disk, disk_base, expected, "Hints at 4 MiB chunk boundary reconstruct exactly");
    }
    QssdDisk reopened(file, QssdDisk::Access::ReadOnly);
    read_exact(reopened, disk_base, expected, "Both large ATA commits survive reopen");
}

void check_zero_prefix(const std::filesystem::path& directory, Bus bus) {
    const auto file = directory / (std::string(name(bus)) + "-zero-prefix.rqvd");
    QssdDisk::create_bytes(file, capacity);
    Bytes expected;
    {
        QssdDisk disk(file, QssdDisk::Access::ReadWrite, {}, disk_seed);
        Dma dma(disk, bus, true);
        for (unsigned i = 0; i < 16; ++i) dma.memory.write_byte(source_base + i, 0);
        need(bool(dma.memory.seed_page_snapshot(source_base)), "A zero prefix can have a valid generated recipe");
        expected = bytes(dma.memory, source_base, page);
        need(std::any_of(expected.begin() + 16, expected.end(), [](auto byte) { return byte != 0; }),
             "Zero-prefix fixture retains nonzero generated tail");
        dma.write(disk_base, {{source_base, page}});
        need(dma.stats().zero_prefix_skips == 1 && !dma.stats().acquired_pages &&
             !disk.seed_hint_stats().offered_pages, "Sixteen-byte heuristic skips only the optional hint");
        read_exact(disk, disk_base, expected, "Zero prefix never discards or assumes the rest of the page");
    }
    QssdDisk reopened(file, QssdDisk::Access::ReadOnly);
    read_exact(reopened, disk_base, expected, "Zero-prefix fallback preserves generated tail after reopen");
}

void check_repeated_existing(const std::filesystem::path& directory, Bus bus) {
    std::array<std::uint64_t, 2> stored{};
    for (const bool hints : {false, true}) {
        const auto file = directory / (std::string(name(bus)) + (hints ? "-repeat-hint.rqvd" : "-repeat-byte.rqvd"));
        QssdDisk::create_bytes(file, capacity);
        Bytes expected;
        {
            QssdDisk disk(file, QssdDisk::Access::ReadWrite, {}, disk_seed);
            Dma dma(disk, bus, hints);
            prepare(dma.memory, Data::RepeatedExisting, source_base, 64);
            expected = bytes(dma.memory, source_base, 64 * page);
            need(disk.write_bytes(disk_base - page, page, expected.data()), "Preexisting ordinary raw dedup candidate");
            const auto before = disk.stats().physical_bytes;
            dma.write(disk_base, {{source_base, expected.size()}});
            stored[hints ? 1 : 0] = disk.stats().physical_bytes - before;
            if (hints)
                need(disk.seed_hint_stats().accepted_pages == 64 && disk.seed_hint_stats().recipe_bytes == 18 &&
                     disk.seed_hint_stats().record_bytes == 74 && !disk.seed_hint_stats().skipped_dedup_hints,
                     "Repeated descriptors and every page's bytes share one existing Seeded range record");
            read_exact(disk, disk_base, expected, "Repeated source coordinate matches existing dedup bytes");
            need(disk.stats().commits == 2 && disk.io_stats().sync_calls == 2,
                 "Existing dedup comparison keeps identical transaction durability");
        }
        QssdDisk reopened(file, QssdDisk::Access::ReadOnly);
        read_exact(reopened, disk_base, expected, "Repeated source rule survives reopen");
    }
    std::cout << "QRAM_QSSD_REPEAT_EXISTING bus=" << name(bus) << " byte_journal=" << stored[0]
              << " hinted_journal=" << stored[1] << '\n';
    need(stored[1] < stored[0], "Validated repeated coordinates beat individual existing dedup references");
}

void check_range_boundaries(const std::filesystem::path& directory) {
    const auto file = directory / "range-boundaries.rqvd";
    QssdDisk::create_bytes(file, capacity);
    cosmic_pc::MemoryFabric memory(ram_capacity, 16ULL << 20);
    memory.configure_seeded_field(0, 1ULL << 20, true);
    const auto a = *memory.seed_page_snapshot(source_base);
    const auto b = *memory.seed_page_snapshot(source_base + page);
    const auto bytes_a = bytes(memory, source_base, page), bytes_b = bytes(memory, source_base + page, page);
    auto invalid_a = a; ++invalid_a.format;
    auto invalid_b = b; invalid_b.corrections.push_back({512, 1});
    // Two ordinary zero pages must stop their range exactly at the first hint.
    // Then valid ranges are split by malformed metadata, stale content and a
    // different valid coordinate; the trailing partial page must stay intact.
    Bytes expected(12 * page + 512, 0);
    for (const auto index : {2U, 3U, 4U, 5U, 6U, 10U})
        std::copy(bytes_a.begin(), bytes_a.end(), expected.begin() + index * page);
    for (const auto index : {7U, 8U, 9U, 11U})
        std::copy(bytes_b.begin(), bytes_b.end(), expected.begin() + index * page);
    std::fill_n(expected.begin() + 12 * page, 512, 0x3d);
    const reverse_windows::BlockDisk::SeedHints hints{
        {2 * page, a}, {3 * page, a}, {4 * page, invalid_a}, {5 * page, a}, {6 * page, a},
        {7 * page, a}, {8 * page, b}, {9 * page, b}, {10 * page, a}, {11 * page, invalid_b}};
    {
        QssdDisk disk(file, QssdDisk::Access::ReadWrite, {}, disk_seed);
        need(disk.write_bytes_hinted(disk_base, expected.size(), expected.data(), hints),
             "Range boundaries preserve a complete committed transaction");
        read_exact(disk, disk_base, expected, "Malformed/stale hints split ranges without skipping operands");
        const auto stats = disk.seed_hint_stats();
        need(stats.offered_pages == 10 && stats.accepted_pages == 7 && stats.invalid_pages == 2 &&
             stats.mismatch_pages == 1 && stats.verified_bytes == 8 * page &&
             stats.recipe_bytes == 4 * 18 && stats.record_bytes == 4 * 74 && !stats.skipped_dedup_hints,
             "Every accepted range page is verified and four real records are counted exactly");
        Bytes sector(512, 0x77);
        need(disk.write_bytes(disk_base + 3 * page + 512, sector.size(), sector.data()),
             "Partial overwrite of a member of a hinted range");
        std::copy(sector.begin(), sector.end(), expected.begin() + 3 * page + 512);
        read_exact(disk, disk_base, expected, "Partial overwrite leaves other range members and tail unchanged");
        std::uint64_t expected_xor = 0;
        for (std::size_t i = 0; i < expected.size(); i += 8)
            expected_xor ^= reverse_windows::qssd_seed::detail::load_word(expected.data() + i);
        need(disk.xor_summary().word == expected_xor, "Range aggregate equals exact logical bytes after partial update");
    }
    QssdDisk reopened(file, QssdDisk::Access::ReadOnly);
    read_exact(reopened, disk_base, expected, "Range splits and partial update recover exactly without RAM");
}

void check_single_existing(const std::filesystem::path& directory, Bus bus) {
    const auto file = directory / (std::string(name(bus)) + "-single-existing.rqvd");
    QssdDisk::create_bytes(file, capacity);
    Bytes expected;
    {
        QssdDisk disk(file, QssdDisk::Access::ReadWrite, {}, disk_seed);
        Dma dma(disk, bus, true);
        expected = bytes(dma.memory, source_base, page);
        need(disk.write_bytes(disk_base - page, page, expected.data()), "Seed existing raw single-page candidate");
        const auto before = disk.stats().physical_bytes;
        dma.write(disk_base, {{source_base, page}});
        const auto stats = disk.seed_hint_stats();
        need(stats.skipped_dedup_hints == 1 && !stats.accepted_pages && !stats.mismatch_pages &&
             disk.stats().physical_bytes - before == 112,
             "A single existing raw page uses the ordinary Reference and Commit after exact comparison");
        read_exact(disk, disk_base, expected, "Dedup preference preserves captured DMA bytes");
    }
    QssdDisk reopened(file, QssdDisk::Access::ReadOnly);
    read_exact(reopened, disk_base, expected, "Dedup preference persists the same source coordinate");
}

} // namespace

int main() {
    try {
        TempDirectory directory;
        check_acquisition();
        check_rejected_hints(directory.path);
        for (const auto bus : {Bus::Ahci, Bus::Nvme}) {
            check_dma(directory.path, bus);
            check_provider_failure(directory.path, bus);
            check_stale_dma(directory.path, bus);
            check_zero_prefix(directory.path, bus);
            check_repeated_existing(directory.path, bus);
            check_single_existing(directory.path, bus);
        }
        check_ahci_chunk_boundary(directory.path);
        check_range_boundaries(directory.path);
        std::cout << "QRAM_QSSD_SEED_DMA_PASS ram=68719476736 disk=2000000000000 journal_format=1"
                     " exact_bytes=1 malformed=7 stale=1 quantum_excluded=1 source_independent=1\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "QRAM_QSSD_SEED_DMA_FAIL " << error.what() << '\n';
        return 1;
    }
}
