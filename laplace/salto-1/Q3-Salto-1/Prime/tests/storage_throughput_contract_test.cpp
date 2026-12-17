#include "qssd_disk.hpp"
#include "qssd_nvme_dma_fixture.hpp"
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <random>

namespace {
using D=reverse_windows::QssdDisk;
void need(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}
struct Directory {
    std::filesystem::path path;
    Directory(){auto s=(std::filesystem::temp_directory_path()/"storage-throughput-XXXXXX").string();
        auto* p=::mkdtemp(s.data());need(p,"temporary directory");path=p;}
    ~Directory(){std::error_code e;std::filesystem::remove_all(path,e);}
};
void disk_contract(const std::filesystem::path& path) {
    constexpr std::size_t page=4096,bytes=2U<<20;
    constexpr std::uint64_t base=(UINT64_C(1)<<50)+17*page;
    D::create_bytes(path,D::kMaxLogicalBytes);
    std::vector<std::uint8_t> oracle(bytes),readback(bytes+32,0x9d),source(512*page);
    std::mt19937_64 rng(0x351277aa);
    {
        D disk(path,D::Access::ReadWrite,{},reverse_windows::qssd_seed::system_seed);
        need(disk.read_bytes(base,readback.data()+16,bytes),"missing extent read");
        need(std::equal(oracle.begin(),oracle.end(),readback.begin()+16),"missing extent zero bytes");
        for(std::size_t i=0;i<source.size();++i)source[i]=std::uint8_t((i%page)%17+1);
        need(disk.write_bytes(base,source.size(),source.data()),"uniform recipe range write");
        oracle=source;
        // Open a uniform node at both radix edges, then replace only a partial
        // page. Later reads must use the current epoch and exact rotated page.
        for(const auto block:{0U,15U,16U,31U,255U,256U,511U}) {
            const auto at=block*page+13,n=std::min<std::size_t>(page-17,bytes-at);
            for(std::size_t i=0;i<n;++i)source[i]=std::uint8_t(rng());
            need(disk.write_bytes(base+at,n,source.data()),"partial overwrite");
            std::copy_n(source.data(),n,oracle.data()+at);
        }
        for(unsigned trial=0;trial<180;++trial) {
            const auto at=trial<64?trial*page+std::size_t(trial%31):std::size_t(rng()%bytes);
            const auto count=std::min<std::size_t>(bytes-at,trial%3?std::size_t(1+rng()%65537):bytes-at);
            std::fill(readback.begin(),readback.end(),0x9d);
            need(disk.read_bytes(base+at,readback.data()+16,count),"bounded extent read");
            need(std::equal(oracle.begin()+at,oracle.begin()+at+count,readback.begin()+16),"extent byte oracle");
            need(std::all_of(readback.begin(),readback.begin()+16,[](auto v){return v==0x9d;})&&
                 std::all_of(readback.begin()+16+count,readback.end(),[](auto v){return v==0x9d;}),"destination guard changed");
        }
        // Repeated hashing must stop at the exact source tail. Both partial
        // ends preserve bytes from the previous committed version.
        for(std::size_t i=0;i<source.size();++i)source[i]=std::uint8_t(i%page);
        const std::size_t at=9,count=bytes-23;
        need(disk.write_bytes(base+at,count,source.data()),"unaligned repeated operand write");
        std::copy_n(source.data(),count,oracle.data()+at);
        need(disk.read_bytes(base,readback.data(),bytes)&&
             std::equal(oracle.begin(),oracle.end(),readback.begin()),"unaligned write exact");
        need(disk.io_stats().sync_calls==disk.stats().commits,"write durability barrier retained");
        need(!disk.read_bytes(D::kMaxLogicalBytes-1,readback.data(),2)&&
             !disk.read_bytes(base,nullptr,1)&&disk.read_bytes(base,nullptr,0),"read range contract");
        need(!disk.write_bytes(D::kMaxLogicalBytes-1,2,source.data()),"write range contract");
    }
    D disk(path,D::Access::ReadOnly);
    need(disk.read_bytes(base,readback.data(),bytes)&&
         std::equal(oracle.begin(),oracle.end(),readback.begin()),"durable reopened oracle");
}
void prp_contract() {
    using H=nvme_dma_fixture::Harness<>;
    H h;h.create(1);
    for(const auto count:{512U,4096U,8192U,65536U,1048576U})for(const auto offset:{0U,512U})for(bool split:{false,true}) {
        auto spans=h.prps(H::data_base+offset,count,!split,true);
        const auto id=h.enqueue(1,2,spans[0].address,H::second(spans,true),0,count);
        h.ring(1);need(h.completion(1,id)==0,"PRP read completion");h.consume(1,id);h.verify(spans);
    }
    // Poison a later PRP after a previously successful, fully populated list.
    // An uninitialized scratch must never retain a previous command's entries.
    auto spans=h.prps(H::data_base,65536,true,true);
    h.set(H::list_base+H::page+8,3,8);
    h.clear_log();
    const auto id=h.enqueue(1,2,spans[0].address,H::second(spans,true),0,65536);
    h.ring(1);need(h.completion(1,id)==4,"malformed PRP rejected");h.consume(1,id);
    need(h.write_bytes==16,"malformed list wrote payload");
}
}
int main(){try{Directory d;disk_contract(d.path/"disk.rqvd");prp_contract();
    std::cout<<"STORAGE_THROUGHPUT_CONTRACT_PASS high_address=1 bounds=1 reopened=1 malformed_prps=1\n";
    return 0;}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
