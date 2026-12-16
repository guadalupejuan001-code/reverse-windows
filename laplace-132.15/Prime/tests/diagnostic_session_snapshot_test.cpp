#include "android_boot_session.hpp"
#include "windows_halt_diagnostic.hpp"

#include <array>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using Session = reverse_windows::AndroidBootSession;
using Snapshot = reverse_windows::DiagnosticSnapshot;
using Capture = reverse_windows::DiagnosticCaptureStream;
using Memory = cosmic_pc::MemoryFabric;
unsigned checks = 0;
std::filesystem::path reports;

static_assert(Memory::kUsesStateRam && Memory::kRamBusBits == MUNDO_X_RAM_BUS_BITS && Memory::kRamBusBytes == MUNDO_X_RAM_BUS_BITS / 8);
static_assert(reverse_windows::kQramPackedBuild && reverse_windows::kQramIsoReferences);
constexpr bool configured_read_spans = MUNDO_X_EXPERIMENTAL_RAM_READ_SPANS == 1;
static_assert(MUNDO_X_EXPERIMENTAL_RAM_READ_SPANS == 0 || MUNDO_X_EXPERIMENTAL_RAM_READ_SPANS == 1);
static_assert(reverse_windows::kRamReadSpansEnabled == configured_read_spans);
static_assert(cosmic_pc::ether_arm64::kTranslationCacheSets *
              cosmic_pc::ether_arm64::kTranslationCacheWays == 32768);

void require(bool value, const std::string& reason) {
  ++checks;
  if (!value) throw std::runtime_error(reason);
}
std::size_t field(const std::string& json, const std::string& key) {
  const auto at = json.find('"' + key + "\":");
  require(at != std::string::npos, "missing field: " + key);
  return at + key.size() + 3;
}
std::uint64_t number(const std::string& json, const std::string& key) {
  const auto at = field(json, key);
  require(at < json.size() && json[at] >= '0' && json[at] <= '9', "non-numeric field: " + key);
  return std::stoull(json.substr(at));
}
bool boolean(const std::string& json, const std::string& key) {
  const auto at = field(json, key);
  const auto end = json.find_first_of(",}", at);
  const auto token = json.substr(at, end - at);
  require(token == "true" || token == "false", "non-boolean field: " + key);
  return token == "true";
}
std::string object(const std::string& json, const std::string& key) {
  const auto start = field(json, key);
  require(json[start] == '{', "non-object field: " + key);
  unsigned depth = 0;
  bool quoted = false, escaped = false;
  for (std::size_t at = start; at < json.size(); ++at) {
    const auto c = json[at];
    if (quoted) {
      if (escaped) escaped = false;
      else if (c == '\\') escaped = true;
      else if (c == '"') quoted = false;
    } else if (c == '"') quoted = true;
    else if (c == '{') ++depth;
    else if (c == '}' && --depth == 0) return json.substr(start, at - start + 1);
  }
  throw std::runtime_error("unterminated object: " + key);
}
void save(const std::string& name, const std::string& json) {
  if (reports.empty()) return;
  const auto path = reports / (name + ".json");
  require(!std::filesystem::exists(path), "refusing to overwrite report: " + path.string());
  std::ofstream out(path);
  out << json << '\n';
  require(bool(out), "cannot write report: " + path.string());
}
void same(const std::string& direct, const std::string& captured, const std::string& name) {
  if (direct != captured) {
    save(name + "_direct_failure", direct);
    save(name + "_captured_failure", captured);
    std::size_t at = 0;
    while (at < direct.size() && at < captured.size() && direct[at] == captured[at]) ++at;
    throw std::runtime_error(name + " differs at byte " + std::to_string(at) +
        "; direct=" + direct.substr(at, 160) + "; captured=" + captured.substr(at, 160));
  }
  ++checks;
}

