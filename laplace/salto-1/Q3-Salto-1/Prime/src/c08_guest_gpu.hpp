#pragma once

#include "c08_gpu_dma.h"
#include "c08_present_dma.hpp"
#include "c08_scanout.hpp"
#include "ether_quantum_block.hpp"
#include "graphics_memory.hpp"
#include "quantum_vram_backing.hpp"
#include "guest_triangle_work.hpp"
#include "pc_machine.hpp"
#include "laplace_dma.hpp"
#include "pcie_endpoint.hpp"
#include "prime_pci_clock.h"
#include "qssd/graphics_work_state.hpp"
#include "relaciones_gpu.hpp"
#ifdef REVERSE_WINDOWS_GLES_GUEST
#include "c08_effect_field.hpp"
#endif
#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <ostream>
#include <vector>

#ifndef REVERSE_WINDOWS_GPU_RESIDENT_PRESENT
#define REVERSE_WINDOWS_GPU_RESIDENT_PRESENT 1
#endif

namespace reverse_windows {

class GuestGpuC08 {
 public:
  static constexpr unsigned pci_device = 3;
  static constexpr std::uint32_t pci_id = (RWGPU_DEVICE_ID << 16) | RWGPU_VENDOR_ID;
  static constexpr std::uint32_t pci_class = 0x030200; // 3D controller, independent of the boot display.
  // The board reserves this entire range in E820, including on a 4-GiB guest.
  static constexpr std::uint32_t pci_window_start = RWGPU_SCANOUT_BAR_DEFAULT;
  static constexpr std::uint32_t pci_window_bytes = RWGPU_BAR_WINDOW_BYTES;
  static constexpr std::uint32_t pci_window_end = pci_window_start + pci_window_bytes;
  static_assert(pci_window_start == cosmic_pc::PcMachine::kPciMmioBase &&
                pci_window_bytes == cosmic_pc::PcMachine::kPciMmioBytes &&
                pci_window_end <= cosmic_pc::PcMachine::kIoApicAddress);
  static_assert(RWGPU_SCANOUT_BAR_DEFAULT % RWGPU_SCANOUT_BAR_BYTES == 0 &&
                RWGPU_BAR_DEFAULT % RWGPU_BAR_BYTES == 0 &&
                RWGPU_BAR_DEFAULT >= pci_window_start + RWGPU_SCANOUT_BAR_BYTES &&
                RWGPU_BAR_DEFAULT + RWGPU_BAR_BYTES <= pci_window_end);
  static_assert(RWGPU_STAGE_OFFSET % 4 == 0 && RWGPU_STAGE_BYTES % 4 == 0);

  using Msi = std::function<bool(std::uint32_t, std::uint16_t)>;
  using Clock = std::function<std::uint64_t()>;
  GuestGpuC08(cosmic_pc::PcMachine& machine, const std::filesystem::path& vram, Msi msi = {},
              std::shared_ptr<SmpWorkers> workers = {}, Clock clock = {})
      : pc_(machine), memory_(vram, workers), quantum_state_(vram, std::move(workers)), msi_(std::move(msi)), clock_(std::move(clock)) {}

  void bind_laplace_dma(LaplaceDma* link) noexcept { joint_dma_=link; }
  void enable_laplace_frame(bool enabled) noexcept {
#ifdef REVERSE_WINDOWS_GLES_GUEST
    laplace_frame_ = enabled;
#else
    (void)enabled;
#endif
  }
  void reset(std::uint64_t board_tick = 0) noexcept {
    release_display();
    power_on_tick_ = board_tick;
    memory_.power_on();
    quantum_cached_size_ = 0;
    state_saves_ = state_restores_ = state_payload_ = 0;
    quantum_hits_ = quantum_loads_ = quantum_stores_ = 0;
    quantum_saved_ = quantum_restored_ = quantum_gates_ = quantum_unavailable_ = 0;
    quantum_blocks_ = 0;
    pci_command_ = 0;
    pcie_.reset();
    pci_id_reads_ = bar_magic_reads_ = 0;
    bar_ = RWGPU_BAR_DEFAULT;
    scanout_bar_ = RWGPU_SCANOUT_BAR_DEFAULT;
    mmio_writes_ = framebuffer_mmio_writes_ = 0;
    laplace_frame_requests_=laplace_frame_ok_=0;
    params_.fill(0);
    direct_params_.fill(0);
    status_ = RWGPU_IDLE;
    completed_ = 0;
    result_ = 0;
    pending_ = {};
    probe_bar_ = probe_scanout_bar_ = false;
    stage_.clear();
    memory_.reset();
    resident_download_bytes_ = 0;
    read_view_bytes_ = write_view_bytes_ = 0;
    msi_address_ = msi_data_ = 0;
    msi_enabled_ = false;
    reset_engine();
    gpu_ns_.reset();
    renderer_name_.clear();
    hardware_ = false;
    host_ns_ = backend_ns_ = 0;
    alpha_draw_ticket_ = 0;
    source_triangles_ = drawn_triangles_ = vertex_bytes_ = presented_bytes_ = 0;
    renderer_ready_at_power_on_ = false;
    renderer_prepare_ns_ = 0;
#ifdef REVERSE_WINDOWS_GLES_GUEST
    color_.clear();
    effect_stats_ = {};
    effect_vertex_bytes_ = 0;
    const auto started = std::chrono::steady_clock::now();
    try {
      if (!renderer_) renderer_.emplace();
      renderer_->prepare();
      renderer_name_ = renderer_->renderer_name();
      hardware_ = renderer_->hardware_reported();
      renderer_ready_at_power_on_ = true;
    } catch (const std::exception& error) {
      invalidate_renderer(error.what());
    }
    renderer_prepare_ns_ = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - started).count();
#endif
  }

  std::uint32_t config_word(unsigned offset) const noexcept {
    if (PcieEndpoint::handles(offset, 4)) return pcie_.config_read(offset, 4);
    switch (offset) {
      case 0: return pci_id;
      case 4: return pci_command_ | 0x00100000U; // PCIe capability exists even without MSI.
      case 8: return (pci_class << 8) | 1;
      case RWGPU_PCI_SCANOUT_BAR: return probe_scanout_bar_ ? ~(RWGPU_SCANOUT_BAR_BYTES - 1) : scanout_bar_;
      case RWGPU_PCI_CONTROL_BAR: return probe_bar_ ? ~(RWGPU_BAR_BYTES - 1) : bar_;
      case 0x2c: return pci_id;
      case 0x34: return msi_ ? RWGPU_PCI_MSI_CAP : PcieEndpoint::capability_offset;
      case RWGPU_PCI_MSI_CAP: return msi_ ? 0x05U | (PcieEndpoint::capability_offset << 8) |
          (std::uint32_t(msi_enabled_) << 16) : 0;
      case RWGPU_PCI_MSI_CAP + 4: return msi_address_;
      case RWGPU_PCI_MSI_CAP + 8: return msi_data_;
      default: return 0;
    }
  }
  std::uint32_t config_read(unsigned offset, unsigned bytes) noexcept {
    if (offset < sizeof(pci_id)) ++pci_id_reads_;
    const auto word = config_word(offset & ~3U);
    const auto mask = bytes == 4 ? UINT32_MAX : (1U << (8 * bytes)) - 1;
    return (word >> ((offset & 3U) * 8)) & mask;
  }

  bool config_write(unsigned offset, unsigned bytes, std::uint32_t value) noexcept {
    if (pcie_.config_write(offset, bytes, value)) return false; // No BAR mapping changed.
    if (msi_ && offset >= RWGPU_PCI_MSI_CAP && offset < RWGPU_PCI_MSI_CAP + 12) {
      const auto reg = offset & ~3U;
      const auto shift = (offset & 3U) * 8;
      const auto mask = (bytes == 4 ? UINT32_MAX : (1U << (8 * bytes)) - 1) << shift;
      const auto merged = (config_word(reg) & ~mask) | ((value << shift) & mask);
      if (reg == RWGPU_PCI_MSI_CAP) msi_enabled_ = (merged & 0x10000U) != 0;
      else if (reg == RWGPU_PCI_MSI_CAP + 4) msi_address_ = merged & ~3U;
      else msi_data_ = std::uint16_t(merged);
      if (irq_status_) send_msi();
      return false; // The target address for BAR accesses did not change.
    }
    const auto old_decode = pci_command_;
    if (offset == 4) {
      // Interrupt Disable controls legacy INTx, not MSI. Preserve it on a
      // low-byte write to the Memory Space and Bus Master bits.
      const auto high = bytes == 1 ? pci_command_ & 0x400U : value & 0x400U;
      pci_command_ = high | (value & 6U);
    } else if (offset == 5) {
      pci_command_ = (pci_command_ & 6U) | ((value & 4U) << 8);
    }
    if (bytes == 4 && !(pci_command_ & 2U)) {
      if (offset == RWGPU_PCI_SCANOUT_BAR)
        return program_bar(scanout_bar_, probe_scanout_bar_, RWGPU_SCANOUT_BAR_BYTES, value);
      if (offset == RWGPU_PCI_CONTROL_BAR)
        return program_bar(bar_, probe_bar_, RWGPU_BAR_BYTES, value);
    }
    if ((old_decode & 2U) && !(pci_command_ & 2U)) release_display();
    return ((old_decode ^ pci_command_) & 6U) != 0;
  }
  bool claims(std::uint64_t address, std::size_t bytes = 1) const noexcept {
    return (pci_command_ & 2) &&
        (control_claims(address, bytes) ||
         bar_claims(scanout_bar_, RWGPU_SCANOUT_BAR_BYTES, probe_scanout_bar_, address, bytes));
  }
  std::optional<std::uint64_t> read_scanout64(std::uint64_t address) const {
    if (!claims_scanout64(address)) return std::nullopt;
    return read_scanout<std::uint64_t>(address);
  }
  bool write_scanout64(std::uint64_t address, std::uint64_t value) {
    if (!claims_scanout64(address)) return false;
    write_scanout(address, value);
    return true;
  }
  std::uint8_t read(std::uint64_t address) {
    if (!control_claims(address, 1)) return read_scanout<std::uint8_t>(address);
    const auto offset = unsigned(address - bar_);
    if (offset < sizeof(std::uint32_t)) ++bar_magic_reads_;
    if (offset >= RWGPU_STAGE_OFFSET && offset - RWGPU_STAGE_OFFSET < stage_.size())
      return stage_[offset - RWGPU_STAGE_OFFSET];
    return std::uint8_t(word(offset & ~3u) >> ((offset & 3) * 8));
  }
  // The board routes only aligned dwords within the decoded BAR here.
  std::uint32_t read32(std::uint64_t address) {
    if (!control_claims(address, 4)) return read_scanout<std::uint32_t>(address);
    const auto offset = unsigned(address - bar_);
    if (offset == RWGPU_REG_MAGIC) ++bar_magic_reads_;
    if (offset >= RWGPU_STAGE_OFFSET && offset - RWGPU_STAGE_OFFSET < stage_.size()) {
      const auto index = offset - RWGPU_STAGE_OFFSET;
      std::uint32_t value = 0;
      for (unsigned i = 0; i < 4; ++i) value |= std::uint32_t(stage_[index + i]) << (i * 8);
      return value;
    }
    return word(offset);
  }
  bool write32(std::uint64_t address, std::uint32_t value) {
    if (!control_claims(address, 4)) {
      write_scanout(address, value);
      return true;
    }
    const auto offset = unsigned(address - bar_);
    if (offset >= RWGPU_STAGE_OFFSET && offset - RWGPU_STAGE_OFFSET < RWGPU_STAGE_BYTES) {
      // The byte path owns first allocation and reports allocation failures.
      if (stage_.empty()) return false;
      const auto index = offset - RWGPU_STAGE_OFFSET;
      for (unsigned i = 0; i < 4; ++i) stage_[index + i] = std::uint8_t(value >> (i * 8));
      ++mmio_writes_;
      pending_ = {};
      return true;
    }
    pending_ = {};
    commit_register(offset, value);
    ++mmio_writes_;
    return true;
  }
  bool write(std::uint64_t address, std::uint8_t data) {
    if (!control_claims(address, 1)) {
      write_scanout(address, data);
      return true;
    }
    ++mmio_writes_;
    const auto offset = unsigned(address - bar_);
    if (offset >= RWGPU_STAGE_OFFSET && offset - RWGPU_STAGE_OFFSET < RWGPU_STAGE_BYTES) {
      if (stage_.empty()) {
        try { stage_.resize(RWGPU_STAGE_BYTES); }
        catch (const std::bad_alloc&) { status_ = RWGPU_FAILED; return true; }
      }
      stage_[offset - RWGPU_STAGE_OFFSET] = data;
      pending_ = {};
      return true;
    }
    const auto reg = offset & ~3u;
    if (!command_register(reg) && !direct_register(reg) &&
        reg != RWGPU_REG_IRQ_ACK && reg != RWGPU_REG_ENGINE_RESET &&
        reg != RWGPU_REG_LAPLACE_FRAME) {
      pending_ = {};
      return true;
    }
    if (offset % 4 == 0) pending_ = {reg, 0, 0};
    if (reg != pending_.reg || offset % 4 != pending_.written) {
      pending_ = {};
      return true;
    }
    pending_.value |= std::uint32_t(data) << (8 * pending_.written++);
    if (pending_.written == 4) {
      const auto value = pending_.value;
      pending_ = {};
      commit_register(reg, value);
    }
    return true;
  }

