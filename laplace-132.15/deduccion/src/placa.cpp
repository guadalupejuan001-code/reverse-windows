// Differential execution of synthetic, coupled Boolean x86 loops on the real C06 board.
// A separate word-level oracle checks the scalar interpreter before the board runs.
#define LAPLACE_BOARD_FIXTURE_ONLY
#include "laplace_lanes/board.cpp"
#include <set>
using namespace joint_test;

namespace {
struct Operation { B op, dst, src; };
using Registers=std::array<U,16>;
struct Loop {
    B code[64]{};
    std::vector<Operation> ops;
    unsigned len=0;
    bool wide;
    void byte(B b) {require(len<sizeof(code),"code size");code[len++]=b;}
    void operand(){if(wide)byte(0x48);}
    void emit(B op,B dst,B src){
        ops.push_back({op,dst,src});
        operand(); byte(op); byte(B(0xc0 | (src<<3) | dst));
    }
    unsigned body() const {return unsigned(ops.size())+2;}
    Loop(std::mt19937_64& g,bool w,bool three):wide(w){
        B a=Cpu::EAX,b=Cpu::EBX,d=Cpu::ESI;
        if(g()&1)std::swap(a,b);
        if(three && (g()&1))std::swap(d,a);
        auto nonlinear=[&](){return B((g()&1)?0x21:0x09);};
        // The first operation consumes *two changing inputs*. These cannot
        // be represented by the affine GF(2) projection used by the reference.
        emit(nonlinear(),a,b);
        if(three){
            emit(0x31,b,d);
            emit(nonlinear(),d,a);
        }
        emit(0x31,a,Cpu::EDX);
        emit((g()&1)?nonlinear():B(0x31),b,a);
        if(three)emit(0x31,d,Cpu::EDX);
        if(g()&1)emit(0x31,b,Cpu::EDX);
        if(g()&1)emit(nonlinear(),a,three?d:b);
        operand();byte(0x83);byte(0xe9);byte(1); // SUB [R/E]CX,1
        byte(0x75);byte(B(0u-(len+1)));byte(0xf4); // JNZ head, HLT
    }
    Registers oracle(Registers x) const {
        const U mask=wide?~U(0):U(0xffffffff);
        for(U n=x[Cpu::ECX]&mask;n;--n){
            for(auto o:ops) {
                const U a=x[o.dst],b=x[o.src];
                x[o.dst]=(o.op==0x21?(a&b):o.op==0x09?(a|b):(a^b))&mask;
            }
        }
        x[Cpu::ECX]=0;
        return x;
    }
};
bool same(const Record& a,const Record& b) {
    return a.regs==b.regs && a.flags==b.flags && a.rip==b.rip &&
           a.steps==b.steps && a.halted==b.halted;
}
}

