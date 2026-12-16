#pragma once

// virtio-snd 1.x sobre PCI (dispositivo moderno 1AF4:1059) para la placa C06.
// Igual que virtio-net: un BAR de 16 KiB con configuración común, campanas,
// ISR, configuración del dispositivo y tabla MSI-X, sin INTx. Cuatro colas:
// 0 control, 1 eventos, 2 reproducción (tx) y 3 captura (rx).
//
// Ofrece un solo flujo de salida: U8 o S16, de 8 000 a 48 000 Hz, mono o
// estéreo. Cada mensaje de la cola tx es un periodo del búfer del invitado; el
// dispositivo lo copia a un anillo (AudioRing) y lo devuelve, y así el
// invitado cree que ya sonó. El anillo es pequeño (unos 80 ms), y lo vacía
// quien reproduce de verdad (AudioTrack en Android, a ritmo real), así que el
// ritmo del invitado lo marca el reloj de audio del teléfono.

#include "pci_memory_bar.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <array>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <ostream>
#include <stdexcept>
#include <type_traits>
#include <vector>

namespace reverse_windows {

// PCM bytes on their way from the guest to the host's speaker. The device
// fills it from the engine thread; the player empties it from its own.
class AudioRing final {
 public:
  struct Format {
    unsigned rate = 48000, channels = 2, bits = 16;
    std::uint32_t generation = 0;  // changes whenever the format does
  };

  Format format() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return format_;
  }

  // The speaker can park on the ring without holding the board mutex.
  // Format and PCM are acquired atomically so that reconfiguration cannot
  // feed samples to a track opened with the previous generation.
  std::size_t consume(std::uint8_t* out,std::size_t max,Format& format,
                      std::chrono::milliseconds wait) {
    std::unique_lock<std::mutex> lock(mutex_);
    if (!size_ && wait.count()>0)
      ready_.wait_for(lock,wait,[this]{return size_!=0;});
    format=format_;
    const auto n=std::min(max,size_);
    if (!n) return 0;
    const auto first=std::min(n,data_.size()-head_);
    std::memcpy(out,data_.data()+head_,first);
    if(first<n) std::memcpy(out+first,data_.data(),n-first);
    head_=(head_+n)%data_.size();
    size_-=n;
    taken_+=n;
    return n;
  }
  std::size_t take(std::uint8_t* out,std::size_t max) {
    Format f;
    return consume(out,max,f,std::chrono::milliseconds(0));
  }

  std::uint64_t taken() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return taken_;
  }

  // Device side.
  void configure(unsigned rate, unsigned channels, unsigned bits, std::size_t capacity) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (format_.rate != rate || format_.channels != channels || format_.bits != bits ||
        data_.size() != capacity) {
      format_.rate = rate; format_.channels = channels; format_.bits = bits;
      ++format_.generation;
      data_.assign(capacity, 0);
      head_ = size_ = 0;
    }
  }
  std::size_t room() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return data_.size() - size_;
  }
  std::size_t queued() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return size_;
  }
  void put(const std::uint8_t* in, std::size_t n) {
    std::lock_guard<std::mutex> lock(mutex_);
    n = std::min(n, data_.size() - size_);
    if(!n) return;
    const auto start=(head_+size_)%data_.size();
    const auto first=std::min(n,data_.size()-start);
    std::memcpy(data_.data()+start,in,first);
    if(first<n) std::memcpy(data_.data(),in+first,n-first);
    const bool wake=!size_;
    size_ += n;
    if(wake) ready_.notify_one();
    put_ += n;
  }
  std::uint64_t put_total() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return put_;
  }

 private:
  mutable std::mutex mutex_;
  std::condition_variable ready_;
  Format format_;
  std::vector<std::uint8_t> data_;
  std::size_t head_ = 0, size_ = 0;
  std::uint64_t taken_ = 0, put_ = 0;
};

class VirtioSound final {
 public:
  using ReadRam = std::function<bool(std::uint64_t, std::uint8_t*, std::size_t)>;
  using WriteRam = std::function<bool(std::uint64_t, const std::uint8_t*, std::size_t)>;
  using Interrupt = std::function<bool(std::uint64_t, std::uint16_t)>;
  static constexpr unsigned pci_device = 8, bar_bytes = 0x4000, queues = 4, queue_size = 256;
  static constexpr std::uint32_t initial_bar = 0xe1400000;
  static constexpr unsigned common = 0x0000, notify = 0x1000, isr = 0x2000, device = 0x2100;
  static constexpr unsigned msix_table = 0x3000, msix_pba = 0x3800, vectors = 5, notify_multiplier = 4;
  static constexpr std::uint16_t no_vector = 0xffff;

