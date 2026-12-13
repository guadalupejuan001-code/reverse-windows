// Exercise two PCI devices against seeded QRAM at 48 GiB using only local
// virtual traffic. No guest image, host sockets, microphone or speaker needed.
#include "x86_cpu.hpp"
#include "virtio_net.hpp"
#include "virtio_sound.hpp"
#include <iostream>
using namespace reverse_windows;
using Byte=std::uint8_t;
using U64=std::uint64_t;
constexpr U64 base=48ULL<<30;
void check(bool ok,const char* why){if(!ok)throw std::runtime_error(why);}
int main() try {
    cosmic_pc::MemoryFabric ram(64ULL<<30,32ULL<<20);
    ram.configure_seeded_field(0,1ULL<<20,true);
    cosmic_pc::Cpu cpu(ram);
    cpu.a20_enabled=true;
    auto read=[&](U64 a,Byte *b,size_t n){return a>=base && a+n<=base+0x40000 && cpu.try_read_ram_block(a,b,n);};
    auto write=[&](U64 a,const Byte *b,size_t n){return a>=base && a+n<=base+0x40000 && cpu.try_write_ram_block(a,b,n);};
    auto put=[&](U64 a,U64 v,unsigned n){
        Byte b[8]={};for(unsigned i=0;i<n;i++) b[i]=Byte(v>>(8*i));
        check(write(a,b,n),"write");
    };
    auto get=[&](U64 a,unsigned n){
        Byte b[8]={};check(read(a,b,n),"read");U64 v=0;
        for(unsigned i=0;i<n;i++)v|=U64(b[i])<<(8*i);
        return v;
    };
    unsigned hits[4]={};
    auto irq=[&](U64 a,unsigned v){
        check(a==0xfee00000 && v>=80 && v<84,"MSI-X vector");
        hits[v-80]++;return true;
    };
    auto start=[&](auto& dev,U64 id){
        check(dev.config(0,4)==id,"PCI ID");
        dev.set_config(4,2,6);
        dev.set_config(0x42,2,0x8000);
        check(dev.owns(dev.initial_bar),"BAR");
        auto mm=[&](unsigned p,unsigned n,U64 data){dev.write_mmio(dev.initial_bar+p,n,data);};
        mm(0x14,1,1);mm(0x14,1,3);
        mm(8,4,1);mm(12,4,1);
        mm(0x14,1,11);
        check(dev.read_mmio(dev.initial_bar+0x14,1)==11,"VIRTIO_F_VERSION_1");
        for(unsigned i=0;i<dev.queues;i++){
            auto ring=base+i*0x4000;
            for(unsigned j=0;j<0x3000;j+=4096){
                std::array<Byte,4096> zeros{};
                check(write(ring+j,zeros.data(),zeros.size()),"ring clear");
            }
            unsigned t=dev.msix_table+i*16;
            mm(t,4,0xfee00000);mm(t+4,4,0);mm(t+8,4,80+i);mm(t+12,4,0);
            mm(0x16,2,i);mm(0x18,2,8);mm(0x1a,2,i);
            mm(0x20,8,ring);mm(0x28,8,ring+0x1000);mm(0x30,8,ring+0x2000);
            mm(0x1c,2,1);
        }
        mm(0x14,1,15);
    };
    auto desc=[&](unsigned q,unsigned i,U64 addr,unsigned n,unsigned flags){
        auto a=base+q*0x4000+i*16;
        put(a,addr,8);put(a+8,n,4);put(a+12,flags,2);put(a+14,i+1,2);
    };
    auto submit=[&](auto& dev,unsigned q,unsigned n){
        auto a=base+q*0x4000;
        put(a+0x1004+2*((n-1)%8),0,2);put(a+0x1002,n,2);
        dev.write_mmio(dev.initial_bar+dev.notify+4*q,2,q);
    };
    auto used=[&](unsigned q){return get(base+q*0x4000+0x2002,2);};
    VirtioNet nic(read,write,irq,std::make_unique<UserNet>());
    start(nic,0x10411af4);
    const U64 tx=base+0x16ff6,rx=base+0x1affd;
    std::array<Byte,54> query{};
    Byte* f=query.data()+12;
    std::fill_n(f,6,0xff);
    const auto& mac=UserNet::kGuestMac;
    std::copy(mac.begin(),mac.end(),f+6);
    std::copy(mac.begin(),mac.end(),f+22);
    f[12]=8;f[13]=6;f[15]=1;f[16]=8;f[18]=6;f[19]=4;f[21]=1;
    f[28]=10;f[30]=2;f[31]=15;f[38]=10;f[40]=2;f[41]=2;
    check(write(tx,query.data(),query.size()),"TX frame");
    desc(0,0,rx,256,2);desc(1,0,tx,54,0);
    submit(nic,0,1);submit(nic,1,1);
    check(used(0)==1 && used(1)==1 && hits[0]==1 && hits[1]==1,"TX RX MSI-X");
    Byte reply[54]={};
    check(read(rx,reply,54)&&reply[33]==2&&std::equal(mac.begin(),mac.end(),reply+12)
        &&std::equal(UserNet::kGatewayMac.begin(),UserNet::kGatewayMac.end(),reply+34),"ARP response");
    check(!nic.evidence().bad_descriptors && nic.net().evidence().arp==1,"net counters");
    std::cout<<"PRIME_PC_VIRTIO_NET_PASS dma_gib=48 local_arp=1 tx=1 rx=1 msix=2\n";
    std::fill_n(hits,4,0);
    auto ring=std::make_shared<AudioRing>();
    VirtioSound audio(read,write,irq,ring);
    start(audio,0x10591af4);
    unsigned request=0;
    auto ctl=[&](unsigned command){
        put(tx,command,8);put(tx+8,2048,4);put(tx+12,512,4);put(tx+16,0,4);
        put(tx+20,2|(5U<<8)|(7U<<16),4);put(rx,0,4);
        desc(0,0,tx,24,1);desc(0,1,rx,4,2);submit(audio,0,++request);
        check(used(0)==request && get(rx,4)==0x8000 && hits[0]==request,"PCM command");
    };
    ctl(0x101);ctl(0x102);ctl(0x104);
    auto fmt=ring->format();check(fmt.bits==16 && fmt.rate==48000 && fmt.channels==2,"S16LE");
    put(tx,0,4);
    std::array<Byte,512> src{},dst{};
    for(unsigned seq=1;seq<=64;seq++){
        for(unsigned i=0;i<src.size();i++)src[i]=Byte(seq*13+23*i);
        check(write(tx+4,src.data(),src.size()),"PCM write");
        put(rx,0,8);desc(2,0,tx,516,1);desc(2,1,rx,8,2);
        submit(audio,2,seq);
        check(used(2)==seq && hits[2]==seq && get(rx,4)==0x8000,"PCM delivery");
        check(ring->take(dst.data(),dst.size())==dst.size() && dst==src,"PCM byte mismatch");
    }
    ctl(0x105);ctl(0x103);
    check(!ring->queued() && ring->taken()==32768 && audio.evidence().periods==64,"PCM counts");
    check(!ram.metrics().spilled_pages && !ram.has_page_backing(),"RAM spill");
    std::cout<<"PRIME_PC_VIRTIO_SOUND_PASS dma_gib=48 stereo=1 s16=1 hz=48000 bytes=32768 periods=64 msix=69 spill=0\n";
    return 0;
} catch(std::exception const& e){std::cerr<<"TEST_FAIL "<<e.what()<<'\n';return 1;}
