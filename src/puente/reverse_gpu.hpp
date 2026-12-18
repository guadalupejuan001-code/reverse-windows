#pragma once
// reverseGPU · paso 2 del puente gráfico.
// La tarjeta de la máquina con puerta virtio-gpu: el kernel de Reverse Linux la reconoce con su
// driver virtio_gpu y Mesa Venus le habla Vulkan. Detrás de la puerta, todo es de la máquina:
//   · memoria de los recursos = RAM del invitado = QRAM unificada (sin copias CPU↔GPU);
//   · RESOURCE_FLUSH entrega solo el rectángulo que cambió (franjas de FramebufferWorkAuthority);
//   · carriles: cada contexto declara hasta 64 anillos (ring_idx) con su propia línea de fences,
//     y el motor 3D los atiende en paralelo.
// El motor 3D (Venus → Vulkan del Adreno) entra por la interfaz Motor3D.
#include <array>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace reverse_windows::puente {

namespace vgpu {
// Comandos y respuestas virtio-gpu (virtio 1.2, §5.7).
enum : std::uint32_t {
  GET_DISPLAY_INFO = 0x0100, RESOURCE_CREATE_2D, RESOURCE_UNREF, SET_SCANOUT, RESOURCE_FLUSH,
  TRANSFER_TO_HOST_2D, RESOURCE_ATTACH_BACKING, RESOURCE_DETACH_BACKING, GET_CAPSET_INFO,
  GET_CAPSET, GET_EDID, RESOURCE_ASSIGN_UUID, RESOURCE_CREATE_BLOB, SET_SCANOUT_BLOB,
  CTX_CREATE = 0x0200, CTX_DESTROY, CTX_ATTACH_RESOURCE, CTX_DETACH_RESOURCE, RESOURCE_CREATE_3D,
  TRANSFER_TO_HOST_3D, TRANSFER_FROM_HOST_3D, SUBMIT_3D, RESOURCE_MAP_BLOB, RESOURCE_UNMAP_BLOB,
  UPDATE_CURSOR = 0x0300, MOVE_CURSOR,
  OK_NODATA = 0x1100, OK_DISPLAY_INFO, OK_CAPSET_INFO, OK_CAPSET, OK_EDID, OK_RESOURCE_UUID, OK_MAP_INFO,
  ERR_UNSPEC = 0x1200, ERR_OUT_OF_MEMORY, ERR_INVALID_SCANOUT_ID, ERR_INVALID_RESOURCE_ID,
  ERR_INVALID_CONTEXT_ID, ERR_INVALID_PARAMETER,
};
enum : std::uint32_t { FLAG_FENCE = 1, FLAG_INFO_RING_IDX = 2 };
enum : unsigned { F_VIRGL = 0, F_EDID = 1, F_RESOURCE_UUID = 2, F_RESOURCE_BLOB = 3, F_CONTEXT_INIT = 4 };
constexpr std::uint64_t F_VERSION_1 = 1ull << 32;
enum : std::uint32_t { CAPSET_VIRGL = 1, CAPSET_VIRGL2 = 2, CAPSET_GFXSTREAM = 3, CAPSET_VENUS = 4, CAPSET_DRM = 6 };
enum : std::uint32_t { BLOB_MEM_GUEST = 1, BLOB_MEM_HOST3D = 2, BLOB_MEM_HOST3D_GUEST = 3 };
enum : std::uint32_t { MAP_CACHE_CACHED = 1 };
constexpr std::uint32_t CONTEXT_INIT_CAPSET_MASK = 0xff;
constexpr unsigned kMaxRings = 64;
}  // namespace vgpu

// Motor 3D detrás de la puerta. La versión del teléfono es Venus (virglrenderer) sobre Turnip/Adreno.
class Motor3D {
 public:
  struct Capset { std::uint32_t id, max_version, max_size; };
  virtual ~Motor3D() = default;
  virtual std::vector<Capset> capsets() = 0;
  virtual std::vector<std::uint8_t> capset(std::uint32_t id, std::uint32_t version) = 0;
  virtual bool create_context(std::uint32_t ctx, std::uint32_t capset, const std::string& name) = 0;
  virtual void destroy_context(std::uint32_t ctx) = 0;
  virtual bool submit(std::uint32_t ctx, const std::uint8_t* commands, std::size_t bytes) = 0;
  // Recurso blob: el motor devuelve el puntero anfitrión si es host-visible (nullptr si no).
  virtual bool create_blob(std::uint32_t ctx, std::uint32_t resource, std::uint32_t mem, std::uint32_t flags,
                           std::uint64_t blob_id, std::uint64_t size,
                           const std::vector<std::pair<std::uint64_t, std::uint32_t>>& guest_pages,
                           std::uint8_t** host_pointer) = 0;
  virtual void destroy_resource(std::uint32_t resource) = 0;
  // Fence en un carril (ring). El motor llama a `done` cuando la GPU real lo termina.
  virtual void fence(std::uint32_t ctx, unsigned ring, std::uint64_t id, std::function<void()> done) = 0;
  // ¿Puede la GPU escribir este recurso? Si no, nunca se revisa de vuelta hacia el invitado.
  virtual bool gpu_writable(std::uint32_t /*resource*/) { return true; }
};

