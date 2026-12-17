#include "windows_bugcheck_capture.hpp"
#include "kd_minidump.hpp"
#include "kd_snapshot.hpp"
#include "pc_machine.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace reverse_windows;
using cosmic_pc::Cpu;
using cosmic_pc::DiagnosticReadStatus;
std::size_t checks = 0;
std::filesystem::path reports;

void require(bool ok, const std::string& message) {
  ++checks;
  if (!ok) throw std::runtime_error(message);
}
void le(std::uint8_t* out, std::uint64_t value, unsigned bytes) {
  for (unsigned i = 0; i < bytes; ++i) out[i] = std::uint8_t(value >> (8 * i));
}
void save(const std::string& name, const WindowsBugcheckCapture& capture) {
  if (reports.empty()) return;
  std::ofstream out(reports / (name + ".json"));
  write_windows_bugcheck_json(out, capture);
  out << '\n';
  require(bool(out), "Could not write capture JSON fixture");
}

// Synthetic paging/PE bytes only. No executable or PDB is redistributed.
struct Fixture {
  cosmic_pc::PcMachine pc{2ULL << 30, 1ULL << 20};
  Cpu& cpu = pc.cpu;
  std::uint64_t base, root, next_table = 0x200000, next_data = 0x1000000;
  std::map<std::uint64_t, std::uint64_t> pages;
  std::vector<std::uint64_t> tracked;
  const std::array<std::uint64_t,5> values{
      0x139, 0xfedcba9876543210ULL, 0xfffff80412345678ULL, 0, 0xffffffffffffffffULL};
  static constexpr std::uint32_t shutdown = 0xfedcba98;

  explicit Fixture(std::uint64_t image_base = 0xfffff80446400000ULL,
                   std::uint64_t page_root = 0x1ad000) : base(image_base), root(page_root) {
    cpu.memory.configure_qram_packed();
    pc.boot_long_mode_demo(); pc.run(10000);
    require(cpu.is_long_mode() && cpu.halted && !cpu.fault, "Synthetic CPU must enter long mode");
    cpu.use_windows_x64_profile();
    cpu.cr3 = root;
    cpu.efer |= 0x800;
    zero_page(root);
    cpu.eip = base + kBugcheck2965Profile.halt_rva;
    cpu.cr2 = 0x76543210;
  }

