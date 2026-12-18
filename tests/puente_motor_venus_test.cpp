// reverseGPU con el motor Venus REAL (virglrenderer + render server + Vulkan del anfitrión).
// El conductor hace lo del driver de Linux: capset Venus, contexto Venus, envío y fences por carril.
#include "puente/motor_venus.hpp"
#include "puente_driver.hpp"
#include "memory_fabric.hpp"

#include <chrono>
#include <cstdio>
#include <thread>

using namespace reverse_windows::puente;
using puente_prueba::Conductor;
using Fabric = cosmic_pc::MemoryFabric;
constexpr std::uint64_t GiB = 1ull << 30;
static int fallos = 0;
#define CHECK(c, what) do { if (!(c)) { ++fallos; std::printf("FALLA: %s\n", what); } } while (0)

int main() {
  auto motor = std::make_shared<MotorVenus>();
  CHECK(motor->ready(), "virglrenderer Venus inicializado");
  if (!motor->ready()) { std::printf("MOTOR_VENUS FALLA (sin Venus)\n"); return 1; }
  Fabric ram(16 * GiB);
  ReverseGpu<Fabric> gpu(ram, [](std::uint32_t, std::uint16_t) { return true; }, motor);
  gpu.place_bars(0xE1000000u, 0);
  gpu.use_machine_memory(8 * GiB, 4 * GiB);
  Conductor<ReverseGpu<Fabric>, Fabric> d{gpu, ram, 1 * GiB, 2 * GiB};
  d.bring_up(gpu.bar0());

  auto c = d.cmd(vgpu::GET_CAPSET_INFO); d.add(c, 0u); d.add(c, 0u);
  auto r = d.send(c, 40);
  std::uint32_t id = 0, version = 0, size = 0;
  std::memcpy(&id, &r[24], 4); std::memcpy(&version, &r[28], 4); std::memcpy(&size, &r[32], 4);
  CHECK(d.type(r) == vgpu::OK_CAPSET_INFO && id == vgpu::CAPSET_VENUS && size > 0, "capset Venus real");
  c = d.cmd(vgpu::GET_CAPSET); d.add(c, id); d.add(c, version);
  r = d.send(c, 24 + size);
  std::uint32_t protocol = 0; std::memcpy(&protocol, &r[24], 4);
  CHECK(d.type(r) == vgpu::OK_CAPSET, "bytes del capset Venus");

  c = d.cmd(vgpu::CTX_CREATE, 3); d.add(c, 6u); d.add(c, std::uint32_t(vgpu::CAPSET_VENUS));
  for (char ch : std::string("hogwar")) c.push_back(ch);
  c.resize(24 + 8 + 64);
  CHECK(d.type(d.send(c, 24)) == vgpu::OK_NODATA, "contexto Venus creado en el render server");

  // Tres fences en el carril 0 (los carriles 1..63 los abre el driver Venus del invitado al crear
  // sus colas Vulkan; antes de eso Venus los rechaza, como debe).
  const auto start = std::chrono::steady_clock::now();
  for (std::uint8_t k = 0; k < 3; ++k) {
    c = d.cmd(vgpu::SUBMIT_3D, 3, vgpu::FLAG_FENCE | vgpu::FLAG_INFO_RING_IDX, 10 + k, 0);
    d.add(c, 0u); d.add(c, 0u);
    CHECK(d.type(d.send(c, 24)) == vgpu::OK_NODATA, "envío al contexto Venus");
  }
  for (int i = 0; i < 200 && motor->completed() < 3; ++i) {
    motor->poll(3);
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
  CHECK(motor->completed() == 3, "Venus firmó los tres fences");
  std::printf("Motor Venus real: capset id %u version %u (%u bytes, protocolo 0x%x); contexto Venus; "
              "fences firmados %llu/3 en %.1f ms\n", id, version, size, protocol,
              (unsigned long long)motor->completed(), ms);
  std::printf("%s (%d fallas)\n", fallos ? "MOTOR_VENUS FALLA" : "MOTOR_VENUS OK", fallos);
  return fallos != 0;
}
