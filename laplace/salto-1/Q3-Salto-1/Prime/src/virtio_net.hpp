#pragma once

// virtio-net 1.x sobre PCI (dispositivo moderno 1AF4:1041) para la placa C06.
// Un BAR de memoria de 16 KiB lleva la configuración común, las campanas
// (notify), el ISR, la configuración del dispositivo y la tabla MSI-X; la placa
// no tiene INTx, y virtio-pci de Linux usa MSI-X. Dos colas partidas: 0 recibe
// y 1 transmite. Cada trama lleva delante la cabecera virtio_net_hdr_v1 de 12
// bytes, que aquí siempre va en cero (sin descargas de suma ni GSO).
//
// Las tramas transmitidas pasan a un UserNet (red de usuario con NAT), y las
// que este produce entran en los búferes que el invitado ofrece en la cola 0
// cuando la placa llama service(), entre ventanas del motor.

#include "pci_memory_bar.hpp"
#include "user_net.hpp"

#include <array>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <ostream>
#include <stdexcept>
#include <type_traits>
#include <vector>

namespace reverse_windows {

class VirtioNet final {
 public:
  using ReadRam = std::function<bool(std::uint64_t, std::uint8_t*, std::size_t)>;
  using WriteRam = std::function<bool(std::uint64_t, const std::uint8_t*, std::size_t)>;
  using Interrupt = std::function<bool(std::uint64_t, std::uint16_t)>;
  static constexpr unsigned pci_device = 7, bar_bytes = 0x4000, queues = 2, queue_size = 256;
  static constexpr std::uint32_t initial_bar = 0xe1300000;
  static constexpr unsigned common = 0x0000, notify = 0x1000, isr = 0x2000, device = 0x2100;
  static constexpr unsigned msix_table = 0x3000, msix_pba = 0x3800, vectors = 3, notify_multiplier = 4;
  static constexpr std::uint16_t no_vector = 0xffff;

  struct Evidence {
    std::uint64_t tx_frames = 0, rx_frames = 0, rx_waiting = 0, interrupts = 0, notifies = 0;
    std::uint64_t bad_descriptors = 0;
    std::uint8_t status = 0;
    bool msix = false;
  };

  VirtioNet(ReadRam read, WriteRam write, Interrupt irq, std::unique_ptr<UserNet> net)
      : read_(std::move(read)), write_(std::move(write)), irq_(std::move(irq)), net_(std::move(net)) {
    if (!read_ || !write_ || !irq_ || !net_) throw std::invalid_argument("virtio-net necesita DMA, MSI y red.");
    reset_device();
  }

  const Evidence& evidence() const noexcept { return evidence_; }
  UserNet& net() noexcept { return *net_; }

  bool owns(std::uint64_t address) const noexcept { return claims(address, 1); }
  bool claims(std::uint64_t start, std::size_t length) const noexcept {
    return (pci_command_ & 2) && bar_.claims(start, length);
  }

  // ------------------------------------------------------------ PCI config
  std::uint32_t config(std::uint8_t offset, unsigned width) const noexcept {
    std::uint32_t word = 0;
    switch (offset & ~3U) {
      case 0x00: word = 0x10411af4; break;
      case 0x04: word = 0x00100000 | pci_command_; break;  // capability list
      case 0x08: word = 0x02000001; break;                 // Ethernet controller, revision 1
      case 0x10: word = bar_.config(); break;
      case 0x2c: word = 0x00011af4; break;                 // subsystem: virtio network
      case 0x34: word = 0x40; break;
      // MSI-X: table and PBA in BAR0.
      case 0x40: word = 0x11 | (0x50 << 8) | ((vectors - 1U) << 16) | (msix_mask_ ? 1U << 30 : 0) |
                        (msix_enabled_ ? 1U << 31 : 0); break;
      case 0x44: word = msix_table; break;
      case 0x48: word = msix_pba; break;
      // virtio_pci_cap: vendor 09, next, length, cfg_type, bar, padding, offset, length.
      case 0x50: word = cap(0x60, 16, 1); break;
      case 0x54: word = 0; break;
      case 0x58: word = common; break;
      case 0x5c: word = 0x38; break;
      case 0x60: word = cap(0x74, 20, 2); break;
      case 0x64: word = 0; break;
      case 0x68: word = notify; break;
      case 0x6c: word = queues * notify_multiplier; break;
      case 0x70: word = notify_multiplier; break;
      case 0x74: word = cap(0x84, 16, 3); break;
      case 0x78: word = 0; break;
      case 0x7c: word = isr; break;
      case 0x80: word = 4; break;
      case 0x84: word = cap(0x00, 16, 4); break;
      case 0x88: word = 0; break;
      case 0x8c: word = device; break;
      case 0x90: word = 12; break;
    }
    return extract(word, offset, width);
  }

