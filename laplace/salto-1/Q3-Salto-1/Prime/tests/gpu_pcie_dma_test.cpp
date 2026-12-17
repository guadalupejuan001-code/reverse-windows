#include "c08_guest_gpu.hpp"
#include <algorithm>
#include <array>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <unistd.h>

using reverse_windows::GuestGpuC08;
using reverse_windows::PcieEndpoint;
namespace {
std::uint64_t checks=0;
void require(bool ok,const char* why){++checks;if(!ok)throw std::runtime_error(why);}
struct Temporary {
  std::filesystem::path path;
  Temporary(){auto name=(std::filesystem::temp_directory_path()/"prime-v88-gpu-XXXXXX").string();require(mkdtemp(name.data()),"temporary directory");path=name;}
  ~Temporary(){std::error_code ignored;std::filesystem::remove_all(path,ignored);}
};
unsigned send(GuestGpuC08& gpu,unsigned op,std::uint64_t source,std::uint64_t dest,std::uint64_t bytes){
  const auto write=[&](unsigned offset,unsigned value){require(gpu.write32(RWGPU_BAR_DEFAULT+offset,value),"MMIO write");};
  write(RWGPU_REG_OFFSET_LO,std::uint32_t(source));write(RWGPU_REG_OFFSET_HI,std::uint32_t(source>>32));
  write(RWGPU_REG_AUX_LO,std::uint32_t(dest));write(RWGPU_REG_AUX_HI,std::uint32_t(dest>>32));
  write(RWGPU_REG_LENGTH,std::uint32_t(bytes));write(RWGPU_REG_LENGTH_HI,std::uint32_t(bytes>>32));
  write(RWGPU_REG_TICKET,gpu.read32(RWGPU_BAR_DEFAULT+RWGPU_REG_COMPLETED)+1);
  write(RWGPU_REG_DOORBELL,op);return gpu.read32(RWGPU_BAR_DEFAULT+RWGPU_REG_STATUS);
}
std::uint64_t counter(const GuestGpuC08& gpu,const char* key){
  std::ostringstream json;gpu.write_json(json);
  const auto text=json.str(),token=std::string("\"")+key+"\":";
  const auto at=text.find(token);require(at!=std::string::npos,"C08 JSON missing route counter");
  return std::stoull(text.substr(at+token.size()));
}
void exercise(){
  Temporary tmp;const auto volume=tmp.path/"vram.rqvd";
  cosmic_pc::PcMachine pc(16U*1024U*1024U);
  constexpr std::uint64_t source=0x200ffd,destination=0x300fff,commands=0x400000,vram=0x10000;
  constexpr std::size_t bytes=4099;
  std::vector<std::uint8_t> expected(bytes),actual(bytes);
  for(std::size_t i=0;i<bytes;++i)expected[i]=std::uint8_t((i*113U)^(i>>4));
  pc.cpu.memory.write_block(source,expected.data(),bytes);
  unsigned interrupts=0;bool irq_order=true,expect_download=false;
  GuestGpuC08* active=nullptr;
  {
    GuestGpuC08 gpu(pc,volume,[&](std::uint32_t address,std::uint16_t data){
      ++interrupts;irq_order&=address==0xfee00000&&data==0x55&&active&&
        active->read32(RWGPU_BAR_DEFAULT+RWGPU_REG_COMPLETED)>0;
      if(expect_download){
        pc.cpu.memory.read_block(destination,actual.data(),bytes);
        irq_order&=actual==expected&&active->read32(RWGPU_BAR_DEFAULT+RWGPU_REG_FENCE_LAST)==2;
      }
      return true;
    });active=&gpu;gpu.reset();
    require(gpu.config_read(0x34,1)==RWGPU_PCI_MSI_CAP,"MSI capability head");
    require(gpu.config_read(RWGPU_PCI_MSI_CAP+1,1)==PcieEndpoint::capability_offset,"MSI to PCIe chain");
    require(gpu.config_read(0x80,4)==PcieEndpoint::capability_header,"C08 integrated endpoint v2");
    require(gpu.config_read(0x92,2)==0x105,"C08 fixed Gen5 x16");
    gpu.config_write(4,2,6);
    gpu.config_write(RWGPU_PCI_MSI_CAP+4,4,0xfee00000);
    gpu.config_write(RWGPU_PCI_MSI_CAP+8,2,0x55);
    gpu.config_write(RWGPU_PCI_MSI_CAP+2,2,1);
    require(send(gpu,RWGPU_UPLOAD,source,vram,bytes)==RWGPU_OK,"upload");
    require(gpu.pcie_endpoint().stats().read_bytes==bytes,"DMA source bytes not accounted");
    const auto old_packets=gpu.pcie_endpoint().stats().write_requests;
    require(send(gpu,RWGPU_DOWNLOAD,vram,destination,bytes)==RWGPU_OK,"download");
    pc.cpu.memory.read_block(destination,actual.data(),bytes);require(actual==expected,"direct DMA exact bytes");
    const auto packets128=gpu.pcie_endpoint().stats().write_requests-old_packets;
    gpu.config_write(0x88,1,0x40); // MPS 512, preserve MRRS.
    const auto packets_before=gpu.pcie_endpoint().stats().write_requests;
    require(send(gpu,RWGPU_DOWNLOAD,vram,destination,bytes)==RWGPU_OK,"download MPS512");
    require(gpu.pcie_endpoint().stats().write_requests-packets_before<packets128,"MPS has no observable DMA effect");
    const auto before_invalid=gpu.pcie_endpoint().stats();
    require(send(gpu,RWGPU_UPLOAD,0x9ffff,vram,2)==RWGPU_INVALID,"reserved RAM accepted");
    require(gpu.pcie_endpoint().stats().read_bytes==before_invalid.read_bytes,"invalid DMA counted successful data");
    struct Packet { RwGpuDmaTransfer transfer; std::array<RwGpuDmaRange,2> ranges; } packet{};
    packet.transfer={{RWGPU_DMA_UPLOAD,sizeof(Packet)},vram,std::uint32_t(bytes),2};
    packet.ranges={RwGpuDmaRange{source,127,0},RwGpuDmaRange{source+127,std::uint32_t(bytes-127),0}};
    pc.cpu.memory.write_block(commands,reinterpret_cast<const std::uint8_t*>(&packet),sizeof(packet));
    const auto before_upload=gpu.pcie_endpoint().stats().read_bytes;
    require(send(gpu,RWGPU_SUBMIT_DMA,commands,1,sizeof(packet))==RWGPU_OK,"scatter upload");
    require(gpu.pcie_endpoint().stats().read_bytes-before_upload==sizeof(packet)+bytes,"command and payload accounting");
    require(interrupts==1&&irq_order,"upload fence/MSI order");
    gpu.write32(RWGPU_BAR_DEFAULT+RWGPU_REG_IRQ_ACK,UINT32_MAX);
    packet.transfer.header.opcode=RWGPU_DMA_DOWNLOAD;
    packet.ranges={RwGpuDmaRange{destination,127,0},RwGpuDmaRange{destination+127,std::uint32_t(bytes-127),0}};
    pc.cpu.memory.write_block(commands,reinterpret_cast<const std::uint8_t*>(&packet),sizeof(packet));
    expect_download=true;
    require(send(gpu,RWGPU_SUBMIT_DMA,commands,2,sizeof(packet))==RWGPU_OK,"scatter download");
    expect_download=false;
    require(interrupts==2&&irq_order,"DMA bytes/fence must precede MSI");
    gpu.write32(RWGPU_BAR_DEFAULT+RWGPU_REG_IRQ_ACK,UINT32_MAX);
    packet.transfer.header.opcode=RWGPU_DMA_UPLOAD;packet.ranges[1].ram=pc.cpu.memory.size();
    pc.cpu.memory.write_block(commands,reinterpret_cast<const std::uint8_t*>(&packet),sizeof(packet));
    const auto before_bad=gpu.pcie_endpoint().stats();
    require(send(gpu,RWGPU_SUBMIT_DMA,commands,3,sizeof(packet))==RWGPU_INVALID,"bad later scatter span accepted");
    require(gpu.pcie_endpoint().stats().read_bytes-before_bad.read_bytes==sizeof(packet),"scatter validation read payload early");
    require(gpu.pcie_endpoint().stats().write_bytes==before_bad.write_bytes,"invalid scatter wrote RAM");
    require(gpu.read32(RWGPU_BAR_DEFAULT+RWGPU_REG_FENCE_FAULT)==3&&interrupts==3,"fault fence/MSI");
    gpu.write32(RWGPU_BAR_DEFAULT+RWGPU_REG_ENGINE_RESET,1);
    require(send(gpu,RWGPU_DOWNLOAD,vram,destination,bytes)==RWGPU_OK,"VRAM after rejected scatter");
    pc.cpu.memory.read_block(destination,actual.data(),bytes);require(actual==expected,"rejected scatter changed bytes");
    gpu.config_write(4,2,2);const auto disabled=gpu.pcie_endpoint().stats().read_bytes;
    require(send(gpu,RWGPU_UPLOAD,source,vram,64)==RWGPU_UNAVAILABLE,"bus master required");
    require(gpu.pcie_endpoint().stats().read_bytes==disabled,"disabled DMA accounted");
    gpu.config_write(4,2,6);
    gpu.set_vram_bus512_enabled(true);
    const auto upload_beats=gpu.vram_bus_stats().beat512_bytes;
    const auto write_view_before=counter(gpu,"vram_write_view_bytes");
    require(send(gpu,RWGPU_UPLOAD,source,vram+8192,64)==RWGPU_OK,"short512 upload");
#if REVERSE_WINDOWS_GPU_WRITE_VIEW
    require(counter(gpu,"vram_write_view_bytes")-write_view_before==64,
            "short upload did not use the enabled write view");
    require(gpu.vram_bus_stats().beat512_bytes==upload_beats,
            "direct write view counted an eliminated VRAM cache copy");
#else
    require(counter(gpu,"vram_write_view_bytes")==write_view_before,"disabled write view counted bytes");
    require(gpu.vram_bus_stats().beat512_bytes-upload_beats>=64,"real VRAM cache payload missed512 transport");
#endif
    // COPY intentionally retains its full-source snapshot before the write.
    // Exercise both real 64-byte VRAM copies regardless of the upload policy.
    const auto before_copy=gpu.pcie_endpoint().stats();
    const auto copy_beats=gpu.vram_bus_stats().beat512_bytes;
    require(send(gpu,RWGPU_COPY,vram+8192,vram+12288,64)==RWGPU_OK,"resident512 COPY");
    require(gpu.vram_bus_stats().beat512_bytes-copy_beats>=128,
            "VRAM COPY did not transport both the source snapshot and destination payload");
    require(gpu.pcie_endpoint().stats().read_bytes==before_copy.read_bytes&&
            gpu.pcie_endpoint().stats().write_bytes==before_copy.write_bytes,
            "VRAM-only COPY accounted guest PCIe DMA bytes");
    std::array<std::uint8_t,64> copied{};copied.fill(0x5a);
    pc.cpu.memory.write_block(destination,copied.data(),copied.size());
    require(send(gpu,RWGPU_DOWNLOAD,vram+12288,destination,copied.size())==RWGPU_OK,"512 COPY download");
    pc.cpu.memory.read_block(destination,copied.data(),copied.size());
    require(std::equal(copied.begin(),copied.end(),expected.begin()),"512 COPY changed payload bytes");
    std::ostringstream json;gpu.write_json(json);require(json.str().find("\"modeled_write_requests\"")!=std::string::npos,"C08 JSON missing bus counters");
  }
  reverse_windows::QssdDisk disk(volume,reverse_windows::QssdDisk::Access::ReadOnly);
  require(disk.read_bytes(vram,actual.data(),bytes)&&actual==expected,"durable VRAM reopen");
  std::array<std::uint8_t,64> persisted_copy{};persisted_copy.fill(0x5a);
  require(disk.read_bytes(vram+12288,persisted_copy.data(),persisted_copy.size())&&
          std::equal(persisted_copy.begin(),persisted_copy.end(),expected.begin()),"durable 512 COPY reopen");
  require(disk.stats().commits==4,"PCIe planning fragmented commits or persisted rejected payload");
  GuestGpuC08 no_msi(pc,tmp.path/"without-msi.rqvd");
  require(no_msi.config_read(0x34,1)==0x80&&(no_msi.config_read(4,4)&0x00100000),"PCIe head without MSI");
}
}
int main(){try{exercise();std::cout<<"GPU_PCIE_DMA_PASS checks="<<checks<<'\n';return 0;}
catch(const std::exception& e){std::cerr<<"GPU_PCIE_DMA_FAIL "<<e.what()<<'\n';return 1;}}
