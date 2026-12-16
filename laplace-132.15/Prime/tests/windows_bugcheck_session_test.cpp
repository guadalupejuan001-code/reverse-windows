#include "android_boot_session.hpp"
#include <filesystem>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <unistd.h>

using Session = reverse_windows::AndroidBootSession;
unsigned checks = 0;
void require(bool ok, const std::string& why) {
  ++checks;
  if (!ok) throw std::runtime_error(why);
}

struct Directory {
  std::filesystem::path path;
  Directory() {
    auto value = (std::filesystem::temp_directory_path() / "bugcheck-session-XXXXXX").string();
    require(::mkdtemp(value.data()) != nullptr, "mkdtemp");
    path = value;
  }
  ~Directory() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
};
struct Descriptor {
  int value;
  explicit Descriptor(const std::filesystem::path& path) : value(::open(path.c_str(), O_RDONLY | O_CLOEXEC)) {
    require(value >= 0, "fixture open");
  }
  ~Descriptor() { if (value >= 0) ::close(value); }
};

void run(const std::filesystem::path& fixtures, const std::filesystem::path& reports,
         const char* name, std::uint64_t base, std::uint64_t code, bool verified, bool seeded) {
  Directory directory;
  const auto iso = fixtures / (std::string(name) + ".iso");
  Descriptor fd(iso);
  auto profile = Session::ram_profile(768ULL << 20, 256ULL << 20, false, true);
  profile.ram_rule_mode = seeded ? Session::RamRuleMode::Seeded : Session::RamRuleMode::Packed;
  profile.ram_seed = 0xfedcba9876543210ULL;
  Session session(directory.path / "system.rqvd", 1, Session::BootSource::UefiUsbInstaller,
                  fd.value, std::filesystem::file_size(iso), profile);
  bool exited = false;
  session.set_boot_trace([&](const reverse_windows::PrimeUefiTraceEvent& event) {
    if (event.service == 26 && event.status == 0) exited = true;
  }, {});
  auto state = Session::Step::Running;
  for (unsigned n=0; n<128 && state == Session::Step::Running; ++n) state=session.step(8192);
  require(state == Session::Step::Halted && exited, "EFI must exit services and halt after configuring paging: " + session.diagnostic(false));
  const auto steps = session.session_steps();
  const auto capture = session.windows_bugcheck_capture();
  require(capture.identity_verified == verified && capture.read_success == verified, "unexpected PE/RSDS decision: " + capture.error);
  require(capture.inspected_processors == 1 && !capture.processor_scan_truncated, "one started BSP must suffice");
  require(capture.processor_id == 0 && capture.session_steps == steps, "snapshot processor/step identity");
  require(!capture.halt_observed, "fixture is outside the Windows halt routine");
  const auto fresh = session.windows_bugcheck_capture(true);
  const auto cached = session.windows_bugcheck_capture();
  require(!fresh.from_cache && cached.from_cache, "forced capture and cache source must be distinguished");
  require(fresh.session_steps == cached.session_steps && fresh.captured_monotonic_ns == cached.captured_monotonic_ns &&
          fresh.bugcheck_raw == cached.bugcheck_raw && fresh.shutdown_raw == cached.shutdown_raw,
          "cache must retain original capture timestamp, steps and bytes");
  if (verified) {
    require(capture.kernel_base == base && capture.paging.cr3 == 0x1008000, "session must use its current CR3 and KASLR base");
    require(capture.bugcheck_va == base + 0xc2b340 && capture.shutdown_va == base + 0xc4ae3c, "relocated addresses");
    require(capture.bugcheck_values == std::array<std::uint64_t,5>{code,0x123456789abcdef0ULL,0xfffff80447123456ULL,0,0xfedcba9876543210ULL}, "exact little-endian QWORDs");
    require(capture.shutdown_value == 0x1234abcd, "exact little-endian DWORD");
    require(capture.resolution_method == "lstar_and_verified_pe_rsds", "LSTAR session anchor");
  }
  for (bool detailed : {false, true}) {
    const auto json = session.diagnostic(detailed);
    const auto guest = session.guest_diagnostic(detailed);
    const auto snapshot = session.capture_diagnostic_snapshot(detailed);
    const auto published = snapshot.serialize();
    require(json.find("\"windows_bugcheck\":{") != std::string::npos &&
            guest.find("\"windows_bugcheck\":{") != std::string::npos, "full and compact reporters must include capture");
    require(json.find("\"windows_halt\":{") != std::string::npos &&
            guest.find("\"windows_halt\":{") != std::string::npos, "legacy fields retained");
    for (const auto* object : {"windows_bugcheck", "windows_halt", "flight_recorder", "ether_jit_totals"})
      require(published.find(std::string("\"") + object + "\":{") != std::string::npos,
              std::string("asynchronous native snapshot lost ") + object);
    require(snapshot.scalar_count() > 100 && snapshot.serialize() == published,
            "snapshot must keep typed values and replay the exact captured report");
    const auto jit_begin = json.find("\"ether_jit_totals\":{");
    const auto jit_end = json.find('}', jit_begin);
    require(jit_begin != std::string::npos && jit_end != std::string::npos,
            "missing JIT totals object");
    const auto jit = json.substr(jit_begin, jit_end - jit_begin + 1);
    require(jit.find("\"scope\":\"started_logical_processors_current_cpu_lifetimes\"") != std::string::npos &&
            jit.find("\"cache_scope\":\"configured_logical_processors\"") != std::string::npos,
            "JIT totals must identify the lifetimes for execution and cache statistics");
    require(jit.find("\"logical_processors_counted\":1,") != std::string::npos ||
            jit.find("\"logical_processors_counted\":1}") != std::string::npos,
            "JIT totals must count exactly the one started processor");
    for (const char* counter : {"lazy_flag_records", "lazy_flag_materializations", "lazy_flags_evaluated",
         "lazy_flags_overwritten", "fused_test_branches", "fused_compare_branches", "chain_dispatches",
         "chain_links", "chain_steps", "chain_guard_exits", "unsupported_block_fallbacks"})
      require(jit.find(std::string("\"") + counter + "\":") != std::string::npos,
              std::string("JIT reporter counter missing: ") + counter);
    require(session.session_steps() == steps && !session.has_ram_reclaim_backing(), "reporters must not run guest or attach backing");
    const auto stem = std::string(name) + (seeded ? "-seeded" : "-packed") + (detailed ? "-full" : "-compact");
    std::ofstream(reports / (stem + ".json")) << json << '\n';
    std::ofstream(reports / (stem + "-guest.json")) << guest << '\n';
    std::ofstream(reports / (stem + "-captured.json")) << published << '\n';
  }
}

int main(int argc, char** argv) {
  try {
    require(argc == 3, "usage: windows_bugcheck_session_test FIXTURE_DIR REPORT_DIR");
    const std::filesystem::path fixtures(argv[1]), reports(argv[2]);
    std::filesystem::create_directories(reports);
    for (bool seeded : {false,true}) {
      run(fixtures,reports,"reference",0xfffff80446400000ULL,0x139,true,seeded);
      run(fixtures,reports,"relocated",0xfffff8021ac00000ULL,0,true,seeded);
      run(fixtures,reports,"wrong_identity",0xfffff80446400000ULL,0x139,false,seeded);
    }
    std::cout << "WINDOWS_BUGCHECK_SESSION_PASS checks=" << checks
              << " actual_uefi_session=1 synthetic_guest=1 windows_booted=0 android_executed=0\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "WINDOWS_BUGCHECK_SESSION_FAIL " << error.what() << '\n';
    return 1;
  }
}
