// Arranca una ISO de Linux en la placa completa de Prime (UEFI, APIC, HPET,
// PCI), con COM1 encendido sin tocar el medio, y vuelca todo lo que el
// invitado escribe por el puerto serie. Uso:
//   reverse_windows_linux_boot_probe ISO DIRECTORIO_NUEVO SEGUNDOS [ESPERADO] [ENTRADA] [RESPUESTA]
// Sale con 0 cuando aparece ESPERADO en la salida serie. Si se da ENTRADA ('|'
// es Enter), la escribe en COM1 cuando ESPERADO aparece; con RESPUESTA, sale
// con 0 cuando esa cadena aparece después, y sin ella sigue hasta el tiempo.
#include "../src/android_boot_session.hpp"
#include "native_oracle.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <cstdlib>

#include <array>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

using reverse_windows::AndroidBootSession;

namespace {
// US layout, scan code set 1, for PROBE_PS2 ('|' is Enter).
std::vector<std::pair<unsigned, bool>> ps2_events(const char* text) {
  std::vector<std::pair<unsigned, bool>> out;
  if (!text) return out;
  static const std::string rows[] = {"1234567890-=", "qwertyuiop[]", "asdfghjkl;'`", "\\zxcvbnm,./"};
  static const std::string shifted[] = {"!@#$%^&*()_+", "QWERTYUIOP{}", "ASDFGHJKL:\"~", "|ZXCVBNM<>?"};
  static const unsigned first[] = {0x02, 0x10, 0x1e, 0x2b};
  for (const char* p = text; *p; ++p) {
    // á é í ó ú ñ (UTF-8): AltGr + a e i o u n, as the app sends them.
    if ((static_cast<unsigned char>(*p) == 0xc3) && p[1]) {
      static const std::string accented = "\xa1\xa9\xad\xb3\xba\xb1";
      static const unsigned keys[] = {0x1e, 0x12, 0x17, 0x18, 0x16, 0x31};
      const auto at = accented.find(p[1]);
      ++p;
      if (at == std::string::npos) continue;
      out.push_back({0xe038, true});
      out.push_back({keys[at], true});
      out.push_back({keys[at], false});
      out.push_back({0xe038, false});
      continue;
    }
    unsigned code = 0;
    bool shift = false;
    if (*p == '|') code = 0x1c;
    else if (*p == ' ') code = 0x39;
    for (int r = 0; r < 4 && !code; ++r) {
      auto at = rows[r].find(*p);
      if (at != std::string::npos) { code = first[r] + unsigned(at); break; }
      at = shifted[r].find(*p);
      if (at != std::string::npos) { code = first[r] + unsigned(at); shift = true; }
    }
    if (!code) continue;
    if (shift) out.push_back({0x2a, true});
    out.push_back({code, true});
    out.push_back({code, false});
    if (shift) out.push_back({0x2a, false});
  }
  return out;
}
}  // namespace