void validate_performance_counters(const std::string& json) {
  const auto jit = object(json, "ether_jit_totals");
  const auto histogram = object(jit, "generation_histogram");
  using Bucket = cosmic_pc::ether_arm64::GenerationBucket;
  const auto sum = [&](const char* table) {
    const auto bins = object(histogram, table);
    Bucket total;
    for (auto label : {"0", "1", "2-9", "10-99", "100-999", "1000+"}) {
      const auto row = object(bins, label);
      total.add({number(row, "generations"), number(row, "dispatches"), number(row, "guest_steps"),
                 number(row, "code_bytes"), number(row, "compile_ns")});
    }
    return total;
  };
  const auto ordinary = sum("by_executions");
  const auto joint = sum("joint_by_executions");
  require(boolean(histogram, "reconciles") && ordinary.generations == number(jit, "translated_blocks") &&
          ordinary.compile_ns == number(jit, "native_compile_ns") &&
          joint.generations == number(histogram, "joint_generations") && joint.compile_ns == number(histogram, "joint_compile_ns") &&
          ordinary.generations + joint.generations == number(histogram, "published_generations") &&
          ordinary.dispatches + joint.dispatches == number(jit, "executed_blocks") &&
          ordinary.guest_steps + joint.guest_steps == number(jit, "guest_steps") &&
          ordinary.code_bytes + joint.code_bytes == number(histogram, "emitted_code_bytes"),
          "native generation rows did not conserve independently observed work");
  require(number(jit, "cache_metadata_bytes") == number(jit, "cache_governor_metadata_bytes") +
          number(jit, "profiling_cache_metadata_bytes"), "governor budget includes profiling storage");
  const auto work = object(json, "family_work");
  const auto scalar = object(work, "interprete_por_familia");
  const auto rows = object(object(work, "scalar_fallback_by_family"), "rows");
  for (auto code : {"CPU-01", "CPU-02", "CPU-03", "CPU-04", "CPU-07"}) {
    const auto row = object(rows, code);
    const auto causes = object(row, "by_cause");
    std::uint64_t attributed = 0;
    for (const auto* cause : cosmic_pc::retirement::scalar_fallback_names) attributed += number(causes, cause);
    require(boolean(row, "reconciles") && attributed == number(row, "retired") &&
            attributed == number(object(scalar, code), "canonicas_observadas"), "scalar reasons lost retirements");
  }
}

