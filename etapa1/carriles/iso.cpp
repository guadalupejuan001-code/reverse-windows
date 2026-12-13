// Boots a real ISO (Ubuntu, Windows...) on Prime PC exactly as the app does
// (UEFI, 16 vCPUs, RAM lanes) and records how far it gets: a screenshot and
// a status line every minute, COM1, and the full diagnostic at the end.
// Usage: prime_pc_iso NEW_DIR ISO SECONDS
#include "prime_pc.hpp"
#include <fcntl.h>
#include <unistd.h>
#include <cstdio>
#include <fstream>
#include <iostream>

using namespace reverse_windows;
using namespace reverse_windows::prime_pc;
namespace fs = std::filesystem;

namespace {
struct Screen {
  unsigned width = 0, height = 0;
  std::vector<std::uint32_t> pixels;
  std::string text;
  void apply(const Session::VideoUpdate& frame, const std::uint8_t* cells) {
    if (frame.text_bytes) text.assign(reinterpret_cast<const char*>(cells), frame.text_bytes);
    if (!frame.graphics || !frame.width || !frame.height) return;
    if (frame.width != width || frame.height != height) {
      width = frame.width;
      height = frame.height;
      pixels.assign(std::size_t(width) * height, 0);
    }
    const auto& packet = *frame.graphics;
    std::size_t at = 1;
    for (std::uint32_t r = 0; packet.size() && r < packet[0] && at + 4 <= packet.size(); ++r) {
      const auto x = packet[at], y = packet[at + 1], w = packet[at + 2], h = packet[at + 3];
      at += 4;
      for (std::uint32_t row = 0; row < h && at + w <= packet.size(); ++row, at += w)
        if (y + row < height && x + w <= width)
          std::copy(packet.begin() + std::ptrdiff_t(at), packet.begin() + std::ptrdiff_t(at + w),
                    pixels.begin() + std::ptrdiff_t(std::size_t(y + row) * width + x));
    }
  }
  std::size_t lit() const {
    std::size_t n = 0;
    for (const auto p : pixels) n += (p & 0xffffffU) != 0;
    return n;
  }
  void save(const fs::path& path) const {
    if (!width) return;
    std::ofstream ppm(path, std::ios::binary);
    ppm << "P6\n" << width << ' ' << height << "\n255\n";
    for (const auto p : pixels) {
      const char rgb[3] = {char(p >> 16), char(p >> 8), char(p)};
      ppm.write(rgb, 3);
    }
  }
};
}  // namespace

int main(int argc, char** argv) try {
  if (argc != 4) throw std::runtime_error("prime_pc_iso NEW_DIR ISO SECONDS");
  const fs::path dir(argv[1]);
  if (!fs::create_directory(dir)) throw std::runtime_error("El directorio debe ser nuevo.");
  const auto seconds = std::stoul(argv[3]);
  const int fd = ::open(argv[2], O_RDONLY | O_CLOEXEC);
  if (fd < 0) throw std::runtime_error("No se pudo abrir la ISO.");
  // The phone's profile: resident RAM limited by what Android leaves free.
  auto profile = Session::terminal_ram_profile(10ULL << 30, 1ULL << 30, false);
  auto pc = boot(dir, fd, fs::file_size(argv[2]), profile);
  pc->enable_network(UserNet::Options{});
  pc->enable_sound(std::make_shared<AudioRing>());
  std::ofstream com1(dir / "com1.txt", std::ios::binary);
  std::array<std::uint8_t, 4000> cells{};
  Screen screen;
  const auto start = std::chrono::steady_clock::now();
  auto next_report = start;
  unsigned shot = 0;
  std::uint64_t last_steps = 0;
  const char* end = "tiempo";
  for (;;) {
    const auto state = pc->step_engine_window(std::chrono::milliseconds(5));
    std::uint8_t buf[512];
    while (const auto k = pc->kd_serial().drain(buf, sizeof buf)) com1.write(reinterpret_cast<char*>(buf), k);
    screen.apply(pc->capture_video(cells.data(), cells.size()), cells.data());
    const auto now = std::chrono::steady_clock::now();
    const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(now - start).count();
    if (now >= next_report || state == Session::Step::Fault || pc->is_stopped() ||
        elapsed >= long(seconds)) {
      pc->retry_video();
      screen.apply(pc->capture_video(cells.data(), cells.size()), cells.data());
      char name[32];
      std::snprintf(name, sizeof name, "pantalla-%03u.ppm", shot++);
      screen.save(dir / name);
      const auto steps = pc->session_steps();
      std::cout << "[iso] " << elapsed << " s  pasos " << steps / 1000000 << " M  ("
                << (steps - last_steps) / 60000000.0 << " M/s)  pantalla " << screen.width << "x" << screen.height
                << " encendidos " << screen.lit() << "  estado " << int(state) << std::endl;
      last_steps = steps;
      next_report = now + std::chrono::seconds(60);
      com1.flush();
    }
    if (state == Session::Step::Fault) { end = "falla"; break; }
    if (pc->is_stopped()) { end = "apagada"; break; }
    if (elapsed >= long(seconds)) break;
  }
  std::ofstream(dir / "texto.txt", std::ios::binary) << screen.text;
  std::ofstream(dir / "diagnostic.json") << pc->diagnostic(false, true) << '\n';
  std::cout << "ISO_FIN " << end << " pasos=" << pc->session_steps() << std::endl;
  ::close(fd);
  return 0;
} catch (const std::exception& e) {
  std::cerr << "ISO_ERROR " << e.what() << "\n";
  return 1;
}
