#pragma once
#include "qssd_nvme_installer.hpp"

#include <algorithm>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <type_traits>
#include <vector>

namespace nvme_dma_fixture {
inline void require(bool ok,const char* text) { if (!ok) throw std::runtime_error(text); }
inline std::uint64_t get(const std::uint8_t* p,unsigned n) {
    std::uint64_t v=0; for(unsigned i=0;i<n;++i) v|=std::uint64_t(p[i])<<(8*i); return v;
}
inline void put(std::uint8_t* p,std::uint64_t v,unsigned n) {
    for(unsigned i=0;i<n;++i)p[i]=std::uint8_t(v>>(8*i));
}
struct Disk final : reverse_windows::BlockDisk {
    std::vector<std::uint8_t> data;
    std::uint64_t read_calls=0,write_calls=0,read_bytes_total=0,write_bytes_total=0,flush_calls=0;
    bool reject_reads=false,reject_writes=false;
    explicit Disk(std::size_t bytes=32U<<20):data(bytes) {
        for(std::size_t i=0;i<data.size();++i)data[i]=std::uint8_t((i*19)^(i>>9)^(i>>17));
    }
    std::uint64_t bytes()const noexcept override{return data.size();}
    std::uint64_t sectors()const noexcept override{return data.size()/512;}
    bool read_bytes(std::uint64_t offset,std::uint8_t* out,std::size_t n)override {
        if(reject_reads||offset>data.size()||n>data.size()-offset)return false;
        std::memcpy(out,data.data()+offset,n);++read_calls;read_bytes_total+=n;return true;
    }
    bool read(std::uint64_t lba,std::uint16_t n,std::uint8_t* out)override{return read_bytes(lba*512,out,n*512U);}
    bool write_bytes(std::uint64_t offset,std::size_t n,const std::uint8_t* in)override {
        if(reject_writes||offset>data.size()||n>data.size()-offset)return false;
        std::memcpy(data.data()+offset,in,n);++write_calls;write_bytes_total+=n;return true;
    }
    bool write(std::uint64_t lba,std::uint16_t n,const std::uint8_t* in)override{return write_bytes(lba*512,n*512U,in);}
    bool flush()override{++flush_calls;return true;}
};

template<class Controller=reverse_windows::QssdNvme>
struct Harness {
    static constexpr unsigned page=4096,depth=32,asq=0x1000,acq=0x2000,identify=0x9000;
    static constexpr unsigned list_base=0x10000,data_base=0x200000;
    struct Call { char kind;std::uint64_t address,bytes,offset; };
    struct Hole {std::uint64_t first=0,bytes=0;bool read=false,write=false;};
    Disk disk;
    std::vector<std::uint8_t> ram;
    std::unique_ptr<Controller> device;
    std::vector<Call> calls;
    std::function<void(std::uint64_t,std::uint8_t*,std::size_t)> backend_read;
    std::function<void(std::uint64_t,const std::uint8_t*,std::size_t)> backend_write;
    Hole hole;
    bool trace=true,force_write_failure=false,verify_references=true;
    std::uint64_t read_calls=0,write_calls=0,read_bytes=0,write_bytes=0,reference_calls=0,reference_bytes=0;
    std::uint64_t range_checks=0,rejected_reads=0,rejected_writes=0,irqs=0;
    unsigned tails[4]{},heads[4]{};

