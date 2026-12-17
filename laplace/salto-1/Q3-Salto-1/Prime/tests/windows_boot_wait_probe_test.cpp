#include "windows_boot_wait_probe.hpp"
#include "windows_pnp_probe.hpp"
#include "pc_machine.hpp"

#include <array>
#include <cstdint>
#include <iostream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace reverse_windows;
using cosmic_pc::DiagnosticReadStatus;
std::size_t checks=0;
void require(bool ok,const std::string& message) {
  ++checks;
  if(!ok)throw std::runtime_error(message);
}
void le(std::uint8_t* out,std::uint64_t value,unsigned bytes) {
  for(unsigned i=0;i<bytes;++i)out[i]=std::uint8_t(value>>(8*i));
}

// A few synthetic PE/RSDS and data pages, not an executable or a large image.
struct Fixture {
  cosmic_pc::PcMachine pc{2ULL<<30,1ULL<<20};
  cosmic_pc::Cpu& cpu=pc.cpu;
  const std::uint64_t base=0xfffff8061a200000ULL,root=0x1ad000;
  const std::uint64_t loader=0xffff800001020000ULL,mailbox=0xffff800001030000ULL;
  std::uint64_t next_table=0x200000,next_data=0x1000000;
  std::map<std::uint64_t,std::uint64_t> pages;
  std::vector<std::uint64_t> tracked;
  WindowsBugcheckCapture identity;

  Fixture() {
    cpu.memory.configure_qram_packed();
    pc.boot_long_mode_demo();pc.run(10000);
    require(cpu.is_long_mode()&&cpu.halted&&!cpu.fault,"Fixture must enter long mode");
    cpu.use_windows_x64_profile();cpu.cr3=root;cpu.efer|=0x800;zero_page(root);
    cpu.eip=base+kBugcheck2965Profile.halt_rva;
    std::array<std::uint8_t,4096> header{};
    header[0]='M';header[1]='Z';le(header.data()+60,0x80,4);
    auto* nt=header.data()+0x80;
    le(nt,0x4550,4);le(nt+4,0x8664,2);le(nt+6,1,2);
    le(nt+8,kBugcheck2965Profile.timestamp,4);le(nt+20,240,2);le(nt+22,0x22,2);
    auto* opt=nt+24;
    le(opt,0x20b,2);le(opt+24,0x140000000ULL,8);le(opt+32,4096,4);le(opt+36,512,4);
    le(opt+56,kBugcheck2965Profile.image_size,4);le(opt+60,0x400,4);
    le(opt+64,kBugcheck2965Profile.checksum,4);le(opt+68,1,2);le(opt+108,16,4);
    le(opt+112+6*8,0x1000,4);le(opt+112+6*8+4,28,4);
    write(base,header.data(),header.size());
    std::array<std::uint8_t,28> debug{};
    le(debug.data()+12,2,4);le(debug.data()+16,37,4);le(debug.data()+20,0x2000,4);
    write(base+0x1000,debug.data(),debug.size());
    std::array<std::uint8_t,37> rsds{};le(rsds.data(),0x53445352,4);
    std::copy(kBugcheck2965Profile.rsds_guid.begin(),kBugcheck2965Profile.rsds_guid.end(),rsds.begin()+4);
    le(rsds.data()+20,kBugcheck2965Profile.rsds_age,4);
    constexpr char pdb[]="ntkrnlmp.pdb";std::copy(pdb,pdb+sizeof(pdb),rsds.begin()+24);
    write(base+0x2000,rsds.data(),rsds.size());
    std::array<std::uint8_t,40> zero{};
    write(base+kBugcheck2965Profile.bugcheck_rva,zero.data(),zero.size());
    write(base+kBugcheck2965Profile.shutdown_rva,zero.data(),4);
    identity=capture_windows_bugcheck(cpu,0,100,true);
    require(identity.identity_verified&&identity.read_success,"Existing PE/RSDS capture must verify fixture");
    cpu.eip=base+0x992292;
    write(base+boot_wait_detail::kCompareRva,boot_wait_detail::kCompareBytes.data(),7);
    write(base+boot_wait_detail::kReleaseRva,boot_wait_detail::kReleaseBytes.data(),7);
    scalar(base+0xcfc628,1,4);scalar(base+0xcfc404,7,4);
    scalar(base+0xcfc460,loader,8);scalar(loader+0x88,0,8);
    scalar(base+0xc49fb8,mailbox,8);scalar(mailbox+4,1,1);
    scalar(base+0xc4bd04,1234,4);
  }
  void zero_page(std::uint64_t gpa) {
    std::array<std::uint8_t,4096> zero{};
    cpu.memory.write_block(gpa,zero.data(),zero.size());tracked.push_back(gpa);
  }
  std::uint64_t pte(std::uint64_t va,bool create=false) {
    auto table=root;
    for(unsigned level=4;level;--level) {
      const auto address=table+((va>>(12+9*(level-1)))&511)*8;
      if(level==1)return address;
      auto entry=cpu.read64(address);
      if(!(entry&1)&&create) {
        const auto fresh=next_table;next_table+=4096;zero_page(fresh);
        entry=fresh|3;cpu.write64(address,entry);
      }
      require((entry&1)&&!(entry&0x80),"Fixture page table must exist");
      table=entry&0x000ffffffffff000ULL;
    }
    throw std::runtime_error("Invalid fixture page table");
  }
  void write(std::uint64_t va,const std::uint8_t* data,std::size_t n) {
    while(n) {
      const auto page=va&~std::uint64_t{4095};
      if(!pages.count(page)) {
        const auto gpa=next_data;next_data+=4096;zero_page(gpa);
        cpu.write64(pte(page,true),gpa|3);pages[page]=gpa;
      }
      const auto count=std::min<std::size_t>(n,4096-(va&4095));
      cpu.memory.write_block(pages.at(page)+(va&4095),data,count);
      data+=count;va+=count;n-=count;
    }
  }
  void scalar(std::uint64_t va,std::uint64_t value,unsigned width) {
    std::array<std::uint8_t,8> bytes{};le(bytes.data(),value,width);write(va,bytes.data(),width);
  }
  std::vector<std::array<std::uint8_t,4096>> contents() const {
    std::vector<std::array<std::uint8_t,4096>> result(tracked.size());
    for(std::size_t i=0;i<tracked.size();++i)
      require(cpu.diagnostic_read_physical(tracked[i],result[i].data(),4096)==DiagnosticReadStatus::Ok,
          "Fixture physical snapshot");
    return result;
  }
  WindowsBootWaitProbe probe() const {return capture_windows_boot_wait_probe(cpu,identity,9007199254740993ULL,true);}
};