void session_contract(Session::BootSource source, Session::RamRuleMode mode) {
  const auto tag = std::string(source == Session::BootSource::SelfTest ? "bios_" : "uefi_") +
      (mode == Session::RamRuleMode::Seeded ? "seeded" : "packed");
  auto profile = Session::ram_profile(768ULL << 20, 256ULL << 20, false, true);
  profile.ram_rule_mode = mode;
  profile.ram_seed = mode == Session::RamRuleMode::Seeded ? 0xf123456789abcdefULL : 0;
  auto session = std::make_unique<Session>(std::filesystem::path{}, 0, source, -1, 0,
      profile, std::filesystem::path{}, std::filesystem::path{}, std::filesystem::path{},
      Session::kPrimeCpuTopology);
  const auto original_steps = session->session_steps();
  require(!session->has_ram_reclaim_backing(), "fixture unexpectedly acquired RAM backing");
  for (bool detailed : {false, true}) {
    const auto name = tag + (detailed ? "_full" : "_compact");
    const auto direct = session->diagnostic(detailed);
    const auto snapshot = session->capture_diagnostic_snapshot(detailed);
    const auto encoded = snapshot.serialize();
    same(direct, encoded, name);
    const auto families = object(object(encoded, "mundo_x_state"), "family_work");
    require(number(families, "version") == 3 &&
            number(families, "retirados") == number(families, "gobernados_atribuidos") +
                                             number(families, "sin_atribucion_de_gobierno"),
            "retirement conservation in the family snapshot");
    require(object(families, "interprete_por_familia").find("\"sin_clasificar\":") != std::string::npos &&
            object(families, "familias_sin_contador_de_retiro") == "{}",
            "family snapshot discarded its unknown coverage");

    const auto partition = object(families, "atribucion_exclusiva");
    require(boolean(partition, "consistente") && number(partition, "denominador_pasos_maquina") ==
            number(partition, "con_codigo_cpu") + number(partition, "mem05") +
            number(partition, "sin_codigo_con_operador") + number(partition, "pasos_sin_retiro") +
            number(partition, "sin_atribuir"), "exclusive retirement partition");
    const auto overlays = object(families, "familias_con_contador_de_retiro");
    for (auto key : {"memoria_acumuladores_y_listas", "memoria_salidas_por_dato", "memoria_leer_operar_escribir",
                     "codigo_fuera_de_ciclos", "efectos_de_banderas", "gpu_vram", "planificacion_smp"})
      require(number(object(overlays,key), "retirados_observados") <= number(families, "retirados"),
              "observations exceed machine steps");
    const auto translated=object(object(families,"eter"),"desglose_por_instruccion");
    const auto canonical=object(families,"interprete_por_familia");
    const auto combined=object(families,"cpu_por_familia");
    std::uint64_t total=0;
    // The three CPU tables contain the fourteen published codes and their remainder.
    // Cache coherence is a separate family and is a subset of that remainder.
    for (const auto* code : {"CPU-01","CPU-02","CPU-03","CPU-04","CPU-05","CPU-06","CPU-07",
                             "CPU-08","CPU-09","CPU-10","CPU-11","CPU-12","CPU-13","CPU-14","sin_clasificar"}) {
      const auto row=object(translated,code);
      total+=number(row,"retirados");
      require(!object(canonical,code).empty() && !object(combined,code).empty(),"missing taxonomy row");
    }
    const auto cache = object(object(families,"otras_familias"),"MEM-05");
    require(number(cache,"retiros_clasificados") == number(cache,"interpretados") + number(cache,"traducidos") + number(cache,"en_lotes") &&
            number(cache,"interpretados") <= number(object(canonical,"sin_clasificar"),"canonicas_observadas") &&
            number(cache,"traducidos") <= number(object(translated,"sin_clasificar"),"retirados"),
            "cache hints must be a disjoint subset outside CPU codes");
    require(total==number(object(families,"eter"),"pasos_traducidos"),"lost translated retirement");

    require(snapshot.scalar_count() > 100, "capture retained a preformatted JSON instead of scalar operands");
    require(snapshot.text_bytes() < encoded.size(), "numeric data was not deferred to serialization");
    require(snapshot.storage_bytes() < 512 * 1024, "bounded diagnostic fixture copied excessive state");
    for (const auto* key : {"cpu_topology", "ether_next", "ram_profile", "machine", "windows_boot", "processor_identity",
                            "ether_jit_totals", "flight_recorder", "hal_observed", "pci_config",
                            "windows_user_exceptions", "windows_service_failures", "session_timeline"})
      require(object(direct, key) == object(encoded, key), std::string("snapshot changed ") + key);
    // A session that is not asked for an identity presents the processor of
    // every earlier build, and never one under a hypervisor.
    const auto identity = object(encoded, "processor_identity");
    require(number(identity, "identity_level") == 0 && number(identity, "identity_family") == 6 &&
            number(identity, "identity_model") == 23 && number(identity, "identity_stepping") == 10 &&
            !boolean(identity, "identity_hypervisor_declared") && !boolean(identity, "identity_invariant_timestamp") &&
            !boolean(identity, "identity_no_transient_leaks") && number(identity, "identity_arch_capabilities_reads") == 0,
            "the default session changed the processor it presents");
    const auto hal = object(encoded, "hal_observed");
    const auto pci = object(encoded, "pci_config");
    require(number(hal, "acpi_pm_timer_reads") == 0 && number(hal, "hpet_ticks") == 0 &&
                number(pci, "pci_bus_scan_attempts") == 0,
            "idle fixture reported guest programming of platform hardware");
    require(hal.find("acpi_pm_timer_reads_since_exit_boot_services") == std::string::npos &&
                pci.find("pci_bus_scan_attempts_since_exit_boot_services") == std::string::npos,
            "diagnostic invented Windows activity before ExitBootServices");
    const auto jit = object(encoded, "ether_jit_totals");
    require(jit.find("\"scope\":\"started_logical_processors_current_cpu_lifetimes\"") != std::string::npos &&
            number(jit, "logical_processors_counted") == 1,
            "snapshot changed the JIT totals scope or started CPU count");
    for (const auto* counter : {"lazy_flag_records", "lazy_flag_materializations", "lazy_flags_evaluated",
         "lazy_flags_overwritten", "fused_test_branches", "fused_compare_branches", "chain_dispatches",
         "chain_links", "chain_steps", "chain_guard_exits", "unsupported_block_fallbacks",
         "resident_read_hits", "resident_read_misses", "ram_read_callbacks"})
      require(number(jit, counter) == number(object(direct, "ether_jit_totals"), counter),
              std::string("snapshot changed JIT counter ") + counter);
    const auto topology = object(encoded, "cpu_topology");
    require(number(topology, "logical_processors") == 16 && number(topology, "cores") == 8,
            "snapshot changed the existing 8x2 topology");
    const auto startup = object(topology, "startup_ipis");
    for (const auto* field_name : {"init_selected_mask", "init_queued_mask", "init_applied_mask",
                                  "sipi_selected_mask", "sipi_queued_mask", "sipi_applied_mask"})
      require(number(startup, field_name) == 0, "fresh session fabricated startup evidence");
    const auto ic = object(topology, "infinite_core_smp");
    require(number(ic, "connected_mask") == 65535 && number(ic, "ready_mask") == 1 &&
            number(ic, "bsp_boot_links") == 1 && number(ic, "sipi_transfers") == 0,
            "full-topology InfiniteCore must be active without fake SIPIs");
    const auto trace_at = topology.find("\"startup_by_logical_processor\":[");
    require((trace_at != std::string::npos) == detailed, "per-AP trace detail gating");
    if (detailed) {
      require(topology.find("\"id\":15,\"init_queued\":0,\"init_applied\":0,\"sipi_selected\":0,"
                            "\"sipi_queued\":0,\"sipi_applied\":0,\"last_sipi_vector\":0,\"epoch_steps\":0") != std::string::npos,
              "AP15 diagnostic startup trace must be present and initially empty");
    }
    const auto arm64 = object(encoded, "ether_arm64");
    const auto capacity = number(object(arm64, "x86_virtual_space"), "translated_block_capacity");
    require(capacity == (cosmic_pc::Cpu::ether_arm64_host() ? 32768U : 0U),
            "snapshot did not preserve the real host's translated capacity");
    const auto ram = object(encoded, "ram_profile");
    require(boolean(ram, "ram_read_spans_enabled") == configured_read_spans &&
            boolean(ram, "ram_read_spans_session_eligible") ==
                (configured_read_spans && mode == Session::RamRuleMode::Seeded),
            "snapshot did not preserve the configured read-span state and session eligibility");
    require(number(ram, "ram_read_spans_max_bytes") == cosmic_pc::EtherStateRam::kReadSpanMaxBytes,
            "snapshot changed the authority's read-span bound");
    require(number(ram, "usable_bytes") == (64ULL << 30) && number(ram, "ram_bus_width_bits") == Memory::kRamBusBits,
            "snapshot changed RAM identity");
    // A session measures the payload movers once and reports it; the limit
    // it chose for the 512-bit bulk mover is the one in force.
    require(boolean(ram, "ram_bus512_bulk") == cosmic_pc::ram_bus::kBulk512 &&
            boolean(ram, "ram_bus512_refinement") == cosmic_pc::ram_bus::kRefined512,
            "snapshot changed the bus build options");
    const auto caudal = object(ram, "ram_bus_caudal");
    const auto bulk_limit = number(caudal, "caudal_bulk512_limit_bytes");
    require(boolean(caudal, "caudal_exact") && number(caudal, "caudal_selected_bits") == Memory::kRamBusBits &&
            bulk_limit >= cosmic_pc::ram_bus::kInlineBurstBytes && bulk_limit <= (1ULL << 20),
            "the session's bus measurement is missing or left the measured sizes");
    require(cosmic_pc::ram_bus::bulk512_limit.load() == bulk_limit &&
            reverse_windows::vram_bus::bulk512_limit.load() == bulk_limit,
            "the measured bulk limit is not the one in force for RAM and VRAM");
    require(caudal == object(object(direct, "ram_profile"), "ram_bus_caudal"),
            "snapshot changed the bus measurement");
    require(number(ram, "pattern_delta_pages") == number(object(direct, "ram_profile"), "pattern_delta_pages") &&
            number(ram, "pattern_delta_bytes") == number(object(direct, "ram_profile"), "pattern_delta_bytes"),
            "snapshot changed incremental metrics");
    // These production self-test fixtures have not called ExitBootServices.
    // Preserve the original conditional absence, rather than inventing a halt.
    require(direct.find("\"windows_halt\":") == std::string::npos &&
            encoded.find("\"windows_halt\":") == std::string::npos,
            "capture invented windows_halt before firmware exit");
    require(session->session_steps() == original_steps, "capturing diagnostics executed the guest");
    save(name, encoded);
  }

  const auto frozen = session->capture_diagnostic_snapshot(true);
  const auto expected = frozen.serialize();
  std::promise<void> entered, closed;
  auto entered_signal = entered.get_future();
  auto closed_signal = closed.get_future().share();
  auto serialization = std::async(std::launch::async,
      [owned = frozen, expected, &entered, closed_signal] {
        try {
          if (owned.serialize() != expected) throw std::runtime_error("snapshot changed on diagnostic thread");
          entered.set_value();
        } catch (...) {
          entered.set_exception(std::current_exception());
          throw;
        }
        closed_signal.wait();
        for (unsigned i = 0; i < 32; ++i)
          if (owned.serialize() != expected) throw std::runtime_error("snapshot retained session references");
        return true;
      });
  // Unblock the async task even if an assertion or guest operation throws.
  struct CloseSignal {
    std::promise<void>* value;
    void signal() { if (value) { value->set_value(); value = nullptr; } }
    ~CloseSignal() { if (value) { try { signal(); } catch (...) {} } }
  } close_signal{&closed};
  entered_signal.get();
  const auto outcome = session->step(64);
  require(outcome != Session::Step::Fault && session->session_steps() > original_steps,
          "production fixture did not progress after snapshot capture");
  const auto progressed = session->diagnostic(true);
  validate_performance_counters(progressed);
  require(number(object(progressed, "machine"), "instructions") >
          number(object(expected, "machine"), "instructions"), "fixture step did not change captured CPU counters");
  same(expected, frozen.serialize(), tag + "_after_step");
  session.reset();
  close_signal.signal();
  require(serialization.get(), "serialization failed after session destruction");
  same(expected, frozen.serialize(), tag + "_after_close");
  save(tag + "_frozen_after_close", frozen.serialize());
  save(tag + "_progressed", progressed);
  std::cout << "DIAGNOSTIC_SESSION_SNAPSHOT_PASS fixture=" << tag
            << " exact_json=1 scalar_capture=1 after_step=1 after_close=1 offthread=1"
            << " scalar_count=" << frozen.scalar_count() << " storage_bytes=" << frozen.storage_bytes() << '\n';
}