// Memory: cualquier tipo con read_block(addr, uint8_t*, n) y write_block(addr, const uint8_t*, n)
// (SparseRam/QRAM o la memoria del PcMachine).
template <class Memory>
class ReverseGpu {
 public:
  static constexpr std::uint16_t kVendor = 0x1AF4, kDevice = 0x1050;          // puerta virtio-gpu
  static constexpr std::uint16_t kSubVendor = 0x1B36, kSubDevice = 0x0001;    // reverseGPU
  static constexpr std::uint32_t kBar0Bytes = 0x8000;
  static constexpr std::uint32_t kCommon = 0x0000, kIsr = 0x1000, kDeviceCfg = 0x2000, kNotify = 0x3000,
                                 kNotifyMultiplier = 4, kMsixTable = 0x4000, kMsixPba = 0x5000;
  static constexpr unsigned kQueues = 2, kQueueMax = 1024, kVectors = 3;

  struct Scanout { std::uint32_t width = 2340, height = 1080; std::uint32_t resource = 0; bool enabled = true; };
  // Rectángulo que cambió: lo que se entrega a la pantalla (solo eso).
  using Present = std::function<void(const std::uint8_t* bgra, std::uint32_t stride, std::uint32_t x,
                                     std::uint32_t y, std::uint32_t w, std::uint32_t h)>;
  using Msi = std::function<bool(std::uint32_t address, std::uint16_t data)>;

  struct Stats {
    std::uint64_t synced_to_gpu = 0, synced_to_guest = 0, sync_pages_checked = 0;
    std::uint64_t commands = 0, fences = 0, flushed_pixels = 0, skipped_pixels = 0, copied_bytes = 0,
                  submits = 0, submit_bytes = 0, interrupts = 0, errors = 0;
    std::array<std::uint64_t, vgpu::kMaxRings> ring_fences{};
  };

  ReverseGpu(Memory& ram, Msi msi, std::shared_ptr<Motor3D> motor = {}, std::uint64_t hostmem_bytes = 1ull << 30)
      : ram_(ram), msi_(std::move(msi)), motor_(std::move(motor)), hostmem_bytes_(hostmem_bytes) {
    build_config();
    reset();
  }

  // Lo que hace el firmware de la placa: deja los BAR asignados y la decodificación encendida.
  void place_bars(std::uint64_t bar0, std::uint64_t bar2) {
    for (unsigned i = 0; i < 8; ++i) { bar_byte(0x10 + i, std::uint8_t(bar0 >> (8 * i))); bar_byte(0x18 + i, std::uint8_t(bar2 >> (8 * i))); }
    cfg_[0x04] = 0x06;
  }
  // La ventana de memoria de la tarjeta pasa a ser RAM de la máquina (QRAM): la CPU del invitado
  // la lee y escribe a velocidad de RAM, sin pasar por MMIO, y la GPU usa esas mismas páginas.
  void use_machine_memory(std::uint64_t base, std::uint64_t bytes) {
    if (!bytes || (bytes & (bytes - 1)) || base % bytes) throw std::invalid_argument("reverseGPU: ventana QRAM inválida");
    const auto bar0 = this->bar0();
    hostmem_bytes_ = bytes;
    machine_memory_ = true;
    build_config();
    place_bars(bar0, base);
  }
  bool machine_memory() const noexcept { return machine_memory_; }
  // Vigilante de escrituras de la ventana (WriteWatch de la máquina): entrega las páginas que el
  // invitado tocó desde el último acuse, relativas al inicio de la ventana. Devuelve false si el
  // vigilante perdió la cuenta (entonces se revisa la ventana mapeada completa).
  using DirtyPages = std::function<bool(std::vector<std::uint32_t>&)>;
  void set_write_watch(DirtyPages dirty, std::function<void()> acknowledge) {
    dirty_ = std::move(dirty); acknowledge_ = std::move(acknowledge);
  }
  // El motor 3D real (Venus sobre el Adreno) se conecta cuando el teléfono lo tiene listo.
  void attach_motor(std::shared_ptr<Motor3D> motor) { motor_ = std::move(motor); }
  std::uint64_t hostmem_bytes() const noexcept { return hostmem_bytes_; }
  void set_presenter(Present present) { present_ = std::move(present); }
  void set_scanout_mode(std::uint32_t w, std::uint32_t h) { scanout_.width = w; scanout_.height = h; }
  const Stats& stats() const noexcept { return stats_; }
  std::uint64_t features() const noexcept {
    std::uint64_t f = vgpu::F_VERSION_1 | (1ull << vgpu::F_RESOURCE_BLOB);
    if (motor_) f |= (1ull << vgpu::F_VIRGL) | (1ull << vgpu::F_CONTEXT_INIT);
    return f;
  }

  // ---------- Espacio de configuración PCI ----------
  std::uint32_t config_word(unsigned offset) const noexcept {
    if (offset + 4 > cfg_.size()) return 0xffffffffU;
    std::uint32_t v;
    std::memcpy(&v, &cfg_[offset], 4);
    return v;
  }
  // Devuelve true si cambió el mapa de memoria (BAR o decodificación).
  bool config_write(unsigned offset, unsigned width, std::uint32_t value) noexcept {
    bool remap = false;
    for (unsigned i = 0; i < width && offset + i < cfg_.size(); ++i) {
      const unsigned at = offset + i;
      const auto byte = std::uint8_t(value >> (8 * i));
      if (at == 0x04) { cfg_[at] = byte & 0x07; remap = true; }                 // IO/MEM/bus master
      else if (at == 0x05) cfg_[at] = byte & 0x04;                              // INTx disable
      else if (at == 0x3C) cfg_[at] = byte;
      else if (at >= 0x10 && at < 0x20) { bar_byte(at, byte); remap = true; }
      else if (at == kMsixCap + 3) cfg_[at] = (cfg_[at] & 0x3F) | (byte & 0xC0); // enable, mask
    }
    return remap;
  }
  std::uint64_t bar0() const noexcept { return bar_base(0x10) & ~std::uint64_t(0xF); }
  std::uint64_t bar2() const noexcept { return bar_base(0x18) & ~std::uint64_t(0xF); }
  bool memory_enabled() const noexcept { return cfg_[0x04] & 2; }