  void set_vram_cache_enabled(bool enabled) noexcept {
#ifdef REVERSE_WINDOWS_GLES_GUEST
    if (!enabled) previous_plan_.reset();
#endif
    quantum_cache_enabled_ = enabled;
    quantum_cached_size_ = 0;
    memory_.set_cache_enabled(enabled);
    if (!enabled) std::vector<std::uint8_t>().swap(transfer_);
  }
  std::uint64_t mmio_writes() const noexcept { return mmio_writes_; }
  std::uint64_t framebuffer_mmio_writes() const noexcept { return framebuffer_mmio_writes_; }
  std::uint64_t vram_journal_bytes() const { return memory_.journal_bytes(); }
  std::uint64_t resident_download_bytes() const noexcept { return resident_download_bytes_; }
  QssdDisk::ParallelIoStats parallel_io_stats() const noexcept { return memory_.parallel_io_stats(); }
  const PcieEndpoint& pcie_endpoint() const noexcept { return pcie_; }
  void set_vram_bus512_enabled(bool enabled) noexcept { memory_.set_bus512_enabled(enabled); }
  const vram_bus::Stats& vram_bus_stats() const noexcept { return memory_.bus_stats(); }

  void write_json(std::ostream& out) const {
    out << "{\"pci\":{\"vendor_id\":" << RWGPU_VENDOR_ID << ",\"device_id\":" << RWGPU_DEVICE_ID
        << ",\"class_code\":" << pci_class << ",\"bus\":0,\"slot\":" << pci_device << ",\"function\":0"
        << ",\"id_reads\":" << pci_id_reads_ << ",\"bar_magic_reads\":" << bar_magic_reads_
        << ",\"bar0\":" << scanout_bar_ << ",\"bar0_bytes\":" << RWGPU_SCANOUT_BAR_BYTES
        << ",\"bar1\":" << bar_ << ",\"bar1_bytes\":" << RWGPU_BAR_BYTES
        << ",\"memory_enabled\":" << ((pci_command_ & 2) ? "true" : "false")
        << ",\"bus_master_enabled\":" << ((pci_command_ & 4) ? "true" : "false")
        << ",\"msi_enabled\":" << (msi_enabled_ ? "true" : "false") << '}';
    out << ",\"pcie_link\":";
    pcie_.write_json(out);
    const auto& bus = memory_.bus_stats();
    out << ",\"vram_payload_transport\":{\"optional_beat_bits\":512,\"compiled\":"
        << (GpuVram::bus512_compiled() ? "true" : "false") << ",\"enabled\":"
        << (memory_.bus512_enabled() ? "true" : "false") << ",\"inline_max_bytes\":" << vram_bus::kInlineBurstBytes
        << ",\"physical_bus_claimed\":false,\"calls\":" << bus.calls << ",\"bytes\":" << bus.bytes
        << ",\"beat512_bytes\":" << bus.beat512_bytes << ",\"tail_bytes\":" << bus.tail_bytes
        << ",\"host_bulk_bytes\":" << bus.bulk_bytes << ",\"overlap_bytes\":" << bus.overlap_bytes
        << ",\"baseline_bytes\":" << bus.baseline_bytes << '}';
    const auto parallel = parallel_io_stats();
    const auto cycles = clock_ ? clock_() : 0;
    out << ",\"laplace_frame_enabled\":" << (laplace_frame_ ? "true" : "false")
        << ",\"laplace_frame_requests\":" << laplace_frame_requests_
        << ",\"laplace_frame_ok\":" << laplace_frame_ok_
        << ",\"gpu_mmio_writes\":" << mmio_writes_
        << ",\"gpu_framebuffer_mmio_writes\":" << framebuffer_mmio_writes_
        << ",\"display\":{\"owned\":" << (scanout_.owned() ? "true" : "false")
        << ",\"width\":" << scanout_.width() << ",\"height\":" << scanout_.height()
        << ",\"pitch\":" << scanout_.pitch() << ",\"resident_bytes\":" << scanout_.bytes()
        << ",\"acquires\":" << display_acquires_ << ",\"releases\":" << display_releases_
        << ",\"bar_write_bytes\":" << display_write_bytes_
        << ",\"vram_presentations\":" << display_presentations_
        << ",\"vram_present_bytes\":" << display_present_bytes_
        << ",\"ram_presentations\":" << ram_presentations_
        << ",\"ram_present_bytes\":" << ram_present_bytes_
        << ",\"ram_present_dma_spans\":" << ram_present_spans_
        << ",\"ram_present_metadata_bytes\":" << ram_present_metadata_bytes_ << '}'
        << ",\"logical_vram_bytes\":" << GpuVram::kBytes
        << ",\"virtual_clock_hz\":" << RW_PRIME_COMPONENT_HZ
        << ",\"power_on_tick\":" << power_on_tick_
        << ",\"clock_cycles\":" << cycles
        << ",\"vram_clock_hz\":" << RW_PRIME_COMPONENT_HZ
        << ",\"vram_clock_cycles\":" << cycles
        << ",\"qssd_ready\":" << (memory_.backing_ready() ? "true" : "false")
        << ",\"quantum_vram\":{\"logical_bytes\":" << GpuVram::kBytes
        << ",\"logical_byte_base\":" << quantum_base
        << ",\"max_transfer_bytes\":" << RWGPU_QUANTUM_TRANSFER_BYTES
        << ",\"engine_reads\":" << quantum_loads_ << ",\"cache_hits\":" << quantum_hits_
        << ",\"engine_writes\":" << quantum_stores_ << ",\"gates\":" << quantum_gates_
        << ",\"gate_blocks\":" << quantum_blocks_ << ",\"unavailable\":" << quantum_unavailable_
        << ",\"saved_bytes\":" << quantum_saved_ << ",\"restored_bytes\":" << quantum_restored_
        << ",\"state_saves\":" << state_saves_ << ",\"state_restores\":" << state_restores_
        << ",\"last_state_bytes\":" << state_payload_ << '}'
        << ",\"qssd_backing_bytes\":" << memory_.journal_bytes()
        << ",\"qssd_vram_commits\":" << memory_.commits()
        << ",\"stage_bytes\":" << stage_.size()
        << ",\"resident_vram_bytes\":" << memory_.resident_bytes()
        << ",\"cached_payload_bytes\":" << memory_.cached_payload_bytes()
        << ",\"cache_reserved_bytes\":" << memory_.cache_reserved_bytes()
        << ",\"vram_read_cache_hits\":" << memory_.read_hits()
        << ",\"vram_backend_reads\":" << memory_.backend_reads()
        << ",\"resident_download_bytes\":" << resident_download_bytes_
        << ",\"vram_read_view_enabled\":" << (REVERSE_WINDOWS_GPU_READ_VIEW ? "true" : "false")
        << ",\"vram_write_view_enabled\":" << (REVERSE_WINDOWS_GPU_WRITE_VIEW ? "true" : "false")
        << ",\"vram_read_view_bytes\":" << read_view_bytes_
        << ",\"vram_write_view_bytes\":" << write_view_bytes_
        << ",\"c13_geometry_cache_bytes\":" << memory_.draw_resident_bytes()
        << ",\"c13_geometry_page_uploads\":" << memory_.draw_page_uploads()
        << ",\"c13_geometry_page_reuses\":" << memory_.draw_page_reuses()
        << ",\"parallel_qssd_read_bytes\":" << parallel.read_bytes
        << ",\"parallel_qssd_write_bytes\":" << parallel.write_bytes
        << ",\"parallel_qssd_peak_workers\":" << parallel.peak_workers
        << ",\"uploads\":" << commands_[RWGPU_UPLOAD] << ",\"downloads\":" << commands_[RWGPU_DOWNLOAD]
        << ",\"vram_copies\":" << commands_[RWGPU_COPY] << ",\"index_sums\":" << commands_[RWGPU_SUM_INDICES]
        << ",\"status\":" << status_ << ",\"ticket\":" << completed_
        << ",\"writes\":" << commands_[RWGPU_WRITE] << ",\"reads\":" << commands_[RWGPU_READ]
        << ",\"draw_requests\":" << commands_[RWGPU_DRAW] + commands_[RWGPU_DRAW_VRAM] +
                                     commands_[RWGPU_DRAW_RAM] + commands_[RWGPU_DRAW_READBACK] + commands_[RWGPU_DRAW_ETHER_MASK] +
                                     commands_[RWGPU_DRAW_EFFECTS]
        << ",\"vram_draw_requests\":" << commands_[RWGPU_DRAW_VRAM]
        << ",\"ram_draw_requests\":" << commands_[RWGPU_DRAW_RAM] << ",\"draws\":" << draws_
        << ",\"alpha_draw_ticket\":" << alpha_draw_ticket_
        << ",\"color_reads\":" << commands_[RWGPU_READ_COLOR] + commands_[RWGPU_READ_COLOR_RAM]
        << ",\"color_dma_reads\":" << commands_[RWGPU_READ_COLOR_RAM]
        << ",\"frame_dma_requests\":" << commands_[RWGPU_DRAW_READBACK]
        << ",\"frame_dma_completions\":" << frame_dma_completions_
        << ",\"frame_dma_bytes\":" << frame_dma_bytes_
        << ",\"scheduler_fence\":" << fence_last_
        << ",\"scheduler_submissions\":" << commands_[RWGPU_SUBMIT_DMA]
        << ",\"scheduler_faults\":" << scheduler_faults_
        << ",\"scheduler_draw_ticket\":" << scheduled_draw_ticket_
        << ",\"scheduler_upload_bytes\":" << paging_upload_bytes_
        << ",\"scheduler_download_bytes\":" << paging_download_bytes_
        << ",\"scheduler_msi\":" << msi_messages_
        << ",\"source_triangles\":" << source_triangles_ << ",\"submitted_triangles\":" << vertex_bytes_ / sizeof(RwGpuVertex) / 3
        << ",\"vertex_bytes\":" << vertex_bytes_ << ",\"presented_bytes\":" << presented_bytes_
        << ",\"planned_triangles\":" << drawn_triangles_
        << ",\"backend_frames\":" << backend_frames_
        << ",\"replayed_frames\":" << replayed_frames_
        << ",\"backend_readback_bytes\":" << readback_bytes_
        << ",\"avoided_readback_bytes\":" << avoided_readback_bytes_
        << ",\"backend_vertex_bytes\":" << uploaded_vertex_bytes_
        << ",\"replay_avoided_vertex_bytes\":" << avoided_vertex_bytes_
        << ",\"ether_mask_requests\":" << commands_[RWGPU_DRAW_ETHER_MASK]
        << ",\"ether_mask_triangles\":" << mask_triangles_
        << ",\"ether_mask_rejected_triangles\":" << mask_rejected_
        << ",\"graphics_serial\":" << work_.snapshot()->serial
        << ",\"renderer_ready_at_power_on\":" << (renderer_ready_at_power_on_ ? "true" : "false")
        << ",\"renderer_prepare_ns\":" << renderer_prepare_ns_
        << ",\"renderer\":" << cosmic_pc::PcMachine::quote(renderer_name_)
        << ",\"renderer_scope\":\"host-gles\""
        << ",\"renderer_failures\":" << renderer_failures_
        << ",\"last_renderer_error\":" << cosmic_pc::PcMachine::quote(last_renderer_error_.data())
        << ",\"hardware_reported\":" << (hardware_ ? "true" : "false")
        << ",\"submit_and_present_ns\":" << host_ns_ << ",\"render_and_readback_ns\":" << backend_ns_
        << ",\"gpu_query_ns\":";
    if (gpu_ns_) out << *gpu_ns_; else out << "null";
#ifdef REVERSE_WINDOWS_GLES_GUEST
    out << ",\"effects\":{\"requests\":" << commands_[RWGPU_DRAW_EFFECTS]
        << ",\"frames\":" << effect_frames_ << ",\"logical_population\":\"" << effect_stats_.population << '"'
        << ",\"anchors\":" << effect_stats_.anchors << ",\"projected\":" << effect_stats_.projected
        << ",\"culled\":" << effect_stats_.anchors - effect_stats_.projected
        << ",\"merged\":" << effect_stats_.merged << ",\"preserved\":" << effect_stats_.preserved
        << ",\"submitted\":" << effect_stats_.projected - effect_stats_.merged
        << ",\"vertex_bytes\":" << effect_vertex_bytes_ << '}';
#endif
    out << '}';
  }