void halt_writer_contract() {
  cosmic_pc::PcMachine pc(32ULL << 20, 1ULL << 20);
  auto& cpu = pc.cpu;
  auto& memory = cpu.memory;
  memory.configure_qram_packed();
  pc.boot_long_mode_demo();
  pc.run(10000);
  require(cpu.is_long_mode() && cpu.cpl() == 0 && cpu.halted && !cpu.fault,
          "halt fixture failed to enter long mode");
  constexpr std::uint64_t base = 0xfffff80000000000ULL;
  constexpr std::uint64_t pml4 = 0x10000, pdpt = 0x11000, pd = 0x12000;
  constexpr std::uint64_t code_pt = 0x13000, data_pt = 0x14000;
  constexpr auto halt_rva = reverse_windows::kWindows2965HaltRva;
  constexpr auto bug_rva = reverse_windows::kWindows2965BugCheckDataRva;
  constexpr auto shutdown_rva = reverse_windows::kWindows2965ShutdownContextRva;
  constexpr std::uint64_t fence_rva = 0x405fae;
  constexpr std::uint64_t halt_page = 0x20000, fence_page = 0x21000;
  constexpr std::uint64_t bug_page = 0x22000, shutdown_page = 0x23000;
  cpu.write64(pml4 + ((base >> 39) & 511) * 8, pdpt | 3);
  cpu.write64(pdpt + ((base >> 30) & 511) * 8, pd | 3);
  cpu.write64(pd + ((halt_rva >> 21) & 511) * 8, code_pt | 3);
  cpu.write64(pd + ((bug_rva >> 21) & 511) * 8, data_pt | 3);
  const auto pte = [](std::uint64_t pt, std::uint64_t rva) { return pt + ((rva >> 12) & 511) * 8; };
  cpu.write64(pte(code_pt, halt_rva), halt_page | 3);
  cpu.write64(pte(code_pt, fence_rva), fence_page | 3);
  cpu.write64(pte(data_pt, bug_rva), bug_page | 3);
  cpu.write64(pte(data_pt, shutdown_rva), shutdown_page | 3);
  constexpr std::array<std::uint8_t, 8> entry{0x48,0x89,0x5c,0x24,0x10,0x57,0x48,0x83};
  constexpr std::array<std::uint8_t, 8> poll{0x39,0x3d,0x91,0xe5,0x78,0x00,0x74,0xdf};
  constexpr std::array<std::uint8_t, 5> fence{0x0f,0xae,0xe8,0xff,0xe0};
  memory.write_block(halt_page + (halt_rva & 4095), entry.data(), entry.size());
  memory.write_block(halt_page + (halt_rva & 4095) + 0x25, poll.data(), poll.size());
  memory.write_block(fence_page + (fence_rva & 4095), fence.data(), fence.size());
  constexpr std::array<std::uint64_t, 5> globals{0x139,0x123456789abcdef0ULL,0xfffff80001234567ULL,0,0xfeedbeefULL};
  for (unsigned i = 0; i < globals.size(); ++i) cpu.write64(bug_page + (bug_rva & 4095) + i * 8, globals[i]);
  cpu.write32(shutdown_page + (shutdown_rva & 4095), 0x1234abcd);
  cpu.cr3 = pml4;
  cpu.eip = base + halt_rva;
  std::ostringstream direct;
  Capture capture;
  require(reverse_windows::write_windows2965_halt_diagnostic(direct, cpu) &&
          reverse_windows::write_windows2965_halt_diagnostic(capture, cpu), "unchanged halt writer rejected fixture");
  const auto snapshot = capture.take();
  same(direct.str(), snapshot.serialize(), "windows_halt_valid");
  require(direct.str().find("\"bugcheck_code\":\"0x0000000000000139\"") != std::string::npos &&
          direct.str().find("\"shutdown_context\":\"0x1234abcd\"") != std::string::npos,
          "halt writer lost hexadecimal width/padding");
  save("windows_halt_valid", snapshot.serialize());
  direct.str({}); direct.clear();
  Capture unavailable;
  reverse_windows::write_unavailable_windows_halt(direct);
  reverse_windows::write_unavailable_windows_halt(unavailable);
  same(direct.str(), unavailable.take().serialize(), "windows_halt_unavailable");
  save("windows_halt_unavailable", direct.str());
  std::cout << "DIAGNOSTIC_HALT_WRITER_PASS unchanged_reader=1 valid=1 unavailable=1 synthetic_guest=1\n";
}
}  // namespace

