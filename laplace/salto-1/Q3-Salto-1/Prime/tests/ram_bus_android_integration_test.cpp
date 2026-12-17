#include "android_boot_session.hpp"
#include "ram_bus_probe.hpp"
#include "windows_halt_diagnostic.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <fcntl.h>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
#include <unistd.h>

namespace {
using Session = reverse_windows::AndroidBootSession;
using Memory = cosmic_pc::MemoryFabric;
using Cpu = cosmic_pc::Cpu;
using RuleMode = Session::RamRuleMode;
constexpr std::uint64_t logical_bytes = 64ULL << 30;
unsigned checks = 0;
std::filesystem::path reports;

// This executable tests the selected APK profile, including either state of
// the optional span reader. Native diagnostics must report those exact switches.
static_assert(Memory::kUsesStateRam && Memory::kRamBusBits == MUNDO_X_RAM_BUS_BITS && Memory::kRamBusBytes == MUNDO_X_RAM_BUS_BITS / 8);
static_assert(reverse_windows::kQramPackedBuild && reverse_windows::kQramIsoReferences);
constexpr bool configured_read_spans = MUNDO_X_EXPERIMENTAL_RAM_READ_SPANS == 1;
static_assert(MUNDO_X_EXPERIMENTAL_RAM_READ_SPANS == 0 || MUNDO_X_EXPERIMENTAL_RAM_READ_SPANS == 1);
static_assert(reverse_windows::kRamReadSpansEnabled == configured_read_spans);

void require(bool condition, const std::string& message) {
  ++checks;
  if (!condition) throw std::runtime_error(message);
}

std::size_t field_start(const std::string& json, const std::string& name) {
  const auto key = '"' + name + "\":";
  const auto found = json.find(key);
  require(found != std::string::npos, "Missing JSON field: " + name);
  return found + key.size();
}

void field_is(const std::string& json, const std::string& name, const std::string& value) {
  const auto at = field_start(json, name);
  require(json.compare(at, value.size(), value) == 0 &&
              at + value.size() < json.size() &&
              (json[at + value.size()] == ',' || json[at + value.size()] == '}'),
          "Unexpected JSON value for " + name + ": expected " + value);
}

std::uint64_t number(const std::string& json, const std::string& name) {
  const auto at = field_start(json, name);
  require(at < json.size() && json[at] >= '0' && json[at] <= '9',
          "Expected unsigned JSON value: " + name);
  std::size_t used = 0;
  const auto value = std::stoull(json.substr(at), &used);
  require(at + used < json.size() && (json[at + used] == ',' || json[at + used] == '}'),
          "Invalid unsigned JSON value: " + name);
  return value;
}

std::string object(const std::string& json, const std::string& name) {
  const auto at = field_start(json, name);
  require(at < json.size() && json[at] == '{', "Expected JSON object: " + name);
  unsigned depth = 0;
  bool quoted = false, escaped = false;
  for (std::size_t i = at; i < json.size(); ++i) {
    const auto c = json[i];
    if (quoted) {
      if (escaped) escaped = false;
      else if (c == '\\') escaped = true;
      else if (c == '"') quoted = false;
    } else if (c == '"') quoted = true;
    else if (c == '{') ++depth;
    else if (c == '}' && !--depth) return json.substr(at, i - at + 1);
  }
  throw std::runtime_error("Unterminated JSON object: " + name);
}

void save(const std::string& name, const std::string& json) {
  if (reports.empty()) return;
  const auto path = reports / (name + ".json");
  require(!std::filesystem::exists(path), "Refusing to overwrite report: " + path.string());
  std::ofstream out(path);
  out << json << '\n';
  require(bool(out), "Cannot save report: " + path.string());
}

void check_transport_profile(const std::string& json, bool full,
                             RuleMode mode = RuleMode::Packed, std::uint64_t seed = 0) {
  const bool seeded = mode == RuleMode::Seeded;
  const auto ram = object(json, "ram_profile");
  field_is(ram, "memory_backend", seeded ? "\"qram-seeded\"" : "\"qram-packed\"");
  field_is(ram, "ram_rule_mode", seeded ? "\"seeded\"" : "\"packed\"");
  field_is(ram, "ram_seed_hex", seeded ? '"' + reverse_windows::ram_seed_hex(seed) + '"' : "null");
  require(number(ram, "usable_bytes") == logical_bytes, "Guest must retain 64 GiB usable RAM");
  field_is(ram, "ram_bus_width_bits", std::to_string(Memory::kRamBusBits));
  field_is(ram, "ram_bus_transfer_bytes", std::to_string(Memory::kRamBusBytes));
  field_is(ram, "ram_read32_enabled", "true");
  field_is(ram, "ram_read32_scope", "\"aligned-compact-rules\"");
  field_is(ram, "ram_read_spans_enabled", configured_read_spans ? "true" : "false");
  field_is(ram, "ram_read_spans_scope", "\"generated-rules\"");
  field_is(ram, "ram_read_spans_max_bytes", std::to_string(cosmic_pc::EtherStateRam::kReadSpanMaxBytes));
  // Compilation of the experiment does not make a zero-based packed guest a
  // generated-rule session. The separate generated probe must not change this.
  field_is(ram, "ram_read_spans_session_eligible", configured_read_spans && seeded ? "true" : "false");
  if (full) {
    field_is(ram, "field_seeded", seeded ? "true" : "false");
    if (seeded) {
      field_is(ram, "field_writes", "true");
      require(number(ram, "field_seed") == seed, "Runtime seed must retain all 64 bits");
      require(number(ram, "field_boot_zero_bytes") == (1ULL << 20), "Firmware prefix must remain zero-based");
    }
    field_is(ram, "spilled_pages", "0");
    field_is(ram, "spilled_bytes", "0");
    field_is(ram, "spill_reads", "0");
    field_is(ram, "spill_writes", "0");
    require(number(ram, "address_space_bytes") == reverse_windows::PcMotherboardC06::kPrimeRamAddressSpaceBytes,
            "Guest address space must include the existing PCI/APIC holes");
  }
}

void check_probe_json(const std::string& probe) {
  for (const auto* name : {"passed", "isolated", "packed_read32", "no_backing", "reads_preserved_state"})
    field_is(probe, name, "true");
  field_is(probe, "ram_read_spans_enabled", configured_read_spans ? "true" : "false");
  // OFF is an unexecuted optional probe, represented by null, never a fake pass.
  field_is(probe, "generated_reads", configured_read_spans ? "true" : "null");
  field_is(probe, "scope", "\"isolated-memory-fabric\"");
  field_is(probe, "ram_bus_width_bits", std::to_string(Memory::kRamBusBits));
  field_is(probe, "ram_bus_transfer_bytes", std::to_string(Memory::kRamBusBytes));
  require(number(probe, "logical_bytes") == logical_bytes, "Probe must cover the 64 GiB logical range");
  field_is(probe, "packed_read32_cases", "4");
  field_is(probe, "generated_read_cases", configured_read_spans ? "12" : "0");
  for (const auto* name : {"spilled_pages", "backing_reads", "backing_writes"})
    field_is(probe, name, "0");
}

void check_standalone_probe() {
  Memory unrelated(logical_bytes, 32 * Memory::kPageSize);
  unrelated.configure_qram_packed();
  std::array<std::uint8_t, 37> sentinel{}, after{};
  for (std::size_t i = 0; i < sentinel.size(); ++i) sentinel[i] = std::uint8_t(i * 29 + 7);
  unrelated.write_block(logical_bytes - sentinel.size(), sentinel.data(), sentinel.size());
  const auto before = unrelated.metrics();
  require(!reverse_windows::ram_read_spans_session_eligible(unrelated), "Packed eligibility must be false");
  const auto probe = reverse_windows::run_ram_bus_probe();
  require(probe.passed && probe.packed_read32 &&
              (configured_read_spans ? probe.generated_reads.value_or(false) : !probe.generated_reads.has_value()) &&
              probe.no_backing && probe.reads_preserved_state && probe.logical_bytes == logical_bytes,
          "Isolated RAM transport probe failed");
  require(probe.spilled_pages == 0 && probe.backing_reads == 0 && probe.backing_writes == 0,
          "Isolated probe must perform no page backing I/O");
  unrelated.read_block(logical_bytes - after.size(), after.data(), after.size());
  const auto final = unrelated.metrics();
  require(after == sentinel && before.allocated_bytes == final.allocated_bytes &&
              before.metadata_bytes == final.metadata_bytes && before.allocated_pages == final.allocated_pages &&
              before.pattern_delta_pages == final.pattern_delta_pages && !unrelated.has_page_backing(),
          "Isolated probe must preserve another fabric's data and retained state");
  std::ostringstream json;
  probe.write_json(json);
  check_probe_json(json.str());
  save("standalone_probe", json.str());

  Memory generated(logical_bytes, 16 * Memory::kPageSize);
  require(!reverse_windows::ram_read_spans_session_eligible(generated), "Zero background is not generated");
  generated.configure_seeded_field(0x123456789abcdef0ULL, 0);
  require(reverse_windows::ram_read_spans_session_eligible(generated) == configured_read_spans,
          "Seeded eligibility must follow the compiled span-reader policy");
  require(!reverse_windows::ram_read_spans_session_eligible(unrelated), "Eligibility must belong to its fabric");
}

void check_session_diagnostics() {
  constexpr auto mib = 1ULL << 20;
  const auto profile = Session::ram_profile(768 * mib, 256 * mib, false, true);
  // The APK's Java/JNI entry points pass an empty RAM cache directory. Exercise
  // that profile without altering the inherited optional-backing API.
  for (const bool native_uefi : {false, true}) {
    const auto preflight = Session::check_hardware({}, -1, 0, {}, profile, {}, {}, native_uefi);
    check_transport_profile(preflight, true);
    field_is(object(preflight, "checks"), "ram_transport", "true");
    field_is(object(preflight, "checks"), "quantum_ram_guest", "true");
    check_probe_json(object(preflight, "ram_transport_probe"));
    save(native_uefi ? "preflight_uefi" : "preflight_bios", preflight);
  }
  for (const auto source : {Session::BootSource::SelfTest, Session::BootSource::UefiCheck}) {
    const auto name = source == Session::BootSource::SelfTest ? "self_test" : "uefi_check";
    Session session({}, 0, source, -1, 0, profile);
    require(!session.has_ram_reclaim_backing(), "APK profile must not attach RAM backing");
    const auto before = session.diagnostic(false);
    const auto ram_before = object(before, "ram_profile");
    const auto steps_before = session.session_steps();
    const auto standalone = reverse_windows::run_ram_bus_probe();
    require(standalone.passed, "Repeated isolated probe failed");
    for (const bool detailed : {false, true}) {
      const auto diagnostic = session.diagnostic(detailed);
      const auto guest = session.guest_diagnostic(detailed);
      check_transport_profile(diagnostic, true);
      check_transport_profile(guest, false);
      check_probe_json(object(diagnostic, "ram_transport_probe"));
      check_probe_json(object(guest, "ram_transport_probe"));
      field_is(diagnostic, "source", '"' + std::string(source == Session::BootSource::SelfTest ?
                                                       "self-test" : "uefi-check") + '"');
      const auto ram_after = object(diagnostic, "ram_profile");
      for (const auto* field : {"resident_payload_bytes", "resident_metadata_bytes", "resident_dense_pages",
                               "pattern_pages", "pattern_delta_pages", "spill_reads", "spill_writes"})
        require(number(ram_before, field) == number(ram_after, field),
                std::string("Diagnostics or isolated probe changed guest state: ") + field);
      save(std::string(name) + (detailed ? "_full" : "_compact"), diagnostic);
      save(std::string(name) + (detailed ? "_guest_full" : "_guest_compact"), guest);
    }
    require(session.session_steps() == steps_before, "Diagnostics/probe must not execute the active guest");
    session.step(64);
    const auto progressed = session.guest_diagnostic(false);
    check_transport_profile(progressed, false);
    check_probe_json(object(progressed, "ram_transport_probe"));
    require(session.session_steps() > steps_before, "Synthetic guest must still execute after diagnostics");
    require(!session.has_ram_reclaim_backing(), "Guest execution must preserve the no-backing profile");
    save(std::string(name) + "_after_execution", progressed);
  }
  std::cout << "RAM_BUS_ANDROID_CONNECTION_PASS bus_bits=" << Memory::kRamBusBits
            << " read32=1 read_spans=" << (configured_read_spans ? 1 : 0)
            << " packed_spans_eligible=0 usable_bytes=68719476736 no_qssd_ram=1 android_executed=0\n";
}

class TestDirectory {
 public:
  TestDirectory() {
    auto pattern = (std::filesystem::temp_directory_path() / "reverse-ram-seeded-XXXXXX").string();
    require(::mkdtemp(pattern.data()) != nullptr, "Cannot create private fixture directory");
    path = pattern;
  }
  ~TestDirectory() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
  std::filesystem::path path;
};

void check_seeded_profile() {
  TestDirectory directory;
  const auto packed_profile = Session::ram_profile(768ULL << 20, 256ULL << 20, false, true);
  require(packed_profile.ram_rule_mode == RuleMode::Packed && packed_profile.ram_seed == 0,
          "Inherited C++ callers must retain the packed default");
  Session packed({}, 0, Session::BootSource::SelfTest, -1, 0, packed_profile);
  const auto packed_before = object(packed.diagnostic(false), "ram_profile");
  const auto packed_steps = packed.session_steps();
  for (const std::uint64_t seed : {std::uint64_t{0}, std::uint64_t{0xfedcba9876543210ULL}}) {
    auto profile = packed_profile;
    profile.ram_rule_mode = RuleMode::Seeded;
    profile.ram_seed = seed;
    const auto tag = reverse_windows::ram_seed_hex(seed).substr(2);
    const auto preflight = Session::check_hardware({}, -1, 0, {}, profile, directory.path, {}, true);
    check_transport_profile(preflight, true, RuleMode::Seeded, seed);
    field_is(object(preflight, "checks"), "ram_transport", "true");
    field_is(object(preflight, "ram_profile"), "spill_mode", "\"disabled\"");
    save("seeded_" + tag + "_preflight", preflight);
    for (const auto source : {Session::BootSource::SelfTest, Session::BootSource::UefiCheck}) {
      const auto name = source == Session::BootSource::SelfTest ? "bios" : "uefi";
      Session session({}, 0, source, -1, 0, profile, directory.path);
      require(!session.has_ram_reclaim_backing(), "Seeded mode must refuse the legacy RAM backing directory");
      // Choosing another profile for a later session cannot change this one.
      profile.ram_seed ^= UINT64_MAX;
      profile.ram_rule_mode = RuleMode::Packed;
      for (const bool detailed : {false, true}) {
        const auto diagnostic = session.diagnostic(detailed);
        const auto guest = session.guest_diagnostic(detailed);
        check_transport_profile(diagnostic, true, RuleMode::Seeded, seed);
        check_transport_profile(guest, false, RuleMode::Seeded, seed);
        save("seeded_" + tag + '_' + name + (detailed ? "_full" : "_compact"), diagnostic);
        save("seeded_" + tag + '_' + name + (detailed ? "_guest_full" : "_guest_compact"), guest);
      }
      session.step(128);
      check_transport_profile(session.diagnostic(false), true, RuleMode::Seeded, seed);
      require(!session.has_ram_reclaim_backing(), "Seeded execution must not enable RAM backing");
      profile.ram_seed = seed;
      profile.ram_rule_mode = RuleMode::Seeded;
    }
  }
  const auto packed_after = object(packed.diagnostic(false), "ram_profile");
  require(packed_after == packed_before && packed.session_steps() == packed_steps,
          "Creating seeded sessions must not change a live packed session");
  auto invalid = packed_profile;
  invalid.ram_rule_mode = static_cast<RuleMode>(2);
  bool rejected = false;
  try { Session session({}, 0, Session::BootSource::SelfTest, -1, 0, invalid); }
  catch (const std::invalid_argument&) { rejected = true; }
  require(rejected, "An invalid native RAM mode must be rejected");
  std::cout << "RAM_SEEDED_PROFILE_PASS seeds=2 immutable_session_selection=1 "
               "packed_session_preserved=1 firmware_zero_prefix=1048576 backing_io=0\n";
}

using Bytes = std::vector<std::uint8_t>;
void put(std::uint8_t* output, std::uint64_t value, unsigned width) {
  for (unsigned i = 0; i < width; ++i) output[i] = static_cast<std::uint8_t>(value >> (8 * i));
}

std::uint8_t original_byte(RuleMode mode, std::uint64_t seed, std::uint64_t address) {
  if (mode == RuleMode::Packed || address < (1ULL << 20)) return 0;
  // Independent byte oracle; no call to CoordinateRule or MemoryFabric.
  auto value = seed + (address / 8 + 1) * 0x9e3779b97f4a7c15ULL;
  value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ULL;
  value = (value ^ (value >> 27)) * 0x94d049bb133111ebULL;
  value ^= value >> 31;
  return static_cast<std::uint8_t>(value >> (8 * (address % 8)));
}

struct RealSessionFixture {
  static constexpr std::uint64_t image_base = 16ULL << 20;
  static constexpr std::uint64_t top = reverse_windows::PcMotherboardC06::kPrimeRamAddressSpaceBytes;
  static constexpr std::uint64_t source = top - 8192, destination = top - 16384;
  static constexpr std::uint64_t success = 0x5350414e53323536ULL;
  static constexpr std::uint64_t failure = 0x4641494c42555321ULL;
  struct Range { unsigned offset, count; };
  static constexpr std::array<Range, 12> ranges{{
      {0,32}, {32,32}, {1,17}, {7,31}, {9,63}, {37,127}, {0,256}, {37,32},
      {4096-15,31}, {8192-32,32}, {8192-17,17}, {0,257}}};
  Bytes pe;