  const C08Scanout* active_scanout() const noexcept { return scanout_.owned() ? &scanout_ : nullptr; }
  C08Scanout* active_scanout() noexcept { return scanout_.owned() ? &scanout_ : nullptr; }

 private:
  static bool program_bar(std::uint32_t& address, bool& probing, std::uint32_t size,
                          std::uint32_t value) noexcept {
    const auto old_address = address;
    const bool was_probing = probing;
    probing = value == UINT32_MAX;
    if (!probing) {
      const auto base = value & ~(size - 1);
      address = base >= pci_window_start && base <= pci_window_end - size ? base : 0;
    }
    return address != old_address || probing != was_probing;
  }

  static bool bar_claims(std::uint32_t base, std::uint32_t size, bool probing,
                         std::uint64_t address, std::size_t bytes) noexcept {
    return bytes && base && !probing && address < std::uint64_t(base) + size &&
           (address >= base || bytes > base - address);
  }

  bool control_claims(std::uint64_t address, std::size_t bytes) const noexcept {
    return bar_claims(bar_, RWGPU_BAR_BYTES, probe_bar_, address, bytes);
  }
  bool claims_scanout64(std::uint64_t address) const noexcept {
    return (pci_command_ & 2) && !(address & 7U) && !control_claims(address, 8) &&
           bar_claims(scanout_bar_, RWGPU_SCANOUT_BAR_BYTES, probe_scanout_bar_, address, 1);
  }

  template<class Value>
  Value read_scanout(std::uint64_t address) const {
    const auto screen = pc_.video_info();
    const auto offset = address - scanout_bar_;
    const auto visible = std::min<std::uint64_t>(screen.byte_size, RWGPU_SCANOUT_BAR_BYTES);
    std::array<std::uint8_t, sizeof(Value)> bytes;
    bytes.fill(0xff);
    if (scanout_.owned()) {
      scanout_.read(offset, bytes.data(), bytes.size());
    } else if (screen.graphics && offset < visible) {
      pc_.cpu.memory.read_block(screen.physical_address + offset, bytes.data(),
                                std::min<std::uint64_t>(bytes.size(), visible - offset));
    }
    std::uint64_t result = 0;
    for (unsigned i = 0; i < bytes.size(); ++i) result |= std::uint64_t(bytes[i]) << (8U * i);
    return static_cast<Value>(result);
  }

  template<class Value>
  void write_scanout(std::uint64_t address, Value value) {
    ++mmio_writes_;
    const auto screen = pc_.video_info();
    const auto offset = address - scanout_bar_;
    const auto visible = std::min<std::uint64_t>(screen.byte_size, RWGPU_SCANOUT_BAR_BYTES);
    std::array<std::uint8_t, sizeof(Value)> bytes;
    for (unsigned i = 0; i < bytes.size(); ++i) bytes[i] = std::uint8_t(value >> (8U * i));
    if (scanout_.owned()) {
      const auto written = scanout_.write(offset, bytes.data(), bytes.size());
      if (!written) return;
      display_write_bytes_ += written;
    } else {
      if (!screen.graphics || offset >= visible) return;
      pc_.cpu.memory.write_block(screen.physical_address + offset, bytes.data(),
                                 std::min<std::uint64_t>(bytes.size(), visible - offset));
    }
    ++framebuffer_mmio_writes_;
  }
  struct Partial { unsigned reg = UINT32_MAX, value = 0, written = 0; };
  cosmic_pc::PcMachine& pc_;
  PcieEndpoint pcie_{16};
  GpuVram memory_;
  C08Scanout scanout_;
  std::uint64_t display_acquires_ = 0, display_releases_ = 0, display_write_bytes_ = 0;
  std::uint64_t display_presentations_ = 0, display_present_bytes_ = 0;
  std::uint64_t ram_presentations_ = 0, ram_present_bytes_ = 0;
  std::uint64_t ram_present_spans_ = 0, ram_present_metadata_bytes_ = 0;
  C08PresentPlan present_plan_;
  std::vector<std::uint8_t> present_descriptor_;
  QuantumVramBacking quantum_state_;
  std::uint64_t state_saves_ = 0, state_restores_ = 0, state_payload_ = 0;
  Msi msi_;
  Clock clock_;
  std::uint64_t power_on_tick_ = 0;
  static constexpr auto quantum_base = cosmic_pc::PcMachine::kEtherMemoryLogicalByteBase;
  static_assert(RWGPU_QUANTUM_TRANSFER_BYTES == mundo_x::InfiniteSession::pc_window_bytes);
  static_assert(sizeof(RwGpuQuantumGate) == 24 && RWGPU_QUANTUM_MAX_GATES * sizeof(RwGpuQuantumGate) <= RWGPU_STAGE_BYTES);
  std::array<std::uint8_t, RWGPU_QUANTUM_TRANSFER_BYTES> quantum_cache_{};
  std::size_t quantum_cached_size_ = 0;
  std::uint64_t quantum_cached_at_ = 0, quantum_cached_epoch_ = 0;
  std::uint64_t quantum_hits_ = 0, quantum_loads_ = 0, quantum_stores_ = 0;
  std::uint64_t quantum_gates_ = 0, quantum_saved_ = 0, quantum_restored_ = 0, quantum_unavailable_ = 0;
  std::uint64_t quantum_blocks_ = 0;
  bool quantum_cache_enabled_ = true;
  xgpu::GuestTriangleWork planner_;
  using RenderPlan = std::shared_ptr<const xgpu::GuestTrianglePlan>;
  qssd::GraphicsWorkMemory<RenderPlan> work_;
  std::array<std::uint64_t, RWGPU_PRESENT_RAM + 1> commands_{};
  // Session work counters span guest resets, just like draws_ and the PCI command counts.
  std::uint64_t backend_frames_ = 0, replayed_frames_ = 0, readback_bytes_ = 0, avoided_readback_bytes_ = 0;
  std::uint64_t uploaded_vertex_bytes_ = 0, avoided_vertex_bytes_ = 0, mask_triangles_ = 0, mask_rejected_ = 0;
  std::uint64_t draws_ = 0, source_triangles_ = 0, drawn_triangles_ = 0;
  std::uint64_t vertex_bytes_ = 0, presented_bytes_ = 0, host_ns_ = 0, backend_ns_ = 0;
  std::uint64_t result_ = 0, resident_download_bytes_ = 0;
  std::uint64_t read_view_bytes_ = 0, write_view_bytes_ = 0;
  std::uint64_t frame_dma_completions_ = 0, frame_dma_bytes_ = 0;
  std::uint64_t scheduler_faults_ = 0, msi_messages_ = 0;
  std::uint64_t paging_upload_bytes_ = 0, paging_download_bytes_ = 0;
  std::optional<std::uint64_t> gpu_ns_;
  bool hardware_ = false, renderer_ready_at_power_on_ = false;
  std::uint64_t renderer_prepare_ns_ = 0, renderer_failures_ = 0;
  std::string renderer_name_;
  std::array<char, 192> last_renderer_error_{};
  std::array<std::uint32_t, 7> params_{};
  std::array<std::uint32_t, 3> direct_params_{};
  std::uint32_t pci_command_ = 0, bar_ = RWGPU_BAR_DEFAULT, scanout_bar_ = RWGPU_SCANOUT_BAR_DEFAULT;
  std::uint32_t status_ = RWGPU_IDLE, completed_ = 0;
  std::uint64_t pci_id_reads_ = 0, bar_magic_reads_ = 0;
  std::uint64_t mmio_writes_ = 0, framebuffer_mmio_writes_ = 0;
  bool laplace_frame_ = false;
  std::uint64_t laplace_frame_requests_ = 0, laplace_frame_ok_ = 0;
  std::uint32_t alpha_draw_ticket_ = 0;
  std::uint32_t msi_address_ = 0;
  std::uint16_t msi_data_ = 0;
  bool msi_enabled_ = false;
  std::uint32_t fence_last_ = 0, fence_preempt_ = 0, preempt_last_ = 0, fence_fault_ = 0;
  std::uint32_t irq_status_ = 0, scheduled_draw_ticket_ = 0;
  Partial pending_{};
  bool probe_bar_ = false, probe_scanout_bar_ = false;
  std::vector<std::uint8_t> stage_, transfer_, dma_commands_;
#ifdef REVERSE_WINDOWS_GLES_GUEST
  std::optional<regraphics::GuestRenderer> renderer_;
  EffectFieldStats effect_stats_;
  std::uint64_t effect_frames_ = 0, effect_vertex_bytes_ = 0;
  RenderPlan previous_plan_;
  unsigned previous_width_ = 0, previous_height_ = 0, previous_clear_ = 0;
  bool previous_alpha_ = false;
  std::vector<std::uint8_t> bgrx_, color_;
  std::vector<xgpu::GuestVertex> vertices_;
#endif