  bool claims(std::uint64_t address, std::size_t bytes = 1) const noexcept {
    if (!memory_enabled()) return false;
    const auto in = [&](std::uint64_t base, std::uint64_t size) {
      return base && address >= base && address - base < size && bytes <= size - (address - base);
    };
    return in(bar0(), kBar0Bytes) || (!machine_memory_ && in(bar2(), hostmem_bytes_));
  }

  // ---------- MMIO ----------
  std::uint32_t read32(std::uint64_t address) {
    std::uint32_t v = 0;
    for (unsigned i = 0; i < 4; ++i) v |= std::uint32_t(read(address + i)) << (8 * i);
    return v;
  }
  bool write32(std::uint64_t address, std::uint32_t value) {
    if (address >= bar0() && address - bar0() < kBar0Bytes) {
      const auto off = std::uint32_t(address - bar0());
      if (off >= kNotify && off < kNotify + kQueues * kNotifyMultiplier) { notify(value & 0xffff); return true; }
    }
    for (unsigned i = 0; i < 4; ++i) write(address + i, std::uint8_t(value >> (8 * i)));
    return true;
  }
  std::uint8_t read(std::uint64_t address) {
    if (bar2() && address >= bar2() && address - bar2() < hostmem_bytes_) return hostmem_read(address - bar2());
    const auto off = std::uint32_t(address - bar0());
    if (off < kCommon + 0x40) return common_read(off - kCommon);
    if (off >= kIsr && off < kIsr + 4) { const auto v = off == kIsr ? isr_ : 0; if (off == kIsr) isr_ = 0; return v; }
    if (off >= kDeviceCfg && off < kDeviceCfg + 16) return device_cfg(off - kDeviceCfg);
    if (off >= kMsixTable && off < kMsixTable + kVectors * 16) return msix_[off - kMsixTable];
    if (off >= kMsixPba && off < kMsixPba + 8) return off == kMsixPba ? pba_ : 0;
    return 0;
  }
  bool write(std::uint64_t address, std::uint8_t value) {
    if (bar2() && address >= bar2() && address - bar2() < hostmem_bytes_) { hostmem_write(address - bar2(), value); return true; }
    const auto off = std::uint32_t(address - bar0());
    if (off < kCommon + 0x40) common_write(off - kCommon, value);
    else if (off >= kDeviceCfg && off < kDeviceCfg + 16) { if (off - kDeviceCfg >= 4 && off - kDeviceCfg < 8) events_ &= ~(std::uint32_t(value) << (8 * (off - kDeviceCfg - 4))); }
    else if (off >= kNotify && off < kNotify + kQueues * kNotifyMultiplier && (off - kNotify) % kNotifyMultiplier == 0) notify((off - kNotify) / kNotifyMultiplier);
    else if (off >= kMsixTable && off < kMsixTable + kVectors * 16) msix_[off - kMsixTable] = value;
    return true;
  }

  void reset() {
    status_ = 0; feature_select_ = driver_select_ = 0; driver_features_ = 0; queue_select_ = 0;
    isr_ = 0; pba_ = 0; msix_config_ = 0xffff; events_ = 0;
    for (auto& q : queues_) q = Queue{};
    resources_.clear(); contexts_.clear(); scanout_.resource = 0;
  }

 private:
  static constexpr unsigned kMsixCap = 0x9C;
  struct Queue {
    std::uint16_t size = kQueueMax, vector = 0xffff, last_avail = 0, used_idx = 0;
    bool enabled = false;
    std::uint64_t desc = 0, driver = 0, device = 0;
  };
  struct Resource {
    std::uint32_t format = 0, width = 0, height = 0;
    std::vector<std::pair<std::uint64_t, std::uint32_t>> backing;  // páginas del invitado = QRAM
    std::vector<std::uint8_t> host;                                // copia anfitrión (solo 2D)
    std::uint64_t blob_size = 0;
    std::uint8_t* host_pointer = nullptr;                          // blob host-visible del motor
    std::optional<std::uint64_t> mapped;                           // offset en la ventana hostmem
    std::vector<std::uint8_t> shadow;                              // último estado acordado CPU↔GPU
  };
  struct Context { std::uint32_t capset = 0; unsigned rings = 1; };