void bounded_readonly_probe() {
  Fixture f;
  f.cpu.memory.enable_write_watch(0,32ULL<<20,32ULL<<20);f.cpu.memory.acknowledge_write_watch();
  const auto before=f.contents();const auto regs=f.cpu.regs;const auto xmm=f.cpu.xmm;
  const auto rip=f.cpu.eip,instructions=f.cpu.instructions;
  const auto flags=f.cpu.eflags;
  const auto walks=f.cpu.page_walks,hits=f.cpu.page_translation_hits;
  auto p=f.probe();
  require(p.identity_verified&&p.signatures_verified&&std::string(p.status)=="captured","Verified capture succeeds");
  require(p.scalar_reads==7&&p.signature_reads==2,"At most seven scalar reads and two code signatures");
  require(p.barrier.value==1&&p.processor_count.value==7&&p.loader_block.value==f.loader&&
      p.loader_processor.value==0&&p.startup_mailbox.value==f.mailbox&&p.startup_ready.value==1&&
      p.wait_iterations.value==1234,"Exact startup barrier, loader handshake and mailbox values");
  require(p.barrier.va==f.base+0xcfc628&&p.loader_processor.va==f.loader+0x88&&
      p.startup_ready.va==f.mailbox+4,"Exact direct and dependent addresses");
  require(f.contents()==before&&!f.cpu.memory.write_watch()->pending(),"Probe changes neither RAM nor PTE A/D bits");
  require(f.cpu.regs==regs&&f.cpu.xmm==xmm&&f.cpu.eip==rip&&f.cpu.instructions==instructions&&
      f.cpu.eflags==flags&&f.cpu.page_walks==walks&&f.cpu.page_translation_hits==hits&&
      f.cpu.halted&&!f.cpu.fault,"Probe preserves guest CPU and page-walk counters");
  std::ostringstream json;json<<std::hex;write_windows_boot_wait_probe_json(json,p);
  require(json.str().find("\"session_steps\":\"9007199254740993\"")!=std::string::npos&&
      json.str().find("\"loader_processor\":{\"value\":\"0\"")!=std::string::npos&&
      json.str().find("\"value_hex\":\"0xffff800001020000\"")!=std::string::npos,
      "JSON retains uint64 precision and represents a known zero as a value");
  require((json.flags()&std::ios::basefield)==std::ios::hex,"Writer restores stream flags");
  f.scalar(f.base+0xcfc628,0,4);f.scalar(f.base+0xcfc404,16,4);
  p=f.probe();require(p.barrier.value==0&&p.processor_count.value==16,"Subsequent capture observes guest release");
  const auto header_pte=f.pte(f.base);const auto saved=f.cpu.read64(header_pte);f.cpu.write64(header_pte,0);
  p=f.probe();require(p.barrier.value==0&&p.scalar_reads==7,"Valid cached identity avoids new image reads or scans");
  f.cpu.write64(header_pte,saved);
}

