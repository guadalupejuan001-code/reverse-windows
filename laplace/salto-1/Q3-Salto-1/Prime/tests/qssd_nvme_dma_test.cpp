#include "qssd_nvme_dma_fixture.hpp"
#include <iostream>

namespace {
using nvme_dma_fixture::require;
using H=nvme_dma_fixture::Harness<>;
using N=reverse_windows::QssdNvme;
constexpr unsigned mib=1024*1024;
unsigned checks=0;
void check(bool ok,const char* text){++checks;require(ok,text);}

void identity_and_limits() {
    H h;h.create(1);
    h.admin(6,0,H::identify,1,0);
    check(h.ram[H::identify+77]==N::mdts&&N::max_transfer==(H::page<<h.ram[H::identify+77])&&
          N::max_transfer==mib,"MDTS and accepted maximum disagree");
    check(N::max_entries==64&&N::max_io_queues==16&&N::io_service_quantum==4&&
          N::io_service_byte_budget==mib,"Queue or scheduler bounds changed");
    check(((h.device->config(0x60,4)>>8)&255)==reverse_windows::PcieEndpoint::capability_offset&&
          (h.device->config(0x80,4)&255)==0x10&&h.device->pcie().link_width()==4,
          "NVMe PCI capability chain or endpoint width mismatch");
    h.device->set_config(0x88,2,0x5040);
    check(h.device->pcie().mps_bytes()==512&&h.device->pcie().mrrs_bytes()==4096,
          "NVMe did not route PCIe control writes");
    auto id=h.enqueue(1,2,H::data_base,0,0,mib+512);h.ring(1);
    check(h.completion(1,id)==0x80&&h.disk.read_calls==0,"Oversized read performed payload I/O");h.consume(1,id);
    id=h.enqueue(1,2,H::data_base,0,0,512,1,0x40);h.ring(1);
    check(h.completion(1,id)==2&&h.disk.read_calls==0,"SGL was accepted without support");
    h.device->reset();
    check(h.device->evidence().dma_read_calls==0&&h.device->evidence().dma_write_bytes==0&&
          h.device->pcie().mps_bytes()==128&&h.device->pcie().mrrs_bytes()==512,"Reset did not clear DMA state");
}

void reads() {
    for(bool contiguous:{false,true})for(bool linked:{false,true})for(bool provenance:{false,true}) {
        H h(provenance);h.create(1);h.enable_msix();h.device->enable_cooperative_io();h.clear_log();
        const auto spans=h.prps(H::data_base+(linked?512:0),mib,contiguous,linked);
        const auto before=h.ram[spans.front().address-1],after=h.ram[spans.back().address+spans.back().bytes];
        const auto id=h.enqueue(1,2,spans.front().address,H::second(spans,linked),0,mib);h.ring(1);
        check(!h.disk.read_calls&&h.device->has_pending_io(),"Doorbell performed cooperative payload work");
        check(h.device->service_pending_io()==1&&h.completion(1,id)==0,"One MiB read failed");h.verify(spans);
        check(h.ram[spans.front().address-1]==before&&
              h.ram[spans.back().address+spans.back().bytes]==after,"DMA overran payload boundary");
        if(!contiguous)for(std::size_t i=1;i<spans.size();++i)
            check(h.ram[spans[i].address-H::page]==0xa5,"Discontiguous PRP gap was written");
        const auto e=h.device->evidence();
        check(e.io_service_max_bytes==mib&&e.io_service_requested_bytes==mib,
              "One MiB command exceeded or omitted the slice byte budget");
        check(h.reference_calls==(provenance?spans.size():0)&&h.reference_bytes==(provenance?mib:0),
              "Provenance count or coverage changed");
        check(e.reference_dma_merged_spans==(provenance&&contiguous?1U:0U)&&
              e.reference_dma_merged_pages==(provenance&&contiguous?spans.size():0),
              "Merged provenance telemetry disagrees with actual callbacks");
        std::uint64_t copied=0,fragments=0,expected_offset=0;bool cq_written=false;
        for(const auto& call:h.calls){
            if(call.kind=='w'&&call.address>=H::data_base){copied+=call.bytes;++fragments;}
            if(call.kind=='p'){check(call.offset==expected_offset,"Provenance order changed");expected_offset+=call.bytes;}
            if(call.kind=='w'&&call.address==H::cq(1)){check(copied==mib,"CQ published before all DMA data");cq_written=true;}
            if(call.kind=='i')check(cq_written,"MSI-X preceded completion DMA");
        }
        check(copied==mib&&fragments==(contiguous?1:spans.size()),"Payload DMA coalescence count mismatch");
        check(h.device->msix_evidence().delivered==1&&h.irqs==1,"MSI-X completion notification missing");
    }
}

void writes_and_failures() {
    {
        H h(false,true,N::Access::ReadWrite);h.create(1);
        const auto spans=h.prps(H::data_base+512,mib,false,true);
        for(const auto& s:spans)std::memcpy(h.ram.data()+s.address,h.disk.data.data()+s.offset,s.bytes);
        const auto id=h.enqueue(1,1,spans.front().address,H::second(spans,true),4*mib/512,mib);h.ring(1);
        check(h.completion(1,id)==0&&h.disk.write_calls==1&&h.disk.write_bytes_total==mib,
              "One MiB write did not commit exactly one command");
        check(!std::memcmp(h.disk.data.data(),h.disk.data.data()+4*mib,mib),"One MiB write changed bytes");
    }
    for(bool range:{false,true}) {
        H h(true,range);h.create(1);h.enable_msix();h.clear_log();
        const auto spans=h.prps(H::data_base+512,4*H::page,true);
        h.hole={spans[1].address,H::page,false,true};
        const auto id=h.enqueue(1,2,spans.front().address,H::second(spans),0,4*H::page);h.ring(1);
        check(h.completion(1,id)==4&&h.reference_calls==1&&h.rejected_writes==1,
              "Invalid merged range lost scalar DMA/reference failure order");
        check(!std::memcmp(h.ram.data()+spans.front().address,h.disk.data.data(),spans.front().bytes)&&
              h.ram[spans[1].address]==0xa5&&h.ram[spans.back().address]==0xa5,
              "Invalid range touched the blocked page or a later fragment");
        check(h.device->evidence().reference_dma_fallbacks==1&&
              h.device->evidence().reference_dma_merged_spans==0,"Invalid range incorrectly reported fusion");
        for(const auto& call:h.calls)if(call.kind=='w'&&call.address>=H::data_base)
            check(call.bytes==spans.front().bytes,"Invalid range issued a combined DMA write");
    }
    {
        H h;h.create(1);h.clear_log();const auto spans=h.prps(H::data_base,mib);
        h.hole={H::list_base,H::page,true,false};
        const auto id=h.enqueue(1,2,spans[0].address,H::second(spans),0,mib);h.ring(1);
        check(h.completion(1,id)==4&&h.rejected_reads==1&&h.ram[H::data_base]==0xa5,
              "Unreadable PRP list changed payload RAM");
    }
    {
        H h;h.create(1);h.enable_msix();h.clear_log();const auto spans=h.prps(H::data_base,mib);
        h.hole={H::cq(1),H::page,false,true};
        h.enqueue(1,2,spans[0].address,H::second(spans),0,mib);h.ring(1);h.verify(spans);
        check(!h.device->evidence().ready&&std::string_view(h.device->evidence().last_fault)=="completion_queue_dma"&&
              h.irqs==0,"Failed CQ DMA produced a successful interrupt");
    }
}

void scheduling() {
    H h;h.enable_msix();h.create(1,true);h.create(2,true);h.device->enable_cooperative_io();h.clear_log();
    const auto a=h.prps(H::data_base,768*1024,true,false,H::list_base);
    const auto b=h.prps(H::data_base+2*mib,mib,true,false,H::list_base+2*H::page);
    const auto c=h.prps(H::data_base+4*mib,256*1024,true,false,H::list_base+4*H::page);
    const auto a_id=h.enqueue(1,2,a[0].address,H::second(a,false,H::list_base),0,768*1024);
    const auto c_id=h.enqueue(1,2,c[0].address,H::second(c,false,H::list_base+4*H::page),4*mib/512,256*1024);
    const auto b_id=h.enqueue(2,2,b[0].address,H::second(b,false,H::list_base+2*H::page),2*mib/512,mib);
    h.ring(1);h.ring(2);
    check(h.device->service_pending_io()==1&&h.disk.read_bytes_total==768*1024,
          "Mixed queues did not yield at the first request exceeding the byte budget");
    check(h.completion(1,a_id)==0&&h.read(H::cq(1)+16+14,2)==0&&h.read(H::cq(2)+14,2)==0,
          "A deferred queue advanced before the next slice");
    check(h.device->has_pending_io()&&h.device->service_pending_io()==1&&h.completion(2,b_id)==0,
          "A large deferred command starved");
    check(h.device->service_pending_io()==1&&h.completion(1,c_id)==0,"Smaller queued request did not resume");
    h.verify(a);h.verify(b,2*mib);h.verify(c,4*mib);
    check(h.device->evidence().io_service_max_bytes==mib&&h.device->evidence().io_service_requested_bytes==2*mib,
          "Mixed queue byte budget telemetry mismatch");
    H small;small.create(1);small.device->enable_cooperative_io();small.clear_log();
    for(unsigned i=0;i<5;++i)small.enqueue(1,2,H::data_base+i*H::page,0,i,512);
    small.ring(1);
    check(small.device->service_pending_io()==4&&small.device->service_pending_io()==1,
          "Small commands lost the four-command grant limit");

    // Three SQs share one CQ. With continuous small work, skipping a large
    // head that does not fit could starve SQ2 forever: SQ1 512K, SQ2 1M, SQ3 512K.
    H fair;fair.admin(9,0,0,7,0x00000002);fair.create(1);
    fair.admin(1,0,H::sq(2),(H::depth-1)<<16|2,1U<<16|1);
    fair.admin(1,0,H::sq(3),(H::depth-1)<<16|3,1U<<16|1);
    fair.device->enable_cooperative_io();fair.clear_log();
    auto fa=fair.prps(H::data_base,512*1024,true,false,H::list_base);
    auto fb=fair.prps(H::data_base+2*mib,mib,true,false,H::list_base+2*H::page);
    auto fc=fair.prps(H::data_base+4*mib,512*1024,true,false,H::list_base+4*H::page);
    for(unsigned i=0;i<8;++i){
        fair.enqueue(1,2,fa[0].address,H::second(fa,false,H::list_base),0,512*1024);
        fair.enqueue(2,2,fb[0].address,H::second(fb,false,H::list_base+2*H::page),0,mib);
        fair.enqueue(3,2,fc[0].address,H::second(fc,false,H::list_base+4*H::page),0,512*1024);
    }
    fair.ring(1);fair.ring(2);fair.ring(3);
    unsigned completed=0,large=0,seen[4]{};
    for(unsigned slice=0;slice<17&&completed<24;++slice){
        const auto count=fair.device->service_pending_io();check(count>0,"Fairness fixture made no progress");
        for(unsigned i=0;i<count;++i){
            const auto cqe=H::cq(1)+16*(completed%H::depth);
            const auto q=unsigned(fair.read(cqe+10,2));
            check(q>=1&&q<=3&&fair.read(cqe+12,2)==seen[q]+1&&
                  fair.read(cqe+8,2)==seen[q]+1&&(fair.read(cqe+14,2)>>1)==0,
                  "Shared CQ reordered or duplicated a submission");
            ++seen[q];large+=q==2;++completed;
        }
        fair.mmio(0x100c,completed%H::depth);
        if(slice==1)check(large==1,"Large request was bypassed on the next slice");
    }
    check(completed==24&&large==8&&seen[1]==8&&seen[3]==8,"Continuous small requests starved a large SQ");
}
}
int main(){try{identity_and_limits();reads();writes_and_failures();scheduling();
    std::cout<<"NVME_DMA_V88_PASS checks="<<checks<<" mdts=8 max_transfer=1048576 slice_bytes=1048576 queues=16 entries=64\n";
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
