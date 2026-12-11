"""Apply one experimental candidate to an extracted fad544b source tree."""
from pathlib import Path

CPU='pc-android/native/x86_cpu.hpp'
JIT='pc-android/native/x86_ether_arm64.inc'
MEM='pc-android/native/x86_memory_law.inc'
TEST='pc-android/native/tests/x86_memory_law_test.cpp'
COUNTERS='''    ObservedPlanWork nonaffine_exit_work{}, outside_domain_work{};
'''
LAYOUT='''    std::uint64_t ordered_overlap_copy_steps = 0, ordered_gapped_store_steps = 0;
    std::uint64_t ordered_layout_witnessed_steps = 0;  // union of these two tags
'''
def replace(s,a,b):
    if s.count(a)!=1: raise ValueError(f'wrong edit anchor: {a}')
    return s.replace(a,b)

def isolate(root):
    p=root/CPU; s=p.read_text()
    s=replace(replace(s,COUNTERS,''),LAYOUT,'')
    s=replace(s,'  struct EvolutionStats {','  struct Stage1Counters {\n'+COUNTERS+LAYOUT+'  };\n  struct EvolutionStats {')
    marker='  const EvolutionStats& evolution_stats() const noexcept { return evolution_stats_; }'
    s=replace(s,marker,marker+'''
  struct EvolutionSnapshot : EvolutionStats, Stage1Counters {};
  EvolutionSnapshot evolution_snapshot() const noexcept {
    return {evolution_stats_, stage1_observation_.counters};
  }''')
    s=replace(s,'  using PlanGroup = ObservedPlanWork EvolutionStats::*;', '  using PlanGroup = ObservedPlanWork Stage1Counters::*;')
    for field in ('nonaffine_exit_work','outside_domain_work'):
        s=replace(s,'&EvolutionStats::'+field,'&Stage1Counters::'+field)
    s=replace(s,'    PlanGroup plan_group = nullptr;\n','')
    s=replace(s,'  void execute(std::uint8_t op);\n};','''  void execute(std::uint8_t op);
  struct Stage1Observation {
    Stage1Counters counters{};
    PlanGroup plan_group = nullptr;
  } stage1_observation_;
};''')
    s=s.replace('loop.plan_group','stage1_observation_.plan_group')
    s=replace(s,'evolution_stats_.*stage1_observation_.plan_group','stage1_observation_.counters.*stage1_observation_.plan_group')
    s=replace(s,'    observed_loop_ = {};','    observed_loop_ = {};\n    stage1_observation_ = {};')
    p.write_text(s)
    p=root/MEM;s=p.read_text()
    for f in ('ordered_overlap_copy_steps','ordered_gapped_store_steps','ordered_layout_witnessed_steps'):
        s=replace(s,'cpu.evolution_stats_.'+f,'cpu.stage1_observation_.counters.'+f)
    s=replace(s,'(evolution_stats_.*plan_group).ordered','(stage1_observation_.counters.*plan_group).ordered')
    p.write_text(s)
    # Only tests/board code introduced in fad544b use the new combined snapshot.
    p=root/TEST;s=p.read_text().replace('Cpu::EvolutionStats','Cpu::EvolutionSnapshot').replace('.evolution_stats()','.evolution_snapshot()');p.write_text(s)

def preserve_abi(root):
    p=root/CPU;s=p.read_text()
    s=replace(s,'  void retire_ether_decoded_block(','''  // Only translated callers supply the family mask. Distinguish the decoded
  // route inside an active observation without a seventh dispatch argument.
  static constexpr unsigned kDecodedRetirement = 1U << 31;
  void retire_ether_decoded_block(''')
    s=replace(s,'unsigned memory_families = 0,\n                                  std::uint64_t ObservedPlanWork::*route = &ObservedPlanWork::decoded);','unsigned memory_families = kDecodedRetirement);')
    s=replace(s,'unsigned memory_families,\n                                            std::uint64_t ObservedPlanWork::*route) {','unsigned memory_families) {')
    s=replace(s,'''  if (observed_loop_.active || memory_families)
    observe_loop_commit(origin, code, block.size, retired, block.count, block.long_mode, cr3, segments[CS], memory_families, route);''','''  const auto families = memory_families & ~kDecodedRetirement;
  if (observed_loop_.active || families) {
    const auto route = memory_families & kDecodedRetirement ? &ObservedPlanWork::decoded : &ObservedPlanWork::translated;
    observe_loop_commit(origin, code, block.size, retired, block.count, block.long_mode, cr3, segments[CS], families, route);
  }''')
    p.write_text(s)
    p=root/JIT;s=p.read_text();s=replace(s,'entry.decoded->memory_family_mask,\n                            &ObservedPlanWork::translated);','entry.decoded->memory_family_mask);');p.write_text(s)

def outline_sum(root,baseline):
    p=root/MEM;s=p.read_text();start='inline bool Cpu::law_memory_sum_words(';end='// How many of the first'
    def method(text):
        return text[text.index(start):text.index(end,text.index(start))].rstrip()
    old=method((baseline/MEM).read_text())
    new=method(s)
    extra='law_memory_sum_unaligned'
    marker='  constexpr auto page = MemoryFabric::kPageSize;'
    old=replace(old,marker,'''  if ((word_bytes != 4 && word_bytes != 8) || region.bytes % word_bytes) return false;
  if (region.address % word_bytes) return law_memory_sum_unaligned(region, word_bytes, sum, closed);
'''+marker)
    # Aligned inputs still take the proven small 112 loop; only the new
    # cross-page case needs byte-lane stitching and the #AC guard.
    new_method=new.replace(start,'[[gnu::noinline]] inline bool Cpu::'+extra+'(')
    p.write_text(replace(s,new,old+'\n\n'+new_method))
    p=root/CPU;s=p.read_text()
    decl='  bool law_memory_sum_words(const mundo_x::laplace::Plan::Region& region, unsigned word_bytes, std::uint64_t& sum, bool& closed) noexcept;'
    s=replace(s,decl,decl+'\n'+decl.replace('law_memory_sum_words',extra))
    p.write_text(s)

def make(root,baseline,variant):
    if variant in ('sidecar','sidecar_abi','sidecar_abi_sum'): isolate(root)
    if variant in ('abi','sidecar_abi','sidecar_abi_sum'): preserve_abi(root)
    if variant in ('separate_sum','sidecar_abi_sum'): outline_sum(root,baseline)
