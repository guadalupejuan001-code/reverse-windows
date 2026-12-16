#define DEDUCCION_FIXTURE
#include "maquina.cpp"
#include <random>
#include <ctime>
static U now_ns() {
    timespec t{};need(!clock_gettime(CLOCK_PROCESS_CPUTIME_ID,&t),"clock");
    return U(t.tv_sec)*1000000000+t.tv_nsec;
}
int main(int argc,char** argv) try {
    const U seed=argc>1?std::stoull(argv[1]):44182;
    U ns=0,cpu_ns=0,halt_ticks=0,clock=0,board_ticks=0,tsc=0,sig=14695981039346656037ULL,retired=0;
    constexpr bool nv=true,field_writes=true;
    constexpr Bus bus=Bus::Nvme;
    std::mt19937_64 rng(seed);
    unsigned seq=0,ticket=0,changes=0;
    U steps=0,cycles=0,learned=0,reused=0,total=0;
    TempDirectory tmp;
    const auto file=tmp.path/"cadena.rqvd";
    QssdDisk::create_bytes(file,capacity);
    std::vector<Snapshot> saved;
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
        auto& c=pc.cpu;
        c.use_windows_x64_profile();
        pc.enable_boot_acceleration();c.enable_page_translation_cache();
        constexpr U head=0xb000;
        unsigned prev=99;
        for(unsigned k=0;k<36;++k) {
            const unsigned op=(k/3)%3, rounds=2048+rng()%1124;
            const unsigned pages=1+k%6,n=pages*page;
            const U disk=disk_base+k*8*page;
            U r=rng(), b=rng(), x=rng()|1;
            if(k && op!=prev)++changes;
            prev=op;
            // New code at exactly the same loop head every third input.
            Bytes p;
            if(op==2)p={0x48,0x01,0xd0,0x48,0x83,0xe0,0x0f};
            else p={0x48,std::uint8_t(op?0x09:0x21),0xd8,0x48,0x31,0xd0,0x48,0x09,0xc3};
            p.insert(p.end(),{0x83,0xe9,1,0x75});
            p.push_back(std::uint8_t(0-(p.size()+1)));
            p.push_back(0xfc);mov64(p,7,origin);
            p.insert(p.end(),{0x48,0xab,0x48,0x89,0xd0,0x48,0xab});
            mov64(p,6,origin);p.push_back(0xb9);emit32(p,(n-16)/8);
            p.insert(p.end(),{0xf3,0x48,0xa5,0xf4});
            mem.write_block(head,p.data(),p.size());
            c.regs[0]=r;c.regs[1]=rounds;c.regs[2]=x;c.regs[3]=b;
            c.eip=head;c.eflags=2;c.halted=false;
            const auto old=c.evolution_stats();
            const auto before=board.laplace_dma_stats();
            const auto start=c.instructions;
            auto from=now_ns();
            // Separate the cost of the job from any ticks after HLT.
            const auto budget=rounds*(op==2?4:5)+8+(n-16)/8;
            pc.run(argc>2?64000:budget);
            cpu_ns+=now_ns()-from;
            need(c.halted&&!c.fault&&c.eip==head+p.size(),"x86 program");
            need(c.instructions-start==budget,"retired x86 instructions");
#ifndef PREVIOUS
            const auto now=c.evolution_stats();
            need(now.deduced_steps>old.deduced_steps,"no deduction op "+std::to_string(op));
            need((op==2)==(now.deduced_cycles>old.deduced_cycles),"wrong or stale law");
            steps+=now.deduced_steps-old.deduced_steps;
            cycles+=now.deduced_cycles-old.deduced_cycles;
#endif
            // Independent reference never writes guest data.
            for(unsigned i=0;i<rounds;++i) {
                if(op==2)r=(r+x)&15;
                else {r=(op?(r|b):(r&b))^x;b|=r;}
            }
            Bytes expected(n);
            for(unsigned j=0;j<n;++j)expected[j]=std::uint8_t(((j&8)?x:r)>>(8*(j%8)));
            from=now_ns();
            issue(pc,RWGPU_UPLOAD,origin,vram,n,++ticket);
            guest::fill(pc,origin,pages,0x94);
            guest::fill(pc,back,pages,0x5c);
            issue(pc,RWGPU_DOWNLOAD,vram,back,n,++ticket);
            nvme_io(pc,seq++,true,back,disk,pages);
            guest::fill(pc,back,pages,0xde);
            nvme_io(pc,seq++,false,recovered,disk,pages);
            ns+=now_ns()-from;
            retired+=c.instructions-start;
            const auto got=bytes(mem,recovered,n);
            for(auto byte:got)sig=(sig^byte)*1099511628211ULL;
            need(got==expected,"unexpected chain output");
#ifndef PREVIOUS
            auto after=board.laplace_dma_stats();
            need(after.gpu_bytes-before.gpu_bytes==n&&after.disk_bytes-before.disk_bytes==n&&
                 after.dense_learned>before.dense_learned&&after.dense_reused>before.dense_reused&&
                 after.shared>before.shared,"unshared pattern");
            learned+=after.dense_learned-before.dense_learned;
            reused+=after.dense_reused-before.dense_reused;
#endif
            saved.push_back({disk,expected});total+=n;
        }
        clock=c.clock_cycles();
        board_ticks=board.evidence().ticks;
        tsc=c.sampled_tsc();
#ifndef PREVIOUS
        halt_ticks=board.projected_idle_ticks();
        if(argc>2)need(halt_ticks>1000000,"idle counters");
#endif
    }
    QssdDisk reopened(file,QssdDisk::Access::ReadOnly);
    for(const auto& s:saved)read_exact(reopened,s.address,s.expected,"cold replay");
    std::cout<<"CADENA_PASS cases="<<saved.size()<<" rewrites="<<changes<<" cpu_deduced="<<steps
             <<" cycles="<<cycles<<" learned="<<learned<<" reused="<<reused
             <<" gpu_commands="<<ticket<<" nvme_commands="<<seq<<" reopened_bytes="<<total<<" seed="<<seed
             <<" steps="<<retired<<" cpu_ns="<<cpu_ns<<" io_ns="<<ns<<" total_ns="<<cpu_ns+ns
             <<" clock="<<clock<<" ticks="<<board_ticks<<" tsc="<<tsc<<" idle="<<halt_ticks<<" signature="<<sig<<" mismatches=0\n";
    return 0;
} catch(const std::exception& e){std::cerr<<"CADENA_FAIL "<<e.what()<<"\n";return 1;}