  void set_config(std::uint8_t offset, unsigned width, std::uint32_t value) noexcept {
    if (width != 1 && width != 2 && width != 4) return;
    switch (offset & ~3U) {
      case 0x04: pci_command_ = merge(pci_command_, offset, width, value) & 0x0406; break;
      case 0x10: if (!(pci_command_ & 2)) bar_.write(offset, width, value); break;
      case 0x40: {
        const auto word = merge(config(0x40, 4), offset, width, value);
        msix_enabled_ = (word >> 31) & 1U;
        msix_mask_ = (word >> 30) & 1U;
        break;
      }
    }
  }

  void reset() noexcept {
    bar_ = PciMemoryBar<bar_bytes>(initial_bar);
    pci_command_ = 0;
    msix_enabled_ = msix_mask_ = false;
    for (auto& entry : msix_) entry = {0, 0, 0, 1};
    pending_ = 0;
    reset_device();
  }

  // ------------------------------------------------------------ MMIO
  std::uint64_t read_mmio(std::uint64_t address, unsigned width) const noexcept {
    const auto offset = address - bar_.address();
    std::uint64_t value = 0;
    for (unsigned i = 0; i < width && i < 8; ++i) value |= std::uint64_t(read_byte(offset + i)) << (8 * i);
    if (offset >= isr && offset < isr + 4) isr_ = 0;  // reading the ISR acknowledges it
    return value;
  }

  void write_mmio(std::uint64_t address, unsigned width, std::uint64_t value) {
    const auto offset = address - bar_.address();
    if (offset >= notify && offset < notify + queues * notify_multiplier) {
      ++evidence_.notifies;
      const auto queue = unsigned((offset - notify) / notify_multiplier);
      if (queue == 1) transmit();
      else receive();
      return;
    }
    for (unsigned i = 0; i < width && i < 8; ++i) write_byte(offset + i, std::uint8_t(value >> (8 * i)));
  }

  // Between engine windows: host sockets, frames for the guest, interrupts.
  void service() {
    net_->poll();
    receive();
    deliver();
  }

  void write_json(std::ostream& out) const {
    out << "{\"device\":\"virtio-net 1af4:1041\",\"status\":" << unsigned(status_)
        << ",\"msix\":" << (msix_enabled_ ? "true" : "false") << ",\"tx_frames\":" << evidence_.tx_frames
        << ",\"rx_frames\":" << evidence_.rx_frames << ",\"interrupts\":" << evidence_.interrupts
        << ",\"notifies\":" << evidence_.notifies << ",\"bad_descriptors\":" << evidence_.bad_descriptors
        << ",\"net\":";
    net_->write_json(out);
    out << '}';
  }

 private:
  struct Queue {
    std::uint16_t size = queue_size, vector = no_vector, enable = 0;
    std::uint16_t ring() const noexcept {
      return size && size <= queue_size && !(size & (size - 1)) ? size : queue_size;
    }
    std::uint64_t desc = 0, driver = 0, device = 0;
    std::uint16_t last_avail = 0, used_idx = 0;
  };

