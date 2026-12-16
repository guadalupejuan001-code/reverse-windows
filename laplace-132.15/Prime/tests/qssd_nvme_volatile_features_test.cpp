#include "qssd_nvme_installer.hpp"
#include <array>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {
using reverse_windows::QssdNvme;
using reverse_windows::QssdNvmeMsix;
constexpr unsigned asq=0x1000, acq=0x2000, cq1=0x3000, sq1=0x4000, data=0x5000;
constexpr unsigned cq2=0x7000, sq2=0x8000, admin_depth=16;
void check(bool ok,const char* why) { if (!ok) throw std::runtime_error(why); }
class Disk final : public reverse_windows::BlockDisk {
public:
    std::uint64_t bytes() const noexcept override { return 65536; }
    std::uint64_t sectors() const noexcept override { return bytes()/512; }
    bool read(std::uint64_t lba,std::uint16_t n,std::uint8_t* dst) override {
        if (lba+n>sectors()) return false;
        std::memset(dst,0xa5,n*512U); return true;
    }
    bool read_bytes(std::uint64_t at,std::uint8_t* dst,std::size_t n) override {
        if (at>bytes() || n>bytes()-at) return false;
        std::memset(dst,0xa5,n);return true;
    }
    bool write(std::uint64_t,std::uint16_t,const std::uint8_t*) override { return false; }
    bool flush() override { return true; }
};
class Queues {
public:
    Disk disk;
    std::array<std::uint8_t,65536> ram{};
    std::vector<unsigned> irqs;
    QssdNvme device{disk,
        [this](auto addr,auto* dst,auto n) {
            if (addr>ram.size() || n>ram.size()-addr) return false;
            std::memcpy(dst,ram.data()+addr,n); return true;
        },[this](auto addr,const auto* src,auto n) {
            if (addr>ram.size() || n>ram.size()-addr) return false;
            std::memcpy(ram.data()+addr,src,n); return true;
        },[this](auto addr,auto vector) {
            check(addr==0xfee00000,"wrong MSI address"); irqs.push_back(vector); return true;
        }};
    unsigned submitted=0, consumed=0, cid=0;
    void write(unsigned where,std::uint64_t value,unsigned width) {
        for (unsigned i=0;i<width;++i) ram.at(where+i)=std::uint8_t(value>>(8*i));
    }
    unsigned read(unsigned where,unsigned width) const {
        unsigned value=0;
        for (unsigned i=0;i<width;++i) value|=unsigned(ram.at(where+i))<<(8*i);
        return value;
    }
    void mmio(unsigned offset,std::uint64_t value,unsigned width=4) {
        device.write_mmio(QssdNvme::initial_bar+offset,width,value);
    }
    void restart() {
        mmio(0x14,0);
        ram.fill(0); submitted=consumed=0;
        device.set_config(4,2,6);
        mmio(0x24,((admin_depth-1)<<16)|(admin_depth-1));
        mmio(0x28,asq,8); mmio(0x30,acq,8); mmio(0x14,0x00460001);
        check(device.evidence().ready,"controller not ready");
    }
    Queues() { restart(); }
    unsigned post(unsigned op,unsigned dw10=0,unsigned dw11=0,unsigned prp=data,unsigned nsid=0) {
        const auto slot=asq+64*(submitted%admin_depth);
        std::memset(ram.data()+slot,0,64);
        write(slot,op,1); write(slot+2,++cid,2); write(slot+4,nsid,4);
        write(slot+24,prp,8); write(slot+40,dw10,4); write(slot+44,dw11,4);
        mmio(0x1000,++submitted%admin_depth);
        return cid;
    }
    bool available() const {
        const auto word=read(acq+16*(consumed%admin_depth)+14,2);
        return (word&1)==((consumed/admin_depth)%2==0);
    }
    unsigned pop(unsigned id,unsigned status=0) {
        const auto slot=acq+16*(consumed%admin_depth);
        check(available() && read(slot+12,2)==id && read(slot+10,2)==0,"wrong CQE order, phase or queue");
        if ((read(slot+14,2)>>1)!=status) {
            std::cerr<<"CID "<<id<<" expected SC "<<status<<" actual "<<(read(slot+14,2)>>1)<<"\n";
            throw std::runtime_error("wrong CQE status");
        }
        const auto result=read(slot,4);
        mmio(0x1004,++consumed%admin_depth);
        return result;
    }
    unsigned command(unsigned op,unsigned dw10,unsigned dw11=0,unsigned prp=data,unsigned status=0,unsigned nsid=0) {
        return pop(post(op,dw10,dw11,prp,nsid),status);
    }
    void queue(unsigned qid,unsigned vec,unsigned cq,unsigned sq) {
        command(5,(7U<<16)|qid,(vec<<16)|3,cq);
        command(1,(7U<<16)|qid,(qid<<16)|1,sq);
    }
};
void arbitration() {
    Queues q;
    check((q.device.read_mmio(QssdNvme::initial_bar,4)&(3U<<17))==0,"unadvertised WRR support");
    check(q.command(10,1)==0,"default arbitration");
    const unsigned value=0x32172303;
    q.command(9,1,value);
    check(q.command(10,1)==value,"arbitration lost on readback");
    q.command(9,1,value|8,data,2);
    q.command(9,1,0,data,0x10f,1); q.command(10,1,0,data,0x0b,88);
    check(q.command(10,1,0,data,0,1)==value,"namespace readback lost arbitration");
    q.command(9,0x80000001U,0,data,0x10d); q.command(10,0x101,0,data,2);
    check(q.command(10,1)==value,"invalid set changed current arbitration");
    q.command(9,7,0x00010001);
    q.command(9,0x80000007U,0,data,0x10d);
    q.command(9,7,0,data,0x10f,1);
    q.command(10,0x107,0,data,2);
    q.command(10,7,0,data,0x0b,88);
    check(q.command(10,7,0,data,0,1)==0x00010001,"invalid requests changed the negotiated queue counts");
    q.queue(1,0,cq1,sq1);
    q.command(1,(7U<<16)|2,(1U<<16)|1,sq2); // Both SQs share CQ1.
    q.device.enable_cooperative_io();
    for (unsigned i=0;i<2;++i) for (auto s:{sq1,sq2}) {
        q.write(s+i*64+2,30+i,2); q.write(s+i*64+4,1,4); // Flush.
    }
    q.mmio(0x1008,2); q.mmio(0x1010,2);
    check(q.device.service_pending_io()==4,"expected four I/O commands");
    for (unsigned i=0;i<4;++i)
        check(q.read(cq1+i*16+10,2)==(i%2+1) && q.read(cq1+i*16+14,2)==1,
              "round robin should rearbitrate after each command");
    q.restart();check(q.command(10,1)==0,"arbitration survived CC.EN reset");
}
void coalescing() {
    Queues q; q.device.set_config(0x54,4,0xfee00000);q.device.set_config(0x5c,2,0x52);q.device.set_config(0x52,2,1);
    check(q.command(10,8)==0,"default aggregation");q.command(9,8,0x0201);
    check(q.command(10,8)==0x0201,"TIME/THR lost");q.command(9,8,1U<<16,data,2);
    q.command(10,9,0,data,2); // The admin CQ alone cannot configure even IV0.
    q.command(9,7,0x00010001);q.queue(1,0,cq1,sq1);
    q.command(9,9,0x10000);check(q.command(10,9,0)==0x10000,"IV0 CD not retained");
    q.command(10,9,2,data,2);q.command(9,9,1U<<17,data,2);
    q.command(9,9,0);check(q.command(10,9)==0,"IV0 disable did not clear");
    q.device.enable_cooperative_io();q.irqs.clear();
    q.write(sq1+2,30,2);q.write(sq1+4,1,4);
    q.mmio(0x1008,1);
    check(q.irqs.empty() && q.read(cq1+14,2)==0,"I/O ran before the DMA slice");
    check(q.device.service_pending_io()==1 && q.irqs==std::vector<unsigned>{0x52} &&
          q.read(cq1+12,2)==30 && q.read(cq1+14,2)==1,"a single CQE must wake without further submissions");
    q.mmio(0x100c,1);q.irqs.clear();q.mmio(0x0c,1);
    q.write(sq1+64,0xff,1);q.write(sq1+66,31,2);q.write(sq1+68,1,4);
    q.mmio(0x1008,2);check(q.device.service_pending_io()==1 && q.irqs.empty() &&
         q.read(cq1+16+14,2)==3,"masked MSI or I/O error CQE");
    q.mmio(0x10,1);check(q.irqs==std::vector<unsigned>{0x52},"MSI unmask lost or doubled completion");
    q.device.set_config(QssdNvmeMsix::capability+2,2,0x8000);
    for (unsigned i=0;i<2;++i) {
        auto offset=QssdNvmeMsix::table_offset+i*16;
        q.mmio(offset,0xfee00000);q.mmio(offset+8,0x60+i);q.mmio(offset+12,0);
    }
    q.queue(2,1,cq2,sq2);
    q.command(9,9,0x10001);check(q.command(10,9,1)==0x10001 && q.command(10,9)==0,"CD leaked to IV0");
    q.irqs.clear();q.mmio(QssdNvmeMsix::table_offset+16+12,1);
    q.write(sq2+2,32,2);q.write(sq2+4,1,4);q.mmio(0x1010,1);
    check(q.device.service_pending_io()==1 && q.irqs.empty() && q.read(cq2+14,2)==1 &&
          (q.device.msix_evidence().pending&2),"masked MSI-X lost its PBA");
    q.mmio(QssdNvmeMsix::table_offset+16+12,0);
    check(q.irqs==std::vector<unsigned>{0x61} && !(q.device.msix_evidence().pending&2),"MSI-X unmask");
    q.restart();check(q.command(10,8)==0,"coalescing survived reset");
    q.command(9,7,0x00010001);q.queue(2,1,cq2,sq2);
    check(q.command(10,9,1)==1,"vector CD survived reset");
}
void aer() {
    Queues q;
    check(q.command(10,0xb)==0,"default SMART event mask");
    q.command(9,0xb,2);check(q.command(10,0xb)==2,"AEC did not retain its mask");
    check(q.command(10,4)==0x157 && q.command(10,4,1U<<20)==0,"initial SMART settings");
    q.command(9,0xb,1U<<8,data,2);check(q.command(10,0xb)==2,"unsupported OAES changed SMART settings");
    q.command(10,4,1U<<16,data,2);q.command(10,4,15U<<16,data,2);
    unsigned rid=q.post(12);check(!q.available() && q.device.evidence().async_request_pending,"spurious AER");
    q.command(12,0,0,data,0x105);
    q.command(9,4,300);check(q.pop(rid)==0x020101,"wrong thermal event");
    q.command(2,2|(1U<<15));check((q.ram[data]&2) && q.read(data+1,2)==300,"SMART/RAE");
    rid=q.post(12);check(!q.available(),"duplicate SMART event");
    q.command(9,4,301);q.command(9,4,299);check(!q.available(),"RAE=1 unmasked SMART");
    q.command(2,2,0,0,4);q.command(9,4,301);q.command(9,4,299);
    check(!q.available(),"failed log DMA unmasked event");
    q.command(2,2);
    q.command(9,4,301);q.command(9,4,0xf0000U|300);
    check(q.pop(rid)==0x020101,"new crossing after successful log clear");
    q.command(2,2);q.command(9,4,301);q.command(9,0xb,0);
    q.command(9,4,(1U<<20)|300);
    q.command(2,2);check(q.ram[data]&2,"under threshold must test equality");
    rid=q.post(12);check(!q.available(),"disabled warning produced an AER");
    q.command(9,0xb,2);check(q.pop(rid)==0x020101,"enable existing warning");
    q.command(2,2);q.command(9,4,1U<<20);q.command(9,4,299);
    q.command(2,2);rid=q.post(12);check(!q.available(),"reading SMART before AER must clear the pending event");
    check(q.command(8,rid<<16)==0 && q.pop(rid,7)==0,"abort pending AER");
    q.restart();check(q.command(10,0xb)==0 && q.command(10,4)==0x157 && !q.device.evidence().async_request_pending,
                      "reset did not clear thermal state and AER");
    // A full admin CQ must publish the event once after the host frees a slot.
    q.command(9,0xb,2);
    rid=q.post(12);
    std::vector<unsigned> pending;
    for (unsigned i=0;i<admin_depth-2;++i) pending.push_back(q.post(10,0xb));
    const auto cause=q.post(9,4,300);
    check(q.device.evidence().async_request_pending,"full CQ discarded the outstanding AER");
    for (auto id:pending) check(q.pop(id)==2,"damaged admin entry under backpressure");
    q.pop(cause);
    check(q.pop(rid)==0x020101 && !q.available(),"deferred thermal completion was lost or duplicated");
    rid=q.post(12);check(q.device.evidence().async_request_pending,"reset setup");
    q.device.reset();q.restart();
    check(!q.device.evidence().async_request_pending && !q.available() && q.command(10,0xb)==0,
          "power reset leaked an AER into the new admin queue");
}
}
int main() {
    unsigned failures=0;
    for (const auto& [name,test]:std::array<std::pair<const char*,void(*)()>,3>{{
            {"arbitration",arbitration},{"coalescing",coalescing},{"aer",aer}}}) {
        try {test();std::cout<<"PASS "<<name<<"\n";}
        catch(const std::exception& ex){++failures;std::cerr<<"FAIL "<<name<<" "<<ex.what()<<"\n";}
    }
    return failures?1:0;
}
