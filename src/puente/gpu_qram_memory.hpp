#pragma once
// Puente gráfico · Paso 1: memoria de la GPU sobre QRAM (SparseRam de Mundo X).
//
// La GPU del juego ve un espacio lógico grande (p. ej. 16 GiB). Detrás:
//   1. páginas cero y páginas que repiten un patrón de 8 bytes → una regla, sin bytes físicos;
//   2. páginas con datos reales → RAM del teléfono, dentro de un presupuesto físico;
//   3. lo que no cabe → se derrama al respaldo (QSSD) y vuelve al leerse.
// Solo se materializa lo que el Adreno va a tocar (materialize).
#include "sparse_ram.hpp"

#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <stdexcept>
#include <vector>

namespace reverse_windows::puente {

class GpuQramMemory {
 public:
  using Ram = cosmic_pc::SparseRam;
  static constexpr std::uint64_t kPage = Ram::kPageSize;

  struct Report {
    std::uint64_t logical_bytes;     // espacio que ve el juego
    std::uint64_t allocated_bytes;   // lo que el juego reservó
    std::uint64_t physical_bytes;    // RAM real usada por las páginas
    std::uint64_t spilled_bytes;     // derramado al respaldo (QSSD)
    std::size_t rule_pages;          // páginas descritas por regla
    std::size_t dense_pages;         // páginas con datos reales en RAM
    std::uint64_t materialized_bytes;  // entregado al Adreno
    std::uint64_t imported_bytes;      // compartido con la CPU sin copiar
  };

  // Memoria propia de la GPU (espacio lógico separado).
  GpuQramMemory(std::uint64_t logical_bytes, std::uint64_t physical_budget,
                std::unique_ptr<Ram::PageBacking> spill = {})
      : GpuQramMemory(std::make_shared<Ram>(logical_bytes, physical_budget), 0, logical_bytes) {
    if (spill) ram_->attach_page_backing(std::move(spill), Ram::BackingCachePolicy::Adaptive);
  }

  // Memoria unificada: la GPU reserva dentro de la misma QRAM que la CPU,
  // en la ventana [base, base + bytes). Una dirección vale lo mismo para las dos.
  GpuQramMemory(std::shared_ptr<Ram> shared, std::uint64_t base, std::uint64_t bytes)
      : owned_(std::move(shared)), ram_(owned_.get()), base_(base), logical_(base + bytes), next_(base) {
    if (!ram_ || base % kPage || bytes % kPage || logical_ < base || logical_ > ram_->size())
      throw std::invalid_argument("GpuQramMemory: ventana unificada inválida");
  }

  // Cero copias: una región que la CPU ya escribió pasa a ser recurso de la GPU tal cual.
  std::uint64_t import(std::uint64_t cpu_address, std::uint64_t bytes) {
    check(cpu_address, bytes);
    imported_ += bytes;
    return cpu_address;
  }

  // Reserva alineada a página. Las páginas nuevas valen cero: no ocupan RAM.
  std::uint64_t allocate(std::uint64_t bytes) {
    if (!bytes) throw std::invalid_argument("GpuQramMemory: reserva vacía");
    const auto size = (bytes + kPage - 1) / kPage * kPage;
    for (auto it = free_.begin(); it != free_.end(); ++it) {
      if (it->second < size) continue;
      const auto address = it->first, rest = it->second - size;
      free_.erase(it);
      if (rest) free_[address + size] = rest;
      live_[address] = size;
      allocated_ += size;
      return address;
    }
    if (next_ + size > logical_) throw std::length_error("GpuQramMemory: espacio lógico agotado");
    const auto address = next_;
    next_ += size;
    live_[address] = size;
    allocated_ += size;
    return address;
  }

  // Al liberar, las páginas vuelven a ser regla cero.
  void release(std::uint64_t address) {
    const auto it = live_.find(address);
    if (it == live_.end()) throw std::invalid_argument("GpuQramMemory: dirección no reservada");
    const auto size = it->second;
    for (std::uint64_t p = address; p < address + size; p += kPage) ram_->try_fill_repeating_page(p, 0);
    allocated_ -= size;
    live_.erase(it);
    free_[address] = size;
    for (auto& [base, bytes] : cache_) if (base >= address && base < address + size) bytes.clear();
  }

  void write(std::uint64_t address, const void* data, std::size_t bytes) {
    check(address, bytes);
    ram_->write_block(address, static_cast<const std::uint8_t*>(data), bytes);
    invalidate(address, bytes);
  }

  void read(std::uint64_t address, void* out, std::size_t bytes) const {
    check(address, bytes);
    ram_->read_block(address, static_cast<std::uint8_t*>(out), bytes);
  }

  // Relleno por regla: un clear de textura o buffer cuesta una regla por página, no los bytes.
  void fill(std::uint64_t address, std::uint64_t pattern8, std::size_t bytes) {
    check(address, bytes);
    std::uint64_t at = address;
    const std::uint64_t end = address + bytes;
    const auto slow = [&](std::uint64_t from, std::uint64_t to) {
      std::vector<std::uint8_t> chunk(static_cast<std::size_t>(to - from));
      for (std::size_t i = 0; i < chunk.size(); ++i)
        chunk[i] = static_cast<std::uint8_t>(pattern8 >> (8 * ((from + i) % 8)));
      ram_->write_block(from, chunk.data(), chunk.size());
    };
    const auto first_page = (at + kPage - 1) / kPage * kPage;
    if (at < first_page) { slow(at, std::min(first_page, end)); at = std::min(first_page, end); }
    for (; at + kPage <= end; at += kPage)
      if (!ram_->try_fill_repeating_page(at, pattern8)) slow(at, at + kPage);
    if (at < end) slow(at, end);
    invalidate(address, bytes);
  }

  // Entrega bytes contiguos para subirlos al Adreno; solo se paga lo observado.
  const std::uint8_t* materialize(std::uint64_t address, std::size_t bytes) {
    check(address, bytes);
    auto& view = cache_[address];
    if (view.size() != bytes) {
      view.resize(bytes);
      ram_->read_block(address, view.data(), bytes);
      materialized_ += bytes;
    }
    return view.data();
  }

  // Convierte en regla las páginas que el juego llenó con datos repetidos.
  std::size_t compact(std::size_t max_pages = SIZE_MAX) {
    return ram_->trim_zero_pages() + ram_->compact_repeating_pages(max_pages);
  }

  Report report() const {
    const auto m = ram_->metrics();
    return {ram_->size(), allocated_, m.allocated_bytes, std::uint64_t(m.spilled_pages) * kPage,
            m.pattern_pages + m.sparse_word_pages, m.allocated_pages, materialized_, imported_};
  }

 private:
  void check(std::uint64_t address, std::size_t bytes) const {
    if (address + bytes < address || address + bytes > ram_->size())
      throw std::out_of_range("GpuQramMemory: acceso fuera del espacio lógico");
  }
  void invalidate(std::uint64_t address, std::size_t bytes) {
    for (auto& [base, view] : cache_)
      if (base < address + bytes && address < base + view.size()) view.clear();
  }

  std::shared_ptr<Ram> owned_;
  Ram* ram_;
  std::uint64_t base_ = 0, logical_, next_ = 0, allocated_ = 0, materialized_ = 0, imported_ = 0;
  std::map<std::uint64_t, std::uint64_t> live_, free_;
  std::map<std::uint64_t, std::vector<std::uint8_t>> cache_;
};

}  // namespace reverse_windows::puente