  void zero_page(std::uint64_t gpa) {
    std::array<std::uint8_t,4096> zero{};
    cpu.memory.write_block(gpa, zero.data(), zero.size());
    tracked.push_back(gpa);
  }
  std::uint64_t entry_address(std::uint64_t va, unsigned target, bool create = false) {
    auto table = root;
    for (unsigned level = 4; level >= target; --level) {
      const auto address = table + ((va >> (12 + 9 * (level - 1))) & 511) * 8;
      if (level == target) return address;
      auto entry = cpu.read64(address);
      if (!(entry & 1) && create) {
        const auto fresh = next_table; next_table += 0x1000;
        zero_page(fresh); entry = fresh | 3; cpu.write64(address, entry);
      }
      require((entry & 1) && !(entry & 0x80), "Fixture needs ordinary table entry");
      table = entry & 0x000ffffffffff000ULL;
    }
    throw std::runtime_error("Invalid fixture page level");
  }
  std::uint64_t map4k(std::uint64_t va, std::uint64_t gpa = 0) {
    va &= ~std::uint64_t{4095};
    if (!gpa) { gpa = next_data; next_data += 0x3000; }
    zero_page(gpa);
    cpu.write64(entry_address(va,1,true),gpa|3);
    pages[va] = gpa;
    return gpa;
  }
  void map_large(std::uint64_t va,std::uint64_t gpa,unsigned level,std::uint64_t extra = 0) {
    cpu.write64(entry_address(va,level,true),gpa|0x83|extra);
  }
  void write(std::uint64_t va,const std::uint8_t* data,std::size_t n) {
    while(n) {
      const auto page = va & ~std::uint64_t{4095};
      if (!pages.count(page)) map4k(page);
      const auto count = std::min<std::size_t>(n,4096-(va&4095));
      cpu.memory.write_block(pages.at(page)+(va&4095),data,count);
      data+=count;va+=count;n-=count;
    }
  }
  void image() {
    std::array<std::uint8_t,4096> header{};
    header[0]='M';header[1]='Z';le(header.data()+60,0x80,4);
    auto* nt=header.data()+0x80;
    le(nt,0x4550,4);le(nt+4,0x8664,2);le(nt+6,1,2);
    le(nt+8,0xf71f414a,4);le(nt+20,240,2);le(nt+22,0x22,2);
    auto* opt=nt+24;
    le(opt,0x20b,2);le(opt+24,0x140000000ULL,8);
    le(opt+32,4096,4);le(opt+36,512,4);le(opt+56,0x1046000,4);
    le(opt+60,0x400,4);le(opt+64,0x00a6a325,4);le(opt+68,1,2);
    le(opt+108,16,4);le(opt+112+6*8,0x1000,4);le(opt+112+6*8+4,28,4);
    write(base,header.data(),header.size());
    std::array<std::uint8_t,28> debug{};
    le(debug.data()+12,2,4);le(debug.data()+16,37,4);le(debug.data()+20,0x2000,4);
    // Intentionally wrong file offset: the loaded-image reader must use RVA.
    le(debug.data()+24,0xdeadbeef,4);
    write(base+0x1000,debug.data(),debug.size());
    std::array<std::uint8_t,37> rsds{};
    le(rsds.data(),0x53445352,4);
    constexpr std::array<std::uint8_t,16> guid{
      0x0c,0x4d,0x28,0x89,0xac,0xa6,0x27,0xc8,0x4b,0x9a,0x44,0xbd,0x5a,0xf9,0x29,0x0b};
    std::copy(guid.begin(),guid.end(),rsds.begin()+4);le(rsds.data()+20,1,4);
    constexpr char pdb[]="ntkrnlmp.pdb";
    std::copy(pdb,pdb+sizeof(pdb),rsds.begin()+24);
    write(base+0x2000,rsds.data(),rsds.size());
    std::array<std::uint8_t,40> bug{};
    for(unsigned i=0;i<values.size();++i)le(bug.data()+8*i,values[i],8);
    write(base+kBugcheck2965Profile.bugcheck_rva,bug.data(),bug.size());
    std::array<std::uint8_t,4> hal{};le(hal.data(),shutdown,4);
    write(base+kBugcheck2965Profile.shutdown_rva,hal.data(),hal.size());
  }
  void idt_anchor() {
    std::array<std::uint8_t,16> gate{};
    const auto handler=base+kBugcheck2965Profile.idt_rvas[0];
    le(gate.data(),handler&0xffff,2);le(gate.data()+2,0x10,2);gate[5]=0x8e;
    le(gate.data()+6,(handler>>16)&0xffff,2);le(gate.data()+8,handler>>32,4);
    write(base+0x3000,gate.data(),gate.size());
    cpu.idtr.base=base+0x3000;cpu.idtr.limit=15;
  }
};

std::vector<std::uint64_t> metrics(const cosmic_pc::MemoryFabric& memory) {
  const auto m=memory.metrics();
  return {m.logical_bytes,m.allocated_bytes,m.budget_bytes,m.metadata_bytes,m.allocated_pages,
    m.pattern_pages,m.sparse_word_pages,m.spilled_pages,m.backing_bytes,m.backing_reads,m.backing_writes,
    m.pattern_delta_pages,m.pattern_delta_bytes,m.backing_cache_hits,m.backing_cache_bytes,
    m.backing_cache_capacity_bytes,m.backing_overwrite_pages,m.page_state_vectors,
    m.backing_clean_pages,m.backing_clean_reclaims};
}
std::vector<std::array<std::uint8_t,4096>> contents(Fixture& f) {
  std::vector<std::array<std::uint8_t,4096>> result(f.tracked.size());
  for(std::size_t i=0;i<f.tracked.size();++i)
    require(f.cpu.diagnostic_read_physical(f.tracked[i],result[i].data(),4096)==DiagnosticReadStatus::Ok,
        "Fixture diagnostic snapshot must read its own pages");
  return result;
}

