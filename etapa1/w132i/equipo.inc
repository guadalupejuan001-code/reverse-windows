struct Lane {
    std::array<std::uint64_t,16> regs{};
    std::uint64_t ip=0, flags=0, steps=0, sum=0, saved=0;
    bool operator==(const Lane& b)const {
        return regs==b.regs && ip==b.ip && flags==b.flags && steps==b.steps && sum==b.sum && saved==b.saved;
    }
};
using Result=std::array<Lane,kProcessors>;
struct Totals {
    std::uint64_t cases=0,calls=0,participants=0,bytes=0,fence_bytes=0,extra=0,bursts=0,workers=0;
    std::uint64_t worker_bursts=0,worker_extra=0;
    unsigned largest=0;
} totals;
std::uint32_t initial=0;
unsigned current_mode=0;
Result exercise(unsigned mode) {
    current_mode=mode;
    unsigned rng=initial;
    auto next=[&](){rng=1664525u*rng+1013904223u;return rng>>8;};
    const auto active=2+next()%6;
    const unsigned quanta[]={32,64,352,512,1024,4096};
    const unsigned caps[]={2,3,8,16,32,64};
    const unsigned quantum=quanta[next()%6],cap=caps[next()%6];
    auto schedule=mode?Schedule::Region:Schedule::Reference;
    const bool threaded=mode!=0;
/*STARTUP*/
    for(unsigned off=0;off<kProcessors*128;off+=8)cpu.write64(kData+off,0);
    cpu.write32(kData+0x48,active);
    std::array<unsigned,16> bases{},sizes{};
    constexpr unsigned border=256;
    std::vector<std::vector<std::uint8_t>> initial_ram(16);
    std::uint64_t expected_loop_steps=0;
    for(unsigned id=1;id<=active;++id){
        unsigned n=1+next()%3;
        const unsigned units[]={1,31,32,33,127,255,511,1023,2047,2048,2049,4097};
        const unsigned len=128*units[next()%12];
        auto addr=kBase+(id-1)*3*kMiB+2*kMiB-(next()%3)*kPage+(next()%4)*128;
        const unsigned state=kData+128*id;
        cpu.write64(state,n);
        cpu.write64(state+8,len);
        cpu.write64(state+16,addr);
        bases[id]=addr;sizes[id]=n*len;
        expected_loop_steps+=std::uint64_t(sizes[id]/128)*11;
        auto& bytes=initial_ram[id];
        bytes.resize(sizes[id]+2*border);
        for(auto& b:bytes)b=std::uint8_t(next()|1);
        cpu.memory.write_block(addr-border,bytes.data(),bytes.size());
    }
/*SIPI*/
    const auto start=Clock::now();
    auto finished=[&]{
        unsigned h=0;
        board.inspect_started_processors_with_id([&](const Cpu& worker,unsigned){h+=worker.halted;return false;});
        return h==kProcessors;
    };
    unsigned turns=0;
    while(!cpu.fault&&!board.faulted_cpu()&&!finished()){
        const auto now=Clock::now();
        require(now-start<std::chrono::seconds(25),"time limit");
        const unsigned limits[]={1,2,15,31,32,33,127,351,352,353,511,512,513,4095,4096,4097,22527,22528,22529,32768,65535,131072};
        const bool coordinator=mode==1||(mode==3 && (next()&1));
        const unsigned limit=turns%3==0 ? limits[next()%22] : 1+(next()%65536);
        const auto before=board.total_processor_steps();
        board.run(limit,now+std::chrono::milliseconds(6),coordinator);
        auto diff=board.total_processor_steps()-before;
        if(diff>limit) {
            std::cerr<<"turn="<<turns<<" coordinator="<<coordinator<<" granted="<<limit<<" retired="<<diff<<' ';
            throw std::runtime_error("budget");
        }
        ++turns;
    }
    require(!cpu.fault&&!board.faulted_cpu()&&cpu.read64(kData+0x50)==kProcessors,"SMP start/fault");
    Result res{};
    board.inspect_started_processors_with_id([&](const Cpu& c,unsigned id){
        auto& r=res[id];
        r.regs=c.regs;r.ip=c.eip;r.steps=board.processor_steps(id);
        c.materialize_ether_flags();r.flags=c.eflags;
        if(id>0&&id<=active){
            const auto record=kData+128*id;
            require(cpu.read32(record+0x18)==1,"missing completion");
            r.saved=cpu.read64(record+0x30);r.sum=cpu.read64(record+0x58);
            require(cpu.read64(record+0x20)==bases[id]+sizes[id]&&cpu.read64(record+0x28)==0,"cursor");
            auto& orig=initial_ram[id];
            std::vector<std::uint8_t> block(orig.size());
            cpu.memory.read_block(bases[id]-border,block.data(),block.size());
            for(unsigned i=0;i<block.size();++i)
                if(block[i]!=((i<border||i>=border+sizes[id])?orig[i]:0)){
                    std::cerr<<"cpu="<<id<<" offset="<<int(i)-int(border)<<' ';throw std::runtime_error("RAM");
                }
            totals.bytes+=sizes[id];totals.fence_bytes+=2*border;
        }
        return false;
    });
    const auto& z=board.zero_fill_stats();
    const auto& t=board.threaded_smp_stats();
#ifdef CHECK_SHARED_CREDIT
    require(!t.over_budget_dispatches && !t.over_budget_steps,"over budget inside a call");
    require(z.worker_bursts+z.coordinator_bursts==z.extended_bursts,"missing extension");
    require(z.worker_extra_steps+z.coordinator_extra_steps<=z.steps,"double charging");
    totals.worker_bursts+=z.worker_bursts;totals.worker_extra+=z.worker_extra_steps;
#endif
    require(!t.bus_backoff_rounds,"unexpected internal backoff");
    require(z.coordinator_bursts<=z.extended_bursts && z.coordinator_extra_steps<=z.steps,"extension count");
    require(z.largest_burst_pages<=cap && z.largest_region_pages<=cap,"oversized burst");
    require(z.steps==board.secondary_zero_steps() && z.steps<=expected_loop_steps,"fill count");
    totals.bursts+=z.coordinator_bursts;totals.extra+=z.coordinator_extra_steps;
    totals.largest=std::max(totals.largest,z.largest_region_pages);
    totals.workers+=t.multi_worker_guest_steps;totals.calls+=turns;totals.participants+=active;
    return res;
}
}
int main(int argc,char**argv){
    const unsigned first=argc>1?std::stoul(argv[1]):1328000;
    const unsigned count=argc>2?std::stoul(argv[2]):48;
    try {
        for(unsigned i=0;i<count;++i) {
            initial=first+i;
            auto oracle=exercise(0);
            for(unsigned mode=1;mode<=3;++mode){
                auto actual=exercise(mode);
                for(unsigned j=0;j<kProcessors;++j)if(!(actual[j]==oracle[j])){
                    std::cerr<<"cpu="<<j<<" ip="<<oracle[j].ip<<"/"<<actual[j].ip
                             <<" flags="<<oracle[j].flags<<"/"<<actual[j].flags
                             <<" steps="<<oracle[j].steps<<"/"<<actual[j].steps<<' ';
                    throw std::runtime_error("processor state mismatch");
                }
                ++totals.cases;
            }
        }
        if(count>=48)require(totals.bursts && totals.workers && totals.largest>1,"insufficient coverage");
#ifdef CHECK_SHARED_CREDIT
        if(count>=48)require(totals.worker_bursts&&totals.worker_extra,"worker credit unused");
#endif
        std::cout<<"SMP_FILL_PASS first_seed="<<first<<" seeds="<<count<<" comparisons="<<totals.cases
                 <<" vcpus=16 modes=3 runs="<<count*4<<" writer_runs="<<totals.participants
                 <<" dispatches="<<totals.calls<<" verified_zero_bytes="<<totals.bytes<<" verified_guard_bytes="<<totals.fence_bytes
                 <<" coordinator_bursts="<<totals.bursts<<" extra_steps="<<totals.extra<<" max_region="<<totals.largest
                 <<" worker_bursts="<<totals.worker_bursts<<" worker_extra_steps="<<totals.worker_extra
                 <<" multiworker_steps="<<totals.workers<<" mismatches=0\n";
    }catch(const std::exception& e){
        std::cerr<<"FAIL seed="<<initial<<" mode="<<current_mode<<" reason="<<e.what()<<'\n';return 1;
    }
}
