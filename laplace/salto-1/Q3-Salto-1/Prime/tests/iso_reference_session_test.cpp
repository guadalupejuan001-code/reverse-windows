#include "android_boot_session.hpp"
#include <filesystem>
#include <iostream>

using Session = reverse_windows::AndroidBootSession;
namespace fs = std::filesystem;

namespace {
void check(bool ok, const char* error) {
  if (!ok) throw std::runtime_error(error);
}
std::uint64_t count(const std::string& json, const char* name) {
  std::string key = std::string("\"") + name + "\":";
  const auto at = json.find(key);
  if (at == std::string::npos) throw std::runtime_error("Missing " + key);
  return std::stoull(json.substr(at + key.size()));
}
void run(const fs::path& iso, const fs::path& disk, Session::OpticalAccess access, bool modify) {
  auto profile = Session::kDefaultRamProfile;
  profile.ram_rule_mode = Session::RamRuleMode::Seeded;
  profile.ram_seed = 0x12345;
  const auto fd = ::open(iso.c_str(), O_RDONLY | O_CLOEXEC);
  check(fd >= 0, "open optical fixture");
  Session session(disk, fs::exists(disk) ? 0 : 1, Session::BootSource::Iso, fd, fs::file_size(iso), profile,
                  {}, {}, {}, {}, false, reverse_windows::PcMotherboardC06::CpuClock::Standard,
                  0, access);
  ::close(fd);
  check(session.step(7) == Session::Step::Running, "BIOS EDD fixture failed");
  const auto before = session.diagnostic(false);
  check(count(before, "iso_reference_pages") == 1, "Missing optical page after BIOS DMA");
  check(session.step(1) == Session::Step::Running, "first MOV failed");
  const auto first = session.diagnostic(false);
  if (modify) {
    int writer = ::open(iso.c_str(), O_WRONLY | O_CLOEXEC);
    check(writer >= 0, "open mutable fixture");
    const std::uint8_t replacement = 0xea;
    check(::pwrite(writer, &replacement, 1, 30 * 2048 + 17) == 1, "modify mounted file");
    ::close(writer);
    bool rejected = false;
    try {
      rejected = session.step(1) == Session::Step::Fault;
    } catch (const std::runtime_error& error) {
      rejected = std::string(error.what()).find("ISO montada") != std::string::npos;
    }
    const auto after = session.diagnostic(false);
    check(rejected && count(after, "iso_reference_cache_hits") == count(first, "iso_reference_cache_hits"),
          "Changed fd identity returned a hit");
    std::cout << "android_boot_session_fd_identity=pass\n";
    return;
  }
  check(session.step(1) == Session::Step::Running, "second MOV failed");
  const auto second = session.diagnostic(false);
  const auto delta = [&](const char* name) { return count(second, name) - count(before, name); };
  check(delta("iso_file_pread_calls") == 1 && delta("iso_reference_source_reads") == 1 &&
        delta("iso_reference_cache_misses") == 1 && delta("iso_reference_cache_hits") == 1,
        "Two guest loads in two turns did not use one pread");
  check(count(first,"iso_file_pread_calls") == count(second,"iso_file_pread_calls"), "second turn performed I/O");
  check(session.step(24) == Session::Step::Halted, "Guest source/COW compare failed");
  check(!count(session.diagnostic(false), "iso_reference_pages"), "COW mapping still optical");
  std::cout << "android_boot_session route="
            << (access == Session::OpticalAccess::Direct ? "direct" : "connectors")
            << " guest_mov_turns=2 hits=1 misses=1 source_reads=1 pread_calls=1 guest_cow=pass\n";
}
}
int main(int argc, char** argv) {
  if (argc != 3) throw std::invalid_argument("Expected synthetic.iso and temporary output directory");
  const fs::path input = argv[1], dir = argv[2];
  fs::create_directories(dir);
  const auto test_iso = dir / "mutable-fixture.iso";
  fs::copy_file(input, test_iso, fs::copy_options::overwrite_existing);
  run(input, dir / "direct.rqvd", Session::OpticalAccess::Direct, false);
  run(input, dir / "connectors.rqvd", Session::OpticalAccess::EtherConnectors, false);
  run(test_iso, dir / "identity.rqvd", Session::OpticalAccess::Direct, true);
}