  RealSessionFixture(RuleMode mode, std::uint64_t seed) {
    constexpr std::size_t raw_bytes = 8192, data_offset = 4096;
    constexpr std::uint64_t allocation_pointer = 0x9df80;
    Bytes code, literals;
    std::vector<std::size_t> failures;
    const auto emit = [&](std::initializer_list<std::uint8_t> bytes) { code.insert(code.end(), bytes); };
    const auto immediate = [&](std::uint64_t value, unsigned width) {
      const auto at = code.size(); code.resize(at + width); put(code.data() + at, value, width);
    };
    const auto mov = [&](unsigned reg, std::uint64_t value) {
      emit({static_cast<std::uint8_t>(reg < 8 ? 0x48 : 0x49), static_cast<std::uint8_t>(0xb8 + (reg & 7))});
      immediate(value, 8);
    };
    const auto unequal = [&] { emit({0x0f,0x85}); failures.push_back(code.size()); immediate(0,4); };
    const auto service = [&](unsigned slot, std::uint64_t a, std::uint64_t b, std::uint64_t c,
                             std::uint64_t d = 0) {
      mov(1,a); mov(2,b); mov(8,c); mov(9,d);
      emit({0x49,0x8b,0x84,0x24}); immediate(24 + slot * 8,4); // RAX = R12->service.
      emit({0x48,0x83,0xec,0x28,0xff,0xd0,0x48,0x83,0xc4,0x28,0x48,0x85,0xc0});
      unequal();
    };
    emit({0xfa,0xfc,0x4c,0x8b,0x62,0x60}); // CLI; CLD; R12 = SystemTable->BootServices.
    mov(15,0);
    mov(0,destination); mov(3,allocation_pointer); emit({0x48,0x89,0x03});
    service(2,2,2,4,allocation_pointer); // AllocateAddress, LoaderData, four high pages.
    mov(3,source);
    std::uint64_t untouched = 0;
    for (unsigned i = 0; i < 8; ++i) untouched |= std::uint64_t(original_byte(mode,seed,source+i)) << (8*i);
    emit({0x48,0x8b,0x03}); mov(1,untouched); emit({0x48,0x39,0xc8}); unequal();
    constexpr std::array<unsigned,7> offsets{5,39,127,253,4089,4098,8191};
    constexpr std::array<std::uint8_t,7> masks{0x31,0x53,0x75,0x97,0xb9,0xdb,0xfd};
    for (std::size_t i = 0; i < offsets.size(); ++i) {
      emit({0xc6,0x83}); immediate(offsets[i],4);
      immediate(original_byte(mode,seed,source+offsets[i]) ^ masks[i],1);
    }
    emit({0xf0,0xff,0x43,0x50}); // LOCK INC dword [RBX+80], preserving neighboring bytes.
    std::uint32_t locked = 0;
    for (unsigned i = 0; i < 4; ++i) locked |= std::uint32_t(original_byte(mode,seed,source+80+i)) << (8*i);
    ++locked;
    const auto expected = [&](unsigned offset) {
      auto value = original_byte(mode,seed,source+offset);
      for (std::size_t i = 0; i < offsets.size(); ++i) if (offset == offsets[i]) value ^= masks[i];
      if (offset >= 80 && offset < 84) value = static_cast<std::uint8_t>(locked >> (8*(offset-80)));
      return value;
    };
    for (const auto& range : ranges) {
      service(42,destination+15,range.count+2,0xa5); // Guarded destination, including both neighboring bytes.
      service(41,destination+16,source+range.offset,range.count);
      const auto expected_address = image_base + 0x1000 + data_offset + literals.size();
      literals.push_back(0xa5);
      for (unsigned i = 0; i < range.count; ++i) literals.push_back(expected(range.offset+i));
      literals.push_back(0xa5);
      mov(6,destination+15); mov(7,expected_address); mov(1,range.count+2);
      emit({0xf3,0xa6}); unequal(); // Guest REPE CMPSB compares every byte and both guards.
      // A second comparison proves CopyMem did not modify its source.
      mov(6,source+range.offset); mov(7,expected_address+1); mov(1,range.count);
      emit({0xf3,0xa6}); unequal();
      emit({0x49,0xff,0xc7}); // Count only completed, independently verified copies.
    }
    mov(0,success); emit({0xf4});
    const auto failed = code.size(); mov(0,failure); emit({0xf4});
    for (const auto at : failures) put(code.data()+at, static_cast<std::uint32_t>(failed-(at+4)),4);
    require(code.size() < data_offset && literals.size() <= raw_bytes-data_offset,
            "Synthetic EFI program exceeded its section");

    pe.resize(512+raw_bytes);
    auto* p = pe.data();
    put(p,0x5a4d,2); put(p+0x3c,0x80,4);
    constexpr unsigned header=0x80, optional=header+24, section=optional+0xf0;
    put(p+header,0x4550,4); put(p+header+4,0x8664,2); put(p+header+6,1,2); put(p+header+20,0xf0,2);
    put(p+optional,0x20b,2); put(p+optional+16,0x1000,4); put(p+optional+24,image_base,8);
    put(p+optional+32,0x1000,4); put(p+optional+36,512,4); put(p+optional+56,0x1000+raw_bytes,4);
    put(p+optional+60,512,4); put(p+optional+68,10,2);
    std::memcpy(p+section,".text",5); put(p+section+8,raw_bytes,4); put(p+section+12,0x1000,4);
    put(p+section+16,raw_bytes,4); put(p+section+20,512,4); put(p+section+36,0x60000020,4);
    std::copy(code.begin(),code.end(),p+512);
    std::copy(literals.begin(),literals.end(),p+512+data_offset);
  }

