#pragma once
#include "host_media.hpp"
#include "laplace_family_diagnostic.hpp"

#include "android_ram_backing.hpp"
#include "diagnostic_snapshot.hpp"
#include "kd_snapshot.hpp"
#include "kd_minidump.hpp"
#include "kd_nt_inspect.hpp"
#include "ether_execution_clock.hpp"
#include "bios_hard_disk.hpp"
#include "c06_motherboard.hpp"
#include "pc_power_post.hpp"
#include "timer_diagnostic.hpp"
#include "boot_profile.hpp"
#include "c09r_guest_vga_fabric.hpp"
#include "ether_iso_connectors.hpp"
#include "laplace_wim_media.hpp"
#include "ether_x86_check.hpp"
#include "guest_vbe_fabric.hpp"
#include "qssd_disk.hpp"
#include "qssd_uefi_entry.hpp"
#include "tpm/tpm_backend.hpp"
#include "quantum_ram_authority.hpp"
#include "quantum_ram_probe.hpp"
#include "processor_identity.hpp"
#include "mundo_x/state/immutable_space.hpp"
#include "ram_bus_probe.hpp"
#include "riso_reader.hpp"
#include "storage_profile.hpp"
#include "windows_boot_readiness.hpp"
#include "windows_bugcheck_capture.hpp"
#include "windows_boot_wait_probe.hpp"
#include "windows_pnp_probe.hpp"
#include "windows_user_exceptions.hpp"
#include "session_timeline.hpp"
#include "boot_black_box.hpp"
#if defined(REVERSE_WINDOWS_QRAM_PACKED) && REVERSE_WINDOWS_QRAM_PACKED
#include "../qram-lab/src/qram_prime_probe.hpp"
#endif
#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <unistd.h>
#include <filesystem>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <ostream>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <vector>