  // ---------- configuración ----------
  void put16(unsigned at, std::uint16_t v) { std::memcpy(&cfg_[at], &v, 2); }
  void put32(unsigned at, std::uint32_t v) { std::memcpy(&cfg_[at], &v, 4); }
  void virtio_cap(unsigned at, unsigned next, unsigned len, unsigned type, unsigned bar, unsigned id,
                  std::uint32_t offset, std::uint32_t length) {
    cfg_[at] = 0x09; cfg_[at + 1] = std::uint8_t(next); cfg_[at + 2] = std::uint8_t(len);
    cfg_[at + 3] = std::uint8_t(type); cfg_[at + 4] = std::uint8_t(bar); cfg_[at + 5] = std::uint8_t(id);
    put32(at + 8, offset); put32(at + 12, length);
  }
  void build_config() {
    cfg_.fill(0);
    put16(0x00, kVendor); put16(0x02, kDevice); put16(0x06, 0x0010);  // lista de capacidades
    cfg_[0x08] = 1; cfg_[0x0A] = 0x80; cfg_[0x0B] = 0x03;               // pantalla, "otra"
    put32(0x10, 0x4); put32(0x18, 0xC);                                 // BAR0 64 bits, BAR2 64 bits prefetch
    put16(0x2C, kSubVendor); put16(0x2E, kSubDevice);
    cfg_[0x34] = 0x40; cfg_[0x3D] = 1;
    virtio_cap(0x40, 0x50, 16, 1, 0, 0, kCommon, 0x38);
    virtio_cap(0x50, 0x64, 20, 2, 0, 0, kNotify, kQueues * kNotifyMultiplier);
    put32(0x50 + 16, kNotifyMultiplier);
    virtio_cap(0x64, 0x74, 16, 3, 0, 0, kIsr, 4);
    virtio_cap(0x74, 0x84, 16, 4, 0, 0, kDeviceCfg, 16);
    virtio_cap(0x84, kMsixCap, 24, 8, 2, 1, 0, std::uint32_t(hostmem_bytes_));  // memoria compartida HOST_VISIBLE
    put32(0x84 + 16, 0); put32(0x84 + 20, std::uint32_t(hostmem_bytes_ >> 32));
    cfg_[kMsixCap] = 0x11; cfg_[kMsixCap + 1] = 0; put16(kMsixCap + 2, kVectors - 1);
    put32(kMsixCap + 4, kMsixTable); put32(kMsixCap + 8, kMsixPba);
    msix_.assign(kVectors * 16, 0);
    for (unsigned v = 0; v < kVectors; ++v) msix_[v * 16 + 12] = 1;  // enmascarados al inicio
  }
  std::uint64_t bar_base(unsigned at) const noexcept {
    std::uint64_t lo, hi;
    std::uint32_t l, h;
    std::memcpy(&l, &cfg_[at], 4); std::memcpy(&h, &cfg_[at + 4], 4);
    lo = l; hi = h;
    return lo | (hi << 32);
  }
  void bar_byte(unsigned at, std::uint8_t byte) {
    cfg_[at] = byte;
    const unsigned base = at < 0x18 ? 0x10 : 0x18;
    const std::uint64_t size = base == 0x10 ? kBar0Bytes : hostmem_bytes_;
    const std::uint64_t flags = base == 0x10 ? 0x4 : 0xC;
    std::uint64_t v = bar_base(base);
    v = (v & ~(size - 1) & ~std::uint64_t(0xF)) | flags;  // alineado al tamaño: así se mide el BAR
    for (unsigned i = 0; i < 8; ++i) cfg_[base + i] = std::uint8_t(v >> (8 * i));
  }

  // ---------- registros virtio ----------
  std::uint8_t field(std::uint64_t v, unsigned byte) const { return std::uint8_t(v >> (8 * byte)); }
  std::uint8_t common_read(unsigned o) {
    const auto& q = queues_[queue_select_ < kQueues ? queue_select_ : 0];
    const bool valid = queue_select_ < kQueues;
    const std::uint64_t f = features();
    if (o < 4) return field(feature_select_, o);
    if (o < 8) return field(feature_select_ == 0 ? std::uint32_t(f) : feature_select_ == 1 ? std::uint32_t(f >> 32) : 0, o - 4);
    if (o < 12) return field(driver_select_, o - 8);
    if (o < 16) return field(driver_select_ ? driver_features_ >> 32 : std::uint32_t(driver_features_), o - 12);
    if (o < 18) return field(msix_config_, o - 16);
    if (o < 20) return field(kQueues, o - 18);
    if (o == 20) return status_;
    if (o == 21) return 0;                       // config_generation
    if (o < 24) return field(queue_select_, o - 22);
    if (o < 26) return valid ? field(q.size, o - 24) : 0;
    if (o < 28) return valid ? field(q.vector, o - 26) : 0;
    if (o < 30) return valid ? q.enabled : 0;
    if (o < 32) return valid ? field(queue_select_, o - 30) : 0;  // queue_notify_off
    if (o < 40) return field(q.desc, o - 32);
    if (o < 48) return field(q.driver, o - 40);
    if (o < 56) return field(q.device, o - 48);
    return 0;
  }
  static void set_byte(std::uint64_t& v, unsigned byte, std::uint8_t b) {
    v = (v & ~(0xffull << (8 * byte))) | (std::uint64_t(b) << (8 * byte));
  }
  template <class T> static void set_small(T& v, unsigned byte, std::uint8_t b) {
    std::uint64_t w = v; set_byte(w, byte, b); v = T(w);
  }
  void common_write(unsigned o, std::uint8_t b) {
    auto* q = queue_select_ < kQueues ? &queues_[queue_select_] : nullptr;
    if (o < 4) set_small(feature_select_, o, b);
    else if (o >= 8 && o < 12) set_small(driver_select_, o - 8, b);
    else if (o >= 12 && o < 16) {
      std::uint64_t part = driver_select_ ? driver_features_ >> 32 : std::uint32_t(driver_features_);
      set_byte(part, o - 12, b);
      part &= std::uint32_t(driver_select_ ? features() >> 32 : features());
      driver_features_ = driver_select_ ? (driver_features_ & 0xffffffffull) | (part << 32)
                                        : (driver_features_ & ~0xffffffffull) | std::uint32_t(part);
    } else if (o == 16 || o == 17) set_small(msix_config_, o - 16, b);
    else if (o == 20) { if (!b) reset(); else status_ = b; }
    else if (o == 22 || o == 23) set_small(queue_select_, o - 22, b);
    else if (q && (o == 24 || o == 25)) { set_small(q->size, o - 24, b); if (!q->size || q->size > kQueueMax) q->size = kQueueMax; }
    else if (q && (o == 26 || o == 27)) set_small(q->vector, o - 26, b);
    else if (q && o == 28) q->enabled = b & 1;
    else if (q && o >= 32 && o < 40) set_byte(q->desc, o - 32, b);
    else if (q && o >= 40 && o < 48) set_byte(q->driver, o - 40, b);
    else if (q && o >= 48 && o < 56) set_byte(q->device, o - 48, b);
  }
  std::uint8_t device_cfg(unsigned o) const {
    const std::uint32_t words[4] = {events_, 0, 1, motor_ ? std::uint32_t(motor_->capsets().size()) : 0};
    return std::uint8_t(words[o / 4] >> (8 * (o % 4)));
  }