  ReadRam read_;
  WriteRam write_;
  Interrupt irq_;
  std::unique_ptr<UserNet> net_;
  Evidence evidence_;
  PciMemoryBar<bar_bytes> bar_{initial_bar};
  std::uint32_t pci_command_ = 0;
  bool msix_enabled_ = false, msix_mask_ = false;
  std::array<std::array<std::uint32_t, 4>, vectors> msix_{};
  std::uint32_t pending_ = 0;
  // Common configuration.
  std::uint32_t device_feature_select_ = 0, driver_feature_select_ = 0;
  std::uint64_t driver_features_ = 0;
  std::uint16_t msix_config_ = no_vector, queue_select_ = 0;
  std::uint8_t status_ = 0, generation_ = 0;
  mutable std::uint8_t isr_ = 0;
  std::array<Queue, queues> queue_{};
  std::vector<std::uint8_t> frame_;

  static constexpr std::uint64_t kFeatures = (1ULL << 32) |  // VIRTIO_F_VERSION_1
                                             (1ULL << 5) |   // VIRTIO_NET_F_MAC
                                             (1ULL << 16);   // VIRTIO_NET_F_STATUS

  static std::uint32_t cap(unsigned next, unsigned length, unsigned type) noexcept {
    return 0x09U | (next << 8) | (length << 16) | (type << 24);
  }
  static std::uint32_t extract(std::uint32_t word, unsigned offset, unsigned width) noexcept {
    const auto shift = (offset & 3U) * 8;
    return width >= 4 ? word : (word >> shift) & ((1U << (8 * width)) - 1U);
  }
  static std::uint32_t merge(std::uint32_t old, unsigned offset, unsigned width, std::uint32_t value) noexcept {
    if (width >= 4) return value;
    const auto shift = (offset & 3U) * 8;
    const auto mask = ((1U << (8 * width)) - 1U) << shift;
    return (old & ~mask) | ((value << shift) & mask);
  }

  void reset_device() noexcept {
    device_feature_select_ = driver_feature_select_ = 0;
    driver_features_ = 0;
    msix_config_ = no_vector;
    queue_select_ = 0;
    status_ = 0;
    isr_ = 0;
    for (auto& q : queue_) q = Queue{};
  }

  bool ready() const noexcept { return (status_ & 4) && !(status_ & 0x40); }  // DRIVER_OK, not NEEDS_RESET

  // Byte-granular register file, so 8-, 16-, 32- and 64-bit accesses all work.
  std::uint8_t read_byte(std::uint64_t offset) const noexcept {
    if (offset < 0x38) {
      const auto& q = queue_[queue_select_ < queues ? queue_select_ : 0];
      const bool valid = queue_select_ < queues;
      std::array<std::uint8_t, 0x38> c{};
      const auto put = [&](unsigned at, std::uint64_t v, unsigned n) {
        for (unsigned i = 0; i < n; ++i) c[at + i] = std::uint8_t(v >> (8 * i));
      };
      put(0x00, device_feature_select_, 4);
      put(0x04, device_feature_select_ < 2 ? std::uint32_t(kFeatures >> (32 * device_feature_select_)) : 0, 4);
      put(0x08, driver_feature_select_, 4);
      put(0x0c, driver_feature_select_ < 2 ? std::uint32_t(driver_features_ >> (32 * driver_feature_select_)) : 0, 4);
      put(0x10, msix_config_ < vectors ? msix_config_ : no_vector, 2);
      put(0x12, queues, 2);
      put(0x14, status_, 1);
      put(0x15, generation_, 1);
      put(0x16, queue_select_, 2);
      put(0x18, valid ? q.size : 0, 2);
      put(0x1a, valid && q.vector < vectors ? q.vector : no_vector, 2);
      put(0x1c, valid ? q.enable : 0, 2);
      put(0x1e, valid ? queue_select_ : 0, 2);  // queue_notify_off
      put(0x20, valid ? q.desc : 0, 8);
      put(0x28, valid ? q.driver : 0, 8);
      put(0x30, valid ? q.device : 0, 8);
      return c[offset];
    }
    if (offset >= isr && offset < isr + 4) return offset == isr ? isr_ : 0;
    if (offset >= device && offset < device + 12) {
      const auto at = offset - device;
      if (at < 6) return UserNet::kGuestMac[at];
      if (at == 6) return 1;  // VIRTIO_NET_S_LINK_UP
      if (at == 8) return 1;  // max_virtqueue_pairs
      if (at == 10) return 0xdc;  // mtu 1500 (0x05dc)
      if (at == 11) return 0x05;
      return 0;
    }
    if (offset >= msix_table && offset < msix_table + vectors * 16) {
      const auto at = offset - msix_table;
      return std::uint8_t(msix_[at / 16][(at % 16) / 4] >> (8 * (at % 4)));
    }
    if (offset >= msix_pba && offset < msix_pba + 8) return std::uint8_t(pending_ >> (8 * (offset - msix_pba)));
    return 0;
  }

