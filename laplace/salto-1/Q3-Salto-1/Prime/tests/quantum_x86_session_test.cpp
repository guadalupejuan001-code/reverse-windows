#include "android_boot_session.hpp"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
using Session = reverse_windows::AndroidBootSession;
using Cells = std::array<std::uint8_t, 4000>;

void require(bool ok, const char* what) {
  if (!ok) throw std::runtime_error(what);
}

struct TempDisk {
  std::filesystem::path dir;
  TempDisk() {
    auto pattern = (std::filesystem::temp_directory_path() / "quantum-x86-XXXXXX").string();
    require(::mkdtemp(pattern.data()) != nullptr, "Cannot create temporary directory");
    dir = pattern;
  }
  ~TempDisk() {
    std::error_code ignored;
    std::filesystem::remove_all(dir, ignored);
  }
};

void make_disk(const std::filesystem::path& path) {
  // The character printed by the guest is the ALU result itself. Both ADC
  // and SBB depend on the preceding instruction's carry flag.
  std::array<std::uint8_t, 512> boot{
      0xfa,             // CLI
      0xb0,0xff,        // MOV AL,FF
      0x04,0x01,        // ADD AL,01 -> 00, CF=1
      0x14,0x30,        // ADC AL,30 -> 31
      0x34,0x70,        // XOR AL,70 -> 41
      0x0c,0x90,        // OR  AL,90 -> D1
      0x24,0x7f,        // AND AL,7F -> 51
      0x2c,0x52,        // SUB AL,52 -> FF, CF=1
      0x1c,0xad,        // SBB AL,AD -> 51
      0x3c,0x51,        // CMP AL,51
      0x74,0x02,        // JE success
      0x0f,0x0b,        // UD2 on mismatch
      0xb4,0x0e,        // MOV AH,0E
      0xcd,0x10,        // INT 10h, BIOS teletype
      0xf4};            // HLT
  boot[510] = 0x55;
  boot[511] = 0xaa;
  Session::create_disk(path, 1);
  reverse_windows::QssdDisk disk(path);
  require(disk.write(0, 1, boot.data()) && disk.flush(), "Cannot write boot sector");
}

std::string report(const Session& session) {
  const auto json = session.diagnostic(false);
  const auto first = json.find("\"quantum_x86\":{");
  require(first != std::string::npos, "Missing quantum_x86 diagnostic");
  const auto last = json.find('}', first);
  require(last != std::string::npos, "Incomplete quantum_x86 diagnostic");
  return json.substr(first, last - first + 1);
}

std::uint64_t count(const std::string& json, const char* name) {
  const auto key = std::string("\"") + name + "\":";
  const auto pos = json.find(key);
  require(pos != std::string::npos, name);
  return std::stoull(json.substr(pos + key.size()));
}

struct Result {
  Cells screen{};
  std::uint64_t steps, calls, peak;
};

Result run(const std::filesystem::path& path, bool enabled) {
  Session session(path, 0, Session::BootSource::Disk);
  require(report(session).find("\"enabled\":false") != std::string::npos,
          "A new session must default to the classical ALU");
  session.enable_quantum_x86(enabled);
  const auto before = report(session);
  require(before.find(enabled ? "\"enabled\":true" : "\"enabled\":false") != std::string::npos &&
              count(before, "alu_calls") == 0, "Incorrect initial mode or work before boot");
  require(session.step(64) == Session::Step::Halted && session.is_stopped(),
          "Guest failed the ALU comparison or did not halt");
  Result result{};
  result.steps = session.session_steps();
  require(session.copy_text(result.screen.data(), result.screen.size()) == result.screen.size() &&
              result.screen.front() == 'Q', "Guest did not print its computed result");
  const auto after = report(session);
  result.calls = count(after, "alu_calls");
  result.peak = count(after, "peak_qubits");
  require(count(after, "fallbacks") == 0, "Unexpected classical fallback");
  require(enabled ? (result.calls == 8 && result.peak >= 8) : (!result.calls && !result.peak),
          "Incorrect number of simulated operations or peak qubits");
  require(session.step(64) == Session::Step::Halted && session.session_steps() == result.steps &&
              report(session) == after, "Halted session credited extra work");
  return result;
}
}  // namespace

int main() try {
  TempDisk temp;
  const auto path = temp.dir / "alu.rqvd";
  make_disk(path);
  const auto on = run(path, true);
  const auto off = run(path, false);
  require(on.steps == off.steps && on.steps > 0 && on.screen == off.screen,
          "Classical and simulated sessions differ");
  std::cout << "QUANTUM_X86_SESSION_PASS guest=real16 steps=" << on.steps
            << " result=Q alu_calls=" << on.calls << " peak_qubits=" << on.peak
            << " off_calls=" << off.calls << " fallbacks=0 differences=0\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << "QUANTUM_X86_SESSION_FAIL " << error.what() << '\n';
  return 1;
}