  // ---------- ventana hostmem (blobs host-visible mapeados) ----------
  std::uint8_t* hostmem_at(std::uint64_t off) {
    for (auto& [id, r] : resources_)
      if (r.mapped && r.host_pointer && off >= *r.mapped && off - *r.mapped < r.blob_size)
        return r.host_pointer + (off - *r.mapped);
    return nullptr;
  }
  std::uint8_t hostmem_read(std::uint64_t off) { auto* p = hostmem_at(off); return p ? *p : 0; }
  void hostmem_write(std::uint64_t off, std::uint8_t v) { if (auto* p = hostmem_at(off)) *p = v; }

  // ---------- colas ----------
  template <class T> T load(std::uint64_t a) const { T v; ram_.read_block(a, reinterpret_cast<std::uint8_t*>(&v), sizeof(T)); return v; }
  template <class T> void store(std::uint64_t a, T v) { ram_.write_block(a, reinterpret_cast<const std::uint8_t*>(&v), sizeof(T)); }

  void notify(unsigned index) {
    if (index >= kQueues || !(status_ & 4)) return;
    auto& q = queues_[index];
    if (!q.enabled || !q.desc) return;
    const auto avail = load<std::uint16_t>(q.driver + 2);
    bool any = false;
    while (q.last_avail != avail) {
      const auto head = load<std::uint16_t>(q.driver + 4 + 2 * (q.last_avail % q.size));
      ++q.last_avail;
      const auto written = process(head, q, index);
      const auto slot = q.device + 4 + 8 * (q.used_idx % q.size);
      store<std::uint32_t>(slot, head);
      store<std::uint32_t>(slot + 4, written);
      ++q.used_idx;
      store<std::uint16_t>(q.device + 2, q.used_idx);
      any = true;
    }
    if (any) interrupt(q.vector);
  }

  void interrupt(std::uint16_t vector) {
    isr_ |= 1;
    ++stats_.interrupts;
    if (!(cfg_[kMsixCap + 3] & 0x80) || vector >= kVectors) return;
    if ((cfg_[kMsixCap + 3] & 0x40) || (msix_[vector * 16 + 12] & 1)) { pba_ |= std::uint8_t(1u << vector); return; }
    std::uint32_t address, data;
    std::memcpy(&address, &msix_[vector * 16], 4);
    std::memcpy(&data, &msix_[vector * 16 + 8], 4);
    if (msi_) msi_(address, std::uint16_t(data));
  }

  // Lee la cadena de descriptores: primero lo legible (pedido), luego lo escribible (respuesta).
  std::uint32_t process(std::uint16_t head, Queue& q, unsigned queue) {
    std::vector<std::uint8_t> request;
    std::vector<std::pair<std::uint64_t, std::uint32_t>> reply;
    std::uint16_t i = head;
    for (unsigned guard = 0; guard < q.size; ++guard) {
      const auto d = q.desc + 16ull * i;
      const auto addr = load<std::uint64_t>(d);
      const auto len = load<std::uint32_t>(d + 8);
      const auto flags = load<std::uint16_t>(d + 12);
      if (flags & 2) reply.emplace_back(addr, len);
      else { const auto at = request.size(); request.resize(at + len); ram_.read_block(addr, request.data() + at, len); }
      if (!(flags & 1)) break;
      i = load<std::uint16_t>(d + 14);
    }
    std::vector<std::uint8_t> response = queue == 0 ? control(request) : cursor(request);
    std::uint32_t written = 0;
    for (auto& [addr, len] : reply) {
      const auto n = std::min<std::size_t>(len, response.size() - written);
      if (!n) break;
      ram_.write_block(addr, response.data() + written, n);
      written += std::uint32_t(n);
    }
    return written;
  }

  // ---------- comandos ----------
  struct Hdr { std::uint32_t type, flags; std::uint64_t fence; std::uint32_t ctx; std::uint8_t ring, pad[3]; };
  static_assert(sizeof(Hdr) == 24, "virtio_gpu_ctrl_hdr");
  template <class T> static T get(const std::vector<std::uint8_t>& r, std::size_t at) {
    T v{}; if (at + sizeof(T) <= r.size()) std::memcpy(&v, r.data() + at, sizeof(T)); return v;
  }
  std::vector<std::uint8_t> reply(const Hdr& in, std::uint32_t type, std::size_t extra = 0) {
    std::vector<std::uint8_t> out(sizeof(Hdr) + extra, 0);
    Hdr h{}; h.type = type;
    if (in.flags & vgpu::FLAG_FENCE) { h.flags = in.flags & (vgpu::FLAG_FENCE | vgpu::FLAG_INFO_RING_IDX); h.fence = in.fence; h.ctx = in.ctx; h.ring = in.ring; }
    std::memcpy(out.data(), &h, sizeof h);
    if (type >= vgpu::ERR_UNSPEC) ++stats_.errors;
    return out;
  }
  template <class T> static void put(std::vector<std::uint8_t>& out, std::size_t at, T v) { std::memcpy(out.data() + at, &v, sizeof v); }

  std::vector<std::uint8_t> cursor(const std::vector<std::uint8_t>& r) {
    return reply(get<Hdr>(r, 0), vgpu::OK_NODATA);
  }