int main(int argc, char** argv) try {
  if (argc < 4 || argc > 7) {
    std::cerr << "Uso: reverse_windows_linux_boot_probe ISO DIRECTORIO_NUEVO SEGUNDOS [ESPERADO] [ENTRADA] [RESPUESTA]\n";
    return 2;
  }
  using Session = AndroidBootSession;
  const std::filesystem::path folder(argv[2]);
  if (!std::filesystem::create_directory(folder)) throw std::invalid_argument("El directorio debe ser nuevo.");
  // PROBE_DISK=FOLDER: start from that folder's disk (qssd.rqvd), as a second boot of the same
  // phone would. The copy keeps the original untouched.
  if (const char* disk = std::getenv("PROBE_DISK")) {
    for (const char* name : {"qssd.rqvd", "qssd.rqvd.uefi.rqvd"})
      if (std::filesystem::exists(std::filesystem::path(disk) / name))
        std::filesystem::copy_file(std::filesystem::path(disk) / name, folder / name);
    std::cerr << "[probe] disco de " << disk << "\n";
  }
  const int iso = ::open(argv[1], O_RDONLY | O_CLOEXEC);
  struct stat st {};
  if (iso < 0 || ::fstat(iso, &st) != 0) throw std::runtime_error("No se pudo abrir la ISO.");
  const unsigned seconds = unsigned(std::stoul(argv[3]));
  const std::string expected = argc >= 5 ? argv[4] : "";
  std::string input = argc >= 6 ? argv[5] : "";
  const std::string answer = argc >= 7 ? argv[6] : "";
  std::size_t answer_from = 0;
  bool answered = false;
  std::vector<std::pair<unsigned, bool>> ps2;
  std::size_t ps2_next = 0;
#if defined(REVERSE_WINDOWS_QRAM_PACKED)
  // Match TerminalNative.open. Simulated Android headroom limits resident pages only.
  const auto ram = Session::terminal_ram_profile(4096ULL << 20, 512ULL << 20, false);
#else
  const Session::RamProfile ram{Session::kDefaultRamProfile.physical_bytes, 2560ULL << 20, Session::kPrimeRamBytes,
                                Session::RamRuleMode::Packed, 0};
#endif
  // PROBE_CORES=N is an explicit diagnostic override. Default: the full Prime board.
  auto topology = Session::kPrimeCpuTopology;
  if (const char* cores = std::getenv("PROBE_CORES")) topology.cores = unsigned(std::stoul(cores));
  // PROBE_FORWARD=host:guest,...  ports the host reaches the guest on; PROBE_DROP=N loses every Nth frame.
  const auto probe_net = [](reverse_windows::UserNet::Options& net) {
    if (const char* list = std::getenv("PROBE_FORWARD")) {
      std::string text(list);
      for (std::size_t at = 0; at < text.size();) {
        const auto end = std::min(text.find(',', at), text.size());
        const auto pair = text.substr(at, end - at);
        const auto colon = pair.find(':');
        if (colon != std::string::npos)
          net.forwards.push_back({std::uint16_t(std::stoul(pair.substr(0, colon))),
                                  std::uint16_t(std::stoul(pair.substr(colon + 1)))});
        at = end + 1;
      }
    }
    if (const char* drop = std::getenv("PROBE_DROP")) net.test_drop_every = unsigned(std::stoul(drop));
  };
  // The engine as Windows gets it, one switch at a time:
  //   PROBE_LAPLACE=off|observe|act  PROBE_BRANCHES=off|prepare|live
  //   PROBE_IDENTITY=0..4            PROBE_OPTICAL=direct|ether
  //   PROBE_THREADS=off              every processor on the owner thread (no worker lanes)
  const auto env = [](const char* name, const char* fallback) {
    const char* v = std::getenv(name);
    return std::string(v && *v ? v : fallback);
  };
  using Laplace = cosmic_pc::Cpu::LaplaceCycleMode;
  using Branches = cosmic_pc::Cpu::EtherBranchMode;
  const auto laplace_name = env("PROBE_LAPLACE", "off"), branch_name = env("PROBE_BRANCHES", "off");
  const auto laplace = laplace_name == "act" ? Laplace::Act : laplace_name == "observe" ? Laplace::Observe : Laplace::Off;
  const auto branches = branch_name == "live" ? Branches::Live : branch_name == "prepare" ? Branches::Prepare : Branches::Off;
  const auto identity = reverse_windows::ProcessorIdentity::clamp(unsigned(std::stoul(env("PROBE_IDENTITY", "0"))));
  const auto optical = env("PROBE_OPTICAL", "direct") == "ether" ? Session::OpticalAccess::EtherConnectors
                                                                  : Session::OpticalAccess::Direct;
  std::cerr << "[probe] motor: laplace=" << laplace_name << " ramas=" << branch_name << " identidad=" << identity
            << " optico=" << env("PROBE_OPTICAL", "direct") << "\n";
  Session session(folder / "qssd.rqvd", 0, Session::BootSource::UefiUsbInstaller, iso, std::uint64_t(st.st_size), ram,
                  {}, folder / "vram.rqvd", {}, topology, true, Session::kPrimeCpuClock,
                  // An existing disk (PROBE_DISK) is opened, not created, as in the app.
                  std::filesystem::exists(folder / "qssd.rqvd") ? 0 : Session::kPrimeQssdBytes, optical, false, {},
                  env("PROBE_THREADS", "on") != "off",
                  reverse_windows::PcMotherboardC06::RtcClock::Standard, branches, laplace, identity);
  // As in the app: the stream service answers under the control bus, with or without workers.
  if (env("PROBE_STREAM","on")=="on") session.enable_laplace_stream();
  session.enable_com1();
  session.enable_open_bus();
  session.declare_sse41();
  session.enable_pc_details();
  // PROBE_MEMCHAIN=on|off: whether memory blocks link into native chains.
  if (const auto chains = env("PROBE_MEMCHAIN", ""); !chains.empty()) {
    cosmic_pc::Cpu::set_ether_memory_chains(chains == "on");
    std::cerr << "[probe] cadenas de memoria de Eter: " << chains << "\n";
  }
  // PROBE_KNOWNDECLINE=on|off: whether a block Éter declined skips the dispatch.
  if (const auto known = env("PROBE_KNOWNDECLINE", ""); !known.empty()) {
    cosmic_pc::Cpu::set_ether_known_declines(known == "on");
    std::cerr << "[probe] atajo de rechazos conocidos: " << known << "\n";
  }
  // PROBE_DIRECTOR=off|on|amplio: the Laplace director (on: lone instructions Éter reads run
  // inside the dispatch; amplio: also forms it cannot read, except I/O and system ones).
  if (const auto director = env("PROBE_DIRECTOR", ""); !director.empty()) {
    cosmic_pc::Cpu::set_laplace_director_level(director == "amplio" ? 2U : director == "on" ? 1U : 0U);
    std::cerr << "[probe] director de Laplace: " << director << " (nivel "
              << cosmic_pc::Cpu::laplace_director_level() << ")\n";
  }
  // PROBE_CHAIN=N: steps one translated dispatch may retire (default 64).
  if (const auto chain = env("PROBE_CHAIN", ""); !chain.empty()) {
    cosmic_pc::Cpu::set_ether_chain_steps(unsigned(std::stoul(chain)));
    std::cerr << "[probe] cadena de Eter: " << cosmic_pc::Cpu::ether_chain_steps() << " pasos\n";
  }
  // PROBE_NOBATCH=MASK: batch operators to skip (PcMachine::BatchOff bits; 0xffff all).
  if (const auto mask = env("PROBE_NOBATCH", ""); !mask.empty()) {
    cosmic_pc::PcMachine::set_disabled_batches(unsigned(std::stoul(mask, nullptr, 0)));
    std::cerr << "[probe] operadores por lotes apagados: 0x" << std::hex
              << cosmic_pc::PcMachine::disabled_batches() << std::dec << "\n";
  }
  if (env("PROBE_ETHER", "on") == "off") {  // PROBE_ETHER=off: no translated ARM64 blocks
    session.disable_ether_blocks();
    std::cerr << "[probe] sin bloques ARM64 de Eter\n";
  }
  if (const char* options = std::getenv("PROBE_CMDLINE")) session.set_boot_options(options);
  if (const char* dns = std::getenv("PROBE_DNS")) {  // IP[:PORT] of a local test resolver
    reverse_windows::UserNet::Options net;
    const std::string spec(dns);
    const auto colon = spec.find(':');
    net.dns = {ntohl(inet_addr(spec.substr(0, colon).c_str()))};
    if (colon != std::string::npos) net.dns_port = std::uint16_t(std::stoul(spec.substr(colon + 1)));
    probe_net(net);
    session.enable_network(net);
  } else {
    reverse_windows::UserNet::Options net;
    probe_net(net);
    session.enable_network(net);
  }
  if (const char* size = std::getenv("PROBE_SIZE")) {  // "columns rows" of the host terminal
    unsigned columns = 0, rows = 0;
    if (std::sscanf(size, "%u %u", &columns, &rows) == 2) session.set_terminal_size(columns, rows);
  }
#if defined(__x86_64__) && defined(__linux__) && !defined(__ANDROID__)
  // PROBE_ORACLE=oracle_child: ring-3 instructions also run on this processor (native_oracle.hpp).
  std::unique_ptr<probe_oracle::Checker> oracle;
  if (const char* child = std::getenv("PROBE_ORACLE")) {
    const auto per_rip = unsigned(std::stoul(env("PROBE_ORACLE_PER_RIP", "3")));
    auto& cpu = session.diagnostic_boot_cpu();
    oracle = std::make_unique<probe_oracle::Checker>(cpu, child, (folder / "oracle.txt").string(), per_rip);
    if (oracle->ok()) {
      cpu.oracle_before_step = [o = oracle.get()](cosmic_pc::Cpu& c) { o->before(c); };
      cpu.oracle_after_step = [o = oracle.get()](cosmic_pc::Cpu& c) { o->after(c); };
      std::cerr << "[probe] oraculo nativo activo (" << per_rip << " por direccion)\n";
    }
  }
#endif
  // virtio-snd: whatever the guest plays lands in sonido.raw (no pacing here).
  auto audio = std::make_shared<reverse_windows::AudioRing>();
  if (env("PROBE_SOUND", "on") != "off") session.enable_sound(audio);
  std::ofstream sound(folder / "sonido.raw", std::ios::binary);
  auto& com1 = session.kd_serial();
  com1.connected(true);
  std::ofstream log(folder / "com1.txt", std::ios::binary);
  std::ofstream efi(folder / "efi-calls.txt");
  session.set_boot_trace(
      [&](const reverse_windows::PrimeUefiTraceEvent& e) {
        efi << "svc " << e.service << " status 0x" << std::hex << e.status << " rip 0x" << e.rip << std::dec;
        if (e.guid) {
          efi << " guid ";
          for (auto b : *e.guid) efi << std::hex << (b >> 4) << (b & 15) << std::dec;
        }
        if (!e.variable.empty()) { efi << " var "; for (auto c : e.variable) efi << char(c < 128 ? c : '?'); }
        if (!e.file_path.empty()) { efi << " file "; for (auto c : e.file_path) efi << char(c < 128 ? c : '?'); }
        if (e.page_allocation)
          efi << " pages mode " << e.page_allocation->mode << " type " << e.page_allocation->type << " n "
              << e.page_allocation->pages;
        if (e.size_requested) efi << " size_req " << *e.size_requested;
        efi << "\n";
        efi.flush();
      },
      {});
  std::string seen;
  bool found = false;
  const auto start = std::chrono::steady_clock::now();
  auto found_at = start;
  auto last_report = start;
  std::uint8_t buffer[4096];
  while (std::chrono::steady_clock::now() - start < std::chrono::seconds(seconds)) {
    const auto status = session.step_engine_window(std::chrono::milliseconds(5));
    for (std::size_t n; (n = audio->take(buffer, sizeof buffer)) != 0;)
      sound.write(reinterpret_cast<const char*>(buffer), std::streamsize(n));
    for (std::size_t n; (n = com1.drain(buffer, sizeof buffer)) != 0;) {
      std::cout.write(reinterpret_cast<const char*>(buffer), std::streamsize(n));
      std::cout.flush();
      log.write(reinterpret_cast<const char*>(buffer), std::streamsize(n));
      log.flush();
      seen.append(reinterpret_cast<const char*>(buffer), n);
    }
    if (seen.find("TX_ERROR ") != std::string::npos ||
        seen.find("Kernel panic - not syncing") != std::string::npos) break;
    if (!found && !expected.empty() && seen.find(expected) != std::string::npos) {
      found = true;
      found_at = std::chrono::steady_clock::now();
      std::cerr << "\n[probe] encontrado \"" << expected << "\" en " << session.session_steps() << " pasos, "
                << std::chrono::duration<double>(found_at - start).count() << " s\n";
      if (input.empty()) break;
      for (auto& c : input) if (c == '|') c = '\r';
      com1.offer(reinterpret_cast<const std::uint8_t*>(input.data()), input.size());
      answer_from = seen.size();
      ps2 = ps2_events(std::getenv("PROBE_PS2"));  // typed on the guest's PS/2 keyboard
      if (const char* size = std::getenv("PROBE_SIZE2")) {  // the terminal changes size once Linux is up
        unsigned columns = 0, rows = 0;
        if (std::sscanf(size, "%u %u", &columns, &rows) == 2) session.set_terminal_size(columns, rows);
      }
    }
    // Two PS/2 events per window: the guest drains its keyboard queue meanwhile.
    for (int n = 0; n < 2 && ps2_next < ps2.size(); ++n, ++ps2_next)
      session.key(0, ps2[ps2_next].first, ps2[ps2_next].second);
    if (found && !answer.empty() && seen.find(answer, answer_from) != std::string::npos) {
      answered = true;
      std::cerr << "\n[probe] respuesta \"" << answer << "\" en " << session.session_steps() << " pasos, "
                << std::chrono::duration<double>(std::chrono::steady_clock::now() - found_at).count()
                << " s despues del prompt\n";
      break;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now - last_report > std::chrono::seconds(30)) {
      last_report = now;
      std::cerr << "\n[probe] " << std::chrono::duration_cast<std::chrono::seconds>(now - start).count() << " s, "
                << session.session_steps() << " pasos\n";
    }
    if (status != Session::Step::Running) {
      std::cerr << "\n[probe] la sesion se detuvo (estado " << int(status) << ")\n";
      break;
    }
  }
#if defined(__x86_64__) && defined(__linux__) && !defined(__ANDROID__)
  if (oracle) oracle->summary(std::cerr);
#endif
  std::ofstream(folder / "diagnostic.json") << session.diagnostic(false, true) << '\n';
  // The guest screen (UEFI GOP framebuffer, efifb and fbcon under Linux): the
  // video path Windows uses too. Rectangles are composed into one PPM image.
  {
    std::array<std::uint8_t, 4000> cells{};
    session.retry_video();  // ask for the whole frame
    const auto frame = session.capture_video(cells.data(), cells.size());
    if (frame.graphics && frame.width && frame.height) {
      std::vector<std::uint32_t> screen(std::size_t(frame.width) * frame.height, 0);
      const auto& packet = *frame.graphics;
      std::size_t at = 1;
      for (std::uint32_t r = 0; packet.size() && r < packet[0] && at + 4 <= packet.size(); ++r) {
        const auto x = packet[at], y = packet[at + 1], w = packet[at + 2], h = packet[at + 3];
        at += 4;
        for (std::uint32_t row = 0; row < h && at + w <= packet.size(); ++row, at += w)
          if (y + row < frame.height && x + w <= frame.width)
            std::copy(packet.begin() + std::ptrdiff_t(at), packet.begin() + std::ptrdiff_t(at + w),
                      screen.begin() + std::ptrdiff_t(std::size_t(y + row) * frame.width + x));
      }
      std::size_t lit = 0;
      std::ofstream ppm(folder / "pantalla.ppm", std::ios::binary);
      ppm << "P6\n" << frame.width << ' ' << frame.height << "\n255\n";
      for (const auto pixel : screen) {
        const char rgb[3] = {char(pixel >> 16), char(pixel >> 8), char(pixel)};
        if (pixel & 0xffffffU) ++lit;
        ppm.write(rgb, 3);
      }
      std::cerr << "[probe] pantalla " << frame.width << "x" << frame.height << ", pixeles encendidos " << lit << "\n";
    } else {
      std::cerr << "[probe] pantalla: sin cuadro grafico (texto " << frame.text_bytes << " bytes)\n";
    }
  }
  const bool pass = found && (answer.empty() || answered);
  std::cerr << "[probe] pasos " << session.session_steps() << (pass ? " LINUX_PROBE_FOUND\n" : " LINUX_PROBE_NOT_FOUND\n");
  return pass ? 0 : 1;
} catch (const std::exception& error) {
  std::cerr << "error: " << error.what() << "\n";
  return 2;
}