void walker_tests() {
  Fixture f;
  constexpr std::uint64_t va=0xfffff80500200ff7ULL;
  const auto first=f.map4k(va),second=f.map4k(va+4096);
  std::array<std::uint8_t,40> expected{};
  for(unsigned i=0;i<expected.size();++i)expected[i]=std::uint8_t(i*7+3);
  f.write(va,expected.data(),expected.size());
  DiagnosticGuestMemory memory(f.cpu);
  std::array<std::uint8_t,40> out{};
  auto read=memory.read(va,out.data(),out.size());
  require(read.success && out==expected,"4K cross-page read must reconstruct exact bytes");
  require(read.spans.size()==2 && read.spans[0].gpa==first+0xff7 &&
      read.spans[1].gpa==second && read.spans[0].length==9 && read.spans[1].length==31,
      "Cross-page read must report two noncontiguous GPA spans");
  require(read.spans[0].page_size==4096 && read.bytes_read==40,"4K translation metadata");
  const auto pte=f.entry_address(va+4096,1);
  const auto saved=f.cpu.read64(pte);
  f.cpu.write64(pte,0);
  out.fill(0xaa);read=memory.read(va,out.data(),out.size());
  require(!read.success && read.error==GuestReadError::NotPresent && read.bytes_read==9,
      "Partial read must retain explicit not-present error and inspected prefix count");
  require(out==std::array<std::uint8_t,40>{},"Failed complete read must not publish partial globals");
  require(read.fault_va==(va&~4095ULL)+4096 && read.entry_address==pte && read.level==1,
      "Fault metadata must identify VA and physical PTE");
  f.cpu.write64(pte,saved);
  require(memory.walk(0x0000800000000000ULL).error==GuestReadError::NonCanonical,"Low noncanonical address");
  require(memory.walk(0xffff000000000000ULL).error==GuestReadError::NonCanonical,"High noncanonical address");
  require(memory.read(UINT64_MAX-3,out.data(),8).error==GuestReadError::AddressOverflow,"VA overflow rejects safely");
  require(memory.read(va,nullptr,4).error==GuestReadError::InvalidRange,"Null output rejects safely");
  require(memory.read(va,out.data(),DiagnosticGuestMemory::kMaxReadBytes+1).error==GuestReadError::TooLarge,
      "Bounded reader rejects oversized request before touching output");

  f.cpu.cr3=f.root|0x123;f.cpu.cr4|=1U<<17;
  require(DiagnosticGuestMemory(f.cpu).read(va,out.data(),out.size()).success && out==expected,
      "PCID bits must be masked from physical CR3 root");
  require(memory.read(va,out.data(),out.size()).error==GuestReadError::StateChanged,
      "A reused snapshot must reject changed paging registers");
  f.cpu.cr4&=~(1U<<17);
  require(DiagnosticGuestMemory(f.cpu).walk(va).error==GuestReadError::InvalidCr3,"PCID low bits illegal without PCIDE");
  f.cpu.cr3=f.root|0x18;
  require(DiagnosticGuestMemory(f.cpu).walk(va).success,"CR3 PWT/PCD accepted without PCID");
  f.cpu.cr3=f.root|(1ULL<<63);
  require(DiagnosticGuestMemory(f.cpu).walk(va).error==GuestReadError::InvalidCr3,"Stored CR3 cannot retain no-flush bit63");
  f.cpu.cr3=f.root;f.cpu.cr4|=1U<<12;
  require(DiagnosticGuestMemory(f.cpu).walk(va).error==GuestReadError::FiveLevelUnsupported,"LA57 explicitly unsupported");
  f.cpu.cr4&=~(1U<<12);f.cpu.a20_enabled=false;
  require(DiagnosticGuestMemory(f.cpu).walk(va).error==GuestReadError::A20Disabled,"A20 off explicitly unsupported");
  f.cpu.a20_enabled=true;

  const auto leaf=f.entry_address(va,1),leaf_saved=f.cpu.read64(leaf);
  f.cpu.write64(leaf,leaf_saved|(1ULL<<63));f.cpu.efer&=~0x800ULL;
  require(DiagnosticGuestMemory(f.cpu).walk(va).error==GuestReadError::ReservedEntry,"NX reserved with NXE off");
  f.cpu.efer|=0x800;
  require(DiagnosticGuestMemory(f.cpu).walk(va).success,"NX mapping remains inspectable when NXE enabled");
  f.cpu.write64(leaf,leaf_saved|0x80);
  require(DiagnosticGuestMemory(f.cpu).walk(va).success,"PTE bit7 is PAT, not huge-page bit");
  const auto physical_bits=f.cpu.diagnostic_physical_address_bits();
  if(physical_bits<52) {
    f.cpu.write64(leaf,leaf_saved|(1ULL<<physical_bits));
    require(DiagnosticGuestMemory(f.cpu).walk(va).error==GuestReadError::ReservedEntry,"Physical address above CPUID width rejected");
  }
  f.cpu.write64(leaf,leaf_saved);
  const auto pml4=f.entry_address(va,4),pml4_saved=f.cpu.read64(pml4);
  f.cpu.write64(pml4,pml4_saved|0x80);
  require(DiagnosticGuestMemory(f.cpu).walk(va).error==GuestReadError::ReservedEntry,"PML4 PS bit rejected");
  f.cpu.write64(pml4,pml4_saved);

  constexpr std::uint64_t huge2va=0xfffff88000200000ULL,huge2gpa=0x02000000ULL;
  f.map_large(huge2va,huge2gpa,2,1U<<12);
  f.cpu.memory.write_block(huge2gpa+0x1234,expected.data(),expected.size());
  auto huge=DiagnosticGuestMemory(f.cpu).read(huge2va+0x1234,out.data(),out.size());
  require(huge.success&&out==expected&&huge.spans[0].page_size==(2ULL<<20),"2MiB leaf and PAT decode");
  const auto pde=f.entry_address(huge2va,2),pde_saved=f.cpu.read64(pde);
  f.cpu.write64(pde,pde_saved|0x2000);
  require(DiagnosticGuestMemory(f.cpu).walk(huge2va).error==GuestReadError::ReservedEntry,"2MiB misaligned base rejected");
  f.cpu.write64(pde,pde_saved);
  constexpr std::uint64_t huge2second=0x02600000ULL;
  f.map_large(huge2va+(2ULL<<20),huge2second,2);
  f.cpu.memory.write_block(huge2gpa+(2ULL<<20)-9,expected.data(),9);
  f.cpu.memory.write_block(huge2second,expected.data()+9,expected.size()-9);
  huge=DiagnosticGuestMemory(f.cpu).read(huge2va+(2ULL<<20)-9,out.data(),out.size());
  require(huge.success&&out==expected&&huge.spans.size()==2&&
      huge.spans[0].gpa==huge2gpa+(2ULL<<20)-9&&huge.spans[1].gpa==huge2second,
      "2MiB boundary must walk a separate noncontiguous leaf");
  constexpr std::uint64_t huge1va=0xfffff88040000000ULL,huge1gpa=0x40000000ULL;
  f.map_large(huge1va,huge1gpa,3,1U<<12);
  f.cpu.memory.write_block(huge1gpa+0x1234,expected.data(),expected.size());
  huge=DiagnosticGuestMemory(f.cpu).read(huge1va+0x1234,out.data(),out.size());
  require(huge.success&&out==expected&&huge.spans[0].page_size==(1ULL<<30),"1GiB leaf and PAT decode");
  f.cpu.use_windows_x64_profile(false);
  require(DiagnosticGuestMemory(f.cpu).walk(huge1va).error==GuestReadError::Unsupported1GiB,"1GiB must respect guest CPU profile");
  f.cpu.use_windows_x64_profile();
  const auto pdpte=f.entry_address(huge1va,3),pdpte_saved=f.cpu.read64(pdpte);
  f.cpu.write64(pdpte,pdpte_saved|0x200000);
  require(DiagnosticGuestMemory(f.cpu).walk(huge1va).error==GuestReadError::ReservedEntry,"1GiB misaligned base rejected");
  f.cpu.write64(pdpte,pdpte_saved);

  unsigned device_reads=0;
  f.cpu.mmio_claim_hook=[](std::uint64_t){return true;};
  f.cpu.mmio_range_claim_hook=[first](std::uint64_t a,std::uint64_t n){return a<first+4096&&n&&a+n>first;};
  f.cpu.mmio_read_hook=[&](std::uint64_t)->std::optional<std::uint8_t>{++device_reads;return 0xab;};
  read=DiagnosticGuestMemory(f.cpu).read(va,out.data(),out.size());
  require(!read.success&&read.error==GuestReadError::PhysicalReadFailed&&
      read.physical_status==DiagnosticReadStatus::DeviceOrUnverified&&device_reads==0,
      "Diagnostic must reject MMIO without invoking device read callback");
}