  std::vector<std::uint8_t> control(const std::vector<std::uint8_t>& r) {
    ++stats_.commands;
    const auto h = get<Hdr>(r, 0);
    constexpr std::size_t B = sizeof(Hdr);
    auto out = [&]() -> std::vector<std::uint8_t> {
      switch (h.type) {
        case vgpu::GET_DISPLAY_INFO: {
          auto o = reply(h, vgpu::OK_DISPLAY_INFO, 16 * 24);
          put<std::uint32_t>(o, B + 8, scanout_.width); put<std::uint32_t>(o, B + 12, scanout_.height);
          put<std::uint32_t>(o, B + 16, scanout_.enabled); return o;
        }
        case vgpu::RESOURCE_CREATE_2D: {
          const auto id = get<std::uint32_t>(r, B);
          if (!id || resources_.count(id)) return reply(h, vgpu::ERR_INVALID_RESOURCE_ID);
          auto& res = resources_[id];
          res.format = get<std::uint32_t>(r, B + 4); res.width = get<std::uint32_t>(r, B + 8); res.height = get<std::uint32_t>(r, B + 12);
          if (!res.width || !res.height || res.width > 16384 || res.height > 16384) { resources_.erase(id); return reply(h, vgpu::ERR_INVALID_PARAMETER); }
          res.host.assign(std::size_t(res.width) * res.height * 4, 0);
          return reply(h, vgpu::OK_NODATA);
        }
        case vgpu::RESOURCE_UNREF: {
          const auto id = get<std::uint32_t>(r, B);
          if (!resources_.erase(id)) return reply(h, vgpu::ERR_INVALID_RESOURCE_ID);
          if (motor_) motor_->destroy_resource(id);
          if (scanout_.resource == id) scanout_.resource = 0;
          return reply(h, vgpu::OK_NODATA);
        }
        case vgpu::RESOURCE_ATTACH_BACKING: {
          auto* res = find(get<std::uint32_t>(r, B));
          if (!res) return reply(h, vgpu::ERR_INVALID_RESOURCE_ID);
          const auto n = get<std::uint32_t>(r, B + 4);
          res->backing.clear();
          for (std::uint32_t i = 0; i < n && i < 16384; ++i)
            res->backing.emplace_back(get<std::uint64_t>(r, B + 8 + 16 * i), get<std::uint32_t>(r, B + 16 + 16 * i));
          return reply(h, vgpu::OK_NODATA);
        }
        case vgpu::RESOURCE_DETACH_BACKING: {
          auto* res = find(get<std::uint32_t>(r, B));
          if (!res) return reply(h, vgpu::ERR_INVALID_RESOURCE_ID);
          res->backing.clear(); return reply(h, vgpu::OK_NODATA);
        }
        case vgpu::TRANSFER_TO_HOST_2D: return transfer_2d(h, r);
        case vgpu::SET_SCANOUT: {
          const auto id = get<std::uint32_t>(r, B + 20);
          if (get<std::uint32_t>(r, B + 16) != 0) return reply(h, vgpu::ERR_INVALID_SCANOUT_ID);
          if (id && !find(id)) return reply(h, vgpu::ERR_INVALID_RESOURCE_ID);
          scanout_.resource = id; return reply(h, vgpu::OK_NODATA);
        }
        case vgpu::RESOURCE_FLUSH: return flush(h, r);
        case vgpu::GET_CAPSET_INFO: {
          const auto index = get<std::uint32_t>(r, B);
          const auto sets = motor_ ? motor_->capsets() : std::vector<Motor3D::Capset>{};
          if (index >= sets.size()) return reply(h, vgpu::ERR_INVALID_PARAMETER);
          auto o = reply(h, vgpu::OK_CAPSET_INFO, 16);
          put(o, B, sets[index].id); put(o, B + 4, sets[index].max_version); put(o, B + 8, sets[index].max_size);
          return o;
        }
        case vgpu::GET_CAPSET: {
          if (!motor_) return reply(h, vgpu::ERR_INVALID_PARAMETER);
          const auto data = motor_->capset(get<std::uint32_t>(r, B), get<std::uint32_t>(r, B + 4));
          auto o = reply(h, vgpu::OK_CAPSET, data.size());
          std::memcpy(o.data() + B, data.data(), data.size()); return o;
        }
        case vgpu::CTX_CREATE: {
          if (!motor_ || !h.ctx || contexts_.count(h.ctx)) return reply(h, vgpu::ERR_INVALID_CONTEXT_ID);
          const auto namelen = std::min<std::uint32_t>(get<std::uint32_t>(r, B), 64);
          const auto init = get<std::uint32_t>(r, B + 4);
          std::string name(reinterpret_cast<const char*>(r.data()) + std::min(r.size(), B + 8),
                           std::min<std::size_t>(namelen, r.size() > B + 8 ? r.size() - B - 8 : 0));
          const auto capset = (init & vgpu::CONTEXT_INIT_CAPSET_MASK) ? (init & vgpu::CONTEXT_INIT_CAPSET_MASK) : vgpu::CAPSET_VIRGL2;
          if (!motor_->create_context(h.ctx, capset, name)) return reply(h, vgpu::ERR_INVALID_PARAMETER);
          contexts_[h.ctx] = Context{capset, vgpu::kMaxRings};
          return reply(h, vgpu::OK_NODATA);
        }
        case vgpu::CTX_DESTROY:
          if (!contexts_.erase(h.ctx)) return reply(h, vgpu::ERR_INVALID_CONTEXT_ID);
          motor_->destroy_context(h.ctx); return reply(h, vgpu::OK_NODATA);
        case vgpu::CTX_ATTACH_RESOURCE: case vgpu::CTX_DETACH_RESOURCE:
          return reply(h, contexts_.count(h.ctx) ? vgpu::OK_NODATA : vgpu::ERR_INVALID_CONTEXT_ID);
        case vgpu::SUBMIT_3D: {
          if (!contexts_.count(h.ctx)) return reply(h, vgpu::ERR_INVALID_CONTEXT_ID);
          const auto size = get<std::uint32_t>(r, B);
          if (B + 8 + std::size_t(size) > r.size()) return reply(h, vgpu::ERR_INVALID_PARAMETER);
          ++stats_.submits; stats_.submit_bytes += size;
          sync_mapped();
          return reply(h, motor_->submit(h.ctx, r.data() + B + 8, size) ? vgpu::OK_NODATA : vgpu::ERR_INVALID_PARAMETER);
        }
        case vgpu::RESOURCE_CREATE_BLOB: return create_blob(h, r);
        case vgpu::RESOURCE_MAP_BLOB: {
          auto* res = find(get<std::uint32_t>(r, B));
          const auto offset = get<std::uint64_t>(r, B + 8);
          if (!res || !res->host_pointer || offset % 4096 || offset + res->blob_size > hostmem_bytes_) return reply(h, vgpu::ERR_INVALID_PARAMETER);
          if (machine_memory_) {
            sync_mapped();  // primero se entrega lo pendiente de los demás blobs
            ram_.write_block(bar2() + offset, res->host_pointer, std::size_t(res->blob_size));
            res->shadow.assign(res->host_pointer, res->host_pointer + res->blob_size);
            if (acknowledge_) acknowledge_();  // esta copia la hizo la tarjeta, no el invitado
          }
          res->mapped = offset;
          auto o = reply(h, vgpu::OK_MAP_INFO, 8);
          put<std::uint32_t>(o, B, vgpu::MAP_CACHE_CACHED); return o;
        }
        case vgpu::RESOURCE_UNMAP_BLOB: {
          auto* res = find(get<std::uint32_t>(r, B));
          if (!res) return reply(h, vgpu::ERR_INVALID_RESOURCE_ID);
          sync_mapped();
          res->mapped.reset(); res->shadow.clear(); return reply(h, vgpu::OK_NODATA);
        }
        default: return reply(h, vgpu::ERR_UNSPEC);
      }
    }();
    if ((h.flags & vgpu::FLAG_FENCE) && get<Hdr>(out, 0).type < vgpu::ERR_UNSPEC) fence(h);
    return out;
  }

