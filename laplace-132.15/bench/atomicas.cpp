#define main smp_baseline_test_main
#include "smp_memory_order_test.cpp"
#undef main
int main()try{
  Session s(8,2,Mode::Act,true);
  s.board->set_law_composer(true,true);
  s.board->enable_laplace_circuit(true);
  s.board->enable_active_clock();
  s.board->enable_execution_target();
  s.board->set_causal_wait(true);
  s.board->enable_adaptive_bus(true,true);
  s.run_to_end("16 LAP SET");
  s.verify("16 LAP counters");
  auto& st=s.board->threaded_smp_stats();
  require(s.board->processors_started()==16 && !st.over_budget_steps,"budget or AP");
  std::cout<<"SMP_16_PASS vcpus="<<s.board->processors_started()<<" xadd="<<s.pc.cpu.read64(kShared)
   <<" spinlock="<<s.pc.cpu.read64(kShared+16)<<" cmpxchg="<<s.pc.cpu.read64(kShared+24)
   <<" joint_attempts="<<st.joint_attempts<<" waves="<<st.joint_waves<<" steps="<<st.joint_steps<<"\n";
}catch(const std::exception& e){std::cerr<<e.what()<<std::endl;return 1;}
