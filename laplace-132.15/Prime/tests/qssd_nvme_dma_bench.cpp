#include "qssd_nvme_dma_fixture.hpp"
#include "memory_fabric.hpp"
#include <chrono>
#include <iostream>
#include <string_view>

namespace {
using H=nvme_dma_fixture::Harness<>;
using N=reverse_windows::QssdNvme;
using nvme_dma_fixture::require;
constexpr unsigned total_bytes=32U<<20,wave_commands=4;
void run(unsigned repetition,bool provenance,bool fixed,bool canonical) {
    const unsigned transfer=fixed?256U<<10:N::max_transfer;
    H h(provenance);h.trace=false;h.verify_references=false;h.create(1);h.device->enable_cooperative_io();h.clear_log();
    std::vector<H::Span> spans[wave_commands];
    for(unsigned i=0;i<wave_commands;++i)
        spans[i]=h.prps(H::data_base+i*(2U<<20)+512,transfer,true,true,H::list_base+i*2*H::page);
    std::unique_ptr<cosmic_pc::MemoryFabric> memory;
    if(canonical) {
        memory=std::make_unique<cosmic_pc::MemoryFabric>(h.ram.size(),h.ram.size());
        memory->configure_seeded_field(0,1U<<20,true);
        memory->write_block(0,h.ram.data(),H::data_base);
        h.backend_read=[&](auto at,auto* out,auto n){memory->read_block(at,out,n);};
        h.backend_write=[&](auto at,const auto* in,auto n){memory->write_block(at,in,n);};
    }
    std::uint64_t host_ns=0,checksum=1469598103934665603ULL,slices=0;
    for(unsigned offset=0;offset<total_bytes;offset+=wave_commands*transfer) {
        unsigned ids[wave_commands]{};
        for(unsigned i=0;i<wave_commands;++i)
            ids[i]=h.enqueue(1,2,spans[i][0].address,H::second(spans[i],true,H::list_base+i*2*H::page),
                             (offset+i*transfer)/512,transfer);
        if(memory)memory->write_block(H::sq(1),h.ram.data()+H::sq(1),H::depth*64);
        const auto start=std::chrono::steady_clock::now();
        h.ring(1);unsigned completed=0;
        while(completed<wave_commands) {
            const auto n=h.device->service_pending_io();
            require(n&&n<=wave_commands-completed,"Benchmark stalled or exceeded command count");++slices;
            for(unsigned i=0;i<n;++i){
                if(memory){const auto at=H::cq(1)+(ids[completed+i]%H::depth)*16;memory->read_block(at,h.ram.data()+at,16);}
                require(h.completion(1,ids[completed+i])==0,"Benchmark CQ error");
            }
            completed+=n;h.consume(1,ids[completed-1]);
        }
        host_ns+=std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-start).count();
        // Oracle and checksum remain outside the measured controller run loop.
        for(unsigned i=0;i<wave_commands;++i) {
            if(memory)for(const auto& s:spans[i])memory->read_block(s.address,h.ram.data()+s.address,s.bytes);
            h.verify(spans[i],offset+i*transfer);
            for(const auto& s:spans[i])for(std::size_t j=0;j<s.bytes;++j){checksum^=h.ram[s.address+j];checksum*=1099511628211ULL;}
        }
    }
    require(h.disk.read_bytes_total==total_bytes&&h.disk.read_calls==total_bytes/transfer&&
            !h.disk.write_calls&&!h.disk.flush_calls,"Benchmark performed unequal storage work");
    require(h.reference_bytes==(provenance?total_bytes:0),"Benchmark provenance bytes mismatch");
    std::cout<<"{\"schema\":\"prime-nvme-dma-v88-v1\",\"repetition\":"<<repetition
        <<",\"scenario\":\""<<(fixed?"fixed-256k":"advertised-max")<<(provenance?"-reference":"-plain")<<"\""
        <<",\"ram_backend\":\""<<(canonical?"MemoryFabric-Seeded":"memcpy")<<"\""
        <<",\"controller_max_bytes\":"<<N::max_transfer<<",\"command_bytes\":"<<transfer
        <<",\"logical_bytes\":"<<total_bytes<<",\"host_ns\":"<<host_ns<<",\"checksum\":"<<checksum
        <<",\"disk_reads\":"<<h.disk.read_calls<<",\"dma_read_calls\":"<<h.read_calls
        <<",\"dma_write_calls\":"<<h.write_calls<<",\"dma_read_bytes\":"<<h.read_bytes
        <<",\"dma_write_bytes\":"<<h.write_bytes<<",\"reference_calls\":"<<h.reference_calls
        <<",\"reference_bytes\":"<<h.reference_bytes<<",\"range_checks\":"<<h.range_checks
        <<",\"service_slices\":"<<slices<<",\"interrupts\":"<<h.irqs<<"}\n";
}
}
int main(int argc,char** argv) {
    unsigned repetitions=5;
    bool canonical=false;
    for(int i=1;i<argc;++i){
        const std::string_view arg=argv[i];
        if(arg=="--benchmark"&&i+1<argc)repetitions=unsigned(std::stoul(argv[++i]));
        else if(arg=="--canonical-ram")canonical=true;
        else return 2;
    }
    if(!repetitions||repetitions>25)return 2;
    try {for(unsigned r=0;r<repetitions;++r)for(bool fixed:{true,false})for(bool provenance:{false,true})run(r,provenance,fixed,canonical);}
    catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