int main(int argc,char**argv) {
    unsigned i=0;
    try {
        const unsigned seed=argc>1?std::stoul(argv[1]):336619;
        const unsigned n=argc>2?std::stoul(argv[2]):96;
        require(n>=12 && n<=4096,"sample count 12..4096");
        std::mt19937_64 g(seed);
        Fixture f(4);
        U states=0,steps=0,waves=0,joint=0,learned=0,guards=0,uniform=0,changed=0,full_mask=0;
        std::array<U,4> covered{},types{};
        std::set<std::vector<B>> programs;
        for(;i<n;++i){
            const unsigned kind=i%4;
            const bool wide=kind&1,three=kind&2,different=(i/4)%3==2;
            Loop loop(g,wide,three);
            programs.emplace(loop.code,loop.code+loop.len);++types[kind];
            std::array<Registers,N> input;
            std::array<unsigned,N> counts;
            const unsigned base=341+g()%511;
            const U key=g();
            for(unsigned j=0;j<N;++j){
                auto& x=input[j];
                for(auto& v:x)v=g();
                counts[j]=base+13*((5*j+3)%N);
                // Vary the high half to exercise x86 zero extension on a 32-bit SUB.
                x[Cpu::ECX]=counts[j]|(wide?0:(g()&0xffffffff00000000ULL));
                x[Cpu::EDX]=key^U(different&&j==N-1);
            }
            auto prepare=[&](bool warm){
                f.setup(loop.code,base,0,false);
                for(unsigned j=0;j<N;++j){
                    auto& c=*f.cpu[j];
                    c.regs=input[j];c.eflags=2|((j*137u)&0x8d5u);
                    if(warm) {
                        for(unsigned r=0;r<loop.body();++r)
                            require(c.step()==cosmic_pc::StepResult::Executed,"warmup");
                        require(c.eip==head&&!c.halted&&!c.fault,"backedge");
                    }
                }
            };
            prepare(false);
            for(unsigned j=0;j<N;++j){
                auto& c=*f.cpu[j];
                const U expected=U(loop.body())*counts[j]+1;
                while(!c.halted&&!c.fault&&c.instructions-f.start[j]<expected)c.step();
                const auto scalar=f.record(j);
                require(scalar.halted&&!c.fault&&scalar.steps==expected&&
                        scalar.regs==loop.oracle(input[j]),"scalar oracle "+std::to_string(j));
                f.truth[j]=scalar;
            }
            prepare(true);
            if(different){
                const auto saved=f.cpu[N-1]->regs[Cpu::ECX];
                f.cpu[N-1]->regs[Cpu::ECX]=17; // below the 32-round proof threshold
                std::array<Record,N> before{};
                for(unsigned j=0;j<N;++j)before[j]=f.record(j);
                const auto answer=Cpu::try_joint_law(f.cpu.data(),N,1024,Clock::time_point::max());
                require(!answer.steps,"a lane had only 17 rounds");
                for(unsigned j=0;j<N;++j)require(same(f.record(j),before[j])&&!f.cpu[j]->fault,"partial publication");
                f.cpu[N-1]->regs[Cpu::ECX]=saved;
                ++guards;
#ifndef PREVIOUS
                if(!full_mask){
                    // Prove that the entire mixed-key wave can run together,
                    // even if the board later chooses to split it by budget.
                    const auto mixed=Cpu::try_joint_law(f.cpu.data(),N,16384,Clock::time_point::max());
                    if(mixed.steps){
                        require(mixed.lanes==N && mixed.projected,"mixed group incomplete");
                        f.finish();
                        for(unsigned j=0;j<N;++j)
                            require(same(f.record(j),f.truth[j])&&!f.cpu[j]->fault,"mixed full-wave state");
                        full_mask=mixed.lanes;
                    }
                    prepare(true);
                }
#endif
            }
            std::array<U,N> prev{};
#ifndef PREVIOUS
            for(unsigned j=0;j<N;++j)prev[j]=f.cpu[j]->evolution_stats().deduced_steps;
#endif
            const auto start=f.board->threaded_smp_stats();
            f.finish();
            const auto end=f.board->threaded_smp_stats();
            require(!end.over_budget_steps,"scheduler budget");
            const U delta=end.joint_waves-start.joint_waves;
            waves+=delta;joint+=end.joint_projected-start.joint_projected;
            covered[kind]+=delta!=0;
            if(!different)uniform+=delta!=0;
            else changed+=delta!=0;
            for(unsigned j=0;j<N;++j){
                const auto actual=f.record(j);
                require(same(actual,f.truth[j])&&!f.cpu[j]->fault,"C06 state lane "+std::to_string(j));
                ++states;steps+=actual.steps;
#ifndef PREVIOUS
                const auto retired=f.cpu[j]->evolution_stats().deduced_steps-prev[j];
                require(retired<=actual.steps,"deduction counter exceeds guest work");
                learned+=retired;
#endif
            }
        }
#ifndef PREVIOUS
        require(learned>0 && joint>0 && changed>0 && uniform>0 && full_mask==N,"no newly deduced work or missing mixed masks");
        for(auto v:covered)require(v,"missing joint register width or arity");
#else
        require(!joint,"unexpected pre-existing joint law");
#endif
#ifdef PREVIOUS
        std::cout<<"DEDUCTION_BOARD_REFERENCE seed=";
#else
        std::cout<<"DEDUCTION_BOARD_PASS seed=";
#endif
        std::cout<<seed<<" cases="<<n<<" distinct="<<programs.size()
                 <<" vcpus="<<N<<" states="<<states<<" guards="<<guards
                 <<" common_key_cases="<<uniform<<" different_key_cases="<<changed<<" mixed_lanes="<<full_mask
                 <<" waves="<<waves<<" projected="<<joint<<" deduced="<<learned
                 <<" steps="<<steps<<" coverage_2x32_2x64_3x32_3x64=";
        for(unsigned k=0;k<4;++k)std::cout<<(k?",":"")<<covered[k]<<"/"<<types[k];
        std::cout<<" mismatches=0\n";
    } catch(const std::exception& e) {
        std::cerr<<"DEDUCTION_BOARD_FAIL case="<<i<<" "<<e.what()<<'\n';
        return 1;
    }
}
