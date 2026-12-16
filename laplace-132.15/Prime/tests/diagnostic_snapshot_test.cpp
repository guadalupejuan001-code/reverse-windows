#include "diagnostic_snapshot.hpp"

#include <atomic>
#include <future>
#include <iomanip>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <thread>

using reverse_windows::DiagnosticCaptureStream;
using reverse_windows::DiagnosticSnapshot;

static unsigned checks = 0;
static void require(bool condition, const char* message) {
  ++checks;
  if (!condition) throw std::runtime_error(message);
}

static void fixture(std::ostream& out) {
  out << "{\"u64\":" << std::numeric_limits<std::uint64_t>::max()
      << ",\"i64\":" << std::numeric_limits<std::int64_t>::min()
      << ",\"zero\":" << 0 << ",\"negative\":" << -1
      << ",\"bool\":" << std::boolalpha << true << std::noboolalpha
      << ",\"hex\":\"" << std::hex << std::uppercase << std::setw(16)
      << std::setfill('0') << std::uint64_t(0xfffff8021af3e8fcULL)
      << "\",\"cr3\":\"" << std::setw(16) << std::uint64_t(0x1ad000)
      << std::dec << std::nouppercase << std::setfill(' ')
      << "\",\"double\":" << std::setprecision(17) << 1.0 / 7.0
      << ",\"long_double\":" << std::setprecision(21) << 1.0L / 3.0L
      << ",\"scientific\":" << std::scientific << 1.25e-30
      << std::defaultfloat << ",\"text\":\"UTF-8: Éter \\\"\",\"values\":[";
  for (std::uint64_t i = 0; i != 1000; ++i) {
    if (i) out << ',';
    out << (i * 0xfedcba987654321ULL);
  }
  out << "]}";
}

class BlockingBuffer final : public std::stringbuf {
 public:
  BlockingBuffer(std::promise<void>& started, std::shared_future<void> release)
      : started_(started), release_(std::move(release)) {}
 protected:
  std::streamsize xsputn(const char* data, std::streamsize size) override {
    if (!blocked_) {
      blocked_ = true;
      started_.set_value();
      release_.wait();
    }
    return std::stringbuf::xsputn(data, size);
  }
 private:
  std::promise<void>& started_;
  std::shared_future<void> release_;
  bool blocked_ = false;
};

int main() {
  try {
    DiagnosticCaptureStream empty;
    require(empty.take().serialize().empty(), "empty recording");
    std::ostringstream direct;
    fixture(direct);
    DiagnosticCaptureStream recording;
    fixture(recording);
    auto snapshot = recording.take();
    require(snapshot.scalar_count() == 1010, "numbers are retained as typed scalars");
    require(snapshot.serialize() == direct.str(), "byte-identical ostream rendering");
    require(snapshot.text_bytes() < direct.str().size(), "numbers not serialized at capture");

    DiagnosticSnapshot owned;
    {
      DiagnosticCaptureStream stream;
      std::string temporary = "mutable source";
      std::uint64_t value = 0xffffffffffffffffULL;
      stream << temporary << ':' << value;
      temporary.assign("changed");
      value = 0;
      owned = stream.take();
    }
    require(owned.serialize() == "mutable source:18446744073709551615", "no borrowed operands");

    std::promise<void> entered, release;
    auto started = entered.get_future();
    auto gate = release.get_future().share();
    auto serializer = std::async(std::launch::async, [&] {
      BlockingBuffer slow(entered, gate);
      std::ostream out(&slow);
      snapshot.write_json(out);
      return slow.str();
    });
    started.wait();
    // A blocked JSON consumer has no ownership of the VM or its capture stream.
    // Produce a new snapshot while serialization is deliberately suspended.
    DiagnosticCaptureStream next;
    next << "{\"steps\":" << 123456789ULL << '}';
    require(next.take().serialize() == "{\"steps\":123456789}", "capture independent of slow serializer");
    release.set_value();
    require(serializer.get() == direct.str(), "slow serializer preserved payload");

    auto first = std::async(std::launch::async, [&] { return snapshot.serialize(); });
    auto second = std::async(std::launch::async, [&] { return snapshot.serialize(); });
    require(first.get() == second.get(), "immutable snapshot concurrent replay");
    std::cout << "PASS diagnostic_snapshot " << checks << " checks; "
              << snapshot.scalar_count() << " typed scalars; " << snapshot.storage_bytes()
              << " storage bytes\n";
  } catch (const std::exception& error) {
    std::cerr << "FAIL: " << error.what() << '\n';
    return 1;
  }
}