// A session asked for an identity carries it on every processor and reports
// it, in the direct diagnostic and in the captured one alike.
void identity_contract() {
  using Identity = reverse_windows::ProcessorIdentity;
  using Board = reverse_windows::PcMotherboardC06;
  const auto profile = Session::ram_profile(768ULL << 20, 256ULL << 20, false, true);
  for (unsigned level = 0; level <= Identity::kHighest + 3; ++level) {
    auto session = std::make_unique<Session>(std::filesystem::path{}, 0, Session::BootSource::UefiCheck, -1, 0,
        profile, std::filesystem::path{}, std::filesystem::path{}, std::filesystem::path{},
        Session::kPrimeCpuTopology, false, Board::CpuClock::Standard, 0, Session::OpticalAccess::EtherConnectors,
        false, std::vector<std::uint8_t>{}, true, Board::RtcClock::Standard, cosmic_pc::Cpu::EtherBranchMode::Off,
        cosmic_pc::Cpu::LaplaceCycleMode::Off, level);
    const auto expected = Identity::clamp(level);
    const auto direct = session->diagnostic(true);
    const auto encoded = session->capture_diagnostic_snapshot(true).serialize();
    same(direct, encoded, "identity_level_" + std::to_string(level));
    const auto identity = object(encoded, "processor_identity");
    const auto declared = Identity::declared(expected);
    require(number(identity, "identity_level") == expected &&
            identity.find(std::string("\"identity_name\":\"") + Identity::name(expected) + '"') != std::string::npos &&
            number(identity, "identity_family") == 6 && number(identity, "identity_model") == (expected >= 4 ? 201U : 23U) &&
            number(identity, "identity_stepping") == (expected >= 4 ? 6U : 10U) &&
            !boolean(identity, "identity_hypervisor_declared") &&
            boolean(identity, "identity_no_transient_leaks") == declared.no_transient_leaks &&
            boolean(identity, "identity_fast_strings") == declared.fast_strings &&
            boolean(identity, "identity_invariant_timestamp") == declared.invariant_timestamp &&
            boolean(identity, "identity_apic_timer_always_running") == declared.apic_timer_always_running &&
            identity.find(std::string("\"identity_firmware_date\":\"") + (expected >= 4 ? "12/09/2026" : "12/03/2026") + '"')
                != std::string::npos,
            "the session does not report the identity it was asked for at level " + std::to_string(level));
  }
}