    explicit Harness(bool provenance=false,bool range=true,
                     typename Controller::Access access=Controller::Access::ReadOnly,
                     std::size_t disk_bytes=32U<<20)
        :disk(disk_bytes),ram(16U<<20,0xa5) {
        std::fill(ram.begin(),ram.begin()+data_base,0);
        typename Controller::ReadRam read=[this](auto at,auto* out,auto n) {
            if(!valid(at,n,false)){++rejected_reads;return false;}
            if(backend_read)backend_read(at,out,n);else std::memcpy(out,ram.data()+at,n);
            ++read_calls;read_bytes+=n;
            log('r',at,n);return true;
        };
        typename Controller::WriteRam write=[this](auto at,const auto* in,auto n) {
            if(!valid(at,n,true)||force_write_failure){++rejected_writes;return false;}
            if(backend_write)backend_write(at,in,n);else std::memcpy(ram.data()+at,in,n);
            ++write_calls;write_bytes+=n;
            log('w',at,n);return true;
        };
        typename Controller::Interrupt irq=[this](auto address,auto data) {
            require(address==0xfee00000&&data>=0x50&&data<=0x52,"MSI target mismatch");
            ++irqs;log('i',address,data);return true;
        };
        typename Controller::DmaReference reference;
        if(provenance)reference=[this](auto at,auto offset,const auto* bytes,auto n) {
            require(n&&n<=page-(at&(page-1)),"Provenance crossed a RAM page");
            if(verify_references){
                std::array<std::uint8_t,page> observed;
                if(backend_read)backend_read(at,observed.data(),n);
                require(at<=ram.size()&&n<=ram.size()-at&&
                        !std::memcmp(backend_read?observed.data():ram.data()+at,bytes,n),
                        "Provenance published before matching RAM bytes");
            }
            ++reference_calls;reference_bytes+=n;log('p',at,n,offset);
        };
        using Range=std::function<bool(std::uint64_t,std::size_t)>;
        Range check;
        if(range)check=[this](auto at,auto n){++range_checks;return valid(at,n,true);};
        if constexpr(std::is_constructible_v<Controller,reverse_windows::BlockDisk&,
                typename Controller::ReadRam,typename Controller::WriteRam,typename Controller::Interrupt,
                typename Controller::DmaReference,typename Controller::Access,reverse_windows::BlockDisk*,
                reverse_windows::ReadSeedPage,Range>) {
            device=std::make_unique<Controller>(disk,read,write,irq,reference,access,nullptr,
                                                reverse_windows::ReadSeedPage{},check);
        }else{
            device=std::make_unique<Controller>(disk,read,write,irq,reference,access);
        }
        device->set_config(4,2,6);
        device->set_config(0x54,4,0xfee00000);
        device->set_config(0x5c,2,0x50);
        device->set_config(0x52,2,1);
        mmio(0x24,(depth-1)<<16|(depth-1));
        device->write_mmio(Controller::initial_bar+0x28,8,asq);
        device->write_mmio(Controller::initial_bar+0x30,8,acq);
        mmio(0x14,0x00460001);
        require(device->evidence().ready,"NVMe did not enable");
        admin(9,0,0,7,0x00010001); // Two submission/completion queues.
    }
    void log(char kind,std::uint64_t at,std::uint64_t n,std::uint64_t off=0){if(trace)calls.push_back({kind,at,n,off});}
    bool valid(std::uint64_t at,std::size_t n,bool write)const {
        if(at>ram.size()||n>ram.size()-at)return false;
        return !(hole.bytes&&(write?hole.write:hole.read)&&at<hole.first+hole.bytes&&hole.first<at+n);
    }
    static unsigned sq(unsigned q){return q?0x4000+(q-1)*0x2000:asq;}
    static unsigned cq(unsigned q){return q?sq(q)+page:acq;}
    void set(std::uint64_t at,std::uint64_t value,unsigned n){put(ram.data()+at,value,n);}
    std::uint64_t read(std::uint64_t at,unsigned n)const{return get(ram.data()+at,n);}
    void mmio(unsigned off,unsigned value){device->write_mmio(Controller::initial_bar+off,4,value);}
    void clear_log(){calls.clear();read_calls=write_calls=read_bytes=write_bytes=reference_calls=reference_bytes=0;
        range_checks=rejected_reads=rejected_writes=irqs=0;}
    unsigned enqueue(unsigned q,unsigned op,std::uint64_t first,std::uint64_t second,
                     std::uint64_t lba,unsigned bytes,unsigned ns=1,unsigned flags=0) {
        const auto number=tails[q]++,slot=number%depth,at=sq(q)+64*slot;
        std::fill_n(ram.data()+at,64,0);ram[at]=std::uint8_t(op);ram[at+1]=std::uint8_t(flags);
        set(at+2,number+1,2);set(at+4,ns,4);set(at+24,first,8);set(at+32,second,8);
        set(at+40,lba,8);set(at+48,bytes?bytes/512-1:0,2);return number;
    }
    void ring(unsigned q){mmio(0x1000+q*8,tails[q]%depth);}
    unsigned completion(unsigned q,unsigned number)const {
        const auto at=cq(q)+16*(number%depth),raw=read(at+14,2);
        require((raw&1)==(1U^((number/depth)&1))&&read(at+8,2)==(number+1)%depth&&
                read(at+10,2)==q&&read(at+12,2)==number+1,"Completion identity/order/phase mismatch");
        return unsigned(raw>>1);
    }
    void consume(unsigned q,unsigned number){heads[q]=number+1;mmio(0x1004+q*8,heads[q]%depth);}
    void admin(unsigned op,unsigned ns,std::uint64_t first,std::uint32_t dw10,std::uint32_t dw11,
               unsigned expected=0) {
        const auto number=enqueue(0,op,first,0,0,0,ns),at=sq(0)+(number%depth)*64;
        set(at+40,dw10,4);set(at+44,dw11,4);ring(0);
        require(completion(0,number)==expected,"Admin command status mismatch");consume(0,number);
    }
    void create(unsigned q,bool msix=false) {
        admin(5,0,cq(q),(depth-1)<<16|q,(msix?q:0)<<16|3);
        admin(1,0,sq(q),(depth-1)<<16|q,q<<16|1);
    }
    void enable_msix() {
        using M=reverse_windows::QssdNvmeMsix;
        for(unsigned i=0;i<3;++i){
            mmio(M::table_offset+i*16,0xfee00000);mmio(M::table_offset+i*16+4,0);
            mmio(M::table_offset+i*16+8,0x50+i);mmio(M::table_offset+i*16+12,0);
        }
        device->set_config(M::capability+2,2,0x8000);
    }
    struct Span {std::uint64_t address;std::size_t bytes,offset;};
    std::vector<Span> prps(std::uint64_t first,unsigned bytes,bool contiguous=true,bool linked=false,
                          unsigned list=list_base) {
        std::vector<Span> result;
        const auto initial=std::min<std::size_t>(bytes,page-(first&(page-1)));
        result.push_back({first,initial,0});
        std::size_t done=initial;
        while(done<bytes){
            const auto i=result.size();
            const auto address=(first&~std::uint64_t(page-1))+page*i*(contiguous?1:2);
            const auto n=std::min<std::size_t>(page,bytes-done);
            result.push_back({address,n,done});done+=n;
        }
        const auto table=linked?list+page:list;
        if(linked)set(list+page-8,table,8);
        for(std::size_t i=1;i<result.size();++i)set(table+(i-1)*8,result[i].address,8);
        return result;
    }
    static std::uint64_t second(const std::vector<Span>& spans,bool linked=false,unsigned list=list_base) {
        if(spans.size()<2)return 0;
        return spans.size()==2?spans[1].address:(linked?list+page-8:list);
    }
    void verify(const std::vector<Span>& spans,std::uint64_t disk_offset=0)const {
        for(const auto& s:spans)require(!std::memcmp(ram.data()+s.address,disk.data.data()+disk_offset+s.offset,s.bytes),
                                     "RAM payload differs from backing bytes");
    }
};
} // namespace nvme_dma_fixture
