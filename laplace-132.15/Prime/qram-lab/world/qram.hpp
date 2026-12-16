#pragma once

#include "vendor/mundo_x/infinite_session.hpp"

namespace mundo_x_qram {

// A bank is an addressing view into a session that may already hold a world.
// The view owns neither a second state nor a byte array.
class Qram {
 public:
  Qram(InfiniteSession& world, std::string first_id, std::size_t cells, std::size_t word_bits = 1)
      : world_(world) {
    if (cells == 0 || cells > QramState::max_sites)
      throw std::invalid_argument("QRAM bank requires 1 to 1024 words");
    if (word_bits == 0 || word_bits > 64)
      throw std::invalid_argument("QRAM word requires 1 to 64 data qubits");
    std::size_t width = 0;
    for (auto count = cells - 1; count; count >>= 1) ++width;
    if (word_bits == 1 && cells + width + 1 > QramState::max_sites)
      throw std::length_error("QRAM bank and its registers exceed the native region limit");
    const auto digits = world.limits().max_address_digits;
    auto id = infinite_detail::canonical_address(first_id, digits);
    for (std::size_t bit = 0; bit < width; ++bit) {
      layout_.address.push_back(id);
      advance(id, digits);
    }
    layout_.bus = id;
    layout_.bus_extension.reserve(word_bits - 1);
    for (std::size_t lane = 1; lane < word_bits; ++lane) {
      advance(id, digits);
      layout_.bus_extension.push_back(id);
    }
    layout_.cells.reserve(cells);
    layout_.cell_extension.reserve(cells * (word_bits - 1));
    for (std::size_t i = 0; i < cells; ++i) {
      advance(id, digits);
      layout_.cells.push_back(id);
      for (std::size_t lane = 1; lane < word_bits; ++lane) {
        advance(id, digits);
        layout_.cell_extension.push_back(id);
      }
    }
  }

  const QramLayout& layout() const { return layout_; }
  std::size_t exchange() { return world_.exchange_qram(layout_); }

  std::size_t size_bytes() const {
    if (layout_.word_bits() % 8 != 0) throw std::logic_error("QRAM word width is not byte addressable");
    return layout_.cells.size() * (layout_.word_bits() / 8);
  }

  void read_bytes(std::size_t offset, std::uint8_t* output, std::size_t count) const {
    check_bytes(offset, count);
    if (count == 0) return;
    if (!output) throw std::invalid_argument("Null QRAM read buffer");
    world_.read_qram_bytes(layout_, offset, output, count);
  }

  void write_bytes(std::size_t offset, const std::uint8_t* input, std::size_t count) {
    check_bytes(offset, count);
    if (count == 0) return;
    if (!input) throw std::invalid_argument("Null QRAM write buffer");
    world_.write_qram_bytes(layout_, offset, input, count);
  }

 private:
  void check_bytes(std::size_t offset, std::size_t count) const {
    const auto bytes = size_bytes();
    if (offset > bytes || count > bytes - offset)
      throw std::out_of_range("QRAM byte range is outside the bank");
  }

  static void advance(std::string& id, std::size_t max_digits) {
    for (auto digit = id.rbegin(); digit != id.rend(); ++digit) {
      if (*digit != '9') {
        ++*digit;
        return;
      }
      *digit = '0';
    }
    if (id.size() == max_digits) throw std::length_error("QRAM addresses exceed the world's digit budget");
    id.insert(id.begin(), '1');
  }

  InfiniteSession& world_;
  QramLayout layout_;
};

}  // namespace mundo_x_qram