  static bool command_register(unsigned reg) noexcept {
    return reg >= RWGPU_REG_OFFSET_LO && reg <= RWGPU_REG_DOORBELL;
  }
  static bool direct_register(unsigned reg) noexcept {
    return reg >= RWGPU_REG_AUX_LO && reg <= RWGPU_REG_LENGTH_HI;
  }
  void commit_register(unsigned reg, std::uint32_t value) {
    if (reg == RWGPU_REG_LAPLACE_FRAME && laplace_frame_) {
      ++laplace_frame_requests_;
      params_.back()=value;
      dispatch(RWGPU_DRAW_READBACK);
      if (status_==RWGPU_OK) ++laplace_frame_ok_;
    } else if (reg == RWGPU_REG_DOORBELL) dispatch(value);
    else if (reg == RWGPU_REG_IRQ_ACK) irq_status_ &= ~value;
    else if (reg == RWGPU_REG_ENGINE_RESET) { if (value == 1) reset_engine(); }
    else if (command_register(reg)) params_[(reg - RWGPU_REG_OFFSET_LO) / 4] = value;
    else if (direct_register(reg)) direct_params_[(reg - RWGPU_REG_AUX_LO) / 4] = value;
  }
  static std::uint64_t wide(std::uint32_t lo, std::uint32_t hi) noexcept {
    return (std::uint64_t(hi) << 32) | lo;
  }

  std::uint32_t word(unsigned reg) const noexcept {
    switch (reg) {
      case RWGPU_REG_MAGIC: return RWGPU_MAGIC;
      case RWGPU_REG_ABI: return RWGPU_ABI;
      case RWGPU_REG_LOGICAL_LO: return static_cast<std::uint32_t>(GpuVram::kBytes);
      case RWGPU_REG_LOGICAL_HI: return static_cast<std::uint32_t>(GpuVram::kBytes >> 32);
      case RWGPU_REG_CAPS:
        return RWGPU_CAP_VRAM | RWGPU_CAP_DIRECT_VRAM | RWGPU_CAP_SUM_INDICES | RWGPU_CAP_QUANTUM_VRAM |
               RWGPU_CAP_QUANTUM_STATE | RWGPU_CAP_QUANTUM_BLOCK | RWGPU_CAP_SCANOUT | RWGPU_CAP_PRESENT_RAM
#ifdef REVERSE_WINDOWS_GLES_GUEST
            | (laplace_frame_ ? unsigned(RWGPU_CAP_LAPLACE_FRAME) : 0U)
            | RWGPU_CAP_ETHER_MASK | RWGPU_CAP_TRIANGLES | RWGPU_CAP_DRAW_VRAM | RWGPU_CAP_COLOR_DMA |
              RWGPU_CAP_DRAW_RAM | RWGPU_CAP_COLOR_ALPHA | RWGPU_CAP_DRAW_READBACK | RWGPU_CAP_EFFECTS |
              (msi_ ? RWGPU_CAP_WDDM_SCHEDULER : 0)
#endif
            ;
      case RWGPU_REG_STATUS: return status_;
      case RWGPU_REG_COMPLETED: return completed_;
      case RWGPU_REG_FORMAT: return sizeof(RwGpuVertex);
      case RWGPU_REG_MODE_WIDTH: return scanout_.owned() ? scanout_.width() : pc_.video_info().graphics ? pc_.video_info().width : 0;
      case RWGPU_REG_MODE_HEIGHT: return scanout_.owned() ? scanout_.height() : pc_.video_info().graphics ? pc_.video_info().height : 0;
      case RWGPU_REG_MODE_PITCH: return scanout_.owned() ? scanout_.pitch() : pc_.video_info().graphics ? pc_.video_info().pitch : 0;
      case RWGPU_REG_SCANOUT_FORMAT: return RWGPU_SCANOUT_BGRX8888;
      case RWGPU_REG_DISPLAY_OWNED: return scanout_.owned();
      case RWGPU_REG_VRAM_BATCH_BYTES: return RWGPU_VRAM_BATCH_BYTES;
      case RWGPU_REG_QUANTUM_MAX: return RWGPU_QUANTUM_TRANSFER_BYTES;
      case RWGPU_REG_QUANTUM_BASE_LO: return std::uint32_t(quantum_base);
      case RWGPU_REG_QUANTUM_BASE_HI: return std::uint32_t(quantum_base >> 32);
      case RWGPU_REG_QUANTUM_MAX_GATES: return RWGPU_QUANTUM_MAX_GATES;
      case RWGPU_REG_DIRECT_MAX: return GpuVram::kTransferBytes;
      case RWGPU_REG_BUS_MASTER: return (pci_command_ & 4U) != 0;
      case RWGPU_REG_FENCE_LAST: return fence_last_;
      case RWGPU_REG_IRQ_STATUS: return irq_status_;
      case RWGPU_REG_FENCE_PREEMPT: return fence_preempt_;
      case RWGPU_REG_PREEMPT_LAST: return preempt_last_;
      case RWGPU_REG_FENCE_FAULT: return fence_fault_;
      case RWGPU_REG_SCHEDULED_DRAW_TICKET: return scheduled_draw_ticket_;
      case RWGPU_REG_RESULT_LO: return std::uint32_t(result_);
      case RWGPU_REG_RESULT_HI: return std::uint32_t(result_ >> 32);
      default:
        if (command_register(reg) && reg != RWGPU_REG_DOORBELL)
          return params_[(reg - RWGPU_REG_OFFSET_LO) / 4];
        return direct_register(reg) ? direct_params_[(reg - RWGPU_REG_AUX_LO) / 4] : 0;
    }
  }

  void dispatch(std::uint32_t op) noexcept {
    const auto ticket = params_.back();
    auto next_ticket = completed_ + 1;
    if (!next_ticket) next_ticket = 1;
    if (ticket != next_ticket) { status_ = RWGPU_INVALID; return; }
    result_ = 0;
    try {
      if (op >= RWGPU_WRITE && op < commands_.size()) ++commands_[op];
      const auto offset = wide(params_[0], params_[1]);
      const auto auxiliary = wide(direct_params_[0], direct_params_[1]);
      const auto count = wide(params_[2], direct_params_[2]);
      switch (op) {
        case RWGPU_DISPLAY_ACQUIRE:
          status_ = offset || auxiliary || count ? unsigned(RWGPU_INVALID) : acquire_display();
          break;
        case RWGPU_DISPLAY_RELEASE:
          if (offset || auxiliary || count) status_ = RWGPU_INVALID;
          else { release_display(); status_ = RWGPU_OK; }
          break;
        case RWGPU_PRESENT_RAM:
          status_ = auxiliary ? unsigned(RWGPU_INVALID) : present_ram(offset, count);
          break;
        case RWGPU_PRESENT_VRAM:
          status_ = auxiliary ? unsigned(RWGPU_INVALID) : present_vram(offset, count, params_[3], params_[4]);
          break;
        case RWGPU_WRITE: case RWGPU_READ: status_ = staged_transfer(op, offset, params_[2]); break;
        case RWGPU_DRAW: status_ = draw(op, offset, params_[2], 0); break;
        case RWGPU_DRAW_VRAM: case RWGPU_DRAW_RAM: case RWGPU_DRAW_ETHER_MASK:
          status_ = count > UINT32_MAX ? unsigned(RWGPU_INVALID) : draw(op, auxiliary, params_[2], offset);
          break;
        case RWGPU_DRAW_READBACK:
          status_ = count > UINT32_MAX ? unsigned(RWGPU_INVALID) :
              draw(RWGPU_DRAW_RAM, RWGPU_DRAW_COLOR_ALPHA, params_[2], offset, auxiliary);
          break;
        case RWGPU_DRAW_EFFECTS:
          status_ = auxiliary || count > stage_.size() ? unsigned(RWGPU_INVALID) :
              draw_effects(offset, std::size_t(count));
          break;
        case RWGPU_READ_COLOR: status_ = read_color(offset, params_[2]); break;
        case RWGPU_READ_COLOR_RAM: status_ = read_color_ram(offset, auxiliary, count); break;
        case RWGPU_UPLOAD: case RWGPU_DOWNLOAD: case RWGPU_COPY:
          status_ = direct_transfer(op, offset, auxiliary, count);
          break;
        case RWGPU_QUANTUM_STORE: case RWGPU_QUANTUM_LOAD:
        case RWGPU_QUANTUM_SAVE: case RWGPU_QUANTUM_RESTORE:
        case RWGPU_QUANTUM_H: case RWGPU_QUANTUM_CX:
          status_ = quantum_command(op, offset, auxiliary, count);
          break;
        case RWGPU_QUANTUM_BLOCK:
          status_ = offset || auxiliary || count > stage_.size() ? unsigned(RWGPU_INVALID) :
              quantum_block(stage_.data(), std::size_t(count));
          break;
        case RWGPU_QUANTUM_CHECKPOINT_STATE: case RWGPU_QUANTUM_RESTORE_STATE: {
          if (offset || auxiliary || count) { status_ = RWGPU_INVALID; break; }
          if (!memory_.backing_ready()) { status_ = RWGPU_UNAVAILABLE; break; }
          const bool save = op == RWGPU_QUANTUM_CHECKPOINT_STATE;
          std::size_t bytes = 0;
          status_ = quantum_state_.transfer(*pc_.quantum_session, save, bytes);
          if (status_ == RWGPU_OK) {
            if (save) ++state_saves_; else ++state_restores_;
            state_payload_ = bytes;
          }
          break;
        }
        case RWGPU_SUM_INDICES: status_ = sum_indices(count); break;
        case RWGPU_SUBMIT_DMA: status_ = execute_dma(offset, auxiliary, count); break;
        case RWGPU_PREEMPT:
          status_ = msi_ && auxiliary <= UINT32_MAX && !offset && !count ? RWGPU_OK : RWGPU_INVALID;
          break;
        default: status_ = RWGPU_BAD_COMMAND;
      }
    } catch (const std::invalid_argument&) {
      status_ = RWGPU_INVALID;
    } catch (...) {
      status_ = RWGPU_FAILED;
    }
    completed_ = ticket;
    // The PCI ticket and any DMA writes are visible before raising the MSI.
    if (op == RWGPU_SUBMIT_DMA && direct_params_[1] == 0) {
      if (status_ == RWGPU_OK) {
        fence_last_ = direct_params_[0];
        irq_status_ |= RWGPU_IRQ_COMPLETE;
      } else {
        if (!(irq_status_ & RWGPU_IRQ_FAULT)) fence_fault_ = direct_params_[0];
        irq_status_ |= RWGPU_IRQ_FAULT;
        ++scheduler_faults_;
      }
      send_msi();
    }
    if (op == RWGPU_PREEMPT && status_ == RWGPU_OK) {
      fence_preempt_ = direct_params_[0];
      preempt_last_ = fence_last_;
      irq_status_ |= RWGPU_IRQ_PREEMPT;
      send_msi();
    }
  }

