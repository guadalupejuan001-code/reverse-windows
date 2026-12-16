#define LAPLACE_BOARD_FIXTURE_ONLY
#include "laplace_lanes/board.cpp"
using namespace joint_test;
constexpr B nt[]={
   0x66,0x0f,0xe7,0x01, 0x66,0x0f,0xe7,0x49,0x10, 0x66,0x0f,0xe7,0x41,0x20, 0x66,0x0f,0xe7,0x41,0x30,
   0x48,0x03,0xc8, 0x66,0x0f,0xe7,0x41,0xc0, 0x66,0x0f,0xe7,0x41,0xd0,
   0x48,0xff,0xca, 0x66,0x0f,0xe7,0x41,0xe0, 0x66,0x0f,0xe7,0x41,0xf0, 0x75,0xd1,0x0f,0xae,0xf8,0xf4};
constexpr B ap[]={0x0f,0x29,0x01,0x0f,0x29,0x41,0x10,0x48,0x81,0xc1,0x80,0,0,0,
   0x0f,0x29,0x41,0xa0,0x0f,0x29,0x41,0xb0,0x49,0xff,0xc9,0x0f,0x29,0x41,0xc0,
   0x0f,0x29,0x41,0xd0,0x0f,0x29,0x41,0xe0,0x0f,0x29,0x41,0xf0,0x75,0xd5,0x0f,0xae,0xf8,0xf4};
constexpr U at(unsigned i){return 0x30000+0x2000*i;}
int main()try{
 Fixture f(4);
 unsigned checks=0,waves=0,split=0,streams=0;
 using PagePair=std::array<B,8192>;
 std::array<PagePair,16> reference;
 auto setup=[&](unsigned type,unsigned left,unsigned count){
   f.setup(add64,count,0,false);
   for(unsigned i=0;i<N;++i){
     auto& c=*f.cpu[i];
     const bool stream=type==2?i%2:type;
     c.eip=head+(stream?128:0);
     c.memory.write_block(c.eip,stream?nt:ap,stream?sizeof nt:sizeof ap);
     c.cr4 |= 0x200; c.regs[Cpu::EAX]=128;
     c.regs[Cpu::EDX]=count; c.regs[Cpu::R9]=count;
     c.regs[Cpu::ECX]=at(i)+4096-left-128;
     c.memory.fill(at(i),0xdb,8192);
     for(unsigned j=0;j<16;++j)c.xmm[1][j]=c.xmm[0][j]=i?B(i+left+j%8):0;
     for(unsigned n=0;n<11;++n)require(c.step()==cosmic_pc::StepResult::Executed,"entry");
   }
 };
 for(auto type:{0,1,2})for(unsigned left=16;left<=256;left+=16)for(auto count:{2,3,9}){
   setup(type,left,count);
   for(unsigned j=0;j<N;++j){
     auto& c=*f.cpu[j];
     for(unsigned n=0;n<11;++n)require(c.step()==cosmic_pc::StepResult::Executed,"oracle");
     f.truth[j]=f.record(j);c.memory.read_block(at(j),reference[j].data(),8192);
   }
   setup(type,left,count);
   const auto result=Cpu::try_joint_frontier(f.cpu.data(),N,11,Clock::time_point::max());
   require(result.lanes==16 && result.steps==176 && result.mask==65535 && result.single_lanes==16 &&
           result.split_lanes==(left<128?16u:0u) && result.fill_bytes==2048 &&
           result.stream_steps==(type==0?0u:type==1?176u:88u),"width, grant or shape");
   ++waves;
   split+=result.split_lanes;
   streams+=result.stream_steps/11;
   for(unsigned i=0;i<N;++i){
     auto now=f.record(i);auto& t=f.truth[i];
     require(now.rip==t.rip && now.flags==t.flags && now.regs==t.regs && now.steps==t.steps && !now.halted,"retirement");
     PagePair bytes;
     f.cpu[i]->memory.read_block(at(i),bytes.data(),8192);
     require(bytes==reference[i],"pages");
     if(count==2)require(f.cpu[i]->read8(now.rip)==0x0f,"consumed fence");
     ++checks;
   }
 }
 setup(1,64,3);
 for(auto c:f.cpu)c->xmm[1][0]^=1;
 require(!Cpu::try_joint_frontier(f.cpu.data(),N,512,Clock::time_point::max()).steps,"unequal sources");
 setup(2,64,3);
 f.cpu[15]->regs[Cpu::ECX]=at(0)+4096;
 auto reject=Cpu::try_joint_frontier(f.cpu.data(),N,128,Clock::time_point::max());
 require(!reject.steps && reject.stop==Cpu::JointStop::Alias,"overlap second page");
 setup(1,64,3);
 for(auto c:f.cpu)c->regs[Cpu::ECX]=0x1fffc0;
 reject=Cpu::try_joint_frontier(f.cpu.data(),N,128,Clock::time_point::max());
 require(!reject.steps,"invalid or overlapping split");
 setup(2,64,2);f.finish();
 const auto& st=f.board->threaded_smp_stats();
 require(st.joint_split_lanes>=16 && st.joint_stream_steps>=88 && st.joint_peak==16 && st.over_budget_steps==0,"C06 path");
 std::cout<<"PAGE_BOUNDARY_PASS states="<<checks<<" waves="<<waves<<" split="<<split<<" streaming="<<streams
          <<" bytes_checked="<<U(checks)*8192<<" smp_mask="<<st.joint_mask<<" fences_preserved=1\n";
}catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}