// The snapshot says how much of the machine runs under the state domain of
// Mundo X, and carries each law's account whatever the level.
void state_contract() {
  using Board = reverse_windows::PcMotherboardC06;
  const auto profile = Session::ram_profile(768ULL << 20, 256ULL << 20, false, true);
  for (unsigned level = 0; level <= Session::kStateLevelComposer + 2; ++level) {
    auto session = std::make_unique<Session>(std::filesystem::path{}, 0, Session::BootSource::UefiCheck, -1, 0,
        profile, std::filesystem::path{}, std::filesystem::path{}, std::filesystem::path{},
        Session::kPrimeCpuTopology, false, Board::CpuClock::Standard, 0, Session::OpticalAccess::EtherConnectors,
        false, std::vector<std::uint8_t>{}, true, Board::RtcClock::Standard, cosmic_pc::Cpu::EtherBranchMode::Off,
        cosmic_pc::Cpu::LaplaceCycleMode::Off, reverse_windows::ProcessorIdentity::kClassic, level);
    const auto expected = std::min(level, Session::kStateLevelComposer);
    require(session->state_level() == expected, "the session did not keep its state level");
    const auto direct = session->diagnostic(true);
    const auto encoded = session->capture_diagnostic_snapshot(true).serialize();
    same(direct, encoded, "state_level_" + std::to_string(level));
    const auto state = object(encoded, "mundo_x_state");
    require(number(state, "level") == expected, "the snapshot does not report the state level it was asked for");
    for (const auto* key : {"\"laws\":{\"storage_to_memory\":{\"published\":0", "\"region_assign\":{", "\"evolution\":{",
                            "\"bridge_x\":{\"events\":0", "\"ram_adoption\":{\"calls\":0", "\"qssd_describe\":{",
                            "\"nvme\":{\"rule_reads\":0", "\"causal_wait\":{\"enabled\":false", "\"resumed_by\":{\"cell_changed\":0",
                            "\"not_a_wait\":{\"state\":0"})
      require(state.find(key) != std::string::npos, std::string("the state domain section lacks ") + key);
    const auto composer = object(state, "composer");
    for (const auto* key : {"fixed_word_rmw_steps", "data_search_steps", "data_search_rule_steps", "memory_multi_sum_steps"})
      require(number(composer, key) == 0, std::string("unexecuted memory law retired work in ") + key);
    // Laplace 10: the law of counting loops and zeroing by region belong to the highest level only.
    const bool computes = expected >= Session::kStateLevelEvolution;
    const std::string on = computes ? "true" : "false";
    for (const auto& key : {"\"evolution\":{\"enabled\":" + on + ",\"counting_loops_answered\":0,\"steps_not_executed\":0",
                            "\"zero_regions\":{\"enabled\":" + on + ",\"regions\":0,\"region_pages\":0",
                            std::string("\"not_answered\":{\"few_rounds_left\":0,\"not_a_fixed_step\":0}"),
                            std::string("\"resolution\":{\"scope\":\"steps_retired_by_all_processors\",\"governed_steps\":"),
                            std::string("\"resolved_by_law_steps\":0,\"of_them\":{\"counting_loops\":0,\"composed_laws\":0,\"composed_memory_laws\":0,\"zero_regions\":0}"),
                            std::string("\"memory\":{\"loops_resolved\":0,\"steps_not_executed\":0,\"regions\":0,\"fill_bytes\":0,\"copy_bytes\":0,\"whole_pages\":0,\"not_answered\":{\"unreadable\":0"),
                            std::string("\"retiros_posteriores_observados_sin_duplicar\":0"),
                            std::string("\"composer\":{\"enabled\":") + (expected >= Session::kStateLevelComposer ? "true" : "false") +
                                ",\"laws_composed\":0,\"laws_reused\":0,\"laws\":{\"resolvable\":0,\"incomplete\":0",
                            std::string("\"not_answered\":{\"unreadable\":0,\"moving_bound\":0,\"not_fixed_step\":0,\"few_rounds\":0,\"not_worth\":0,\"layout\":0,\"guard\":0},\"medicion_few_rounds\":{"),
                            std::string("\"infinitecore_in_these_laws\":0"),
                            std::string("\"evolution\":{\"published\":0")})
      require(state.find(key) != std::string::npos, "the state domain section lacks " + key);
  }
}