  void reset_engine() noexcept {
#ifdef REVERSE_WINDOWS_GLES_GUEST
    previous_plan_.reset();
#endif
    fence_last_ = fence_preempt_ = preempt_last_ = fence_fault_ = irq_status_ = scheduled_draw_ticket_ = 0;
  }

  unsigned acquire_display() {
    if (scanout_.owned()) return RWGPU_OK;
    const auto mode = pc_.video_info();
    if (!mode.graphics || !C08Scanout::valid_mode(mode.width, mode.height, mode.pitch) ||
        mode.byte_size != std::uint64_t(mode.pitch) * mode.height) return RWGPU_UNAVAILABLE;
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(mode.byte_size));
    pc_.cpu.memory.read_block(mode.physical_address, pixels.data(), pixels.size());
    scanout_.acquire(mode.width, mode.height, mode.pitch, std::move(pixels));
    ++display_acquires_;
    return RWGPU_OK;
  }

  void release_display() noexcept {
    if (scanout_.owned()) ++display_releases_;
    scanout_.release();
  }

  unsigned present_vram(std::uint64_t offset, std::uint64_t bytes, unsigned width, unsigned height) {
    if (!scanout_.owned()) return RWGPU_UNAVAILABLE;
    if (width != scanout_.width() || height != scanout_.height() ||
        bytes != std::uint64_t(width) * height * 4 || !GpuVram::valid_range(offset, bytes))
      return RWGPU_INVALID;
    // A resident view is immutable during this synchronous VM-thread command.
    // Host scanout owns a separate vector, so no VRAM cache update can alias it.
    const std::uint8_t* source = nullptr;
#if REVERSE_WINDOWS_GPU_RESIDENT_PRESENT
    source = memory_.resident_read(offset, static_cast<std::size_t>(bytes));
#endif
    if (!source) {
      // Read the complete source before changing any display byte; backend
      // failures leave both the visible image and dirty tracking unchanged.
      transfer_.resize(static_cast<std::size_t>(bytes));
      const auto result = memory_.read(offset, transfer_.data(), transfer_.size());
      if (result != GpuVram::Result::Complete) return result_status(result);
      source = transfer_.data();
    }
#if REVERSE_WINDOWS_GPU_RESIDENT_PRESENT
    if (scanout_.pitch() == std::size_t(width) * 4) {
      scanout_.write(0, source, static_cast<std::size_t>(bytes));
    } else
#endif
    {
      for (unsigned y = 0; y < height; ++y)
        scanout_.write(std::uint64_t(y) * scanout_.pitch(), source + std::size_t(y) * width * 4,
                       std::size_t(width) * 4);
    }
    ++display_presentations_;
    display_present_bytes_ += bytes;
    result_ = bytes;
    return RWGPU_OK;
  }

  unsigned present_ram(std::uint64_t address, std::uint64_t count) {
    if (!scanout_.owned() || !(pci_command_ & 4U)) return RWGPU_UNAVAILABLE;
    if (count < sizeof(RwGpuPresentRam) || count > RWGPU_PRESENT_RAM_DESCRIPTOR_BYTES ||
        !ordinary_ram(address, std::size_t(count))) return RWGPU_INVALID;
    // Snapshot metadata exactly once. All allocations, validation and source
    // reads finish before publishing any pixel or dirty region.
    present_descriptor_.resize(std::size_t(count));
    dma_read(address, present_descriptor_.data(), present_descriptor_.size());
    if (!present_plan_.prepare(present_descriptor_.data(), present_descriptor_.size(),
        scanout_.width(), scanout_.height(), [this](std::uint64_t at, std::size_t bytes) {
          return ordinary_ram(at, bytes);
        })) return RWGPU_INVALID;
    transfer_.resize(present_plan_.bytes);
    for (const auto& span : present_plan_.spans)
      dma_read(span.address, transfer_.data() + span.output, span.bytes);
    for (const auto& item : present_plan_.rectangles) {
      const auto& rect = item.rect;
      const auto* source = transfer_.data() + item.payload;
      const auto row_bytes = std::size_t(rect.width) * 4;
      if (!rect.x && row_bytes == scanout_.pitch()) {
        scanout_.write(std::uint64_t(rect.y) * scanout_.pitch(), source, row_bytes * rect.height);
      } else {
        for (unsigned row = 0; row < rect.height; ++row)
          scanout_.write(std::uint64_t(rect.y + row) * scanout_.pitch() + rect.x * 4,
                         source + row * row_bytes, row_bytes);
      }
    }
    ++ram_presentations_;
    ram_present_bytes_ += present_plan_.bytes;
    ram_present_spans_ += present_plan_.spans.size();
    ram_present_metadata_bytes_ += count;
    result_ = present_plan_.bytes;
    return RWGPU_OK;
  }

  void send_msi() noexcept {
    if (msi_enabled_ && msi_ && msi_(msi_address_, msi_data_)) ++msi_messages_;
  }

  static unsigned result_status(GpuVram::Result result) noexcept {
    if (result == GpuVram::Result::Complete) return RWGPU_OK;
    return result == GpuVram::Result::InvalidRange ? RWGPU_INVALID : RWGPU_FAILED;
  }

  unsigned staged_transfer(unsigned op, std::uint64_t offset, unsigned bytes) {
    if (!bytes || bytes > RWGPU_VRAM_BATCH_BYTES || bytes % GpuVram::kPageBytes ||
        offset % GpuVram::kPageBytes || !GpuVram::valid_range(offset, bytes) ||
        (op == RWGPU_WRITE && stage_.empty())) return RWGPU_INVALID;
    if (stage_.empty()) stage_.resize(RWGPU_STAGE_BYTES);
    return result_status(op == RWGPU_READ ? memory_.read(offset, stage_.data(), bytes)
                                         : memory_.write(offset, stage_.data(), bytes));
  }

  void read_quantum(std::uint64_t offset, std::uint8_t* out, std::size_t count) {
    auto& session = *pc_.quantum_session;
    const auto epoch = session.epoch();
    if (quantum_cached_size_ && quantum_cached_epoch_ == epoch && offset >= quantum_cached_at_ &&
        offset + count <= quantum_cached_at_ + quantum_cached_size_) {
      std::memcpy(out, quantum_cache_.data() + (offset - quantum_cached_at_), count);
      ++quantum_hits_;
      return;
    }
    session.qload_pc_bytes(quantum_base + offset, out, count);
    ++quantum_loads_;
    // A CPU write, restore, gate or measurement on this shared session
    // invalidates the observation, including writes between the two locks.
    if (quantum_cache_enabled_ && session.epoch() == epoch) {
      std::memcpy(quantum_cache_.data(), out, count);
      quantum_cached_at_ = offset;
      quantum_cached_size_ = count;
      quantum_cached_epoch_ = epoch;
    }
  }

  unsigned quantum_command(unsigned op, std::uint64_t offset, std::uint64_t aux, std::uint64_t count) {
    auto& session = *pc_.quantum_session;
    try {
      if (op == RWGPU_QUANTUM_H || op == RWGPU_QUANTUM_CX) {
        constexpr auto bits = GpuVram::kBytes * 8;
        const bool pair = op == RWGPU_QUANTUM_CX;
        if (count || offset >= bits || (pair ? aux >= bits || aux == offset : aux != 0))
          return RWGPU_INVALID;
        const auto target = pair ? std::to_string(quantum_base * 8 + aux) : std::string{};
        session.apply({{pair ? 'C' : 'H', std::to_string(quantum_base * 8 + offset), target}});
        ++quantum_gates_;
        return RWGPU_OK;
      }
      if (aux || !count || count > RWGPU_QUANTUM_TRANSFER_BYTES || !GpuVram::valid_range(offset, count))
        return RWGPU_INVALID;
      std::array<std::uint8_t, RWGPU_QUANTUM_TRANSFER_BYTES> data;
      if (op == RWGPU_QUANTUM_LOAD || op == RWGPU_QUANTUM_SAVE) {
        read_quantum(offset, data.data(), count);
        if (op == RWGPU_QUANTUM_LOAD) {
          if (stage_.empty()) stage_.resize(RWGPU_STAGE_BYTES);
          std::copy_n(data.data(), count, stage_.data());
        } else {
          const auto result = memory_.write(offset, data.data(), count);
          if (result != GpuVram::Result::Complete) return result_status(result);
          quantum_saved_ += count;
        }
      } else {
        if (op == RWGPU_QUANTUM_RESTORE) {
          const auto result = memory_.read(offset, data.data(), count);
          if (result != GpuVram::Result::Complete) return result_status(result);
        } else {
          if (stage_.empty()) return RWGPU_INVALID;
          std::copy_n(stage_.data(), count, data.data());
        }
        session.qstore_pc_bytes(quantum_base + offset, data.data(), count);
        ++quantum_stores_;
        if (op == RWGPU_QUANTUM_RESTORE) quantum_restored_ += count;
      }
      return RWGPU_OK;
    } catch (const std::runtime_error&) {
      // InfiniteCore rejects non-basis operands and exhausted state budgets
      // before committing any changes to the session or a destination.
      ++quantum_unavailable_;
      return RWGPU_QUANTUM_UNAVAILABLE;
    }
  }

  bool ordinary_ram(std::uint64_t address, std::size_t size) const {
    const auto& cpu = pc_.cpu;
    using Pc = cosmic_pc::PcMachine;
    const auto top = cpu.memory.size();
    if (address > top || size > top - address) return false;
    if (!size) return true;
    const auto overlaps = [&](std::uint64_t base, std::uint64_t length) {
      return address < base + length && base < address + size;
    };
    using Video = cosmic_pc::PcVideo;
    return !overlaps(Pc::kConventionalRamEnd, Pc::kExtendedRamStart - Pc::kConventionalRamEnd) &&
           !overlaps(Pc::kIoApicAddress, Pc::kLegacyPhysicalLimit - Pc::kIoApicAddress) &&
           !overlaps(pci_window_start, pci_window_bytes) &&
           (!Video::available(cpu.memory) || !overlaps(Video::kFramebufferAddress, Video::kApertureBytes)) &&
           (!cpu.memory.has_window() || !overlaps(cpu.memory.window_base(), cpu.memory.window_bytes())) &&
           (!cpu.mmio_range_claim_hook || !cpu.mmio_range_claim_hook(address, size));
  }

  LaplaceDma* joint_dma_=nullptr;
  std::uint64_t vram_authority_=0;

  bool return_pattern(std::uint64_t source,std::uint64_t destination,std::size_t bytes) {
    if (cosmic_pc::tls_ram_lane) return false;
    const auto value=memory_.pattern_at(source,bytes);
    if(!value) return false;
    const auto plan=pcie_.plan_write(destination,bytes);
    if(!plan.valid) return false;
    using namespace mundo_x::state;
    if(!vram_authority_) vram_authority_=pc_.mundo.new_authority();
    Transformation t;
    t.law=Law::RegionRelate;
    t.instant=pc_.cpu.instructions;
    // The bus owner holds the source stable until publication. No borrowed
    // VRAM bytes, mutable QRAM aliases or deferred device writes escape.
    try {
      if(pc_.cpu.memory.has_pinned_writes()) {
        // Keep transactional pages intact while the issuing instruction
        // is active. Encode one page, reuse it and compact at retirement.
        t.cost=bytes+value->period();
        t.publish=[&,value]{
          return pc_.cpu.memory.write_pinned_pages(destination,value->data(),bytes);
        };
      } else {
        // Only motifs that divide a QRAM word can be assigned natively.
        // Longer or phase-shifted motifs use the ordinary download; each
        // stored page starts at phase zero, including a partial last motif.
        if(8%value->period()) return false;
        const auto rule=Rule::pattern(value->data(),value->period(),bytes);
        t.cost=rule.metadata_bytes();
        t.publish=[&,rule]{ return pc_.cpu.memory.assign_ram(destination,rule); };
      }
      t.canonical_cost=2*bytes;
      t.reads.push_back({Component::Vram,vram_authority_,source,bytes});
      t.writes.push_back({Component::Memory,pc_.ram_authority(),destination,bytes});
    } catch(const std::bad_alloc&) { return false; }
    if(pc_.mundo.resolve(t)!=Outcome::Published) return false;
    (void)pcie_.record_write(plan);
    joint_dma_->record_return(bytes,pc_.cpu.memory.has_pinned_writes());
    return true;
  }

  void dma_read(std::uint64_t address, std::uint8_t* target, std::size_t bytes) {
    const auto plan = pcie_.plan_read(address, bytes);
    if (!plan.valid) throw std::invalid_argument("C08 PCIe read span overflow");
    if (joint_dma_ && bytes==LaplaceDma::page && pc_.cpu.laplace_connected())
      joint_dma_->read(LaplaceDma::From::Video,address,target,bytes);
    else pc_.cpu.memory.read_block(address, target, bytes);
    (void)pcie_.record_read(plan);
  }
  void dma_write(std::uint64_t address, const std::uint8_t* source, std::size_t bytes) {
    const auto plan = pcie_.plan_write(address, bytes);
    if (!plan.valid) throw std::invalid_argument("C08 PCIe write span overflow");
    pc_.cpu.memory.write_block(address, source, bytes);
    (void)pcie_.record_write(plan);
  }

  unsigned direct_transfer(unsigned op, std::uint64_t source, std::uint64_t destination,
                           std::uint64_t count) {
    if (op != RWGPU_COPY && !(pci_command_ & 4U)) return RWGPU_UNAVAILABLE;
    if (count > GpuVram::kTransferBytes) return RWGPU_INVALID;
    const bool from_ram = op == RWGPU_UPLOAD, to_ram = op == RWGPU_DOWNLOAD;
    const auto bytes = std::size_t(count);
    if ((!to_ram && bytes > GpuVram::kTransferBytes - destination % GpuVram::kPageBytes) ||
        !(from_ram ? ordinary_ram(source, bytes) : GpuVram::valid_range(source, bytes)) ||
        !(to_ram ? ordinary_ram(destination, bytes) : GpuVram::valid_range(destination, bytes)))
      return RWGPU_INVALID;
    if (!bytes) return RWGPU_OK;
    if (joint_dma_ && !(bytes%LaplaceDma::page) && !(source%LaplaceDma::page) &&
        !(destination%LaplaceDma::page) && pc_.cpu.laplace_connected()) {
      if (from_ram) {
        const auto plan=pcie_.plan_read(source,bytes);
        if(!plan.valid) return RWGPU_INVALID;
        if(auto value=joint_dma_->operand(LaplaceDma::From::Video,source,bytes)) {
          (void)pcie_.record_read(plan);
          const auto status=memory_.write_pattern(destination,bytes,std::move(value));
          if(status!=GpuVram::Result::Complete) return result_status(status);
          result_=count;
          return RWGPU_OK;
        }
      } else if (to_ram && return_pattern(source,destination,bytes)) {
        result_=count;
        return RWGPU_OK;
      }
    }
    if (to_ram) {
      if (const auto* data = memory_.resident_read(source, bytes)) {
        dma_write(destination, data, bytes);
        resident_download_bytes_ += count;
        result_ = count;
        return RWGPU_OK;
      }
    }
    return direct_transfer_slow(op, source, destination, count);
  }

  // Keep the existing resident-download path independent of the cache-fill
  // and upload snapshots below. Inlining those paths brought their escaping
  // stack objects, stack-protector prologue and larger frame into every warm
  // download, even though the early return does not execute their work.
