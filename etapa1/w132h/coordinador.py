"""Instrument the existing Prime zero-fill guest. Its payload and oracle stay unchanged."""
from pathlib import Path
import sys
p=Path(sys.argv[1])
s=(p/'tests/zero_fill_burst_test.cpp').read_text()
def replace(a,b):
 global s
 if s.count(a)!=1:raise ValueError(a)
 s=s.replace(a,b)
replace("    board.enable_active_clock();",'''    board.enable_active_clock();
    board.set_laplace_cycle_mode(Cpu::LaplaceCycleMode::Act);
    board.set_law_composer(true,true);
    board.enable_laplace_circuit(true);
#ifdef WITH_CREDIT
    board.enable_adaptive_bus(true,true);
#else
    board.enable_adaptive_bus(true);
#endif
    board.set_work_clock_turn_steps(512);''')
replace('    while (!cpu.fault && !board.faulted_cpu() && !finished()) {','''    std::uint32_t seed=1328001;
    unsigned turns=0;
    std::uint64_t observed=0;
    while (!cpu.fault && !board.faulted_cpu() && !finished()) {''')
replace('        board.run(UINT32_MAX, now + std::chrono::milliseconds(8));','''        seed=1664525U*seed+1013904223U;
        const unsigned limits[]={1,31,32,351,352,511,512,513,4096,8192,22528,32768,65536,131072};
        const auto limit=limits[(seed>>8)%14];
        const auto before=board.total_processor_steps();
        board.run(limit, now + std::chrono::milliseconds(8),true);
        const auto delta=board.total_processor_steps()-before;
        if(delta>limit)std::cerr<<"overrun seed="<<seed<<" budget="<<limit<<" actual="<<delta<<std::endl;
        require(delta<=limit,"coordinator overrun");
        ++turns;observed+=delta;''')
replace('    Outcome out;', '''    const auto& stats=board.zero_fill_stats();
    std::cout<<"GRANTS mode="<<name(schedule)<<" calls="<<turns<<" retired="<<observed
             <<" extended="<<stats.extended_bursts<<" seed=1328001";
#ifdef WITH_CREDIT
    std::cout<<" coordinator="<<stats.coordinator_bursts<<" excess="<<stats.coordinator_extra_steps;
    if(schedule==Schedule::Region)require(stats.coordinator_bursts>0 && stats.coordinator_extra_steps>0,"path not reached");
#endif
    std::cout<<std::endl;
    Outcome out;''')
s=s[:s.index('void compare(bool threaded, bool busy_peer)')]+"""
}
int main(){
 try {
   auto ref=run(Schedule::Reference,true,true);
   auto region=run(Schedule::Region,true,true);
   require(region==ref,"registers, flags or retirements differ");
   require(region.largest<=kBurstPages && region.largest_region<=kBurstPages,"page limit");
   std::cout<<"BUDGET_PASS pages="<<kPages<<" scalar_steps="<<ref.steps<<" region_steps="<<region.steps
            <<" covered="<<region.region_pages<<std::endl;
 } catch(const std::exception& e) {std::cerr<<e.what()<<std::endl;return 1;}
}
"""
Path(sys.argv[2]).write_text(s)
