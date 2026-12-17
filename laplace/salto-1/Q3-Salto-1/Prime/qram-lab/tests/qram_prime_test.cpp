#include "c06_motherboard.hpp"
#include "qram_prime_window.hpp"
#include "qram_prime_probe.hpp"
#include "x86_cpu.hpp"

#include <cmath>
#include <iostream>
#include <random>

namespace {
using cosmic_pc::Cpu;
using cosmic_pc::MemoryFabric;
using cosmic_pc::PcMachine;
using cosmic_pc::StepResult;
using prime_qram::QramPrimeWindow;
constexpr auto kPage = MemoryFabric::kPageSize;
unsigned checks = 0;

void check(bool ok, const char* reason) {
  ++checks;
  if (!ok) throw std::runtime_error(reason);
}

template<class Operation>
void rejects(Operation operation, const char* reason) {
  try {
    operation();
  } catch (const std::runtime_error&) {
    check(true, reason);
    return;
  }
  check(false, reason);
}

struct GuestRamEvidence {
  std::uint64_t usable, last_tested, resident;
  unsigned e820_entries;
};

GuestRamEvidence guest_ram_profile() {
  constexpr auto top = reverse_windows::PcMotherboardC06::kPrimeRamAddressSpaceBytes;
  PcMachine pc(top, 64 * kPage);
  pc.reserve_pci_mmio(true);
  auto& cpu = pc.cpu;
  cpu.memory.configure_qram_packed();

  pc.boot_demo();
  constexpr std::uint8_t e820[]{0xcd, 0x15, 0xf4};
  cpu.memory.write_block(0x1000, e820, sizeof(e820));
  std::uint64_t usable = 0, end = 0, last_ram_end = 0;
  unsigned token = 0, entries = 0;
  bool pci_reserved = false, apic_reserved = false;
  do {
    cpu.reset(0, 0x1000);
    cpu.regs[Cpu::EAX] = 0xe820;
    cpu.regs[Cpu::EBX] = token;
    cpu.regs[Cpu::ECX] = 24;
    cpu.regs[Cpu::EDX] = 0x534d4150;
    cpu.regs[Cpu::EDI] = 0x9000;
    pc.run(2);
    check(!cpu.fault && cpu.halted && !cpu.flag(Cpu::CF), "INT 15h E820 del invitado falló");
    const auto base = cpu.read64(0x9000), length = cpu.read64(0x9008);
    const auto type = cpu.read32(0x9010);
    check(base == end && length && length <= top - base, "Mapa E820 discontinuo");
    end = base + length;
    if (type == 1) {
      usable += length;
      last_ram_end = end;
    }
    if (base == PcMachine::kPciMmioBase)
      pci_reserved = type == 2 && length == PcMachine::kPciMmioBytes;
    if (base == PcMachine::kIoApicAddress)
      apic_reserved = type == 2 && end == PcMachine::kLegacyPhysicalLimit;
    token = static_cast<unsigned>(cpu.regs[Cpu::EBX]);
    check(++entries <= 9, "E820 no acabó de enumerar el mapa");
  } while (token);
  check(usable == (64ULL << 30) && last_ram_end == top && pci_reserved && apic_reserved,
        "E820 debe dejar 64 GiB utilizables y reservar PCI y APIC");

  pc.boot_long_mode_demo();
  pc.run(10000);
  check(!cpu.fault && cpu.halted && cpu.is_long_mode(), "El invitado de prueba no llegó a x86-64");
  const auto last_frame = last_ram_end - kPage;
  constexpr auto linear = 0x200ff8;
  constexpr auto payload = 0xf1e2d3c4b5a69788ULL;
  // Conservar el mapeo de arranque y asignar su siguiente página virtual a la última página física.
  cpu.write64(0x3008, 0x4003);
  cpu.write64(0x4000, last_frame | 3);
  const auto low = cpu.read64(0xff8);
  constexpr std::uint8_t code[]{0x48, 0x89, 0x1f, 0x48, 0x8b, 0x0f, 0xf4}; // MOV [RDI],RBX; MOV RCX,[RDI]; HLT
  cpu.memory.write_block(0xa000, code, sizeof(code));
  cpu.eip = 0xa000;
  cpu.halted = false;
  cpu.regs[Cpu::EBX] = payload;
  cpu.regs[Cpu::EDI] = linear;
  pc.run(3);
  check(!cpu.fault && cpu.halted && cpu.regs[Cpu::ECX] == payload &&
          cpu.read64(last_ram_end - 8) == payload && cpu.read64(0xff8) == low,
        "El programa invitado debe leer y escribir la última página de QRAM sin alias inferior");
  check(std::string(cpu.memory.backend_name()) == "qram-packed" && cpu.memory.allocated_bytes() < (1 << 20),
        "La prueba de RAM alta debe usar QRAM y alojar solo los datos que tocó");
  return {usable, last_ram_end - 8, cpu.memory.allocated_bytes(), entries};
}

void packed_ram() {
  constexpr std::uint64_t logical_bytes = 64ULL << 30;
  MemoryFabric memory(logical_bytes, 64 * kPage);
  memory.configure_qram_packed();
  check(std::string(memory.backend_name()) == "qram-packed", "Backend QRAM no seleccionado");
  check(memory.allocated_bytes() == 0, "La memoria de fondo se materializó");
  check(memory.read_byte(logical_bytes - 1) == 0, "Lectura de fondo encima de 4 GiB incorrecta");

  constexpr auto base = (5ULL << 30) + 3 * kPage;
  std::array<std::uint8_t, 8 * kPage> expected{}, output{};
  std::mt19937_64 rng(20261126);
  for (auto& byte : expected) byte = static_cast<std::uint8_t>(rng());
  memory.write_block(base, expected.data(), expected.size());
  check(memory.allocated_bytes() == expected.size(), "La página densa no ocupa su tamaño en bytes");

  for (unsigned n = 0; n < 512; ++n) {
    std::array<std::uint8_t, 16> changed{};
    const auto start = rng() % (expected.size() - changed.size());
    for (auto& byte : changed) byte = static_cast<std::uint8_t>(rng());
    memory.write_block(base + start, changed.data(), changed.size());
    std::copy(changed.begin(), changed.end(), expected.begin() + start);
    check(memory.read_byte(base + start + 7) == changed[7], "Lectura escalar desalineada incorrecta");
  }
  const std::array<std::uint8_t, 9> crossing{{23, 15, 63, 0, 2, 13, 24, 16, 255}};
  memory.write_block(base + kPage - 4, crossing.data(), crossing.size());
  std::copy(crossing.begin(), crossing.end(), expected.begin() + kPage - 4);
  memory.read_block(base, output.data(), output.size());
  check(output == expected, "La imagen residente difiere del arreglo de referencia");

  memory.fill(base + kPage, 0, kPage);
  memory.read_block(base + kPage, output.data(), kPage);
  check(std::all_of(output.begin(), output.begin() + kPage, [](auto byte) { return byte == 0; }),
        "Fill de una página QRAM incorrecto");
  check(memory.allocated_bytes() < expected.size(), "La página de ceros siguió ocupando 4 KiB");

  memory.write_byte(logical_bytes - 1, 0x6e);
  check(memory.read_byte(logical_bytes - 1) == 0x6e, "Truncamiento de dirección alta");
  memory.reset_for_boot();
  check(memory.allocated_bytes() == 0 && memory.read_byte(base) == 0 &&
            memory.read_byte(logical_bytes - 1) == 0,
        "Reinicio de memoria QRAM incorrecto");
}

void media_references() {
  constexpr std::uint64_t base = 2 * kPage;
  MemoryFabric memory(16 * kPage, 16 * kPage);
  memory.configure_qram_packed();
  std::array<std::uint8_t, 3 * kPage> media{};
  std::mt19937_64 rng(78);
  for (auto& byte : media) byte = static_cast<std::uint8_t>(rng());
  auto expected = media;
  unsigned medium_reads = 0;
  const auto read = [&](std::uint64_t offset, std::uint8_t* out, std::size_t count) {
    if (offset > media.size() || count > media.size() - offset) return false;
    ++medium_reads;
    std::copy_n(media.data() + offset, count, out);
    return true;
  };
  check(memory.attach_readonly_media(media.size(), read), "No se montó el medio de la prueba");
  memory.write_block(base, media.data(), media.size());
  memory.write_byte(base + kPage + 31, media[kPage + 31] ^ 255);
  expected[kPage + 31] ^= 255;
  check(memory.reference_media_transfer(base, 0, media.data(), media.size()) == 2,
        "Se referenció una página que había cambiado");
  check(memory.media_reference_pages() == 2 && memory.allocated_bytes() < media.size(),
        "Las dos páginas de ISO no liberaron su representación densa");
  std::array<std::uint8_t, 3 * kPage> output{};
  {
    const auto window = memory.media_read_window();
    check(memory.read_byte(base + 14) == expected[14] &&
              memory.read_byte(base + 256) == expected[256] && medium_reads == 1,
          "La caché del medio releyó o reconstruyó mal la página");
    memory.read_block(base, output.data(), output.size());
  }
  check(output == expected, "Lectura mixta de páginas ISO y QRAM incorrecta");
  memory.write_byte(base + 31, expected[31] ^ 255);
  expected[31] ^= 255;
  memory.read_block(base, output.data(), output.size());
  check(memory.media_reference_pages() == 1 && output == expected && media[31] != expected[31],
        "La primera escritura en la página ISO no produjo una copia privada exacta");
}

void media_fragment_copies() {
  constexpr std::uint64_t from = 2 * kPage, to = 8 * kPage;
  constexpr std::size_t shift = 173, head_bytes = kPage - shift;
  MemoryFabric memory(16 * kPage, 16 * kPage);
  memory.configure_qram_packed();
  std::array<std::uint8_t, 2 * kPage> media{};
  std::array<std::uint8_t, kPage> actual{};
  std::mt19937_64 rng(891);
  for (auto& byte : media) byte = static_cast<std::uint8_t>(rng());
  check(memory.attach_readonly_media(media.size(), [&](auto offset, auto* bytes, auto count) {
    if (offset > media.size() || count > media.size() - offset) return false;
    std::copy_n(media.data() + offset, count, bytes);
    return true;
  }), "Medio de prueba sin montar");
  memory.write_block(from, media.data(), media.size());
  check(memory.reference_media_transfer(from, 0, media.data(), media.size()) == 2,
        "Las páginas de origen deben apuntar a la ISO");

  const auto copy = [&](std::uint64_t source, std::uint64_t target, std::size_t count) {
    (void)mundo_x::ether_next::copy_ram_block(memory, source, target, count);
  };
  const auto verify = [&](std::uint64_t target) {
    memory.read_block(target, actual.data(), actual.size());
    return std::equal(actual.begin(), actual.end(), media.begin() + shift);
  };
  copy(from + shift, to, head_bytes);
  const auto before = memory.allocated_bytes();
  copy(from + kPage, to + head_bytes, shift);
  check(verify(to) && memory.media_reference_pages() == 3 &&
            before - memory.allocated_bytes() == kPage - sizeof(std::uint64_t),
        "La copia desalineada de dos fragmentos no recuperó la referencia exacta");

  const auto reverse = to + kPage;
  copy(from + kPage, reverse + head_bytes, shift);
  copy(from + shift, reverse, head_bytes);
  check(verify(reverse) && memory.media_reference_pages() == 4,
        "La copia en orden inverso no recuperó la referencia");

  const auto dirty = to + 2 * kPage;
  copy(from + shift, dirty, head_bytes);
  const auto changed = std::uint8_t(media[shift + 31] ^ 255);
  memory.write_byte(dirty + 31, changed);
  copy(from + kPage, dirty + head_bytes, shift);
  memory.read_block(dirty, actual.data(), actual.size());
  check(actual[31] == changed && std::equal(actual.begin() + 32, actual.end(), media.begin() + shift + 32) &&
            memory.media_reference_pages() == 4,
        "Recuperar la referencia sobrescribió un byte fuera del fragmento");

  const auto aligned = to + 3 * kPage;
  copy(from, aligned, kPage / 2);
  copy(from + kPage / 2, aligned + kPage / 2, kPage / 2);
  memory.read_block(aligned, actual.data(), actual.size());
  const auto stats = memory.media_copy_stats();
  check(std::equal(actual.begin(), actual.end(), media.begin()) && memory.media_reference_pages() == 5 &&
            stats.pages_recovered == 3 && stats.payload_released == 3 * (kPage - sizeof(std::uint64_t)),
        "Los fragmentos alineados no compartieron el mismo resultado ni el total de ahorro");
  memory.write_byte(to + 31, changed);
  check(memory.read_byte(to + 31) == changed && memory.read_byte(reverse + 31) == media[shift + 31],
        "Una escritura alteró la referencia de otra página");
  memory.reset_for_boot();
  check(memory.media_copy_stats().pages_recovered == 0 && memory.media_reference_pages() == 0,
        "El reinicio conservó referencias o contadores de la sesión anterior");
}

void world_window() {
  constexpr std::uint64_t base = 0x4000;
  Cpu cpu(2 * 1024 * 1024, 64 * kPage);
  auto& memory = cpu.memory;
  memory.configure_qram_packed();
  const auto window = std::make_shared<QramPrimeWindow>(base);
  memory.attach_quantum_authority(window);
  memory.write_byte(base + 8, 1);
  for (std::uint64_t i = 0; i < QramPrimeWindow::kBytes; ++i) window->bind(memory, base + i);
  check(window->bound_addresses(base - 1, QramPrimeWindow::kBytes + 2).size() == QramPrimeWindow::kBytes,
        "Vinculación de banco incompleta");
  check(!window->intersects(base + QramPrimeWindow::kBytes, 1) &&
            !window->intersects(0, base) && window->intersects(base - 1, 2),
        "Cálculo de límites incorrecto");

  cpu.reset(0, 0x1000);
  const std::array<std::uint8_t, 9> code{{0xa0, 0x08, 0x40, 0x04, 0x02, 0xa2, 0x08, 0x40, 0xf4}};
  memory.write_block(0x1000, code.data(), code.size());
  check(cpu.step() == StepResult::Executed && (cpu.regs[Cpu::EAX] & 255) == 1,
        "MOV de x86 no leyó lo que se vinculó al mundo");
  check(cpu.step() == StepResult::Executed && cpu.step() == StepResult::Executed && window->read(base + 8) == 3,
        "MOV de x86 no escribió en el mismo estado de Mundo X");
  {
    const auto pins = memory.pin_writes();
    memory.write_byte(base + 8, 42);
    check(window->read(base + 8) == 42, "Escritura provisional invisible");
    check(memory.restore_byte(base + 8, 3) && window->read(base + 8) == 3,
          "El diario de Prime perdió el estado QRAM anterior");
  }

  window->apply_address_gate('H', 0);
  check(window->exchange_word() == 2, "El acceso en superposición no alcanzó dos palabras");
  memory.notify_quantum_state_changed();
  check(std::abs(window->bus_probability(0) - 0.5) < 1e-10, "Bus en superposición incorrecto");
  const auto revision = window->revision();
  rejects([&] { (void)memory.read_byte(base + 8); }, "Lectura clásica de byte indeterminado aceptada");
  rejects([&] { window->write({{base + 16, 42}, {base + 8, 3}}); },
          "Escritura sobre byte indeterminado aceptada");
  check(window->revision() == revision && window->read(base + 16) == 0 &&
            std::abs(window->bus_probability(0) - 0.5) < 1e-10,
        "El fallo de escritura borró bytes o coherencia");
  check(window->exchange_word() == 2, "El intercambio inverso no visitó dos palabras");
  window->apply_address_gate('H', 0);
  memory.notify_quantum_state_changed();
  check(memory.read_byte(base + 8) == 3 && window->bus_probability(0) == 0.,
        "El intercambio inverso no restauró los datos y el bus");
  window->unbind(memory, base + 8);
  check(!window->contains(base + 8) && memory.read_byte(base + 8) == 3,
        "Desvinculación perdió el byte original");
  memory.reset_for_boot();
  check(!window->contains(base) && window->state_bytes() == 0 && memory.read_byte(base + 8) == 0,
        "Un reinicio dejó datos o vínculos previos activos");
}
}  // namespace

int main() {
  try {
    const auto guest_ram = guest_ram_profile();
    packed_ram();
    media_references();
    media_fragment_copies();
    world_window();
    check(prime_qram::run_guest_probe().passed, "El diagnóstico de la compilación Android falló");
    std::cout << "{\"estado\":\"ok\",\"comprobaciones\":" << checks
              << ",\"ram_logica_gib\":64,\"banco_coherente_bytes\":64,"
                 "\"direccion_cubits\":3,\"bus_cubits\":64,\"prueba_de_firmware\":{\"e820_bytes_utilizables\":"
              << guest_ram.usable << ",\"e820_entradas\":" << guest_ram.e820_entries
              << ",\"ultima_direccion_probada\":" << guest_ram.last_tested
              << ",\"contenido_residente_bytes\":" << guest_ram.resident << "}}\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "Comprobación " << checks << " falló. " << error.what() << '\n';
    return 1;
  }
}
