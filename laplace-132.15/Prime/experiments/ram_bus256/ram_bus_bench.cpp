// Reproducible QRAM experiment. This exercises the real MemoryFabric authority,
// never a stand-alone memcpy masquerading as guest memory throughput.
//
// same_api: one 32-byte authority request at every transport width.
// api_granularity: identical 32-byte logical work, in 8/16/32-byte requests.
// Concurrent mutation always holds ONE external owner mutex for the complete
// logical operation. The transport width does not confer x86 atomicity.
#include "memory_fabric.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <mutex>
#include <numeric>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#if defined(__unix__) || defined(__APPLE__)
#include <sys/resource.h>
#include <unistd.h>
#endif

namespace {
using Fabric = cosmic_pc::MemoryFabric;
using Clock = std::chrono::steady_clock;
using Block = std::array<std::uint8_t, 32>;
constexpr std::uint64_t kLogicalBytes = 64ULL << 30;
constexpr std::uint64_t kPayloadBudget = 64ULL << 20;
constexpr std::uint64_t kBase = (1ULL << 32) + (2ULL << 20);
constexpr std::size_t kDenseBytes = 4ULL << 20;
constexpr std::size_t kNodes = kDenseBytes / 32;
constexpr std::size_t kCompactPages = 2048;
constexpr std::uint64_t kSeed = 0x9bda35773a1d634fULL;
static_assert(Fabric::kUsesStateRam, "benchmark must select EtherStateRam");
static_assert(kDenseBytes % Fabric::kPageSize == 0);

struct Options {
  std::size_t iterations = 100000;
  unsigned threads = 1;
  std::string scenario = "all";
  std::string mode = "both";
};

std::uint64_t ns(Clock::duration elapsed) {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count();
}
std::uint64_t mix(std::uint64_t x) {
  x += 0x9e3779b97f4a7c15ULL;
  x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
  x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
  return x ^ (x >> 31);
}
void put64(std::uint8_t* into, std::uint64_t value) {
  // Explicit guest little endian, independent of host byte order.
  for (unsigned i = 0; i < 8; ++i) into[i] = std::uint8_t(value >> (i * 8));
}
std::uint64_t get64(const std::uint8_t* from) {
  std::uint64_t value = 0;
  for (unsigned i = 0; i < 8; ++i) value |= std::uint64_t(from[i]) << (i * 8);
  return value;
}
Block initial_block(std::uint64_t node) {
  Block bytes{};
  for (unsigned word = 0; word < 4; ++word)
    put64(bytes.data() + word * 8, mix(kSeed + node * 4 + word));
  return bytes;
}
Block written_block(std::uint64_t iteration) {
  auto bytes = initial_block(12345);
  put64(bytes.data(), iteration);
  return bytes;
}
void consume(const Block& bytes) {
#if defined(__GNUC__) || defined(__clang__)
  asm volatile("" : : "m"(bytes) : "memory");
#else
  std::atomic_signal_fence(std::memory_order_seq_cst);
#endif
}
void require(bool ok, const char* message) {
  if (!ok) throw std::runtime_error(message);
}

void read32(const Fabric& ram, std::uint64_t address, Block& out,
            std::size_t granule, bool parallel = false) {
  for (std::size_t at = 0; at < out.size(); at += granule) {
    if (parallel) ram.read_parallel_ram_block(address + at, out.data() + at, granule);
    else ram.read_block(address + at, out.data() + at, granule);
  }
}
void write32(Fabric& ram, std::uint64_t address, const Block& in, std::size_t granule) {
  for (std::size_t at = 0; at < in.size(); at += granule)
    ram.write_block(address + at, in.data() + at, granule);
}

std::uint64_t rss_bytes() {
#if defined(__linux__)
  std::ifstream in("/proc/self/statm");
  std::uint64_t total = 0, resident = 0;
  if (in >> total >> resident) return resident * std::uint64_t(sysconf(_SC_PAGESIZE));
#endif
  return 0;
}
std::uint64_t peak_rss_bytes() {
#if defined(__unix__) || defined(__APPLE__)
  rusage usage{};
  if (getrusage(RUSAGE_SELF, &usage) == 0) {
#if defined(__APPLE__)
    return std::uint64_t(usage.ru_maxrss);
#else
    return std::uint64_t(usage.ru_maxrss) * 1024;
#endif
  }
#endif
  return 0;
}
std::string json_string(const std::string& input) {
  std::ostringstream out;
  out << '"';
  for (const unsigned char c : input) {
    if (c == '"' || c == '\\') out << '\\' << c;
    else if (c < 32) out << "\\u" << std::hex << std::setw(4) << std::setfill('0') << unsigned(c);
    else out << c;
  }
  out << '"';
  return out.str();
}
std::string hex64(std::uint64_t value) {
  std::ostringstream out;
  out << "0x" << std::hex << std::setw(16) << std::setfill('0') << value;
  return out.str();
}

struct Fixture {
  std::uint64_t host_rss_before = rss_bytes();
  Fabric ram{kLogicalBytes, kPayloadBudget};
  std::size_t working_set_bytes = kDenseBytes;
  std::size_t compact_offset = 17;
  std::uint64_t payload_before = 0, metadata_before = 0;
  explicit Fixture(bool compact = false, bool seeded = false, std::size_t offset = 17)
      : compact_offset(offset) {
    if (seeded) ram.configure_seeded_field(kSeed, kLogicalBytes, true);
    else ram.configure_qram_packed();
    if (compact) {
      working_set_bytes = kCompactPages * Fabric::kPageSize;
      const auto input = written_block(UINT64_MAX);
      for (std::size_t page = 0; page < kCompactPages; ++page)
        ram.write_block(kBase + page * Fabric::kPageSize + compact_offset, input.data(), input.size());
    } else {
      // Dense fixture must remain dense even in the seeded-field scenario.
      auto pins = ram.pin_writes();
      ram.prepare_write(kBase, kDenseBytes);
      std::array<std::uint8_t, Fabric::kPageSize> page{};
      for (std::size_t offset = 0; offset < kDenseBytes; offset += page.size()) {
        for (std::size_t at = 0; at < page.size(); at += 32) {
          const auto bytes = initial_block((offset + at) / 32);
          std::copy(bytes.begin(), bytes.end(), page.begin() + at);
        }
        ram.write_block(kBase + offset, page.data(), page.size());
      }
    }
    require(ram.size() == kLogicalBytes && !ram.has_page_backing(), "fixture lost no-spill 64 GiB contract");
    payload_before = ram.allocated_bytes();
    metadata_before = ram.metadata_bytes();
  }
};

struct Result {
  std::string scenario, mode, operation, instrumentation = "none";
  unsigned threads = 1;
  std::size_t granule = 32;
  std::uint64_t operations = 0, bytes_per_operation = 32, elapsed_ns = 0, checksum = 0;
  std::uint64_t lock_acquisitions = 0, contended_acquisitions = 0, lock_acquire_ns = 0;
  std::uint64_t blocked_wait_ns = 0;
  std::uint64_t clock_pair_p50_ns = 0;
  std::vector<std::uint64_t> latency, acquires;
};

std::uint64_t percentile(std::vector<std::uint64_t> values, unsigned percent) {
  if (values.empty()) return 0;
  const auto at = (values.size() - 1) * percent / 100;
  std::nth_element(values.begin(), values.begin() + at, values.end());
  return values[at];
}
std::uint64_t calibrate_clock() {
  std::vector<std::uint64_t> costs;
  costs.reserve(4096);
  for (unsigned i = 0; i < 4096; ++i) {
    const auto started = Clock::now();
    costs.push_back(ns(Clock::now() - started));
  }
  return percentile(std::move(costs), 50);
}

void emit(const Fixture& fixture, const Result& result) {
  const auto m = fixture.ram.metrics();
  require(!fixture.ram.has_page_backing() && !m.spilled_pages && !m.backing_reads && !m.backing_writes,
          "experiment unexpectedly used page backing");
  require(m.logical_bytes == kLogicalBytes, "experiment changed logical RAM capacity");
  const auto transferred = result.operations * result.bytes_per_operation;
  const auto rate = result.elapsed_ns ? double(transferred) * 1e9 / double(result.elapsed_ns) : 0.0;
  std::cout << std::setprecision(12)
    << "{\"schema\":\"reverse-ram-bus-bench-v1\",\"scenario\":" << json_string(result.scenario)
    << ",\"comparison\":" << json_string(result.mode)
    << ",\"operation\":" << json_string(result.operation)
    << ",\"transport_bits\":" << Fabric::kRamBusBits
    << ",\"api_granule_bytes\":" << result.granule
    << ",\"logical_operand_bytes\":32,\"threads\":" << result.threads
    << ",\"operations\":" << result.operations
    << ",\"bytes_per_operation\":" << result.bytes_per_operation
    << ",\"transferred_bytes\":" << transferred
    << ",\"elapsed_ns\":" << result.elapsed_ns
    << ",\"ns_per_operation\":" << (result.operations ? double(result.elapsed_ns) / double(result.operations) : 0.0)
    << ",\"effective_bytes_per_second\":" << rate
    << ",\"effective_MiB_per_second\":" << rate / (1024.0 * 1024.0)
    << ",\"latency_samples\":" << result.latency.size()
    << ",\"latency_p50_ns\":" << percentile(result.latency, 50)
    << ",\"latency_p95_ns\":" << percentile(result.latency, 95)
    << ",\"latency_p99_ns\":" << percentile(result.latency, 99)
    << ",\"clock_pair_p50_ns\":" << result.clock_pair_p50_ns
    << ",\"lock_acquisitions\":" << result.lock_acquisitions
    << ",\"contended_acquisitions\":" << result.contended_acquisitions
    << ",\"contended_fraction\":" << (result.lock_acquisitions ? double(result.contended_acquisitions) / double(result.lock_acquisitions) : 0.0)
    << ",\"lock_acquire_total_ns\":" << result.lock_acquire_ns
    << ",\"lock_acquire_mean_ns\":" << (result.lock_acquisitions ? double(result.lock_acquire_ns) / double(result.lock_acquisitions) : 0.0)
    << ",\"lock_acquire_samples\":" << result.acquires.size()
    << ",\"lock_acquire_p50_ns\":" << percentile(result.acquires, 50)
    << ",\"lock_acquire_p95_ns\":" << percentile(result.acquires, 95)
    << ",\"lock_acquire_p99_ns\":" << percentile(result.acquires, 99)
    << ",\"blocked_wait_total_ns\":" << result.blocked_wait_ns
    << ",\"blocked_wait_mean_contended_ns\":" << (result.contended_acquisitions ? double(result.blocked_wait_ns) / double(result.contended_acquisitions) : 0.0)
    << ",\"instrumentation\":" << json_string(result.instrumentation)
    << ",\"backend\":" << json_string(fixture.ram.backend_name())
    << ",\"logical_bytes\":" << m.logical_bytes
    << ",\"working_set_address_bytes\":" << fixture.working_set_bytes
    << ",\"resident_payload_bytes\":" << m.allocated_bytes
    << ",\"metadata_bytes\":" << m.metadata_bytes
    << ",\"payload_before_work_bytes\":" << fixture.payload_before
    << ",\"metadata_before_work_bytes\":" << fixture.metadata_before
    << ",\"budget_bytes\":" << m.budget_bytes
    << ",\"dense_pages\":" << m.allocated_pages
    << ",\"rule_pages\":" << m.pattern_pages
    << ",\"rule_delta_pages\":" << m.pattern_delta_pages
    << ",\"has_page_backing\":false,\"spilled_pages\":" << m.spilled_pages
    << ",\"backing_reads\":" << m.backing_reads << ",\"backing_writes\":" << m.backing_writes
    << ",\"rss_before_fixture_bytes\":" << fixture.host_rss_before
    << ",\"rss_current_bytes\":" << rss_bytes()
    << ",\"process_peak_rss_bytes\":" << peak_rss_bytes()
    << ",\"rss_scope\":\"whole-process-including-fixture-and-measurement;peak-cumulative\""
    << ",\"seed\":" << json_string(hex64(kSeed))
    << ",\"checksum\":" << json_string(hex64(result.checksum))
    << ",\"verified\":true}\n" << std::flush;
}

void single(const Options& options, const std::string& scenario, const std::string& mode) {
  const bool compact = scenario == "compact_write" || scenario == "compact_read";
  const bool compact_read = scenario == "compact_read";
  const bool seeded = scenario == "seeded_read";
  const bool write = scenario == "dense_write" || scenario == "compact_write";
  const bool roundtrip = scenario == "dense_roundtrip";
  const bool random = scenario == "random_read";
  Fixture fixture(compact, seeded, compact_read ? 0 : 17);
  Result result;
  result.scenario = scenario;
  result.mode = mode;
  result.operation = roundtrip ? "write32+read32" : write ? "write32" : "read32";
  result.granule = mode == "same_api" ? 32 : Fabric::kRamBusBytes;
  result.operations = options.iterations;
  result.bytes_per_operation = roundtrip ? 64 : 32;
  Block output{};
  auto input = written_block(0);
  std::uint64_t checksum = 0, random_state = 0x12345;
  const auto nodes = compact ? kCompactPages : kNodes;
  // Read-only warm-up; fixture generation and write validation are not timed.
  for (unsigned i = 0; i < 4096; ++i) {
    const auto node = i % nodes;
    read32(fixture.ram, kBase + (compact ? node * Fabric::kPageSize + fixture.compact_offset : node * 32), output, result.granule);
    consume(output);
  }
  const auto started = Clock::now();
  for (std::size_t i = 0; i < options.iterations; ++i) {
    random_state = random_state * 1664525ULL + 1013904223ULL;
    const auto node = random ? random_state & (nodes - 1) : i % nodes;
    const auto address = kBase + (compact ? node * Fabric::kPageSize + fixture.compact_offset : node * 32);
    if (write || roundtrip) {
      put64(input.data(), i);
      write32(fixture.ram, address, input, result.granule);
    }
    if (!write || roundtrip) {
      read32(fixture.ram, address, output, result.granule);
      consume(output);
      checksum += get64(output.data());
    }
  }
  result.elapsed_ns = ns(Clock::now() - started);
  if (write || roundtrip) {
    std::uint64_t final_checksum = 0;
    for (std::size_t node = 0; node < std::min(nodes, options.iterations); ++node) {
      const auto last = node + ((options.iterations - 1 - node) / nodes) * nodes;
      const auto address = kBase + (compact ? node * Fabric::kPageSize + fixture.compact_offset : node * 32);
      read32(fixture.ram, address, output, 32);
      require(output == written_block(last), "written QRAM operand differs from independent oracle");
      final_checksum += get64(output.data());
    }
    if (roundtrip) {
      std::uint64_t expected = 0;
      for (std::size_t i = 0; i < options.iterations; ++i) expected += i;
      require(checksum == expected, "roundtrip checksum mismatch");
    } else checksum = final_checksum;
    if (compact) require(fixture.ram.allocated_pages() == 0, "compact writes materialized dense pages");
  } else {
    std::uint64_t expected = 0;
    random_state = 0x12345;
    for (std::size_t i = 0; i < options.iterations; ++i) {
      random_state = random_state * 1664525ULL + 1013904223ULL;
      const auto node = random ? random_state & (nodes - 1) : i % nodes;
      expected += compact_read ? UINT64_MAX : mix(kSeed + node * 4);
    }
    require(checksum == expected, "read checksum mismatch");
    for (std::size_t node : {std::size_t{0}, nodes / 2, nodes - 1}) {
      read32(fixture.ram, kBase + (compact ? node * Fabric::kPageSize + fixture.compact_offset : node * 32), output, 32);
      require(output == (compact_read ? written_block(UINT64_MAX) : initial_block(node)), "full read operand mismatch");
    }
  }
  result.checksum = checksum;
  emit(fixture, result);
}

void latency(const Options& options, const std::string& mode) {
  Fixture fixture;
  std::vector<std::uint64_t> order(kNodes);
  std::iota(order.begin(), order.end(), 0);
  auto random_state = kSeed;
  for (std::size_t remaining = order.size(); remaining > 1; --remaining) {
    random_state = mix(random_state);
    std::swap(order[remaining - 1], order[random_state % remaining]);
  }
  Block input{}, output{};
  for (std::size_t i = 0; i < order.size(); ++i) {
    input = initial_block(order[i]);
    put64(input.data(), kBase + order[(i + 1) % order.size()] * 32);
    fixture.ram.write_block(kBase + order[i] * 32, input.data(), input.size());
  }
  Result result;
  result.scenario = "latency";
  result.mode = mode;
  result.operation = "dependent-pointer-chase-read32";
  result.instrumentation = "two-steady-clock-reads-per-operation;raw-percentiles-not-clock-subtracted";
  result.granule = mode == "same_api" ? 32 : Fabric::kRamBusBytes;
  result.operations = options.iterations;
  result.clock_pair_p50_ns = calibrate_clock();
  result.latency.reserve(options.iterations);
  auto address = kBase + order[0] * 32;
  std::uint64_t checksum = 0;
  for (std::size_t i = 0; i < order.size(); ++i) {
    read32(fixture.ram, address, output, result.granule);
    address = get64(output.data());
    consume(output);
  }
  const auto started = Clock::now();
  for (std::size_t i = 0; i < options.iterations; ++i) {
    const auto operation_started = Clock::now();
    read32(fixture.ram, address, output, result.granule);
    address = get64(output.data());
    consume(output);
    result.latency.push_back(ns(Clock::now() - operation_started));
    checksum += address;
  }
  result.elapsed_ns = ns(Clock::now() - started);
  std::uint64_t expected = 0;
  for (std::size_t i = 0; i < options.iterations; ++i)
    expected += kBase + order[(i + 1) % order.size()] * 32;
  require(checksum == expected, "dependent pointer-chase checksum mismatch");
  result.checksum = checksum;
  emit(fixture, result);
}

struct alignas(64) ThreadResult {
  std::uint64_t checksum = 0, contended = 0, acquire_ns = 0, blocked_wait_ns = 0;
  Clock::time_point ended{};
  std::vector<std::uint64_t> latency, acquires;
  std::exception_ptr failure;
};

void concurrent(const Options& options, const std::string& scenario, const std::string& mode) {
  const bool contended = scenario == "contended";
  Fixture fixture;
  Result result;
  result.scenario = scenario;
  result.mode = mode;
  result.operation = contended ? "owner-serialized-read32+increment64+write32" : "stable-parallel-read32";
  result.instrumentation = contended ? "try-lock+three-steady-clock-reads-if-immediate-four-if-contended;one-owner-lock-per32B-RMW;blocked-wait-measured-only-after-failed-try-lock" : "none";
  result.threads = options.threads;
  result.granule = mode == "same_api" ? 32 : Fabric::kRamBusBytes;
  result.operations = options.iterations * options.threads;
  result.bytes_per_operation = contended ? 64 : 32;
  if (contended) {
    const auto zero_counter = written_block(0);
    fixture.ram.write_block(kBase, zero_counter.data(), zero_counter.size());
    result.clock_pair_p50_ns = calibrate_clock();
  }
  std::mutex owner;
  std::atomic<unsigned> ready{0};
  std::atomic<bool> go{false};
  std::vector<ThreadResult> stats(options.threads);
  std::vector<std::thread> workers;
  workers.reserve(options.threads);
  const auto sample_stride = std::max<std::size_t>(1, (options.iterations + 4095) / 4096);
  for (unsigned id = 0; id < options.threads; ++id) {
    workers.emplace_back([&, id] {
      auto& state = stats[id];
      try {
        if (contended) {
          state.latency.reserve((options.iterations + sample_stride - 1) / sample_stride);
          state.acquires.reserve((options.iterations + sample_stride - 1) / sample_stride);
        }
        Block output{};
        ready.fetch_add(1, std::memory_order_release);
        while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
        for (std::size_t i = 0; i < options.iterations; ++i) {
          if (contended) {
            const auto before_lock = Clock::now();
            std::unique_lock<std::mutex> lock(owner, std::defer_lock);
            const bool blocked = !lock.try_lock();
            Clock::time_point before_blocking{};
            if (blocked) {
              ++state.contended;
              before_blocking = Clock::now();
              lock.lock();
            }
            const auto after_lock = Clock::now();
            read32(fixture.ram, kBase, output, result.granule);
            const auto value = get64(output.data()) + 1;
            put64(output.data(), value);
            write32(fixture.ram, kBase, output, result.granule);
            consume(output);
            state.checksum += value;
            lock.unlock();
            const auto ended = Clock::now();
            // Acquisition includes try_lock and clock overhead. The separate
            // blocking duration is zero for an immediate acquisition; after a
            // failed try_lock it covers lock() through the acquired timestamp.
            const auto acquisition = ns(after_lock - before_lock);
            state.acquire_ns += acquisition;
            if (blocked) state.blocked_wait_ns += ns(after_lock - before_blocking);
            if (i % sample_stride == 0) {
              state.acquires.push_back(acquisition);
              state.latency.push_back(ns(ended - before_lock));
            }
          } else {
            const auto node = (i * 33 + id * 257) & (kNodes - 1);
            read32(fixture.ram, kBase + node * 32, output, result.granule, true);
            consume(output);
            state.checksum += get64(output.data());
          }
        }
        state.ended = Clock::now();
      } catch (...) {
        state.failure = std::current_exception();
        // All allocation happens before ready; a failed thread still releases
        // the start barrier, so a resource failure cannot hang the benchmark.
        if (!go.load(std::memory_order_relaxed)) ready.fetch_add(1, std::memory_order_release);
        state.ended = Clock::now();
      }
    });
  }
  while (ready.load(std::memory_order_acquire) < options.threads) std::this_thread::yield();
  const auto started = Clock::now();
  go.store(true, std::memory_order_release);
  for (auto& thread : workers) thread.join();
  auto ended = started;
  for (const auto& state : stats) {
    if (state.failure) std::rethrow_exception(state.failure);
    ended = std::max(ended, state.ended);
    result.checksum += state.checksum;
    result.contended_acquisitions += state.contended;
    result.lock_acquire_ns += state.acquire_ns;
    result.blocked_wait_ns += state.blocked_wait_ns;
    result.latency.insert(result.latency.end(), state.latency.begin(), state.latency.end());
    result.acquires.insert(result.acquires.end(), state.acquires.begin(), state.acquires.end());
  }
  result.elapsed_ns = ns(ended - started);
  if (contended) {
    Block output{};
    read32(fixture.ram, kBase, output, 32);
    require(output == written_block(result.operations), "serialized writers lost updates or damaged neighboring bytes");
    std::uint64_t expected = 0;
    for (std::uint64_t i = 1; i <= result.operations; ++i) expected += i;
    require(result.checksum == expected, "serialized RMW checksum mismatch");
    result.lock_acquisitions = result.operations;
  } else {
    std::uint64_t expected = 0;
    for (unsigned id = 0; id < options.threads; ++id)
      for (std::size_t i = 0; i < options.iterations; ++i)
        expected += mix(kSeed + ((i * 33 + id * 257) & (kNodes - 1)) * 4);
    require(result.checksum == expected, "parallel stable-read checksum mismatch");
  }
  emit(fixture, result);
}

Options parse(int argc, char** argv) {
  Options options;
  for (int i = 1; i < argc; ++i) {
    const std::string key = argv[i];
    if (key == "--help") {
      std::cout << "ram_bus_bench [--iterations N] [--threads N] [--mode same_api|api_granularity|both]\n"
        "  [--scenario all|dense_read|dense_write|dense_roundtrip|random_read|latency|compact_read|compact_write|seeded_read|parallel_read|contended]\n"
        "N is per-thread work for parallel scenarios. JSONL output; separate processes isolate peak RSS.\n";
      std::exit(0);
    }
    if (i + 1 == argc) throw std::invalid_argument("missing option value");
    const std::string value = argv[++i];
    if (key == "--iterations") options.iterations = std::stoull(value);
    else if (key == "--threads") options.threads = std::stoul(value);
    else if (key == "--scenario") options.scenario = value;
    else if (key == "--mode") options.mode = value;
    else throw std::invalid_argument("unknown option: " + key);
  }
  if (!options.iterations || options.iterations > 100000000 || !options.threads || options.threads > 64)
    throw std::invalid_argument("iterations must be 1..100000000 and threads 1..64");
  if (options.mode != "same_api" && options.mode != "api_granularity" && options.mode != "both")
    throw std::invalid_argument("invalid comparison mode");
  return options;
}
}  // namespace

int main(int argc, char** argv) {
  try {
    const auto options = parse(argc, argv);
    const std::vector<std::string> scenarios = {"dense_read", "dense_write", "dense_roundtrip", "random_read",
      "latency", "compact_read", "compact_write", "seeded_read", "parallel_read", "contended"};
    require(options.scenario == "all" || std::find(scenarios.begin(), scenarios.end(), options.scenario) != scenarios.end(),
            "invalid scenario");
    const std::vector<std::string> modes = options.mode == "both"
      ? std::vector<std::string>{"same_api", "api_granularity"} : std::vector<std::string>{options.mode};
    for (const auto& mode : modes) for (const auto& scenario : scenarios) {
      if (options.scenario != "all" && scenario != options.scenario) continue;
      if (scenario == "latency") latency(options, mode);
      else if (scenario == "parallel_read" || scenario == "contended") concurrent(options, scenario, mode);
      else single(options, scenario, mode);
    }
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "RAM_BUS_BENCH_FAILED: " << error.what() << '\n';
    return 1;
  }
}
