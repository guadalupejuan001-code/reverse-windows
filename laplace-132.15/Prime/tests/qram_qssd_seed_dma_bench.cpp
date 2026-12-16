#include "qram_qssd_dma_fixture.hpp"

#include <algorithm>
#include <iomanip>

using namespace qram_qssd_test;

namespace {

struct Result {
    std::uint64_t elapsed_ns = 0, journal_bytes = 0, physical_write_bytes = 0;
    std::uint64_t sync_calls = 0, sync_ns = 0, commits = 0, dma_bytes = 0;
    QssdDisk::SeedHintStats hints;
    SeedDmaStats acquisition;
};

Result trial(const std::filesystem::path& directory, Bus bus, Data data, bool hints,
             unsigned sequence, unsigned commands, unsigned pages) {
    const auto file = directory / (std::string(name(bus)) + '-' + name(data) + '-' +
        (hints ? "hint-" : "byte-") + std::to_string(sequence) + ".rqvd");
    QssdDisk::create_bytes(file, capacity);
    Result result;
    {
        QssdDisk disk(file, QssdDisk::Access::ReadWrite, {}, disk_seed);
        Dma dma(disk, bus, hints);
        prepare(dma.memory, data, source_base, std::size_t(commands) * pages);
        if (data == Data::RepeatedExisting) {
            const auto original = bytes(dma.memory, source_base, page);
            need(disk.write_bytes(disk_base - page, page, original.data()),
                 "Prepare an existing raw dedup candidate before the measurement");
        }
        const auto before = disk.io_stats();
        const auto before_stats = disk.stats();
        const auto start_bytes = before_stats.physical_bytes;
        const auto dma_before = dma.dma_read_bytes;
        const auto started = std::chrono::steady_clock::now();
        for (unsigned i = 0; i < commands; ++i) {
            const auto offset = std::uint64_t(i) * pages * page;
            dma.write(disk_base + offset, {{source_base + offset, std::size_t(pages) * page}});
        }
        result.elapsed_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - started).count();
        const auto after = disk.io_stats();
        result.journal_bytes = disk.stats().physical_bytes - start_bytes;
        result.physical_write_bytes = after.write_bytes - before.write_bytes;
        result.sync_calls = after.sync_calls - before.sync_calls;
        result.sync_ns = after.sync_ns - before.sync_ns;
        result.commits = disk.stats().commits - before_stats.commits;
        result.dma_bytes = dma.dma_read_bytes - dma_before;
        result.hints = disk.seed_hint_stats();
        result.acquisition = dma.stats();
        need(result.sync_calls == commands && result.commits == commands &&
             result.journal_bytes == result.physical_write_bytes, "Benchmark matches actual fsync and journal bytes");
        for (unsigned i = 0; i < commands; ++i) {
            const auto offset = std::uint64_t(i) * pages * page;
            read_exact(disk, disk_base + offset, bytes(dma.memory, source_base + offset, pages * page),
                       "Benchmark verifies every byte outside the timer");
        }
    }
    {
        QssdDisk reopened(file, QssdDisk::Access::ReadOnly);
        cosmic_pc::MemoryFabric memory(ram_capacity, 32ULL << 20);
        memory.configure_seeded_field(0, 1ULL << 20, true);
        prepare(memory, data, source_base, std::size_t(commands) * pages);
        for (unsigned i = 0; i < commands; ++i) {
            const auto offset = std::uint64_t(i) * pages * page;
            read_exact(reopened, disk_base + offset, bytes(memory, source_base + offset, pages * page),
                       "Benchmark verifies every committed byte after reopen");
        }
    }
    std::filesystem::remove(file);
    return result;
}

Result median(std::vector<Result> results) {
    std::sort(results.begin(), results.end(), [](const auto& a, const auto& b) { return a.elapsed_ns < b.elapsed_ns; });
    return results[results.size() / 2];
}