  void write_byte(std::uint64_t offset, std::uint8_t b) {
    const auto set = [&](auto& field, unsigned base) {
      using T = std::remove_reference_t<decltype(field)>;
      const auto shift = unsigned(offset - base) * 8;
      field = T((field & ~(T(0xff) << shift)) | (T(b) << shift));
    };
    auto* q = queue_select_ < queues ? &queue_[queue_select_] : nullptr;
    if (offset < 0x04) { set(device_feature_select_, 0x00); return; }
    if (offset >= 0x08 && offset < 0x0c) { set(driver_feature_select_, 0x08); return; }
    if (offset >= 0x0c && offset < 0x10) {
      if (driver_feature_select_ < 2) {
        auto word = std::uint32_t(driver_features_ >> (32 * driver_feature_select_));
        set(word, 0x0c);
        const auto shift = 32 * driver_feature_select_;
        driver_features_ = (driver_features_ & ~(0xffffffffULL << shift)) | (std::uint64_t(word) << shift);
        driver_features_ &= kFeatures;
      }
      return;
    }
    if (offset >= 0x10 && offset < 0x12) { set(msix_config_, 0x10); return; }
    if (offset == 0x14) {
      if (!b) { reset_device(); return; }
      status_ = b;
      if ((b & 8) && !(driver_features_ & (1ULL << 32))) status_ &= std::uint8_t(~8U);  // FEATURES_OK refused
      return;
    }
    if (offset >= 0x16 && offset < 0x18) { set(queue_select_, 0x16); return; }
    if (!q) return;
    // 16-bit fields arrive one byte at a time: keep them raw and judge them
    // when used, or a half-written value would be thrown away.
    if (offset >= 0x18 && offset < 0x1a) { set(q->size, 0x18); return; }
    if (offset >= 0x1a && offset < 0x1c) { set(q->vector, 0x1a); return; }
    if (offset >= 0x1c && offset < 0x1e) { set(q->enable, 0x1c); return; }
    if (offset >= 0x20 && offset < 0x28) { set(q->desc, 0x20); return; }
    if (offset >= 0x28 && offset < 0x30) { set(q->driver, 0x28); return; }
    if (offset >= 0x30 && offset < 0x38) { set(q->device, 0x30); return; }
    if (offset >= msix_table && offset < msix_table + vectors * 16) {
      const auto at = offset - msix_table;
      auto& word = msix_[at / 16][(at % 16) / 4];
      const auto shift = unsigned(at % 4) * 8;
      word = (word & ~(0xffU << shift)) | (std::uint32_t(b) << shift);
      return;
    }
  }

  std::uint16_t ram16(std::uint64_t address) const {
    std::uint8_t b[2] = {};
    read_(address, b, 2);
    return std::uint16_t(b[0] | b[1] << 8);
  }
  void put_ram16(std::uint64_t address, std::uint16_t v) { const std::uint8_t b[2] = {std::uint8_t(v), std::uint8_t(v >> 8)}; write_(address, b, 2); }

  struct Descriptor { std::uint64_t addr; std::uint32_t len; std::uint16_t flags, next; };
  bool descriptor(const Queue& q, std::uint16_t index, Descriptor& d) const {
    if (index >= q.ring()) return false;
    std::uint8_t raw[16];
    if (!read_(q.desc + 16ULL * index, raw, 16)) return false;
    std::memcpy(&d.addr, raw, 8);
    std::memcpy(&d.len, raw + 8, 4);
    std::memcpy(&d.flags, raw + 12, 2);
    std::memcpy(&d.next, raw + 14, 2);
    return true;
  }

