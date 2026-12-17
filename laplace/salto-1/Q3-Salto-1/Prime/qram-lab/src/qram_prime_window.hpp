#pragma once

#include "ether_state_ram.hpp"

namespace cosmic_pc {
class MemoryFabric;
}

namespace prime_qram {

// An explicitly attached quantum bank. The guest's other addresses keep
// using packed basis pages, including the memory used by the Windows loader.
class QramPrimeWindow final : public cosmic_pc::EtherStateRam::QuantumAuthority {
 public:
  static constexpr std::size_t kBytes = 64;
  explicit QramPrimeWindow(std::uint64_t base);
  ~QramPrimeWindow() override;

  void bind(cosmic_pc::MemoryFabric& memory, std::uint64_t address);
  void unbind(cosmic_pc::MemoryFabric& memory, std::uint64_t address);
  void apply_address_gate(char gate, std::size_t bit);
  std::size_t exchange_word();
  double bus_probability(std::size_t bit) const;

  bool contains(std::uint64_t address) const noexcept override;
  bool intersects(std::uint64_t first, std::size_t count) const noexcept override;
  std::vector<std::uint64_t> bound_addresses(std::uint64_t first, std::size_t count) const override;
  std::uint8_t read(std::uint64_t address) const override;
  void write(const std::vector<std::pair<std::uint64_t, std::uint8_t>>& bytes) override;
  std::uint64_t revision() const noexcept override;
  std::size_t state_bytes() const noexcept override;
  void reset() noexcept override;
  void begin_write_scope() noexcept override;
  void end_write_scope() noexcept override;
  void commit_write_scope() noexcept override;
  bool restore_write_scope() noexcept override;
  std::unique_ptr<LocalCheckpoint> checkpoint() override;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace prime_qram