#if defined(__GNUC__) || defined(__clang__)
  __attribute__((noinline))
#elif defined(_MSC_VER)
  __declspec(noinline)
#endif
  unsigned direct_transfer_slow(unsigned op, std::uint64_t source,
                                std::uint64_t destination, std::uint64_t count) {
    // direct_transfer validated both complete ranges, bus mastering, request
    // size and the nonempty operand before entering this helper.
    const bool from_ram = op == RWGPU_UPLOAD, to_ram = op == RWGPU_DOWNLOAD;
    const auto bytes = std::size_t(count);
    if (to_ram) {
#if REVERSE_WINDOWS_GPU_READ_VIEW
      const std::uint8_t* data = nullptr;
      const auto view = memory_.prepare_read_view(source, bytes, data);
      if (view == GpuVram::ReadViewStatus::Ready) {
        // All source bytes and their backing checksums are resolved before
        // MemoryFabric starts its transactional write to guest RAM.
        dma_write(destination, data, bytes);
        read_view_bytes_ += count;
        result_ = count;
        return RWGPU_OK;
      }
      if (view == GpuVram::ReadViewStatus::InvalidRange) return RWGPU_INVALID;
      if (view == GpuVram::ReadViewStatus::Unavailable) return RWGPU_FAILED;
#endif
    }
    auto* work=from_ram && joint_dma_ && pc_.cpu.laplace_connected()
        ? joint_dma_->digests(bytes) : nullptr;
#if REVERSE_WINDOWS_GPU_WRITE_VIEW
    if (from_ram) {
      const auto view = memory_.write_from(destination, bytes,
          [&](std::uint8_t* data, std::size_t size) {
            dma_read(source, data, size);
            return true;
          },work);
      if (view == GpuVram::WriteViewStatus::Complete) {
        write_view_bytes_ += count;
        result_ = count;
        return RWGPU_OK;
      }
      if (view == GpuVram::WriteViewStatus::InvalidRange) return RWGPU_INVALID;
      if (view == GpuVram::WriteViewStatus::Unavailable) return RWGPU_FAILED;
    }
#endif
    transfer_.resize(bytes);
    if (from_ram) {
      dma_read(source, transfer_.data(), bytes);
    } else if (const auto result = memory_.read(source, transfer_.data(), bytes);
               result != GpuVram::Result::Complete) {
      return result_status(result);
    }
    if (to_ram) {
      dma_write(destination, transfer_.data(), bytes);
    } else if (const auto result = memory_.write(destination, transfer_.data(), bytes, work);
               result != GpuVram::Result::Complete) {
      return result_status(result);
    }
    result_ = count;
    return RWGPU_OK;
  }

  unsigned sum_indices(std::uint64_t count) {
    if (count > xgpu::domain_limit) return RWGPU_INVALID;
    if (count) {
      xgpu::ValueReader indices(xgpu::field_root(xgpu::Field(count, xgpu::Mode({0, 1}))));
      result_ = indices.sum_unsigned(0, count).value;
    }
    return RWGPU_OK;
  }

  template <class T>
  static T dma_field(const std::uint8_t* data) noexcept {
    T value;
    std::memcpy(&value, data, sizeof(value));
    return value;
  }

  unsigned quantum_block(const std::uint8_t* records, std::size_t bytes) {
    const auto status = apply_quantum_block(*pc_.quantum_session, records, bytes);
    if (status == RWGPU_OK) {
      quantum_gates_ += bytes / sizeof(RwGpuQuantumGate);
      ++quantum_blocks_;
    } else if (status == RWGPU_QUANTUM_UNAVAILABLE) {
      ++quantum_unavailable_;
    }
    return status;
  }

  unsigned execute_dma(std::uint64_t address, std::uint64_t fence, std::uint64_t bytes) {
    if (!(pci_command_ & 4U) || !msi_) return RWGPU_UNAVAILABLE;
    if (irq_status_ & RWGPU_IRQ_FAULT) return RWGPU_FAILED;
    if (fence > UINT32_MAX || bytes > RWGPU_DMA_BUFFER_BYTES || (bytes & 7U) ||
        (bytes && !ordinary_ram(address, std::size_t(bytes)))) return RWGPU_INVALID;
    if (!bytes) return RWGPU_OK; // Scheduler signal packets have no GPU work.
    dma_commands_.resize(std::size_t(bytes));
    dma_read(address, dma_commands_.data(), dma_commands_.size());
    for (std::size_t at = 0; at < dma_commands_.size();) {
      const auto* record = dma_commands_.data() + at;
      const auto header = dma_field<RwGpuDmaHeader>(record);
      if (header.record_bytes < sizeof(header) || (header.record_bytes & 7U) ||
          header.record_bytes > dma_commands_.size() - at) return RWGPU_INVALID;
      const auto status = execute_dma_record(header, record);
      if (status != RWGPU_OK) return status;
      at += header.record_bytes;
    }
    return RWGPU_OK;
  }

  unsigned execute_dma_record(RwGpuDmaHeader header, const std::uint8_t* record) {
    switch (header.opcode) {
      case RWGPU_DMA_UPLOAD: case RWGPU_DMA_DOWNLOAD:
        return paging_transfer(header, record);
      case RWGPU_DMA_COPY: {
        if (header.record_bytes != sizeof(RwGpuDmaCopy)) return RWGPU_INVALID;
        const auto copy = dma_field<RwGpuDmaCopy>(record);
        return copy.reserved ? unsigned(RWGPU_INVALID) :
            direct_transfer(RWGPU_COPY, copy.source, copy.destination, copy.bytes);
      }
      case RWGPU_DMA_FILL: {
        if (header.record_bytes != sizeof(RwGpuDmaFill)) return RWGPU_INVALID;
        const auto fill = dma_field<RwGpuDmaFill>(record);
        if (!valid_vram_write(fill.destination, fill.bytes) || (fill.bytes & 3U)) return RWGPU_INVALID;
        transfer_.resize(fill.bytes);
        for (std::size_t at = 0; at < fill.bytes; at += sizeof(fill.pattern))
          std::memcpy(transfer_.data() + at, &fill.pattern, sizeof(fill.pattern));
        return result_status(memory_.write(fill.destination, transfer_.data(), fill.bytes));
      }
      case RWGPU_DMA_DRAW:
        return scheduled_draw(header, record);
      case RWGPU_DMA_QUANTUM_BLOCK:
        return quantum_block(record + sizeof(header), header.record_bytes - sizeof(header));
      default:
        return RWGPU_BAD_COMMAND;
    }
  }

  static bool valid_vram_write(std::uint64_t address, std::size_t bytes) {
    return bytes && bytes <= GpuVram::kTransferBytes - address % GpuVram::kPageBytes &&
           GpuVram::valid_range(address, bytes);
  }

  unsigned paging_transfer(RwGpuDmaHeader header, const std::uint8_t* record) {
    if (header.record_bytes < sizeof(RwGpuDmaTransfer)) return RWGPU_INVALID;
    const auto job = dma_field<RwGpuDmaTransfer>(record);
    const bool upload = header.opcode == RWGPU_DMA_UPLOAD;
    if (!job.ranges || job.ranges > RWGPU_DMA_MAX_RANGES || !job.bytes ||
        header.record_bytes != sizeof(job) + job.ranges * sizeof(RwGpuDmaRange) ||
        (upload ? !valid_vram_write(job.vram, job.bytes)
                : (job.bytes > GpuVram::kTransferBytes || !GpuVram::valid_range(job.vram, job.bytes))))
      return RWGPU_INVALID;
    const auto range = [&](unsigned index) {
      return dma_field<RwGpuDmaRange>(record + sizeof(job) + index * sizeof(RwGpuDmaRange));
    };
    std::size_t bytes = 0;
    for (unsigned i = 0; i < job.ranges; ++i) {
      const auto part = range(i);
      if (part.reserved || !part.bytes || part.bytes > job.bytes - bytes ||
          !ordinary_ram(part.ram, part.bytes)) return RWGPU_INVALID;
      bytes += part.bytes;
    }
    if (bytes != job.bytes) return RWGPU_INVALID;
    if (upload) {
#if REVERSE_WINDOWS_GPU_WRITE_VIEW
      const auto view = memory_.write_from(job.vram, bytes,
          [&](std::uint8_t* data, std::size_t) {
            std::size_t at = 0;
            for (unsigned i = 0; i < job.ranges; ++i) {
              const auto part = range(i);
              dma_read(part.ram, data + at, part.bytes);
              at += part.bytes;
            }
            return true;
          });
      if (view == GpuVram::WriteViewStatus::Complete) {
        paging_upload_bytes_ += bytes;
        write_view_bytes_ += bytes;
        return RWGPU_OK;
      }
      if (view == GpuVram::WriteViewStatus::InvalidRange) return RWGPU_INVALID;
      if (view == GpuVram::WriteViewStatus::Unavailable) return RWGPU_FAILED;
#endif
      transfer_.resize(bytes);
      std::size_t at = 0;
      for (unsigned i = 0; i < job.ranges; ++i) {
        const auto part = range(i);
        dma_read(part.ram, transfer_.data() + at, part.bytes);
        at += part.bytes;
      }
      const auto result = memory_.write(job.vram, transfer_.data(), bytes);
      if (result == GpuVram::Result::Complete) paging_upload_bytes_ += bytes;
      return result_status(result);
    }
    const auto* resident = memory_.resident_read(job.vram, bytes);
    const auto* source = resident;
    bool used_read_view = false;
#if REVERSE_WINDOWS_GPU_READ_VIEW
    if (!source) {
      const auto view = memory_.prepare_read_view(job.vram, bytes, source);
      if (view == GpuVram::ReadViewStatus::InvalidRange) return RWGPU_INVALID;
      if (view == GpuVram::ReadViewStatus::Unavailable) return RWGPU_FAILED;
      used_read_view = view == GpuVram::ReadViewStatus::Ready;
    }
#endif
    if (!source) {
      transfer_.resize(bytes);
      const auto result = memory_.read(job.vram, transfer_.data(), bytes);
      if (result != GpuVram::Result::Complete) return result_status(result);
      source = transfer_.data();
    }
    auto& ram = pc_.cpu.memory;
    const auto pins = ram.pin_writes();
    for (unsigned i = 0; i < job.ranges; ++i) {
      const auto part = range(i);
      ram.prepare_write(part.ram, part.bytes);
    }
    std::size_t at = 0;
    for (unsigned i = 0; i < job.ranges; ++i) {
      const auto part = range(i);
      dma_write(part.ram, source + at, part.bytes);
      at += part.bytes;
    }
    paging_download_bytes_ += bytes;
    if (resident) resident_download_bytes_ += bytes;
    if (used_read_view) read_view_bytes_ += bytes;
    return RWGPU_OK;
  }

  unsigned scheduled_draw(RwGpuDmaHeader header, const std::uint8_t* data) {
#ifdef REVERSE_WINDOWS_GLES_GUEST
    if (header.record_bytes < sizeof(RwGpuDmaDraw)) return RWGPU_INVALID;
    const auto job = dma_field<RwGpuDmaDraw>(data);
    if (job.vertices > RWGPU_MAX_VERTICES || job.vertices % 3 ||
        header.record_bytes != rwgpu_dma_draw_bytes(job.vertices) ||
        !job.width || job.width > RWGPU_MAX_WIDTH || !job.height || job.height > RWGPU_MAX_HEIGHT ||
        !valid_vram_write(job.destination, std::size_t(job.width) * job.height * 4)) return RWGPU_INVALID;
    vertices_.resize(job.vertices);
    if (job.vertices) std::memcpy(vertices_.data(), data + sizeof(job), job.vertices * sizeof(RwGpuVertex));
    const auto result = render_frame(job.width, job.height, job.clear_rgba, false, true, {}, job.destination);
    if (result == RWGPU_OK) scheduled_draw_ticket_ = params_.back();
    return result;
#else
    (void)header; (void)data;
    return RWGPU_UNAVAILABLE;
#endif
  }

  unsigned draw_effects(std::uint64_t flags, std::size_t bytes) {
#ifdef REVERSE_WINDOWS_GLES_GUEST
    const auto started = std::chrono::steady_clock::now();
    const auto width = params_[3], height = params_[4], clear = params_[5];
    const auto display = pc_.video_info();
    const bool present = (flags & RWGPU_DRAW_PRESENT_VBE) != 0;
    if ((flags & ~(RWGPU_DRAW_PRESENT_VBE | RWGPU_EFFECTS_EXACT)) ||
        (present && (!display.graphics || display.width != width || display.height != height)))
      return RWGPU_INVALID;
    const auto plan = effect_field::project(stage_.data(), bytes, width, height, !(flags & RWGPU_EFFECTS_EXACT));
    const auto pins = pc_.cpu.memory.pin_writes();
    if (present) pc_.cpu.memory.prepare_write(display.physical_address, display.byte_size);
    if (!renderer_) renderer_.emplace();
    regraphics::GuestRenderReceipt receipt;
    try {
      receipt = renderer_->render_effects(plan.effects, width, height, clear, bgrx_, !present);
    } catch (const std::runtime_error& error) {
      invalidate_renderer(error.what());
      throw;
    }
    if (present) dma_write(display.physical_address, bgrx_.data(), bgrx_.size());
    bgrx_.swap(color_);
    previous_plan_.reset(); // The color attachment now belongs to the effect field.
    ++backend_frames_;
    ++draws_;
    ++effect_frames_;
    effect_stats_ = plan.stats;
    effect_vertex_bytes_ = receipt.vertex_bytes;
    uploaded_vertex_bytes_ += receipt.vertex_bytes;
    readback_bytes_ += color_.size();
    if (!present) alpha_draw_ticket_ = params_.back();
    presented_bytes_ = present ? color_.size() : 0;
    source_triangles_ = drawn_triangles_ = vertex_bytes_ = 0;
    renderer_name_ = std::move(receipt.renderer);
    hardware_ = receipt.hardware_reported;
    backend_ns_ = receipt.cpu_wall_ns;
    gpu_ns_ = receipt.gpu_query_ns;
    host_ns_ = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - started).count();
    result_ = wide(static_cast<std::uint32_t>(plan.effects.size()), plan.stats.merged);
    return RWGPU_OK;