  Resource* find(std::uint32_t id) { auto it = resources_.find(id); return it == resources_.end() ? nullptr : &it->second; }

  // Carriles: cada fence va a su anillo y se completa en orden dentro de él.
  void fence(const Hdr& h) {
    ++stats_.fences;
    const unsigned ring = (h.flags & vgpu::FLAG_INFO_RING_IDX) ? std::min<unsigned>(h.ring, vgpu::kMaxRings - 1) : 0;
    ++stats_.ring_fences[ring];
    if (motor_ && h.ctx && contexts_.count(h.ctx)) motor_->fence(h.ctx, ring, h.fence, [this] { sync_mapped(); });
  }

  // Sincroniza las páginas de los blobs mapeados entre la QRAM (lo que ve el invitado) y la
  // memoria del motor (lo que usa el Adreno). Solo viajan las páginas que cambiaron:
  // si cambió la QRAM, escribió el invitado → va a la GPU; si cambió el motor, escribió la GPU → vuelve.
  void sync_mapped() {
    if (!machine_memory_) return;
    std::vector<std::uint8_t> page(4096);
    const auto guest_to_gpu = [&](Resource& res, std::uint64_t at) {
      const auto n = std::size_t(std::min<std::uint64_t>(4096, res.blob_size - at));
      ram_.read_block(bar2() + *res.mapped + at, page.data(), n);
      ++stats_.sync_pages_checked;
      if (std::memcmp(page.data(), res.shadow.data() + at, n)) {
        std::memcpy(res.host_pointer + at, page.data(), n);
        std::memcpy(res.shadow.data() + at, page.data(), n);
        stats_.synced_to_gpu += n;
      }
    };
    // 1. Invitado → GPU: solo las páginas que anotó el vigilante.
    std::vector<std::uint32_t> touched;
    const bool watched = dirty_ && dirty_(touched);
    if (watched) {
      for (const auto p : touched) {
        const std::uint64_t off = std::uint64_t(p) * 4096;
        for (auto& [id, res] : resources_)
          if (res.mapped && res.host_pointer && res.shadow.size() == res.blob_size &&
              off >= *res.mapped && off - *res.mapped < res.blob_size)
            guest_to_gpu(res, (off - *res.mapped) / 4096 * 4096);
      }
    } else {
      for (auto& [id, res] : resources_)
        if (res.mapped && res.host_pointer && res.shadow.size() == res.blob_size)
          for (std::uint64_t at = 0; at < res.blob_size; at += 4096) guest_to_gpu(res, at);
    }
    if (acknowledge_) acknowledge_();
    // 2. GPU → invitado: se compara la memoria del motor con la sombra (memoria del teléfono,
    //    sin leer QRAM) y solo se escriben de vuelta las páginas que la GPU cambió.
    for (auto& [id, res] : resources_) {
      if (!res.mapped || !res.host_pointer || res.shadow.size() != res.blob_size) continue;
      if (motor_ && !motor_->gpu_writable(id)) continue;
      for (std::uint64_t at = 0; at < res.blob_size; at += 4096) {
        const auto n = std::size_t(std::min<std::uint64_t>(4096, res.blob_size - at));
        if (!std::memcmp(res.host_pointer + at, res.shadow.data() + at, n)) continue;
        ram_.write_block(bar2() + *res.mapped + at, res.host_pointer + at, n);
        std::memcpy(res.shadow.data() + at, res.host_pointer + at, n);
        stats_.synced_to_guest += n;
      }
    }
    if (acknowledge_) acknowledge_();  // lo que escribimos nosotros no es escritura del invitado
  }