void capture_tests() {
  Fixture f;f.image();
  f.cpu.memory.enable_write_watch(0,32ULL<<20,32ULL<<20);
  f.cpu.memory.acknowledge_write_watch();
  const auto before=contents(f);
  const auto metrics_before=metrics(f.cpu.memory);
  const auto regs=f.cpu.regs;
  const auto xmm=f.cpu.xmm;
  const auto segments=f.cpu.segments;
  const auto rip=f.cpu.eip,cr2=f.cpu.cr2,instructions=f.cpu.instructions;
  const auto cr0=f.cpu.cr0,cr4=f.cpu.cr4;
  const auto cr3=f.cpu.cr3,efer=f.cpu.efer;
  const auto flags=f.cpu.eflags;
  const auto page_walks=f.cpu.page_walks,hits=f.cpu.page_translation_hits;
  auto capture=capture_windows_bugcheck(f.cpu,3,0x20000000000001ULL,true);
  require(capture.identity_verified&&capture.read_success,"PE/RSDS fixture must capture both globals");
  require(capture.kernel_base==0xfffff80446400000ULL&&capture.paging.cr3==0x1ad000,
      "Reference esp12.5 runtime base and CR3 recovered from current state");
  require(capture.bugcheck_va==0xfffff8044702b340ULL&&capture.shutdown_va==0xfffff8044704ae3cULL,
      "Reference esp12.5 RVAs must yield exact supplied addresses");
  require(capture.bugcheck_values==f.values&&capture.shutdown_value==Fixture::shutdown,
      "All 5 little-endian QWORDs and the DWORD must remain exact");
  require(capture.halt_observed&&capture.processor_id==3,"Capture records selected CPU and observed halt region");
  require(capture.bugcheck_read.bytes_read==40&&capture.shutdown_read.bytes_read==4,"Exactly 44 global bytes captured");
  const auto after=contents(f);
  require(before==after&&!f.cpu.memory.write_watch()->pending(),"Capture preserves all fixture RAM and PTE A/D bits");
  require(metrics_before==metrics(f.cpu.memory),"Capture preserves all RAM metrics including backing and cache counts");
  require(regs==f.cpu.regs&&xmm==f.cpu.xmm&&segments==f.cpu.segments&&rip==f.cpu.eip&&
      cr2==f.cpu.cr2&&instructions==f.cpu.instructions&&flags==f.cpu.eflags&&
      cr0==f.cpu.cr0&&cr3==f.cpu.cr3&&cr4==f.cpu.cr4&&efer==f.cpu.efer&&
      page_walks==f.cpu.page_walks&&hits==f.cpu.page_translation_hits&&f.cpu.halted&&!f.cpu.fault,
      "Capture preserves CPU architectural state, fault state and walk/TLB counters");
  std::ostringstream json;write_windows_bugcheck_json(json,capture);
  require(json.str().find("\"0xffffffffffffffff\"")!=std::string::npos&&
      json.str().find("\"session_steps\":\"9007199254740993\"")!=std::string::npos,
      "JSON preserves uint64 values beyond JavaScript integer precision");
  require(json.str().find("\"new_bugcheck_confirmed\":false")!=std::string::npos,
      "Snapshot must not claim proof of a new bugcheck");
  save("reference_esp125_synthetic",capture);
  auto unsafe=capture_windows_bugcheck(f.cpu,0,1,false);
  require(!unsafe.identity_verified&&!unsafe.read_success&&unsafe.status=="unsafe_snapshot",
      "Caller must assert a quiescent snapshot");save("unsafe_snapshot",unsafe);
  require(unsafe.rip==0&&unsafe.lstar==0&&unsafe.paging.cr0==0&&unsafe.paging.cr3==0&&
      unsafe.paging.cr4==0&&unsafe.paging.efer==0&&unsafe.paging.physical_bits==0,
      "Refused live snapshot must not inspect non-atomic CPU fields");

  f.cpu.idtr.limit=0;f.cpu.eip=f.base+kBugcheck2965Profile.image_size-1;
  capture=capture_windows_bugcheck(f.cpu,0,2,true);
  require(capture.read_success&&capture.resolution_method=="rip_scan_and_verified_pe_rsds",
      "RIP fallback may resolve the final byte inside SizeOfImage");
  f.cpu.eip=f.base+kBugcheck2965Profile.image_size;
  capture=capture_windows_bugcheck(f.cpu,0,3,true);
  require(!capture.identity_verified&&!capture.read_success&&capture.status=="unresolved_kernel",
      "RIP fallback must reject a verified image ending immediately before RIP");
  save("rip_outside_image_synthetic",capture);

  f.idt_anchor();f.cpu.eip=f.base+0x405fae;
  capture=capture_windows_bugcheck(f.cpu,0,10,true);
  require(capture.read_success&&!capture.halt_observed&&
      capture.resolution_method=="idt0_and_verified_pe_rsds","Capture works outside halt via verified IDT anchor");
  save("outside_halt_synthetic",capture);
  std::array<std::uint8_t,40> zero{};f.write(f.base+kBugcheck2965Profile.bugcheck_rva,zero.data(),zero.size());
  capture=capture_windows_bugcheck(f.cpu,0,11,true);
  require(capture.read_success&&capture.bugcheck_values==std::array<std::uint64_t,5>{}&&!capture.halt_observed,
      "Zero-valued globals are successful reads and not evidence of halt");save("zero_globals_synthetic",capture);

  const auto bugpte=f.entry_address(f.base+kBugcheck2965Profile.bugcheck_rva,1),bugsaved=f.cpu.read64(bugpte);
  f.cpu.write64(bugpte,0);capture=capture_windows_bugcheck(f.cpu,0,12,true);
  require(capture.identity_verified&&!capture.read_success&&!capture.bugcheck_read.success&&
      capture.shutdown_read.success&&capture.status=="partial_read","Missing bugcheck page retains independent shutdown value");
  std::ostringstream partial;write_windows_bugcheck_json(partial,capture);
  require(partial.str().find("\"bugcheck_code\":null")!=std::string::npos&&
      partial.str().find("\"raw_44_bytes_le_hex\":null")!=std::string::npos,
      "Incomplete globals serialize null instead of invented zeros");save("missing_bugcheck_page",capture);
  f.cpu.write64(bugpte,bugsaved);
  const auto halpte=f.entry_address(f.base+kBugcheck2965Profile.shutdown_rva,1),halsaved=f.cpu.read64(halpte);
  f.cpu.write64(halpte,0);capture=capture_windows_bugcheck(f.cpu,0,13,true);
  require(capture.bugcheck_read.success&&!capture.shutdown_read.success&&!capture.read_success,
      "Missing shutdown page retains independent bugcheck data");save("missing_shutdown_page",capture);
  f.cpu.write64(halpte,halsaved);

  const std::uint8_t changed_guid=0xff;f.write(f.base+0x2004,&changed_guid,1);
  capture=capture_windows_bugcheck(f.cpu,0,14,true);
  require(!capture.identity_verified&&!capture.read_success&&capture.status=="unresolved_kernel",
      "Wrong RSDS GUID must reject reference RVAs");save("unknown_kernel_rsds",capture);
  const std::uint8_t correct_guid=0x0c;f.write(f.base+0x2004,&correct_guid,1);
  const std::uint8_t wrong_timestamp=0;f.write(f.base+0x80+8,&wrong_timestamp,1);
  capture=capture_windows_bugcheck(f.cpu,0,15,true);
  require(!capture.identity_verified&&!capture.read_success,"Wrong PE identity must reject data RVAs");
  save("unknown_kernel_pe",capture);
  require(f.cpu.cr2==cr2&&!f.cpu.fault&&f.cpu.halted&&f.cpu.instructions==instructions,
      "Failed translations and identity checks must not inject a guest exception or resume CPU");

  Fixture relocated(0xfffff8021ac00000ULL,0x1b4000);relocated.image();
  capture=capture_windows_bugcheck(relocated.cpu,7,900,true);
  require(capture.read_success&&capture.kernel_base==relocated.base&&capture.paging.cr3==0x1b4000&&
      capture.bugcheck_va==relocated.base+0xc2b340&&capture.bugcheck_values==relocated.values,
      "Second session must resolve its own KASLR and CR3 without stale first-session addresses");
  save("second_session_aslr_synthetic",capture);
}
// Read back the standard wire layout independently of the emitter.
std::uint64_t read_dump(const std::vector<std::uint8_t>& bytes, std::size_t pos, unsigned count=4) {
  std::uint64_t result=0;
  for(unsigned i=0;i<count;++i) result |= std::uint64_t(bytes.at(pos+i)) << (8*i);
  return result;
}
std::size_t dump_stream(const std::vector<std::uint8_t>& bytes,unsigned type) {
  const auto count=read_dump(bytes,8);
  const auto directories=read_dump(bytes,12);
  for(unsigned i=0;i<count;++i) {
    const auto d=directories+12*i;
    const auto length=read_dump(bytes,d+4),rva=read_dump(bytes,d+8);
    require(rva+length<=bytes.size(),"Stream descriptor exceeds dump");
    if(read_dump(bytes,d)==type) return rva;
  }
  throw std::runtime_error("Expected MDMP stream missing");
}
void save_dump(const char* name,const std::vector<std::uint8_t>& dump) {
  if(reports.empty()) return;
  std::ofstream out(reports/name,std::ios::binary);
  out.write(reinterpret_cast<const char*>(dump.data()),static_cast<std::streamsize>(dump.size()));
  require(bool(out),"Cannot save synthetic MDMP");
}
void minidump_tests() {
  Fixture f;
  f.image();
  f.idt_anchor();
  constexpr auto stack=0xffffa00000000ff8ULL;
  constexpr std::array<std::uint8_t,16> expected_stack{
      0x08,0x07,0x06,0x05,0x04,0x03,0x02,0x01,0x18,0x17,0x16,0x15,0x14,0x13,0x12,0x11};
  f.write(stack,expected_stack.data(),expected_stack.size());
  constexpr std::array<std::uint8_t,4> code{0x48,0x31,0xc0,0xc3};
  f.write(f.cpu.eip,code.data(),code.size());
  f.cpu.gs_base=0xffffb00000000120ULL;
  const std::uint8_t gs_tag=0x42;
  f.write(f.cpu.gs_base,&gs_tag,1);
  for(unsigned i=0;i<16;++i) f.cpu.regs[i]=0xfedcba9800000000ULL+i;
  f.cpu.regs[Cpu::ESP]=stack;
  f.cpu.eflags=0x247;
  const auto symbol = [&] {
    std::ostringstream text;
    kd_nt_symbols::write(text,f.cpu,f.base);
    return text.str();
  };
  require(symbol()=="{\"name\":\"HaliHaltSystem\",\"displacement\":0}","Exact PDB symbol at its unwind start");
  const auto saved_rip=f.cpu.eip;
  f.cpu.eip+=3;
  require(symbol()=="{\"name\":\"HaliHaltSystem\",\"displacement\":3}","Offset in bytes from symbol origin");
  f.cpu.eip=f.base+0x4bc86c;
  require(symbol()=="null","Gap past HalReturnToFirmware cannot receive its name");
  f.cpu.eip=f.base+0x4bc91c;
  require(symbol()=="null","Unwind end is exclusive");
  f.cpu.eip=f.base+0x400500;
  require(symbol()=="null","Named but absent KiIdleLoop instruction page refused");

  // Production snapshot, using the RIP offset and opcode observed in the WinPE boot capture.
  f.cpu.eip=f.base+0x3acac3;
  require(symbol()=="null","RaspScanConvert must be readable in the selected CPU's CR3");
  const std::uint8_t jne=0x75;
  f.write(f.cpu.eip,&jne,1);
  std::ostringstream raster_snapshot;
  kd_snapshot::cpu(raster_snapshot,f.cpu,0,f.base);
  require(raster_snapshot.str().find("\"nt_symbol\":{\"name\":\"RaspScanConvert\",\"displacement\":947}")
      !=std::string::npos,"Captured RVA 0x3acac3 resolves to RaspScanConvert+0x3b3");
  f.cpu.eip=f.base+0x3acb5b;
  require(symbol()=="null","Unwind gap following RaspScanConvert stays unnamed on a readable page");
  const std::uint8_t wrong=0x7e,correct=kBugcheck2965Profile.rsds_guid[0];
  f.cpu.eip=f.base+0x3acac3;
  f.write(f.base+0x2004,&wrong,1);
  require(symbol()=="null","Same graphics RIP with a mismatched PDB is not a symbol");
  f.write(f.base+0x2004,&correct,1);
  f.cpu.eip=saved_rip;
  const auto* phone_loop=kd_nt_symbols::function_at(0x3acec0);
  require(phone_loop&&std::string(phone_loop->name)=="BgpFmSqrt"&&0x3acec0-phone_loop->primary==0x20,
      "Reported phone RIP maps to BgpFmSqrt + 0x20 from its checked function bounds");
  const auto* chained=kd_nt_symbols::function_at(0x445dd7);
  require(chained&&std::string(chained->name)=="KiRetireDpcList"&&chained->primary==0x28a670,
      "A checked chained unwind interval retains the primary origin");
  const auto original=contents(f);
  const auto old_metrics=metrics(f.cpu.memory);
  const auto dump=kd_minidump::capture(f.cpu,3,16,123456);
  require(original==contents(f)&&old_metrics==metrics(f.cpu.memory),"MDMP preserves RAM/PTEs and RAM counters");
  require(read_dump(dump,0)==0x504d444d&&read_dump(dump,4)==0xa793&&dump.size()<65536,"MDMP header and limit");
  const auto system=dump_stream(dump,7);
  require(read_dump(dump,system,2)==9&&dump.at(system+6)==16,"AMD64 and configured processor count");
  const auto list=dump_stream(dump,3),t=list+4;
  require(read_dump(dump,list)==1&&read_dump(dump,t)==4,"Only the selected debugger thread is present");
  const auto ctx=read_dump(dump,t+44);
  require(read_dump(dump,t+40)==1232&&ctx%16==0&&read_dump(dump,ctx+48)==0x00100007,"x64 integer/control/segment CONTEXT");
  require(read_dump(dump,ctx+248,8)==f.cpu.eip&&read_dump(dump,ctx+68)==0x247,"Actual RIP and flags");
  for(unsigned i=0;i<16;++i) require(read_dump(dump,ctx+120+8*i,8)==f.cpu.regs[i],"GPR order or width");
  const auto stack_data=read_dump(dump,t+36);
  require(read_dump(dump,t+24,8)==stack&&read_dump(dump,t+32)==4104,"Full stack descriptor across two 4 KiB pages");
  require(std::equal(expected_stack.begin(),expected_stack.end(),dump.begin()+stack_data),"Cross-page stack content");
  const auto m=dump_stream(dump,4);
  require(read_dump(dump,m)==1&&read_dump(dump,m+4,8)==f.base,"Only the verified PE is named");
  const auto cv=read_dump(dump,m+4+80);
  require(read_dump(dump,cv)==0x53445352&&read_dump(dump,cv+20)==1&&
      std::equal(kBugcheck2965Profile.rsds_guid.begin(),kBugcheck2965Profile.rsds_guid.end(),dump.begin()+cv+4),
      "Verified RSDS record and age");
  const auto mem=dump_stream(dump,5);
  require(read_dump(dump,mem)==4&&read_dump(dump,mem+12)==8192,
      "Five readable pages in four ranges, including adjacent stack VAs in one range");
  save_dump("vcpu3-synthetic.dmp",dump);

  const std::uint8_t bad_guid=0x7e;
  f.write(f.base+0x2004,&bad_guid,1);
  f.cpu.write64(f.entry_address(stack+8,1),0);
  f.cpu.gs_base=f.cpu.eip;
  require(symbol()=="null","Mismatched PDB GUID excludes otherwise named RIP");
  const auto partial=kd_minidump::capture(f.cpu,3,16,123457);
  require(read_dump(partial,dump_stream(partial,4))==0,"PDB mismatch omits module");
  require(read_dump(partial,dump_stream(partial,5))==2,"Omit unmapped stack tail and deduplicate identical RIP/GS page");
  const auto p=dump_stream(partial,3)+4;
  require(read_dump(partial,p+32)==8,"Incomplete stack ends exactly at missing page");
  save_dump("vcpu3-unmatched.dmp",partial);

  f.cpu.cr3=0;
  require(symbol()=="null","Identity cannot cross CPU address spaces");
  const auto empty=kd_minidump::capture(f.cpu,3,16,123458);
  require(read_dump(empty,dump_stream(empty,5))==0&&read_dump(empty,dump_stream(empty,3)+4+32)==0,
      "No fallback pages from a stale or different CR3");
  require(read_dump(empty,dump_stream(empty,4))==0,"Never reuse earlier kernel identity");

  Cpu unstarted;
  bool rejected=false;
  try { (void)kd_minidump::capture(unstarted,0,1,0); }
  catch(const std::invalid_argument&) { rejected=true; }
  require(rejected,"Real-mode state cannot be advertised as x64 context");
}
} // namespace

int main(int argc,char** argv) try {
  if(argc>2)throw std::runtime_error("Usage: windows_bugcheck_capture_test [report-directory]");
  if(argc==2){reports=argv[1];std::filesystem::create_directories(reports);}
  walker_tests();capture_tests();minidump_tests();
  std::cout<<"WINDOWS_BUGCHECK_CAPTURE_PASS checks="<<checks
    <<" synthetic_guest=1 windows_booted=0 pages_4k_2m_1g=1 byte_exact=1 guest_state_unchanged=1\n";
  return 0;
} catch(const std::exception& error) {
  std::cerr<<"WINDOWS_BUGCHECK_CAPTURE_FAIL checks="<<checks<<" error="<<error.what()<<'\n';
  return 1;
}