  struct Evidence {
    std::uint64_t control = 0, periods = 0, bytes = 0, interrupts = 0, notifies = 0, bad_descriptors = 0;
    std::uint64_t starts = 0, stops = 0, refused = 0;
    std::uint8_t status = 0;
  };

  VirtioSound(ReadRam read, WriteRam write, Interrupt irq, std::shared_ptr<AudioRing> ring)
      : read_(std::move(read)), write_(std::move(write)), irq_(std::move(irq)), ring_(std::move(ring)) {
    if (!read_ || !write_ || !irq_ || !ring_) throw std::invalid_argument("virtio-snd necesita DMA, MSI y salida.");
    reset_device();
  }

  const Evidence& evidence() const noexcept { return evidence_; }
  AudioRing& ring() noexcept { return *ring_; }

  bool owns(std::uint64_t address) const noexcept { return claims(address, 1); }
  bool claims(std::uint64_t start, std::size_t length) const noexcept {
    return (pci_command_ & 2) && bar_.claims(start, length);
  }

  // ------------------------------------------------------------ PCI config
  std::uint32_t config(std::uint8_t offset, unsigned width) const noexcept {
    std::uint32_t word = 0;
    switch (offset & ~3U) {
      case 0x00: word = 0x10591af4; break;
      case 0x04: word = 0x00100000 | pci_command_; break;
      case 0x08: word = 0x04010001; break;  // multimedia audio, revision 1
      case 0x10: word = bar_.config(); break;
      case 0x2c: word = 0x00191af4; break;
      case 0x34: word = 0x40; break;
      case 0x40: word = 0x11 | (0x50 << 8) | ((vectors - 1U) << 16) | (msix_mask_ ? 1U << 30 : 0) |
                        (msix_enabled_ ? 1U << 31 : 0); break;
      case 0x44: word = msix_table; break;
      case 0x48: word = msix_pba; break;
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
      case 0x90: word = 16; break;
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
    if (offset >= isr && offset < isr + 4) isr_ = 0;
    return value;
  }

  void write_mmio(std::uint64_t address, unsigned width, std::uint64_t value) {
    const auto offset = address - bar_.address();
    if (offset >= notify && offset < notify + queues * notify_multiplier) {
      ++evidence_.notifies;
      const auto queue = unsigned((offset - notify) / notify_multiplier);
      if (queue == 0) control();
      else if (queue == 2) transmit();
      else if (queue == 3) capture();
      deliver();
      return;
    }
    for (unsigned i = 0; i < width && i < 8; ++i) write_byte(offset + i, std::uint8_t(value >> (8 * i)));
  }

  // Between engine windows: periods into the ring as it empties, interrupts.
  void service() {
    pump();
    deliver();
  }

  void write_json(std::ostream& out) const {
    const auto f = ring_->format();
    out << "{\"device\":\"virtio-snd 1af4:1059\",\"status\":" << unsigned(status_)
        << ",\"msix\":" << (msix_enabled_ ? "true" : "false") << ",\"state\":\"" << state_name() << '"'
        << ",\"rate\":" << f.rate << ",\"channels\":" << f.channels << ",\"bits\":" << f.bits
        << ",\"control\":" << evidence_.control << ",\"periods\":" << evidence_.periods
        << ",\"bytes\":" << evidence_.bytes << ",\"played\":" << ring_->taken()
        << ",\"starts\":" << evidence_.starts << ",\"stops\":" << evidence_.stops
        << ",\"refused\":" << evidence_.refused << ",\"interrupts\":" << evidence_.interrupts
        << ",\"notifies\":" << evidence_.notifies << ",\"bad_descriptors\":" << evidence_.bad_descriptors << '}';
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
  struct Segment { std::uint64_t addr; std::uint32_t len; };
  struct Chain {
    std::uint16_t head = 0;
    std::vector<Segment> in, out;  // device-readable, device-writable
    std::size_t in_bytes = 0, out_bytes = 0;
    bool ok = true;
  };
  enum class State { Idle, Set, Prepared, Running, Stopped };

  ReadRam read_;
  WriteRam write_;
  Interrupt irq_;
  std::shared_ptr<AudioRing> ring_;
  Evidence evidence_;
  PciMemoryBar<bar_bytes> bar_{initial_bar};
  std::uint32_t pci_command_ = 0;
  bool msix_enabled_ = false, msix_mask_ = false;
  std::array<std::array<std::uint32_t, 4>, vectors> msix_{};
  std::uint32_t pending_ = 0;
  std::uint32_t device_feature_select_ = 0, driver_feature_select_ = 0;
  std::uint64_t driver_features_ = 0;
  std::uint16_t msix_config_ = no_vector, queue_select_ = 0;
  std::uint8_t status_ = 0, generation_ = 0;
  mutable std::uint8_t isr_ = 0;
  std::array<Queue, queues> queue_{};
  // The one output stream.
  State state_ = State::Idle;
  unsigned rate_ = 48000, channels_ = 2, bits_ = 16;
  std::uint32_t period_bytes_ = 0;
  std::deque<Chain> periods_;
  std::vector<std::uint8_t> scratch_;

  static constexpr std::uint64_t kFeatures = 1ULL << 32;  // VIRTIO_F_VERSION_1
  static constexpr std::uint32_t kOk = 0x8000, kBadMsg = 0x8001, kNotSupp = 0x8002, kIoErr = 0x8003;
  // virtio-snd rate indexes 1..7 → Hz.
  static constexpr std::array<unsigned, 8> kRates{5512, 8000, 11025, 16000, 22050, 32000, 44100, 48000};
  static constexpr std::uint64_t kRateBits = 0xfe;                       // 8000 … 48000
  static constexpr std::uint64_t kFormatBits = (1ULL << 4) | (1ULL << 5);  // U8, S16

  const char* state_name() const noexcept {
    switch (state_) {
      case State::Idle: return "idle";
      case State::Set: return "set";
      case State::Prepared: return "prepared";
      case State::Running: return "running";
      case State::Stopped: return "stopped";
    }
    return "?";
  }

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
  static std::uint32_t le32(const std::uint8_t* p) noexcept {
    return std::uint32_t(p[0]) | std::uint32_t(p[1]) << 8 | std::uint32_t(p[2]) << 16 | std::uint32_t(p[3]) << 24;
  }
  static void put32(std::uint8_t* p, std::uint32_t v) noexcept {
    for (int i = 0; i < 4; ++i) p[i] = std::uint8_t(v >> (8 * i));
  }

  void reset_device() noexcept {
    device_feature_select_ = driver_feature_select_ = 0;
    driver_features_ = 0;
    msix_config_ = no_vector;
    queue_select_ = 0;
    status_ = 0;
    isr_ = 0;
    for (auto& q : queue_) q = Queue{};
    periods_.clear();
    state_ = State::Idle;
  }

  bool ready() const noexcept { return (status_ & 4) && !(status_ & 0x40); }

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
      put(0x1e, valid ? queue_select_ : 0, 2);
      put(0x20, valid ? q.desc : 0, 8);
      put(0x28, valid ? q.driver : 0, 8);
      put(0x30, valid ? q.device : 0, 8);
      return c[offset];
    }
    if (offset >= isr && offset < isr + 4) return offset == isr ? isr_ : 0;
    if (offset >= device && offset < device + 16) {
      const auto at = offset - device;
      return at == 4 ? 1 : 0;  // jacks 0, streams 1, chmaps 0, controls 0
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
      if ((b & 8) && !(driver_features_ & (1ULL << 32))) status_ &= std::uint8_t(~8U);
      return;
    }
    if (offset >= 0x16 && offset < 0x18) { set(queue_select_, 0x16); return; }
    if (!q) return;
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
    }
  }

  std::uint16_t ram16(std::uint64_t address) const {
    std::uint8_t b[2] = {};
    read_(address, b, 2);
    return std::uint16_t(b[0] | b[1] << 8);
  }
  void put_ram16(std::uint64_t address, std::uint16_t v) {
    const std::uint8_t b[2] = {std::uint8_t(v), std::uint8_t(v >> 8)};
    write_(address, b, 2);
  }

  // Takes the next chain the driver offered on queue `index`.
  bool next_chain(unsigned index, Chain& chain) {
    auto& q = queue_[index];
    if (!ready() || !q.enable) return false;
    if (q.last_avail == ram16(q.driver + 2)) return false;
    chain = Chain{};
    chain.head = ram16(q.driver + 4 + 2ULL * (q.last_avail % q.ring()));
    ++q.last_avail;
    auto at = chain.head;
    for (unsigned hops = 0; hops < q.ring(); ++hops) {
      std::uint8_t raw[16];
      if (at >= q.ring() || !read_(q.desc + 16ULL * at, raw, 16)) { chain.ok = false; break; }
      Segment s{};
      std::memcpy(&s.addr, raw, 8);
      std::memcpy(&s.len, raw + 8, 4);
      std::uint16_t flags = 0, next = 0;
      std::memcpy(&flags, raw + 12, 2);
      std::memcpy(&next, raw + 14, 2);
      if (s.len > (1U << 20)) { chain.ok = false; break; }
      if (flags & 2) { chain.out.push_back(s); chain.out_bytes += s.len; }
      else { chain.in.push_back(s); chain.in_bytes += s.len; }
      if (!(flags & 1)) break;
      at = next;
    }
    if (!chain.ok) ++evidence_.bad_descriptors;
    return true;
  }

  // Readable bytes [from, from+n) of the chain.
  bool gather(const Chain& chain, std::size_t from, std::uint8_t* out, std::size_t n) const {
    std::size_t at = 0;
    for (const auto& s : chain.in) {
      if (!n) break;
      if (from < at + s.len) {
        const auto skip = from - at;
        const auto take = std::min<std::size_t>(s.len - skip, n);
        if (!read_(s.addr + skip, out, take)) return false;
        out += take; from += take; n -= take;
      }
      at += s.len;
    }
    return n == 0;
  }

  std::uint32_t scatter(const Chain& chain, const std::uint8_t* in, std::size_t n) {
    std::size_t written = 0;
    for (const auto& s : chain.out) {
      if (written >= n) break;
      const auto take = std::min<std::size_t>(s.len, n - written);
      write_(s.addr, in + written, take);
      written += take;
    }
    return std::uint32_t(written);
  }

  void used(unsigned index, std::uint16_t head, std::uint32_t length) {
    auto& q = queue_[index];
    std::uint8_t element[8];
    const std::uint32_t id = head;
    std::memcpy(element, &id, 4);
    std::memcpy(element + 4, &length, 4);
    write_(q.device + 4 + 8ULL * (q.used_idx % q.ring()), element, 8);
    ++q.used_idx;
    put_ram16(q.device + 2, q.used_idx);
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

  // ------------------------------------------------------------ control queue
  void control() {
    static const bool trace = std::getenv("VIRTIO_SND_TRACE") != nullptr;
    Chain chain;
    while (next_chain(0, chain)) {
      ++evidence_.control;
      std::vector<std::uint8_t> reply(4, 0);
      // answer() may grow reply (PCM_INFO appends), so the status is written
      // only after it returns: reply.data() taken first would dangle.
      const auto status = chain.ok ? answer(chain, reply) : kBadMsg;
      put32(reply.data(), status);
      const auto written = scatter(chain, reply.data(), reply.size());
      if (trace) {
        std::uint8_t head[16] = {};
        gather(chain, 0, head, std::min<std::size_t>(chain.in_bytes, sizeof head));
        std::fprintf(stderr, "[snd] ctl ok=%d in=%zu/%zu out=%zu/%zu req=", int(chain.ok), chain.in.size(),
                     chain.in_bytes, chain.out.size(), chain.out_bytes);
        for (auto b : head) std::fprintf(stderr, "%02x", b);
        std::fprintf(stderr, " status=%08x written=%u\n", le32(reply.data()), written);
      }
      used(0, chain.head, written);
    }
  }

  std::uint32_t answer(const Chain& chain, std::vector<std::uint8_t>& reply) {
    std::array<std::uint8_t, 24> request{};
    const auto size = std::min<std::size_t>(chain.in_bytes, request.size());
    if (size < 4 || !gather(chain, 0, request.data(), size)) return kBadMsg;
    const auto code = le32(request.data());
    if (code == 0x0100) {  // PCM_INFO
      if (size < 16) return kBadMsg;
      const auto start = le32(request.data() + 4), count = le32(request.data() + 8),
                 item = le32(request.data() + 12);
      if (start + std::uint64_t(count) > 1 || item < 32 || item > 256) return kBadMsg;
      for (std::uint32_t i = 0; i < count; ++i) {
        std::vector<std::uint8_t> info(item, 0);
        // hda_fn_nid 0, features 0
        for (int b = 0; b < 8; ++b) info[8 + b] = std::uint8_t(kFormatBits >> (8 * b));
        for (int b = 0; b < 8; ++b) info[16 + b] = std::uint8_t(kRateBits >> (8 * b));
        info[24] = 0;  // output
        info[25] = 1; info[26] = 2;
        reply.insert(reply.end(), info.begin(), info.end());
      }
      return kOk;
    }
    if (code >= 0x0101 && code <= 0x0105) {
      if (size < 8 || le32(request.data() + 4) != 0) return kBadMsg;
      switch (code) {
        case 0x0101: return set_params(request.data(), size);
        case 0x0102:  // PREPARE
          if (!period_bytes_) return kBadMsg;
          state_ = State::Prepared;
          return kOk;
        case 0x0104:  // START
          state_ = State::Running;
          ++evidence_.starts;
          pump();
          return kOk;
        case 0x0105:  // STOP: pending periods wait, as on a pause
          state_ = State::Stopped;
          ++evidence_.stops;
          return kOk;
        case 0x0103:  // RELEASE: every pending period goes back
          state_ = State::Set;
          while (!periods_.empty()) {
            finish(periods_.front(), kOk);
            periods_.pop_front();
          }
          return kOk;
      }
    }
    return kNotSupp;  // jacks, channel maps and controls: there are none
  }

  std::uint32_t set_params(const std::uint8_t* r, std::size_t size) {
    if (size < 24) return kBadMsg;
    const auto buffer = le32(r + 8), period = le32(r + 12), features = le32(r + 16);
    const unsigned channels = r[20], format = r[21], rate = r[22];
    if (features || channels < 1 || channels > 2 || format > 63 || !(kFormatBits >> format & 1) ||
        rate > 7 || !(kRateBits >> rate & 1) || !period || period > buffer) return kNotSupp;
    rate_ = kRates[rate];
    channels_ = channels;
    bits_ = format == 4 ? 8 : 16;
    period_bytes_ = period;
    // About 80 ms of sound between the guest and the speaker, and never less
    // than two periods so that one always fits.
    const std::size_t frame = channels_ * (bits_ / 8);
    const std::size_t capacity = std::max<std::size_t>(2ULL * period, rate_ * frame * 80 / 1000);
    ring_->configure(rate_, channels_, bits_, capacity);
    state_ = State::Set;
    return kOk;
  }

  // ------------------------------------------------------------ PCM data
  void transmit() {
    Chain chain;
    while (next_chain(2, chain)) {
      if (!chain.ok || chain.in_bytes < 4 || chain.out_bytes < 8) { finish(chain, kBadMsg); continue; }
      periods_.push_back(std::move(chain));
    }
    pump();
  }

  void capture() {  // there is no input stream
    Chain chain;
    while (next_chain(3, chain)) finish(chain, kNotSupp, 3);
  }

  void finish(const Chain& chain, std::uint32_t status, unsigned index = 2) {
    std::uint8_t reply[8];
    put32(reply, status);
    put32(reply + 4, std::uint32_t(ring_->queued()));
    if (status != kOk) ++evidence_.refused;
    used(index, chain.head, scatter(chain, reply, sizeof reply));
  }

  // While running, each period that fits in the ring goes in and back.
  void pump() {
    while (state_ == State::Running && !periods_.empty()) {
      const auto& chain = periods_.front();
      const auto bytes = chain.in_bytes - 4;
      if (bytes > ring_->room()) break;
      scratch_.resize(bytes);
      if (gather(chain, 4, scratch_.data(), bytes)) {
        ring_->put(scratch_.data(), bytes);
        evidence_.bytes += bytes;
        ++evidence_.periods;
        finish(chain, kOk);
      } else {
        finish(chain, kIoErr);
      }
      periods_.pop_front();
    }
  }
};

}  // namespace reverse_windows