#else
    (void)flags; (void)bytes;
    return RWGPU_UNAVAILABLE;
#endif
  }

  unsigned read_color(std::uint64_t offset, unsigned bytes) {
#ifdef REVERSE_WINDOWS_GLES_GUEST
    if (color_.empty()) return RWGPU_UNAVAILABLE;
    if (!bytes || bytes > RWGPU_STAGE_BYTES || offset > color_.size() || bytes > color_.size() - offset)
      return RWGPU_INVALID;
    if (stage_.empty()) stage_.resize(RWGPU_STAGE_BYTES);
    std::memcpy(stage_.data(), color_.data() + offset, bytes);
    return RWGPU_OK;
#else
    (void)offset; (void)bytes;
    return RWGPU_UNAVAILABLE;
#endif
  }

  unsigned read_color_ram(std::uint64_t offset, std::uint64_t destination, std::uint64_t count) {
#ifdef REVERSE_WINDOWS_GLES_GUEST
    if (color_.empty() || !(pci_command_ & 4U)) return RWGPU_UNAVAILABLE;
    if (!count || count > GpuVram::kTransferBytes || offset > color_.size() ||
        count > color_.size() - offset || !ordinary_ram(destination, std::size_t(count)))
      return RWGPU_INVALID;
    dma_write(destination, color_.data() + offset, std::size_t(count));
    result_ = count;
    return RWGPU_OK;
#else
    (void)offset; (void)destination; (void)count;
    return RWGPU_UNAVAILABLE;
#endif
  }

  unsigned draw(unsigned op, std::uint64_t flags, unsigned bytes, std::uint64_t offset,
                std::optional<std::uint64_t> dma_out = {}) {
#ifdef REVERSE_WINDOWS_GLES_GUEST
    static_assert(sizeof(RwGpuVertex) == sizeof(xgpu::GuestVertex) &&
                  RWGPU_MAX_VERTICES == xgpu::GuestTriangleWork::max_vertices);
    static_assert(RWGPU_MAX_VERTICES * sizeof(RwGpuVertex) + GpuVram::kPageBytes - 1 <=
                  GpuVram::kDrawResidentBytes);
    const auto display = pc_.video_info();
    const auto width = params_[3], height = params_[4], clear = params_[5];
    const auto present = flags == RWGPU_DRAW_PRESENT_VBE;
    const auto alpha = flags == RWGPU_DRAW_COLOR_ALPHA;
    if (bytes % (3 * sizeof(RwGpuVertex)) ||
        bytes > RWGPU_MAX_VERTICES * sizeof(RwGpuVertex) ||
        flags > RWGPU_DRAW_COLOR_ALPHA || !width || !height ||
        (present && (!display.graphics || width != display.width || height != display.height)) ||
        width > RWGPU_MAX_WIDTH || height > RWGPU_MAX_HEIGHT) return RWGPU_INVALID;
    if (op == RWGPU_DRAW_RAM && !(pci_command_ & 4U)) return RWGPU_UNAVAILABLE;
    if ((op == RWGPU_DRAW_RAM && !ordinary_ram(offset, bytes)) ||
        (op == RWGPU_DRAW_VRAM && !GpuVram::valid_range(offset, bytes)) ||
        ((op == RWGPU_DRAW || op == RWGPU_DRAW_ETHER_MASK) && bytes > stage_.size())) return RWGPU_INVALID;
    const auto pixels = std::size_t(width) * height * 4;
    if (dma_out && !ordinary_ram(*dma_out, pixels)) return RWGPU_INVALID;
    const auto triangles = bytes / (3 * sizeof(RwGpuVertex));
    const bool masked = op == RWGPU_DRAW_ETHER_MASK;
    if (masked) {
      const auto status = select_ether_triangles(offset, triangles);
      if (status != RWGPU_OK) return status;
    } else {
      vertices_.resize(triangles * 3);
      auto* vertex_data = reinterpret_cast<std::uint8_t*>(vertices_.data());
      if (op == RWGPU_DRAW_RAM) {
        dma_read(offset, vertex_data, bytes);
      } else if (op == RWGPU_DRAW_VRAM) {
        const auto read = memory_.read_draw(offset, vertex_data, bytes);
        if (read != GpuVram::Result::Complete) return result_status(read);
      } else if (bytes) {
        std::memcpy(vertex_data, stage_.data(), bytes);
      }
    }
    const auto complete = render_frame(width, height, clear, present, alpha, dma_out, {});
    if (masked && complete == RWGPU_OK) {
      mask_triangles_ += triangles;
      mask_rejected_ += triangles - vertices_.size() / 3;
    }
    return complete;
#else
    (void)op; (void)flags; (void)bytes; (void)offset; (void)dma_out;
    return RWGPU_UNAVAILABLE;
#endif
  }