void guards_and_partial_results() {
  Fixture f;
  auto identity=f.identity;identity.identity_verified=false;
  auto p=capture_windows_boot_wait_probe(f.cpu,identity,100,true);
  require(!p.identity_verified&&p.scalar_reads==0&&p.signature_reads==0,"Unverified identity rejects before reads");
  p=capture_windows_boot_wait_probe(f.cpu,f.identity,100,false);
  require(std::string(p.error)=="quiescent_snapshot_required"&&p.signature_reads==0,"Live CPU capture rejected");
  f.cpu.cr3+=0x1000;p=f.probe();f.cpu.cr3-=0x1000;
  require(std::string(p.error)=="cached_identity_paging_mismatch"&&p.scalar_reads==0&&p.signature_reads==0,
      "Changed paging context cannot reuse cached identity");
  f.scalar(f.base+boot_wait_detail::kCompareRva,0x90,1);p=f.probe();
  require(std::string(p.error)=="instruction_signature_mismatch"&&p.signature_reads==1&&p.scalar_reads==0,
      "AP comparison mismatch rejects all globals");
  f.write(f.base+boot_wait_detail::kCompareRva,boot_wait_detail::kCompareBytes.data(),7);
  f.scalar(f.base+boot_wait_detail::kReleaseRva,0x90,1);p=f.probe();
  require(std::string(p.error)=="instruction_signature_mismatch"&&p.signature_reads==2&&p.scalar_reads==0,
      "BSP release mismatch rejects all globals");
  f.write(f.base+boot_wait_detail::kReleaseRva,boot_wait_detail::kReleaseBytes.data(),7);
  f.scalar(f.base+0xcfc460,0,8);p=f.probe();
  require(p.loader_block.value==0&&!p.loader_processor.value&&std::string(p.loader_processor.error)=="null_pointer"&&
      p.scalar_reads==6&&p.barrier.value==1,"Null loader pointer is explicit, not a guessed zero");
  f.scalar(f.base+0xcfc460,UINT64_MAX-0x40,8);p=f.probe();
  require(!p.loader_processor.value&&std::string(p.loader_processor.error)=="address_overflow"&&p.scalar_reads==6,
      "Indirect pointer arithmetic rejects overflow");
  f.scalar(f.base+0xcfc460,f.loader,8);
  const auto data_pte=f.pte(f.base+0xcfc628);const auto saved=f.cpu.read64(data_pte);f.cpu.write64(data_pte,0);
  p=f.probe();
  require(!p.barrier.value&&std::string(p.barrier.error)=="page_not_present"&&
      !p.loader_processor.value&&std::string(p.loader_processor.error)=="pointer_unavailable"&&
      p.startup_ready.value==1&&std::string(p.status)=="partial_read","Partial snapshot keeps absence distinct from zero");
  std::ostringstream json;write_windows_boot_wait_probe_json(json,p);
  require(json.str().find("\"barrier\":{\"value\":null")!=std::string::npos&&
      json.str().find("\"error\":\"page_not_present\"")!=std::string::npos,"JSON exposes missing field and reason");
  f.cpu.write64(data_pte,saved);
  const auto mailbox_gpa=f.pages.at(f.mailbox&~4095ULL);unsigned device_reads=0;
  f.cpu.mmio_claim_hook=[](std::uint64_t){return true;};
  f.cpu.mmio_range_claim_hook=[mailbox_gpa](std::uint64_t a,std::uint64_t n) {
    return a<mailbox_gpa+4096&&n&&a+n>mailbox_gpa;
  };
  f.cpu.mmio_read_hook=[&](std::uint64_t)->std::optional<std::uint8_t>{++device_reads;return 1;};
  p=f.probe();
  require(device_reads==0&&!p.startup_ready.value&&p.startup_mailbox.value==f.mailbox&&
      p.startup_ready.read.physical_status==DiagnosticReadStatus::DeviceOrUnverified&&
      std::string(p.startup_ready.error)=="physical_read_failed","MMIO is rejected without a device callback");
}

