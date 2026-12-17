#include "c06_motherboard.hpp"
#include "pcie_endpoint.hpp"
#include "ram_bus_probe.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using cosmic_pc::Cpu;
using cosmic_pc::PcMachine;
using reverse_windows::PcMotherboardC06;
using reverse_windows::PcieEndpoint;
using reverse_windows::PrimePciEcam;
using reverse_windows::QssdNvme;
unsigned checks = 0;
void require(bool ok, const char* message) {
  ++checks;
  if (!ok) throw std::runtime_error(message);
}
struct Scratch {
  std::filesystem::path path = std::filesystem::temp_directory_path() /
      ("prime-bus-board-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  Scratch() { std::filesystem::create_directories(path); }
  ~Scratch() { std::error_code error; std::filesystem::remove_all(path, error); }
};
struct Disk final : reverse_windows::BlockDisk {
  std::uint64_t bytes() const noexcept override { return 8ULL << 20; }
  std::uint64_t sectors() const noexcept override { return bytes() / 512; }
  bool read_bytes(std::uint64_t offset, std::uint8_t* output, std::size_t count) override {
    if (offset > bytes() || count > bytes() - offset) return false;
    for (std::size_t i = 0; i < count; ++i) output[i] = std::uint8_t((offset + i) * 37U);
    return true;
  }
  bool read(std::uint64_t lba, std::uint16_t count, std::uint8_t* output) override {
    return lba < sectors() && read_bytes(lba * 512, output, std::size_t(count) * 512);
  }
  bool write(std::uint64_t, std::uint16_t, const std::uint8_t*) override { return false; }
  bool flush() override { return true; }
};

void run() {
  Scratch scratch;
  Disk disk;
  PcMachine pc(16U << 20);
  pc.boot_long_mode_demo();
  bool protected_mode = false;
  for (unsigned i = 0; i < 10000; ++i) {
    if (pc.cpu.step() == cosmic_pc::StepResult::Faulted)
      throw std::runtime_error(pc.cpu.fault->describe());
    if (std::string(pc.cpu.mode_name()) == "protected32" && pc.cpu.segments[Cpu::SS] == 0x10) {
      protected_mode = true;
      break;
    }
  }
  require(protected_mode, "Guest did not reach flat protected mode");
  PcMotherboardC06 board(pc, &disk, {}, 0, scratch.path / "vram.rqvd", nullptr, {}, false, {},
      PcMotherboardC06::CpuClock::Standard, nullptr, {}, false, PcMotherboardC06::QssdBus::Nvme);
  auto& cpu = pc.cpu;
  require(board.attached_gpu() && board.attached_qssd_nvme(), "Board did not attach both endpoints");
  const auto pio_read = [&](unsigned slot, unsigned offset, unsigned width = 4) {
    require(cpu.out_hook(0xcf8, 4, 0x80000000U | (slot << 11) | (offset & ~3U)), "PCI selector write");
    const auto value = cpu.in_hook(std::uint16_t(0xcfc + (offset & 3U)), width);
    require(bool(value), "PCI configuration read was not handled");
    return *value;
  };
  const auto pio_write = [&](unsigned slot, unsigned offset, unsigned width, std::uint32_t value) {
    require(cpu.out_hook(0xcf8, 4, 0x80000000U | (slot << 11) | (offset & ~3U)), "PCI selector write");
    require(cpu.out_hook(std::uint16_t(0xcfc + (offset & 3U)), width, value), "PCI configuration write");
  };
  for (const auto slot : {3U, QssdNvme::pci_device}) {
    require((pio_read(slot, 4) & 0x00100000U) != 0, "Capabilities bit is absent");
    unsigned at = pio_read(slot, 0x34, 1), count = 0;
    bool pcie_found = false, msi_found = false, msix_found = false;
    std::array<bool, 256> visited{};
    while (at) {
      require(at >= 0x40 && !(at & 3U) && !visited[at], "Invalid or cyclic capability chain");
      visited[at] = true;
      const auto capability = pio_read(slot, at, 2);
      const auto id = capability & 255U;
      msi_found |= id == 0x05;
      msix_found |= id == 0x11;
      pcie_found |= id == 0x10;
      if (id == 0x10) require(at == PcieEndpoint::capability_offset, "Unexpected PCIe capability address");
      at = (capability >> 8) & 255U;
      require(++count <= 8, "Capability list exceeds expected bound");
    }
    require(pcie_found && msi_found, "PCIe addition lost MSI or capability enumeration");
    require(msix_found == (slot == QssdNvme::pci_device), "MSI-X capability changed endpoint");
    const auto ecam = PrimePciEcam::base + (std::uint64_t(slot) << 15);
    for (unsigned offset : {0x00U, 0x04U, 0x34U, 0x50U, 0x80U, 0x84U, 0x88U, 0x8cU, 0x90U, 0xacU, 0xb0U})
      require(cpu.read32(ecam + offset) == pio_read(slot, offset), "ECAM and CF8/CFC disagree");
    const unsigned lanes = slot == 3 ? 16 : 4;
    const auto link = pio_read(slot, 0x8c);
    require((link & 15U) == 5 && ((link >> 4) & 63U) == lanes, "Endpoint link identity is wrong");
    // Program MPS512/MRRS4096 via ECAM. Read back through configuration ports.
    cpu.write16(ecam + 0x88, 0x5040);
    require(pio_read(slot, 0x88, 2) == 0x5040, "ECAM Device Control did not reach endpoint");
    pio_write(slot, 0x88, 1, 0xe0); // Reserved MPS encoding must retain valid MPS.
    require(pio_read(slot, 0x88, 2) == 0x5040, "Reserved MPS changed configured payload");
    pio_write(slot, 0x89, 1, 0x60); // Reserved MRRS encoding must retain valid MRRS.
    require(pio_read(slot, 0x88, 2) == 0x5040, "Reserved MRRS changed configured request size");
    pio_write(slot, 0x88, 2, 0x2020); // MPS256/MRRS512 for the DMA check below.
    require(cpu.read16(ecam + 0x88) == 0x2020, "PCI port Device Control did not reach ECAM view");
  }
  pio_write(3, 4, 2, 6);
  constexpr std::uint64_t source = 0x20000, destination = 0x24000;
  std::array<std::uint8_t, 1093> payload{}, observed{};
  for (unsigned i = 0; i < payload.size(); ++i) payload[i] = std::uint8_t(i * 73 + 19);
  cpu.memory.write_block(source, payload.data(), payload.size());
  const auto put = [&](unsigned offset, std::uint32_t value) { cpu.write32(RWGPU_BAR_DEFAULT + offset, value); };
  const auto get = [&](unsigned offset) { return cpu.read32(RWGPU_BAR_DEFAULT + offset); };
  const auto command = [&](unsigned op, std::uint64_t from, std::uint64_t into, unsigned ticket) {
    put(RWGPU_REG_OFFSET_LO, std::uint32_t(from)); put(RWGPU_REG_OFFSET_HI, std::uint32_t(from >> 32));
    put(RWGPU_REG_AUX_LO, std::uint32_t(into)); put(RWGPU_REG_AUX_HI, std::uint32_t(into >> 32));
    put(RWGPU_REG_LENGTH, payload.size()); put(RWGPU_REG_LENGTH_HI, 0);
    put(RWGPU_REG_TICKET, ticket); put(RWGPU_REG_DOORBELL, op);
    require(get(RWGPU_REG_COMPLETED) == ticket, "DMA completion ticket changed");
    return get(RWGPU_REG_STATUS);
  };
  require(command(RWGPU_UPLOAD, source, 0, 1) == RWGPU_OK, "Board GPU upload failed");
  require(command(RWGPU_DOWNLOAD, 0, destination, 2) == RWGPU_OK, "Board GPU download failed");
  cpu.memory.read_block(destination, observed.data(), observed.size());
  require(observed == payload, "PCIe additions changed GPU DMA payload");
  const auto before = board.attached_gpu()->pcie_endpoint().stats();
  require(before.read_bytes == payload.size() && before.write_bytes == payload.size(), "DMA byte telemetry is not tied to actual movement");
  pio_write(3, 4, 2, 2);
  require(command(RWGPU_UPLOAD, source, 0, 3) == RWGPU_UNAVAILABLE, "Disabled Bus Master accepted DMA");
  const auto after = board.attached_gpu()->pcie_endpoint().stats();
  require(before.read_bytes == after.read_bytes && before.write_bytes == after.write_bytes,
      "Rejected DMA was counted as successful byte movement");
  require(reverse_windows::kRamReadSpansMaxBytes == cosmic_pc::EtherStateRam::kReadSpanMaxBytes,
      "Diagnostic span bound diverges from implementation");
  require(!cpu.fault, "PCI/MMIO accesses faulted in the real guest CPU");
}
}

int main() {
  try {
    run();
    std::cout << "BUS_BOARD_INTEGRATION_PASS checks=" << checks << " endpoints=2 config_paths=2 gpu_dma=1\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "BUS_BOARD_INTEGRATION_FAIL " << error.what() << '\n';
    return 1;
  }
}
