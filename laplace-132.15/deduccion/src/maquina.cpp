// Reuse the same x86 register driver as the eight-byte test. Do not call
// GPU transfer or disk payload methods from the host to produce guest data.
#define main earlier_mmio_test
#include "../../conjunta/src/mmio.cpp"
#undef main
#include <array>
#include <sstream>
namespace {
constexpr U origin=source_base+0x1ff000, back=0x00800000, recovered=0x00c00000;
constexpr U vram=108ULL<<30;
void mov64(Bytes& p,unsigned reg,U value) {
    p.insert(p.end(),{0x48,std::uint8_t(0xb8+reg)});
    emit32(p,std::uint32_t(value));emit32(p,std::uint32_t(value>>32));
}
U produce(guest::Pc& pc,const Bytes& motif,unsigned size) {
    // Tiny immediate seed, then overlapping forward REP MOVSQ. Each word
    // just written becomes the source of a later guest word.
    Bytes p{0xfc}; // CLD
    mov64(p,7,origin);
    for(unsigned i=0;i<motif.size();i+=8){
        p.insert(p.end(),{0x48,0xb8}); // MOV RAX,imm64
        p.insert(p.end(),motif.begin()+i,motif.begin()+i+8);
        p.insert(p.end(),{0x48,0xab}); // STOSQ
    }
    mov64(p,6,origin); // RSI
    p.push_back(0xb9);emit32(p,(size-motif.size())/8); // ECX
    p.insert(p.end(),{0xf3,0x48,0xa5,0xf4}); // REP MOVSQ; HLT
    auto& c=pc.cpu;
    c.memory.write_block(code,p.data(),p.size());
    c.eflags=2;c.eip=code;c.halted=false;
    for(unsigned turn=0;turn<16 && !c.halted && !c.fault;++turn)pc.run(8192);
    need(c.halted&&!c.fault&&c.eip==code+p.size()&&!c.regs[guest::Cpu::ECX]&&
         c.regs[guest::Cpu::EDI]==origin+size&&c.regs[guest::Cpu::ESI]==origin+size-motif.size(),
         "guest REP MOVSQ");
    return size-motif.size();
}
void change_byte(guest::Pc& pc,U addr,std::uint8_t value) {
    Bytes p;mov64(p,7,addr); // MOV RDI,addr
    p.insert(p.end(),{0xc6,0x07,value}); // MOV byte ptr [RDI],imm8
    run_program(pc,std::move(p));
}
void base(Bytes& p,unsigned addr){p.push_back(0xbb);emit32(p,addr);}
void write_pair(Bytes& p,unsigned offset,U value){
    write_reg(p,offset,std::uint32_t(value));
    write_reg(p,offset+4,std::uint32_t(value>>32));
}
// The fixture enables PCI and installs queue locations. Guest MOVs write
// every command descriptor, PRP/PRDT entry and submission/acknowledgment.
void nvme_io(guest::Pc& pc,unsigned seq,bool write,U data,U disk,unsigned pages) {
    constexpr unsigned sq=0x4000,cq=0x3000,prps=0x10000;
    const unsigned slot=seq%16,head=(slot+1)%16,entry=cq+slot*16;
    Bytes p;
    if(pages>2) {
        base(p,prps);
        for(unsigned i=1;i<pages;i++)write_pair(p,(i-1)*8,data+i*page);
    }
    base(p,sq+slot*64);
    write_reg(p,0,(write?1:2)|((seq+1)<<16));write_reg(p,4,1);
    for(unsigned i=8;i<24;i+=4)write_reg(p,i,0);
    write_pair(p,24,data);
    write_pair(p,32,pages==1?0:(pages==2?data+page:prps));
    write_pair(p,40,disk/512);
    write_reg(p,48,pages*8-1);
    for(unsigned i=52;i<64;i+=4)write_reg(p,i,0);
    base(p,QssdNvme::initial_bar);write_reg(p,0x1008,head);
    run_program(pc,std::move(p));
    auto& c=pc.cpu;
    need(c.read16(entry+14)==(1^((seq/16)&1)) && c.read16(entry+12)==seq+1 &&
         c.read16(entry+10)==1 && c.read16(entry+8)==head,"NVMe guest completion");
    Bytes ack;base(ack,QssdNvme::initial_bar);write_reg(ack,0x100c,head);
    run_program(pc,std::move(ack));
}
void ahci_io(guest::Pc& pc,bool write,U data,U disk,unsigned pages) {
    constexpr unsigned list=0x20000,table=0x22000,port=QssdAhci::initial_bar+0x100;
    const U lba=disk/512;
    Bytes p;base(p,list);
    write_reg(p,0,5|(write?64:0)|(1u<<16));write_reg(p,4,0);write_pair(p,8,table);
    for(unsigned i=16;i<32;i+=4)write_reg(p,i,0);
    base(p,table);
    write_reg(p,0,write?0x00358027:0x00258027);
    write_reg(p,4,0x40000000U|std::uint32_t(lba&0xffffff));
    write_reg(p,8,lba>>24);write_reg(p,12,pages*8);
    for(unsigned i=16;i<128;i+=4)write_reg(p,i,0);
    write_pair(p,128,data);write_reg(p,136,0);
    write_reg(p,140,0x80000000U|(pages*page-1));
    base(p,port);write_reg(p,0x38,1);
    p.insert(p.end(),{0x8b,0x83});emit32(p,0x38); // MOV EAX,PxCI
    p.insert(p.end(),{0x8b,0x8b});emit32(p,0x20); // MOV ECX,PxTFD
    write_reg(p,0x10,UINT32_MAX);
    run_program(pc,std::move(p));
    auto& c=pc.cpu;
    need(c.regs[guest::Cpu::EAX]==0 && c.regs[guest::Cpu::ECX]==0x50 &&
         c.read32(list+4)==pages*page,"AHCI guest completion");
}
struct Snapshot { U address; Bytes expected; };
#ifndef DEDUCCION_FIXTURE
void suite(Bus bus,bool field_writes) {
    const bool nv=bus==Bus::Nvme;
    TempDirectory tmp;
    const auto file=tmp.path/"maquina.rqvd";
    QssdDisk::create_bytes(file,capacity);
    std::vector<Snapshot> saved;
    U retired=0,rep_bytes=0,verified=0,expected_upload=0,expected_disk=0,expected_back=0;
    unsigned commands=0,pinned=0,storage=0,ticket=0,seq=0,mutations=0,relay=0,shared=0,nonresident=0;
    reverse_windows::LaplaceDma::Stats final{};
    {
        QssdDisk volume(file,QssdDisk::Access::ReadWrite,{},disk_seed);
        guest::Pc pc(ram_capacity,32ULL<<20);
        auto& mem=pc.cpu.memory;
        mem.configure_seeded_field(0,1ULL<<20,field_writes); guest::boot(pc);
        mem.enable_code_page_versions(true);
        Board board(pc,&volume,{},0,tmp.path/"video.rqvd",nullptr,{},false,{},Board::CpuClock::Standard,
                    nullptr,{},false,nv?Board::QssdBus::Nvme:Board::QssdBus::Ahci);
        board.set_law_composer(true,true);
        board.set_laplace_cycle_mode(guest::Cpu::LaplaceCycleMode::Act);
        board.enable_laplace_circuit(true);
        need(pc.cpu.laplace_connected() && board.attached_gpu(),"GPU link missing");
        run_program(pc,{0xfa,0x66,0xba,0xf8,0x0c,0xb8,0x04,0x18,0x00,0x80,0xef,
                        0x66,0xba,0xfc,0x0c,0xb8,0x06,0,0,0,0xef});
        need(pc.cpu.read32(bar+RWGPU_REG_ABI)==RWGPU_ABI,"GPU PCI configuration");
        auto* a=const_cast<QssdAhci*>(board.attached_qssd_ahci());
        auto* v=const_cast<QssdNvme*>(board.attached_qssd_nvme());
        need(nv?bool(v):bool(a),"missing disk controller");
        Dma io(volume,bus,true,{},&mem,a,v);
        const auto original=pc.cpu.mmio_write32_hook;
        const U disk_door=nv?QssdNvme::initial_bar+0x1008:QssdAhci::initial_bar+0x138;
        pc.cpu.mmio_write32_hook=[&](U addr,std::uint32_t word){
            if(addr==bar+RWGPU_REG_DOORBELL){++commands;pinned+=mem.has_pinned_writes();}
            if(addr==disk_door){++storage;pinned+=mem.has_pinned_writes();}
            return original(addr,word);
        };
        const auto start=pc.cpu.instructions;
        for(unsigned pages:{1u,2u,3u,7u,16u})for(unsigned period:{16u,32u})
            for(unsigned mode=0;mode<5;++mode) {
                // 0 and 1 reverse the order of consumers. 2 and 3 inject
                // a real byte store between them. 4 relays the GPU return.
                if((mode==2||mode==3) && pages<3)continue;
                const unsigned n=pages*page;
                const auto slot=saved.size();
                const U disk=disk_base+slot*(16*page);
                const auto label=std::string(name(bus))+(field_writes?" field":" dense")+" case "+std::to_string(slot)+" ";
                Bytes motif(period);
                for(unsigned i=0;i<period;i++)
                    motif[i]=std::uint8_t(i<8?0x51+i:0x83+i*7+period+pages*11);
                Bytes gpu_value(n),disk_value(n);
                for(unsigned i=0;i<n;i++)gpu_value[i]=disk_value[i]=motif[i%period];
                const auto before=board.laplace_dma_stats();
                rep_bytes+=produce(pc,motif,n);
                // Classify the first page without asking for a decoded copy.
                nonresident+=!mem.resident_read_view(origin,page,false).bytes;
                auto store=[&](bool write,U data){
                    if(nv)nvme_io(pc,seq,write,data,disk,pages);
                    else ahci_io(pc,write,data,disk,pages);
                    ++seq;
                };
                const bool video_first=(mode%2)==0;
                auto command=[&](bool video){
                    if(video)issue(pc,RWGPU_UPLOAD,origin,vram,n,++ticket);
                    else store(true,origin);
                };
                command(video_first);
                if(mode==2||mode==3){
                    const unsigned pos=(pages/2)*page+2093;
                    auto& later=video_first?disk_value:gpu_value;
                    later[pos]^=0x69;
                    change_byte(pc,origin+pos,later[pos]);
                    ++mutations;
                }
                if(mode!=4)command(!video_first);
                // Overwrite source before either readback. The expected
                // values below derive solely from the independent motif.
                guest::fill(pc,origin,pages,0xe7);
                guest::fill(pc,back,pages,0xb4);
                const auto stamp=mem.watch_code_page(back);
                issue(pc,RWGPU_DOWNLOAD,vram,back,n,++ticket);
                need(stamp && mem.code_page_version(back)!=stamp,label+"QRAM invalidation");
                need(bytes(mem,back,n)==gpu_value,label+"VRAM changed");
                if(mode==4) {
                    store(true,back);
                    guest::fill(pc,back,pages,0x91);
                    ++relay;
                }
                guest::fill(pc,recovered,pages,0x8c);
                store(false,recovered);
                need(bytes(mem,recovered,n)==disk_value,label+"disk changed");
                const auto after=board.laplace_dma_stats();
                const U gpu_operand=mode==3?0:n, disk_operand=mode==2?0:n;
                need(after.gpu_bytes-before.gpu_bytes==gpu_operand,label+"GPU eligibility");
                need(after.disk_bytes-before.disk_bytes==disk_operand,label+"disk eligibility");
                need(after.pinned_bytes-before.pinned_bytes==gpu_operand,label+"pinned return");
                if(mode!=2 && mode!=3){
                    need(after.shared>before.shared && after.dense_reused>before.dense_reused,
                         label+"two devices did not reuse the dense operand");
                    ++shared;
                } else need(after.rule_fallbacks>before.rule_fallbacks,label+"missing fallback");
                expected_upload+=gpu_operand;expected_disk+=disk_operand;expected_back+=gpu_operand;
                verified+=2*n;
                saved.push_back({disk,std::move(disk_value)});
            }
        pc.cpu.mmio_write32_hook=original;
        retired=pc.cpu.instructions-start;
        final=board.laplace_dma_stats();
        need(storage==seq && commands==ticket && pinned==storage+commands,"missing pinned submission");
        need(final.dense_learned>=10 && final.dense_trials>0 &&
             final.gpu_bytes==expected_upload && final.disk_bytes==expected_disk &&
             final.returned_bytes==expected_back,"rule counters");
    }
    QssdDisk reopened(file,QssdDisk::Access::ReadOnly);
    for(const auto& s:saved){
        read_exact(reopened,s.address,s.expected,"QSSD cold replay");
        verified+=s.expected.size();
    }
    std::cout<<"MAQUINA_PASS bus="<<name(bus)<<" field_writes="<<field_writes<<" first_without_dense_view="<<nonresident<<" cases="<<saved.size()<<" guest_steps="<<retired
        <<" reps_payload_bytes="<<rep_bytes<<" gpu_commands="<<commands<<" disk_commands="<<storage
        <<" pinned="<<pinned<<" periods=16,32 mutations="<<mutations<<" relays="<<relay
        <<" shared_cases="<<shared<<" dense_trials="<<final.dense_trials<<" dense_learned="<<final.dense_learned
        <<" dense_reused="<<final.dense_reused<<" gpu_rule_bytes="<<final.gpu_bytes
        <<" disk_rule_bytes="<<final.disk_bytes<<" returned_rule_bytes="<<final.returned_bytes
        <<" replayed="<<saved.size()<<" checked_bytes="<<verified<<" mismatches=0\n";
}
#endif
}
#ifndef DEDUCCION_FIXTURE
int main() try {
    for(bool field:{true,false}) {suite(Bus::Nvme,field);suite(Bus::Ahci,field);} return 0;
} catch(const std::exception& e){std::cerr<<"MAQUINA_FAIL "<<e.what()<<"\n";return 1;}
#endif