void output(Bus bus, Data data, unsigned repetitions, unsigned commands, unsigned pages,
            const Result& old, const Result& hint) {
#if defined(__aarch64__)
    constexpr auto arch = "aarch64";
#elif defined(__x86_64__)
    constexpr auto arch = "x86_64";
#else
    constexpr auto arch = "other";
#endif
    std::cout << "{\"benchmark\":\"qram_qssd_seed_dma\",\"arch\":\"" << arch
              << "\",\"bus\":\"" << name(bus) << "\",\"data\":\"" << name(data)
              << "\",\"repetitions\":" << repetitions << ",\"commands\":" << commands
              << ",\"pages_per_command\":" << pages << ",\"logical_bytes\":" << std::uint64_t(commands) * pages * page
              << ",\"byte_ns\":" << old.elapsed_ns << ",\"hint_ns\":" << hint.elapsed_ns
              << ",\"time_ratio_hint_over_byte\":" << std::setprecision(6)
              << double(hint.elapsed_ns) / double(old.elapsed_ns)
              << ",\"byte_journal_bytes\":" << old.journal_bytes << ",\"hint_journal_bytes\":" << hint.journal_bytes
              << ",\"byte_physical_write_bytes\":" << old.physical_write_bytes
              << ",\"hint_physical_write_bytes\":" << hint.physical_write_bytes
              << ",\"byte_sync_calls\":" << old.sync_calls << ",\"hint_sync_calls\":" << hint.sync_calls
              << ",\"byte_sync_ns\":" << old.sync_ns << ",\"hint_sync_ns\":" << hint.sync_ns
              << ",\"byte_dma_read_bytes\":" << old.dma_bytes << ",\"hint_dma_read_bytes\":" << hint.dma_bytes
              << ",\"considered_pages\":" << hint.acquisition.considered_pages
              << ",\"acquired_pages\":" << hint.acquisition.acquired_pages
              << ",\"unavailable_pages\":" << hint.acquisition.unavailable_pages
              << ",\"provider_failures\":" << hint.acquisition.provider_failures
              << ",\"zero_prefix_skips\":" << hint.acquisition.zero_prefix_skips
              << ",\"offered_pages\":" << hint.hints.offered_pages
              << ",\"accepted_pages\":" << hint.hints.accepted_pages
              << ",\"invalid_pages\":" << hint.hints.invalid_pages
              << ",\"mismatch_pages\":" << hint.hints.mismatch_pages
              << ",\"skipped_dedup_hints\":" << hint.hints.skipped_dedup_hints
              << ",\"verified_bytes\":" << hint.hints.verified_bytes
              << ",\"recipe_bytes\":" << hint.hints.recipe_bytes
              << ",\"record_bytes\":" << hint.hints.record_bytes
              << ",\"same_commit_fsync\":true,\"reopen_exact\":true}\n";
}

} // namespace

int main(int argc, char** argv) {
    try {
        const auto repetitions = argc > 1 ? std::stoul(argv[1]) : 5UL;
        const auto commands = argc > 2 ? std::stoul(argv[2]) : 8UL;
        const auto pages = argc > 3 ? std::stoul(argv[3]) : 64UL;
        need(repetitions && repetitions <= 31 && commands && commands <= 64 && pages && pages <= 64,
             "Usage: qram_qssd_seed_dma_bench [repetitions 1..31] [commands 1..64] [pages 1..64]");
        TempDirectory directory;
        for (const auto bus : {Bus::Ahci, Bus::Nvme}) {
            for (const auto data : {Data::Zero, Data::Seed, Data::Sparse, Data::Dense,
                                   Data::Repeated, Data::RepeatedExisting}) {
                std::vector<Result> baseline, candidate;
                for (unsigned i = 0; i < repetitions; ++i) {
                    // Alternate order to avoid always giving the second route a warm filesystem.
                    if (i & 1U) {
                        candidate.push_back(trial(directory.path, bus, data, true, i, commands, pages));
                        baseline.push_back(trial(directory.path, bus, data, false, i, commands, pages));
                    } else {
                        baseline.push_back(trial(directory.path, bus, data, false, i, commands, pages));
                        candidate.push_back(trial(directory.path, bus, data, true, i, commands, pages));
                    }
                    need(baseline.back().dma_bytes == candidate.back().dma_bytes &&
                         baseline.back().sync_calls == candidate.back().sync_calls &&
                         baseline.back().commits == candidate.back().commits,
                         "Benchmark routes have identical DMA bytes and durability work");
                }
                output(bus, data, repetitions, commands, pages, median(baseline), median(candidate));
            }
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "QRAM_QSSD_SEED_DMA_BENCH_FAIL " << error.what() << '\n';
        return 1;
    }
}
