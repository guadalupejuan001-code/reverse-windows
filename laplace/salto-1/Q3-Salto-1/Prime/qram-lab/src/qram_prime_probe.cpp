#include "qram_prime_probe.hpp"

#include "qram_prime_window.hpp"

namespace prime_qram {

reverse_windows::QuantumRamProbeResult run_guest_probe() {
  using cosmic_pc::Cpu;
  using cosmic_pc::MemoryFabric;
  using cosmic_pc::StepResult;
  constexpr std::uint64_t base = 0x9000;
  constexpr std::uint64_t code = 0x7c00;
  constexpr auto page = MemoryFabric::kPageSize;
  MemoryFabric memory(64ULL << 30, 16 * page);
  memory.configure_qram_packed();
  const auto window = std::make_shared<QramPrimeWindow>(base);
  memory.attach_quantum_authority(window);

  reverse_windows::QuantumRamProbeResult result;
  result.backend = memory.backend_name();
  result.logical_bytes = memory.size();
  result.initial_value = 2;
  memory.write_byte(base + 8, result.initial_value);
  for (std::size_t byte = 0; byte < QramPrimeWindow::kBytes; ++byte)
    window->bind(memory, base + byte);

  constexpr std::uint8_t program[]{
      0xa0, 0x08, 0x90,  // MOV AL,[9008h]
      0x04, 0x01,        // ADD AL,1
      0xa2, 0x08, 0x90   // MOV [9008h],AL
  };
  memory.write_block(code, program, sizeof(program));
  Cpu cpu(memory);
  cpu.reset(0, code);
  if (cpu.step() != StepResult::Executed)
    throw std::runtime_error("El invitado no pudo leer el banco QRAM");
  result.loaded_value = cpu.regs[Cpu::EAX] & 0xff;
  if (cpu.step() != StepResult::Executed || cpu.step() != StepResult::Executed)
    throw std::runtime_error("El invitado no pudo escribir el banco QRAM");
  result.stored_value = window->read(base + 8);
  result.guest_steps = cpu.instructions;

  window->apply_address_gate('H', 0);
  const auto visited = window->exchange_word();
  const auto probability = window->bus_probability(0);
  try {
    (void)memory.read_byte(base + 8);
  } catch (const std::runtime_error&) {
    result.rejects_unmeasured = true;
  }
  window->exchange_word();
  window->apply_address_gate('H', 0);
  window->exchange_word();
  result.phase_interference = visited == 2 && std::abs(probability - 0.5) < 1e-10 &&
                              std::abs(window->bus_probability(0)) < 1e-10 &&
                              memory.read_byte(base + 8) == result.stored_value;
  result.bound_bytes = QramPrimeWindow::kBytes;
  result.state_bytes = window->state_bytes();
  result.passed = result.loaded_value == result.initial_value &&
                  result.stored_value == result.initial_value + 1 &&
                  result.phase_interference && result.rejects_unmeasured;
  return result;
}

}  // namespace prime_qram