namespace reverse_windows {

#if defined(REVERSE_WINDOWS_QRAM_PACKED) && REVERSE_WINDOWS_QRAM_PACKED
inline constexpr bool kQramPackedBuild = true;
#else
inline constexpr bool kQramPackedBuild = false;
#endif

#if defined(REVERSE_WINDOWS_QRAM_ISO_REFERENCES) && REVERSE_WINDOWS_QRAM_ISO_REFERENCES
inline constexpr bool kQramIsoReferences = true;
#else
inline constexpr bool kQramIsoReferences = false;
#endif

class AndroidBootSession final {
 public:
  using RamRuleMode = reverse_windows::RamRuleMode;
  enum class BootSource { Iso=1, Disk=2, SelfTest=3, UefiNvmeInstaller=4, UefiDisk=5, UefiCheck=6,
                          UefiUsbInstaller=7 };
  enum class OpticalAccess { Direct, EtherConnectors };
  enum class Step { Running=0, WaitingKey=1, Halted=2, Fault=3, WaitingRam=5 };
  struct RamProfile {
    std::size_t physical_bytes;
    std::size_t backing_bytes;
    std::uint64_t resident_ceiling = 0;
    RamRuleMode ram_rule_mode = RamRuleMode::Packed;
    std::uint64_t ram_seed = 0;
  };
  struct VideoUpdate {
    unsigned width = 0, height = 0;
    std::size_t text_bytes = 0;
    const std::vector<std::uint32_t>* graphics = nullptr;
  };
  static constexpr unsigned kMaxVideoWidth = 2340, kMaxVideoHeight = 1080;
  static_assert(!kQramPackedBuild ||
                PcMotherboardC06::kPrimeRamAddressSpaceBytes <= std::numeric_limits<std::size_t>::max(),
                "El perfil QRAM de 64 GiB requiere un anfitrión de 64 bits.");
  static constexpr RamProfile kDefaultRamProfile{
      static_cast<std::size_t>(kQramPackedBuild ? PcMotherboardC06::kPrimeRamAddressSpaceBytes : 2048ULL << 20),
      256ULL << 20, 0, RamRuleMode::Packed, 0};
  static constexpr cosmic_pc::CpuTopology kPrimeCpuTopology{8, 2};
  static constexpr auto kPrimeCpuClock = PcMotherboardC06::CpuClock::Prime6_5GHz;
  // Guest steps, summed over all vCPUs, that buy one second of guest time
  // after ExitBootServices. Zero leaves the active clock on host time.
#ifndef REVERSE_WINDOWS_WORK_CLOCK_STEPS_PER_SECOND
#define REVERSE_WINDOWS_WORK_CLOCK_STEPS_PER_SECOND 0
#endif
  static constexpr std::uint64_t kPrimeWorkClockStepsPerSecond = REVERSE_WINDOWS_WORK_CLOCK_STEPS_PER_SECOND;
  // Ceiling for the metadata of all translated-block caches. Zero leaves
  // every processor its full cache (126 MiB each once warm).
#ifndef REVERSE_WINDOWS_JIT_CACHE_BUDGET_MIB
#define REVERSE_WINDOWS_JIT_CACHE_BUDGET_MIB 0
#endif
  static constexpr std::uint64_t kPrimeJitCacheBudgetBytes = std::uint64_t{REVERSE_WINDOWS_JIT_CACHE_BUDGET_MIB} << 20;
  // Steps of one processor turn while the work clock runs.
#ifndef REVERSE_WINDOWS_WORK_CLOCK_TURN_STEPS
#define REVERSE_WINDOWS_WORK_CLOCK_TURN_STEPS 512U
#endif
  static constexpr unsigned kPrimeWorkClockTurnSteps = REVERSE_WINDOWS_WORK_CLOCK_TURN_STEPS;
  // 4 KiB pages one processor may fill per hold of the bus. One page per
  // hold is the behavior before this setting existed.
#ifndef REVERSE_WINDOWS_ZERO_FILL_BURST_PAGES
#define REVERSE_WINDOWS_ZERO_FILL_BURST_PAGES 1U
#endif
  static constexpr unsigned kPrimeZeroFillBurstPages = REVERSE_WINDOWS_ZERO_FILL_BURST_PAGES;
  static_assert(kPrimeWorkClockTurnSteps >= 32 && kPrimeWorkClockTurnSteps <= 4096,
                "REVERSE_WINDOWS_WORK_CLOCK_TURN_STEPS debe estar entre 32 y 4096.");
  static_assert(kPrimeZeroFillBurstPages >= 1 &&
                kPrimeZeroFillBurstPages <= PcMotherboardC06::kMaxZeroFillBurstPages,
                "REVERSE_WINDOWS_ZERO_FILL_BURST_PAGES debe estar entre 1 y 512.");
  static_assert(kPrimeWorkClockStepsPerSecond == 0 ||
                (kPrimeWorkClockStepsPerSecond >= PcMotherboardC06::kMinWorkClockStepsPerSecond &&
                 kPrimeWorkClockStepsPerSecond <= PcMotherboardC06::kMaxWorkClockStepsPerSecond),
                "REVERSE_WINDOWS_WORK_CLOCK_STEPS_PER_SECOND debe ser 0 o estar entre 3579545 y 1000000000.");
  static constexpr std::uint64_t kPrimeQssdBytes = 2'000'000'000'000ULL;
  static constexpr auto kEngineTargetHz = EtherExecutionClock::kFrequencyHz;
  static constexpr auto kDefaultEngineWindow = std::chrono::milliseconds(5);
  static constexpr auto kMaxEngineWindow = std::chrono::milliseconds(8);
  static_assert(kEngineTargetHz % 1'000'000'000 == 0);
  static constexpr unsigned kPrimeHostWorkers = 8;
  static constexpr auto kPrimeRamBytes = PcMotherboardC06::kPrimeRamBytes;
  static constexpr std::uint64_t kPrimeResidentCeilingBytes =
      (kSeededEtherBuild || kQramPackedBuild) ? kPrimeRamBytes : 256ULL << 20;
  static constexpr std::uint64_t kMaxResidentBytes = 1024ULL * 1024 * 1024;
  static constexpr std::uint64_t kMinResidentBytes = 16ULL * 1024 * 1024;

  // Diagnostic only. Installed guest RAM accepted in place of the 64 GiB of
  // the expanded profile; the address space keeps the same holes and PCI
  // window, so the board, QRAM and pressure paths stay the expanded ones.
  static constexpr std::uint64_t kMinDiagnosticRamBytes = 4ULL << 30;

  static RamProfile ram_profile(std::uint64_t available_bytes, std::uint64_t low_threshold,
                                bool low_memory, bool prime_ram = false, std::uint64_t ceiling = 0,
                                std::uint64_t installed_override = 0) {
    constexpr std::uint64_t MiB = 1024 * 1024;
    const auto headroom = available_bytes > low_threshold ? available_bytes - low_threshold : 0;
    using Pc = cosmic_pc::PcMachine;
    const bool expanded = kQramPackedBuild || prime_ram;
    const auto backing = page_floor(expanded ? headroom - std::min(headroom, prime_reserve(headroom, low_threshold))
                                              : headroom / 2);
    if (low_memory || backing < kMinResidentBytes)
      throw std::runtime_error("Android tiene poca RAM disponible para iniciar el equipo virtual.");
    if (installed_override &&
        (!expanded || installed_override < kMinDiagnosticRamBytes || installed_override > kPrimeRamBytes ||
         installed_override % (1ULL << 30)))
      throw std::invalid_argument("RAM de diagnóstico no admitida.");
    auto physical = !expanded ? kDefaultRamProfile.physical_bytes :
        installed_override ? Pc::high_ram_address_space(installed_override, true)
                           : PcMotherboardC06::kPrimeRamAddressSpaceBytes;
    if (!expanded && backing >= 768 * MiB && Pc::max_ram_mib() >= 4096)
      physical = Pc::kLegacyPhysicalLimit;
    if (physical > std::numeric_limits<std::size_t>::max())
      throw std::runtime_error("El perfil de 64 GiB requiere un anfitrión de 64 bits.");
    RamProfile profile{static_cast<std::size_t>(physical),static_cast<std::size_t>(backing),ceiling};
    profile.backing_bytes = static_cast<std::size_t>(std::min(backing, resident_ceiling_for(profile)));
    return profile;
  }

  // Same defaults as Prime's QRAM application: full topology is selected by the
  // caller. Android headroom sets the resident budget, never the logical size.
  static RamProfile terminal_ram_profile(std::uint64_t available, std::uint64_t threshold, bool low_memory) {
    auto ram = ram_profile(available, threshold, low_memory, true);
    ram.ram_rule_mode = RamRuleMode::Seeded;
    ram.ram_seed = 0;
    return ram;
  }

  void sample_ram_pressure(std::uint64_t available, std::uint64_t threshold, bool low_memory) {
    const auto sampled_at = cosmic_pc::SparseRam::ReclaimClock::now();
    const auto& memory = pc_.cpu.memory;
    const auto headroom = available > threshold ? available - threshold : 0;
    const auto limit = pressure_.ceiling;
    const bool prime_ram = high_ram_profile(memory.size());
    const bool background_trim = low_memory && available == 0 && threshold == 0;
    const auto floor = std::min(limit, kMinResidentBytes);
    const auto previous_target = pressure_.target;
    const auto old_target = previous_target ? previous_target : memory.budget_bytes();
    auto target = floor;
    pressure_.reserve = 0;
    if (prime_ram && !background_trim) {
      auto occupied = std::min(memory.allocated_bytes(), limit);
      occupied += std::min(memory.backing_cache_bytes(), limit - occupied);
      // Estimate the available host surplus before this session's resident
      // payload. Releasing bytes should not cause the next sample to grow it.
      const auto missing = threshold > available ? threshold - available : 0;
      const auto max_growth = std::numeric_limits<std::uint64_t>::max() - occupied;
      const auto surplus = occupied + std::min(headroom, max_growth)
                         - std::min(occupied, missing);
      pressure_.reserve = prime_reserve(surplus, threshold);
      auto backing = surplus - std::min(surplus, pressure_.reserve);
      if (low_memory || missing) backing = std::min({backing, old_target, occupied});
      target = std::clamp(page_floor(backing), floor, limit);
    } else if (!low_memory) {
      const auto backing = std::min(headroom, 2 * limit) / 2 + memory.allocated_bytes() / 2;
      target = std::clamp(page_floor(backing), floor, limit);
    }
    board_->set_gpu_cache_enabled(!low_memory && (!prime_ram || headroom) && target > floor);
    pressure_.available = available;
    pressure_.threshold = threshold;
    pressure_.background_trim = background_trim;
    pressure_.low_memory = low_memory;
    // Reserve reductions take effect immediately. Small growth can wait for
    // another sample instead of invalidating the spill cache repeatedly.
    const auto delta = std::max(old_target, target) - std::min(old_target, target);
    if ((prime_ram && target < old_target) || low_memory || target == floor || delta >= 8 * 1024 * 1024)
      pressure_.target = target;
    else
      pressure_.target = old_target;
    if (pressure_.target != previous_target) {
      pressure_.latency = {};
      pressure_.latency.sampled_at = sampled_at;
    }
  }

  bool has_ram_reclaim_backing() const noexcept { return spill_.file != nullptr; }

  bool maintain_ram_budget() {
    if (!pressure_.target) return false;
    using Clock = cosmic_pc::SparseRam::ReclaimClock;
    using Adjustment = cosmic_pc::SparseRam::BudgetAdjustment;
    auto& memory = pc_.cpu.memory;
    const auto before = memory.allocated_bytes();
    const auto cache_before = memory.backing_cache_bytes();
    const auto encode_before = spill_.file ? spill_.file->codec_stats().encode.wall_ns : 0;
    const auto started = Clock::now();
    try {
      const auto clean_pages = spill_.file && high_ram_profile(memory.size()) ? kPrimeCleanReservePages : 0;
      pressure_.status = memory.adjust_payload_budget(pressure_.target, 128, started + kRamReclaimWindow,
                                                     clean_pages);
      pressure_.error.clear();
    } catch (const std::exception& error) {
      pressure_.status = Adjustment::Blocked;
      pressure_.error = error.what();
    }
    const auto finished = Clock::now();
    const auto elapsed = finished - started;
    if (spill_.file) pressure_.encode_ns += spill_.file->codec_stats().encode.wall_ns - encode_before;
    const auto after = memory.allocated_bytes();
    const auto cache_after = memory.backing_cache_bytes();
    pressure_.maintenance_time += elapsed;
    pressure_.last_maintenance = elapsed;
    pressure_.max_maintenance = std::max(pressure_.max_maintenance, elapsed);
    ++pressure_.maintenance_batches;
    pressure_.reclaimed_bytes += before - std::min(before, after);
    const auto resident_before = before + cache_before;
    const auto resident_after = after + cache_after;
    pressure_.last_released_bytes = resident_before - std::min(resident_before, resident_after);
    pressure_.released_bytes += pressure_.last_released_bytes;
    if (elapsed <= kRamReclaimWindow) pressure_.released_within_window += pressure_.last_released_bytes;
    auto& latency = pressure_.latency;
    if (pressure_.last_released_bytes && !latency.first_release_batch) {
      latency.first_release_batch = finished - latency.sampled_at;
      latency.first_released_bytes = pressure_.last_released_bytes;
    }
    if (pressure_.status == Adjustment::Applied && !latency.target_applied)
      latency.target_applied = finished - latency.sampled_at;
    return pressure_.status == Adjustment::Reclaiming && (spill_.file || after < before);
  }

  bool prepare_ram_reclaim() {
    using Clock = cosmic_pc::SparseRam::ReclaimClock;
    using Adjustment = cosmic_pc::SparseRam::BudgetAdjustment;
    auto& memory = pc_.cpu.memory;
    const auto budget = memory.budget_bytes();
    auto& prep = pressure_.preparation;
    ++prep.checks;
    const auto goal = std::min(kPrimeCleanReservePages, memory.allocated_pages() / 16);
    prep.goal_pages = goal;
    prep.clean_pages_before = memory.clean_backing_pages();
    prep.clean_pages_after = prep.clean_pages_before;
    prep.deficit_pages = goal - std::min<std::uint64_t>(goal, prep.clean_pages_before);
    prep.threshold_bytes = budget - budget / 4;
    prep.resident_bytes_at_check = memory.allocated_bytes();
    prep.last_time = {};
    const auto skip = [&](std::uint64_t& counter, const char* reason) {
      ++counter;
      prep.last_reason = reason;
      return false;
    };
    if (!spill_.file) return skip(prep.skipped_no_backing, "no-backing");
    if (!high_ram_profile(memory.size())) return skip(prep.skipped_non_prime, "non-prime");
    if (!pressure_.target) return skip(prep.skipped_no_target, "no-pressure-sample");
    if (pressure_.low_memory) return skip(prep.skipped_low_memory, "android-low-memory");
    if (pressure_.status != Adjustment::Applied)
      return skip(prep.skipped_adjustment, "budget-adjustment");
    if (prep.resident_bytes_at_check < prep.threshold_bytes)
      return skip(prep.skipped_below_threshold, "below-threshold");
    if (prep.clean_pages_before >= goal) return skip(prep.skipped_reserve_ready, "reserve-ready");

    const auto start = Clock::now();
    const auto progress = memory.prepare_reclaim(goal, start + kRamPrepareWindow);
    const auto elapsed = Clock::now() - start;
    ++prep.batches;
    prep.backed_pages += progress.backed_pages;
    prep.compact_up_to_2k += progress.compact_up_to_2k;
    prep.compact_up_to_3k += progress.compact_up_to_3k;
    prep.dense_pages += progress.dense_pages;
    prep.released_bytes += progress.released_bytes;
    prep.failures += progress.backing_failed;
    prep.last_time = elapsed;
    prep.total_time += elapsed;
    prep.max_time = std::max(prep.max_time, elapsed);
    if (elapsed > kRamPrepareWindow) ++prep.overruns;
    // A scan may advance its cursor or clear second chances without preparing a
    // copy. Count that separately from useful page releases and prepared pages.
    if (!progress.backed_pages && !progress.released_bytes) ++prep.empty_batches;
    prep.clean_pages_after = memory.clean_backing_pages();
    prep.deficit_pages = goal - std::min<std::uint64_t>(goal, prep.clean_pages_after);
    prep.last_reason = progress.backing_failed ? "backing-failed" :
                       elapsed > kRamPrepareWindow ? "window-overrun" :
                       !prep.deficit_pages ? "reserve-ready" :
                       !progress.backed_pages && !progress.released_bytes ? "scanning" : "preparing";
    return !progress.backing_failed && elapsed <= kRamPrepareWindow && prep.deficit_pages != 0;
  }

  AndroidBootSession(std::filesystem::path disk, unsigned create_gib,
                     BootSource source, int iso_fd=-1, std::uint64_t iso_bytes=0,
                     RamProfile profile=kDefaultRamProfile,
                     const std::filesystem::path& ram_cache={},
                     const std::filesystem::path& graphics_vram={},
                     const std::filesystem::path& data_disk={},
                     cosmic_pc::CpuTopology topology={}, bool active_guest_clock=false,
                     PcMotherboardC06::CpuClock cpu_clock=PcMotherboardC06::CpuClock::Standard,
                     std::uint64_t create_capacity_bytes=0,
                     OpticalAccess optical_access=OpticalAccess::EtherConnectors,
                     bool sata_ahci=false,std::vector<std::uint8_t> secure_boot_profile={},
                     bool threaded_guest=true,
                     PcMotherboardC06::RtcClock rtc_clock=PcMotherboardC06::RtcClock::Standard,
                     cosmic_pc::Cpu::EtherBranchMode ether_branches=cosmic_pc::Cpu::EtherBranchMode::Off,
                     cosmic_pc::Cpu::LaplaceCycleMode laplace_cycles=cosmic_pc::Cpu::LaplaceCycleMode::Off,
                     unsigned processor_identity=ProcessorIdentity::kClassic,
                     unsigned state_level=kStateLevelComposer, unsigned pc_host_limit=0)
      : source_(source), pc_(profile.physical_bytes, resident_budget(profile)),
        worker_capacity_(pc_host_limit
            ? std::min(pc_host_limit, unsigned(topology.logical_processors()))
            : std::min(kPrimeHostWorkers,std::max(1U,std::thread::hardware_concurrency()))),
        usb_installer_(source == BootSource::UefiUsbInstaller),
        qssd_bus_(select_qssd_bus(usb_installer_ || source == BootSource::UefiDisk,sata_ahci)),
        vga_(pc_), vbe_(pc_) {
    pressure_.ceiling = resident_ceiling_for(profile);
    const bool self_test = source == BootSource::SelfTest || source == BootSource::UefiCheck;
    std::optional<QssdUefiSecureBoot> secure_boot;
    if (!secure_boot_profile.empty()) {
      if (source != BootSource::UefiNvmeInstaller && source != BootSource::UefiUsbInstaller &&
          source != BootSource::UefiDisk)
        throw std::invalid_argument("Secure Boot requiere un arranque UEFI.");
      secure_boot = QssdUefiSecureBoot::parse(secure_boot_profile);
      if (!secure_boot)
        throw std::invalid_argument("El perfil de Secure Boot es inválido o el verificador no está disponible.");
    }
    if (create_gib && create_capacity_bytes) throw std::invalid_argument("Capacidad de QSSD ambigua.");
    if (disk.empty() && (create_gib || create_capacity_bytes || !self_test))
      throw std::invalid_argument("Selecciona o crea un disco QSSD para iniciar.");
    // UEFI publishes the guest topology before the motherboard attaches the APs.
    pc_.cpu.configure_topology(topology,0);
    attach_state_ram(pc_, profile);
    pc_.cpu.use_windows_x64_profile(!self_test);
    // What the processor declares to Windows. Firmware and every secondary
    // processor take it from the boot processor, so it is set before either.
    pc_.cpu.declare(ProcessorIdentity::declared(processor_identity));
    // UEFI prepares its memory map before attaching the motherboard. Reserve
    // the board's BAR window at the same time as the installed RAM layout.
    if (high_ram_profile(profile.physical_bytes) || !graphics_vram.empty() ||
        source == BootSource::UefiNvmeInstaller || source == BootSource::UefiUsbInstaller ||
        source == BootSource::UefiDisk)
      pc_.reserve_pci_mmio(true);
    // reverseGPU's QRAM window, reserved with the same layout (UEFI map, ACPI).
    if (high_ram_profile(profile.physical_bytes)) {
      const auto [gpu_base, gpu_bytes] = PcMotherboardC06::reverse_gpu_window(pc_.cpu.memory.size());
      if (gpu_bytes) pc_.reserve_device_memory(gpu_base, gpu_bytes);
    }
    spill_ = configure_spill(pc_, ram_cache, !self_test);
    switch (source) {
      case BootSource::Iso:
        iso_ = std::make_shared<OpticalReader>(iso_fd, iso_bytes, optical_access);
        mount_iso();
        break;
      case BootSource::UefiNvmeInstaller:
      case BootSource::UefiUsbInstaller:
        iso_ = std::make_shared<OpticalReader>(iso_fd, iso_bytes, OpticalAccess::Direct);
        prepare_install_media(laplace_cycles==cosmic_pc::Cpu::LaplaceCycleMode::Act);
        break;
      case BootSource::Disk:
      case BootSource::UefiDisk:
        if (create_gib || create_capacity_bytes)
          throw std::invalid_argument("Un QSSD nuevo necesita arrancar primero desde una ISO.");
        break;
      case BootSource::SelfTest:
        pc_.boot_demo();
        quantum_ram_probe_ = run_selected_ram_probe();
        ram_transport_probe_ = run_ram_bus_probe();
        break;
      case BootSource::UefiCheck:
        uefi_firmware_ = std::make_unique<QssdUefiEntry>(pc_);
        uefi_firmware_->self_test();
        ram_transport_probe_ = run_ram_bus_probe();
        break;
      default:
        throw std::invalid_argument("Origen de arranque desconocido.");
    }
    const auto storage_seed = qssd_bus_ != PcMotherboardC06::QssdBus::Ide
        ? std::optional<std::uint64_t>{qssd_seed::system_seed} : std::nullopt;
    if (!disk.empty()) {
      if (create_capacity_bytes || create_gib) {
        const auto bytes = create_capacity_bytes ? create_capacity_bytes : create_gib * QssdDisk::kGiB;
        QssdDisk::create_bytes(disk, bytes, qssd_bus_ == PcMotherboardC06::QssdBus::Nvme
            ? QssdDisk::Format::MundoXForest : QssdDisk::Format::Classic);
      }
      disk_ = std::make_unique<QssdDisk>(disk, QssdDisk::Access::ReadWrite, workers_, storage_seed);
    }
    if (!data_disk.empty())
      data_disk_ = std::make_unique<QssdDisk>(data_disk, QssdDisk::Access::ReadWrite, workers_, storage_seed);
    if (installer_media_) {
      configure_uefi_firmware(disk,std::move(secure_boot));
      boot_uefi_installer();
    } else if (source == BootSource::Disk) {
      pc_.mount([this](auto offset, auto* target, auto count) {
        return disk_->read_bytes(offset, target, count);
      }, disk_->bytes(), "raw");
    } else if (source == BootSource::UefiDisk) {
      configure_uefi_firmware(disk,std::move(secure_boot));
      installed_esp_ = uefi_firmware_->select_disk(*disk_);
      if (!installed_esp_)
        throw std::runtime_error("El QSSD todavía necesita un cargador en su partición EFI.");
      boot_installed_esp(*installed_esp_);
    }
    if (disk_) {
      if (!pc_.firmware_active()) bios_disk_ = std::make_unique<BiosHardDisk>(pc_, *disk_);
      initial_disk_commits_ = disk_->stats().commits;
    }
    if (iso_ && !installer_media_) {
      board_ = std::make_unique<PcMotherboardC06>(pc_, disk_.get(),
          [reader = iso_](auto offset, auto* target, auto count) {
            return reader->read(offset, target, count);
          }, iso_->size(), graphics_vram, data_disk_.get(), topology, true, workers_, cpu_clock);
    } else {
      QssdNvmeInstaller::DmaReference reference;
      if constexpr (kQramPackedBuild && kQramIsoReferences) {
        if (installer_media_) reference = [this](auto address,auto offset,const auto* bytes,auto count) {
          if (const auto original = installer_media_->source_offset(offset,count))
            pc_.defer_media_reference(address,*original,bytes,count);
        };
      }
      TpmCrb::Submit tpm_submit;
      if (tpm_) tpm_submit = [this](const auto* request,auto bytes,auto& response) {
        return tpm_->submit(request,bytes,response,0);
      };
      board_ = std::make_unique<PcMotherboardC06>(
          pc_, disk_.get(), AtapiCdrom::Reader{}, 0, graphics_vram, data_disk_.get(), topology, true,
          workers_, cpu_clock, installer_media_.get(),std::move(reference),usb_installer_,qssd_bus_,
          std::move(tpm_submit),[this] {
            const auto log = uefi_firmware_ ? uefi_firmware_->tpm_event_log_address() : 0;
            return AcpiC06::TpmLog{log,log ? 64U << 10 : 0U};
          });
    }
    // QSSD reads become relations in QRAM, published by Mundo X. The option
    // only chooses between that and moving every byte; the guest sees the same.
    state_level_ = std::min(state_level,kStateLevelComposer);
    state_rules_ = state_level_ >= kStateLevelRules;
    board_->set_rule_transfer(state_rules_);
    // Laplace computes: a loop that counts to a bound is answered from the
    // law Ether describes, and a range being zeroed is one transformation of
    // processor and memory. Below this level both run as in Laplace 9.
    board_->set_evolution_law(state_level_ >= kStateLevelEvolution);
    board_->set_zero_fill_region(state_level_ >= kStateLevelEvolution);
    // Laplace 11: the composer of laws. Below this level only the laws of
    // Laplace 10 answer loops, exactly as that version did.
    board_->set_law_composer(state_level_ >= kStateLevelComposer, true);
    // A processor waiting on a cause takes no turns until the cause can have
    // changed. Only with worker threads, where a PAUSE hands the turn over.
    board_->set_causal_wait(state_level_ >= kStateLevelCausal && threaded_guest && !self_test);
    // In the app the build option is the switch: a build that carries the
    // 512-bit VRAM transport uses it. Tests keep choosing it per case.
    if (auto* gpu = board_->attached_gpu()) gpu->set_vram_bus512_enabled(GpuVram::bus512_compiled());
    // What each payload mover carries on this device, measured before the
    // guest runs and reported with the RAM transport fields. Long transfers
    // then take the 512-bit bulk mover only up to the size where it won.
    vram_bus::bulk512_limit.store(bus_caudal::once().bulk512_limit, std::memory_order_relaxed);
    board_->configure_rtc_clock(rtc_clock);
    if (!self_test) board_->enable_tsc_deadline();
    if constexpr (kQramPackedBuild) board_->enable_guest_supervisor();
    if (active_guest_clock && !self_test)
      board_->enable_active_clock({}, PcMotherboardC06::ClockStart::Guest32Or64);
    board_->enable_ps2_keyboard();
    if (threaded_guest) board_->enable_threaded_smp(worker_capacity_);
    board_->set_jit_cache_budget(kPrimeJitCacheBudgetBytes);
    board_->set_work_clock_turn_steps(kPrimeWorkClockTurnSteps);
    // Every exception Windows hands to a user-mode handler. The address to
    // watch is resolved later, once the kernel of this boot is identified.
    board_->set_user_entry_observer([this](const cosmic_pc::Cpu& cpu, unsigned processor) {
      try {
        user_exceptions_.record(capture_windows_user_exception(
            cpu, processor, user_exceptions_.total() < WindowsUserExceptionLog::kNamedEvents));
      } catch (...) {
        user_exceptions_.note_hook_failure();
      }
    });
    // The same access violation can also come back as a status from a system
    // call that could not use a buffer of its caller. SYSRET is not reached
    // before ring 3 exists, so this watch needs no kernel identity.
    board_->set_user_status_observer([this](const cosmic_pc::Cpu& cpu, unsigned processor) {
      try {
        service_failures_.record(capture_windows_service_failure(
            cpu, processor, service_failures_.total() < WindowsServiceFailureLog::kNamedEvents));
      } catch (...) {
        service_failures_.note_hook_failure();
      }
    });
    board_->watch_user_status(kWatchedServiceStatus);
    board_->set_zero_fill_burst_pages(kPrimeZeroFillBurstPages);
    if (!self_test) pc_.enable_guest_restart();
    pc_.enable_boot_acceleration();
    pc_.cpu.enable_page_translation_cache();
    pc_.cpu.enable_ether_arm64_blocks();
    if (!self_test) board_->configure_ether_branches(ether_branches);
    if (!self_test) board_->set_laplace_cycle_mode(laplace_cycles);
    // Android, disk boot and the ISO harness construct this same session.
    // Opt-out / observation sessions and the self-test retain their policy.
    if(!self_test && state_level_>=kStateLevelComposer &&
       laplace_cycles==cosmic_pc::Cpu::LaplaceCycleMode::Act &&
       (source_==BootSource::UefiUsbInstaller || source_==BootSource::UefiNvmeInstaller || source_==BootSource::UefiDisk)) {
      board_->enable_laplace_circuit(true);
      // VmBusPolicy (and the equivalent ISO runner) already choose the
      // shared-bus coordinator on each step_engine_window call.
      board_->enable_adaptive_bus(threaded_guest && worker_capacity_>1,true);
      board_->enable_laplace_stream();
    }
    if(wim_media_)board_->set_boot_wim([media=wim_media_](const auto* data,unsigned bytes,unsigned output) {
      return media->contains(data,bytes,output);
    });
    if (!self_test) start_boot_profile();
#if defined(MUNDO_X_PC_ETHER_NEXT)
    pc_.cpu.enable_ether_next();
#endif
    black_box_.reset(bugcheck_detail::monotonic_ns());
    install_black_box_trace_sinks();
  }

  static void create_disk(const std::filesystem::path& disk, unsigned gib) {
    QssdDisk::create(disk, gib);
  }

  bool system_disk_pristine() const {
    return disk_&&disk_->stats().commits==0;
  }

  void set_boot_trace(PrimeUefiTrace firmware, PrimeStorageTrace storage) {
    external_firmware_trace_=std::move(firmware);
    external_storage_trace_=std::move(storage);
    install_black_box_trace_sinks();
  }

  void set_boot_black_box_enabled(bool enabled) {
#if defined(REVERSE_WINDOWS_BOOT_BLACK_BOX) && !REVERSE_WINDOWS_BOOT_BLACK_BOX
    enabled=false;
#endif
    black_box_.set_enabled(enabled,bugcheck_detail::monotonic_ns());
    install_black_box_trace_sinks();
  }
  bool boot_black_box_enabled() const noexcept { return black_box_.enabled(); }

  void finish_boot_trace() noexcept { board_->finish_storage_trace(); }
  bool attach_pci_config_write_journal(const std::string& path, std::uint64_t session_started_ms) {
    return board_->attach_pci_config_write_journal(path, session_started_ms);
  }
  void set_cpuid_trace(const std::function<void(const cosmic_pc::Cpu::CpuidTrace&)>& trace) {
    board_->set_cpuid_trace(trace);
  }

  std::optional<std::uint32_t> sample_userspace_processors() const noexcept {
    if (!uefi_firmware_ || !uefi_firmware_->evidence().exited) return std::nullopt;
    return board_->userspace_processor_mask();
  }

  static std::string check_hardware(const std::filesystem::path& disk, int iso_fd=-1,
                                    std::uint64_t iso_bytes=0, const std::string& iso_error={},
                                    RamProfile profile=kDefaultRamProfile,
                                    const std::filesystem::path& ram_cache={},
                                    cosmic_pc::CpuTopology topology={}, bool native_uefi=false,
                                    bool sata_ahci=false) {
    const auto qssd_bus = select_qssd_bus(native_uefi,sata_ahci);
    const bool ahci = qssd_bus == PcMotherboardC06::QssdBus::Ahci;
    const auto* disk_check = ahci ? ",\"qssd_ahci\":" : native_uefi ? ",\"qssd_nvme\":" : ",\"qssd_ata\":";
    cosmic_pc::PcMachine pc(profile.physical_bytes, resident_budget(profile));
    attach_state_ram(pc, profile);
    const auto quantum_probe = run_selected_ram_probe();
    const auto transport_probe = run_ram_bus_probe();
    if (profile.physical_bytes > cosmic_pc::PcMachine::kLegacyPhysicalLimit) pc.reserve_pci_mmio(true);
    const auto spill = configure_spill(pc, ram_cache);
    if (!native_uefi) pc.boot_demo();
    auto& cpu = pc.cpu;
    cpu.use_windows_x64_profile();
    const auto cpuid = [&](std::uint32_t leaf) {
      constexpr unsigned address = 0x1000;
      cpu.reset(0, address);
      cpu.write16(address, 0xa20f); // CPUID
      cpu.regs[cosmic_pc::Cpu::EAX] = leaf;
      if (cpu.step() != cosmic_pc::StepResult::Executed)
        throw std::runtime_error("No se pudo consultar CPUID.");
      return cpu.regs;
    };
    const auto extended = cpuid(0x80000001U);
    const auto flag = [](std::uint64_t reg, unsigned bit) { return bool(reg & (1ULL << bit)); };
    if (native_uefi) {
      QssdUefiEntry firmware(pc);
      firmware.self_test();
      pc.run(1500);
    } else {
      pc.reset();
      pc.run(1500);
    }
    std::array<std::uint8_t,4000> cells{};
    pc.copy_vga_text(cells.data(), cells.size());
    std::string text;
    for (std::size_t i=0;i<cells.size();i+=2) text += char(cells[i]);
    const bool firmware_check = native_uefi && pc.cpu.is_long_mode() && pc.cpu.halted && !pc.cpu.fault &&
        text.rfind("UEFI x64 listo",0) == 0;
    const bool ram = native_uefi ? firmware_check && quantum_probe.passed :
        pc.waiting_key && text.find("ALU + RAM + lectura de disco: OK") != std::string::npos;
    const bool vga = native_uefi ? firmware_check :
        pc.waiting_key && text.find("Pulsa una tecla:") != std::string::npos;
    pc.reset();
    PcPowerPost power;
    bool pci_storage = false, pci_qssd = false, local_apic = false;
    EtherX86Check x86_sessions;
    decltype(cpu.regs) basic{};
    {
      const std::array<std::uint8_t,2048> optical_sector{};
      struct InstallerProbe final : BlockDisk {
        std::uint64_t sectors() const noexcept override { return 1; }
        std::uint64_t bytes() const noexcept override { return 512; }
        bool read(std::uint64_t lba,std::uint16_t count,std::uint8_t* out) override {
          return !lba && count == 1 && read_bytes(0,out,512);
        }
        bool read_bytes(std::uint64_t offset,std::uint8_t* out,std::size_t count) override {
          if (offset > bytes() || count > bytes() - offset || (count && !out)) return false;
          if (count) std::fill_n(out,count,0);
          return true;
        }
        bool write(std::uint64_t,std::uint16_t,const std::uint8_t*) override { return false; }
        bool flush() override { return true; }
      } installer_probe;
      AtapiCdrom::Reader optical;
      if (!native_uefi) {
        optical = [&](auto offset, auto* data, auto count) {
            if (offset > optical_sector.size() || count > optical_sector.size() - offset) return false;
            std::copy_n(optical_sector.data()+offset, count, data);
            return true;
        };
      }
      PcMotherboardC06 board(pc,native_uefi ? &installer_probe : nullptr,std::move(optical),
                            native_uefi ? 0 : optical_sector.size(),
                            {},nullptr,topology,false,{},PcMotherboardC06::CpuClock::Standard,
                            native_uefi ? &installer_probe : nullptr,{},native_uefi,qssd_bus);
      basic = cpuid(1);
      constexpr unsigned probe = 0x1000;
      cpu.reset(0, probe);
      cpu.write16(probe, 0x320f); // RDMSR
      cpu.regs[cosmic_pc::Cpu::ECX] = 0x1b;
      const auto base = cosmic_pc::PcMachine::kLocalApicAddress;
      local_apic = flag(basic[cosmic_pc::Cpu::EDX],9) &&
          cpu.step() == cosmic_pc::StepResult::Executed &&
          cpu.regs[cosmic_pc::Cpu::EDX] == 0 &&
          cpu.regs[cosmic_pc::Cpu::EAX] == (base | 0x900U) &&
          cpu.read32(AcpiC06::madt_address+36) == base &&
          (cpu.read32(base+0x30)&0xffU) == 0x14U;
      // Exercise guest I/O against the same motherboard used for ISO boots.
      std::array<std::uint8_t,16> pci_probe{{
          0x66,0xb8,0x08,0x10,0x00,0x80,0xba,0xf8,0x0c,0x66,0xef,
          0xba,0xfc,0x0c,0x66,0xed}};
      if (native_uefi) pci_probe[3] = QssdUsb3Installer::pci_device << 3;
      cpu.reset(0, 0x1000);
      cpu.memory.write_block(0x1000, pci_probe.data(), pci_probe.size());
      pci_storage = true;
      for (unsigned i=0;i<5 && pci_storage;++i) pci_storage = cpu.step() == cosmic_pc::StepResult::Executed;
      const auto pci_class = cpu.regs[cosmic_pc::Cpu::EAX];
      pci_storage = pci_storage && (native_uefi ? (pci_class >> 8) == QssdUsb3Installer::pci_class :
                                                  (pci_class >> 16) == 0x0101);
      if (native_uefi) {
        pci_probe[3] = (ahci ? QssdAhci::pci_device : QssdNvme::pci_device) << 3;
        cpu.reset(0,0x1000);
        cpu.memory.write_block(0x1000,pci_probe.data(),pci_probe.size());
        pci_qssd = true;
        for (unsigned i=0;i<5 && pci_qssd;++i) pci_qssd = cpu.step() == cosmic_pc::StepResult::Executed;
        const auto expected_class = ahci ? QssdAhci::pci_class : QssdNvme::pci_class;
        pci_qssd = pci_qssd && (cpu.regs[cosmic_pc::Cpu::EAX] >> 8) == expected_class;
      }
      if (cosmic_pc::Cpu::ether_arm64_host() &&
          topology.logical_processors() == kPrimeCpuTopology.logical_processors())
        x86_sessions = check_ether_x86_sessions(board);
      if (native_uefi) power.run(pc,board,topology.logical_processors());
    }

    auto optical_issue = iso_error;
    std::string disk_issue, ata_issue;
    const bool has_iso = iso_fd>=0 || !optical_issue.empty();
    const bool has_disk = !disk.empty();
    if (iso_fd>=0) {
      try {
        OpticalReader reader(iso_fd,iso_bytes);
        const auto read = [&](auto off, auto* into, auto len) {
          return reader.read(off,into,len);
        };
        if (native_uefi) {
          QssdInstallerMedia media(reader.size(),read);
          if (!media.filesystem()) throw std::runtime_error("La ISO necesita un árbol de archivos para UEFI.");
          (void)QssdUefiImage::boot_image(media,0x100000);
        } else {
          const auto plan = cosmic_pc::BootMedia(reader.size(),read).plan("iso");
          const auto address = std::uint64_t(plan.load_segment)*16;
          if (address>pc.cpu.memory.size() || plan.image.size()>pc.cpu.memory.size()-address)
            throw std::runtime_error("La imagen de arranque excede la RAM.");
        }
      } catch (const std::exception& error) { optical_issue = error.what(); }
    }
    if (has_disk) {
      try {
        QssdDisk volume(disk,QssdDisk::Access::ReadOnly);
        std::array<std::uint8_t,512> first{};
        if (!volume.read(0,1,first.data())) throw std::runtime_error("No se pudo leer el sector inicial.");
        try {
          if (ahci) check_ahci_identify(pc,volume);
          else if (native_uefi) check_nvme_identify(pc,volume);
          else check_ata_identify(pc,volume);
        } catch (const std::exception& error) { ata_issue = error.what(); }
      } catch (const std::exception& error) { disk_issue = error.what(); }
    }
    std::ostringstream out;
    out << std::boolalpha << "{\"schema\":\"reverse-windows-hardware-check-v1\",\"checks\":{"
        << "\"cpu_x64\":" << flag(extended[cosmic_pc::Cpu::EDX],29)
        << ",\"cpu_pae\":" << flag(basic[cosmic_pc::Cpu::EDX],6)
        << ",\"cpu_nx\":" << flag(extended[cosmic_pc::Cpu::EDX],20)
        << ",\"cpu_mmx\":" << flag(basic[cosmic_pc::Cpu::EDX],23)
        << ",\"cpu_sse\":" << flag(basic[cosmic_pc::Cpu::EDX],25)
        << ",\"cpu_sse2\":" << flag(basic[cosmic_pc::Cpu::EDX],26)
        << ",\"cpu_x87\":" << flag(basic[cosmic_pc::Cpu::EDX],0)
        << ",\"cpu_fxsr\":" << flag(basic[cosmic_pc::Cpu::EDX],24)
        << ",\"cpu_cx16\":" << flag(basic[cosmic_pc::Cpu::ECX],13)
        << ",\"cpu_lahf_sahf\":" << flag(extended[cosmic_pc::Cpu::ECX],0)
        << ",\"cpu_prefetchw\":" << flag(extended[cosmic_pc::Cpu::ECX],8)
        << ",\"ether_quantum_block\":" << check_quantum_block(*pc.quantum_session)
        << ",\"quantum_ram_guest\":" << quantum_probe.passed
        << ",\"ram_transport\":" << transport_probe.passed
        << ",\"lapic\":" << local_apic << ",\"ram\":" << ram;
    if (native_uefi) power.append(out);
    if (native_uefi)
      out << ",\"pci_usb3\":" << pci_storage << (ahci ? ",\"pci_ahci\":" : ",\"pci_nvme\":") << pci_qssd;
    else out << ",\"pci_ide\":" << pci_storage;
    out << ",\"vga\":" << vga << ",\"iso_boot\":";
    if (has_iso) out << optical_issue.empty(); else out << "null";
    out << ",\"qssd\":";
    if (has_disk) out << disk_issue.empty(); else out << "null";
    out << disk_check;
    if (!has_disk || !disk_issue.empty()) out << "null"; else out << ata_issue.empty();
    out << "},\"cpu_topology\":{\"sockets\":1,\"cores\":" << topology.cores
        << ",\"threads_per_core\":" << topology.threads_per_core
        << ",\"logical_processors\":" << ((basic[cosmic_pc::Cpu::EBX] >> 16) & 255U)
        << "},\"ram_profile\":";
    write_ram_profile(out, pc, spill, nullptr, resident_ceiling_for(profile));
    out << ",\"quantum_ram_probe\":";
    quantum_probe.write_json(out);
    out << ",\"quantum_ram_probe_scope\":\"isolated-guest-probe\"";
    out << ",\"ram_transport_probe\":";
    transport_probe.write_json(out);
    if (x86_sessions.requested_jobs) {
      out << ",\"ether_x86_sessions\":{\"passed\":" << x86_sessions.passed()
          << ",\"owners\":" << x86_sessions.owners << ",\"host_workers\":" << x86_sessions.host_workers
          << ",\"requested_jobs\":" << x86_sessions.requested_jobs
          << ",\"completed_jobs\":" << x86_sessions.completed_jobs
          << ",\"guest_steps\":" << x86_sessions.guest_steps
          << ",\"projected_steps\":" << x86_sessions.projected_steps
          << ",\"elapsed_ns\":" << x86_sessions.elapsed_ns
          << ",\"error\":" << cosmic_pc::PcMachine::quote(x86_sessions.error) << '}';
    }
    out << ",\"ready_for_windows10_install\":false,\"errors\":{"
        << "\"iso_boot\":" << cosmic_pc::PcMachine::quote(optical_issue)
        << ",\"qssd\":" << cosmic_pc::PcMachine::quote(disk_issue)
        << disk_check
        << cosmic_pc::PcMachine::quote(ata_issue) << "}}";
    return out.str();
  }

  std::uint64_t session_steps() const noexcept { return previous_boot_steps_+board_->total_processor_steps(); }

  // The owner serializes this with step(), input and device operations. Android
  // enforces that contract in native_machine.cpp::session() with one mutex, and
  // motherboard run() joins all SMP jobs before returning. No guest CPU or DMA
  // operation is allowed to run during this complete capture.
  WindowsBugcheckCapture windows_bugcheck_capture(bool force=false) const {
    const auto now=bugcheck_detail::monotonic_ns();
    if(!force && cached_bugcheck_ && cached_bugcheck_restarts_==restarts_ &&
        now>=cached_bugcheck_ns_ && now-cached_bugcheck_ns_<BootBlackBox::kCaptureRefreshNs) {
      auto cached=*cached_bugcheck_;
      cached.from_cache=true;
      cached.cache_age_ns=now>=cached.captured_monotonic_ns ? now-cached.captured_monotonic_ns : 0;
      return cached;
    }
    WindowsBugcheckCapture selected;
    selected.session_steps = session_steps();
    int selected_rank = -1;
    unsigned inspected = 0;
    bool truncated = false;
    const auto started = std::chrono::steady_clock::now();
    board_->inspect_started_processors_with_id([&](const auto& cpu, unsigned id) {
      if (std::chrono::steady_clock::now() - started >= std::chrono::milliseconds(8)) {
        truncated = true;
        return true;
      }
      auto candidate = reverse_windows::capture_windows_bugcheck(cpu, id, selected.session_steps, true);
      ++inspected;
      const bool informative = candidate.error != "no_verified_kernel_in_supported_anchors" &&
          candidate.error != "long_mode_paging_required" &&
          candidate.error != "kernel_resolution_time_budget_exhausted";
      const int rank = (candidate.read_success ? 16 : candidate.identity_verified ? 8 :
                        informative ? 4 : cpu.is_long_mode() ? 2 : 0) + (candidate.halt_observed ? 1 : 0);
      if (rank > selected_rank) {
        selected = std::move(candidate);
        selected_rank = rank;
      }
      // A complete capture already contains both globals. Per-processor
      // execution history belongs to the flight recorder; do not scan every
      // other core merely to find one currently inside HaliHaltSystem.
      return selected.read_success;
    });
    selected.inspected_processors = inspected;
    selected.processor_scan_truncated = truncated;
    cached_bugcheck_=selected;
    cached_bugcheck_ns_=selected.captured_monotonic_ns ? selected.captured_monotonic_ns : now;
    cached_bugcheck_restarts_=restarts_;
    return selected;
  }

  // What the interpreter retired, by opcode, over every configured processor:
  // the instructions that translated blocks and loop operators left to it.
  // Laplace's ledger: where every retired step of this phase came from, in
  // the order the processor decides it. 1 a known law (an exact operator),
  // 2 a proven cycle (handed over or answered in closed form), 3 reuse of a
  // verified independent decoder result, 4 new work (JIT or interpreter),
  // 5 an outside event (turns handed over at PAUSE, halted processors, idle
  // host time). Counts only; nothing here changes how the guest runs.
  void write_laplace_ledger(std::ostream& out, const PcMotherboardC06::LaplaceCycleTotals& laplace,
                            std::uint64_t phase_steps, std::uint64_t translated_steps,
                            std::uint64_t law_steps) const {
    using Mode = cosmic_pc::Cpu::LaplaceCycleMode;
    const auto mode = board_->laplace_cycle_mode();
    const auto& cycles = laplace.cycles;
    // A gated decoder call retires one step before scalar accounting.
    // Its estimated savings are never a second credit to guest work.
    const auto answers = board_->laplace_codec_totals().takeovers;
    const auto reused = board_->laplace_dispatch_totals().control.reuse_hits;
    const auto known = translated_steps + law_steps + cycles.jumped_steps + answers;
    unsigned started = 0, halted = 0;
    for (unsigned id = 0; id < board_->logical_processors(); ++id) {
      const std::string_view state = board_->processor_state(id);
      started += state == "running" || state == "halted";
      halted += state == "halted";
    }
    const auto& clock = board_->work_clock_stats();
    out << ",\"laplace\":{\"mode\":\"" << (mode == Mode::Act ? "act" : mode == Mode::Observe ? "observe" : "off")
        << "\",\"steps\":{\"phase\":" << phase_steps
        << ",\"law\":" << law_steps
        << ",\"cycle_closed_form\":" << cycles.jumped_steps
        << ",\"reuse\":" << reused
        << ",\"codec_fresh\":" << answers - reused
        << ",\"translated\":" << translated_steps
        << ",\"interpreted\":";
    if (known <= phase_steps) out << phase_steps - known;
    else out << "null";
    out << "},\"alcance_law\":\"pasos_agrupados_segun_ether_coverage_batched_steps\","
           "\"cycles\":{\"snapshots\":" << cycles.snapshots
        << ",\"proofs\":" << cycles.proofs
        << ",\"multi_return_proofs\":" << cycles.multi_return_proofs
        << ",\"changed_returns\":" << cycles.changed_returns
        << ",\"store_boundaries\":" << cycles.writes_stopped
        << ",\"repeated_steps\":" << cycles.repeated_steps
        << ",\"longest_cycle_steps\":" << cycles.longest_cycle
        << ",\"turns_handed_over\":" << cycles.yields
        << ",\"closed_form_answers\":" << cycles.jumps
        << ",\"processors_with_proofs\":" << laplace.processors_with_proofs
        << "},\"waiting\":{\"turns_handed_over_total\":" << board_->pause_yields()
        << ",\"processors_started\":" << started
        << ",\"processors_halted\":" << halted
        << ",\"idle_host_ns\":" << clock.idle_ns
        << "},\"reuse\":\"verified_codec_exact_input\"}";
  }

  // What the processor declares and how often Windows took it up, summed
  // over every processor.
  // How much of the machine runs under the state domain of Mundo X.
  //   0  canonical: bytes travel, a waiting processor takes its turns
  //   1  QSSD -> QRAM by relation
  //   2  and a processor waiting on a cause is parked until the cause changes
  //   3  and Laplace computes: counting loops from their law, zeroing by region
  //   4  and the composer: laws of loops built from the laws of their instructions
  static constexpr unsigned kStateLevelCanonical = 0, kStateLevelRules = 1, kStateLevelCausal = 2,
      kStateLevelEvolution = 3, kStateLevelComposer = 4;
  unsigned state_level() const noexcept { return state_level_; }

  // What lives under the state domain of Mundo X in this run, read from the
  // machine: each law's outcomes, what Bridge X carried, what RAM adopted
  // without producing bytes, and what the disk said its blocks were.
  void write_state_domain(std::ostream& out, const std::array<std::uint64_t,512>& opcodes,
                          std::uint64_t translated, std::uint64_t cycles) const {
    using namespace mundo_x::state;
    out << ",\"mundo_x_state\":{\"level\":" << state_level_
        << ",\"rule_transfer\":" << (board_->rule_transfer() ? "true" : "false")
        << ",\"immutable_sources\":" << (immutable_space_ ? immutable_space_->mounted() : 0) << ",\"laws\":{";
    static constexpr const char* names[] = {"storage_to_memory","region_assign","region_relate","evolution"};
    // An evolution of registers has no dependents to tell, so each processor
    // records its own and Mundo X is not called once per loop. They are
    // added here to what the authority itself published under that law.
    const auto evolved = board_->evolution_totals();
    // Likewise a range zeroed as one transformation is a region assignment
    // made by the processor that holds the bus, counted by the board.
    const auto& fill = board_->zero_fill_stats();
    for (std::size_t i = 0; i < static_cast<std::size_t>(Law::Count); ++i) {
      auto law = pc_.mundo.stats(static_cast<Law>(i));
      if (static_cast<Law>(i) == Law::Evolution) {
        law.outcomes[0] += evolved.law.compare_exit_batches + evolved.law.composed_batches + evolved.law.memory_batches;
        law.equivalent_steps += evolved.law.compare_exit_steps + evolved.law.composed_steps + evolved.law.memory_steps;
      } else if (static_cast<Law>(i) == Law::RegionAssign) {
        law.outcomes[0] += fill.regions;
        law.equivalent_steps += fill.region_steps;
      }
      out << (i ? "," : "") << '"' << names[i] << "\":{\"published\":" << law.outcomes[0]
          << ",\"stale\":" << law.outcomes[1] << ",\"invalid\":" << law.outcomes[2]
          << ",\"costlier\":" << law.outcomes[3] << ",\"failed\":" << law.outcomes[4]
          << ",\"rule_cost_bytes\":" << law.cost << ",\"canonical_cost_bytes\":" << law.canonical_cost
          << ",\"equivalent_steps\":" << law.equivalent_steps << ",\"spans_written\":" << law.spans_written << '}';
    }
    const auto bridge = pc_.mundo.bridge().stats();
    out << "},\"bridge_x\":{\"events\":" << bridge.events << ",\"deliveries\":" << bridge.deliveries
        << ",\"events_without_dependents\":" << bridge.untouched << ",\"dependencies\":" << bridge.dependencies
        << ",\"released\":" << bridge.released << ",\"largest_fanout\":" << bridge.largest_fanout
        << ",\"urgent_deliveries\":" << bridge.urgent_deliveries << '}';
    const auto adopted = pc_.cpu.memory.adopt_stats();
    out << ",\"ram_adoption\":{\"calls\":" << adopted.calls << ",\"declined\":" << adopted.declined
        << ",\"constant_bytes\":" << adopted.constant_bytes << ",\"pattern_bytes\":" << adopted.pattern_bytes
        << ",\"seed_bytes\":" << adopted.seed_bytes << ",\"reference_bytes\":" << adopted.reference_bytes
        << ",\"produced_bytes\":" << adopted.materialized_bytes << '}';
    QssdDisk::DescribeStats described;
    for (const auto* disk : {disk_.get(),data_disk_.get()}) if (disk) {
      const auto one = disk->describe_stats();
      described.calls += one.calls; described.declined += one.declined;
      described.zero_blocks += one.zero_blocks; described.pattern_blocks += one.pattern_blocks;
      described.seeded_blocks += one.seeded_blocks; described.raw_blocks += one.raw_blocks;
      described.reference_blocks += one.reference_blocks;
    }
    out << ",\"qssd_describe\":{\"calls\":" << described.calls << ",\"declined\":" << described.declined
        << ",\"zero_blocks\":" << described.zero_blocks << ",\"pattern_blocks\":" << described.pattern_blocks
        << ",\"seeded_blocks\":" << described.seeded_blocks << ",\"raw_blocks\":" << described.raw_blocks
        << ",\"reference_blocks\":" << described.reference_blocks << '}';
    QssdNvme::Evidence nvme{};
    if (const auto* controller = board_->attached_qssd_nvme()) nvme = controller->evidence();
    out << ",\"nvme\":{\"rule_reads\":" << nvme.rule_reads << ",\"rule_read_bytes\":" << nvme.rule_read_bytes
        << ",\"scatter_rule_writes\":" << nvme.scatter_rule_writes << ",\"scatter_rule_bytes\":" << nvme.scatter_rule_bytes
        << ",\"mixed_rule_writes\":" << nvme.mixed_rule_writes << ",\"mixed_rule_bytes\":" << nvme.mixed_rule_bytes
        << ",\"rule_read_spans\":" << nvme.rule_read_spans << ",\"undescribed_reads\":" << nvme.rule_undescribed
        << ",\"unpublished_reads\":" << nvme.rule_unpublished << ",\"byte_reads\":" << nvme.reads - nvme.rule_reads
        << '}';
    // Third chain. Each park is a processor that stopped taking turns until
    // a cell it depends on changed; each poll while parked is a turn it did
    // not take. The rejections say why other PAUSE sites were not waits.
    const auto wait = board_->causal_wait_totals();
    static constexpr const char* ends[] = {"cell_changed","interrupt","horizon","run"};
    static constexpr const char* rejects[] = {"state","code","leaves_described_subset","stores","stack","too_long",
        "ambiguous","reads_no_cell","too_many_cells","moving_address","not_ram"};
    out << ",\"causal_wait\":{\"enabled\":" << (board_->causal_wait() ? "true" : "false")
        << ",\"parks\":" << wait.parks << ",\"parked_now\":" << wait.parked_now
        << ",\"polls_while_parked\":" << wait.polls_parked << ",\"told_by_bridge_x\":" << wait.told_by_bridge
        << ",\"waits_described\":" << wait.described << ",\"resumed_by\":{";
    for (std::size_t i = 0; i < wait.ended.size(); ++i)
      out << (i ? "," : "") << '"' << ends[i] << "\":" << wait.ended[i];
    out << "},\"not_a_wait\":{";
    for (std::size_t i = 0; i < wait.rejected.size(); ++i)
      out << (i ? "," : "") << '"' << rejects[i] << "\":" << wait.rejected[i];
    out << "}}";
    // Laplace 10. Loops answered from the law Ether describes: how many, and
    // how many guest instructions those answers stand for. They were retired
    // with their exact count, so every clock of the guest advanced as if
    // each one had run. And the ranges zeroed as one transformation.
    out << ",\"evolution\":{\"enabled\":" << (board_->evolution_law() ? "true" : "false")
        << ",\"counting_loops_answered\":" << evolved.law.compare_exit_batches
        << ",\"steps_not_executed\":" << evolved.law.compare_exit_steps
        << ",\"processors\":" << evolved.processors
        << ",\"not_answered\":{\"few_rounds_left\":" << evolved.law.few_rounds
        << ",\"not_a_fixed_step\":" << evolved.law.not_fixed_step << '}'
        << ",\"zero_regions\":{\"enabled\":" << (board_->zero_fill_region() ? "true" : "false")
        << ",\"regions\":" << fill.regions << ",\"region_pages\":" << fill.region_pages
        << ",\"largest_region_pages\":" << fill.largest_region_pages
        << ",\"bursts\":" << fill.bursts << ",\"pages\":" << fill.pages << ",\"steps\":" << fill.steps
        << ",\"sampled_pages\":" << fill.sampled_pages << ",\"sampled_host_ns\":" << fill.sampled_ns
        << "}}";
    // Laplace 11. The composer: laws built from the laws of the instructions
    // (once per loop, then reused), how many of them have a closed resolution
    // and why the others do not, loops resolved with them and the guest
    // instructions that stands for, and why a resolvable law gave no answer
    // for some state. InfiniteCore can resolve the binary domain and is
    // measured in the tests; it is not chosen here while it costs more than
    // the direct product, and the count says so.
    static constexpr const char* no_resolution[] = {"resolvable","incomplete","no_branch","memory","effects",
        "untracked_place","no_domain","no_exit","too_large","memory_carried","memory_exit"};
    static constexpr const char* no_answer[] = {"none","unreadable","moving_bound","not_fixed_step","few_rounds",
        "not_worth","layout","guard"};
    out << ",\"composer\":{\"enabled\":" << (board_->law_composer() ? "true" : "false")
        << ",\"laws_composed\":" << evolved.composed.compiled << ",\"laws_reused\":" << evolved.composed.reused
        << ",\"laws\":{";
    for (std::size_t i = 0; i < evolved.composed.rejected.size(); ++i)
      out << (i ? "," : "") << '"' << no_resolution[i] << "\":" << evolved.composed.rejected[i];
    out << "},\"loops_resolved\":" << evolved.law.composed_batches
        << ",\"steps_not_executed\":" << evolved.law.composed_steps << ",\"binary_doubling_steps\":" << evolved.law.binary_doubling_steps
        << ",\"not_answered\":{";
    for (std::size_t i = 1; i < evolved.law.composer_declined.size(); ++i)
      out << (i > 1 ? "," : "") << '"' << no_answer[i] << "\":" << evolved.law.composer_declined[i];
    // Memory: loops whose composed law reads and stores memory, made
    // effective as regions of QRAM. Bytes filled and copied, pages handed to
    // the memory whole (a rule or a shared page where it can keep one), and
    // why such a law gave no answer for some state: `layout` is stores that
    // do not tile or regions that meet, `guard` is memory that could not be
    // touched then without a fault, a device, a page table or its own code.
    const auto write_short_loops = [&](unsigned index) {
      const auto& counts = evolved.law.short_loops[index];
      const auto histogram = [&](const auto& bins) {
        out << '[';
        for (unsigned n = 0; n < bins.size(); ++n) out << (n ? "," : "") << bins[n];
        out << ']';
      };
      out << ",\"medicion_few_rounds\":{\"intentos_por_vueltas_hasta_salida\":";
      histogram(counts.guest_exit_rounds);
      out << ",\"intentos_por_vueltas_concedidas\":";
      histogram(counts.budget_rounds);
      out << ",\"pasos_candidatos_hasta_salida_por_intento\":" << counts.guest_exit_candidate_steps
          << ",\"pasos_candidatos_por_presupuesto_por_intento\":" << counts.budget_candidate_steps
          << ",\"otros_intentos\":" << counts.other_attempts
          << ",\"episodios_con_salida_observada\":" << evolved.law.few_rounds_exits[index]
          << ",\"episodios_interrumpidos\":" << evolved.law.few_rounds_interrupted[index]
          << ",\"episodios_pendientes\":" << evolved.law.few_rounds_pending[index]
          << ",\"retiros_posteriores_observados_sin_duplicar\":" << evolved.law.few_rounds_retired[index]
          << ",\"indice_histograma\":\"vueltas\",\"alcance_retiros\":\"cuerpo_identificado_despues_del_rechazo\"}";
    };
    out << '}';
    write_short_loops(0);
    out << ",\"memory\":{\"loops_resolved\":" << evolved.law.memory_batches
        << ",\"steps_not_executed\":" << evolved.law.memory_steps << ",\"regions\":" << evolved.law.memory_regions
        << ",\"fill_bytes\":" << evolved.law.memory_fill_bytes << ",\"copy_bytes\":" << evolved.law.memory_copy_bytes
        << ",\"whole_pages\":" << evolved.law.memory_whole_pages << ",\"not_answered\":{";
    for (std::size_t i = 1; i < evolved.law.memory_declined.size(); ++i)
      out << (i > 1 ? "," : "") << '"' << no_answer[i] << "\":" << evolved.law.memory_declined[i];
    out << '}';
    write_short_loops(1);
    out << ",\"fixed_word_rmw_steps\":" << evolved.law.fixed_word_rmw_steps
        << ",\"data_search_steps\":" << evolved.law.data_search_steps
        << ",\"data_search_rule_steps\":" << evolved.law.data_search_rule_steps
        << ",\"memory_multi_sum_steps\":" << evolved.law.memory_multi_sum_steps
        << "},\"resolved_by_infinitecore\":0}";
    // Legacy resolution records the governor of the dispatch. Some memory and register laws visit the body.
    // The exclusive family partition below uses the retirement site and counts each machine step once.
    const auto governed = board_->total_processor_steps();
    const auto by_law = evolved.law.compare_exit_steps + evolved.law.composed_steps + evolved.law.memory_steps +
        fill.region_steps;
    const auto disk_law = pc_.mundo.stats(Law::StorageToMemory);
    family_diagnostic::Snapshot family;
    family.retired = governed;
    family.bins = opcodes;
    family.has_instruction_detail=true;
    family.blocks=board_->translated_families_before_init();
    board_->inspect_configured_processors([&](const cosmic_pc::Cpu& cpu) {
      family.blocks.add(cpu.translated_families());
      family.batches.add(cpu.batch_families());
      family.scalar_fallbacks.add(cpu.scalar_fallbacks());
      family.contexts.add(cpu.scalar_contexts());
      for (unsigned i=0;i<family.scalar.size();++i) {
        family.scalar[i]+=cpu.scalar_families()[i];
        family.scalar_minimum[i]+=cpu.scalar_law_minimum()[i];
      }
      const auto& maps=cpu.retired_escapes().bins;
      for (unsigned m=0;m<maps.size();++m)
        for (unsigned n=0;n<maps[m].size();++n) family.escapes.bins[m][n]+=maps[m][n];
    });
    family.contexts.add(family.blocks.contexts);
    family.memory_family_retired = evolved.law.memory_family_retired;
    family.memory_family_projected = evolved.law.memory_family_projected;
    family.memory_family_closed = evolved.law.memory_family_closed;
    family.memory_family_specialized = evolved.law.memory_family_specialized;
    family.android_laplace_arithmetic = true;  // Selected for every vCPU when this session is created.
    family.counting = evolved.law.compare_exit_steps;
    family.composed = evolved.law.composed_steps;
    family.memory = evolved.law.memory_steps;
    family.memory_scan = evolved.law.memory_scan_steps;
    family.ordered_memory = evolved.law.ordered_memory_steps;
    family.read_proof = evolved.law.proof_steps;
    family.convergence = evolved.law.convergence_steps;
    family.suffix = evolved.law.convergence_suffix;
    family.column = evolved.law.column_steps;
    family.column_identity = evolved.law.column_identity;
    family.memory_rule_sum = evolved.law.memory_rule_sum_steps;
    family.data_search = evolved.law.data_search_steps;
    family.data_search_rule = evolved.law.data_search_rule_steps;
    family.fixed_word_rmw = evolved.law.fixed_word_rmw_steps;
    family.ordered_registers = evolved.law.ordered_register_steps;
    const auto& exits = evolved.law.nonaffine_exit_work;
    const auto& domains = evolved.law.outside_domain_work;
    family.nonaffine_exit_work = {exits.ordered, exits.scalar, exits.translated, exits.decoded};
    family.outside_domain_work = {domains.ordered, domains.scalar, domains.translated, domains.decoded};
    family.overlap_copy_steps = evolved.law.ordered_overlap_copy_steps;
    family.gapped_store_steps = evolved.law.ordered_gapped_store_steps;
    family.layout_witnessed_steps = evolved.law.ordered_layout_witnessed_steps;
    family.zero = fill.region_steps;
    family.cyclic = cycles;
    family.translated = translated;
    family.nvme_reads = nvme.reads;
    family.nvme_rules = nvme.rule_reads;
    family.parks = wait.parks;
    family.polls = wait.polls_parked;
    const auto secondary = board_->secondary_crypto_work();
    family.rsa = (pc_.cpu.ci_mulsub32_stats().laplace_limbs + secondary.ci_mulsub32.laplace_limbs)
        * cosmic_pc::ci_mulsub32::steps_per_limb
        + pc_.cpu.ci_mulsub32_stats().piece_steps + secondary.ci_mulsub32.piece_steps;
    family.products = pc_.cpu.laplace_products() + secondary.laplace_products;
    family.carry = pc_.cpu.laplace_carry_words() + secondary.laplace_carry_words;
    if (const auto* usb = board_->attached_installer_usb3()) family.usb_commands = usb->evidence().host_commands;
    family.firmware_calls = uefi_firmware_ ? uefi_firmware_->evidence().calls : 0;
    family.acpi_timer_reads = board_->hal_evidence().acpi_pm_timer_reads;
    family.irqs = board_->evidence().irq_delivered;
    family.video_bytes = vga_transfer_bytes_;
    out << ",\"family_work\":";
    family.write(out);
    // Same conservative numerator as the 132.10 benchmark. Nested bit,
    // chain and induction counters are diagnostics, never extra steps.
    const std::uint64_t confirmed=family.counting+(family.composed-family.ordered_registers)+
        family.memory_steps_closed()+family.zero;
    const std::uint64_t direct=confirmed+evolved.law.terminal_steps+evolved.law.substitution_steps+
        evolved.law.excluded_steps;
    const auto needed=governed-governed/10; // ceil(0.90 * governed), without overflow
    out << ",\"resolution\":{\"scope\":\"steps_retired_by_all_processors\",\"governed_steps\":" << governed
        << ",\"resolved_by_law_steps\":" << by_law
        << ",\"direct_132_10\":{\"steps\":" << direct
        << ",\"target_steps\":" << needed
        << ",\"remaining\":" << (direct<needed?needed-direct:0)
        << ",\"within_total\":" << (direct<=governed?"true":"false")
        << ",\"coverage_met\":" << (governed && direct<=governed && direct>=needed?"true":"false") << '}'
        << ",\"exclusion\":{\"steps\":" << evolved.law.excluded_steps
        << ",\"ranges\":" << evolved.law.excluded_ranges
        << ",\"trials\":" << evolved.law.exclusion_trials << '}'
        << ",\"terminal\":{\"steps\":" << evolved.law.terminal_steps
        << ",\"extended\":" << evolved.law.terminal_extended
        << ",\"short\":" << evolved.law.terminal_short
        << ",\"reads\":" << evolved.law.terminal_read_steps
        << ",\"saved\":" << evolved.law.terminal_saved
        << ",\"native_exits\":" << evolved.law.terminal_native_exits
        << ",\"chain_deferred\":" << evolved.law.terminal_chain_deferred
        << ",\"trials\":" << evolved.law.terminal_trials << '}'
        << ",\"substitution\":{\"steps\":" << evolved.law.substitution_steps
        << ",\"boolean_steps\":" << evolved.law.boolean_steps
        << ",\"boolean_read_steps\":" << evolved.law.boolean_read_steps
        << ",\"outputs\":" << evolved.law.substitution_outputs << '}'
        << ",\"column\":{\"trials\":" << evolved.law.column_trials
        << ",\"identity_steps\":" << evolved.law.column_identity
        << ",\"steps\":" << evolved.law.column_steps
        << ",\"pairs\":" << evolved.law.column_pairs << '}'
        << ",\"convergence\":{\"trials\":" << evolved.law.convergence_trials
        << ",\"steps\":" << evolved.law.convergence_steps
        << ",\"suffix_steps\":" << evolved.law.convergence_suffix << '}'
        << ",\"shift_steps\":" << evolved.law.shift_steps
        << ",\"chain\":{\"consults\":" << evolved.law.chain_consults
        << ",\"steps\":" << evolved.law.chain_answers
        << ",\"inside\":" << evolved.law.chain_inside << '}'
        << ",\"induction\":{\"trials\":" << evolved.law.induction_trials
        << ",\"answers\":" << evolved.law.induction_answers
        << ",\"bit_fast_trials\":" << evolved.law.bit_fast_trials
        << ",\"bit_fast_answers\":" << evolved.law.bit_fast_answers
        << ",\"bit_steps\":" << evolved.law.induction_boolean_steps
        << ",\"polynomial_rejections_without_bit_proof\":{";
    constexpr const char* reasons[]={"domain","memory","predicate","width","high_half","early_exit",
       "evaluation","exit_degree","degree","identity","moving_bounds","short_horizon"};
    static_assert(std::size(reasons)==unsigned(mundo_x::laplace::Induction::Reason::Count));
    for(unsigned i=0;i<std::size(reasons);++i)
      out<<(i?",\"":"\"")<<reasons[i]<<"\":"<<evolved.law.induction_rejections[i];
    out << "},\"new_direct_subsets_by_family\":{";
    for(unsigned i=0;i<cosmic_pc::retirement::size;++i)
      out<<(i?",\"":"\"")<<cosmic_pc::retirement::ids[i]<<"\":{\"boolean\":"
         <<evolved.law.boolean_by_family[i]<<",\"bit_induction\":"<<evolved.law.bit_induction_by_family[i]<<'}';
    out << '}'
        << ",\"steps\":" << evolved.law.induction_steps
        << ",\"nonlinear_steps\":" << evolved.law.induction_nonlinear
        << ",\"max_degree\":" << evolved.law.induction_degree << '}'
        << ",\"read_proof\":{\"trials\":" << evolved.law.proof_trials
        << ",\"recorded\":" << evolved.law.proof_recorded
        << ",\"steps\":" << evolved.law.proof_steps << '}'
        << ",\"of_them\":{\"counting_loops\":" << evolved.law.compare_exit_steps
        << ",\"composed_laws\":" << evolved.law.composed_steps
        << ",\"composed_memory_laws\":" << evolved.law.memory_steps
        << ",\"zero_regions\":" << fill.region_steps << '}'
        << ",\"desglose_resolucion\":{\"recorridos_confirmados\":"
        << family.ordered_registers + family.memory_steps_walked()
        << ",\"sin_recorrer_confirmados\":" << confirmed
        << ",\"recorrido_interno_indeterminado\":" << family.memory_steps_with_unknown_traversal() << '}'
        << ",\"resolved_otherwise_steps\":" << (governed >= by_law ? governed - by_law : 0)
        << ",\"joint_transformations\":{\"processor_and_memory\":" << fill.regions + evolved.law.memory_batches
        << ",\"disk_and_memory\":" << nvme.rule_reads << '}'
        << ",\"turns_not_taken_while_parked\":" << wait.polls_parked
        << ",\"invalidated\":{\"disk_to_memory_stale_or_invalid\":" << disk_law.outcomes[1] + disk_law.outcomes[2] << '}'
        << ",\"infinitecore_in_these_laws\":0}}";
  }
  void write_processor_identity(std::ostream& out) const {
    cosmic_pc::Cpu::DeclaredUse use;
    board_->inspect_configured_processors([&](const cosmic_pc::Cpu& cpu) {
      const auto& counted = cpu.declared_use();
      use.timestamp_reads += counted.timestamp_reads;
      use.arch_capabilities_reads += counted.arch_capabilities_reads;
      use.address_space_loads += counted.address_space_loads;
      use.power_leaf_queries += counted.power_leaf_queries;
      use.advanced_power_leaf_queries += counted.advanced_power_leaf_queries;
    });
    out << ",\"processor_identity\":";
    ProcessorIdentity::write_json(out, pc_.cpu, use);
  }

  std::array<std::uint64_t,cosmic_pc::Cpu::kInterpretedOpcodes> write_interpreted_opcodes(std::ostream& out) const {
    constexpr auto entries = cosmic_pc::Cpu::kInterpretedOpcodes;
    std::array<std::uint64_t, entries> steps{};
    board_->inspect_configured_processors([&](const cosmic_pc::Cpu& cpu) {
      const auto& counted = cpu.interpreted_opcodes();
      for (unsigned i = 0; i < entries; ++i) steps[i] += counted[i];
    });
    std::array<unsigned, entries> order{};
    std::uint64_t total = 0;
    for (unsigned i = 0; i < entries; ++i) { order[i] = i; total += steps[i]; }
    constexpr unsigned shown = 32;
    std::partial_sort(order.begin(), order.begin() + shown, order.end(),
        [&](unsigned a, unsigned b) { return steps[a] != steps[b] ? steps[a] > steps[b] : a < b; });
    out << ",\"interpreted_opcodes\":{\"scope\":\"current_boot_all_processors\",\"steps\":" << total
        << ",\"map\":\"one byte, or 0f and the second byte; 0f38, 0f3a, c4 and c5 stand for their whole maps\""
        << ",\"top\":[";
    for (unsigned i = 0; i < shown && steps[order[i]]; ++i) {
      constexpr char digits[] = "0123456789abcdef";
      const auto opcode = order[i];
      out << (i ? "," : "") << "{\"opcode\":\"" << (opcode >= 256 ? "0f" : "")
          << digits[(opcode >> 4) & 15] << digits[opcode & 15] << "\",\"steps\":" << steps[opcode] << '}';
    }
    out << "]}";
    write_untranslated_forms(out);
    return steps;
  }

  // Which exact instructions Éter declined, by cause, across all processors.
  void write_untranslated_forms(std::ostream& out) const {
    std::map<std::uint64_t, std::uint64_t> merged;
    std::uint64_t dropped = 0;
    board_->inspect_configured_processors([&](const cosmic_pc::Cpu& cpu) {
      const auto& forms = cpu.untranslated_forms();
      constexpr auto every = cosmic_pc::Cpu::UntranslatedForms::kSampleEvery;
      for (const auto& slot : forms.slots) if (slot.key) merged[slot.key] += slot.steps * every;
      dropped += forms.dropped * every;
    });
    std::vector<std::pair<std::uint64_t, std::uint64_t>> order(merged.begin(), merged.end());
    std::sort(order.begin(), order.end(), [](const auto& a, const auto& b) {
      return a.second != b.second ? a.second > b.second : a.first < b.first;
    });
    out << ",\"untranslated_forms\":{\"scope\":\"current_boot_all_processors\",\"sample_every\":"
        << cosmic_pc::Cpu::UntranslatedForms::kSampleEvery << ",\"dropped\":" << dropped
        << ",\"top\":[";
    constexpr char digits[] = "0123456789abcdef";
    for (std::size_t i = 0; i < order.size() && i < 48; ++i) {
      const auto key = order[i].first;
      const auto cause = unsigned(key >> 40) - 1, count = unsigned(key >> 32) & 0xffU;
      std::string bytes;
      for (unsigned b = 0; b < count; ++b) {
        const auto value = unsigned(key >> (24 - 8 * b)) & 0xffU;
        if (b) bytes += ' ';
        bytes += digits[value >> 4];
        bytes += digits[value & 15];
      }
      out << (i ? "," : "") << "{\"cause\":\""
          << (cause < cosmic_pc::retirement::scalar_fallback_names.size() ? cosmic_pc::retirement::scalar_fallback_names[cause] : "?")
          << "\",\"bytes\":\"" << bytes << "\",\"steps\":" << order[i].second << '}';
    }
    out << "]}";
  }

  // Owner thread, after run() has joined its workers. At most once a second.
  void owner_housekeeping() noexcept {
    const auto now = bugcheck_detail::monotonic_ns();
    if (housekeeping_ns_ && now >= housekeeping_ns_ && now - housekeeping_ns_ < 1'000'000'000ULL) return;
    housekeeping_ns_ = now;
    if (!linux_terminal_) refresh_user_exception_watch(now);
    if (!timeline_.due(now)) return;
    try {
      using T = SessionTimeline;
      T::Point point{};
      point[T::Steps] = session_steps();
      point[T::TranslatedSteps] = board_->cpu_execution_totals().ether_steps;
      const auto& clock = board_->work_clock_stats();
      point[T::GuestMilliseconds] = clock.granted_ns / 1'000'000;
      point[T::WithheldMilliseconds] = clock.withheld_ns / 1'000'000;
      point[T::IdleMilliseconds] = clock.idle_ns / 1'000'000;
      if (const auto* nvme = board_->attached_qssd_nvme()) {
        const auto state = nvme->evidence();
        point[T::NvmeCommands] = state.commands;
        point[T::NvmeReadSectors] = state.read_sectors[0] + state.read_sectors[1];
        point[T::NvmeWrittenSectors] = state.written_sectors[0] + state.written_sectors[1];
      }
      if (const auto* usb = board_->attached_installer_usb3()) point[T::UsbBytes] = usb->evidence().bytes;
      point[T::UserExceptions] = user_exceptions_.total();
      point[T::ServiceFailures] = service_failures_.total();
      point[T::JitCacheTrims] = board_->jit_cache_governor_stats().trims;
      point[T::Restarts] = restarts_;
      timeline_.add(now, point);
    } catch (...) {
      user_exceptions_.note_hook_failure();
    }
  }

  // The dispatcher address belongs to one boot: look for it until the kernel
  // has stored it, then confirm it now and then. An identity that cannot be
  // verified at this instant says nothing about the address already found.
  void refresh_user_exception_watch(std::uint64_t now) noexcept {
    if (!uefi_firmware_ || !uefi_firmware_->evidence().exited) return;
    const std::uint64_t interval = user_exception_watch_ ? 60'000'000'000ULL : 5'000'000'000ULL;
    if (user_exception_watch_checked_ns_ && now >= user_exception_watch_checked_ns_ &&
        now - user_exception_watch_checked_ns_ < interval) return;
    user_exception_watch_checked_ns_ = now;
    try {
      const auto identity = windows_bugcheck_capture();
      if (!identity.identity_verified) return;
      std::uint64_t dispatcher = 0;
      board_->inspect_started_processors_with_id([&](const auto& cpu, unsigned id) {
        if (id != identity.processor_id) return false;
        dispatcher = resolve_windows_user_exception_dispatcher(cpu, identity);
        return true;
      });
      // A verified kernel whose pointer cannot be read keeps what was found.
      if (!dispatcher && user_exception_watch_) return;
      if (dispatcher != user_exception_watch_) {
        board_->watch_user_entry(dispatcher);
        user_exception_watch_ = dispatcher;
      }
      user_exceptions_.note_watch(dispatcher, dispatcher != 0);
    } catch (...) {
      user_exceptions_.note_hook_failure();
    }
  }

  // Optional host investigation only. Call after the normal diagnostic has
  // populated its identity cache, while all CPUs/DMA remain quiescent. This
  // deliberately does not refresh that cache or run another kernel resolver.
  void write_boot_wait_probe(std::ostream& out) const {
    WindowsBootWaitProbe probe;
    probe.session_steps=session_steps();
    probe.captured_monotonic_ns=bugcheck_detail::monotonic_ns();
    if(cached_bugcheck_ && cached_bugcheck_restarts_==restarts_) {
      const auto now=probe.captured_monotonic_ns;
      if(now>=cached_bugcheck_ns_ && now-cached_bugcheck_ns_<BootBlackBox::kCaptureRefreshNs) {
        probe.error="boot_cpu_unavailable";
        board_->inspect_started_processors_with_id([&](const auto& cpu,unsigned id) {
          if(id!=0) return false;
          probe=capture_windows_boot_wait_probe(cpu,*cached_bugcheck_,probe.session_steps,true);
          return true;
        });
      } else {
        probe.error="cached_identity_stale";
      }
    }
    write_windows_boot_wait_probe_json(out,probe);
  }

  // A grant is shared by all vCPUs. Only work actually retired by the board
  // counts. Each guest checkpoint and every sub-grant shares one host deadline.
  Step step_engine_window(std::chrono::nanoseconds duration, bool coordinator_shared_bus = false) {
    using Clock = cosmic_pc::PcMachine::RunClock;
    if (duration.count() <= 0 || duration > kMaxEngineWindow)
      throw std::invalid_argument("Ventana de ejecución fuera del intervalo admitido.");
    board_->enable_execution_target();
    board_->service_network();  // frames and interrupts that arrived between windows
    const auto nvme_before = board_->nvme_service_ns();
    const auto routes_before = engine_routes();
    const auto restarts_before = restarts_;
    const auto start = Clock::now();
    const auto deadline = start + duration;
    const auto before = session_steps();
    engine_requested_ = engine_clock_.window(start, deadline).cycles();
    engine_retired_ = 0;
    auto status = Step::Running;
    bool early_poll = false;
    do {
      const auto remaining = engine_requested_ - engine_retired_;
      const auto offered = static_cast<unsigned>(std::min<std::uint64_t>(remaining, 0x7fffffff));
      // The owner has joined every worker at this boundary. Allow one
      // earlier device service on late windows without extending the grant.
      const auto chunk = engine_retired_ ? offered : pc_.cpu.laplace_window_limit(offered);
      status = step(chunk, deadline, coordinator_shared_bus);
      const auto retired = session_steps() - before;
      const bool progressed = retired > engine_retired_;
      engine_retired_ = retired;
      if (status != Step::Running || !progressed || retired >= engine_requested_) break;
      if (chunk < offered && restarts_ == restarts_before && Clock::now() + duration/8 < deadline) {
        board_->service_network(); // network and sound, no guest steps
        early_poll = true;
      }
    } while (Clock::now() < deadline);
    board_->service_network();
    engine_elapsed_ns_ = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
    if (restarts_ == restarts_before)
      pc_.cpu.laplace_window_result(duration.count(), engine_elapsed_ns_, engine_retired_, early_poll);
    ++engine_windows_;
    if (linux_terminal_ && restarts_ == restarts_before) {
      const auto spent = board_->nvme_service_ns() - nvme_before;
      auto& timing = linux_timing_;
      timing.peak_ns = std::max(timing.peak_ns, engine_elapsed_ns_);
      if (spent) ++timing.with_io;
      if (engine_elapsed_ns_ > 16'666'667) {
        ++timing.long_windows;
        if (spent) ++timing.long_with_io;
        timing.long_ns += engine_elapsed_ns_;
        timing.long_io_ns += spent;
      }
    }
    // Idle time only: a window in which the guest barely ran (its vCPUs wait in
    // HLT for a timer or an interrupt) is followed by a short minimal-state slice.
    // A busy window gets none.
    if (restarts_ == restarts_before && engine_retired_ < kQramIdleWindowSteps) {
      const auto now = Clock::now();
      // A small retirement count can also mean an expensive guest window.
      // On Terminal-X spend only the slack left before the next input/video poll.
      const auto slice = now + std::chrono::milliseconds(1);
      if (!linux_terminal_) qram_minimal_state_pass(now, slice);
      else if (now < deadline) qram_minimal_state_pass(now, std::min(deadline, slice));
      else ++qram_minimal_.no_slack;
    }
    engine_total_retired_ += engine_retired_;
    engine_peak_retired_ = std::max(engine_peak_retired_, engine_retired_);
    if (restarts_ == restarts_before) engine_window_routes_ = engine_routes() - routes_before;
    else engine_window_routes_.reset();
    if (!kQramPackedBuild && engine_retired_ == engine_requested_ && status == Step::Running) {
      // Keep phase across short OS wake-up delays. Drop stale slots after a
      // pause or a missed window so the foreground VM never accrues a backlog.
      const bool on_time = next_engine_window_ != Clock::time_point{} && start >= next_engine_window_ &&
                           start - next_engine_window_ < duration;
      next_engine_window_ = (on_time ? next_engine_window_ : start) + duration;
    } else {
      next_engine_window_ = {};
    }
    return status;
  }

  // Sample only between windows, after all workers joined. Single-CPU
  // firmware and fully independent jobs don't exercise the bus selector.
  std::uint64_t shared_bus_rounds() const noexcept {
    if (!board_) return 0;
    const auto& s = board_->threaded_smp_stats();
    return s.dispatches + s.coordinator_shared_bus_rounds;
  }
  std::uint64_t last_engine_retired() const noexcept { return engine_retired_; }
  std::chrono::nanoseconds engine_delay() const noexcept {
    using Clock = cosmic_pc::PcMachine::RunClock;
    const auto now = Clock::now();
    return now < next_engine_window_ ? std::chrono::duration_cast<std::chrono::nanoseconds>(next_engine_window_ - now)
                                     : std::chrono::nanoseconds::zero();
  }

  // The owner calls this between execution windows, after parallel readers join.
  // Changing measurement mode preserves all accumulated counters and timings.
  void set_backing_read_timing_enabled(bool enabled) noexcept {
    pc_.cpu.memory.set_backing_read_timing_enabled(enabled);
  }

  cosmic_pc::EtherStateRam::ConnectorTranslation translate_ether_pages(cosmic_pc::EtherPageConnector::Codec codec,
      std::size_t max_visited, std::uint64_t recent_writes, cosmic_pc::PcMachine::RunClock::time_point deadline,
      bool linked_seed = true,
      cosmic_pc::EtherPageConnector::ReadMode mode = cosmic_pc::EtherPageConnector::ReadMode::FieldCache) noexcept {
    return pc_.cpu.memory.translate_connector_pages(codec, max_visited, recent_writes, deadline, linked_seed, mode);
  }

  void observe_ether_cache(bool enabled) noexcept { pc_.cpu.memory.observe_connector_reads(enabled); }

  void configure_ether_x86_sessions(unsigned workers, unsigned max_sessions_per_vcpu) {
    board_->configure_ether_x86_sessions(workers, max_sessions_per_vcpu);
  }
#ifdef __ANDROID__
  unsigned host_lane_count() const noexcept { return workers_->size(); }
  std::vector<int> host_thread_ids() const { return workers_->android_thread_ids(); }
#endif

  std::optional<EtherX86Sessions::Ticket> submit_ether_x86_session(unsigned vcpu, EtherX86Sessions::Job job) {
    return board_->submit_ether_x86_session(vcpu, std::move(job));
  }

  Step step(unsigned budget, cosmic_pc::PcMachine::RunClock::time_point deadline=
            cosmic_pc::PcMachine::RunClock::time_point::max(), bool coordinator_shared_bus = false) {
    guest_step_started_=true;
    if (const auto paused = pending_fault(true)) { sample_black_box(true); return *paused; }
    if (!is_stopped()) {
      // The window scopes parallel/maintenance access. Its ISO lines belong to the mounted reader.
      const auto media_window = pc_.cpu.memory.media_read_window();
      const auto slice = boot_profile_ ? boot_profile_->budget(budget, pc_) : budget;
      const auto run_start=black_box_.enabled()?bugcheck_detail::monotonic_ns():0;
      board_->run(slice,deadline,coordinator_shared_bus);
      if(black_box_.enabled())black_box_.add_run_wall(bugcheck_detail::monotonic_ns()-run_start);
      if (!linux_terminal_ && !windows_boot_.ready() && uefi_firmware_ && uefi_firmware_->evidence().exited) {
        board_->publish_windows_userspace(windows_boot_);
      }
      if (boot_profile_) boot_profile_->after_run(pc_, *board_);
      owner_housekeeping();
    }
    if (!pc_.cpu.fault && pc_.host_error.empty() &&
        pc_.guest_restart() != cosmic_pc::PcMachine::GuestRestart::None) {
      const auto steps = board_->total_processor_steps();
      const auto restart_count = restarts_;
      restart_guest();
      if (restarts_ != restart_count) previous_boot_steps_ += steps;
    }
    sample_black_box(board_->faulted_cpu()!=nullptr || is_stopped());
    if (const auto paused = pending_fault(false)) return *paused;
    if (pc_.waiting_key) return Step::WaitingKey;
    if (is_stopped()) return Step::Halted;
    return Step::Running;
  }

  bool is_stopped() const noexcept {
    return board_->evidence().powered_off ||
        (pc_.cpu.halted && !pc_.cpu.flag(cosmic_pc::Cpu::IF) && !board_->secondary_can_run());
  }

  void pointer(int dx,int dy,unsigned buttons){board_->pointer(dx,dy,buttons,linux_terminal_);}

  bool key(unsigned ascii, unsigned scancode, bool pressed) {
    if (ascii > 255 || (scancode > 255 && (scancode & ~255U) != 0xe000U))
      throw std::invalid_argument("Código de teclado BIOS inválido.");
    if (is_stopped() || pc_.cpu.fault || !pc_.host_error.empty()) return false;
    const bool was_waiting = pc_.waiting_key;
    auto& held_route = key_routes_[(scancode & 0xffU) + (scancode > 0xff ? 256 : 0)];
    auto route = held_route;
    // Keep a key's make, repeat and break on the same interface even when
    // the guest switches from its firmware to the controller.
    if (pressed && route == KeyRoute::None) {
      if (uefi_firmware_ && uefi_firmware_->has_console_input()) route = KeyRoute::Uefi;
      else if (pc_.cpu.is_real_mode() && (was_waiting || !board_->guest_uses_ps2_scancodes())) route = KeyRoute::Bios;
      else route = KeyRoute::Ps2;
    }
    if (!pressed) held_route = KeyRoute::None;
    if (route == KeyRoute::Uefi) {
      uefi_firmware_->key(ascii,scancode,pressed);
      if (pressed) held_route = route;
    } else if (route == KeyRoute::Bios) {
      pc_.key_event(static_cast<std::uint8_t>(ascii), scancode, pressed);
      if (pressed) held_route = route;
    } else if (route == KeyRoute::Ps2 && scancode && board_->inject_ps2_key(scancode, pressed)) {
      if (pressed) held_route = route;
    }
    return was_waiting && !pc_.waiting_key;
  }

  // Terminal-X boots Linux even when waking from S3. Select its profile
  // before either handoff. Windows sessions retain their original probes.
  void select_linux_guest() noexcept {
    linux_terminal_ = true;
    board_->measure_linux_io();
  }

  void flush() {
    const bool boot_synced = !disk_ || disk_->flush();
    const bool data_synced = !data_disk_ || data_disk_->flush();
    if (!boot_synced) throw std::runtime_error("No se pudo sincronizar el QSSD de arranque.");
    if (!data_synced) throw std::runtime_error("No se pudo sincronizar el QSSD de datos.");
  }

  cosmic_pc::PcVideoInfo video_info() const noexcept {
    auto info = pc_.video_info();
    if (const auto* gpu = board_->attached_gpu()) if (const auto* display = gpu->active_scanout()) {
      info.graphics = true;
      info.width = display->width();
      info.height = display->height();
      info.pitch = display->pitch();
      info.byte_size = display->bytes();
      info.physical_address = gpu->config_word(RWGPU_PCI_SCANOUT_BAR);
    }
    return info;
  }
  bool video_pending() const noexcept {
    const auto* gpu = board_->attached_gpu();
    const auto* display = gpu ? gpu->active_scanout() : nullptr;
    if (!display && !pc_.video_info().graphics) return pc_.cpu.memory.write_watch()->pending();
    return vbe_.pending(display);
  }

  std::size_t copy_text(std::uint8_t* target, std::size_t capacity) {
    if (!target || capacity < presented_text_.size())
      throw std::invalid_argument("Buffer VGA insuficiente.");
    if (pc_.video_info().graphics) return 0;
    const auto& watch = *pc_.cpu.memory.write_watch();
    if (text_visible_ && !watch.pending()) return 0;
    const bool new_mode = watch.full();
    const auto frame = vga_.capture();
    const bool refresh = !text_visible_ || new_mode || frame.changed_cells;
    if (frame.full_snapshot) {
      presented_text_ = frame.complete;
    } else {
      for (const auto& cell : frame.updates) {
        presented_text_[cell.index * 2] = cell.character;
        presented_text_[cell.index * 2 + 1] = cell.attribute;
      }
    }
    vga_serial_ = frame.qssd_serial;
    vga_transfer_bytes_ = frame.transferred_bytes;
    text_visible_ = true;
    vbe_.require_full();
    pc_.cpu.memory.acknowledge_write_watch();
    if (!refresh) return 0;
    std::memcpy(target, presented_text_.data(), presented_text_.size());
    note_output_update(presented_text_.data(),presented_text_.size());
    return presented_text_.size();
  }

  VideoUpdate capture_video(std::uint8_t* text, std::size_t capacity) {
    const auto info = video_info();
    if (!info.graphics)
      return {info.width, info.height, copy_text(text, capacity), nullptr};
    text_visible_ = false;
    auto width = info.width;
    auto height = info.height;
    if (width > kMaxVideoWidth || height > kMaxVideoHeight) {
      if (std::uint64_t(width) * kMaxVideoHeight >= std::uint64_t(height) * kMaxVideoWidth) {
        height = std::max(1U, height * kMaxVideoWidth / width);
        width = kMaxVideoWidth;
      } else {
        width = std::max(1U, width * kMaxVideoHeight / height);
        height = kMaxVideoHeight;
      }
    }
    auto* gpu = board_->attached_gpu();
    const auto& packet = vbe_.capture(width, height, gpu ? gpu->active_scanout() : nullptr);
    if(!packet.empty())note_output_update(reinterpret_cast<const std::uint8_t*>(packet.data()),packet.size()*sizeof(packet.front()));
    return {width, height, 0, packet.empty() ? nullptr : &packet};
  }

  void retry_video() noexcept {
    text_visible_ = false;
    vbe_.require_full();
    pc_.cpu.memory.invalidate_write_watch();
  }

  std::string guest_diagnostic(bool detailed) const {
    const auto platform = board_->evidence();
    const auto* faulted = board_->faulted_cpu();
    auto status = platform.powered_off ? "powered_off" : faulted ? "fault" : pc_.status();
    if (ram_wait_headroom_ && board_->has_memory_budget_fault()) status = "waiting_ram";
    if (status == "halted" && board_->secondary_can_run()) status = "running";
    const auto topology = pc_.cpu.topology();
    const auto video = pc_.video_info();
    const auto memory = pc_.cpu.memory.metrics();
    const auto system_io = disk_io_evidence(0);
    const auto* atapi = board_->attached_atapi();
    const bool handed_off = uefi_firmware_ ? uefi_firmware_->evidence().exited :
        board_->guest_supervisor_stats().handoff_step.has_value();
    std::ostringstream rip;
    rip << std::uppercase << std::hex << pc_.cpu.eip;
    std::ostringstream out;
    out << "{\"schema\":\"reverse-windows-guest-session-v1\",\"source\":\"" << source_name()
        << "\",\"status\":\"" << status << "\",\"machine\":{\"instructions\":" << pc_.cpu.instructions
        << ",\"cpu_mode\":\"" << pc_.cpu.mode_name() << "\",\"rip_hex\":\"" << rip.str()
        << "\",\"windows_ready\":" << (windows_boot_.ready() ? "true" : "false") << '}';
    if(const auto* serial=board_->kd_serial()){out<<",\"kd_serial\":";serial->write_json(out);}
    if(const auto* nic=board_->attached_nic()){out<<",\"network\":";nic->write_json(out);}
    if(const auto* bal=board_->attached_balloon()){out<<",\"free_page_reporting\":";bal->write_json(out);}
    write_qram_minimal_state(out);
    if(const auto* snd=board_->attached_sound()){out<<",\"sound\":";snd->write_json(out);}
    write_windows_boot(out,detailed);
    write_pci_config_evidence(out);
    const auto branch_evidence = board_->ether_branch_evidence();
    using BranchMode = cosmic_pc::Cpu::EtherBranchMode;
    const char* branch_mode = branch_evidence.mode == BranchMode::Prepare ? "prepare" :
        branch_evidence.mode == BranchMode::Live ? "live" : "off";
    out << ",\"ether_superposition\":{\"mode\":\"" << branch_mode
        << "\",\"prepared_groups\":" << branch_evidence.prepared_groups
        << ",\"prepared_blocks\":" << branch_evidence.prepared_blocks
        << ",\"live_groups\":" << branch_evidence.live_groups
        << ",\"live_steps\":" << branch_evidence.live_steps << '}';
    write_hal_evidence(out);
    out << ",\"boot_progress\":{\"session_steps\":" << session_steps()
        << ",\"handed_off\":" << (handed_off ? "true" : "false") << ",\"restarts\":" << restarts_
        << "},\"cpu_topology\":{\"cores\":" << topology.cores << ",\"threads_per_core\":" << topology.threads_per_core
        << ",\"logical_processors\":" << topology.logical_processors() << ",\"started\":" << board_->processors_started()
        << ",\"virtual_cycles\":" << pc_.cpu.clock_cycles()
        << ",\"pause_yields\":" << board_->pause_yields()
        << ",\"translated_steps\":" << board_->cpu_execution_totals().ether_steps
        << "},\"ram_profile\":{\"usable_bytes\":" << pc_.usable_ram_bytes()
        << ",\"memory_backend\":" << cosmic_pc::PcMachine::quote(reported_ram_backend(pc_.cpu.memory))
        << ",\"pattern_pages\":" << memory.pattern_pages
        << ",\"iso_reference_pages\":" << pc_.cpu.memory.media_reference_pages();
    write_ram_transport_fields(out, pc_.cpu.memory);
    out << "},\"optical\":{\"bios_reads\":" << pc_.disk_reads
        << ",\"atapi_sectors\":" << (atapi ? atapi->activity().read_sectors : 0)
        << "},\"video\":{\"graphics\":" << (video.graphics ? "true" : "false") << ",\"width\":" << video.width
        << ",\"height\":" << video.height << ",\"mode\":" << video.mode
        << "},\"irq\":{\"delivered\":" << platform.irq_delivered << ",\"lapic_delivered\":" << platform.apic_irqs
        << "},\"disk\":{\"logical_bytes\":" << (disk_ ? disk_->bytes() : 0)
        << ",\"transport\":" << cosmic_pc::PcMachine::quote(system_io.transport)
        << ",\"read_sectors\":" << system_io.read_sectors << ",\"write_sectors\":" << system_io.write_sectors
        << "},\"guest_supervisor\":";
    board_->write_guest_supervisor(out);
    if (const auto* nvme = board_->attached_installer_nvme()) {
      const auto nvme_stats = nvme->evidence();
      out << ",\"installer_media\":{\"transport\":\"nvme\",\"nvme_reads\":" << nvme_stats.reads
          << ",\"nvme_bytes\":" << nvme_stats.bytes;
      write_nvme_io(out,*nvme,nvme_stats);
      out << '}';
    }
    write_usb3_media(out,false);
    if (const auto* nvme = board_->attached_qssd_nvme()) {
      const auto state = nvme->evidence();
      out << ",\"qssd_nvme\":{";
      write_nvme_windows_polling(out,state);
      write_nvme_io(out,*nvme,state);
      out << '}';
    }
    const auto& cpu = faulted ? *faulted : pc_.cpu;
    if (detailed && cpu.fault) {
      out << ",\"cpu_fault\":{\"message\":" << cosmic_pc::PcMachine::quote(cpu.fault->describe()) << '}';
    }
    if (ram_transport_probe_) {
      out << ",\"ram_transport_probe\":";
      ram_transport_probe_->write_json(out);
    }
    out << '}';
    return out.str();
  }

  void enable_kd_serial(){
    if(guest_step_started_)throw std::invalid_argument("Activa COM1 KD antes del primer turno del invitado.");
    if(board_->kd_serial()) return;
    if(installer_media_) installer_media_->enable_kd_bcd();
    board_->enable_kd_serial();
  }
  // A plain COM1 for a guest that is not Windows (a Linux console): the same
  // UART as KD, without changing any boot configuration on the media.
  void enable_com1(){
    if(guest_step_started_)throw std::invalid_argument("Activa COM1 antes del primer turno del invitado.");
    board_->enable_com1_interrupts();
  }
  // Unknown I/O ports float high and ignore writes instead of stopping the machine.
  void enable_open_bus(){ board_->set_open_bus(true); }
  // CPUID declares SSE4.1 too (the instructions run either way). Linux and its
  // programs take SSE4.1 for granted next to SSE4.2 and PCLMULQDQ.
  void declare_sse41(){ board_->set_sse41_declared(true); }
  void press_power_button(){ board_->press_power_button(); }
  void learn_width(bool on){board_->learn_width(on);}
  void enable_quantum_x86(bool on) noexcept { board_->enable_quantum_x86(on); }
  void enable_laplace_circuit(bool on){ board_->enable_laplace_circuit(on); }
  void enable_adaptive_bus(bool on){ board_->enable_adaptive_bus(on); }
  void enable_pc_details(){ board_->set_pc_details(true); }
  // Intérprete Mundo X across every processor of the board.
  cosmic_pc::Cpu::MundoXStats mundo_x_stats() const {
    cosmic_pc::Cpu::MundoXStats t;
    const auto add = [&](const cosmic_pc::Cpu& cpu) {
      const auto& s = cpu.mundo_x_stats();
      t.blocks += s.blocks; t.steps += s.steps; t.plans += s.plans; t.hits += s.hits;
      t.empty += s.empty; t.stops += s.stops; t.lane_steps += s.lane_steps;
      t.collisions += s.collisions; t.stale += s.stale; t.unversioned += s.unversioned;
      t.chained += s.chained; t.back_edges += s.back_edges; t.loops_through += s.loops_through; t.tlb_hits += s.tlb_hits; t.tlb_misses += s.tlb_misses;
      for (std::size_t i = 0; i < t.ended_by.size(); ++i) t.ended_by[i] += s.ended_by[i];
    };
    if (board_) board_->for_each_processor(add);
    else add(pc_.cpu);
    return t;
  }
  // ---- S3: dormir y despertar (estado guardado) ----
  // The guest sleeps through ACPI S3 (sleep button, or its own suspend): it quiesces
  // its devices, parks the other processors and writes SLP_TYP=S3. The machine then
  // keeps only what a real S3 keeps: RAM and the FACS waking vector. Waking builds a
  // fresh machine (devices powered off, as after a real S3), puts that RAM back and
  // starts the boot processor at the vector in real mode, as a BIOS does on resume.
  struct SleepImageHeader {
    std::array<char,8> magic{};
    std::uint32_t version = 0, wake_vector = 0;
    std::uint64_t ram_bytes = 0, iso_bytes = 0, iso_digest = 0;
    std::uint64_t disk_word = 0, disk_nonzero = 0;
    std::uint32_t fb_width = 0, fb_height = 0;
    std::uint64_t pages = 0;
  };
  static constexpr std::array<char,8> kSleepMagic{'R','V','D','S','3','\0','\0','\0'};
  static constexpr std::uint32_t kSleepVersion = 2;
  static constexpr std::size_t kSleepPage = 4096;
  static constexpr std::uint64_t kSleepFill = std::uint64_t(1) << 63;
  void press_sleep_button() { if (board_) board_->press_sleep_button(); }
  bool sleeping() const noexcept { return board_ && board_->sleeping(); }
  std::uint64_t sleep_resumes() const noexcept { return sleep_resumes_; }

  // What the image must match on wake: same RAM size, same ISO, same QSSD content.
  SleepImageHeader sleep_identity() const {
    SleepImageHeader h;
    h.magic = kSleepMagic;
    h.version = kSleepVersion;
    h.ram_bytes = pc_.cpu.memory.size();
    if (iso_) {
      h.iso_bytes = iso_->size();
      std::vector<std::uint8_t> head(std::min<std::uint64_t>(h.iso_bytes, 1 << 20));
      if (!head.empty() && iso_->read(0, head.data(), head.size())) {
        std::uint64_t f = 1469598103934665603ULL;
        for (const auto b : head) { f ^= b; f *= 1099511628211ULL; }
        h.iso_digest = f;
      }
    }
    if (disk_) {
      const auto x = disk_->xor_summary();
      h.disk_word = x.word;
      h.disk_nonzero = x.nonzero_blocks;
    }
    return h;
  }

  // Writes RAM and the waking vector after the guest entered S3. Returns the bytes written.
  std::uint64_t save_sleep_image(const std::filesystem::path& file) {
    if (!sleeping()) throw std::logic_error("La máquina no está dormida (S3).");
    std::array<std::uint8_t,64> facs{};
    pc_.cpu.memory.read_block(AcpiC06::facs_address, facs.data(), facs.size());
    std::uint32_t vector = 0; std::uint64_t xvector = 0;
    std::memcpy(&vector, facs.data() + 12, 4);
    std::memcpy(&xvector, facs.data() + 24, 8);
    if (!vector || xvector || vector >= 0x100000U)
      throw std::runtime_error("El invitado no dejó un vector de despertar de modo real.");
    auto h = sleep_identity();
    h.wake_vector = vector;
    const auto video = pc_.video_info();
    if (video.graphics) { h.fb_width = video.width; h.fb_height = video.height; }
    // Absent pages are the seeded field: its ranges go with the image, and so do
    // pages whose quantum-bound cells the page map alone would not list.
    std::vector<std::uint64_t> pages;
    pc_.cpu.memory.for_each_mapped_page([&](std::uint64_t index) { pages.push_back(index); });
    pc_.cpu.memory.for_each_quantum_page([&](std::uint64_t index) { pages.push_back(index); });
    std::sort(pages.begin(), pages.end());
    pages.erase(std::unique(pages.begin(), pages.end()), pages.end());
    const auto field = pc_.cpu.memory.field_ranges();
    h.pages = pages.size();
    const auto temporary = std::filesystem::path(file).concat(".nuevo");
    std::FILE* out = std::fopen(temporary.c_str(), "wb");
    if (!out) throw std::runtime_error("No se pudo crear el estado guardado.");
    std::vector<char> buffer(8 << 20);
    std::setvbuf(out, buffer.data(), _IOFBF, buffer.size());
    std::uint64_t written = 0;
    const auto put = [&](const void* data, std::size_t bytes) {
      if (std::fwrite(data, 1, bytes, out) != bytes) {
        std::fclose(out);
        std::filesystem::remove(temporary);
        throw std::runtime_error("No se pudo escribir el estado guardado.");
      }
      written += bytes;
    };
    put(&h, sizeof h);
    const std::uint64_t field_words = field.size();
    put(&field_words, sizeof field_words);
    put(field.data(), field.size() * sizeof(std::uint64_t));
    std::array<std::uint8_t,kSleepPage> page{};
    for (const auto index : pages) {
      pc_.cpu.memory.read_block(index * kSleepPage, page.data(), page.size());
      const bool fill = std::all_of(page.begin(), page.end(), [&](auto b) { return b == page[0]; });
      const std::uint64_t tag = index | (fill ? kSleepFill : 0);
      put(&tag, sizeof tag);
      if (fill) put(page.data(), 1);
      else put(page.data(), page.size());
    }
    std::fflush(out);
    ::fsync(::fileno(out));
    std::fclose(out);
    std::filesystem::rename(temporary, file);
    return written;
  }

  // Diagnostics only: visit every started processor between windows.
  template <class Visit> void diagnostic_for_each_cpu(Visit&& visit) const {
    if (board_) board_->for_each_processor(visit);
    else visit(pc_.cpu);
  }
  // Diagnostics only: every mapped RAM page, in the sleep-image page format, after a zero header.
  void diagnostic_dump_ram(const std::filesystem::path& file) {
    std::FILE* out = std::fopen(file.c_str(), "wb");
    if (!out) throw std::runtime_error("No se pudo crear el volcado.");
    SleepImageHeader h{};
    std::vector<std::uint64_t> pages;
    pc_.cpu.memory.for_each_mapped_page([&](std::uint64_t index) { pages.push_back(index); });
    h.pages = pages.size();
    std::fwrite(&h, sizeof h, 1, out);
    std::array<std::uint8_t,kSleepPage> page{};
    for (const auto index : pages) {
      pc_.cpu.memory.read_block(index * kSleepPage, page.data(), page.size());
      std::fwrite(&index, sizeof index, 1, out);
      std::fwrite(page.data(), 1, page.size(), out);
    }
    std::fclose(out);
  }

  // Wakes from an image written by save_sleep_image(). Call once, right after the
  // session is built and before it runs. A stale or foreign image is deleted and
  // the machine boots normally (returns false). any_medium: the guest no longer uses
  // its boot medium (Reverse D Linux v8 lets go of the ISO once it runs from the QSSD),
  // so the app may wake it with the small boot ISO instead of the full one.
  bool resume_sleep_image(const std::filesystem::path& file, bool any_medium = false) {
    std::error_code ignored;
    if (!std::filesystem::exists(file, ignored)) return false;
    std::FILE* in = std::fopen(file.c_str(), "rb");
    if (!in) return false;
    std::vector<char> buffer(8 << 20);
    std::setvbuf(in, buffer.data(), _IOFBF, buffer.size());
    SleepImageHeader h;
    const auto want = sleep_identity();
    const bool valid = std::fread(&h, sizeof h, 1, in) == 1 && h.magic == want.magic && h.version == want.version &&
        h.ram_bytes == want.ram_bytes &&
        (any_medium || (h.iso_bytes == want.iso_bytes && h.iso_digest == want.iso_digest)) &&
        h.disk_word == want.disk_word && h.disk_nonzero == want.disk_nonzero && h.wake_vector &&
        uefi_firmware_ && board_;
    if (!valid) {
      std::fclose(in);
      std::filesystem::remove(file, ignored);
      last_sleep_error_ = "estado guardado de otra ISO, otro disco u otra RAM: arranque normal";
      return false;
    }
    std::uint64_t field_words = 0;
    std::vector<std::uint64_t> field;
    if (std::fread(&field_words, sizeof field_words, 1, in) != 1 || field_words > (std::uint64_t(1) << 32)) {
      std::fclose(in); throw std::runtime_error("Estado guardado incompleto.");
    }
    field.resize(field_words);
    if (std::fread(field.data(), sizeof(std::uint64_t), field.size(), in) != field.size()) {
      std::fclose(in); throw std::runtime_error("Estado guardado incompleto.");
    }
    // Everything the fresh firmware wrote goes back to the field, which becomes the saved one.
    if (!pc_.cpu.memory.restore_field_ranges(field)) {
      std::fclose(in);
      std::filesystem::remove(file, ignored);
      last_sleep_error_ = "el campo de RAM guardado no coincide: arranque normal";
      return false;
    }
    if (h.fb_width && h.fb_height) pc_.set_firmware_framebuffer(h.fb_width, h.fb_height);
    std::array<std::uint8_t,kSleepPage> page{};
    for (std::uint64_t i = 0; i < h.pages; ++i) {
      std::uint64_t tag = 0;
      if (std::fread(&tag, sizeof tag, 1, in) != 1) { std::fclose(in); throw std::runtime_error("Estado guardado incompleto."); }
      const auto index = tag & ~kSleepFill;
      if (tag & kSleepFill) {
        std::uint8_t value = 0;
        if (std::fread(&value, 1, 1, in) != 1) { std::fclose(in); throw std::runtime_error("Estado guardado incompleto."); }
        page.fill(value);
      } else if (std::fread(page.data(), 1, page.size(), in) != page.size()) {
        std::fclose(in);
        throw std::runtime_error("Estado guardado incompleto.");
      }
      if (tag & kSleepFill) {
        pc_.cpu.memory.write_block(index * kSleepPage, page.data(), page.size());
      } else {
        // Dense, as the guest's own stores leave a page: a whole-page write would
        // become a compact recipe, and code and data read from those far slower.
        pc_.cpu.memory.write_block(index * kSleepPage, page.data(), page.size() - 1);
        pc_.cpu.memory.write_block(index * kSleepPage + page.size() - 1, page.data() + page.size() - 1, 1);
      }
    }
    std::fclose(in);
    uefi_firmware_->resume_runtime();
    // The waking kernel gets the same clock and devices as one that left boot services.
    platform_handoff();
    pc_.cpu.reset(std::uint16_t(h.wake_vector >> 4), h.wake_vector & 0xfU);
    // A20 stays enabled across S3 on the chipset; reset() alone would mask bit 20.
    pc_.cpu.a20_enabled = true;
    pc_.cpu.halted = false;
    pc_.cpu.memory.invalidate_page_tables();
    board_->mark_woken();
    // Consumed: the disk changes from here on, so this RAM must never come back.
    std::filesystem::remove(file, ignored);
    ++sleep_resumes_;
    return true;
  }
  const std::string& last_sleep_error() const noexcept { return last_sleep_error_; }

  // Diagnostics: no Éter ARM64 blocks on any processor (see where a fault comes from).
  void disable_ether_blocks(){
    if(guest_step_started_)throw std::invalid_argument("Éter se apaga antes del primer turno.");
    board_->set_ether_blocks(false);
  }
  // Command line for the image the firmware starts (UEFI LoadOptions); a
  // Linux EFI stub appends it to its built-in one, e.g. video=efifb:1280x720.
  // Diagnosis only (PROBE_ORACLE): the boot processor itself.
  cosmic_pc::Cpu& diagnostic_boot_cpu() noexcept { return pc_.cpu; }
  void set_boot_options(const std::string& options){
    if(guest_step_started_)throw std::invalid_argument("Las opciones de arranque van antes del primer turno.");
    if(!uefi_firmware_)throw std::invalid_argument("Esta sesión no arranca por UEFI.");
    std::u16string wide(options.begin(),options.end());
    if(!uefi_firmware_->set_load_options(wide))throw std::invalid_argument("Opciones de arranque demasiado largas.");
  }
  // A virtio-net card (PCI 00:07) on a user-mode NAT: the guest is 10.0.2.15,
  // the host 10.0.2.2 and the DNS 10.0.2.3. Sockets are the app's own.
  void enable_laplace_stream(){
    if (guest_step_started_) throw std::logic_error("Laplace debe configurarse antes de arrancar");
    board_->enable_laplace_stream();
  }
  void enable_network(UserNet::Options options = {}){
    if(guest_step_started_)throw std::invalid_argument("Activa la red antes del primer turno del invitado.");
    board_->enable_network(std::make_unique<UserNet>(std::move(options)));
  }
  // Free page reporting: Linux hands back the blocks it no longer uses and the
  // QRAM returns them to its field. Same rule as the network: before the guest runs.
  void set_ram_lanes(bool enabled) noexcept { board_->set_ram_lanes(enabled); }
  void enable_free_page_reporting(){
    if(guest_step_started_)throw std::invalid_argument("Activa el informe de páginas libres antes del primer turno del invitado.");
    board_->enable_free_page_reporting();
  }
  const VirtioBalloon* attached_balloon() const { return board_->attached_balloon(); }
  // Columns and rows of the host terminal, pushed to the guest (UDP 10.0.2.2:5).
  void set_terminal_size(unsigned columns, unsigned rows){ board_->set_terminal_size(columns, rows); }
  // A virtio-snd card (PCI 00:08) with one output stream; its sound lands in
  // `ring`, which the host player empties.
  void enable_sound(std::shared_ptr<AudioRing> ring){
    if(guest_step_started_)throw std::invalid_argument("Activa el sonido antes del primer turno del invitado.");
    board_->enable_sound(std::move(ring));
  }
  KdSerial& kd_serial(){
    auto* serial=board_->kd_serial();
    if(!serial)throw std::invalid_argument("COM1 KD no está activo.");
    return *serial;
  }
  // The existing JNI session mutex excludes all run(), DMA and RAM maintenance.
  // Captured bytes are independent of the guest after this call returns.
  std::vector<std::uint8_t> kernel_minidump(unsigned selected_cpu) const {
    std::vector<std::uint8_t> result;
    board_->inspect_started_processors_with_id([&](const auto& cpu, unsigned id) {
      if (id != selected_cpu) return false;
      result = kd_minidump::capture(cpu, id, pc_.cpu.topology().logical_processors(), session_steps());
      return true;
    });
    if (result.empty()) throw std::invalid_argument("La vCPU elegida aún no ha arrancado.");
    return result;
  }

  std::string kernel_snapshot() const {
    std::ostringstream out;
    out<<"{\"schema\":\"reverse-windows-kd-snapshot-v1\",\"scope\":\"started-vcpu-registers-and-selected-pages\",\"session_steps\":"<<session_steps();
    write_windows_boot_stage(out);
    out<<",\"kd\":";
    if(const auto* serial=board_->kd_serial())serial->write_json(out);else out<<"null";
    out<<",\"nt\":";
    const auto identity=windows_bugcheck_capture(true);
    bool captured=false;
    if(identity.identity_verified && identity.quiescent &&
        identity.bugcheck_va==identity.kernel_base+kBugcheck2965Profile.bugcheck_rva) {
      board_->inspect_started_processors_with_id([&](const auto& cpu,unsigned id) {
        if(id!=identity.processor_id) return false;
        const DiagnosticGuestMemory memory(cpu);
        kd_nt::write_verified(out,memory,identity.kernel_base,pc_.cpu.topology().logical_processors());
        captured=true;
        return true;
      });
    }
    if(!captured) {
      out<<"{\"status\":\"profile_unavailable\",\"reason\":";
      bugcheck_detail::quoted(out,identity.error);
      out<<'}';
    }
    out<<",\"processors\":[";
    bool first=true;
    board_->inspect_started_processors_with_id([&](const auto& cpu,unsigned id){
      if(!first)out<<',';first=false;
      kd_snapshot::cpu(out,cpu,id,captured ? identity.kernel_base : 0);
      return false;
    });
    out<<"]}";return out.str();
  }

  std::string diagnostic(bool detailed = true, bool trace_devices = false) const {
    std::ostringstream out;
    write_diagnostic(out, detailed, trace_devices);
    return out.str();
  }

  // Called at a worker boundary while the existing JNI session mutex is held.
  // Capture copies bounded scalar/report data, not PcMachine or state().pages.
  // The immutable result is serialized without the machine lock on a separate
  // executor, even if the original session has since been closed.
  DiagnosticSnapshot capture_diagnostic_snapshot(bool detailed = true) const {
    DiagnosticCaptureStream out;
    write_diagnostic(out, detailed, false);
    return out.take();
  }

  void write_diagnostic(std::ostream& out, bool detailed = true, bool trace_devices = false) const {
    const auto platform = board_->evidence();
    const auto interrupts = board_->interrupt_state();
    const auto* secondary_fault = board_->faulted_cpu();
    auto status = platform.powered_off ? "powered_off" : secondary_fault ? "fault" : pc_.status();
    if (ram_wait_headroom_ && board_->has_memory_budget_fault()) status = "waiting_ram";
    if (status == "halted" && board_->secondary_can_run()) status = "running";
    const auto* ata = board_->attached_ata();
    const auto counts = ata ? ata->counters() : AtaC07::Counters{};
    const auto system_io = disk_io_evidence(0);
    const auto ata_hz = board_->ata_clock_hz();
    out << "{\"schema\":\"reverse-windows-android-session-v1\",\"source\":\""
        << source_name() << "\",\"status\":\"" << status << "\",\"iso_bytes\":"
        << (iso_ ? iso_->size() : 0)
        << ",\"iso_file_bytes\":" << (iso_ ? iso_->file_size() : 0)
        << ",\"iso_container\":\"" << (iso_ ? iso_->container() : "") << '"'
        << ",\"iso_file_pread_calls\":" << (iso_ ? iso_->file_pread_calls() : 0)
        << ",\"iso_read_us\":" << (iso_ ? iso_->read_us() : 0)
        << ",\"iso_ether_extents\":" << (iso_ ? iso_->ether_extents() : 0);
    if (uefi_firmware_) {
      const auto& firmware = uefi_firmware_->evidence();
      out << ",\"uefi_boot\":{\"mode\":\"native-x64\",\"legacy_bios\":false"
          << ",\"secure_boot\":" << (uefi_firmware_->secure_boot_enabled() ? "true" : "false")
          << ",\"source\":\"" << source_name() << "\",\"file_bytes\":" << firmware.file_bytes
          << ",\"loader_image_bytes\":" << firmware.loader_bytes
          << ",\"block_reads\":" << firmware.block_reads << ",\"block_bytes\":" << firmware.block_bytes
          << ",\"qssd_block_reads\":" << firmware.target_reads << ",\"qssd_block_bytes\":" << firmware.target_bytes
          << ",\"qssd_block_writes\":" << firmware.target_writes
          << ",\"qssd_esp_partition\":" << firmware.esp_partition
          << ",\"qssd_esp_lba\":" << firmware.esp_lba
          << ",\"qssd_esp_sectors\":" << firmware.esp_sectors
          << ",\"qssd_esp_filesystem\":" << (firmware.esp_filesystem ? "true" : "false")
          << ",\"gop_available\":" << (uefi_firmware_->graphics().available() ? "true" : "false")
          << ",\"gop_active\":" << (uefi_firmware_->graphics().active() ? "true" : "false")
          << ",\"gop_blits\":" << uefi_firmware_->graphics().blits()
          << ",\"keyboard_resets\":" << firmware.keyboard_resets
          << ",\"keyboard_reads\":" << firmware.keyboard_reads
          << ",\"runtime_descriptors\":" << firmware.runtime_descriptors
          << ",\"runtime_virtual\":" << (firmware.runtime_virtual ? "true" : "false")
          << ",\"efi_calls\":" << firmware.calls
          << ",\"efi_unsupported_calls\":" << firmware.unsupported
          << ",\"not_found_by_service\":{\"get_variable\":" << firmware.not_found.get_variable
          << ",\"set_variable\":" << firmware.not_found.set_variable
          << ",\"locate_handle\":" << firmware.not_found.locate_handle
          << ",\"locate_handle_buffer\":" << firmware.not_found.locate_handle_buffer
          << ",\"locate_protocol\":" << firmware.not_found.locate_protocol << '}'
          << ",\"last_unsupported_efi_call\":" << firmware.last_unsupported
          << ",\"last_efi_call\":" << firmware.last_call << ",\"last_efi_status\":" << firmware.last_status
          << ",\"loader_returned\":" << (firmware.returned ? "true" : "false")
          << ",\"loader_return_status\":" << firmware.boot_return_status
          << ",\"exited_boot_services\":" << (firmware.exited ? "true" : "false") << '}';
    }
    if (const auto* crb = board_->attached_tpm_crb()) {
      const auto evidence = crb->evidence();
      out << ",\"tpm2\":{\"transport\":\"crb-locality-0\",\"software\":true,\"commands\":"
          << evidence.commands << ",\"transport_errors\":" << evidence.transport_errors
          << ",\"last_command\":" << evidence.last_command << ",\"last_response\":" << evidence.last_response
          << ",\"efi_event_log_address\":" << uefi_firmware_->tpm_event_log_address() << '}';
    }
    if (const auto* nvme = board_->attached_installer_nvme()) {
      const auto stats = nvme->evidence();
      const auto& firmware = uefi_firmware_->evidence();
      out << ",\"installer_media\":{\"firmware\":\"uefi\",\"transport\":\"nvme\",\"read_only\":true"
          << ",\"legacy_bios\":" << (pc_.firmware_active() ? "false" : "true")
          << ",\"namespace_bytes\":" << installer_media_->bytes()
          << ",\"iso_partition_lba\":" << installer_media_->iso_lba()
          << ",\"source_filesystem\":\"" << installer_media_->files().format()
          << "\",\"guest_filesystem\":\"exfat\""
          << ",\"source_reads\":" << installer_media_->source_reads()
          << ",\"nvme_reads\":" << stats.reads << ",\"nvme_bytes\":" << stats.bytes
          << ",\"nvme_errors\":" << stats.errors << ",\"efi_calls\":" << firmware.calls
          << ",\"efi_file_bytes\":" << firmware.file_bytes << ",\"efi_unsupported_calls\":" << firmware.unsupported
          << ",\"last_unsupported_efi_call\":" << firmware.last_unsupported
          << ",\"efi_exited_boot_services\":" << (firmware.exited ? "true" : "false");
      write_nvme_io(out,*nvme,stats);
      out << '}';
    }
    write_usb3_media(out,detailed || trace_devices);
    out << ",\"ether_execution\":{\"target_virtual_cycles_per_second\":" << kEngineTargetHz
        << ",\"continuous_dispatch\":" << (kQramPackedBuild ? "true" : "false")
        << ",\"last_requested_steps\":" << engine_requested_ << ",\"last_retired_steps\":" << engine_retired_
        << ",\"last_active_ns\":" << engine_elapsed_ns_
        << ",\"windows\":" << engine_windows_
        << ",\"mean_retired_steps\":" << (engine_windows_ ? engine_total_retired_ / engine_windows_ : 0)
        << ",\"peak_retired_steps\":" << engine_peak_retired_ << ",\"last_routes\":";
    if (engine_window_routes_) {
      const auto& routes = *engine_window_routes_;
      out << "{\"arm64_steps\":" << routes.arm64_steps
          << ",\"interpreter_decoded_steps\":" << routes.interpreter_decoded_steps
          << ",\"interpreter_projected_steps\":" << routes.interpreter_projected_steps
          << ",\"rep_elements\":" << routes.rep_elements << ",\"rep_bytes\":" << routes.rep_bytes << '}';
    } else out << "null";
    out << "},\"input\":";
    if (uefi_firmware_) out << (uefi_firmware_->has_console_input() ? "\"uefi-simple-text-input\"" : "\"ps2-irq1\"");
    else out << "\"bios-int16+ps2-irq1\"";
    out << ",\"disk\":";
    if (disk_) {
      const auto stats = disk_->stats();
      const auto io = disk_->io_stats();
      const auto recovery = disk_->recovery_stats();
      out << "{\"logical_bytes\":" << stats.logical_bytes
          << ",\"transport\":" << cosmic_pc::PcMachine::quote(system_io.transport)
          << ",\"read_sectors\":" << system_io.read_sectors << ",\"write_sectors\":" << system_io.write_sectors
          << ",\"flushes\":" << system_io.flushes
          << ",\"physical_bytes\":" << stats.physical_bytes
          << ",\"commits\":" << stats.commits << ",\"initial_commits\":" << initial_disk_commits_
          << ",\"generation\":" << disk_->generation()
          << ",\"storage_reads\":" << io.read_calls
          << ",\"storage_read_bytes\":" << io.read_bytes
          << ",\"storage_writes\":" << io.write_calls
          << ",\"storage_write_bytes\":" << io.write_bytes
          << ",\"storage_syncs\":" << io.sync_calls
          << ",\"storage_replayed_records\":" << recovery.replayed_records
          << ",\"clock_hz\":" << disk_->clock_hz()
          << ",\"clock_cycles\":" << board_->device_clock_cycles(disk_->clock_hz())
          << ",\"journal_encoding\":{\"zero\":" << stats.zero_blocks
          << ",\"pattern\":" << stats.pattern_blocks << ",\"reference\":" << stats.deduplicated_blocks
          << ",\"raw\":" << stats.raw_blocks << "},\"seeded_storage\":";
      write_qssd_seeded_storage(out, disk_->write_seed(), stats.seeds);
      const auto flow = disk_->flow_stats();
      out << ",\"mundo_x\":{\"version\":" << static_cast<unsigned>(disk_->format())
          << ",\"delta_records\":" << stats.deltas.records
          << ",\"delta_payload_bytes\":" << stats.deltas.payload_bytes
          << ",\"saved_bytes\":" << stats.deltas.saved_bytes()
          << ",\"prepared_bytes\":" << flow.prepared_bytes
          << ",\"preparations\":" << flow.preparations
          << ",\"peak_preparing\":" << flow.peak_preparing
          << ",\"wait_ns\":" << flow.wait_ns
          << ",\"prepare_ns\":" << flow.prepare_ns
          << ",\"parallel_verified_bytes\":" << flow.parallel_verified_bytes
          << ",\"group_index_nodes_saved\":" << disk_->group_index_nodes_saved()
          << ",\"mixed_rule_bytes\":" << flow.mixed_rule_bytes << '}';
      out << ",\"seed_hints\":";
      write_qssd_seed_hints(out, disk_->seed_hint_stats());
      out << '}';
    } else {
      out << "null";
    }
    if (const auto* ahci = board_->attached_qssd_ahci()) {
      const auto state = ahci->evidence();
      out << ",\"qssd_ahci\":{\"attached\":true,\"port_map\":" << state.port_map
          << ",\"interrupt_status\":" << state.interrupt_status
          << ",\"pci_command\":" << state.pci_command << ",\"abar\":" << state.abar
          << ",\"ghc\":" << state.ghc << ",\"commands\":" << state.commands
          << ",\"identifies\":" << state.identifies << ",\"errors\":" << state.errors
          << ",\"interrupts\":" << state.interrupts << ",\"hba_resets\":" << state.hba_resets
          << ",\"pci_config_reads\":" << state.pci_config_reads
          << ",\"pci_config_writes\":" << state.pci_config_writes
          << ",\"bar_probes\":" << state.bar_probes
          << ",\"mmio_reads\":" << state.mmio_reads << ",\"mmio_writes\":" << state.mmio_writes
          << ",\"ports\":[";
      for (unsigned i = 0; i < state.port_command.size() && (state.port_map & (1U << i)); ++i) {
        if (i) out << ',';
        out << "{\"command\":" << state.port_command[i] << ",\"status\":" << state.port_status[i]
            << ",\"task_file\":" << state.task_file[i] << ",\"command_issue\":" << state.command_issue[i]
            << ",\"read_sectors\":" << state.read_sectors[i] << ",\"write_sectors\":" << state.written_sectors[i]
            << ",\"flushes\":" << state.flushes[i] << '}';
      }
      out << "],\"seed_dma\":";
      write_seed_dma(out,state.seed_hints);
      out << '}';
    }
    if (const auto* nvme = board_->attached_qssd_nvme()) {
      const auto state = nvme->evidence();
      out << ",\"qssd_nvme\":{\"attached\":true,\"ready\":" << (state.ready ? "true" : "false")
          << ",\"namespaces\":" << (data_disk_ ? 2 : 1)
          << ",\"commands\":" << state.commands << ",\"errors\":" << state.errors
          << ",\"pci_config_reads\":" << state.pci_config_reads << ",\"pci_config_writes\":" << state.pci_config_writes
          << ",\"pci_id_reads\":" << state.pci_id_reads << ",\"bar_probes\":" << state.bar_probes
          << ",\"pci_command\":" << state.pci_command << ",\"bar0\":" << state.bar0
          << ",\"mmio_reads\":" << state.mmio_reads << ",\"mmio_writes\":" << state.mmio_writes
          << ",\"status_reads\":" << state.status_reads << ",\"doorbell_writes\":" << state.doorbell_writes
          << ",\"cc\":" << state.cc << ",\"csts\":" << state.csts << ",\"aqa\":" << state.aqa
          << ",\"asq\":" << state.asq << ",\"acq\":" << state.acq
          << ",\"enable_attempts\":" << state.enable_attempts
          << ",\"enable_rejections\":" << state.enable_rejections
          << ",\"admin_received\":" << state.admin_received << ",\"io_received\":" << state.io_received
          << ",\"async_request_pending\":" << (state.async_request_pending ? "true" : "false")
          << ",\"last_fault\":" << cosmic_pc::PcMachine::quote(state.last_fault) << ',';
      write_nvme_windows_polling(out,state);
      write_nvme_io(out,*nvme,state);
      out << ",\"seed_dma\":";
      write_seed_dma(out,state.seed_hints);
      out << '}';
    }
    if (data_disk_) {
      const auto stats = data_disk_->stats();
      const auto activity = disk_io_evidence(1);
      out << ",\"data_disk\":{\"logical_bytes\":" << stats.logical_bytes
          << ",\"transport\":" << cosmic_pc::PcMachine::quote(activity.transport)
          << ",\"physical_bytes\":" << stats.physical_bytes << ",\"commits\":" << stats.commits
          << ",\"clock_hz\":" << data_disk_->clock_hz()
          << ",\"clock_cycles\":" << board_->device_clock_cycles(data_disk_->clock_hz())
          << ",\"read_sectors\":" << activity.read_sectors
          << ",\"write_sectors\":" << activity.write_sectors << ",\"flushes\":" << activity.flushes
          << ",\"qssd_parallel_io\":";
      write_qssd_parallel_io(out,data_disk_->parallel_io_stats());
      out << ",\"seeded_storage\":";
      write_qssd_seeded_storage(out, data_disk_->write_seed(), stats.seeds);
      out << ",\"seed_hints\":";
      write_qssd_seed_hints(out, data_disk_->seed_hint_stats());
      out << '}';
    }
    out << ",\"storage_io\":";
    write_storage_profile(out, pc_, bios_disk_.get(), ata, disk_.get(), !uefi_firmware_);
    const auto topology = pc_.cpu.topology();
    const auto execution = board_->cpu_execution_totals();
    const auto startup = board_->startup_ipis();
    const auto infinite_core = board_->infinite_core_smp_stats();
    const auto& threaded = board_->threaded_smp_stats();
    const auto& resident_ram = board_->parallel_resident_ram_stats();
    out << ",\"cpu_topology\":{\"sockets\":1,\"cores\":" << topology.cores
        << ",\"threads_per_core\":" << topology.threads_per_core
        << ",\"logical_processors\":" << topology.logical_processors()
        << ",\"started\":" << board_->processors_started()
        << ",\"host_workers\":" << board_->worker_count()
        << ",\"mmio_start\":" << pc_.cpu.mmio_range_claim_floor
        << ",\"mmio_end_exclusive\":" << pc_.cpu.mmio_range_claim_ceiling
        << ",\"host_workers_capacity\":" << std::min(worker_capacity_, board_->host_workers_capacity())
        << ",\"threaded_execution\":" << (board_->threaded_smp_enabled() ? "true" : "false")
        << ",\"host_workers_last_dispatch\":" << threaded.last_workers
        << ",\"host_workers_peak_dispatch\":" << threaded.peak_workers
        << ",\"threaded_dispatches\":" << threaded.dispatches
        << ",\"threaded_guest_steps\":" << threaded.guest_steps
        << ",\"multi_worker_dispatches\":" << threaded.multi_worker_dispatches
        << ",\"multi_worker_guest_steps\":" << threaded.multi_worker_guest_steps
        << ",\"laplace_joint_attempts\":" << threaded.joint_attempts
        << ",\"laplace_joint_waves\":" << threaded.joint_waves
        << ",\"laplace_joint_mixed\":" << threaded.joint_mixed
        << ",\"laplace_joint_steps\":" << threaded.joint_steps
        << ",\"laplace_joint_projected\":" << threaded.joint_projected
        << ",\"laplace_joint_squares\":" << threaded.joint_squares
        << ",\"laplace_joint_reference_squares\":" << threaded.joint_reference_squares
        << ",\"laplace_joint_levels\":" << threaded.joint_levels
        << ",\"laplace_joint_mask\":" << threaded.joint_mask
        << ",\"laplace_joint_peak\":" << threaded.joint_peak
        << ",\"laplace_joint_full16\":" << threaded.joint_full
        << ",\"laplace_joint_last_mask\":" << threaded.joint_last_mask
        << ",\"laplace_joint_detached\":" << threaded.joint_detached
        << ",\"laplace_joint_common_attempts\":" << threaded.joint_common_attempts
        << ",\"laplace_joint_frontier_attempts\":" << threaded.joint_frontier_attempts
        << ",\"laplace_joint_frontier_full16\":" << threaded.joint_frontier_full
        << ",\"laplace_joint_decoded_steps\":" << threaded.joint_decoded_steps
        << ",\"laplace_joint_fill_steps\":" << threaded.joint_fill_steps
        << ",\"laplace_joint_stream_steps\":" << threaded.joint_stream_steps
        << ",\"laplace_joint_split_lanes\":" << threaded.joint_split_lanes
        << ",\"laplace_joint_single_lanes\":" << threaded.joint_single_lanes
        << ",\"laplace_joint_fill_bytes\":" << threaded.joint_fill_bytes;
    const auto stops = [&](const auto& bins) {
      constexpr const char* names[]={"accepted","state","layout","code","different_bytes","decode",
          "memory","branch","observer","deduction","plan","rounds_or_cost","deadline","alias","width"};
      static_assert(std::size(names)==unsigned(cosmic_pc::Cpu::JointStop::Count));
      out << '{';
      for(unsigned i=0;i<std::size(names);++i)
        out << (i?",\"":"\"") << names[i] << "\":" << bins[i];
      out << '}';
    };
    out << ",\"laplace_joint_common\":"; stops(threaded.joint_common);
    out << ",\"laplace_joint_frontier\":"; stops(threaded.joint_frontier);
    out << ",\"laplace_joint_common_rejected_first_byte\":{";
    bool any_joint_byte=false;
    for(unsigned i=0;i<threaded.joint_common_bytes.size();++i) {
      if (!threaded.joint_common_bytes[i]) continue;
      out << (any_joint_byte?",\"":"\"") << i << "\":" << threaded.joint_common_bytes[i];
      any_joint_byte=true;
    }
    out << '}'
        << ",\"worker_private_steps\":" << threaded.worker_private_steps
        << ",\"ram_lanes\":{\"enabled\":" << (board_->ram_lanes() ? "true" : "false")
        << ",\"runs\":" << board_->ram_lane_stats().runs
        << ",\"steps\":" << board_->ram_lane_stats().steps
        << ",\"escalations\":" << board_->ram_lane_stats().escalations
        << ",\"bus_forms\":" << board_->ram_lane_stats().bus_forms
        << ",\"bus_requests\":" << board_->ram_lane_stats().bus_requests
        << ",\"state_stops\":" << board_->ram_lane_stats().state_stops
        << ",\"refusals\":" << board_->ram_lane_stats().refusals
        << ",\"bus_lane_waits\":" << board_->ram_lane_stats().bus_lane_waits
        << ",\"promotions\":" << board_->ram_lane_stats().promotions
        << ",\"batch_handoffs\":" << board_->ram_lane_stats().batch_handoffs
        << ",\"entry_waits\":" << board_->ram_lane_stats().entry_waits
        << ",\"rep_batches\":" << board_->ram_lane_stats().rep_batches
        << ",\"rep_elements\":" << board_->ram_lane_stats().rep_elements << "}"
        << ",\"laplace_dispatch\":" << laplace_dispatch_json(board_->laplace_dispatch_totals())
        << ",\"boot_wim_indexed\":" << (wim_media_ ? wim_media_->indexed() : 0)
        << ",\"laplace_codec\":" << laplace_codec_json(board_->laplace_codec_totals())
        << ",\"unimplemented_as_ud\":" << board_->unimplemented_ud_json()
        << ",\"rep_refusals\":" << board_->rep_refusals_json()
        << ",\"laplace_private_steps\":" << board_->private_law_total()
        << ",\"laplace_private_conflicts\":" << board_->private_law_total(true)
        << ",\"bus_backoffs\":" << threaded.bus_backoffs
        << ",\"bus_backoff_rounds\":" << threaded.bus_backoff_rounds
        << ",\"coordinator_shared_bus_rounds\":" << threaded.coordinator_shared_bus_rounds
        << ",\"pause_yields\":" << threaded.pause_yields
        << ",\"phase_x86_steps\":" << execution.guest_steps
        << ",\"phase_ether_arm64_steps\":" << execution.ether_steps
        << ",\"phase_projected_steps\":" << execution.projected_steps
        << ",\"vcpus_with_projected_steps\":" << execution.processors_with_projected_steps
        << ",\"off_bus_ram_blocks\":" << execution.ram_views.blocks
        << ",\"off_bus_ram_steps\":" << execution.ram_views.steps
        << ",\"ram_view_conflicts\":" << execution.ram_views.conflicts
        << ",\"sampled_bus_grants\":" << execution.bus_samples
        << ",\"sampled_bus_contentions\":" << execution.bus_contended
        << ",\"sampled_bus_wait_ns\":" << execution.bus_wait_ns
        << ",\"parallel_register_batches\":" << board_->parallel_register_batches()
        << ",\"parallel_register_steps\":" << board_->parallel_register_steps()
        << ",\"parallel_register_continuations\":" << board_->parallel_register_continuations()
        << ",\"parallel_mixed_register_steps\":" << board_->parallel_mixed_register_steps()
        << ",\"parallel_ram_batches\":" << board_->parallel_ram_batches()
        << ",\"parallel_ram_steps\":" << board_->parallel_ram_steps()
        << ",\"parallel_resident_ram\":{\"attempts\":" << resident_ram.attempts
        << ",\"fewer_than_two_ready\":" << resident_ram.fewer_than_two_ready
        << ",\"pending_events\":" << resident_ram.pending_events
        << ",\"short_windows\":" << resident_ram.short_windows
        << ",\"insufficient_cached_readers\":" << resident_ram.insufficient_cached_readers
        << ",\"no_cached_candidate\":" << resident_ram.no_cached_candidate
        << ",\"one_cached_candidate\":" << resident_ram.one_cached_candidate
        << ",\"register_only_candidates\":" << resident_ram.register_only_candidates
        << ",\"prepare_rejections\":" << resident_ram.prepare_rejections
        << ",\"data_rejections\":" << resident_ram.data_rejections
        << ",\"retirement_rejections\":" << resident_ram.retirement_rejections
        << ",\"unavailable_workers\":" << resident_ram.unavailable_workers
        << ",\"batches\":" << resident_ram.batches << ",\"steps\":" << resident_ram.steps
        << ",\"reads\":" << resident_ram.reads << '}'
        << ",\"parallel_mixed_batches\":" << board_->parallel_mixed_batches()
        << ",\"longest_parallel_register_slice\":" << board_->longest_parallel_register_slice()
        << ",\"startup_ipis\":{\"init_icr_writes\":" << startup.init_icr_writes
        << ",\"sipi_icr_writes\":" << startup.sipi_icr_writes
        << ",\"init_targets_queued\":" << startup.init_targets_queued
        << ",\"sipi_targets_queued\":" << startup.sipi_targets_queued
        << ",\"sipi_targets_applied\":" << startup.sipi_targets_applied
        << ",\"sipi_selected_mask\":" << startup.sipi_selected_mask
        << ",\"sipi_queued_mask\":" << startup.sipi_queued_mask
        << ",\"sipi_applied_mask\":" << startup.sipi_applied_mask
        << ",\"init_selected_mask\":" << startup.init_selected_mask
        << ",\"init_queued_mask\":" << startup.init_queued_mask
        << ",\"init_applied_mask\":" << startup.init_applied_mask << '}';
    if (detailed) {
      out << ",\"startup_by_logical_processor\":[";
      for (unsigned id = 0; id < topology.logical_processors(); ++id) {
        const auto& ap = board_->startup_trace(id);
        out << (id ? "," : "") << "{\"id\":" << id
            << ",\"init_queued\":" << ap.init_queued
            << ",\"init_applied\":" << ap.init_applied
            << ",\"sipi_selected\":" << ap.sipi_selected
            << ",\"sipi_queued\":" << ap.sipi_queued
            << ",\"sipi_applied\":" << ap.sipi_applied
            << ",\"last_sipi_vector\":" << ap.last_sipi_vector
            << ",\"epoch_steps\":" << board_->processor_epoch_steps(id) << '}';
      }
      out << ']';
    }
    if (infinite_core.connected_mask) {
      out << ",\"infinite_core_smp\":{\"engine\":\"InfiniteCore\""
          << ",\"connected_mask\":" << infinite_core.connected_mask
          << ",\"pending_mask\":" << infinite_core.pending_mask
          << ",\"ready_mask\":" << infinite_core.ready_mask
          << ",\"superposition_verified_mask\":" << infinite_core.superposition_verified_mask
          << ",\"dispatched_mask\":" << infinite_core.dispatched_mask
          << ",\"init_links\":" << infinite_core.init_links
          << ",\"sipi_links_loaded\":" << infinite_core.sipi_links_loaded
          << ",\"sipi_transfers\":" << infinite_core.sipi_transfers
          << ",\"core_revision\":" << infinite_core.core_revision
          << ",\"bsp_boot_links\":" << infinite_core.bsp_boot_links
          << ",\"authority\":\"full-topology\"";
      if (detailed) {
        out << ",\"worker_lane_masks_by_logical_processor\":[";
        for (unsigned id = 0; id < topology.logical_processors(); ++id)
          out << (id ? "," : "") << board_->infinite_core_worker_lanes(id);
        out << ']';
      }
      out << '}';
    }
    if (detailed) {
      const auto write_processor_states = [&](bool online_state) {
        for (unsigned id = 0; id < topology.logical_processors(); ++id) {
          const std::string_view state = board_->processor_state(id);
          out << (id ? "," : "") << '"' << (online_state && state == "halted" ? "running" : state) << '"';
        }
        out << ']';
      };
      // A started CPU remains online while its x86 executor sleeps in HLT.
      // Expose both states in an InfiniteCore session (including all vCPU).
      out << ",\"states_by_logical_processor\":[";
      write_processor_states(board_->threaded_smp_enabled() &&
                             topology.logical_processors() > board_->host_workers_capacity());
      if (infinite_core.connected_mask) {
        out << ",\"execution_states_by_logical_processor\":[";
        write_processor_states(false);
      }
      out << ",\"bus_by_logical_processor\":[";
      for (unsigned id = 0; id < topology.logical_processors(); ++id) {
        const auto& wait = board_->processor_bus_wait(id);
        const auto views = board_->processor_ram_views(id);
        out << (id ? "," : "") << "{\"grants\":" << wait.grants << ",\"samples\":" << wait.samples
            << ",\"contended\":" << wait.contended << ",\"wait_ns\":" << wait.wait_ns
            << ",\"max_ns\":" << wait.max_ns << ",\"off_bus_ram_steps\":" << views.steps
            << ",\"parallel_resident_ram_reads\":" << resident_ram.reads_by_processor[id]
            << ",\"ram_view_conflicts\":" << views.conflicts << '}';
      }
      out << "],\"steps_by_logical_processor\":[";
      for (unsigned id = 0; id < topology.logical_processors(); ++id)
        out << (id ? "," : "") << board_->processor_steps(id);
      out << "],\"ether_arm64_steps_by_logical_processor\":[";
      for (unsigned id = 0; id < topology.logical_processors(); ++id)
        out << (id ? "," : "") << board_->processor_ether_arm64_steps(id);
      out << "],\"state_vector_steps_by_logical_processor\":[";
      for (unsigned id = 0; id < topology.logical_processors(); ++id)
        out << (id ? "," : "") << board_->processor_state_vector_steps(id);
      out << "],\"state_vector_interpreter_steps_by_logical_processor\":[";
      for (unsigned id = 0; id < topology.logical_processors(); ++id)
        out << (id ? "," : "") << board_->processor_state_vector_interpreter_steps(id);
      out << ']';
    }
    out << ",\"guest_tsc_hz\":" << board_->guest_tsc_hz() << '}';
    if (trace_devices && uefi_firmware_ && uefi_firmware_->evidence().exited) {
      out << ",\"processor_boot_samples\":[";
      for (unsigned id = 0; id < topology.logical_processors(); ++id) {
        if (id) out << ',';
        board_->write_processor_boot_state(out,id);
      }
      out << ']';
    }
    if (const auto workers = board_->ether_x86_session_workers()) {
      out << ",\"ether_x86_sessions\":{\"host_workers\":" << workers << ",\"by_vcpu\":[";
      for (unsigned id = 0; id < topology.logical_processors(); ++id) {
        const auto stats = board_->ether_x86_session_stats(id);
        out << (id ? "," : "") << "{\"id\":" << id
            << ",\"submitted\":" << stats.submitted << ",\"completed\":" << stats.completed
            << ",\"in_flight\":" << stats.in_flight << ",\"peak_in_flight\":" << stats.peak_in_flight << '}';
      }
      out << "]}";
    }
    const auto* faulted_cpu = secondary_fault ? secondary_fault : &pc_.cpu;
    if (faulted_cpu->fault) {
      out << ",\"cpu_fault\":{\"apic_id\":" << faulted_cpu->apic_id() << ",\"message\":"
          << cosmic_pc::PcMachine::quote(faulted_cpu->fault->describe());
      if (faulted_cpu->fault->idt_attempt_count) {
        out << ",\"idt_attempts\":";
        cosmic_pc::PcMachine::write_idt_attempts(out, *faulted_cpu->fault);
      }
      if (detailed && faulted_cpu->fault->interrupt_origin) {
        out << ",\"interrupt_origin\":";
        cosmic_pc::PcMachine::write_interrupt_origin(out, *faulted_cpu->fault->interrupt_origin);
      }
      out << '}';
    }
    out << ",\"ram_profile\":";
    write_ram_profile(out, pc_, spill_, &pressure_);
    if constexpr (kQramPackedBuild) {
      out << ",\"guest_supervisor\":";
      board_->write_guest_supervisor(out);
    }
    if (quantum_ram_probe_) {
      out << ",\"quantum_ram_probe\":";
      quantum_ram_probe_->write_json(out);
      out << ",\"quantum_ram_probe_scope\":\"isolated-guest-probe\"";
    }
    if (ram_transport_probe_) {
      out << ",\"ram_transport_probe\":";
      ram_transport_probe_->write_json(out);
    }
    const auto gate_work = pc_.quantum_session->gate_work_stats();
    const auto& boot_work = pc_.boot_acceleration();
    const auto& checksum = pc_.cpu.pe_checksum_stats();
    const auto& sha256 = pc_.cpu.sha256_loop_stats();
    const auto secondary_crypto = board_->secondary_crypto_work();
    const auto mulx_batches = pc_.cpu.mulx_adx_chain_batches();
    const auto mulx_steps = mulx_batches * cosmic_pc::Cpu::kMulxAdxChainSteps;
    const auto secondary_mulx_steps = secondary_crypto.mulx_adx_batches * cosmic_pc::Cpu::kMulxAdxChainSteps;
    // Ordered projections retire in try_memory_law_batch, outside Éter.
    // Count just the projected prefix, never the canonical final round.
    // Other, closed laws can also retire inside native blocks.
    const auto evolution = board_->evolution_totals();
    const auto ordered_steps = evolution.law.ordered_register_steps + evolution.law.ordered_memory_steps;
    const auto batched_steps = boot_work.rep_elements + boot_work.shift_loop_steps +
        boot_work.zero_loop_steps + boot_work.scan_loop_steps + boot_work.forward_copy_loop_steps +
        boot_work.counter_loop_steps + checksum.steps + sha256.steps + mulx_steps +
        secondary_crypto.pe_checksum_steps + secondary_crypto.sha256.steps + secondary_mulx_steps +
        secondary_crypto.ci_mulsub32.steps + secondary_crypto.ci_mulsub32.piece_steps +
        secondary_crypto.ci_mulsub32.power_steps() +
        boot_work.affine_ram_rotate_steps + boot_work.movntdq_store_steps + board_->secondary_store_steps() +
        board_->secondary_rep_elements() + board_->secondary_scan_steps() + board_->secondary_shift_steps() +
        board_->secondary_zero_steps() + board_->secondary_multiply_steps() +
        execution.state_vector_interpreter_steps + additional_batch_steps();
    const auto laplace = board_->laplace_cycle_totals();
    const auto codec_steps = board_->laplace_codec_totals().takeovers;
    const auto accelerated_steps = execution.ether_steps + batched_steps + laplace.cycles.jumped_steps + codec_steps;
    out << ",\"ether_coverage\":{\"phase_steps\":" << execution.guest_steps
        << ",\"translated_steps\":" << execution.ether_steps
        << ",\"ordered_laplace_steps\":" << ordered_steps
        << ",\"batched_steps\":" << batched_steps
        << ",\"state_vector_interpreter_steps\":" << execution.state_vector_interpreter_steps
        << ",\"interpreter_blocks\":" << execution.interpreter_blocks
        << ",\"interpreter_decoded_steps\":" << execution.interpreter_decoded_steps
        << ",\"interpreter_projected_steps\":" << execution.interpreter_projected_steps
        << ",\"interpreter_largest_decoded_batch_steps\":" << execution.interpreter_largest_decoded_batch_steps
        << ",\"interpreter_decoded_batch_limit_steps\":" << cosmic_pc::Cpu::kMaxDecodedRegisterBatchSteps
        << ",\"interpreter_bitwise_projected_steps\":" << execution.interpreter_bitwise_steps
        << ",\"projected_steps\":" << execution.projected_steps
        << ",\"codec_steps\":" << codec_steps
        << ",\"laplace_jumped_steps\":" << laplace.cycles.jumped_steps
        << ",\"interpreted_steps\":";
    if (accelerated_steps <= execution.guest_steps) out << execution.guest_steps - accelerated_steps;
    else out << "null";
    out << '}';
    write_laplace_ledger(out, laplace, execution.guest_steps, execution.ether_steps, batched_steps);
    board_->write_laplace_transfer_stats(out);
    const auto qx=board_->quantum_x86_totals();
    out << ",\"quantum_x86\":{\"enabled\":" << (board_->quantum_x86_enabled()?"true":"false")
        << ",\"engine\":\"EtherClifford\",\"peak_qubits\":" << qx.peak_qubits
        << ",\"peak_sign_bytes\":" << qx.peak_sign_bytes << ",\"graphs\":" << qx.graphs
        << ",\"joint_graphs\":" << qx.joint_graphs << ",\"simd\":" << qx.simd
        << ",\"rule_windows\":" << qx.qrams << ",\"peak_rule_qubits\":" << qx.peak_rule_qubits
        << ",\"alu_calls\":" << qx.alu_calls
        << ",\"fallbacks\":" << qx.fallbacks << ",\"alu_input_sites\":" << qx.alu_input_sites
        << ",\"alu_z\":" << qx.phase_flips << ",\"loop_batches\":" << qx.loop_batches
        << ",\"projected_steps\":" << qx.loop_steps
        << ",\"salto_batches\":" << qx.salto_batches << ",\"salto_steps\":" << qx.salto_steps
        << ",\"salto_max_degree\":" << qx.salto_max_degree
        << ",\"carry_batches\":" << qx.carry_batches << ",\"carry_steps\":" << qx.carry_steps
        << ",\"carry_data_alu\":" << qx.carry_data
        << ",\"window_batches\":" << qx.window_batches << ",\"window_steps\":" << qx.window_steps
        << ",\"window_copy_bytes\":" << qx.window_copy_bytes
        << ",\"window_fill_bytes\":" << qx.window_fill_bytes
        << ",\"alu_operations\":[";
    for(unsigned i=0;i<8;++i) out << (i?",":"") << qx.operations[i];
    out << "]}";
    board_->write_circuit(out);
    const auto opcode_counts = write_interpreted_opcodes(out);
    write_processor_identity(out);
    write_state_domain(out, opcode_counts, execution.ether_steps, laplace.cycles.jumped_steps);
    out << ",\"ether_next\":{\"quantum_gates_in\":" << gate_work.input_gates
        << ",\"quantum_gates_run\":" << gate_work.executed_gates
        << ",\"quantum_gates_cancelled\":" << gate_work.cancelled_gates
        << ",\"pullback_cache_hits\":" << gate_work.pullback_hits
        << ",\"boot_rep_batches\":" << boot_work.batches
        << ",\"boot_rep_elements\":" << boot_work.rep_elements
        << ",\"boot_rep_bytes\":" << boot_work.bytes
        << ",\"boot_rep_direct_page_copy_bytes\":" << boot_work.rep_direct_page_copy_bytes
        << ",\"boot_paged_rep_elements\":" << boot_work.paged_rep_elements
        << ",\"boot_shift_loop_batches\":" << boot_work.shift_loop_batches
        << ",\"boot_shift_loop_steps\":" << boot_work.shift_loop_steps
        << ",\"boot_zero_loop_batches\":" << boot_work.zero_loop_batches
        << ",\"boot_zero_loop_steps\":" << boot_work.zero_loop_steps
        << ",\"boot_scan_loop_steps\":" << boot_work.scan_loop_steps
        << ",\"boot_scan_loop_iterations\":" << pc_.cpu.scan_loop_iterations()
        << ",\"boot_scan_loop_neon_bytes\":" << pc_.cpu.scan_loop_neon_bytes()
        << ",\"boot_scan_loop_iterations_scope\":\"accelerated_committed_rounds\""
        << ",\"boot_byte_range_scan_steps\":" << pc_.cpu.byte_range_scan_steps()
        << ",\"boot_byte_range_scan_neon_bytes\":" << pc_.cpu.byte_range_scan_neon_bytes()
        << ",\"boot_forward_copy_loop_steps\":" << boot_work.forward_copy_loop_steps
        << ",\"boot_pe_checksum_loop_steps\":" << checksum.steps
        << ",\"pe_checksum_loop_iterations\":" << checksum.iterations
        << ",\"pe_checksum_loop_iterations_scope\":\"verified_backedge_retirements\""
        << ",\"boot_host_dispatches\":" << boot_work.host_dispatches
        << ",\"boot_sha256_loop_steps\":" << sha256.steps
        << ",\"boot_sha256_loop_blocks\":" << sha256.blocks
        << ",\"boot_sha256_loop_batches\":" << sha256.batches
        << ",\"boot_sha256_loop_arm_sha2_blocks\":" << sha256.arm_sha2_blocks
        << ",\"boot_sha256_loop_attempts\":" << sha256.attempts
        << ",\"boot_sha256_loop_signature_rejects\":" << sha256.signature_rejects
        << ",\"boot_sha256_loop_deadline_rejects\":" << sha256.deadline_rejects
        << ",\"boot_sha256_loop_cross_page_blocks\":" << sha256.cross_page_blocks
        << ",\"boot_sha256_loop_memory_rejects\":" << sha256.memory_rejects
        << ",\"boot_sha256_loop_host_ns\":" << sha256.host_ns
        << ",\"pe_checksum_fastpath_attempts\":" << checksum.attempts
        << ",\"pe_checksum_fastpath_hits\":" << checksum.hits
        << ",\"pe_checksum_bytes\":" << checksum.bytes
        << ",\"pe_checksum_neon_bytes\":" << checksum.neon_bytes
        << ",\"pe_checksum_joint_transforms\":" << checksum.joint_transforms
        << ",\"pe_checksum_joint_spans\":" << checksum.joint_spans
        << ",\"pe_checksum_joint_max_spans\":" << checksum.joint_max_spans
        << ",\"pe_checksum_joint_bytes\":" << checksum.joint_bytes
        << ",\"pe_checksum_joint_neon_bytes\":" << checksum.joint_neon_bytes
        << ",\"pe_checksum_joint_active_qubits\":" << checksum.joint_active_qubits
        << ",\"pe_checksum_joint_state_bytes\":" << checksum.joint_state_bytes
        << ",\"pe_checksum_joint_rejects\":" << checksum.joint_rejects
        << ",\"pe_checksum_joint_host_ns\":" << checksum.joint_host_ns
        << ",\"pe_checksum_joint_host_ns_scope\":\"guarded_batch\""
        << ",\"pe_checksum_direct_bytes\":" << checksum.direct_bytes
        << ",\"pe_checksum_copied_bytes\":" << checksum.copied_bytes
        << ",\"pe_checksum_pages\":" << checksum.pages
        << ",\"pe_checksum_max_batch_bytes\":" << checksum.max_batch_bytes
        << ",\"pe_checksum_host_ns\":" << checksum.host_ns
        << ",\"pe_checksum_state_rejects\":" << checksum.state_rejects
        << ",\"pe_checksum_signature_rejects\":" << checksum.signature_rejects
        << ",\"pe_checksum_memory_rejects\":" << checksum.memory_rejects
        << ",\"boot_counter_loop_batches\":" << boot_work.counter_loop_batches
        << ",\"boot_counter_loop_steps\":" << boot_work.counter_loop_steps
        << ",\"boot_wide_multiply_loop_batches\":" << boot_work.wide_multiply_loop_batches
        << ",\"boot_wide_multiply_loop_steps\":" << boot_work.wide_multiply_loop_steps
        << ",\"boot_mulx_adx_chain_batches\":" << mulx_batches
        << ",\"boot_mulx_adx_chain_steps\":" << mulx_steps
        << ",\"boot_mulx_adx_code_checks\":" << pc_.cpu.mulx_adx_code_checks()
        << ",\"boot_mulx_adx_code_cache_hits\":" << pc_.cpu.mulx_adx_code_cache_hits()
        << ",\"boot_rotate_xor_loop_batches\":" << boot_work.rotate_xor_loop_batches
        << ",\"boot_rotate_xor_loop_steps\":" << boot_work.rotate_xor_loop_steps
        << ",\"boot_affine_ram_rotate_batches\":" << boot_work.affine_ram_rotate_batches
        << ",\"boot_affine_ram_rotate_steps\":" << boot_work.affine_ram_rotate_steps
        << ",\"boot_movntdq_store_batches\":" << boot_work.movntdq_store_batches
        << ",\"boot_movntdq_store_steps\":" << boot_work.movntdq_store_steps
        << ",\"boot_streaming_pattern_fill_bytes\":" << pc_.cpu.streaming_pattern_fill_bytes()
        << ",\"boot_overlapping_rep_copy_bytes\":" << pc_.cpu.overlapping_rep_copy_bytes()
        << ",\"secondary_movntdq_store_batches\":" << board_->secondary_store_batches()
        << ",\"secondary_movntdq_store_steps\":" << board_->secondary_store_steps()
        << ",\"secondary_rep_elements\":" << board_->secondary_rep_elements()
        << ",\"secondary_rep_bytes\":" << board_->secondary_rep_bytes()
        << ",\"secondary_scan_loop_steps\":" << board_->secondary_scan_steps()
        << ",\"secondary_shift_loop_steps\":" << board_->secondary_shift_steps()
        << ",\"secondary_zero_loop_steps\":" << board_->secondary_zero_steps()
        << ",\"secondary_wide_multiply_loop_steps\":" << board_->secondary_multiply_steps()
        << ",\"secondary_mulx_adx_chain_batches\":" << secondary_crypto.mulx_adx_batches
        << ",\"laplace_carry_words_boot\":" << pc_.cpu.laplace_carry_words()
        << ",\"laplace_carry_words_secondary\":" << secondary_crypto.laplace_carry_words
        << ",\"laplace_native_wide_products_boot\":" << pc_.cpu.laplace_products()
        << ",\"laplace_native_wide_products_secondary\":" << secondary_crypto.laplace_products
        << ",\"secondary_mulx_adx_chain_steps\":" << secondary_mulx_steps
        << ",\"secondary_mulx_adx_code_checks\":" << secondary_crypto.mulx_adx_code_checks
        << ",\"secondary_mulx_adx_code_cache_hits\":" << secondary_crypto.mulx_adx_code_cache_hits;
    // CI.dll RawDivMod limb loop. A foreign loop (same shape, other bytes) is
    // not an attempt; misses are attempts that kept the scalar path.
    {
      using Ci = cosmic_pc::Cpu::CiMulSub32Stats;
      const auto& boot_ci = pc_.cpu.ci_mulsub32_stats();
      const auto& ap_ci = secondary_crypto.ci_mulsub32;
      auto all_ci = boot_ci;
      all_ci += ap_ci;
      // Attribute each retired row to the backend that actually committed it.
      const std::uint64_t sha_steps = sha256.steps + secondary_crypto.sha256.steps;
      const std::uint64_t chain_steps = std::uint64_t(mulx_steps) + secondary_mulx_steps;
      const std::uint64_t zero_steps = std::uint64_t(boot_work.zero_loop_steps) + board_->secondary_zero_steps();
      out << ",\"mundo_x_active_tasks\":"
          << unsigned(all_ci.steps != 0 || all_ci.piece_steps != 0 || all_ci.power_steps() != 0) + unsigned(sha_steps != 0) + unsigned(chain_steps != 0) + unsigned(zero_steps != 0)
          << ",\"mundo_x_operator_steps\":{\"infinite_core_ci_row\":" << all_ci.steps - all_ci.laplace_limbs * cosmic_pc::ci_mulsub32::steps_per_limb
          << ",\"laplace_ci_row\":" << all_ci.laplace_limbs * cosmic_pc::ci_mulsub32::steps_per_limb
          << ",\"laplace_ci_piece\":" << all_ci.piece_steps
          << ",\"laplace_ci_power\":" << all_ci.power_steps()
          << ",\"sha256_block\":" << sha_steps << ",\"mulx_adx_chain\":" << chain_steps
          << ",\"zero_page\":" << zero_steps << '}';
      out << ",\"ci_crypto_hook_compiled\":" << (cosmic_pc::Cpu::kCiMulSub32HookCompiled ? "true" : "false")
          << ",\"ci_crypto_hook_enabled\":" << (pc_.cpu.ci_mulsub32_hook_enabled() ? "true" : "false")
          << ",\"ci_crypto_fastpath_hits\":" << all_ci.hits
          << ",\"ci_crypto_fastpath_misses\":" << all_ci.misses()
          << ",\"ci_crypto_foreign_loops\":" << all_ci.foreign_loops
          << ",\"ci_crypto_code_unreadable\":" << all_ci.code_unreadable
          << ",\"ci_crypto_fastpath_steps\":" << all_ci.steps
          << ",\"ci_crypto_fastpath_limbs\":" << all_ci.limbs
          << ",\"ci_laplace_rows\":" << all_ci.laplace_rows
          << ",\"ci_laplace_limbs\":" << all_ci.laplace_limbs
          << ",\"ci_laplace_entry_hits\":" << all_ci.entry_hits
          << ",\"ci_laplace_prefixes\":" << all_ci.prefixes
          << ",\"ci_laplace_suffixes\":" << all_ci.suffixes
          << ",\"ci_laplace_piece_steps\":" << all_ci.piece_steps
          << ",\"ci_power_steps\":" << all_ci.power_steps()
          << ",\"ci_power_product_rows\":" << all_ci.power_rows[0]
          << ",\"ci_power_square_rows\":" << all_ci.power_rows[1]
          << ",\"ci_power_elimination_rows\":" << all_ci.power_rows[2]
          << ",\"ci_power_reduction_rows\":" << all_ci.power_rows[3]
          << ",\"ci_power_square_part_steps\":" << all_ci.square_part_steps
          << ",\"ci_power_triangles\":" << all_ci.triangles
          << ",\"ci_power_diagonals\":" << all_ci.diagonals
          << ",\"ci_laplace_first_entries\":" << all_ci.first_entries
          << ",\"ci_laplace_sub_pairs\":" << all_ci.sub_pairs
          << ",\"laplace_word_add_pairs\":" << all_ci.add_pairs
          << ",\"ci_laplace_short_grants\":" << all_ci.short_grants
          << ",\"ci_laplace_single_limbs\":" << all_ci.single_limbs
          << ",\"ci_laplace_row_ends\":" << all_ci.row_ends
          << ",\"laplace_word_products\":" << all_ci.products
          << ",\"laplace_word_product_limbs\":" << all_ci.product_limbs
          << ",\"laplace_word_corrections\":" << all_ci.corrections
          << ",\"laplace_word_correction_limbs\":" << all_ci.correction_limbs
          << ",\"laplace_word_steps\":" << all_ci.word_steps()
          << ",\"laplace_conversion_steps\":" << all_ci.conversion_steps()
          << ",\"laplace_conversions\":" << all_ci.conversions
          << ",\"ci_crypto_largest_rejected_budget\":" << all_ci.largest_rejected_budget
          << ",\"boot_ci_crypto_fastpath_hits\":" << boot_ci.hits
          << ",\"boot_ci_crypto_fastpath_misses\":" << boot_ci.misses()
          << ",\"boot_ci_crypto_foreign_loops\":" << boot_ci.foreign_loops
          << ",\"boot_ci_crypto_fastpath_steps\":" << boot_ci.steps
          << ",\"boot_ci_laplace_piece_steps\":" << boot_ci.piece_steps
          << ",\"boot_ci_power_steps\":" << boot_ci.power_steps()
          << ",\"secondary_ci_crypto_fastpath_hits\":" << ap_ci.hits
          << ",\"secondary_ci_crypto_fastpath_misses\":" << ap_ci.misses()
          << ",\"secondary_ci_crypto_foreign_loops\":" << ap_ci.foreign_loops
          << ",\"secondary_ci_crypto_fastpath_steps\":" << ap_ci.steps
          << ",\"secondary_ci_laplace_piece_steps\":" << ap_ci.piece_steps
          << ",\"secondary_ci_power_steps\":" << ap_ci.power_steps()
          << ",\"secondary_laplace_conversion_steps\":" << ap_ci.conversion_steps()
          << ",\"secondary_laplace_word_steps\":" << ap_ci.word_steps()
          << ",\"ci_crypto_miss_reasons\":{";
      for (unsigned i = 0; i < unsigned(Ci::Reject::Count); ++i)
        out << (i ? "," : "") << '"' << Ci::reject_names[i] << "\":" << all_ci.rejects[i];
      out << "},\"ci_crypto_memory_miss_reasons\":{";
      for (unsigned i = 0; i < all_ci.memory_reasons.size(); ++i)
        out << (i ? "," : "") << '"' << cosmic_pc::Cpu::ram_reject_names[i] << "\":" << all_ci.memory_reasons[i];
      out << "},\"ci_crypto_joint_ops\":" << all_ci.joint.ops
          << ",\"ci_crypto_joint_tiles\":" << all_ci.joint.tiles
          << ",\"ci_crypto_joint_active_qubits_peak\":" << all_ci.joint.active_qubits
          << ",\"ci_crypto_joint_capacity_qubits\":" << mundo_x::crypto_detail::MulSubKet::qubits
          << ",\"ci_crypto_joint_host_ns\":" << all_ci.joint.host_ns
          << ",\"ci_crypto_joint_representation\":\"host_basis_permutation_not_qpu\"";
    }
    out
        << ",\"secondary_pe_checksum_loop_steps\":" << secondary_crypto.pe_checksum_steps
        << ",\"secondary_sha256_loop_attempts\":" << secondary_crypto.sha256.attempts
        << ",\"secondary_sha256_loop_batches\":" << secondary_crypto.sha256.batches
        << ",\"secondary_sha256_loop_blocks\":" << secondary_crypto.sha256.blocks
        << ",\"secondary_sha256_loop_steps\":" << secondary_crypto.sha256.steps
        << ",\"secondary_sha256_loop_arm_sha2_blocks\":" << secondary_crypto.sha256.arm_sha2_blocks
        << ",\"secondary_sha256_loop_cross_page_blocks\":" << secondary_crypto.sha256.cross_page_blocks
        << ",\"secondary_sha256_loop_signature_rejects\":" << secondary_crypto.sha256.signature_rejects
        << ",\"secondary_sha256_loop_memory_rejects\":" << secondary_crypto.sha256.memory_rejects
        << ",\"secondary_sha256_loop_deadline_rejects\":" << secondary_crypto.sha256.deadline_rejects
        << ",\"secondary_sha256_loop_host_ns\":" << secondary_crypto.sha256.host_ns
        << ",\"cooperative_loop_blocks\":" << board_->paired_loop_blocks()
        << ",\"cooperative_loop_steps\":" << board_->paired_loop_steps()
        << ",\"sleeping_peer_ci_crypto_rows\":" << board_->sleeping_peer_ci_rows()
        << ",\"sleeping_peer_ci_crypto_steps\":" << board_->sleeping_peer_ci_steps()
        << ",\"worker_loop_blocks\":" << board_->worker_loop_blocks()
        << ",\"worker_loop_steps\":" << board_->worker_loop_steps()
        << ",\"zero_fill_burst_pages_limit\":" << board_->zero_fill_burst_pages()
        << ",\"zero_fill_bursts\":" << board_->zero_fill_stats().bursts
        << ",\"zero_fill_extended_bursts\":" << board_->zero_fill_stats().extended_bursts
        << ",\"smp_over_budget_dispatches\":" << board_->threaded_smp_stats().over_budget_dispatches
        << ",\"smp_over_budget_steps\":" << board_->threaded_smp_stats().over_budget_steps
        << ",\"zero_fill_coordinator_bursts\":" << board_->zero_fill_stats().coordinator_bursts
        << ",\"zero_fill_coordinator_extra_steps\":" << board_->zero_fill_stats().coordinator_extra_steps
        << ",\"zero_fill_worker_bursts\":" << board_->zero_fill_stats().worker_bursts
        << ",\"zero_fill_worker_extra_steps\":" << board_->zero_fill_stats().worker_extra_steps
        << ",\"zero_fill_pages\":" << board_->zero_fill_stats().pages
        << ",\"zero_fill_steps\":" << board_->zero_fill_stats().steps
        << ",\"zero_fill_largest_burst_pages\":" << board_->zero_fill_stats().largest_burst_pages
        << ",\"zero_fill_sampled_bursts\":" << board_->zero_fill_stats().sampled_bursts
        << ",\"zero_fill_sampled_pages\":" << board_->zero_fill_stats().sampled_pages
        << ",\"zero_fill_sampled_host_ns\":" << board_->zero_fill_stats().sampled_ns
        << ",\"loop_time_samples\":" << board_->loop_timing().samples
        << ",\"loop_last_ns\":" << board_->loop_timing().last_ns
        << ",\"loop_last_steps\":" << board_->loop_timing().last_steps;
    const auto write_sha256_rejects = [&](const cosmic_pc::Cpu::Sha256LoopStats& stats,
        const cosmic_pc::Cpu::Sha256RejectSample* samples, unsigned cpus) {
      out << "{\"counts\":{";
      bool comma=false;
      for (unsigned i=0;i<stats.memory_reject_counts.size();++i) {
        if (!stats.memory_reject_counts[i]) continue;
        if (comma) out << ',';
        comma=true;
        out << '"' << cosmic_pc::Cpu::ram_reject_names[i] << "\":" << stats.memory_reject_counts[i];
      }
      out << "},\"first_by_cpu\":[";
      comma=false;
      for (unsigned id=0;id<cpus;++id) {
        const auto& sample=samples[id];
        if (!sample.operand) continue;
        if (comma) out << ',';
        comma=true;
        out << "{\"apic_id\":" << id << ",\"operand\":\"" << sample.operand
            << "\",\"reason\":\"" << cosmic_pc::Cpu::ram_reject_names[unsigned(sample.reason)]
            << "\",\"rip\":\"0x" << cosmic_pc::PcMachine::hex64(sample.rip)
            << "\",\"linear\":\"0x" << cosmic_pc::PcMachine::hex64(sample.linear) << "\"}";
      }
      out << "]}";
    };
    out << ",\"boot_sha256_loop_memory_reject_detail\":";
    write_sha256_rejects(sha256,&sha256.first_memory_reject,1);
    out << ",\"secondary_sha256_loop_memory_reject_detail\":";
    write_sha256_rejects(secondary_crypto.sha256,secondary_crypto.first_sha256_reject.data(),
                         secondary_crypto.first_sha256_reject.size());
#if defined(MUNDO_X_PC_ETHER_NEXT)
    const auto ether = pc_.cpu.ether_next_stats();
    out << ",\"neon_requested\":" << (pc_.cpu.ether_next_enabled() ? "true" : "false")
        << ",\"arm64_host\":" << (pc_.cpu.ether_next_native_host() ? "true" : "false")
        << ",\"neon_guest_instructions\":" << ether.native_instructions
        << ",\"cache_hits\":" << ether.cache.hits << ",\"cache_misses\":" << ether.cache.misses
        << ",\"cache_fallbacks\":" << ether.cache.fallbacks;
#endif
    out << '}';
    out << ",\"ether_arm64\":";
    write_ether_arm64(out, pc_.cpu);
    out << ",\"ether_jit_totals\":";
    write_ether_jit_totals(out, *board_);
    if (detailed) {
      if (const auto& hotspots = pc_.boot_hotspots()) {
        out << ",\"boot_hotspots\":";
        hotspots->write_json(out);
      }
      if (const auto& hotspots = pc_.boot_scalar_hotspots()) {
        out << ",\"boot_scalar_hotspots\":";
        hotspots->write_json(out);
      }
      if (boot_profile_) {
        out << ",\"boot_profile_phase\":" << restarts_
            << ",\"boot_profile_session_start_steps\":" << previous_boot_steps_;
        out << ",\"boot_profile\":";
        boot_profile_->write_json(out, pc_, *board_);
        out << ",\"boot_time_samples\":";
        pc_.boot_timing()->write_json(out);
        out << ",\"boot_code_regions\":";
        pc_.boot_regions()->write_json(out);
        if (previous_boot_profile_)
          out << ",\"previous_boot_profile\":" << *previous_boot_profile_;
      }
    }
    const auto& mode = pc_.boot_mode_progress();
    const bool handed_off = uefi_firmware_ ? uefi_firmware_->evidence().exited : pc_.cpu.instructions != 0;
    out << ",\"boot_progress\":{\"handed_off\":" << (handed_off ? "true" : "false")
        << ",\"session_steps\":" << session_steps()
        << ",\"checkpoint_interval_steps\":" << (boot_profile_ ? BootProfile::kDefaultCheckpointSteps : 0)
        << ",\"mode_changes\":" << mode.changes << ",\"last_mode_from\":\"" << mode.from
        << "\",\"last_mode_to\":\"" << mode.to << "\",\"last_mode_step\":" << mode.step
        << ",\"restarts\":" << restarts_ << ",\"last_restart\":\"" << last_restart_ << "\"}";
    out << ",\"atapi_cdrom\":" << (board_->optical_attached() ? "true" : "false");
    if (const auto* optical = board_->attached_atapi()) {
      const auto& cd = optical->activity();
      out << ",\"atapi\":{\"packets\":" << cd.packets
          << ",\"read_sectors\":" << cd.read_sectors
          << ",\"rejected_packets\":" << cd.rejected_packets
          << ",\"last_packet\":" << unsigned(cd.last_packet)
          << ",\"last_rejected_packet\":" << unsigned(cd.last_rejected_packet)
          << ",\"last_sense\":" << unsigned(cd.last_sense)
          << ",\"last_asc\":" << unsigned(cd.last_asc)
          << ",\"irqs_signaled\":" << cd.irqs_signaled
          << ",\"irq_pending\":" << (optical->irq_pending() ? "true" : "false")
          << ",\"read_bytes\":" << cd.read_sectors * AtapiCdrom::sector_bytes << '}';
    }
    out << ",\"ram_limit_recovery\":{\"compaction_attempts\":" << ram_wait_compaction_attempts_
        << ",\"compaction_bytes_reclaimed\":" << ram_wait_compaction_bytes_ << '}';
    write_hal_evidence(out);
    const auto rtc = board_->rtc_evidence();
    out << ",\"tsc_deadline\":";
    board_->write_tsc_deadline_stats(out);
    out << ",\"timer_probe\":";
    write_timer_diagnostic(out, *board_);
    out << ",\"rtc\":{\"selected_register\":" << rtc.selected_register
        << ",\"nmi_masked\":" << (rtc.nmi_masked ? "true" : "false")
        << ",\"register_a\":" << rtc.register_a
        << ",\"register_b\":" << rtc.register_b
        << ",\"register_c\":" << rtc.register_c
        << ",\"periodic_base_hz\":" << rtc.periodic_base_hz
        << ",\"periodic_max_hz\":" << rtc.periodic_max_hz
        << ",\"periodic_hz\":" << rtc.periodic_hz
        << ",\"irq8_assertions\":" << rtc.irq8_assertions
        << ",\"irq8_acknowledgements\":" << rtc.irq8_acknowledgements
        << ",\"irq8_delivered\":" << rtc.irq8_delivered
        << ",\"irq8_redirection_low\":" << rtc.irq8_redirection_low
        << ",\"register_c_reads\":" << rtc.register_c_reads
        << ",\"irq8_deassertions_without_ack\":" << rtc.irq8_deassertions_without_ack
        << ",\"data_writes\":" << rtc.data_writes << '}';
    if (ata) {
      out << ",\"ata\":{\"commands\":" << counts.commands
        << ",\"identify_data_transfers\":" << counts.identify_data_transfers
        << ",\"read_sectors\":" << counts.read_sectors
        << ",\"write_sectors\":" << counts.write_sectors << ",\"flushes\":" << counts.flushes
        << ",\"clock_hz\":" << ata_hz
        << ",\"clock_cycles\":" << board_->device_clock_cycles(ata_hz)
        << ",\"last_command_cycle\":" << counts.last_command_cycle << '}';
    }
    out << ",\"irq\":{\"ticks\":" << platform.ticks << ",\"delivered\":" << platform.irq_delivered
        << ",\"pit0_expirations\":" << platform.pit_irqs
        << ",\"pit0_irq_signals\":" << platform.pit_irq_signals
        << ",\"pit0_coalesced\":" << platform.pit_irq_coalesced
        << ",\"irq14\":" << platform.ata_irqs << ",\"irq15\":" << platform.atapi_irqs
        << ",\"lapic_delivered\":" << platform.apic_irqs
        << ",\"sci_delivered\":" << platform.sci_irqs
        << ",\"virtual_clock_hz\":" << cosmic_pc::PcMachine::kVirtualCyclesPerSecond
        << ",\"clock_source\":\"" << (board_->active_clock_enabled() ? "host-active-monotonic" : "guest-cycles") << '"'
        << ",\"active_clock_elapsed_ns\":" << board_->active_clock_elapsed_ns()
        << ",\"active_clock_ticks\":" << board_->active_clock_ticks()
        << ",\"board_clock_hz\":" << PcMotherboardC06::kBoardClockHz
        << ",\"board_clock_ticks\":" << board_->board_clock_cycles()
        << ",\"halted_with_if\":" << (pc_.cpu.halted && pc_.cpu.flag(cosmic_pc::Cpu::IF) ? "true" : "false")
        << ",\"lapic_global_enabled\":" << (interrupts.global_enabled ? "true" : "false")
        << ",\"lapic_software_enabled\":" << (interrupts.software_enabled ? "true" : "false")
        << ",\"lapic_pending_vector\":" << interrupts.pending
        << ",\"lapic_in_service_vector\":" << interrupts.in_service
        << ",\"lapic_in_service_delivery_id\":" << interrupts.in_service_delivery_id
        << ",\"lapic_in_service_since_tick\":" << interrupts.in_service_since_tick
        << ",\"lapic_priority\":" << interrupts.priority
        << ",\"lapic_timer_count\":" << interrupts.timer_count
        << ",\"ioapic_select\":" << interrupts.ioapic_select
        << ",\"ioapic_id\":" << interrupts.ioapic_id;
    if (detailed || trace_devices) {
      out << ",\"lapic_vectors\":[";
      bool first = true;
      const auto& vectors = board_->lapic_vector_stats();
      for (unsigned vector = 0; vector < vectors.size(); ++vector) {
        const auto& stats = vectors[vector];
        if (!stats.deliveries) continue;
        out << (first ? "" : ",") << "{\"vector\":" << vector
            << ",\"deliveries\":" << stats.deliveries << ",\"eois\":" << stats.eois
            << ",\"entry_to_eoi_ticks\":" << stats.entry_to_eoi_ticks
            << ",\"entry_to_eoi_steps\":" << stats.entry_to_eoi_steps << '}';
        first = false;
      }
      out << ']';
    }
    out << "},\"vga\":{\"qssd_graphics_serial\":"
        << vga_serial_ << ",\"planned_update_bytes\":" << vga_transfer_bytes_
        << "},\"vbe\":";
    vbe_.write_json(out, uefi_firmware_ && uefi_firmware_->graphics().active());
    if (const auto* gpu = board_->attached_gpu()) {
      out << ",\"guest_gpu\":";
      gpu->write_json(out);
    }
    if(const auto* serial=board_->kd_serial()){out<<",\"kd_serial\":";serial->write_json(out);}
    if(const auto* nic=board_->attached_nic()){out<<",\"network\":";nic->write_json(out);}
    if(const auto* bal=board_->attached_balloon()){out<<",\"free_page_reporting\":";bal->write_json(out);}
    write_qram_minimal_state(out);
    if(const auto* snd=board_->attached_sound()){out<<",\"sound\":";snd->write_json(out);}
    write_windows_boot(out,detailed);
    write_pci_config_evidence(out);
    out << ",\"machine\":";
    pc_.write_json(out, windows_boot_.ready());
    out << '}';
  }

 private:
  struct PlatformHandoffCounters {
    std::uint64_t pm_reads;
    std::uint64_t hpet_reads;
    std::uint64_t pci_scans;
    std::uint64_t pci_write_attempts;
  };

  // The kernel owns the machine from here: after ExitBootServices, or on a wake from S3.
  void platform_handoff() {
    if (platform_handoff_counters_) return;
    if (boot_profile_) boot_profile_->note_firmware_handoff(pc_.cpu.instructions);
    if (linux_terminal_) {
      // Linux chooses its GOP mode in the EFI stub, after the board was built.
      // The presenter writes into that framebuffer and clips outside it.
      // Advertise its actual extent before DRM enumerates Virtual-1, also on S3.
      linux_scanout_width_ = linux_scanout_height_ = 0;
      const auto mode = pc_.video_info();
      if (mode.graphics && mode.width && mode.height && mode.pitch) {
        if (auto* display = board_->attached_reverse_gpu()) {
          display->set_scanout_mode(mode.width, mode.height);
          linux_scanout_width_ = mode.width;
          linux_scanout_height_ = mode.height;
        }
      }
    } else {
      board_->enable_windows_userspace_probe();
    }
    board_->enable_post_firmware_clock_pacing();
    // Firmware and the boot manager keep host time: their menu and media
    // waits are short in host terms. From here the kernel owns the clock.
    board_->enable_work_clock(kPrimeWorkClockStepsPerSecond);
    board_->enable_cooperative_nvme_io();
    const auto& pci = board_->pci_config_evidence();
    platform_handoff_counters_ = PlatformHandoffCounters{
        board_->hal_evidence().acpi_pm_timer_reads, board_->hpet_mmio_reads(),
        pci.bus_scan_attempts, pci.write_attempts};
  }
  void install_black_box_trace_sinks() {
    if(uefi_firmware_)uefi_firmware_->set_trace([this](const PrimeUefiTraceEvent& event) {
      // Sample on the successful ExitBootServices transition, before the
      // next guest instruction can mix Windows activity with UEFI probes.
      if (!event.runtime && uefi_firmware_->evidence().exited) platform_handoff();
      if (black_box_.enabled()) {
        const auto start=bugcheck_detail::monotonic_ns();
        black_box_.trace(start,BootBlackBox::Kind::Uefi,"uefi",event.runtime?"runtime":"boot",
            event.service,event.status,event.size_requested.value_or(0),
            event.page_allocation?event.page_allocation->allocated_address.value_or(0):0,
            (event.status>>63)!=0,event.rip,event.apic_id);
        black_box_.add_trace_wall(bugcheck_detail::monotonic_ns()-start);
      }
      emit_prime_uefi_trace(external_firmware_trace_,event);
    });
    if(!black_box_.enabled()) {
      board_->set_storage_trace(external_storage_trace_);
      return;
    }
    board_->set_storage_trace([this](const PrimeStorageTraceEvent& event) {
      const auto start=bugcheck_detail::monotonic_ns();
      const auto lba=event.nvme_io?event.nvme_io->lba:event.scsi_read?event.scsi_read->lba:0;
      black_box_.trace(start,BootBlackBox::Kind::Storage,event.device,event.phase,
          event.opcode.value_or(UINT32_MAX),event.status.value_or(UINT32_MAX),event.tag,lba,event.rejected);
      black_box_.add_trace_wall(bugcheck_detail::monotonic_ns()-start);
      emit_prime_storage_trace(external_storage_trace_,event);
    });
  }
  void note_output_update(const std::uint8_t* bytes,std::size_t count) noexcept {
    if(!black_box_.enabled())return;
    ++black_box_output_updates_;
    // This bounded packet fingerprint is evidence of publication, not a
    // cryptographic full-screen hash and not proof of perceptual progress.
    std::uint64_t hash=1469598103934665603ULL;
    const auto stride=std::max<std::size_t>(1,count/256);
    for(std::size_t i=0;i<count;i+=stride)hash=(hash^bytes[i])*1099511628211ULL;
    black_box_output_fingerprint_=hash^count;
  }
  void sample_black_box(bool force=false) noexcept {
    if(!black_box_.enabled())return;
    const auto start=bugcheck_detail::monotonic_ns();
    if(!force && !black_box_.due(start))return;
    try {
      BootBlackBox::MachineSample machine;
      machine.steps=session_steps();machine.restarts=restarts_;
      machine.started=board_->processors_started();
      machine.stage=windows_boot_.ready()?3:uefi_firmware_?(uefi_firmware_->evidence().exited?2:BootBlackBox::kFirmwareStage):0;
      machine.expected_wait=pc_.waiting_key || windows_boot_.ready();
      machine.terminal_fault=!pc_.host_error.empty() || board_->faulted_cpu()!=nullptr;
      machine.video_updates=black_box_output_updates_;machine.video_fingerprint=black_box_output_fingerprint_;
      machine.video_pending=video_pending();
      const auto platform=board_->evidence();
      machine.irq_delivered=platform.irq_delivered;machine.powered_off=platform.powered_off;
      for(unsigned disk=0;disk<2;++disk) {
        const auto io=disk_io_evidence(disk);
        machine.storage_reads+=io.read_sectors*512;machine.storage_writes+=io.write_sectors*512;
      }
      if(const auto* usb=board_->attached_installer_usb3())machine.storage_reads+=usb->evidence().bytes;
      if(uefi_firmware_){
        const auto& firmware=uefi_firmware_->evidence();
        machine.storage_reads+=firmware.block_bytes+firmware.target_bytes;
        machine.firmware_write_operations=firmware.target_writes;
      }
      std::array<BootBlackBox::CpuSample,BootBlackBox::kMaxCpus> cpus{};
      std::size_t count=0;
      board_->inspect_started_processors_with_id([&](const auto& cpu,unsigned id) {
        if(count==cpus.size())return true;
        auto& item=cpus[count++];item.id=std::uint8_t(id);
        item.rip=cpu.eip;item.cr3=cpu.cr3;item.steps=cpu.instructions;item.flags=cpu.eflags;item.halted=cpu.halted;
        const auto irq=board_->diagnostic_interrupt_snapshot(id);
        item.pending=std::uint8_t(irq.pending);item.in_service=std::uint8_t(irq.in_service);
        item.nmi_pending=irq.nmi_pending;item.irq_delivery_id=irq.last_delivery_id;
        item.exception=cpu.fault?static_cast<int>(cpu.fault->code):-1;
        item.exception_deliveries=cpu.diagnostic_exception_deliveries();
        item.last_exception_vector=cpu.diagnostic_last_exception_vector();
        const char* mode=cpu.mode_name();
        constexpr std::array<const char*,7> names{"real16","real32","protected16","protected32","compat16","compat32","long64"};
        for(unsigned i=0;i<names.size();++i)if(std::strcmp(mode,names[i])==0)item.mode=std::uint8_t(i);
        if(cpu.is_long_mode()) {
          DiagnosticGuestMemory reader(cpu);
          const auto read=reader.read(cpu.eip,item.instruction.data(),item.instruction.size());
          item.instruction_status=static_cast<std::uint8_t>(read.error);
          if(read.success)item.instruction_bytes=item.instruction.size();
        } else if(cpu.is_real_mode() && cpu.eip<=0xffff) {
          const auto result=cpu.diagnostic_read_physical((std::uint64_t(cpu.segments[cosmic_pc::Cpu::CS])<<4)+cpu.eip,
              item.instruction.data(),item.instruction.size());
          item.instruction_status=static_cast<std::uint8_t>(result==cosmic_pc::DiagnosticReadStatus::Ok?
              GuestReadError::None:GuestReadError::PhysicalReadFailed);
          if(result==cosmic_pc::DiagnosticReadStatus::Ok)item.instruction_bytes=item.instruction.size();
        } else item.instruction_status=static_cast<std::uint8_t>(GuestReadError::UnsupportedPaging);
        return false;
      });
      const auto decision=black_box_.sample(start,machine,cpus,count,force);
      if(decision.capture_due) {
        const auto began=bugcheck_detail::monotonic_ns();
        black_box_capture_=windows_bugcheck_capture(true);
        black_box_.note_capture(bugcheck_detail::monotonic_ns(),black_box_capture_->read_success,
            black_box_capture_->identity_verified,black_box_capture_->bugcheck_values[0],
            bugcheck_detail::monotonic_ns()-began);
      }
    } catch(...) { ++black_box_sampler_errors_; }
    black_box_.add_sampler_wall(bugcheck_detail::monotonic_ns()-start);
  }

  static void write_nvme_windows_polling(std::ostream& out,const QssdNvme::Evidence& state) {
    out << "\"windows_polling_d0\":{\"requests\":" << state.windows_polling_requests
        << ",\"successes\":" << state.windows_polling_successes << ",\"last_status\":";
    if (state.windows_polling_last_status) out << *state.windows_polling_last_status;
    else out << "null";
    out << ",\"last_result\":" << state.windows_polling_last_result << '}';
  }

  static void write_nvme_io(std::ostream& out,const QssdNvme& nvme,const QssdNvme::Evidence& state) {
    const auto msix = nvme.msix_evidence();
    const auto& features = nvme.feature_history();
    out << ",\"nvme_recent_features\":[";
    for (std::size_t i = 0; i < features.count; ++i) {
      const auto& f = features.oldest_first(i);
      if (i) out << ',';
      out << "{\"opcode\":" << unsigned(f.opcode) << ",\"cid\":" << f.cid << ",\"status\":";
      if (f.status) out << *f.status;
      else out << "null";
      f.write_operands(out);
      out << '}';
    }
    out << ']';
    out << ",\"nvme_io_queue_depth\":" << state.io_queue_depth
        << ",\"nvme_io_queue_depth_peak\":" << state.io_queue_depth_peak
        << ",\"nvme_io_commands_completed\":" << state.io_completed
        << ",\"nvme_io_reads\":" << state.reads
        << ",\"nvme_io_read_bytes\":" << state.bytes
        << ",\"nvme_io_submission_queues\":" << state.io_sq_count
        << ",\"nvme_io_completion_queues\":" << state.io_cq_count
        << ",\"nvme_joint_candidates\":" << state.joint_candidates
        << ",\"nvme_joint_groups\":" << state.joint_groups
        << ",\"nvme_independent_waves\":" << state.independent_waves
        << ",\"nvme_independent_groups\":" << state.independent_groups
        << ",\"nvme_joint_commands\":" << state.joint_commands
        << ",\"nvme_joint_bytes\":" << state.joint_bytes
        << ",\"nvme_joint_max\":" << state.joint_max
        << ",\"nvme_joint_rule_bytes\":" << state.joint_rule_bytes
        << ",\"nvme_joint_failed\":" << state.joint_failed
        << ",\"nvme_io_service_slices\":" << state.io_service_slices
        << ",\"nvme_io_service_max_commands\":" << state.io_service_max_commands
        << ",\"nvme_max_transfer_bytes\":" << QssdNvme::max_transfer
        << ",\"nvme_io_service_byte_budget\":" << QssdNvme::io_service_byte_budget
        << ",\"nvme_io_service_max_bytes\":" << state.io_service_max_bytes
        << ",\"nvme_io_service_requested_bytes\":" << state.io_service_requested_bytes
        << ",\"nvme_dma\":{\"read_calls\":" << state.dma_read_calls
        << ",\"write_calls\":" << state.dma_write_calls
        << ",\"read_bytes\":" << state.dma_read_bytes
        << ",\"write_bytes\":" << state.dma_write_bytes
        << ",\"reference_merged_spans\":" << state.reference_dma_merged_spans
        << ",\"reference_merged_pages\":" << state.reference_dma_merged_pages
        << ",\"reference_fallbacks\":" << state.reference_dma_fallbacks << '}'
        << ",\"rejected_commands\":{\"total\":" << state.rejected_total << ",\"latest\":[";
    {
      const auto kept = std::min<std::uint64_t>(state.rejected_total, state.rejected.size());
      for (std::uint64_t i = 0; i < kept; ++i) {
        const auto& item = state.rejected[(state.rejected_total - kept + i) % state.rejected.size()];
        out << (i ? "," : "") << "{\"queue\":" << item.queue << ",\"opcode\":" << unsigned(item.opcode)
            << ",\"status\":" << item.status << ",\"nsid\":" << item.nsid
            << ",\"cdw10\":" << item.cdw10 << ",\"cdw11\":" << item.cdw11 << '}';
      }
    }
    out << "]}"
        << ",\"msix\":{\"enabled\":" << (msix.enabled ? "true" : "false")
        << ",\"function_mask\":" << (msix.function_mask ? "true" : "false")
        << ",\"pending_vectors\":" << msix.pending << ",\"masked_vectors\":" << msix.vector_mask
        << ",\"signaled\":" << msix.signaled << ",\"delivered\":" << msix.delivered
        << ",\"rejected\":" << msix.rejected << '}';
    out << ",\"pcie_link\":";
    nvme.pcie().write_json(out);
  }

  void write_hal_evidence(std::ostream& out) const {
    const auto& hal = board_->hal_evidence();
    const auto hpet_reads = board_->hpet_mmio_reads();
    out << ",\"pc_power\":";
    board_->write_pc_power(out);
    out << ",\"hal_observed\":{\"acpi_pm_timer_reads\":" << hal.acpi_pm_timer_reads
        << ",\"acpi_pm_timer_ticks\":" << board_->acpi_pm_timer_ticks()
        << ",\"hpet_ticks\":" << board_->hpet_ticks()
        << ",\"hpet_mmio_reads\":" << hpet_reads
        << ",\"hpet_mmio_writes\":" << board_->hpet_mmio_writes()
        << ",\"hpet_enabled\":" << (board_->hpet_enabled() ? "true" : "false")
        << ",\"hpet_clock_pacing\":{\"enabled\":" << (board_->clock_pacing_enabled() ? "true" : "false")
        << ",\"watchdog_preventions\":" << board_->watchdog_preventions()
        << ",\"watchdog_excluded_ns\":" << board_->watchdog_excluded_ns()
        << ",\"timeout_deliveries\":" << board_->clock_timeout_deliveries() << '}';
    {
      const auto& work = board_->work_clock_stats();
      out << ",\"work_clock\":{\"configured_steps_per_second\":" << kPrimeWorkClockStepsPerSecond
          << ",\"steps_per_second\":" << board_->work_clock_steps_per_second()
          << ",\"enabled\":" << (board_->work_clock_steps_per_second() ? "true" : "false")
          << ",\"turn_steps\":" << board_->work_clock_turn_steps()
          << ",\"configured_turn_steps\":" << kPrimeWorkClockTurnSteps
          << ",\"host_ns\":" << work.host_ns
          << ",\"granted_ns\":" << work.granted_ns
          << ",\"withheld_ns\":" << work.withheld_ns
          << ",\"idle_ns\":" << work.idle_ns
          << ",\"stall_ns\":" << work.stall_ns
          << ",\"stall_releases\":" << work.stall_releases
          << ",\"discarded_credit_ns\":" << work.discarded_credit_ns
          << ",\"credit_ns\":" << board_->work_clock_credit_ns()
          << ",\"steps\":" << work.steps
          << ",\"active_clock_elapsed_ns\":" << board_->active_clock_elapsed_ns() << '}';
    }
    out
        << ",\"lapic_lvt_timer_written_mask\":" << hal.lapic_lvt_timer_written_mask
        << ",\"lapic_initial_count_written_mask\":" << hal.lapic_initial_count_written_mask;
    if (platform_handoff_counters_) {
      const auto& handoff = *platform_handoff_counters_;
      out << ",\"acpi_pm_timer_reads_since_exit_boot_services\":" << hal.acpi_pm_timer_reads - handoff.pm_reads
          << ",\"hpet_mmio_reads_since_exit_boot_services\":" << hpet_reads - handoff.hpet_reads;
    }
    out << '}';
  }

  void write_pci_config_evidence(std::ostream& out) const {
    const auto& pci = board_->pci_config_evidence();
    const auto& attempts = board_->pci_config_write_attempts_by_device();
    out << ",\"pci_config_write_attempts_by_device\":{\"gpu\":" << attempts[0]
        << ",\"nvme\":" << attempts[1] << ",\"xhci\":" << attempts[2] << ",\"other\":" << attempts[3] << '}'
        << ",\"pci_config_write_attempts_crash_capture\":"
        << (board_->pci_config_write_journal_attached() ? "true" : "false")
        << ",\"pci_config\":{\"selector_writes\":" << pci.selector_writes
        << ",\"data_reads\":" << pci.data_reads
        << ",\"pci_bus_scan_attempts\":" << pci.bus_scan_attempts
        << ",\"write_attempts\":" << pci.write_attempts
        << ",\"writes_routed\":" << pci.writes_routed
        << ",\"writes_rejected\":" << pci.writes_rejected
        << ",\"ecam_reads\":" << pci.ecam_reads
        << ",\"ecam_write_attempts\":" << pci.ecam_write_attempts
        << ",\"ecam_writes_routed\":" << pci.ecam_writes_routed
        << ",\"ecam_writes_rejected\":" << pci.ecam_writes_rejected
        << ",\"malformed\":" << pci.malformed
        << ",\"selector_disabled\":" << pci.selector_disabled
        << ",\"absent_function\":" << pci.absent_function
        << ",\"read_only\":" << pci.read_only;
    if (platform_handoff_counters_) {
      const auto& handoff = *platform_handoff_counters_;
      out << ",\"pci_bus_scan_attempts_since_exit_boot_services\":" << pci.bus_scan_attempts - handoff.pci_scans
          << ",\"write_attempts_since_exit_boot_services\":" << pci.write_attempts - handoff.pci_write_attempts;
    }
    const auto access = [&](const char* name, const auto& event) {
      out << ",\"" << name << "\":";
      if (!event) {
        out << "null";
        return;
      }
      out << "{\"transport\":\"" << (event->mmio_address ? "ecam" : "cf8-cfc")
          << "\",\"selector\":" << event->selector << ",\"port\":" << event->port
          << ",\"register_offset\":" << event->register_offset
          << ",\"mmio_address\":" << event->mmio_address
          << ",\"width\":" << event->width << ",\"value\":" << event->value << '}';
    };
    access("first_data_read", pci.first_data_read);
    access("first_write_attempt", pci.first_write_attempt);
    access("first_write_routed", pci.first_write_routed);
    access("first_write_rejected", pci.first_write_rejected);
    access("first_ecam_read", pci.first_ecam_read);
    access("first_ecam_write", pci.first_ecam_write);
    out << '}';
  }

  void write_windows_boot_stage(std::ostream& out) const {
    const auto* stage = windows_boot_.ready() ? "windows_userspace" :
        !uefi_firmware_ ? "untracked" : uefi_firmware_->evidence().exited ? "post_uefi" : "firmware";
    out << ",\"windows_boot\":{\"stage\":\"" << stage << '"';
    if (windows_boot_.ready())
      out << ",\"build\":" << windows_boot_.build_number()
          << ",\"processor_id\":" << windows_boot_.processor_id()
          << ",\"user_cr3\":" << windows_boot_.user_cr3()
          << ",\"processor_steps_at_detection\":" << windows_boot_.first_userspace_step();
    out << '}';
  }

  void write_windows_boot(std::ostream& out,bool detailed) const {
    write_windows_boot_stage(out);
    out << ",\"flight_recorder\":";
    black_box_.write_json(out,detailed);
    out << ",\"flight_recorder_sampler_errors\":" << black_box_sampler_errors_;
    if(black_box_capture_){
      out << ",\"flight_recorder_last_capture\":";
      write_windows_bugcheck_json(out,*black_box_capture_);
    }
    out << ",\"windows_user_exceptions\":";
    user_exceptions_.write_json(out);
    out << ",\"windows_service_failures\":";
    service_failures_.write_json(out, kWatchedServiceStatus);
    out << ",\"session_timeline\":";
    timeline_.write_json(out);
    if (uefi_firmware_ && uefi_firmware_->evidence().exited) {
      // Both objects describe one immutable capture. The legacy projection
      // does not invoke the old firmware reader or perform a second page walk.
      const auto capture = windows_bugcheck_capture();
      if (!cached_pnp_ || cached_pnp_identity_ns_ != capture.captured_monotonic_ns ||
          cached_pnp_restarts_ != restarts_) {
        WindowsPnpProbe probe;
        if (capture.identity_verified && capture.quiescent) {
          board_->inspect_started_processors_with_id([&](const auto& cpu,unsigned id) {
            if (id != capture.processor_id) return false;
            probe = capture_windows_pnp_probe(cpu,capture,true);
            probe.session_steps=session_steps();
            return true;
          });
        }
        cached_pnp_=std::move(probe);
        cached_pnp_identity_ns_=capture.captured_monotonic_ns;
        cached_pnp_restarts_=restarts_;
      }
      out << ",\"windows_pnp\":";
      write_windows_pnp_json(out,*cached_pnp_);
      out << ",\"windows_halt\":";
      write_windows_bugcheck_legacy_json(out, capture);
      out << ",\"windows_bugcheck\":";
      write_windows_bugcheck_json(out, capture);
    }
  }

  struct EngineWindowRoutes {
    std::uint64_t arm64_steps, interpreter_decoded_steps, interpreter_projected_steps, rep_elements, rep_bytes;
    EngineWindowRoutes operator-(const EngineWindowRoutes& before) const noexcept {
      return {arm64_steps - before.arm64_steps, interpreter_decoded_steps - before.interpreter_decoded_steps,
              interpreter_projected_steps - before.interpreter_projected_steps, rep_elements - before.rep_elements,
              rep_bytes - before.rep_bytes};
    }
  };
  EngineWindowRoutes engine_routes() const noexcept {
    const auto execution = board_->cpu_execution_totals();
    const auto& boot = pc_.boot_acceleration();
    return {execution.ether_steps, execution.interpreter_decoded_steps, execution.interpreter_projected_steps,
            boot.rep_elements + board_->secondary_rep_elements(), boot.bytes + board_->secondary_rep_bytes()};
  }
  std::optional<Step> pending_fault(bool retry) {
    if (!pc_.host_error.empty()) return Step::Fault;
    if (!board_->faulted_cpu() && !pc_.cpu.fault) return std::nullopt;
    const auto& ram = pc_.cpu.memory;
    if (!ram.compact_writes_enabled() || !board_->has_memory_budget_fault()) return Step::Fault;
    // The CPU rolled back the failed instruction. Wait for a larger usable
    // budget before clearing its fault and retrying that same instruction.
    const auto budget = ram.budget_bytes();
    const auto headroom = budget - std::min(budget, ram.allocated_bytes());
    if (retry && ram_wait_headroom_ && headroom > *ram_wait_headroom_) {
      board_->clear_memory_budget_fault();
      ram_wait_headroom_.reset();
      return std::nullopt;
    }
    if (!ram_wait_headroom_) {
      ram_wait_headroom_ = headroom;
      if (!spill_.file) {
        ++ram_wait_compaction_attempts_;
        const auto before = ram.allocated_bytes();
        pc_.cpu.memory.compact_repeating_pages(256);
        ram_wait_compaction_bytes_ += before - std::min(before, ram.allocated_bytes());
      }
    }
    return Step::WaitingRam;
  }
  static constexpr auto kRamReclaimWindow = std::chrono::milliseconds(3);
  static constexpr auto kRamPrepareWindow = std::chrono::microseconds(750);
  static constexpr std::size_t kPrimeCleanReservePages = (32 * 1024 * 1024) / cosmic_pc::SparseRam::kPageSize;

  static bool high_ram_profile(std::uint64_t physical) noexcept {
    return physical > cosmic_pc::PcMachine::kLegacyPhysicalLimit;
  }

  static std::uint64_t resident_limit(std::uint64_t physical) noexcept {
    return std::min(physical, high_ram_profile(physical) ? kPrimeResidentCeilingBytes : kMaxResidentBytes);
  }

  std::uint64_t additional_batch_steps() const noexcept {
    // Existing operators already contribute to their original columns.
    const auto d = board_->laplace_dispatch_totals();
    // Projected steps include ordered laws. The final scalar rounds and
    // translated blocks already have their own retirement counters.
    return d.projected_law_steps + d.routes[cosmic_pc::LaplaceDispatch::Packed].steps + d.extra_counters +
           d.secondary_copies + board_->ram_lane_stats().rep_elements +
           d.control.work[cosmic_pc::LaplaceGovernor::Series].steps;
  }
  static std::string laplace_dispatch_json(const cosmic_pc::LaplaceDispatch::Stats& d) {
    using D = cosmic_pc::LaplaceDispatch;
    static constexpr const char* paths[] = {"boot", "secondary", "lane"};
    static constexpr const char* routes[] = {"counter", "packed", "memory", "ether", "registers"};
    static_assert(sizeof(paths) / sizeof(*paths) == D::Paths && sizeof(routes) / sizeof(*routes) == D::Count);
    std::ostringstream o;
    o << "{\"scope\":\"directed_candidates\",\"reranked\":" << d.reranked
      << ",\"trials\":" << d.trials << ",\"fallback\":" << d.fallback
      << ",\"missed_handoffs\":" << d.missed_handoffs << ",\"avoided_handoffs\":" << d.avoided_handoffs
      << ",\"cached_declines\":" << d.cached_declines << ",\"secondary_copy_steps\":" << d.secondary_copies
      << ",\"sized_rep_batches\":" << d.sized_rep_batches << ",\"sized_rep_elements\":" << d.sized_rep_elements
      << ",\"lane_fill_bytes\":" << d.lane_fill_bytes
      << ",\"projected_law_steps\":" << d.projected_law_steps << ",\"dual_limit_steps\":" << d.dual_limit_steps
      << ",\"extra_counter_steps\":" << d.extra_counters << ",\"paths\":{";
    for (unsigned i = 0; i < D::Paths; ++i)
      o << (i ? "," : "") << '"' << paths[i] << "\":{\"decisions\":" << d.decisions[i]
        << ",\"steps\":" << d.retired[i] << "}";
    o << "},\"routes\":{";
    for (unsigned i = 0; i < D::Count; ++i) {
      const auto& a = d.routes[i];
      o << (i ? "," : "") << '"' << routes[i] << "\":{\"attempts\":" << a.attempts
        << ",\"hits\":" << a.hits << ",\"steps\":" << a.steps << ",\"deferred\":" << a.deferred
        << ",\"samples\":" << a.samples << ",\"sample_ns\":" << a.ns
        << ",\"sample_steps\":" << a.measured_steps << "}";
    }
    using G = cosmic_pc::LaplaceGovernor;
    const auto& g = d.control;
    const auto& s = g.series;
    o << "},\"series\":{\"learned\":" << s.learned << ",\"compiled\":" << s.compiled
      << ",\"reused\":" << s.reused << ",\"rechecked\":" << s.rechecked << ",\"guards\":" << s.guards
      << ",\"mulx\":" << s.products << ",\"adx\":" << s.adx << ",\"sha\":" << s.sha
      << ",\"simd\":" << s.vectors << ",\"other\":" << s.other
      << ",\"read_bytes\":" << s.reads << ",\"written_bytes\":" << s.writes
      << ",\"boot\":" << s.paths[D::Boot] << ",\"secondary\":" << s.paths[D::Secondary]
      << ",\"lane\":" << s.paths[D::Lane] << ",\"cpl0\":" << s.rings[0] << ",\"cpl3\":" << s.rings[1]
      << ",\"eligible_sites\":" << s.eligible_sites
      << ",\"predictions\":" << s.predictions
      << ",\"deferred_once\":" << s.deferred_once
      << ",\"feedbacks\":" << s.feedbacks
      << ",\"trained\":" << s.trained
      << ",\"recovered_delays\":" << s.recovered_delays
      << ",\"extended_steps\":" << s.extended_steps
      << ",\"fp_declines\":" << s.fp_declines
      << ",\"folds\":" << s.folds
      << ",\"fold_steps\":" << s.fold_steps
      << ",\"fold_outputs\":" << s.fold_outputs
      << ",\"fold_xors\":" << s.fold_xors;
    // Invocation counters overlap the competitive routes. They are not
    // additional guest retirements or a claim of avoided work.
    o << "},\"governor\":{\"scope\":\"operator_calls_including_nested\",\"operators\":{";
    for (unsigned i = 0; i < G::Works; ++i) {
      const auto& m = g.work[i];
      o << (i ? "," : "") << '"' << G::names[i] << "\":{\"attempts\":" << m.attempts
        << ",\"hits\":" << m.hits << ",\"steps\":" << m.steps << ",\"deferred\":" << m.deferred << "}";
    }
    o << "},\"cold_skips\":" << g.cold_skips << ",\"probes\":" << g.probes
      << ",\"recovered\":" << g.recovered << ",\"simd_extra\":" << g.simd_extra
      << ",\"codec_priority\":" << g.codec_priority << ",\"codec_decodes\":" << g.codec_decodes
      << ",\"lane_retries\":" << g.lane_retries << ",\"lane_reentries\":" << g.lane_reentries
      << ",\"pressure\":" << g.pressure << ",\"bus_limits\":" << g.bus_limits
      << ",\"io_slices\":" << g.io_slices << ",\"io_commands\":" << g.io_commands
      << ",\"io_backlog\":" << g.io_backlog << ",\"io_limits\":" << g.io_limits
      << ",\"io_stalls\":" << g.io_stalls
      << ",\"reuse_hits\":" << g.reuse_hits << ",\"reuse_bytes\":" << g.reuse_bytes
      << ",\"reuse_stores\":" << g.reuse_stores
      << ",\"windows\":" << g.windows << ",\"overruns\":" << g.overruns
      << ",\"split_windows\":" << g.split_windows << ",\"early_polls\":" << g.early_polls;
    o << "},\"early_laws\":" << d.early_laws << ",\"scalar_samples\":{";
    for (unsigned i = 0; i < cosmic_pc::retirement::size; ++i) {
      const auto& a = d.scalar[i];
      o << (i ? "," : "") << '"' << cosmic_pc::retirement::ids[i] << "\":{\"samples\":" << a.samples
        << ",\"ns\":" << a.ns << ",\"slow\":" << a.slow << "}";
    }
    return o.str() + "}}";
  }
  static std::string laplace_codec_json(const cosmic_pc::Cpu::LaplaceCodecStats& c) {
    std::ostringstream o;
    o << "{\"sampled\":" << c.sampled << ",\"long_calls\":" << c.long_calls << ",\"evaluated\":" << c.evaluated
      << ",\"lane_samples\":" << c.lane_samples
      << ",\"matched\":" << c.matched << ",\"unsafe\":" << c.unsafe << ",\"gates\":" << c.gates
      << ",\"xpress\":" << c.xpress << ",\"lzx\":" << c.lzx << ",\"lzms\":" << c.lzms
      << ",\"wim_entries\":" << c.wim_entries
      << ",\"wim_blocks\":" << c.wim_blocks
      << ",\"wim_bytes\":" << c.wim_bytes
      << ",\"wim_partial_blocks\":" << c.wim_partial_blocks
      << ",\"wim_partial_bytes\":" << c.wim_partial_bytes
      << ",\"wim_reused\":" << c.wim_reused
      << ",\"wim_reused_bytes\":" << c.wim_reused_bytes
      << ",\"wim_stores\":" << c.wim_stores
      << ",\"wim_observed\":" << c.wim_observed
      << ",\"wim_confirmed\":" << c.wim_confirmed
      << ",\"wim_verified\":" << c.wim_verified
      << ",\"wim_misses\":" << c.wim_misses
      << ",\"wim_declined\":" << c.wim_declined
      << ",\"wim_code_misses\":" << c.wim_code_misses
      << ",\"wim_invalidated\":" << c.wim_invalidated
      << ",\"wim_saved_steps\":" << c.wim_saved_steps
      << ",\"wim_lane\":" << c.wim_lane
      << ",\"takeovers\":" << c.takeovers
      << ",\"takeover_bytes\":" << c.takeover_bytes << ",\"saved_steps\":" << c.saved_steps
      << ",\"verified\":" << c.verified << ",\"mismatches\":" << c.mismatches
      << ",\"declined\":" << c.declined << ",\"released\":" << c.released << '}';
    return o.str();
  }

  static std::uint64_t resident_budget(RamProfile profile) noexcept {
    if (!profile.resident_ceiling && !high_ram_profile(profile.physical_bytes)) return profile.backing_bytes;
    return std::min<std::uint64_t>(profile.backing_bytes,resident_ceiling_for(profile));
  }

  static std::uint64_t resident_ceiling_for(RamProfile profile) noexcept {
    const auto maximum = resident_limit(profile.physical_bytes);
    return profile.resident_ceiling ? std::min(maximum,page_floor(profile.resident_ceiling)) : maximum;
  }

  static std::uint64_t page_floor(std::uint64_t bytes) noexcept {
    constexpr auto page = cosmic_pc::MemoryFabric::kPageSize;
    return bytes / page * page;
  }

  static std::uint64_t prime_reserve(std::uint64_t surplus, std::uint64_t threshold) noexcept {
    constexpr std::uint64_t pressure_reserve_max = 256ULL << 20;
    const auto pressure_reserve = std::clamp(threshold / 2, kMinResidentBytes, pressure_reserve_max);
    return std::max(surplus / 4, pressure_reserve);
  }

  struct RamPressure {
    struct Latency {
      std::chrono::steady_clock::time_point sampled_at{};
      std::optional<std::chrono::steady_clock::duration> first_release_batch, target_applied;
      std::uint64_t first_released_bytes = 0;
    } latency;
    struct Preparation {
      std::uint64_t checks = 0;
      std::uint64_t batches = 0, backed_pages = 0, failures = 0, overruns = 0;
      std::uint64_t compact_up_to_2k = 0, compact_up_to_3k = 0, dense_pages = 0, released_bytes = 0;
      std::uint64_t empty_batches = 0;
      std::uint64_t skipped_no_backing = 0, skipped_non_prime = 0, skipped_no_target = 0;
      std::uint64_t skipped_low_memory = 0, skipped_adjustment = 0;
      std::uint64_t skipped_below_threshold = 0, skipped_reserve_ready = 0;
      // Snapshot of the most recent eligibility check, not live memory totals.
      std::uint64_t goal_pages = 0, clean_pages_before = 0, clean_pages_after = 0, deficit_pages = 0;
      std::uint64_t threshold_bytes = 0, resident_bytes_at_check = 0;
      const char* last_reason = "not-checked";
      std::chrono::steady_clock::duration max_time{}, last_time{}, total_time{};
    } preparation;
    std::uint64_t target = 0, ceiling = 0;
    std::uint64_t available = 0, threshold = 0, reserve = 0;
    bool low_memory = false;
    bool background_trim = false;
    cosmic_pc::SparseRam::BudgetAdjustment status = cosmic_pc::SparseRam::BudgetAdjustment::Applied;
    std::string error;
    std::chrono::steady_clock::duration maintenance_time{}, last_maintenance{}, max_maintenance{};
    std::uint64_t maintenance_batches = 0, reclaimed_bytes = 0, encode_ns = 0;
    std::uint64_t last_released_bytes = 0, released_bytes = 0, released_within_window = 0;
  };

  struct SpillInfo {
    AndroidRamBacking* file = nullptr; // Owned by the same PcMachine's MemoryFabric.
    std::uint64_t limit = 0;
    std::string state = "disabled";
    std::string detail;
  };

  static SpillInfo configure_spill(cosmic_pc::PcMachine& pc, const std::filesystem::path& directory,
                                  bool defer_pressure_packing = false) {
    SpillInfo info;
    auto& memory = pc.cpu.memory;
    // Runtime seed selection has already initialized a fresh fabric before
    // firmware loading: never reset it here. With a folder it still gets a
    // backing file, or a phone with little free RAM stops the machine
    // ("additional backing capacity is required").
    if (memory.seeded_field()) {
      if (directory.empty()) return info;
      return attach_spill(memory, directory, defer_pressure_packing);
    }
    if constexpr (kSeededEtherBuild && !kQramPackedBuild) {
      initialize_ether_boot_field(memory);
      return info;
    }
    if (directory.empty()) {
      memory.enable_compact_writes();
      return info;
    }
    if (!high_ram_profile(memory.size()) && memory.budget_bytes() >= memory.size()) return info;
    return attach_spill(memory, directory, defer_pressure_packing);
  }

  static SpillInfo attach_spill(cosmic_pc::MemoryFabric& memory, const std::filesystem::path& directory,
                                bool defer_pressure_packing) {
    SpillInfo info;
    const auto packed = high_ram_profile(memory.size());
    info.limit = std::min(AndroidRamBacking::spill_budget(directory), memory.size());
    if (!info.limit) {
      info.state = "unavailable";
      info.detail = "No hay espacio disponible para el respaldo temporal de RAM.";
      return info;
    }
    try {
      auto file = std::make_unique<AndroidRamBacking>(directory, memory.size(), info.limit, packed,
                                                      defer_pressure_packing, packed && defer_pressure_packing);
      auto* file_stats = file.get();
      using CachePolicy = cosmic_pc::SparseRam::BackingCachePolicy;
      if (packed) memory.attach_page_backing(std::move(file), CachePolicy::Adaptive, kPrimeCleanReservePages);
      else memory.attach_page_backing(std::move(file), CachePolicy::Fixed);
      info.file = file_stats;
      info.state = "file";
    } catch (const std::exception& error) {
      info.state = "unavailable";
      info.detail = error.what();
      info.limit = 0;
    }
    return info;
  }

  static const char* reported_ram_backend(const cosmic_pc::MemoryFabric& memory) noexcept {
    return kQramPackedBuild && memory.seeded_field() ? "qram-seeded" : memory.backend_name();
  }

  static void write_ram_profile(std::ostream& out, const cosmic_pc::PcMachine& pc,
                                const SpillInfo& spill, const RamPressure* pressure = nullptr,
                                std::uint64_t ceiling = 0) {
    const auto metrics = pc.cpu.memory.metrics();
    const auto access_pressure = pc.cpu.memory.pressure_metrics();
    const auto compaction = pc.ram_compaction_stats();
    const auto codec = spill.file ? spill.file->codec_stats() : AndroidRamBacking::CodecStats{};
    const auto connector_reads = pc.cpu.memory.connector_reads();
    const auto field_writes = pc.cpu.memory.write_field_stats();
    const auto range_rules = pc.cpu.memory.range_rule_stats();
    const auto deferred = spill.file ? spill.file->staging_stats() : AndroidRamBacking::StagingStats{};
    const auto usable = pc.usable_ram_bytes();
    const auto resident_cap = std::min(usable, metrics.budget_bytes);
    const auto raw_backing_capacity = resident_cap + std::min(usable - resident_cap, spill.limit);
    using Adjustment = cosmic_pc::SparseRam::BudgetAdjustment;
    out << "{\"address_space_bytes\":" << pc.cpu.memory.size()
        << ",\"memory_backend\":" << cosmic_pc::PcMachine::quote(reported_ram_backend(pc.cpu.memory))
        << ",\"field_seeded\":" << (pc.cpu.memory.seeded_field() ? "true" : "false")
        << ",\"field_writes\":" << (pc.cpu.memory.field_writes() ? "true" : "false")
        << ",\"field_write_compacted_pages\":" << field_writes.compacted_pages
        << ",\"field_write_coefficient_pages\":" << field_writes.coefficient_pages
        << ",\"field_write_saved_bytes\":" << field_writes.saved_bytes
        << ",\"range_rules\":{\"uniform_pages_promoted\":" << range_rules.uniform_pages_promoted
        << ",\"partial_uniform_redundant_bytes\":" << range_rules.partial_uniform_redundant_bytes
        << ",\"zero_suffix_rule_bytes\":" << range_rules.zero_suffix_rule_bytes
        << ",\"zero_suffix_rule_pages\":" << range_rules.zero_suffix_rule_pages
        << ",\"periodic_compactions\":" << range_rules.periodic_compactions
        << ",\"periodic_saved_metadata_bytes\":" << range_rules.periodic_saved_metadata_bytes
        << ",\"range_metadata_bytes\":" << range_rules.range_metadata_bytes << '}'
        << ",\"field_seed\":" << pc.cpu.memory.field_seed()
        << ",\"field_boot_zero_bytes\":" << pc.cpu.memory.field_zero_prefix_bytes()
        << ",\"compact_writes\":" << (pc.cpu.memory.compact_writes_enabled() ? "true" : "false")
        << ",\"compact_store_max_bytes\":" << (pc.cpu.memory.compact_writes_enabled()
            ? cosmic_pc::EtherStateRam::kCompactStoreBytes : 0)
        << ",\"compact_store_64b\":" << field_writes.compact_store_64b
        << ",\"extended_compact_store_bytes\":" << field_writes.extended_compact_store_bytes
        << ",\"quantum_state_bytes\":" << pc.cpu.memory.quantum_state_bytes()
        << ",\"usable_bytes\":" << usable;
    write_ram_transport_fields(out, pc.cpu.memory);
    out << ",\"ram_clock_hz\":" << PcMotherboardC06::kRamClockHz
        << ",\"resident_ceiling_bytes\":" << (pressure ? pressure->ceiling :
            ceiling ? ceiling : resident_limit(pc.cpu.memory.size()))
        << ",\"resident_budget_bytes\":" << metrics.budget_bytes
        << ",\"backing_budget_bytes\":" << metrics.budget_bytes
        << ",\"raw_backing_capacity_bytes\":" << raw_backing_capacity
        << ",\"resident_policy\":\""
        << (high_ram_profile(pc.cpu.memory.size())
            ? ((kSeededEtherBuild || kQramPackedBuild) ? "android-headroom" : "prime-fixed-working-set")
            : "android-half-surplus") << "\""
        << ",\"resident_bytes\":" << metrics.allocated_bytes
        << ",\"resident_payload_bytes\":" << metrics.allocated_bytes
        << ",\"resident_cache_bytes\":" << metrics.backing_cache_bytes
        << ",\"resident_working_set_bytes\":" << metrics.allocated_bytes + metrics.backing_cache_bytes
        << ",\"resident_dense_pages\":" << metrics.allocated_pages
        << ",\"iso_reference_pages\":" << pc.cpu.memory.media_reference_pages()
        << ",\"iso_reference_bytes\":" << pc.cpu.memory.media_reference_pages() * cosmic_pc::MemoryFabric::kPageSize;
    if constexpr (cosmic_pc::MemoryFabric::kUsesStateRam) {
      out << ",\"populated_virtual_bytes\":"
          << metrics.page_state_vectors * std::uint64_t(cosmic_pc::MemoryFabric::kPageSize);
    }
    if constexpr (kQramPackedBuild) {
      const auto reads = pc.cpu.memory.media_read_stats();
      out << ",\"iso_reference_cache_hits\":" << reads.hits
          << ",\"iso_reference_cache_misses\":" << reads.misses
          << ",\"iso_reference_source_reads\":" << reads.source_reads;
      const auto copies = pc.cpu.memory.media_copy_stats();
      out << ",\"iso_copy_pages_recovered\":" << copies.pages_recovered
          << ",\"iso_copy_payload_released_bytes\":" << copies.payload_released;
    }
    out << ",\"ether_block_pages\":" << pc.cpu.memory.connector_pages()
        << ",\"ether_block_payload_bytes\":" << pc.cpu.memory.connector_payload_bytes()
        << ",\"ether_connector_reads\":{\"seed\":" << connector_reads.seed
        << ",\"literal\":" << connector_reads.literal << ",\"cache_hits\":" << connector_reads.cache_hits
        << ",\"shared_hits\":" << connector_reads.shared_hits << ",\"decodes\":" << connector_reads.decodes
        << ",\"indexed\":" << connector_reads.indexed
        << ",\"field\":" << connector_reads.field
        << ",\"materialized_bytes\":" << connector_reads.materialized_bytes
        << ",\"elapsed_ns\":" << connector_reads.elapsed_ns << '}'
        << ",\"resident_metadata_bytes\":" << metrics.metadata_bytes
        << ",\"spilled_pages\":" << metrics.spilled_pages
        << ",\"page_state_vectors\":" << metrics.page_state_vectors
        << ",\"pages_per_state_vector\":"
        << (cosmic_pc::MemoryFabric::kUsesStateRam ? 1 : cosmic_pc::SparseRam::kPagesPerTable)
        << ",\"pattern_pages\":" << metrics.pattern_pages
        << ",\"sparse_word_pages\":" << metrics.sparse_word_pages
        << ",\"pattern_delta_pages\":" << metrics.pattern_delta_pages
        << ",\"pattern_delta_bytes\":" << metrics.pattern_delta_bytes
        << ",\"compaction_passes\":" << compaction.passes
        << ",\"compaction_pages_scanned\":" << compaction.pages_scanned
        << ",\"compaction_pages\":" << compaction.pages_compacted
        << ",\"compaction_interval_steps\":" << compaction.interval_steps
        // These cumulative durations overlap; they are not additive parts of
        // elapsed session time. See docs/ram-pressure-cycles.md for scopes.
        << ",\"access_pressure\":{\"schema_version\":1"
        << ",\"forced_reclaims\":" << access_pressure.forced_reclaims
        << ",\"forced_failures\":" << access_pressure.forced_failures
        << ",\"requested_pages\":" << access_pressure.requested_pages
        << ",\"reclaimed_bytes\":" << access_pressure.reclaimed_bytes
        << ",\"forced_reclaim_ns\":" << access_pressure.forced_reclaim_ns
        << ",\"forced_reclaim_max_ns\":" << access_pressure.forced_reclaim_max_ns
        << ",\"selection_ns\":" << access_pressure.selection_ns
        << ",\"compact_attempts\":" << access_pressure.compact_attempts
        << ",\"compacted_pages\":" << access_pressure.compacted_pages
        << ",\"compact_ns\":" << access_pressure.compact_ns
        << ",\"spilled_pages\":" << access_pressure.spilled_pages
        << ",\"spill_ns\":" << access_pressure.spill_ns
        << ",\"clean_reclaims\":" << access_pressure.clean_reclaims
        << ",\"write_promotion_attempts\":" << access_pressure.write_promotion_attempts
        << ",\"write_promotions\":" << access_pressure.write_promotions
        << ",\"write_promotion_ns\":" << access_pressure.write_promotion_ns
        << ",\"backing_read_attempts\":" << access_pressure.backing_read_attempts
        << ",\"backing_read_failures\":" << access_pressure.backing_read_failures
        << ",\"backing_timing_enabled\":" << (access_pressure.backing_timing_enabled ? "true" : "false")
        << ",\"backing_timed_attempts\":" << access_pressure.backing_timed_attempts
        << ",\"backing_read_ns\":" << access_pressure.backing_read_ns
        << ",\"backing_read_max_ns\":" << access_pressure.backing_read_max_ns
        << ",\"backing_lock_wait_ns\":" << access_pressure.backing_lock_wait_ns << '}';
    if (pressure && pressure->target) {
      const auto status = pressure->status == Adjustment::Applied ? "applied" :
                          pressure->status == Adjustment::Reclaiming ? "reclaiming" : "blocked";
      out << ",\"pressure_target_bytes\":" << pressure->target
          << ",\"pressure_status\":" << cosmic_pc::PcMachine::quote(status)
          << ",\"pressure_host_available_bytes\":" << pressure->available
          << ",\"pressure_host_threshold_bytes\":" << pressure->threshold
          << ",\"pressure_host_reserve_bytes\":" << pressure->reserve
          << ",\"pressure_background_trim\":" << (pressure->background_trim ? "true" : "false")
          << ",\"android_low_memory\":" << (pressure->low_memory ? "true" : "false")
          << ",\"pressure_error\":" << cosmic_pc::PcMachine::quote(pressure->error)
          << ",\"pressure_maintenance_us\":"
          << std::chrono::duration_cast<std::chrono::microseconds>(pressure->maintenance_time).count()
          << ",\"pressure_maintenance_target_us\":"
          << std::chrono::duration_cast<std::chrono::microseconds>(kRamReclaimWindow).count()
          << ",\"pressure_last_maintenance_us\":"
          << std::chrono::duration_cast<std::chrono::microseconds>(pressure->last_maintenance).count()
          << ",\"pressure_max_maintenance_us\":"
          << std::chrono::duration_cast<std::chrono::microseconds>(pressure->max_maintenance).count()
          << ",\"pressure_maintenance_batches\":" << pressure->maintenance_batches
          << ",\"pressure_spill_encode_ns\":" << pressure->encode_ns
          << ",\"pressure_reclaimed_bytes\":" << pressure->reclaimed_bytes
          << ",\"pressure_last_released_resident_bytes\":" << pressure->last_released_bytes
          << ",\"pressure_released_resident_bytes\":" << pressure->released_bytes
          << ",\"pressure_within_window_released_bytes\":" << pressure->released_within_window
          << ",\"pressure_first_released_bytes\":" << pressure->latency.first_released_bytes
          << ",\"pressure_first_release_batch_us\":";
      if (const auto time = pressure->latency.first_release_batch)
        out << std::chrono::duration_cast<std::chrono::microseconds>(*time).count();
      else out << "null";
      out << ",\"pressure_target_applied_us\":";
      if (const auto time = pressure->latency.target_applied)
        out << std::chrono::duration_cast<std::chrono::microseconds>(*time).count();
      else out << "null";
      out << ",\"reclaim_preparation\":{\"batches\":" << pressure->preparation.batches
          << ",\"checks\":" << pressure->preparation.checks
          << ",\"last_reason\":" << cosmic_pc::PcMachine::quote(pressure->preparation.last_reason)
          << ",\"goal_pages\":" << pressure->preparation.goal_pages
          << ",\"clean_pages_before\":" << pressure->preparation.clean_pages_before
          << ",\"clean_pages_after\":" << pressure->preparation.clean_pages_after
          << ",\"deficit_pages\":" << pressure->preparation.deficit_pages
          << ",\"threshold_bytes\":" << pressure->preparation.threshold_bytes
          << ",\"resident_bytes_at_check\":" << pressure->preparation.resident_bytes_at_check
          << ",\"skipped_no_backing\":" << pressure->preparation.skipped_no_backing
          << ",\"skipped_non_prime\":" << pressure->preparation.skipped_non_prime
          << ",\"skipped_no_target\":" << pressure->preparation.skipped_no_target
          << ",\"skipped_low_memory\":" << pressure->preparation.skipped_low_memory
          << ",\"skipped_adjustment\":" << pressure->preparation.skipped_adjustment
          << ",\"skipped_below_threshold\":" << pressure->preparation.skipped_below_threshold
          << ",\"skipped_reserve_ready\":" << pressure->preparation.skipped_reserve_ready
          << ",\"backed_pages\":" << pressure->preparation.backed_pages
          << ",\"released_bytes\":" << pressure->preparation.released_bytes
          << ",\"compact_up_to_2k\":" << pressure->preparation.compact_up_to_2k
          << ",\"compact_2k_to_3k\":" << pressure->preparation.compact_up_to_3k
          << ",\"dense_pages\":" << pressure->preparation.dense_pages
          << ",\"failures\":" << pressure->preparation.failures
          << ",\"overruns\":" << pressure->preparation.overruns
          << ",\"empty_batches\":" << pressure->preparation.empty_batches
          << ",\"total_us\":"
          << std::chrono::duration_cast<std::chrono::microseconds>(pressure->preparation.total_time).count()
          << ",\"last_us\":"
          << std::chrono::duration_cast<std::chrono::microseconds>(pressure->preparation.last_time).count()
          << ",\"window_us\":"
          << std::chrono::duration_cast<std::chrono::microseconds>(kRamPrepareWindow).count()
          << ",\"max_us\":"
          << std::chrono::duration_cast<std::chrono::microseconds>(pressure->preparation.max_time).count()
          << '}';
    }
    out
        << ",\"spill_mode\":" << cosmic_pc::PcMachine::quote(spill.state)
        << ",\"spill_backend\":" << (spill.file ? "\"qssd-transient\"" : "null")
        << ",\"spill_error\":" << cosmic_pc::PcMachine::quote(spill.detail)
        << ",\"spill_limit_bytes\":" << spill.limit
        << ",\"spilled_bytes\":" << metrics.backing_bytes
        << ",\"spill_file_payload_bytes\":" << (spill.file ? spill.file->file_payload_bytes() : 0)
        << ",\"spill_compression\":" << (spill.file && spill.file->compression_enabled() ? "true" : "false")
        << ",\"spill_packed_pages\":" << (spill.file ? spill.file->packed_pages() : 0)
        << ",\"spill_reads\":" << metrics.backing_reads
        << ",\"spill_writes\":" << metrics.backing_writes
        << ",\"spill_write_calls\":" << (spill.file ? spill.file->write_calls() : 0)
        << ",\"spill_grouped_batches\":" << (spill.file ? spill.file->write_batches() : 0)
        << ",\"spill_grouped_pages\":" << (spill.file ? spill.file->grouped_pages() : 0)
        << ",\"spill_deferred_enabled\":" << (deferred.enabled ? "true" : "false")
        << ",\"spill_deferred_staged_pages\":" << deferred.staged_pages
        << ",\"spill_deferred_pending_pages\":" << deferred.pending_pages
        << ",\"spill_deferred_packed_pages\":" << deferred.packed_pages
        << ",\"spill_deferred_failures\":" << deferred.failures
        << ",\"spill_deferred_yielded_batches\":" << deferred.yielded_batches
        << ",\"spill_deferred_background_encode_ns\":" << deferred.background_encode_ns
        << ",\"spill_deferred_foreground_settled_pages\":" << deferred.foreground_settled_pages
        << ",\"spill_clean_resident_pages\":" << metrics.backing_clean_pages
        << ",\"spill_clean_reclaims\":" << metrics.backing_clean_reclaims
        << ",\"spill_cache_hits\":" << metrics.backing_cache_hits
        << ",\"spill_cache_bytes\":" << metrics.backing_cache_bytes
        << ",\"spill_cache_capacity_bytes\":" << metrics.backing_cache_capacity_bytes
        << ",\"spill_overwrite_pages\":" << metrics.backing_overwrite_pages
        << ",\"spill_read_us\":" << (spill.file ? spill.file->read_us() : 0)
        << ",\"spill_write_us\":" << (spill.file ? spill.file->write_us() : 0)
        << ",\"spill_codec\":{\"encode_attempts\":" << codec.encode_attempts
        << ",\"encode_packed\":" << codec.encode_packed
        << ",\"encode_raw\":" << codec.encode_raw
        << ",\"encode_bypassed\":" << codec.encode_bypassed
        << ",\"encode_sparse\":" << codec.encode_sparse
        << ",\"encode_deflate\":" << codec.encode_deflate
        << ",\"encode_deflate_bypassed\":" << codec.encode_deflate_bypassed
        << ",\"decode_attempts\":" << codec.decode_attempts
        << ",\"decode_sparse\":" << codec.decode_sparse
        << ",\"encode_wall_ns\":" << codec.encode.wall_ns
        << ",\"decode_wall_ns\":" << codec.decode.wall_ns << "}}";
  }

  static bool check_quantum_block(mundo_x::InfiniteSession& session) {
    // check_hardware owns a fresh machine. Its circuit never touches a live guest or disk.
    const std::array<RwGpuQuantumGate, 4> circuit{{
      {RWGPU_GATE_X,0,2,0}, {RWGPU_GATE_H,0,0,0}, {RWGPU_GATE_X,0,2,0}, {RWGPU_GATE_CX,0,0,1}
    }};
    const auto previous = session.epoch();
    if (apply_quantum_block(session, reinterpret_cast<const std::uint8_t*>(circuit.data()),
                            sizeof(circuit)) != RWGPU_OK) return false;
    constexpr auto first = cosmic_pc::PcMachine::kEtherMemoryLogicalByteBase * 8;
    const auto a = std::to_string(first), b = std::to_string(first + 1);
    const auto observed = session.query_batch({{1,{{a,'X'},{b,'X'}}}, {1,{{a,'Z'},{b,'Z'}}}, {1,{{a,'Z'}}}});
    const auto work = session.gate_work_stats();
    return observed.epoch == previous + 1 && observed.values == std::vector<double>{1,1,0} &&
           work.executed_gates == 2 && work.cancelled_gates == 2;
  }

  static PcMotherboardC06::QssdBus select_qssd_bus(bool native_uefi,bool sata_ahci) {
    if (!native_uefi) return PcMotherboardC06::QssdBus::Ide;
    return sata_ahci ? PcMotherboardC06::QssdBus::Ahci : PcMotherboardC06::QssdBus::Nvme;
  }

  static void check_ahci_identify(cosmic_pc::PcMachine& pc,QssdDisk& volume) {
    auto& cpu = pc.cpu;
    constexpr auto port = QssdAhci::initial_bar + 0x100;
    constexpr unsigned list = 0x20000, received_fis = 0x21000, table = 0x22000, identify = 0x23000;
    PcMotherboardC06 board(pc,&volume,{},0,{},nullptr,{},false,{},
                           PcMotherboardC06::CpuClock::Standard,nullptr,{},false,PcMotherboardC06::QssdBus::Ahci);
    const bool selected = cpu.out_hook(0xcf8,4,0x80000004U | (QssdAhci::pci_device << 11)) &&
        cpu.out_hook(0xcfc,2,6);
    if (!selected) throw std::runtime_error("El QSSD no se detectó en PCI AHCI.");
    cpu.memory.fill(list,0,0x4000);
    cpu.write32(list,5U | (1U << 16));
    cpu.write64(list + 8,table);
    cpu.write16(table,0x8027);
    cpu.write8(table + 2,0xec);
    cpu.write64(table + 0x80,identify);
    cpu.write32(table + 0x8c,511);
    cpu.write64(port,list);
    cpu.write64(port + 8,received_fis);
    cpu.write32(port + 0x18,0x11);
    cpu.write32(port + 0x38,1);
    const auto stats = board.attached_qssd_ahci()->evidence();
    if (stats.identifies != 1 || stats.errors || cpu.read32(port + 0x38) ||
        cpu.read64(identify + 100 * 2) != volume.sectors())
      throw std::runtime_error("AHCI no confirmó la capacidad del QSSD.");
  }

  static void check_nvme_identify(cosmic_pc::PcMachine& pc,QssdDisk& volume) {
    auto& cpu = pc.cpu;
    constexpr auto bar = QssdNvme::initial_bar;
    constexpr unsigned asq = 0x20000, acq = 0x21000, identify = 0x22000;
    PcMotherboardC06 board(pc,&volume,{},0,{},nullptr,{},false,{},
                           PcMotherboardC06::CpuClock::Standard,nullptr,{},false,PcMotherboardC06::QssdBus::Nvme);
    const bool selected = cpu.out_hook(0xcf8,4,0x80000004U | (QssdNvme::pci_device << 11)) &&
        cpu.out_hook(0xcfc,2,6);
    if (!selected || !board.attached_qssd_nvme())
      throw std::runtime_error("El QSSD no se detectó en PCI NVMe.");
    cpu.memory.fill(asq,0,0x3000);
    cpu.write8(asq,6);
    cpu.write16(asq + 2,1);
    cpu.write32(asq + 4,1);
    cpu.write64(asq + 24,identify);
    cpu.write32(bar + 0x24,0x10001);
    cpu.write64(bar + 0x28,asq);
    cpu.write64(bar + 0x30,acq);
    cpu.write32(bar + 0x14,0x00460001);
    cpu.write32(bar + 0x1000,1);
    if (cpu.read16(acq + 12) != 1 || cpu.read16(acq + 14) != 1 ||
        cpu.read64(identify) != volume.sectors() || cpu.read8(identify + 99) || cpu.read8(identify + 130) != 9)
      throw std::runtime_error("NVMe no confirmó la capacidad ni el formato del QSSD.");
  }

  static void check_ata_identify(cosmic_pc::PcMachine& pc, QssdDisk& volume) {
    constexpr std::uint16_t code = 0x1000, data = 0x1800;
    constexpr std::uint8_t identify_probe[]{
        0xfa, 0xfc,                        // CLI; CLD
        0xba,0xf6,0x01, 0xb0,0xe0, 0xee, // Select primary master.
        0x42, 0xb0,0xec, 0xee, 0xec,      // Issue IDENTIFY DEVICE and read status.
        0x24,0x89, 0x3c,0x08, 0x75,0x0b, // Require DRQ, no BSY or ERR.
        0xba,0xf0,0x01,                   // DX = ATA data register.
        0xbf,0x00,0x18, 0xb9,0x00,0x01, // DI = data; CX = 256 words.
        0xf3,0x6d,                       // REP INSW from the real ATA device.
        0xf4};                            // Halt; only the full response counts.
    PcMotherboardC06 board(pc, &volume);
    auto& cpu = pc.cpu;
    cpu.reset(0, code);
    cpu.memory.write_block(code, identify_probe, sizeof(identify_probe));
    pc.run(300);
    const auto counts = board.attached_ata()->counters();
    if (cpu.fault || !cpu.halted || counts.identify_data_transfers != 1 ||
        (cpu.read16(data + 83 * 2) & 0xc400U) != 0x4400U ||
        cpu.read64(data + 100 * 2) != volume.sectors())
      throw std::runtime_error("El invitado de prueba no confirmó la capacidad ATA del QSSD.");
  }

  void start_boot_profile() {
    pc_.enable_boot_hotspots();
    pc_.enable_boot_timing();
    boot_profile_.emplace(BootProfile::kDefaultCheckpointSteps);
    boot_profile_->begin(pc_, *board_);
  }

  std::string completed_boot_profile() const {
    std::ostringstream out;
    out << "{\"source\":\"" << source_name() << "\",\"phase\":" << restarts_
        << ",\"session_start_steps\":" << previous_boot_steps_
        << ",\"boot_profile\":";
    boot_profile_->write_json(out, pc_, *board_);
    out << ",\"boot_time_samples\":";
    pc_.boot_timing()->write_json(out);
    out << ",\"boot_code_regions\":";
    pc_.boot_regions()->write_json(out);
    out << ",\"ether_arm64\":";
    write_ether_arm64(out, pc_.cpu);
    out << ",\"ether_jit_totals\":";
    write_ether_jit_totals(out, *board_);
    out << '}';
    return out.str();
  }

  void restart_guest() {
    using Restart = cosmic_pc::PcMachine::GuestRestart;
    switch (pc_.guest_restart()) {
      case Restart::A20Port: last_restart_="port92"; break;
      case Restart::KeyboardController: last_restart_="i8042"; break;
      case Restart::BiosBootstrap: last_restart_="int19"; break;
      case Restart::None: return;
    }
    try {
      flush();
      std::unique_ptr<QssdSystemEsp> candidate;
      auto next = BootSource::Iso;
      if (uefi_firmware_) {
        if (disk_) candidate = uefi_firmware_->select_disk(*disk_);
        if (candidate) next = BootSource::UefiDisk;
        else if (installer_media_) next = usb_installer_ ? BootSource::UefiUsbInstaller : BootSource::UefiNvmeInstaller;
        else throw std::runtime_error("El QSSD perdió el cargador de su partición EFI.");
      } else {
        std::array<std::uint8_t,512> sector{};
        if (!disk_ || !disk_->read(0,1,sector.data()))
          throw std::runtime_error("No se pudo leer el QSSD durante el reinicio.");
        if (sector[510]==0x55 && sector[511]==0xaa &&
            std::any_of(sector.begin(),sector.begin()+440,[](std::uint8_t byte) { return byte!=0; }))
          next = BootSource::Disk;
      }
      if (next==BootSource::Iso && !iso_)
        throw std::runtime_error("El QSSD no contiene un sector de arranque.");
      if (next!=source_ || pc_.cpu.instructions>=65536) rapid_restarts_=0;
      else if (++rapid_restarts_>3)
        throw std::runtime_error("El medio solicitó reinicios repetidos al arrancar.");

      auto completed = boot_profile_ ? std::optional<std::string>(completed_boot_profile()) : std::nullopt;
      if (tpm_ && !tpm_->power_cycle())
        throw std::runtime_error("No se pudo reiniciar el TPM virtual del QSSD.");
      if (next==BootSource::UefiNvmeInstaller || next==BootSource::UefiUsbInstaller) {
        boot_uefi_installer();
      } else if (next==BootSource::UefiDisk) {
        boot_installed_esp(*candidate);
        installed_esp_ = std::move(candidate);
      } else if (next==BootSource::Disk) {
        pc_.mount([this](auto off, auto* into, auto count) {
          return disk_->read_bytes(off,into,count);
        },disk_->bytes(),"raw");
      } else {
        mount_iso();
      }
      source_=next;
      if (next!=BootSource::UefiNvmeInstaller && next!=BootSource::UefiUsbInstaller) board_->set_boot_wim({});
      windows_boot_.reset();
      platform_handoff_counters_.reset();
      if (tpm_) board_->install_firmware_input();
      ++restarts_;
      cached_bugcheck_.reset();
      black_box_capture_.reset();
      // Another boot loads the kernel and ntdll elsewhere. Keep the events.
      board_->watch_user_entry(0);
      user_exception_watch_ = user_exception_watch_checked_ns_ = 0;
      user_exceptions_.note_watch(0, false);
      key_routes_.fill(KeyRoute::None);
      text_visible_=false;
      if (boot_profile_) {
        previous_boot_profile_ = std::move(completed);
        boot_profile_->begin(pc_, *board_);
      }
    } catch (const std::exception& error) { pc_.host_error=error.what(); }
  }
  QssdEfiVolume::Transport qssd_transport() const {
    if (qssd_bus_ == PcMotherboardC06::QssdBus::Ahci) return QssdEfiVolume::Transport::Sata;
    if (qssd_bus_ == PcMotherboardC06::QssdBus::Nvme) return QssdEfiVolume::Transport::Nvme;
    return QssdEfiVolume::Transport::Disk;
  }

  void configure_uefi_firmware(const std::filesystem::path& disk,std::optional<QssdUefiSecureBoot> secure_boot) {
#if defined(PRIME_HAVE_LIBTPMS) && PRIME_HAVE_LIBTPMS
    if constexpr (kQramPackedBuild) {
      tpm_ = std::make_unique<PrimeTpm>(disk.string()+".tpm2");
      if (!tpm_->ready())
        throw std::runtime_error("No se pudo iniciar el estado del TPM virtual del QSSD.");
    }
#endif
    uefi_firmware_ = std::make_unique<QssdUefiEntry>(pc_,disk.string()+".uefi.rqvd",tpm_.get(),std::move(secure_boot));
  }

  void boot_installed_esp(const QssdSystemEsp& installed) {
    auto volume = installed.volume();
    volume.transport = qssd_transport();
    uefi_firmware_->boot(volume);
    attach_immutable_space(false);
  }

  void prepare_install_media(bool accelerate) {
    auto reader=[this,source=iso_](auto off,auto* dst,auto count) {
      if(!source->read(off,dst,count))return false;
      if(wim_media_)wim_media_->observe(off,dst,count);
      return true;
    };
    // Hybrid images already describe their USB layout. Do not substitute a
    // filesystem or change sector addresses used by a bootloader or kernel.
    if (usb_installer_ && iso_->size()%512==0 && iso_->size()>=68*512) {
      auto raw=std::make_unique<QssdInstallerMedia>(iso_->size(),reader,true);
      if (auto esp=QssdSystemEsp::removable(*raw)) {
        installer_media_=std::move(raw);
        usb_esp_=std::move(esp);
        return;
      }
    }
    installer_media_=std::make_unique<QssdInstallerMedia>(iso_->size(),reader);
    // The optional index uses the original ISO address space. An unsupported
    // container, layout, incomplete read or stale identity leaves Windows in charge.
    if(accelerate && iso_->can_reference() && installer_media_->filesystem()) {
      try {
        auto index=std::make_shared<LaplaceWimMedia>();
        if(index->open(installer_media_->files(),[iso=iso_](auto off,auto* dst,auto count) {
              return iso->read_reference(off,dst,count);
            }))wim_media_=std::move(index);
      } catch(const std::exception&) { wim_media_.reset(); }
    }
    // Some optical discs keep the EFI executable only inside El Torito's
    // embedded FAT, separate from the ISO9660/UDF tree. Expose that same ESP.
    if (!installer_media_->filesystem() ||
        !installer_media_->files().find(u"\\EFI\\BOOT\\BOOTX64.EFI")) {
      if (usb_installer_) usb_esp_=QssdSystemEsp::removable(*installer_media_);
      if (!usb_esp_) throw std::runtime_error("Falta EFI/BOOT/BOOTX64.EFI para x86-64 en el medio.");
    }
  }
  void boot_uefi_installer() {
    if (usb_esp_) {
      auto volume=usb_esp_->volume();
      volume.transport=QssdEfiVolume::Transport::Usb3;
      volume.source_media=installer_media_.get();
      uefi_firmware_->boot_usb(volume,disk_.get(),qssd_transport());
      attach_immutable_space(true);
      return;
    }
    uefi_firmware_->boot(*installer_media_,usb_installer_,usb_installer_ ? disk_.get() : nullptr,qssd_transport());
    attach_immutable_space(true);
  }

  // Everything immutable this machine can cite, in one space of Mundo X: the
  // mounted ISO first, so it keeps its own offsets, then the journal of each
  // QSSD. A RAM page then names "this byte of that version of that component"
  // with one number, and neither side copies. Called after every firmware
  // boot, because a boot detaches whatever RAM was citing.
  void attach_immutable_space(bool installer) {
    if constexpr (kQramPackedBuild) {
      const bool iso = kQramIsoReferences && installer && iso_ && iso_->can_reference();
      const bool journals = state_rules_ && qssd_bus_ == PcMotherboardC06::QssdBus::Nvme;
      if (!iso && !journals) return;
      if (!immutable_space_) {
        immutable_space_ = std::make_shared<mundo_x::state::ImmutableSpace>(pc_.mundo.new_authority());
        // The first slot belongs to the ISO whether or not it can be cited:
        // the references the installer path makes are plain ISO offsets.
        const bool citable = kQramIsoReferences && iso_ && iso_->can_reference();
        mundo_x::state::FunctionSource::Read read;
        if (citable) read = [reader = iso_](auto offset,auto* data,auto count) {
          return reader->read_reference(offset,data,count);
        };
        iso_source_ = std::make_shared<mundo_x::state::FunctionSource>(
            pc_.mundo.new_authority(),citable ? iso_->size() : 0,std::move(read));
        immutable_space_->mount(iso_source_);
      }
      cosmic_pc::EtherStateRam::MediaRead peek;
      cosmic_pc::EtherStateRam::MediaIdentity validate;
      if (iso) {
        peek = [reader = iso_,space = immutable_space_,bytes = iso_->size()](auto offset,auto* data,auto count) {
          return offset <= bytes && count <= bytes - offset
              ? reader->diagnostic_read_reference(offset,data,count) : space->read(offset,data,count);
        };
        validate = [reader = iso_] { return reader->identity_unchanged(); };
      }
      if (journals)
        for (auto* disk : {disk_.get(),data_disk_.get()})
          if (disk) if (auto source = disk->immutable_source()) immutable_space_->mount(std::move(source));
      if (!immutable_space_->mounted()) return;
      if (pc_.cpu.memory.attach_readonly_media(immutable_space_->bytes(),
              [space = immutable_space_](auto offset,auto* data,auto count) { return space->read(offset,data,count); },
              std::move(peek),std::move(validate)))
        pc_.cpu.memory.set_immutable_space(immutable_space_);
    }
  }
  void mount_iso() {
    cosmic_pc::PcMachine::Reader reference;
    if ((!kQramPackedBuild || kQramIsoReferences) && iso_->can_reference()) {
      reference = [reader = iso_](auto offset, auto* target, auto count) {
        return reader->read_reference(offset, target, count);
      };
    }
    pc_.mount([reader = iso_](auto offset, auto* target, auto count) {
      return reader->read(offset, target, count);
    }, iso_->size(), "iso", std::move(reference), [reader = iso_] { return reader->identity_unchanged(); });
  }
  class OpticalReader {
   public:
    OpticalReader(int fd, std::uint64_t expected_size, OpticalAccess access=OpticalAccess::Direct) {
      if (fd < 0) throw std::invalid_argument("Selecciona una ISO local.");
      const int mode = ::fcntl(fd, F_GETFL);
      if (mode == -1 || (mode & O_ACCMODE) != O_RDONLY)
        throw std::invalid_argument("El descriptor de la ISO debe ser de solo lectura.");
      const int owned = ::fcntl(fd, F_DUPFD_CLOEXEC, 0);
      if (owned < 0) throw std::system_error(errno, std::generic_category(), "Duplicar ISO");
      fd_ = owned;
      try {
        if (!host_media::readonly_source(fd_,identity_))
          throw std::invalid_argument("Selecciona un archivo ISO o RISO normal, de solo lectura y con tamaño conocido.");
        file_size_ = static_cast<std::uint64_t>(identity_.st_size);
        std::array<std::uint8_t,RisoReader::kSignature.size()> signature{};
        if (!file_size_ || file_size_ > std::uint64_t(std::numeric_limits<off_t>::max()) ||
            (identity_.st_size > 0 && expected_size && expected_size != file_size_) ||
            !read(0, signature.data(), std::min<std::uint64_t>(file_size_,signature.size())))
          throw std::invalid_argument("La ISO necesita un archivo local con tamaño y lectura aleatoria.");
        if (signature == RisoReader::kSignature) {
          riso_ = std::make_unique<RisoReader>(file_size_, [this](auto offset, auto* target, auto count) {
            return read_file(offset, target, count);
          });
        } else if (access == OpticalAccess::EtherConnectors && can_reference()) {
          connectors_.emplace(fd_, file_size_);
        }
      } catch (...) {
        ::close(fd_);
        throw;
      }
    }
    OpticalReader(const OpticalReader&) = delete;
    OpticalReader& operator=(const OpticalReader&) = delete;
    ~OpticalReader() { ::close(fd_); }
    std::uint64_t size() const noexcept { return riso_ ? riso_->size() : file_size_; }
    std::uint64_t file_size() const noexcept { return file_size_; }
    std::uint64_t file_pread_calls() const noexcept { return file_preads_.load(std::memory_order_relaxed); }
    const char* container() const noexcept { return riso_ ? "REISO01" : "raw"; }
    std::uint64_t ether_extents() const noexcept { return connectors_ ? connectors_->extent_count() : 0; }
    bool can_reference() const noexcept {
      return !riso_ && S_ISREG(identity_.st_mode) && identity_.st_size > 0;
    }
    bool identity_unchanged() const noexcept {
      struct stat current {};
      return ::fstat(fd_, &current) == 0 && current.st_dev == identity_.st_dev &&
          current.st_ino == identity_.st_ino && current.st_size == identity_.st_size &&
          current.st_mtim.tv_sec == identity_.st_mtim.tv_sec && current.st_mtim.tv_nsec == identity_.st_mtim.tv_nsec &&
          current.st_ctim.tv_sec == identity_.st_ctim.tv_sec && current.st_ctim.tv_nsec == identity_.st_ctim.tv_nsec;
    }
    bool read_reference(std::uint64_t offset, std::uint8_t* target, std::size_t count) const {
      return identity_unchanged() && read_file(offset, target, count) && identity_unchanged();
    }
    // Dedicated immutable-source path for diagnostic RAM references. Bypass
    // normal ISO/connector caches, cursors and read_time_ accounting. The
    // caller stages the result and publishes it only on complete success.
    // pread can block beyond a cooperative diagnostic sampling budget.
    bool diagnostic_read_reference(std::uint64_t offset, std::uint8_t* target,
                                    std::size_t count) const noexcept {
      if (!can_reference() || count > cosmic_pc::kDiagnosticReadMaxBytes ||
          offset > file_size_ || count > file_size_ - offset || (count && !target)) return false;
      return identity_unchanged() && read_optical_at(fd_,offset,target,count) && identity_unchanged();
    }
    std::uint64_t read_us() const noexcept {
      return std::chrono::duration_cast<std::chrono::microseconds>(read_time_).count();
    }
    bool read(std::uint64_t offset, std::uint8_t* target, std::size_t count) const {
      if (offset > size() || count > size() - offset) return false;
      const auto started = std::chrono::steady_clock::now();
      const bool read_ok = riso_ ? riso_->read(offset, target, count) : read_file(offset, target, count);
      if (read_ok) read_time_ += std::chrono::steady_clock::now() - started;
      return read_ok;
    }
   private:
    bool read_file(std::uint64_t offset, std::uint8_t* target, std::size_t count) const {
      return connectors_ ? connectors_->read(offset, target, count, &file_preads_)
                         : read_optical_at(fd_, offset, target, count, &file_preads_);
    }
    mutable std::atomic<std::uint64_t> file_preads_{0};
    int fd_ = -1;
    struct stat identity_ {};
    std::uint64_t file_size_ = 0;
    std::unique_ptr<RisoReader> riso_;
    std::optional<EtherIsoConnectors> connectors_;
    mutable std::chrono::steady_clock::duration read_time_{};
  };

  const char* source_name() const noexcept {
    switch (source_) {
      case BootSource::Iso: return "iso";
      case BootSource::Disk: return "qssd";
      case BootSource::SelfTest: return "self-test";
      case BootSource::UefiNvmeInstaller: return "uefi-nvme";
      case BootSource::UefiUsbInstaller: return "uefi-usb3";
      case BootSource::UefiDisk: return "uefi-qssd";
      case BootSource::UefiCheck: return "uefi-check";
    }
    return "unknown";
  }

  struct DiskIoEvidence {
    const char* transport = "";
    std::uint64_t read_sectors = 0, write_sectors = 0, flushes = 0;
  };
  DiskIoEvidence disk_io_evidence(unsigned index) const {
    if (const auto* ahci = board_->attached_qssd_ahci()) {
      const auto state = ahci->evidence();
      return {"ahci",state.read_sectors[index],state.written_sectors[index],state.flushes[index]};
    }
    if (const auto* nvme = board_->attached_qssd_nvme()) {
      const auto state = nvme->evidence();
      return {"nvme",state.read_sectors[index],state.written_sectors[index],state.flushes[index]};
    }
    const auto* ata = index ? board_->attached_data_ata() : board_->attached_ata();
    if (!ata) return {};
    const auto counts = ata->counters();
    return {"ata-pio",counts.read_sectors,counts.write_sectors,counts.flushes};
  }

  void write_usb3_media(std::ostream& out,bool detailed) const {
    const auto* usb = board_->attached_installer_usb3();
    if (!usb) return;
    const auto stats = usb->evidence();
    out << ",\"installer_media\":{\"firmware\":\"uefi\",\"transport\":\"usb3\",\"controller\":\"xhci\""
        << ",\"firmware_read_path\":\"uefi-block-io\",\"guest_read_path\":\"xhci-usb-mass-storage\""
        << ",\"speed\":\"superspeed\",\"read_only\":true,\"legacy_bios\":false"
        << ",\"usb_allocated_address\":" << (stats.addressed ? "true" : "false")
        << ",\"usb_configured\":" << (stats.configured ? "true" : "false")
        << ",\"usb_reads\":" << stats.reads << ",\"usb_bytes\":" << stats.bytes;
    if (detailed) {
      out << ",\"xhci_running\":" << (stats.running ? "true" : "false")
          << ",\"xhci_commands\":" << stats.host_commands << ",\"xhci_events\":" << stats.transfer_events
          << ",\"xhci_interrupts\":" << stats.interrupts << ",\"usb_scsi_errors\":" << stats.errors
          << ",\"xhci_errors\":" << stats.controller_errors
          << ",\"pci_config_reads\":" << stats.pci_config_reads << ",\"pci_config_writes\":" << stats.pci_config_writes
          << ",\"mmio_reads\":" << stats.mmio_reads << ",\"mmio_writes\":" << stats.mmio_writes
          << ",\"logical_bytes\":" << installer_media_->bytes()
          << ",\"iso_partition_lba\":" << installer_media_->iso_lba()
          << ",\"source_filesystem\":\"" << (installer_media_->original() ? "gpt" : installer_media_->files().format())
          << "\",\"guest_filesystem\":\"" << (installer_media_->original() ? "original" :
             installer_media_->filesystem() ? "exfat" : "iso")
          << "\",\"boot_from_esp\":" << (usb_esp_ ? "true" : "false")
          << ",\"source_reads\":" << installer_media_->source_reads();
    }
    out << '}';
  }

  enum class KeyRoute : std::uint8_t { None, Bios, Uefi, Ps2 };
  static QuantumRamProbeResult run_selected_ram_probe() {
#if defined(REVERSE_WINDOWS_QRAM_PACKED) && REVERSE_WINDOWS_QRAM_PACKED
    return prime_qram::run_guest_probe();
#else
    return run_quantum_ram_guest_probe();
#endif
  }
  static void attach_state_ram(cosmic_pc::PcMachine& pc, const RamProfile& profile) {
    // Called once for a fresh machine, before any boot loader or firmware
    // writes. A running session never changes its rule mode or seed.
    switch (profile.ram_rule_mode) {
      case RamRuleMode::Seeded:
        pc.cpu.memory.configure_seeded_field(profile.ram_seed, kRamSeedZeroPrefixBytes, true);
        return;
      case RamRuleMode::Packed:
        break;
      default:
        throw std::invalid_argument("Selecciona un perfil de reglas de RAM válido.");
    }
    if constexpr (kQramPackedBuild) {
      pc.cpu.memory.configure_qram_packed();
    } else {
      QuantumRamAuthority::Limits limits;
      // Guest physical addresses include the PCI hole above usable installed RAM.
      limits.logical_bytes = pc.cpu.memory.size();
      pc.cpu.memory.attach_quantum_authority(std::make_shared<QuantumRamAuthority>(limits));
    }
  }

  BootSource source_;
  std::array<KeyRoute, 512> key_routes_{};
  std::optional<BootProfile> boot_profile_;
  std::optional<std::string> previous_boot_profile_;
  WindowsBootReadiness windows_boot_;
  cosmic_pc::PcMachine pc_;
  std::optional<QuantumRamProbeResult> quantum_ram_probe_;
  std::optional<RamBusProbeResult> ram_transport_probe_;
  SpillInfo spill_;
  RamPressure pressure_;
  std::optional<std::uint64_t> ram_wait_headroom_;
  std::uint64_t ram_wait_compaction_attempts_ = 0, ram_wait_compaction_bytes_ = 0;
  const unsigned worker_capacity_;
  std::shared_ptr<SmpWorkers> workers_ = std::make_shared<SmpWorkers>(worker_capacity_);
  std::shared_ptr<OpticalReader> iso_;
  std::shared_ptr<LaplaceWimMedia> wim_media_;
  std::unique_ptr<QssdInstallerMedia> installer_media_;
  std::unique_ptr<QssdSystemEsp> usb_esp_;
  const bool usb_installer_;
  const PcMotherboardC06::QssdBus qssd_bus_;
  std::unique_ptr<QssdDisk> disk_;
  std::unique_ptr<QssdDisk> data_disk_;
  unsigned state_level_ = kStateLevelComposer;
  std::shared_ptr<mundo_x::state::ImmutableSpace> immutable_space_;
  std::shared_ptr<mundo_x::state::FunctionSource> iso_source_;
  bool state_rules_ = true;
  std::unique_ptr<QssdSystemEsp> installed_esp_;
  std::unique_ptr<PrimeTpm> tpm_;
  std::unique_ptr<QssdUefiEntry> uefi_firmware_;
  std::unique_ptr<BiosHardDisk> bios_disk_;
  std::unique_ptr<PcMotherboardC06> board_;
  std::optional<PlatformHandoffCounters> platform_handoff_counters_;
  GuestVgaFabricC09R vga_;
  GuestVbeFabric vbe_;
  std::array<std::uint8_t, 4000> presented_text_{};
  bool text_visible_ = false;
  std::uint64_t vga_serial_ = 0;
  std::uint64_t vga_transfer_bytes_ = 0;
  std::uint64_t initial_disk_commits_ = 0;
  bool guest_step_started_=false;
  std::uint64_t restarts_ = 0;
  std::uint64_t sleep_resumes_ = 0;
  std::string last_sleep_error_;
  std::uint64_t previous_boot_steps_ = 0;
  std::uint64_t engine_requested_ = 0, engine_retired_ = 0, engine_elapsed_ns_ = 0;
  EtherExecutionClock engine_clock_;
  std::uint64_t engine_windows_ = 0, engine_total_retired_ = 0, engine_peak_retired_ = 0;
  bool linux_terminal_ = false;
  std::uint32_t linux_scanout_width_ = 0, linux_scanout_height_ = 0;
  struct LinuxWindowTiming {
    std::uint64_t peak_ns = 0, with_io = 0, long_windows = 0, long_with_io = 0, long_ns = 0, long_io_ns = 0;
  } linux_timing_;
  static constexpr std::uint64_t kQramIdleWindowSteps = 16384;
  // QRAM, estado mínimo de Mundo X: páginas frías pasan a conector de campo.
  struct QramMinimalState {
    std::uint64_t passes = 0, visited = 0, translated = 0, restored = 0, released_bytes = 0, sweeps = 0, ns = 0;
    std::uint64_t no_slack = 0;
  } qram_minimal_;
  // Between windows, every engine thread joined: a bounded slice of the sweep that
  // turns pages not written for a while into Mundo X field connectors. A later
  // write brings the page back to dense form, as for any compact page.
  void qram_minimal_state_pass(cosmic_pc::PcMachine::RunClock::time_point start,
                               cosmic_pc::PcMachine::RunClock::time_point window_end) noexcept {
    constexpr std::size_t kPagesPerPass = 2048;
    constexpr std::uint64_t kColdWriteEpochs = std::uint64_t(1) << 24;
    constexpr auto kMaxSlice = std::chrono::milliseconds(2);
    using Clock = cosmic_pc::PcMachine::RunClock;
    const auto until = std::min(window_end, start + kMaxSlice);
    const auto result = pc_.cpu.memory.translate_connector_pages({}, kPagesPerPass, kColdWriteEpochs,
        until, true, cosmic_pc::EtherPageConnector::ReadMode::FieldCache);
    ++qram_minimal_.passes;
    qram_minimal_.visited += result.visited;
    qram_minimal_.translated += result.translated;
    qram_minimal_.restored += result.restored;
    qram_minimal_.released_bytes += result.released;
    qram_minimal_.sweeps += result.exhausted;
    qram_minimal_.ns += std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count());
  }
  void write_qram_minimal_state(std::ostream& out) const {
    if (linux_terminal_) {
      const auto& t = linux_timing_;
      out << R"(,"terminal_windows":{"count":)" << engine_windows_
          << R"(,"linux_scanout_width":)" << linux_scanout_width_
          << R"(,"linux_scanout_height":)" << linux_scanout_height_
          << R"(,"peak_ns":)" << t.peak_ns << R"(,"with_nvme":)" << t.with_io
          << R"(,"over_16_67_ms":)" << t.long_windows << R"(,"over_16_67_ms_with_nvme":)" << t.long_with_io
          << R"(,"long_ns":)" << t.long_ns << R"(,"long_nvme_ns":)" << t.long_io_ns
          << R"(,"nvme_service_ns":)" << board_->nvme_service_ns()
          << R"(,"peak_nvme_slice_ns":)" << board_->nvme_service_peak_ns()
          << R"(,"expired_bus_waits":)" << board_->expired_bus_waits() << '}';
    }
    out << ",\"qram_minimal_state\":{\"form\":\"mundo-x-field-connector\",\"passes\":" << qram_minimal_.passes
        << ",\"visited\":" << qram_minimal_.visited << ",\"translated\":" << qram_minimal_.translated
        << ",\"restored\":" << qram_minimal_.restored
        << ",\"released_bytes\":" << qram_minimal_.released_bytes << ",\"sweeps\":" << qram_minimal_.sweeps
        << ",\"linux_terminal\":" << (linux_terminal_ ? "true" : "false")
        << ",\"no_slack\":" << qram_minimal_.no_slack
        << ",\"ns\":" << qram_minimal_.ns << '}';
    // vCPU Mundo X: LOCK/XCHG resolved on the lanes with host atomics (no bus).
    std::uint64_t atomics = 0;
    if (board_) board_->for_each_processor([&](const cosmic_pc::Cpu& cpu) { atomics += cpu.lane_atomics(); });
    out << ",\"vcpu_mundo_x\":{\"lane_atomics\":" << atomics << '}';
  }
  std::optional<EngineWindowRoutes> engine_window_routes_;
  cosmic_pc::PcMachine::RunClock::time_point next_engine_window_{};
  unsigned rapid_restarts_ = 0;
  const char* last_restart_ = "";
  mutable std::optional<WindowsBugcheckCapture> cached_bugcheck_;
  mutable std::optional<WindowsPnpProbe> cached_pnp_;
  mutable std::uint64_t cached_pnp_identity_ns_=0,cached_pnp_restarts_=0;
  mutable std::uint64_t cached_bugcheck_ns_=0,cached_bugcheck_restarts_=0;
  std::optional<WindowsBugcheckCapture> black_box_capture_;
  WindowsUserExceptionLog user_exceptions_;
  static constexpr std::uint32_t kWatchedServiceStatus = 0xc0000005U;  // STATUS_ACCESS_VIOLATION
  WindowsServiceFailureLog service_failures_;
  std::uint64_t user_exception_watch_ = 0, user_exception_watch_checked_ns_ = 0;
  SessionTimeline timeline_;
  std::uint64_t housekeeping_ns_ = 0;
#if defined(REVERSE_WINDOWS_BOOT_BLACK_BOX) && !REVERSE_WINDOWS_BOOT_BLACK_BOX
  BootBlackBox black_box_{false};
#else
  BootBlackBox black_box_{true};
#endif
  PrimeUefiTrace external_firmware_trace_;
  PrimeStorageTrace external_storage_trace_;
  std::uint64_t black_box_output_updates_=0,black_box_output_fingerprint_=0,black_box_sampler_errors_=0;
};
} // namespace reverse_windows