  // Copia del invitado al recurso solo del rectángulo pedido (el resto ni se toca).
  std::vector<std::uint8_t> transfer_2d(const Hdr& h, const std::vector<std::uint8_t>& r) {
    constexpr std::size_t B = sizeof(Hdr);
    const auto x = get<std::uint32_t>(r, B), y = get<std::uint32_t>(r, B + 4), w = get<std::uint32_t>(r, B + 8), hh = get<std::uint32_t>(r, B + 12);
    const auto offset = get<std::uint64_t>(r, B + 16);
    auto* res = find(get<std::uint32_t>(r, B + 24));
    if (!res) return reply(h, vgpu::ERR_INVALID_RESOURCE_ID);
    if (x + w > res->width || y + hh > res->height || res->backing.empty()) return reply(h, vgpu::ERR_INVALID_PARAMETER);
    const std::size_t stride = std::size_t(res->width) * 4;
    for (std::uint32_t row = 0; row < hh; ++row) {
      const std::uint64_t src = offset + std::uint64_t(row) * stride;
      read_backing(*res, src, res->host.data() + (std::size_t(y) + row) * stride + std::size_t(x) * 4, std::size_t(w) * 4);
    }
    stats_.copied_bytes += std::uint64_t(w) * hh * 4;
    return reply(h, vgpu::OK_NODATA);
  }
  void read_backing(const Resource& res, std::uint64_t offset, std::uint8_t* out, std::size_t bytes) {
    for (const auto& [addr, len] : res.backing) {
      if (!bytes) return;
      if (offset >= len) { offset -= len; continue; }
      const auto n = std::min<std::size_t>(bytes, len - offset);
      ram_.read_block(addr + offset, out, n);
      out += n; bytes -= n; offset = 0;
    }
  }
  std::vector<std::uint8_t> flush(const Hdr& h, const std::vector<std::uint8_t>& r) {
    constexpr std::size_t B = sizeof(Hdr);
    const auto x = get<std::uint32_t>(r, B), y = get<std::uint32_t>(r, B + 4), w = get<std::uint32_t>(r, B + 8), hh = get<std::uint32_t>(r, B + 12);
    auto* res = find(get<std::uint32_t>(r, B + 16));
    if (!res) return reply(h, vgpu::ERR_INVALID_RESOURCE_ID);
    if (x + w > res->width || y + hh > res->height) return reply(h, vgpu::ERR_INVALID_PARAMETER);
    if (scanout_.resource == get<std::uint32_t>(r, B + 16) && present_ && w && hh) {
      present_(res->host.data(), res->width * 4, x, y, w, hh);
      stats_.flushed_pixels += std::uint64_t(w) * hh;
      stats_.skipped_pixels += std::uint64_t(res->width) * res->height - std::uint64_t(w) * hh;
    }
    return reply(h, vgpu::OK_NODATA);
  }
  std::vector<std::uint8_t> create_blob(const Hdr& h, const std::vector<std::uint8_t>& r) {
    constexpr std::size_t B = sizeof(Hdr);
    const auto id = get<std::uint32_t>(r, B), mem = get<std::uint32_t>(r, B + 4), flags = get<std::uint32_t>(r, B + 8);
    const auto entries = get<std::uint32_t>(r, B + 12);
    const auto blob_id = get<std::uint64_t>(r, B + 16), size = get<std::uint64_t>(r, B + 24);
    if (!id || resources_.count(id) || !size) return reply(h, vgpu::ERR_INVALID_RESOURCE_ID);
    Resource res; res.blob_size = size;
    for (std::uint32_t i = 0; i < entries && i < 16384; ++i)
      res.backing.emplace_back(get<std::uint64_t>(r, B + 32 + 16 * i), get<std::uint32_t>(r, B + 40 + 16 * i));
    if (mem != vgpu::BLOB_MEM_GUEST) {
      if (!motor_ || !contexts_.count(h.ctx)) return reply(h, vgpu::ERR_INVALID_CONTEXT_ID);
      if (!motor_->create_blob(h.ctx, id, mem, flags, blob_id, size, res.backing, &res.host_pointer))
        return reply(h, vgpu::ERR_OUT_OF_MEMORY);
    }
    // BLOB_MEM_GUEST: las páginas del invitado SON el recurso (QRAM unificada, cero copias).
    resources_[id] = std::move(res);
    return reply(h, vgpu::OK_NODATA);
  }

  Memory& ram_;
  Msi msi_;
  std::shared_ptr<Motor3D> motor_;
  std::uint64_t hostmem_bytes_;
  Present present_;
  std::array<std::uint8_t, 256> cfg_{};
  std::vector<std::uint8_t> msix_;
  std::array<Queue, kQueues> queues_{};
  std::uint32_t feature_select_ = 0, driver_select_ = 0, events_ = 0;
  std::uint64_t driver_features_ = 0;
  std::uint16_t msix_config_ = 0xffff, queue_select_ = 0;
  std::uint8_t status_ = 0, isr_ = 0, pba_ = 0;
  bool machine_memory_ = false;
  DirtyPages dirty_;
  std::function<void()> acknowledge_;
  Scanout scanout_;
  std::map<std::uint32_t, Resource> resources_;
  std::map<std::uint32_t, Context> contexts_;
  Stats stats_;
};

}  // namespace reverse_windows::puente