  Bytes iso() const {
    constexpr unsigned block=2048, blocks=128, image=32, fat_sectors=48, file=64;
    Bytes bytes(blocks*block);
    auto* p=bytes.data();
    for (unsigned n : {16U,17U,18U}) { std::memcpy(p+n*block+1,"CD001",5); p[n*block+6]=1; }
    p[16*block]=1; p[18*block]=255;
    std::memcpy(p+17*block+7,"EL TORITO SPECIFICATION",23); put(p+17*block+0x47,19,4);
    auto* catalog=p+19*block;
    catalog[0]=1; catalog[1]=0xef; catalog[30]=0x55; catalog[31]=0xaa;
    unsigned checksum=0;
    for (unsigned i=0;i<32;i+=2) checksum+=catalog[i]+256U*catalog[i+1];
    put(catalog+28,static_cast<std::uint16_t>(0-checksum),2);
    catalog[32]=0x88; put(catalog+38,fat_sectors,2); put(catalog+40,image,4);
    auto* fat=p+image*block;
    put(fat+11,512,2); fat[13]=1; put(fat+14,1,2); fat[16]=1; put(fat+17,16,2);
    put(fat+19,fat_sectors,2); fat[21]=0xf8; put(fat+22,1,2); fat[510]=0x55; fat[511]=0xaa;
    auto* table=fat+512; put(table,0xfffff8,3);
    const auto cluster=[&](unsigned id,unsigned next) {
      const auto at=id*3/2, shift=(id&1)*4;
      const auto old=unsigned(table[at])+256U*table[at+1];
      put(table+at,(old&~(0xfffU<<shift))|(next<<shift),2);
    };
    cluster(2,0xfff); cluster(3,0xfff);
    const auto count=static_cast<unsigned>((pe.size()+511)/512);
    for (unsigned i=0;i<count;++i) cluster(4+i,i+1==count?0xfff:5+i);
    const auto fat_record=[&](unsigned sector,const char* name,unsigned attr,unsigned first,unsigned size) {
      auto* row=fat+sector*512; std::memcpy(row,name,11); row[11]=attr; put(row+26,first,2); put(row+28,size,4);
    };
    fat_record(2,"EFI        ",16,2,0); fat_record(3,"BOOT       ",16,3,0);
    fat_record(4,"BOOTX64 EFI",0,4,pe.size()); std::copy(pe.begin(),pe.end(),fat+5*512);
    const auto both=[&](std::uint8_t* out,std::uint64_t value,unsigned width) {
      put(out,value,width); for (unsigned i=0;i<width;++i) out[width+i]=static_cast<std::uint8_t>(value>>(8*(width-1-i)));
    };
    const auto record=[&](std::uint8_t* out,unsigned first,unsigned size,bool directory,std::string_view name) {
      const auto length=static_cast<unsigned>((33+name.size()+1)&~std::size_t{1});
      out[0]=length; both(out+2,first,4); both(out+10,size,4); out[25]=directory?2:0;
      both(out+28,1,2); out[32]=name.size(); std::memcpy(out+33,name.data(),name.size()); return length;
    };
    both(p+16*block+80,blocks,4); both(p+16*block+120,1,2); both(p+16*block+124,1,2);
    both(p+16*block+128,block,2);
    record(p+16*block+156,20,block,true,std::string_view("\0",1));
    for (unsigned dir=20;dir<=22;++dir) {
      auto* row=p+dir*block;
      auto offset=record(row,dir,block,true,std::string_view("\0",1));
      offset+=record(row+offset,dir==20?20:dir-1,block,true,std::string_view("\1",1));
      if (dir==20) record(row+offset,21,block,true,"EFI");
      else if (dir==21) record(row+offset,22,block,true,"BOOT");
      else record(row+offset,file,pe.size(),false,"BOOTX64.EFI;1");
    }
    std::copy(pe.begin(),pe.end(),p+file*block);
    return bytes;
  }
};

std::uint64_t register_value(const std::string& diagnostic,unsigned index) {
  const auto machine=object(diagnostic,"machine");
  auto at=field_start(machine,"regs");
  require(machine.at(at++)=='[',"Missing register array");
  for (unsigned i=0;i<index;++i) {
    at=machine.find(',',at); require(at!=std::string::npos,"Truncated register array"); ++at;
  }
  return std::stoull(machine.substr(at));
}

void check_real_session(RuleMode mode,std::uint64_t seed) {
  TestDirectory directory;
  const RealSessionFixture fixture(mode,seed);
  const auto bytes=fixture.iso();
  const auto iso=directory.path/"ram-copies.iso", disk=directory.path/"system.rqvd";
  { std::ofstream out(iso,std::ios::binary); out.write(reinterpret_cast<const char*>(bytes.data()),bytes.size());
    require(bool(out),"Cannot save real-session ISO fixture"); }
  struct Descriptor { int value; ~Descriptor() { if (value>=0) ::close(value); } } fd{::open(iso.c_str(),O_RDONLY|O_CLOEXEC)};
  require(fd.value>=0,"Cannot open real-session ISO fixture");
  auto profile=Session::ram_profile(768ULL<<20,256ULL<<20,false,true);
  profile.ram_rule_mode=mode; profile.ram_seed=seed;
  Session session(disk,1,Session::BootSource::UefiUsbInstaller,fd.value,bytes.size(),profile);
  require(!session.has_ram_reclaim_backing(),"Real installer session must not attach RAM backing");
  unsigned copies=0,failed_services=0,allocations=0;
  session.set_boot_trace([&](const reverse_windows::PrimeUefiTraceEvent& event) {
    if (event.service==41) { ++copies; failed_services+=event.status!=0; }
    if (event.service==2 && !event.status) ++allocations;
  },{});
  auto status=Session::Step::Running;
  for (unsigned turn=0;turn<128 && status==Session::Step::Running;++turn) status=session.step(4096);
  const auto diagnostic=session.diagnostic();
  const auto guest=session.guest_diagnostic(true);
  const auto tag=std::string(mode==RuleMode::Seeded?"seeded_":"packed_")+reverse_windows::ram_seed_hex(seed).substr(2);
  save("real_session_"+tag,diagnostic);
  save("real_session_"+tag+"_guest",guest);
  require(status==Session::Step::Halted,"Real EFI copy fixture did not halt successfully: "+diagnostic);
  require(register_value(diagnostic,Cpu::EAX)==RealSessionFixture::success &&
              register_value(diagnostic,Cpu::R15)==RealSessionFixture::ranges.size(),
          "Guest byte oracle/guards/LOCK failed, completed copies="+std::to_string(register_value(diagnostic,Cpu::R15)));
  require(copies==RealSessionFixture::ranges.size() && !failed_services && allocations==1,
          "The real guest did not execute all EFI CopyMem calls and its high-memory allocation");
  check_transport_profile(diagnostic,true,mode,seed);
  check_transport_profile(guest,false,mode,seed);
  field_is(diagnostic,"source","\"uefi-usb3\"");
  field_is(object(diagnostic,"machine"),"cpu_mode","\"long64\"");
  require(number(object(diagnostic,"ram_profile"),"pattern_delta_pages")>=2,
          "The guest must retain compact source-page corrections");
  require(diagnostic.find("\"ram_transport_probe\":")==std::string::npos,
          "The actual installer session must not be substituted with the isolated transport probe");
  require(!session.has_ram_reclaim_backing(),"Real EFI execution must preserve the no-backing profile");
  const auto steps=session.session_steps();
  const auto stable=object(session.diagnostic(false),"ram_profile");
  require(stable==object(diagnostic,"ram_profile") && session.session_steps()==steps,
          "Diagnostics must preserve the real guest's RAM and execution state");
  std::cout << "RAM_REAL_EFI_SESSION_PASS mode=" << (mode==RuleMode::Seeded?"seeded":"packed")
            << " seed=" << reverse_windows::ram_seed_hex(seed) << " copies=" << copies
            << " x86_byte_oracle=1 guards=1 lock_inc=1 source_preserved=1 high_last_byte="
            << RealSessionFixture::top-1 << " no_isolated_probe=1 backing_io=0 windows_booted=0 android_executed=0\n";
}

void check_windows_halt() {
  cosmic_pc::PcMachine pc(32ULL << 20, 1ULL << 20);
  auto& cpu = pc.cpu;
  auto& memory = cpu.memory;
  memory.configure_qram_packed();
  pc.boot_long_mode_demo();
  pc.run(10000);
  require(cpu.is_long_mode() && cpu.cpl() == 0 && cpu.halted && !cpu.fault,
          "Synthetic fixture must enter ring-0 long mode through the x86 boot program");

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

  std::vector<std::uint8_t> before(0x14000), after(before.size());
  memory.read_block(pml4, before.data(), before.size());
  memory.enable_write_watch(pml4, before.size(), before.size());
  memory.acknowledge_write_watch();
  const auto metrics_before = memory.metrics();
  const auto registers = cpu.regs;
  const auto instructions = cpu.instructions;
  const auto cr2 = cpu.cr2;
  const auto flags = cpu.eflags;
  const auto inspect = [&] {
    std::ostringstream json;
    require(reverse_windows::write_windows2965_halt_diagnostic(json, cpu), "Expected halt signature was not recognized");
    return json.str();
  };
  const auto json = inspect();
  field_is(json, "bugcheck_code", "\"0x0000000000000139\"");
  require(json.find("\"bugcheck_params\":[\"0x123456789abcdef0\",\"0xfffff80001234567\","
                    "\"0x0000000000000000\",\"0x00000000feedbeef\"]") != std::string::npos,
          "ESP.12.7 must retain all four exact bugcheck parameters");
  field_is(json, "shutdown_context", "\"0x1234abcd\"");
  field_is(json, "read_success", "true");
  cpu.eip = base + halt_rva + 0x9b;
  require(inspect() == json, "Last instruction in the diagnostic halt window must read the same globals");
  cpu.eip = base + halt_rva;
  memory.read_block(pml4, after.data(), after.size());
  const auto metrics_after = memory.metrics();
  require(before == after && !memory.write_watch()->pending(), "Halt inspection must not set PTE A/D bits or write RAM");
  require(cpu.regs == registers && cpu.instructions == instructions && cpu.cr2 == cr2 &&
              cpu.eflags == flags && cpu.halted && !cpu.fault,
          "Halt inspection must preserve CPU registers, fault and execution state");
  require(metrics_before.allocated_bytes == metrics_after.allocated_bytes &&
              metrics_before.metadata_bytes == metrics_after.metadata_bytes &&
              !memory.has_page_backing() && !metrics_after.spilled_pages &&
              !metrics_after.backing_reads && !metrics_after.backing_writes,
          "Halt inspection must preserve retained memory and perform no page backing I/O");
  save("windows_halt_globals", json);

  const auto reject = [&] {
    std::ostringstream out;
    require(!reverse_windows::write_windows2965_halt_diagnostic(out, cpu) && out.str().empty(),
            "An unverified halt must not emit partial or invented global values");
  };
  cpu.eip = base + halt_rva + 0x9c; reject();
  cpu.eip = base + halt_rva - 1; reject();
  cpu.eip = halt_rva; reject();
  cpu.eip = base + halt_rva;
  const auto cs = cpu.segments[Cpu::CS];
  cpu.segments[Cpu::CS] = cs | 3; reject(); cpu.segments[Cpu::CS] = cs;
  memory.write_byte(halt_page + (halt_rva & 4095), 0x90); reject();
  memory.write_byte(halt_page + (halt_rva & 4095), entry[0]);
  memory.write_byte(halt_page + (halt_rva & 4095) + 0x25, 0x90); reject();
  memory.write_byte(halt_page + (halt_rva & 4095) + 0x25, poll[0]);
  memory.write_byte(fence_page + (fence_rva & 4095), 0x90); reject();
  memory.write_byte(fence_page + (fence_rva & 4095), fence[0]);
  cpu.write64(pte(data_pt, bug_rva), 0);
  const auto unavailable_bugcheck = inspect();
  field_is(unavailable_bugcheck, "bugcheck_code", "null");
  require(unavailable_bugcheck.find("\"bugcheck_params\":[null,null,null,null]") != std::string::npos,
          "Unmapped bugcheck data must have null parameters");
  field_is(unavailable_bugcheck, "shutdown_context", "\"0x1234abcd\"");
  field_is(unavailable_bugcheck, "read_success", "false");
  cpu.write64(pte(data_pt, bug_rva), bug_page | 3);
  cpu.write64(pte(data_pt, shutdown_rva), 0);
  const auto unavailable_shutdown = inspect();
  field_is(unavailable_shutdown, "bugcheck_code", "\"0x0000000000000139\"");
  field_is(unavailable_shutdown, "shutdown_context", "null");
  field_is(unavailable_shutdown, "read_success", "false");
  require(!cpu.fault && cpu.cr2 == cr2, "Unavailable diagnostic mappings must not raise a guest fault");
  std::ostringstream unavailable;
  reverse_windows::write_unavailable_windows_halt(unavailable);
  require(unavailable.str() == "{\"bugcheck_code\":null,\"bugcheck_params\":[null,null,null,null],"
                               "\"shutdown_context\":null,\"read_success\":false}",
          "Unavailable halt JSON must preserve the ESP.12.7 schema");
  save("windows_halt_unavailable_bugcheck", unavailable_bugcheck);
  save("windows_halt_unavailable_shutdown", unavailable_shutdown);
  save("windows_halt_unavailable", unavailable.str());
  std::cout << "WINDOWS_HALT_DIAGNOSTIC_PASS globals=5 shutdown=1 signatures=3 "
               "pte_ad_unchanged=1 cpu_unchanged=1 synthetic_guest=1 windows_booted=0\n";
}
}  // namespace

