#include "ether_jit_cache_metadata_host.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

// Compile this identical harness against each Mundo X include directory.
// Each process runs one workload so allocator retention cannot contaminate
// RSS comparisons. Code is emitted to exercise admission, never executed.
namespace {
using namespace cosmic_pc::ether_arm64;
using Clock = std::chrono::steady_clock;
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
std::uint64_t elapsed(Clock::time_point start) {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
}
std::uint64_t resident_bytes() {
    std::ifstream input("/proc/self/statm");
    std::uint64_t pages = 0, resident = 0;
    input >> pages >> resident;
    return resident * static_cast<std::uint64_t>(getpagesize());
}
void run(const std::string& workload) {
    unsigned positives = 0, negatives = 0;
    if (workload == "negative") negatives = 4;
    else if (workload == "sparse") positives = 1;
    else if (workload == "dense") positives = 4;
    else if (workload == "mixed") { positives = 1; negatives = 4; }
    else if (workload == "positive-probes") positives = 8;
    else throw std::runtime_error("workload must be negative, sparse, dense, mixed or positive-probes");

    constexpr unsigned keys_per_set = 8;
    std::vector<std::array<std::uint64_t, keys_per_set>> keys(Cache::kSets);
    std::vector<unsigned> counts(Cache::kSets);
    std::size_t remaining = Cache::kSets * keys_per_set;
    for (std::uint64_t rip = 0x100000; remaining; ++rip) {
        require(rip < 0x200000, "could not generate cache collisions");
        const auto index = translation_cache_set_index(rip, Cache::kLogicalBytes);
        auto& count = counts[index];
        if (count < keys_per_set) { keys[index][count++] = rip; --remaining; }
    }
    std::array<std::uint8_t, Block::kMaxBytes> positive_bytes{}, negative_bytes{};
    const std::array<std::uint8_t, 5> moves{{0x8b, 0xc1, 0x8b, 0xd0, 0xf4}};
    std::copy(moves.begin(), moves.end(), positive_bytes.begin());
    negative_bytes[0] = 0x0f; negative_bytes[1] = 0xa2; // CPUID is a scalar boundary.
    const auto positive = decode_jit(positive_bytes.data(), positive_bytes.size(), 0x100000, true, true);
    const auto negative = decode_jit(negative_bytes.data(), negative_bytes.size(), 0x100000, true, true);
    require(positive.can_translate() && !negative.can_translate(), "decoder fixture changed");

    const auto rss_before = resident_bytes();
    Cache cache(Cache::kLogicalBytes);
    const auto rss_reserved = resident_bytes();
    unsigned admitted = 0;
    const auto fill_start = Clock::now();
    for (unsigned set = 0; set < Cache::kSets; ++set) {
        for (unsigned way = 0; way < positives + negatives; ++way) {
            auto lookup = cache.lookup(keys[set][way]);
            require(bool(lookup), "lookup failed");
            auto& entry = lookup->entry;
            const bool supported = way < positives;
            const auto& block = supported ? positive : negative;
            jit_cache_test::remember(cache, entry, block);
            entry.checked_bytes = supported ? block.size : Block::kMaxBytes;
            entry.code_version = 1;
            if (!supported) continue;
            require(entry.code.build(cache.code_arena(), positive), "code publication failed");
            if (auto* slot = cache.admission_slot(*lookup)) {
                cache.admit(entry, *slot);
                ++admitted;
            }
        }
    }
    const auto fill_ns = elapsed(fill_start);
    require(cache.allocated_sets() == Cache::kSets, "not all cache sets were covered");
    require(admitted == Cache::kSets * std::min(positives, unsigned(Cache::kWays)),
            "admission policy changed");
    require(!cache.code_arena().flushes(), "fixture exhausted the code arena");
    const auto metadata = jit_cache_test::metadata_bytes(cache);
    const auto headers = jit_cache_test::header_bytes(cache);
    const auto payloads = jit_cache_test::payload_count(cache);
    const auto payload_bytes = jit_cache_test::payload_bytes(cache);
    const auto rss_filled = resident_bytes();
    const auto arena_used = cache.code_arena().bytes_used();
    std::uint64_t checksum = 0;
    const auto warm_start = Clock::now();
    constexpr unsigned rounds = 8;
    for (unsigned round = 0; round < rounds; ++round)
        for (unsigned set = 0; set < Cache::kSets; ++set)
            for (unsigned way = 0; way < positives + negatives; ++way) {
                const auto found = cache.lookup(keys[set][way]);
                require(found && found->entry.rip == keys[set][way], "lookup identity changed");
                require(bool(found->entry.code) == (way < positives), "probe or compiled code was lost");
                checksum += found->entry.checked_bytes;
            }
    const auto warm_ns = elapsed(warm_start);
    require(metadata == jit_cache_test::metadata_bytes(cache), "warm lookups changed metadata");
    const auto clear_start = Clock::now();
    cache.clear();
    const auto clear_ns = elapsed(clear_start);
    require(!cache.allocated_sets() && !cache.code_arena().bytes_used() &&
            !jit_cache_test::payload_count(cache), "clear retained a live payload");
    std::cout << "{\"status\":\"PASS\",\"host\":\"" << jit_cache_test::host
              << "\",\"execution\":\"metadata-and-emission-no-native-execution\",\"workload\":\"" << workload
              << "\",\"lazy_payloads\":" << (jit_cache_test::Lazy<Cache>::value ? "true" : "false")
              << ",\"sets\":" << Cache::kSets << ",\"positive_keys\":" << Cache::kSets * positives
              << ",\"negative_keys\":" << Cache::kSets * negatives << ",\"admitted\":" << admitted
              << ",\"entry_bytes\":" << sizeof(Cache::Entry) << ",\"set_bytes\":" << sizeof(Cache::Set)
              << ",\"cache_metadata_bytes\":" << metadata << ",\"cache_header_bytes\":" << headers
              << ",\"decoded_payload_count\":" << payloads << ",\"decoded_payload_bytes\":" << payload_bytes
              << ",\"jit_arena_used\":" << arena_used << ",\"jit_arena_reserved\":" << cache.code_arena().capacity()
              << ",\"rss_before\":" << rss_before << ",\"rss_reserved\":" << rss_reserved
              << ",\"rss_filled\":" << rss_filled << ",\"rss_after_clear\":" << resident_bytes()
              << ",\"fill_ns\":" << fill_ns << ",\"warm_lookup_ns\":" << warm_ns
              << ",\"warm_lookups\":" << std::uint64_t(rounds) * Cache::kSets * (positives + negatives)
              << ",\"clear_ns\":" << clear_ns << ",\"checksum\":" << checksum
              << ",\"metadata_excludes_allocator_overhead\":true}\n";
}
} // namespace
int main(int argc, char** argv) {
    try { run(argc > 1 ? argv[1] : "negative"); }
    catch (const std::exception& error) { std::cerr << "JIT_CACHE_LAYOUT_FAIL " << error.what() << '\n'; return 1; }
}
