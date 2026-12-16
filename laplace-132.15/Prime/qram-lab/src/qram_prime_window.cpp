#include "qram_prime_window.hpp"

#include "memory_fabric.hpp"
#include "../world/qram_vm.hpp"

#include <atomic>
#include <optional>

namespace prime_qram {
namespace {
using World = mundo_x_qram::InfiniteSession;
using Bank = mundo_x_qram::QramVmMemory;
constexpr auto kAllBound = std::numeric_limits<std::uint64_t>::max();
}

struct QramPrimeWindow::Impl {
  explicit Impl(std::uint64_t address)
      : base(address), bank(world, base, "0", kBytes), empty(world.checkpoint()) {}

  const std::uint64_t base;
  World world;
  Bank bank;
  const World::Checkpoint empty;
  mutable std::mutex mutex;
  std::optional<World::Checkpoint> undo;
  bool pinned = false;
  std::atomic<std::uint64_t> bound{0};
  std::atomic<std::uint64_t> revision{0};
  std::atomic<std::size_t> payload{0};

  std::uint64_t mask(std::uint64_t address) const noexcept {
    return address >= base && address - base < kBytes ? std::uint64_t{1} << (address - base) : 0;
  }

  std::uint64_t range_mask(std::uint64_t first, std::size_t count) const noexcept {
    if (first < base) {
      const auto skipped = base - first;
      if (skipped >= count) return 0;
      count -= static_cast<std::size_t>(skipped);
      first = base;
    }
    const auto start = first - base;
    if (start >= kBytes || !count) return 0;
    const auto span = std::min<std::uint64_t>(kBytes - start, count);
    return span == kBytes ? kAllBound : ((std::uint64_t{1} << span) - 1) << start;
  }

  void require_bound(std::uint64_t address) const {
    if (!(bound.load(std::memory_order_relaxed) & mask(address)))
      throw std::out_of_range("Byte fuera de la ventana QRAM vinculada");
  }

  void require_unpinned() const {
    if (pinned) throw std::logic_error("La ventana QRAM está en una escritura del invitado");
  }

  void publish() noexcept {
    const auto stats = world.stats();
    const auto configuration_bytes = sizeof(mundo_x_qram::QramState::Bits) +
                                     sizeof(mundo_x_qram::QramState::Complex);
    payload.store(stats.tableau_bytes + stats.address_bytes +
                      stats.qram_configurations * configuration_bytes,
                  std::memory_order_release);
    revision.fetch_add(1, std::memory_order_release);
  }

  struct LocalUndo final : LocalCheckpoint {
    explicit LocalUndo(Impl& state) : owner(state), saved(state.world.checkpoint()) {}
    void restore() noexcept override {
      std::lock_guard<std::mutex> lock(owner.mutex);
      owner.world.restore_checkpoint(saved);
      owner.publish();
    }
    Impl& owner;
    World::Checkpoint saved;
  };
};

QramPrimeWindow::QramPrimeWindow(std::uint64_t base) : impl_(std::make_unique<Impl>(base)) {}
QramPrimeWindow::~QramPrimeWindow() = default;

void QramPrimeWindow::bind(cosmic_pc::MemoryFabric& memory, std::uint64_t address) {
  const auto mask = impl_->mask(address);
  if (!mask || !memory.uses_quantum_authority(this))
    throw std::invalid_argument("Dirección o propietario de la ventana QRAM inválido");
  memory.bind_quantum_byte(address, [&](std::uint8_t value) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->require_unpinned();
    impl_->bank.store(address, 1, value);
    impl_->bound.fetch_or(mask, std::memory_order_release);
    impl_->publish();
  });
}

void QramPrimeWindow::unbind(cosmic_pc::MemoryFabric& memory, std::uint64_t address) {
  if (!memory.uses_quantum_authority(this)) throw std::invalid_argument("Propietario QRAM inválido");
  memory.unbind_quantum_byte(address, [&] {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->require_unpinned();
    impl_->require_bound(address);
    const auto value = static_cast<std::uint8_t>(impl_->bank.load(address, 1));
    impl_->bank.store(address, 1, 0);
    impl_->bound.fetch_and(~impl_->mask(address), std::memory_order_release);
    impl_->publish();
    return value;
  });
}