int main(int argc, char** argv) try {
  enum class Suite { All, Transport, WindowsHalt, SeededProfile, RealSession };
  auto suite = Suite::All;
  std::optional<RuleMode> real_mode;
  std::uint64_t real_seed=0xfedcba9876543210ULL;
  for (int i = 1; i < argc; ++i) {
    const std::string_view argument(argv[i]);
    if (argument == "--transport-only") suite = Suite::Transport;
    else if (argument == "--windows-halt-only") suite = Suite::WindowsHalt;
    else if (argument == "--seeded-profile-only") suite = Suite::SeededProfile;
    else if (argument == "--real-session-only") suite = Suite::RealSession;
    else if (argument == "--ram-mode" && i+1<argc) {
      const std::string_view mode(argv[++i]);
      if (mode=="packed") real_mode=RuleMode::Packed;
      else if (mode=="seeded") real_mode=RuleMode::Seeded;
      else throw std::invalid_argument("--ram-mode must be packed or seeded");
    } else if (argument == "--seed" && i+1<argc) {
      const std::string value(argv[++i]);
      require(!value.empty() && value.size()<=16 && value.find_first_not_of("0123456789abcdefABCDEF")==std::string::npos,
              "--seed needs 1 through 16 unsigned hexadecimal digits");
      real_seed=std::stoull(value,nullptr,16);
    }
    else if (argument == "--reports" && i + 1 < argc) reports = argv[++i];
    else throw std::invalid_argument("Usage: ram_bus_android_integration_test "
                                     "[--transport-only|--windows-halt-only|--seeded-profile-only|--real-session-only] "
                                     "[--ram-mode packed|seeded] [--seed HEX] [--reports NEW_DIRECTORY]");
  }
  if (!reports.empty()) std::filesystem::create_directories(reports);
  if (suite == Suite::All || suite == Suite::Transport) {
    check_standalone_probe();
    check_session_diagnostics();
  }
  if (suite == Suite::All || suite == Suite::WindowsHalt) check_windows_halt();
  if (suite == Suite::All || suite == Suite::SeededProfile) check_seeded_profile();
  if (suite == Suite::All || suite == Suite::RealSession) {
    if (real_mode) check_real_session(*real_mode,real_seed);
    else {
      check_real_session(RuleMode::Packed,real_seed);
      check_real_session(RuleMode::Seeded,real_seed);
    }
  }
  std::cout << "RAM_BUS_ANDROID_INTEGRATION_PASS checks=" << checks
            << " bus_bits=" << Memory::kRamBusBits
            << " read_spans=" << (configured_read_spans ? 1 : 0)
            << " windows_booted=0 android_executed=0\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << "RAM_BUS_ANDROID_INTEGRATION_FAIL checks=" << checks << ": " << error.what() << '\n';
  return 1;
}