// Virtual offsets are from the matching ntkrnlmp.pdb for 19041.2965.
constexpr std::uint32_t pnp_root_rva=0xc44c38, boot_drivers_rva=0xc44c59,
    io_init_fail_rva=0xc46fa8;
constexpr std::uint64_t tree_root=0xffff800001100000ULL, bus=tree_root+0x1000,
    nvme_node=bus+0x1000, xhci_node=nvme_node+0x1000, gpu_node=xhci_node+0x1000;

void guest_string(Fixture& f,std::uint64_t descriptor,std::uint64_t buffer,
                  std::u16string_view text) {
  std::vector<std::uint8_t> bytes;
  for(const auto character:text) {
    bytes.push_back(static_cast<std::uint8_t>(character));
    bytes.push_back(static_cast<std::uint8_t>(character>>8));
  }
  f.scalar(descriptor,bytes.size(),2);
  f.scalar(descriptor+2,bytes.size(),2);
  f.scalar(descriptor+8,bytes.empty()?0:buffer,8);
  if(!bytes.empty())f.write(buffer,bytes.data(),bytes.size());
}

void pnp_node(Fixture& f,std::uint64_t address,std::u16string_view path,
              std::u16string_view service,std::uint32_t state=0x308,
              std::uint32_t problem=0,std::uint32_t status=0) {
  std::array<std::uint8_t,0x200> record{};
  f.write(address,record.data(),record.size());
  guest_string(f,address+0x28,address+0x400,path);
  guest_string(f,address+0x38,address+0x600,service);
  f.scalar(address+0x12c,state,4);
  f.scalar(address+0x194,problem,4);
  f.scalar(address+0x198,status,4);
}