  void used(Queue& q, unsigned index, std::uint16_t head, std::uint32_t length) {
    std::uint8_t element[8];
    const std::uint32_t id = head;
    std::memcpy(element, &id, 4);
    std::memcpy(element + 4, &length, 4);
    write_(q.device + 4 + 8ULL * (q.used_idx % q.ring()), element, 8);
    ++q.used_idx;
    put_ram16(q.device + 2, q.used_idx);
    // The driver can ask not to be interrupted (VIRTQ_AVAIL_F_NO_INTERRUPT).
    if (!(ram16(q.driver) & 1)) raise(index);
  }

  void raise(unsigned queue) {
    isr_ |= 1;
    const auto vector = queue_[queue].vector;
    if (vector < vectors) pending_ |= 1U << vector;
  }

  void deliver() {
    if (!msix_enabled_ || msix_mask_) return;
    for (unsigned i = 0; i < vectors; ++i) {
      const auto bit = 1U << i;
      if (!(pending_ & bit) || (msix_[i][3] & 1U)) continue;
      const auto address = msix_[i][0] | (std::uint64_t(msix_[i][1]) << 32);
      if (irq_(address, std::uint16_t(msix_[i][2]))) { pending_ &= ~bit; ++evidence_.interrupts; }
    }
  }

  // Queue 1: gather each chain, drop the 12-byte header, hand the frame over.
  void transmit() {
    auto& q = queue_[1];
    if (!ready() || !q.enable) return;
    const auto avail = ram16(q.driver + 2);
    while (q.last_avail != avail) {
      const auto head = ram16(q.driver + 4 + 2ULL * (q.last_avail % q.ring()));
      ++q.last_avail;
      frame_.clear();
      Descriptor d{};
      auto index = head;
      for (unsigned hops = 0; hops < q.ring(); ++hops) {
        if (!descriptor(q, index, d) || d.len > 65536) { ++evidence_.bad_descriptors; break; }
        const auto at = frame_.size();
        frame_.resize(at + d.len);
        if (!read_(d.addr, frame_.data() + at, d.len)) { ++evidence_.bad_descriptors; frame_.clear(); break; }
        if (!(d.flags & 1)) break;
        index = d.next;
      }
      if (frame_.size() > 12) {
        net_->from_guest(frame_.data() + 12, frame_.size() - 12);
        ++evidence_.tx_frames;
      }
      used(q, 1, head, 0);
    }
    receive();  // replies such as ARP are ready at once
    deliver();
  }

  // Queue 0: one received frame per offered chain (no MRG_RXBUF).
  void receive() {
    auto& q = queue_[0];
    if (!ready() || !q.enable) return;
    UserNet::Frame frame;
    while (net_->has_output()) {
      const auto avail = ram16(q.driver + 2);
      if (q.last_avail == avail) { ++evidence_.rx_waiting; break; }
      if (!net_->take(frame)) break;
      const auto head = ram16(q.driver + 4 + 2ULL * (q.last_avail % q.ring()));
      ++q.last_avail;
      std::array<std::uint8_t, 12> header{};
      header[10] = 1;  // num_buffers
      std::size_t written = 0;
      const auto total = header.size() + frame.size();
      Descriptor d{};
      auto index = head;
      for (unsigned hops = 0; hops < q.ring() && written < total; ++hops) {
        if (!descriptor(q, index, d) || !(d.flags & 2)) { ++evidence_.bad_descriptors; break; }
        std::size_t room = d.len, at = 0;
        while (room && written < total) {
          const auto piece = std::min<std::size_t>(room, total - written);
          const std::uint8_t* source = written < header.size() ? header.data() + written : frame.data() + (written - header.size());
          const auto limit = written < header.size() ? header.size() - written : total - written;
          const auto n = std::min(piece, limit);
          write_(d.addr + at, source, n);
          written += n; at += n; room -= n;
        }
        if (!(d.flags & 1)) break;
        index = d.next;
      }
      ++evidence_.rx_frames;
      used(q, 0, head, std::uint32_t(written));
    }
  }
};

}  // namespace reverse_windows