void firmware_handoff_profile_contract() {
  using Profile = reverse_windows::BootProfile;
  constexpr auto interval = Profile::kMinCheckpointSteps;
  auto pc = std::make_unique<cosmic_pc::PcMachine>();
  auto board = std::make_unique<reverse_windows::PcMotherboardC06>(*pc);
  Profile profile(interval);
  profile.begin(*pc, *board);
  for (unsigned i = 1; i <= 75; ++i) {
    if (i == 4 || i == 17) profile.note_firmware_handoff(i * interval - 1);
    pc->cpu.instructions = i * interval;
    profile.after_run(*pc, *board);
  }
  std::ostringstream out;
  profile.write_json(out, *pc, *board);
  const auto report = out.str();
  const auto handoff = object(report, "exit_boot_services");
  require(number(handoff, "bsp_steps_at_event") == 4 * interval - 1,
          "exit boot services must retain the first successful handoff");
  const std::string marker = "\"from_steps\":";
  auto at = handoff.find(marker);
  for (unsigned i = 3; i < 67; ++i) {
    require(at != std::string::npos && std::stoull(handoff.substr(at + marker.size())) == i * interval,
            "lost an early comparison interval after exit boot services");
    at = handoff.find(marker, at + marker.size());
  }
  require(at == std::string::npos && number(report.substr(field(report, "checkpoints")), "from_steps") == 67 * interval,
          "the handoff archive must preserve its limit and the rolling checkpoints");
  profile.begin(*pc, *board);
  std::ostringstream restarted;
  profile.write_json(restarted, *pc, *board);
  require(restarted.str().find("\"exit_boot_services\":") == std::string::npos,
          "a new boot inherited the previous handoff archive");
}