void pnp_state_and_guards() {
  Fixture f;
  f.scalar(f.base+boot_drivers_rva,0,1);
  f.scalar(f.base+pnp_root_rva,0,8);
  auto probe=[&]{return capture_windows_pnp_probe(f.cpu,f.identity,true);};
  auto p=probe();
  require(std::string(p.status)=="root_not_created"&&p.root_present==false&&
          p.boot_drivers_initialized==0&&!p.io_init_fail_code&&p.nodes_read==0&&
          !p.nvme&&!p.xhci&&!p.gpu,"A verified zero root is distinct from unavailable data");

  pnp_node(f,tree_root,uR"(HTREE\ROOT\0)",u"");
  pnp_node(f,bus,uR"(ACPI\PNP0A08\0)",u"pci");
  pnp_node(f,nvme_node,uR"(PCI\VEN_5257&DEV_0001&SUBSYS_00015257\1)",u"stornvme");
  pnp_node(f,xhci_node,uR"(PCI\VEN_5257&DEV_0002&SUBSYS_00025257\2)",u"USBXHCI",
           0x302,0x0a,0xc0000001U);
  pnp_node(f,gpu_node,uR"(PCI\VEN_1B36&DEV_C083&SUBSYS_00001B36\3)",u"ReversePrimeRender",
           0x302,0x1c,0xc0000490U);
  f.scalar(tree_root+8,bus,8);f.scalar(bus+0x10,tree_root,8);
  f.scalar(bus+8,nvme_node,8);f.scalar(nvme_node+0x10,bus,8);
  f.scalar(nvme_node,xhci_node,8);f.scalar(xhci_node+0x10,bus,8);
  f.scalar(xhci_node,gpu_node,8);f.scalar(gpu_node+0x10,bus,8);
  f.scalar(f.base+boot_drivers_rva,1,1);
  f.scalar(f.base+io_init_fail_rva,0,4);
  f.scalar(f.base+pnp_root_rva,tree_root,8);
  f.cpu.memory.enable_write_watch(0,32ULL<<20,32ULL<<20);f.cpu.memory.acknowledge_write_watch();
  const auto before=f.contents();
  const auto regs=f.cpu.regs;
  const auto rip=f.cpu.eip,retired=f.cpu.instructions,walks=f.cpu.page_walks;
  p=probe();
  require(std::string(p.status)=="complete"&&p.root_present==true&&
          p.boot_drivers_initialized==1&&p.io_init_fail_code==0&&p.nodes_read==5&&p.nvme&&p.xhci&&p.gpu,
          "Follow both child and sibling pointers to find all three PCI devices");
  require(p.nvme->state==0x308&&p.nvme->problem==0&&p.nvme->problem_status==0&&
          p.nvme->service=="stornvme","Exact NVMe driver name and started state");
  require(p.xhci->state==0x302&&p.xhci->problem==0x0a&&p.xhci->problem_status==0xc0000001U&&
          p.xhci->service=="USBXHCI","Preserve the xHCI PnP problem and NTSTATUS separately");
  require(p.gpu->state==0x302&&p.gpu->problem==0x1c&&p.gpu->problem_status==0xc0000490U&&
          p.gpu->service=="ReversePrimeRender","Capture the exact C08 GPU service, problem and NTSTATUS");
  std::ostringstream json;
  json<<std::hex;
  write_windows_pnp_json(json,p);
  require(json.str().find("\"problem_status\":3221225473")!=std::string::npos&&
          json.str().find("\"gpu\":{\"state\":770,\"problem\":28,\"problem_status\":3221226640,"
                          "\"service\":\"ReversePrimeRender\"}")!=std::string::npos&&
          (json.flags()&std::ios::basefield)==std::ios::hex,
          "PnP JSON emits decimal NTSTATUS independently of caller stream formatting");
  require(f.contents()==before&&!f.cpu.memory.write_watch()->pending()&&f.cpu.regs==regs&&
          f.cpu.eip==rip&&f.cpu.instructions==retired&&f.cpu.page_walks==walks,
          "Walking the guest PnP tree preserves registers, RAM, PTE A/D bits and MMU counters");
  auto invalid=f.identity;invalid.identity_verified=false;
  p=capture_windows_pnp_probe(f.cpu,invalid,true);
  require(!p.root_present&&!p.boot_drivers_initialized&&!p.nvme&&!p.xhci&&!p.gpu&&!p.nodes_read,
          "An unverified kernel must not expose PDB-relative PnP values");
  f.cpu.cr3+=0x1000;p=probe();f.cpu.cr3-=0x1000;
  require(std::string(p.status)=="paging_changed"&&!p.root_present&&!p.io_init_fail_code&&
          !p.nodes_read,"Unmapped address spaces must not inherit a previous PnP sample");
  p=capture_windows_pnp_probe(f.cpu,f.identity,false);
  require(!p.root_present&&!p.boot_drivers_initialized&&!p.nodes_read,"Live PnP snapshots are declined");

  f.scalar(f.base+pnp_root_rva,nvme_node,8);
  f.scalar(nvme_node,0,8);f.scalar(nvme_node+0x28,3,2);
  p=probe();
  require(std::string(p.status)=="instance_unreadable"&&!p.nvme&&!p.xhci&&!p.gpu,"A malformed UTF-16 length cannot identify any controller");
  pnp_node(f,nvme_node,uR"(PCI\VEN_5257&DEV_00010\1)",u"stornvme");
  f.scalar(nvme_node+8,nvme_node,8);
  p=probe();
  require(std::string(p.status)=="invalid_tree"&&!p.nvme&&!p.xhci&&!p.gpu&&p.nodes_read<=2,"Bound a corrupt cycle and reject a near-match PCI ID");
}