#ifdef REVERSE_WINDOWS_GLES_GUEST
  void invalidate_renderer(const char* reason) noexcept {
    // Release the failed EGL context after the renderer restores the caller's binding.
    // A later draw can establish a fresh context while boot VGA remains available.
    renderer_.reset();
    hardware_ = false;
    renderer_name_.clear();
    gpu_ns_.reset();
    ++renderer_failures_;
    const auto length = std::min(std::strlen(reason), last_renderer_error_.size() - 1);
    std::memcpy(last_renderer_error_.data(), reason, length);
    last_renderer_error_[length] = '\0';
  }

  unsigned select_ether_triangles(std::uint64_t offset, std::size_t triangles) {
    const auto bytes = (triangles + 7) / 8;
    if (!GpuVram::valid_range(offset, bytes)) return RWGPU_INVALID;
    vertices_.clear();
    if (!bytes) return RWGPU_OK;
    std::array<std::uint8_t, (RWGPU_MAX_VERTICES / 3 + 7) / 8> mask;
    const auto epoch = pc_.quantum_session->epoch();
    try {
      for (std::size_t at = 0; at < bytes; at += RWGPU_QUANTUM_TRANSFER_BYTES) {
        read_quantum(offset + at, mask.data() + at,
                     std::min<std::size_t>(bytes - at, RWGPU_QUANTUM_TRANSFER_BYTES));
      }
    } catch (const std::runtime_error&) {
      ++quantum_unavailable_;
      return RWGPU_QUANTUM_UNAVAILABLE;
    }
    // A multi-window draw must see one coherent, non-destructive observation.
    if (epoch != pc_.quantum_session->epoch()) {
      ++quantum_unavailable_;
      return RWGPU_QUANTUM_UNAVAILABLE;
    }
    // Only copy selected contiguous runs from the BAR into the canonical planner.
    const auto enabled = [&](std::size_t i) { return mask[i / 8] & (1u << (i % 8)); };
    for (std::size_t first = 0; first < triangles;) {
      if (!enabled(first)) { ++first; continue; }
      auto end = first + 1;
      while (end < triangles && enabled(end)) ++end;
      const auto old_size = vertices_.size(), added = 3 * (end - first);
      vertices_.resize(old_size + added);
      std::memcpy(vertices_.data() + old_size, stage_.data() + first * 3 * sizeof(RwGpuVertex),
                  added * sizeof(RwGpuVertex));
      first = end;
    }
    return RWGPU_OK;
  }

  unsigned render_frame(unsigned width, unsigned height, unsigned clear, bool present, bool alpha,
                        std::optional<std::uint64_t> dma_out, std::optional<std::uint64_t> vram_out) {
    const auto start = std::chrono::steady_clock::now();
    const auto pixels = std::size_t(width) * height * 4;
    // Preflight the entire DMA destination before GPU work. The pins keep
    // prepared pages resident until the frame is copied.
    const auto pins = pc_.cpu.memory.pin_writes();
    if (dma_out) pc_.cpu.memory.prepare_write(*dma_out, pixels);
    const auto plan = std::make_shared<const xgpu::GuestTrianglePlan>(planner_.plan(vertices_));
    const auto& vertices = plan->vertices;
    const bool replay = previous_plan_ && previous_width_ == width && previous_height_ == height &&
        previous_clear_ == clear && previous_alpha_ == alpha && color_.size() == pixels &&
        previous_plan_->vertices.size() == vertices.size() &&
        (vertices.empty() || std::memcmp(previous_plan_->vertices.data(), vertices.data(),
                                          vertices.size() * sizeof(xgpu::GuestVertex)) == 0);
    std::optional<regraphics::GuestRenderReceipt> receipt;
    if (!replay) {
      if (!renderer_) renderer_.emplace();
      try {
        receipt = renderer_->render(*plan, width, height, clear, bgrx_, alpha);
      } catch (const std::runtime_error& error) {
        invalidate_renderer(error.what());
        throw;
      }
      if (bgrx_.size() != pixels) return RWGPU_FAILED;
      ++backend_frames_;
      readback_bytes_ += pixels;
      uploaded_vertex_bytes_ += receipt->vertex_bytes;
    }
    const auto& image = replay ? color_ : bgrx_;
    if (present) dma_write(pc_.video_info().physical_address, image.data(), pixels);
    if (vram_out) {
      const auto result = memory_.write(*vram_out, image.data(), pixels);
      if (result != GpuVram::Result::Complete) return result_status(result);
    }
    work_.publish(plan, plan->revision, plan->revision);
    if (dma_out) dma_write(*dma_out, image.data(), pixels);
    if (replay) {
      ++replayed_frames_;
      avoided_readback_bytes_ += pixels;
      avoided_vertex_bytes_ += vertices.size() * sizeof(xgpu::GuestVertex);
      vertex_bytes_ = backend_ns_ = 0;
      gpu_ns_.reset();
    } else {
      bgrx_.swap(color_);
      vertex_bytes_ = receipt->vertex_bytes;
      renderer_name_ = std::move(receipt->renderer);
      hardware_ = receipt->hardware_reported;
      backend_ns_ = receipt->cpu_wall_ns;
      gpu_ns_ = receipt->gpu_query_ns;
    }
    if (quantum_cache_enabled_) {
      previous_plan_ = plan;
      previous_width_ = width;
      previous_height_ = height;
      previous_clear_ = clear;
      previous_alpha_ = alpha;
    }
    ++draws_;
    if (dma_out) {
      result_ = pixels;
      ++frame_dma_completions_;
      frame_dma_bytes_ += pixels;
    }
    if (alpha) alpha_draw_ticket_ = params_.back();
    source_triangles_ = plan->source_triangles;
    drawn_triangles_ = plan->vertices.size() / 3;
    presented_bytes_ = present ? color_.size() : 0;
    host_ns_ = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - start).count();
    return RWGPU_OK;
  }
#endif
};

}  // namespace reverse_windows
