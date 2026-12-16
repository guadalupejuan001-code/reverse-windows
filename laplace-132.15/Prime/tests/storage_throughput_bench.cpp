#include "qssd_disk.hpp"
#include "qssd_nvme_installer.hpp"
#include "memory_fabric.hpp"
#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {
using Disk=reverse_windows::QssdDisk;
using Nvme=reverse_windows::QssdNvme;
using Clock=std::chrono::steady_clock;
constexpr std::size_t page=4096;
constexpr std::uint64_t disk_base=UINT64_C(1)<<30,ram_base=UINT64_C(4)<<20;
void need(bool value,const char* reason){if(!value)throw std::runtime_error(reason);}
struct Directory {
    std::filesystem::path path;
    Directory(){auto s=(std::filesystem::temp_directory_path()/"storage-throughput-bench-XXXXXX").string();
        const auto* p=::mkdtemp(s.data());need(p,"benchmark temporary directory");path=p;}
    ~Directory(){std::error_code e;std::filesystem::remove_all(path,e);}
};
std::uint64_t digest(const std::uint8_t* p,std::size_t n,std::uint64_t h=14695981039346656037ULL){
    for(std::size_t i=0;i<n;++i)h=(h^p[i])*1099511628211ULL;return h;
}
std::vector<std::uint8_t> operand(const std::string& data,std::size_t size) {
    std::vector<std::uint8_t> result(size);
    std::uint64_t rng=UINT64_C(0x817233fa5698aabb);
    for(std::size_t i=0;i<size;++i) {
        if(data=="repeated")result[i]=std::uint8_t((i%page)%17+1);
        else if(data=="dense") {rng^=rng<<13;rng^=rng>>7;rng^=rng<<17;result[i]=std::uint8_t(rng>>24);}
    }
    return result;
}
void populate(Disk& disk,const std::vector<std::uint8_t>& data) {
    for(std::size_t at=0;at<data.size();) {
        const auto count=std::min<std::size_t>(8U<<20,data.size()-at);
        need(disk.write_bytes(disk_base+at,count,data.data()+at),"prepare disk");at+=count;
    }
}
// Real controller queues and completion writes, with production MemoryFabric
// callbacks. Queue publication/readback is included in the measured operation;
// payload verification and fixture preparation are outside it.
struct Pipe {
    cosmic_pc::MemoryFabric memory{UINT64_C(128)<<20,UINT64_C(128)<<20};
    Nvme nvme;
    std::uint64_t dma_reads=0,dma_writes=0,dma_read_bytes=0,dma_write_bytes=0;
    unsigned next[2]{},head[2]{};
    static constexpr unsigned depth=32,asq=0x1000,acq=0x2000,isq=0x4000,icq=0x5000,list=0x10000;
    explicit Pipe(Disk& disk):nvme(disk,
      [this](auto at,auto* out,auto n){if(at>memory.size()||n>memory.size()-at)return false;
        memory.read_block(at,out,n);++dma_reads;dma_read_bytes+=n;return true;},
      [this](auto at,const auto* in,auto n){if(at>memory.size()||n>memory.size()-at)return false;
        memory.write_block(at,in,n);++dma_writes;dma_write_bytes+=n;return true;},
      Nvme::Interrupt{},Nvme::DmaReference{},Nvme::Access::ReadWrite) {
        memory.configure_seeded_field(0,UINT64_C(1)<<20,true);
        nvme.set_config(4,2,6);
        reg(0x24,(depth-1)<<16|(depth-1));reg(0x28,asq,8);reg(0x30,acq,8);reg(0x14,0x00460001);
        need(nvme.evidence().ready,"enable NVMe benchmark");
        admin(5,icq,(depth-1)<<16|1,1);admin(1,isq,(depth-1)<<16|1,1U<<16|1);
    }
    static void put(std::uint8_t* p,std::uint64_t v,unsigned n){for(unsigned i=0;i<n;++i)p[i]=std::uint8_t(v>>(8*i));}
    static std::uint64_t get(const std::uint8_t* p,unsigned n){std::uint64_t v=0;for(unsigned i=0;i<n;++i)v|=std::uint64_t(p[i])<<(8*i);return v;}
    void reg(unsigned at,std::uint64_t value,unsigned width=4){nvme.write_mmio(Nvme::initial_bar+at,width,value);}
    void submit(unsigned q,std::array<std::uint8_t,64>& command) {
        const auto number=next[q]++,slot=number%depth;
        put(command.data()+2,number+1,2);
        memory.write_block((q?isq:asq)+slot*64,command.data(),command.size());
        reg(0x1000+q*8,next[q]%depth);
        std::array<std::uint8_t,16> completion;
        memory.read_block((q?icq:acq)+head[q]*16,completion.data(),completion.size());
        need((get(completion.data()+14,2)>>1)==0&&get(completion.data()+12,2)==std::uint16_t(number+1),"NVMe completion");
        need((completion[14]&1)==(1^((number/depth)&1)),"NVMe completion phase");
        head[q]=(head[q]+1)%depth;reg(0x1004+q*8,head[q]);
    }
    void admin(unsigned op,std::uint64_t address,unsigned dw10,unsigned dw11){
        std::array<std::uint8_t,64> command{};command[0]=std::uint8_t(op);
        put(command.data()+24,address,8);put(command.data()+40,dw10,4);put(command.data()+44,dw11,4);submit(0,command);
    }
    void io(bool write,std::uint64_t address,std::uint64_t disk_address,std::size_t count){
        const auto first=std::min<std::size_t>(count,page-(address%page));
        const auto pages=(count-first+page-1)/page;
        std::uint64_t second=0;
        if(pages==1)second=address+first;
        else if(pages>1){
            std::array<std::uint8_t,Nvme::max_transfer/page*8> prps;
            for(std::size_t i=0;i<pages;++i)put(prps.data()+i*8,address+first+i*page,8);
            memory.write_block(list,prps.data(),pages*8);second=list;
        }
        std::array<std::uint8_t,64> command{};command[0]=write?1:2;
        put(command.data()+4,1,4);put(command.data()+24,address,8);put(command.data()+32,second,8);
        put(command.data()+40,disk_address/512,8);put(command.data()+48,count/512-1,2);submit(1,command);
    }
};
void run(const std::filesystem::path& directory,const std::string& suite,const std::string& data,
         std::size_t count,std::size_t offset,std::size_t working,bool smoke,unsigned serial) {
    const bool write=suite.find("write")!=std::string::npos,nvme=suite.find("nvme")==0;
    const auto file=directory/(std::to_string(serial)+".rqvd");
    Disk::create_bytes(file,UINT64_C(4)<<30);
    auto source=operand(data,working+offset);
    auto poison=source;
    for(auto& byte:poison)byte^=0x5a;
    std::vector<std::uint8_t> observed(count+32,0x7b);
    // To isolate the storage change, no borrowed views or mock RAM callback is
    // substituted. The backend verifies and fsyncs real journal transactions.
    Disk disk(file,Disk::Access::ReadWrite,{},reverse_windows::qssd_seed::system_seed);
    // Every timed write must replace different bytes, including zero writes.
    // Initialization is durable and excluded from the measured counters/time.
    if(write)populate(disk,poison);
    else if(data!="zero")populate(disk,source);
    std::unique_ptr<Pipe> pipe;
    if(nvme){
        pipe=std::make_unique<Pipe>(disk);
        // Write commands consume the expected operand. Read destinations are
        // poisoned below before EVERY pass, so a no-op DMA cannot pass even
        // when the same small working set is measured repeatedly.
        if(write)pipe->memory.write_block(ram_base,source.data(),source.size());
    }
    const auto cycles=write?1U:(smoke?1U:(working<=65536?64U:1U));
    const auto commands_per_pass=working/count;
    const auto iterations=commands_per_pass*cycles;
    std::uint64_t elapsed=0,hash=14695981039346656037ULL,expected=hash,poisoned_passes=0;
    const auto before=disk.io_stats();const auto commits=disk.stats().commits;
    const auto read_calls=pipe?pipe->dma_reads:0,write_calls=pipe?pipe->dma_writes:0;
    for(std::size_t i=0;i<iterations;++i){
        const auto command_in_pass=i%commands_per_pass;
        const auto at=offset+command_in_pass*count;
        if(pipe&&!write&&command_in_pass==0) {
            // Ranges are disjoint within each pass. XOR changes every byte
            // relative to its expected value; re-poisoning is outside timing
            // and outside controller DMA statistics. This intentionally
            // measures a pre-touched overwrite workload, not cold DRAM.
            pipe->memory.write_block(ram_base,poison.data(),poison.size());
            ++poisoned_passes;
        }
        // Both a timed QSSD read and an untimed verification read must fill
        // this buffer. Retaining a previous successful result cannot pass.
        std::memcpy(observed.data()+16,poison.data()+at,count);
        const auto begin=Clock::now();
        if(nvme)pipe->io(write,ram_base+at,disk_base+at,count);
        else if(write)need(disk.write_bytes(disk_base+at,count,source.data()+at),"timed write");
        else need(disk.read_bytes(disk_base+at,observed.data()+16,count),"timed read");
        elapsed+=std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-begin).count();
        if(write)need(disk.read_bytes(disk_base+at,observed.data()+16,count),"write oracle read");
        else if(nvme)pipe->memory.read_block(ram_base+at,observed.data()+16,count);
        need(std::equal(source.begin()+at,source.begin()+at+count,observed.begin()+16),"storage byte oracle");
        need(std::all_of(observed.begin(),observed.begin()+16,[](auto v){return v==0x7b;})&&
             std::all_of(observed.end()-16,observed.end(),[](auto v){return v==0x7b;}),"oracle buffer guards");
        hash=digest(observed.data()+16,count,hash);expected=digest(source.data()+at,count,expected);
    }
    const auto after=disk.io_stats();
    if(write)need(after.sync_calls-before.sync_calls==iterations&&disk.stats().commits-commits==iterations,"equal durability work");
    need(hash==expected,"benchmark final digest");
    need(poisoned_passes==(nvme&&!write?cycles:0),"every NVMe read pass poisoned");
    std::cout<<"{\"schema\":\"storage-throughput-v2\",\"case_id\":\""<<suite<<'-'<<data<<'-'<<count<<'-'<<offset<<'-'<<working
        <<"\",\"suite\":\""<<suite<<"\",\"operation\":\""<<(write?"write":"read")<<"\",\"data\":\""<<data
        <<"\",\"count\":"<<count<<",\"offset\":"<<offset<<",\"working_set_bytes\":"<<working
        <<",\"host_operand_bytes\":"<<source.size()+poison.size()+observed.size()<<",\"iterations\":"<<iterations
        <<",\"requested_bytes\":"<<iterations*count<<",\"elapsed_ns\":"<<elapsed
        <<",\"checksum\":"<<hash<<",\"expected_checksum\":"<<expected<<",\"exact\":true"
        <<",\"disk_read_calls\":"<<after.read_calls-before.read_calls<<",\"disk_write_calls\":"<<after.write_calls-before.write_calls
        <<",\"sync_calls\":"<<after.sync_calls-before.sync_calls<<",\"sync_ns\":"<<after.sync_ns-before.sync_ns
        <<",\"dma_read_calls\":"<<(pipe?pipe->dma_reads-read_calls:0)
        <<",\"dma_write_calls\":"<<(pipe?pipe->dma_writes-write_calls:0)
        <<",\"poisoned_passes\":"<<poisoned_passes<<",\"destination_poison_xor\":90"
        <<",\"observed_poisoned_each_operation\":true,\"write_destination_initialized_different\":"<<(write?"true":"false")
        <<",\"verification_outside_timer\":true,\"io_counters_include_verification\":true,\"working_set_kind\":\"full_touched_logical_data_range\"}\n";
}
}
int main(int argc,char** argv){try{
    bool smoke=false;std::string selected="all";
    for(int i=1;i<argc;++i){const std::string arg=argv[i];if(arg=="--smoke")smoke=true;
        else if(arg=="--suite"&&i+1<argc)selected=argv[++i];else return 2;}
    need(selected=="all"||selected=="qssd-read"||selected=="qssd-write"||selected=="nvme-read"||selected=="nvme-write","suite name");
    Directory directory;unsigned serial=0;
    for(const auto* suite:{"qssd-read","qssd-write","nvme-read","nvme-write"}) {
        if(selected!="all"&&selected!=suite)continue;
        const std::string name=suite;
        for(const auto* data:{"zero","repeated","dense"}) {
            // Small full working set covers request latency; the large case
            // scans64MiB exactly once. Large writes use1MiB commands, retaining
            // every completion fsync while keeping CI runtime bounded.
            for(const auto count:{std::size_t(4096),std::size_t(1U<<20)}) {
                const auto working=count==4096?std::size_t(64U<<10):std::size_t(smoke?4U<<20:64U<<20);
                for(const auto offset:{std::size_t(0),std::size_t(name.find("nvme")==0?512:17)})
                    run(directory.path,name,data,count,offset,working,smoke,serial++);
            }
        }
    }
    return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