void pnp_gpu_identity_boundaries() {
  Fixture f;
  f.scalar(f.base+boot_drivers_rva,1,1);
  f.scalar(f.base+io_init_fail_rva,0,4);
  f.scalar(f.base+pnp_root_rva,gpu_node,8);
  auto probe=[&]{return capture_windows_pnp_probe(f.cpu,f.identity,true);};

  // A four-digit device ID must end in '&' (more hardware IDs) or '\\'
  // (instance path). Truncation must never admit a longer device/vendor ID.
  for(const auto path : {uR"(PCI\VEN_1B36&DEV_C0830\3)",
                        uR"(PCI\VEN_1B360&DEV_C083\3)",
                        uR"(PCI\VEN_1B36&DEV_C084\3)",
                        uR"(PCI\VEN_1B37&DEV_C083\3)",
                        uR"(PCI\VEN_1B36&DEV_C083)",
                        uR"(PCI\VEN_1B36&DEV_C083?3)"}) {
    pnp_node(f,gpu_node,path,u"ReversePrimeRender");
    const auto p=probe();
    require(std::string(p.status)=="complete"&&p.nodes_read==1&&!p.gpu&&!p.nvme&&!p.xhci,
            "A near-match PCI vendor/device prefix cannot identify the C08 GPU");
    std::ostringstream json;write_windows_pnp_json(json,p);
    require(json.str().find("\"gpu\":null")!=std::string::npos,
            "A complete tree without C08 reports GPU absence instead of a started zero state");
  }

  pnp_node(f,gpu_node,uR"(pci\ven_1b36&dev_c083\3)",u"ReversePrimeRender");
  auto p=probe();
  require(std::string(p.status)=="complete"&&p.gpu&&p.gpu->state==0x308&&
          p.gpu->problem==0&&p.gpu->problem_status==0&&p.gpu->service=="ReversePrimeRender",
          "Case-insensitive PCI identity and an instance delimiter capture a started GPU");

  pnp_node(f,gpu_node,uR"(PCI\VEN_1B36&DEV_C083&REV_01\3)",u"",0x302,0x1c);
  p=probe();
  require(p.gpu&&p.gpu->problem==0x1c&&p.gpu->service=="",
          "A present GPU without a service remains distinct from an absent device");
  std::ostringstream json;write_windows_pnp_json(json,p);
  require(json.str().find("\"service\":\"\"")!=std::string::npos,
          "A successfully read empty service name is represented as an empty string");
  // An inaccessible service descriptor does not discard the readable device.
  f.scalar(gpu_node+0x38,3,2);p=probe();
  require(p.gpu&&p.gpu->problem==0x1c&&!p.gpu->service,
          "Unreadable GPU service preserves its PnP state and problem code");
  f.scalar(gpu_node+0x28,3,2);p=probe();
  require(std::string(p.status)=="instance_unreadable"&&!p.gpu,
          "An unreadable GPU instance ID is not reported as a matched device");
}

}  // namespace

int main() try {
  bounded_readonly_probe();guards_and_partial_results();pnp_state_and_guards();pnp_gpu_identity_boundaries();
  std::cout<<"windows boot wait probe: "<<checks<<" checks passed\n";
  return 0;
} catch(const std::exception& error) {
  std::cerr<<"windows boot wait probe: "<<error.what()<<'\n';return 1;
}