void QramPrimeWindow::apply_address_gate(char gate, std::size_t bit) {
  if (gate != 'H' && gate != 'X' && gate != 'S')
    throw std::invalid_argument("Compuerta de dirección QRAM inválida");
  std::lock_guard<std::mutex> lock(impl_->mutex);
  impl_->require_unpinned();
  impl_->world.apply({{gate, impl_->bank.layout().address.at(bit), {}}});
  impl_->publish();
}

std::size_t QramPrimeWindow::exchange_word() {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  impl_->require_unpinned();
  if (impl_->bound.load(std::memory_order_relaxed) != kAllBound)
    throw std::logic_error("El intercambio QRAM requiere un banco vinculado completo");
  const auto visited = impl_->bank.exchange_word();
  impl_->publish();
  return visited;
}

double QramPrimeWindow::bus_probability(std::size_t bit) const {
  if (bit >= Bank::word_bytes * 8) throw std::out_of_range("Bit del bus QRAM inválido");
  std::lock_guard<std::mutex> lock(impl_->mutex);
  return impl_->world.probability_one(impl_->bank.layout().bus_site(bit));
}

bool QramPrimeWindow::contains(std::uint64_t address) const noexcept {
  return (impl_->bound.load(std::memory_order_acquire) & impl_->mask(address)) != 0;
}

bool QramPrimeWindow::intersects(std::uint64_t first, std::size_t count) const noexcept {
  return (impl_->bound.load(std::memory_order_acquire) & impl_->range_mask(first, count)) != 0;
}

std::vector<std::uint64_t> QramPrimeWindow::bound_addresses(std::uint64_t first,
                                                          std::size_t count) const {
  std::vector<std::uint64_t> output;
  auto mask = impl_->bound.load(std::memory_order_acquire) & impl_->range_mask(first, count);
  for (std::size_t bit = 0; mask; ++bit, mask >>= 1)
    if (mask & 1) output.push_back(impl_->base + bit);
  return output;
}

std::uint8_t QramPrimeWindow::read(std::uint64_t address) const {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  impl_->require_bound(address);
  return static_cast<std::uint8_t>(impl_->bank.load(address, 1));
}

void QramPrimeWindow::write(const std::vector<std::pair<std::uint64_t, std::uint8_t>>& bytes) {
  if (bytes.empty()) return;
  std::lock_guard<std::mutex> lock(impl_->mutex);
  for (const auto& item : bytes) impl_->require_bound(item.first);
  const auto before = impl_->world.checkpoint();
  try {
    for (const auto& item : bytes) impl_->bank.store(item.first, 1, item.second);
  } catch (...) {
    impl_->world.restore_checkpoint(before);
    throw;
  }
  if (impl_->pinned && !impl_->undo) impl_->undo.emplace(before);
  impl_->publish();
}

std::uint64_t QramPrimeWindow::revision() const noexcept {
  return impl_->revision.load(std::memory_order_acquire);
}

std::size_t QramPrimeWindow::state_bytes() const noexcept {
  return impl_->payload.load(std::memory_order_acquire);
}

void QramPrimeWindow::reset() noexcept {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  impl_->world.restore_checkpoint(impl_->empty);
  impl_->bound.store(0, std::memory_order_release);
  impl_->undo.reset();
  impl_->publish();
}

void QramPrimeWindow::begin_write_scope() noexcept {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  impl_->pinned = true;
}

void QramPrimeWindow::end_write_scope() noexcept {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  impl_->undo.reset();
  impl_->pinned = false;
}

void QramPrimeWindow::commit_write_scope() noexcept {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  impl_->undo.reset();
}

bool QramPrimeWindow::restore_write_scope() noexcept {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  if (!impl_->pinned) return false;
  if (impl_->undo) {
    impl_->world.restore_checkpoint(*impl_->undo);
    impl_->undo.reset();
    impl_->publish();
  }
  return true;
}

std::unique_ptr<QramPrimeWindow::LocalCheckpoint> QramPrimeWindow::checkpoint() {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  if (!impl_->pinned) throw std::logic_error("El punto de restauración QRAM requiere una escritura");
  return std::make_unique<Impl::LocalUndo>(*impl_);
}

}  // namespace prime_qram