int main(int argc, char** argv) {
  try {
    if (argc == 3 && std::string(argv[1]) == "--reports") {
      const std::filesystem::path parent(argv[2]);
      std::filesystem::create_directories(parent);
      for (std::size_t index = 1; ; ++index) {
        const auto candidate = parent / ("run-" + std::to_string(index));
        if (std::filesystem::create_directory(candidate)) {
          reports = candidate;
          break;
        }
      }
      std::cout << "Snapshot reports: " << reports.string() << '\n';
    } else if (argc != 1) throw std::invalid_argument("usage: diagnostic_session_snapshot_test [--reports DIRECTORY]");
    for (const auto source : {Session::BootSource::SelfTest, Session::BootSource::UefiCheck})
      for (const auto mode : {Session::RamRuleMode::Packed, Session::RamRuleMode::Seeded})
        session_contract(source, mode);
    halt_writer_contract();
    firmware_handoff_profile_contract();
    identity_contract();
    state_contract();
    std::cout << "DIAGNOSTIC_SESSION_SNAPSHOT_ALL_PASS checks=" << checks
              << " arm64_host=" << cosmic_pc::Cpu::ether_arm64_host()
              << " windows_booted=0 android_runtime_executed=0\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "DIAGNOSTIC_SESSION_SNAPSHOT_FAIL " << error.what() << '\n';
    return 1;
  }
}
