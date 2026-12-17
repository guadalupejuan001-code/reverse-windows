#include "laplace_family_diagnostic.hpp"
#include "laplace_crypto_probe.hpp"
#include <iostream>
#include <random>
#include <numeric>

namespace fd = reverse_windows::family_diagnostic;
using namespace reverse_windows::laplace_probe;

static std::string encode(const fd::Snapshot& s) {
  std::ostringstream out;
  s.write(out);
  return out.str();
}

static void family_closure_partition_test() {
  namespace rt = cosmic_pc::retirement;
  using Scope = rt::NativeLawScope;
  const auto logic = unsigned(rt::Family::Logic);
  const auto registers = unsigned(rt::Family::Registers);
  fd::Snapshot s;
  s.has_instruction_detail = true;
  s.retired = 24;
  s.scalar[logic] = 2;
  s.blocks.retired[logic] = 11;
  s.blocks.closed[logic] = 3;
  s.blocks.native_law.unprojected[0][unsigned(Scope::NoSelfBackedge)] = 8;
  s.batches.retired[logic] = 4;
  s.nonaffine_exit_work = {3, 2, 4, 1};
  s.outside_domain_work = {1, 2, 0, 0};
  s.ordered_memory = 12;
  s.overlap_copy_steps = 5;
  s.gapped_store_steps = 4;
  s.layout_witnessed_steps = 8;
  rt::BlockTotals other;
  other.retired[registers] = 7;
  other.native_law.unprojected[1][unsigned(Scope::NoDomain)] = 7;
  s.blocks.add(other);
  const auto json = encode(s);
  require(json.find(R"("CPU-02":{"retiros_escalares_sin_cierre":2,"retiros_traducidos_con_cierre":3,"retiros_traducidos_sin_cierre":8,"retiros_en_lotes_sin_desglose_de_cierre":4)") != std::string::npos &&
          json.find(R"("plan_sin_dominio_cerrado":7)") != std::string::npos &&
          json.find(R"("desglose_nativo_completo":false)") == std::string::npos,
          "closure accounting confused native, scalar or unknown batch routes");
  require(json.find(R"("salida_no_afin":{"compositor_en_orden":3,"escalar_observado":2,"eter_observado":4,"bloque_portatil_observado":1})") != std::string::npos &&
          json.find(R"("copias_solapadas":5,"escrituras_con_huecos":4,"retiros_con_al_menos_una_disposicion_probada":8,"retiros_totales_del_compositor_memoria_en_orden":12,"consistente":true)") != std::string::npos,
          "memory layout tags or plan routes were lost or added as disjoint weights");
  s.layout_witnessed_steps = 3;
  require(encode(s).find(R"("retiros_totales_del_compositor_memoria_en_orden":12,"consistente":false)") != std::string::npos,
          "invalid layout work was reported as consistent");
  s.blocks.closed[logic] = 12;
  const auto invalid = encode(s);
  require(invalid.find(R"("retiros_traducidos_sin_cierre":null)") != std::string::npos &&
          invalid.find(R"("desglose_nativo_completo":false)") != std::string::npos,
          "malformed closure count underflowed to a retirement total");
  s.has_instruction_detail = false;
  require(encode(s).find(R"("causas_de_cierre_por_familia":null)") != std::string::npos,
          "missing instruction detail reported a closure partition");
}

static void scalar_fallback_differential() {
  namespace ret = cosmic_pc::retirement;
  using F = ret::Family;
  using R = ret::ScalarFallback;
  auto machine = guest(), reference = guest();
  auto& cpu = machine->cpu;
  auto& peer = reference->cpu;
  cpu.reset_boot_family_counters();
  peer.reset_boot_family_counters();
  auto prepare = [&](std::initializer_list<std::uint8_t> program) {
    for (auto* c : {&cpu, &peer}) {
      c->eip = entry;
      c->memory.write_block(entry, program.begin(), program.size());
    }
  };
  auto step = [&] {
    require(cpu.step() == StepResult::Executed && peer.step() == StepResult::Executed &&
            cpu.instructions == peer.instructions && cpu.regs == peer.regs &&
            cpu.eflags == peer.eflags && cpu.eip == peer.eip, "fallback changed architectural retirement");
  };
  auto count = [&](F f, R r) {
    return cpu.scalar_fallbacks().by_family[ret::scalar_probe_row(f)][unsigned(r)];
  };
  prepare({0x83, 0xc0, 1, 0x31, 0xc0});
  require(cpu.try_ether_arm64_block(1) == 0, "undersized grant accepted");
  step();
  require(count(F::Arithmetic, R::InsufficientGrant) == 1, "scalar fallback grant retire");
  require(peer.scalar_fallbacks().by_family[ret::scalar_probe_row(F::Arithmetic)][unsigned(R::NoOrdinaryAttempt)] == 1,
          "speculative rejection leaked between virtual CPUs");
  step(); // No attempt preceded XOR, even though an earlier instruction was declined.
  require(count(F::Logic, R::NoOrdinaryAttempt) == 1, "stale fallback leaked to next instruction");
  prepare({0x90, 0xd1, 0xc0});
  require(cpu.try_ether_arm64_block(1) == 0, "undersized grant accepted");
  ++cpu.eip;
  ++peer.eip;
  step();
  require(count(F::Bits, R::NoOrdinaryAttempt) == 1, "stale fallback leaked to another RIP");
  prepare({0x90});
  step();
  require(count(F::Registers, R::NoOrdinaryAttempt) == 1, "unattempted register retirement");
  prepare({0xeb, 0});
  step();
  require(count(F::Control, R::NoOrdinaryAttempt) == 1, "unattempted branch retirement");

#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
  cpu.enable_ether_arm64_blocks(true);
  auto declined = [&](unsigned grant, F family, R reason) {
    const auto before = count(family, reason);
    require(cpu.try_ether_arm64_block(grant) == 0, "fixture unexpectedly translated");
    step();
    require(count(family, reason) == before + 1, "missing causal decode evidence");
  };
  prepare({0xe8, 0, 0, 0, 0});
  declined(64, F::Control, R::DispatchBoundary);
  prepare({0x66,0x0f,0x38,0xf6,0xc1});
  declined(64, F::Arithmetic, R::UnreadForm);
  prepare({0x89,0xd8,0x66,0x0f,0x38,0xf6,0xc1});
  declined(64, F::Registers, R::RejectedSuffix);
  prepare({0x89,0xd8,0xc3});
  declined(64, F::Registers, R::SingleInstruction);
  prepare({0x83,0xc0,1,0x83,0xc0,1,0x75,0xf8});
  declined(2, F::Arithmetic, R::BlockOverGrant);
  prepare({0x89,0xd8,0x66,0x0f,0x38,0xf6,0xc1});
  require(cpu.try_ether_arm64_block(64) == 0, "missing pending suffix rejection");
  // Replace only the suffix. Matching retired MOV bytes cannot prove that the
  // earlier rejected block still applies at the same RIP, CR3 and counter.
  for (auto* c : {&cpu, &peer}) c->memory.write_byte(entry + 2, 0xc3);
  step();
  require(count(F::Registers, R::ChangedEvidence) == 1, "changed suffix inherited old rejection");
  prepare({0x89,0xd8,0xc3});
  require(cpu.try_ether_arm64_block(64) == 0, "missing pending singleton rejection");
  cpu.memory.invalidate_page_tables();
  step();
  require(count(F::Registers, R::ChangedEvidence) == 2, "stale mapping inherited old rejection");
  prepare({0x83,0xc0,1});
  machine->enable_boot_acceleration();
  machine->run(1);
  require(peer.step() == StepResult::Executed && cpu.regs == peer.regs && cpu.eip == peer.eip &&
          cpu.instructions == peer.instructions && count(F::Arithmetic, R::InsufficientGrant) == 2,
          "scheduler's one-step boundary was not attributed to the actual scalar retire");
#endif
  for (unsigned row = 0; row < ret::scalar_probe_families.size(); ++row) {
    const auto& counts = cpu.scalar_fallbacks().by_family[row];
    const auto f = unsigned(ret::scalar_probe_families[row]);
    require(std::accumulate(counts.begin(), counts.end(), std::uint64_t{}) == peer.scalar_families()[f],
            "per-family fallback causes are not exclusive and exhaustive");
  }
  prepare({0x48,0x01,0xd8, 0x48,0x01,0xc3, 0x48,0xff,0xc9, 0x75,0xf5});
  for (auto* c : {&cpu, &peer}) {
    c->regs[Cpu::ECX] = 128;
    c->set_composer_first(true);
  }
  for (unsigned i = 0; i < 4; ++i) step();
  const auto arithmetic_tail = count(F::Arithmetic, R::CanonicalLawTail);
  const auto control_tail = count(F::Control, R::CanonicalLawTail);
  const auto projected = cpu.try_state_vector_batch(1024);
  require(projected == 127 * 4, "register law did not project fixture");
  for (unsigned i = 0; i < projected; ++i)
    require(peer.step() == StepResult::Executed, "register law reference");
  require(cpu.regs == peer.regs && cpu.eip == peer.eip && cpu.eflags == peer.eflags &&
          cpu.instructions == peer.instructions && count(F::Arithmetic, R::CanonicalLawTail) == arithmetic_tail + 3 &&
          count(F::Control, R::CanonicalLawTail) == control_tail + 1, "wrong canonical law tail attribution");
  const auto frozen = cpu.scalar_fallbacks();
  prepare({0x0f,0x0b});
  require(cpu.try_ether_arm64_block(1) == 0, "undersized fault grant");
  cpu.step();
  require(cpu.scalar_fallbacks().by_family == frozen.by_family, "fault credited as fallback retirement");
  cpu.reset();
  require(cpu.scalar_fallbacks().by_family == frozen.by_family, "INIT erased scalar fallback totals");
  cpu.reset_boot_family_counters();
  require(cpu.scalar_fallbacks().by_family == ret::ScalarFallbackTotals{}.by_family, "boot retained old fallback totals");
  std::cout << "SCALAR_FALLBACK_DIFFERENTIAL_PASS families=5 native_decode=" << Cpu::ether_arm64_host() << '\n';
}

static void execution_context_differential() {
  auto machine = guest();
  auto& cpu = machine->cpu;
  const auto before = cpu.scalar_contexts();
  cpu.note_guest_gpu_access();  // An out-of-instruction device probe.
  instruction(cpu, {0x90});
  instruction(cpu, {0xf3,0x90});
  instruction(cpu, {0xf8});
  instruction(cpu, {0xf8});    // Still a flag writer with CF already clear.
  instruction(cpu, {0xe8,0,0,0,0});
  require(cpu.scalar_contexts().non_loop == before.non_loop + 1 &&
          cpu.scalar_contexts().flags == before.flags + 2 &&
          cpu.scalar_contexts().smp == before.smp + 1 &&
          cpu.scalar_contexts().gpu == before.gpu, "scalar context attribution");

  // Two MMIO bytes touched by one retiring instruction are one GPU retire.
  const std::uint64_t device = 0x18000;
  cpu.regs[Cpu::EDI] = device;
  cpu.mmio_claim_hook = [=](std::uint64_t a) { return a == device || a == device + 1; };
  unsigned reads = 0;
  cpu.mmio_read_hook = [&](std::uint64_t) -> std::optional<std::uint8_t> {
    ++reads;
    cpu.note_guest_gpu_access();
    if (reads == 4) return {};
    return 1;
  };
  instruction(cpu, {0x66,0x8b,0x07});
  require(reads == 2 && cpu.scalar_contexts().gpu == before.gpu + 1, "GPU retire per byte");
  cpu.eip = entry;
  cpu.step();
  require(reads == 4 && cpu.scalar_contexts().gpu == before.gpu + 1, "faulting GPU access credited");

  namespace et = cosmic_pc::ether_arm64;
  const std::uint8_t straight[] = {0x83,0xc0,1,0x89,0xda,0x90};
  const std::uint8_t loop[] = {0x83,0xc0,1,0x75,0xfb};
  const auto forward = et::decode_jit(straight, sizeof(straight), entry);
  const auto backward = et::decode_jit(loop, sizeof(loop), entry);
  require(!forward.ends_in_back_edge(entry) && backward.ends_in_back_edge(entry) &&
          forward.instructions[0].definitely_writes_flags() && !forward.instructions[1].definitely_writes_flags(),
          "block context taxonomy");
#if defined(MUNDO_X_ETHER_ARM64_BLOCKS)
  et::Cache cache(1ull << 30);
  et::Cache::Entry slot;
  slot.rip = entry;
  cache.remember_decoded(slot, forward);
  slot.decoded->committed_rounds = 2;
  cache.remember_decoded(slot, backward);
  slot.decoded->committed_rounds = 4;
  slot.decoded.reset();
  const auto counts = cache.family_totals().contexts;
  require(counts.non_loop == 6 && counts.flags == 6, "translated contexts on replacement");
  require(cache.family_totals().contexts.non_loop == counts.non_loop, "duplicate context archive");
#endif
  std::cout << "EXECUTION_CONTEXT_RETIREMENT_PASS scalar_flags=2 scalar_smp=1 gpu_committed=1 gpu_fault_credit=0\n";
}

static void translated_differential() {
  using F=fd::Family;
  using I=cosmic_pc::ether_arm64::Instruction;
  using cosmic_pc::ether_arm64::instruction_family;
  require(instruction_family(I::ConditionalMove)==F::Control && instruction_family(I::Compare)==F::Arithmetic &&
          instruction_family(I::Test)==F::Logic && instruction_family(I::RotateLeft)==F::Bits,
          "translated Kind taxonomy");
  if (!Cpu::ether_arm64_host()) return;
  auto native=guest(), peer=guest();
  auto& n=native->cpu; auto& p=peer->cpu;
  n.enable_ether_arm64_blocks(true);
  const std::array<std::uint8_t,14> code{
      0x83,0xc0,1, 0x31,0xc3, 0x8d,0x76,1, 0xd1,0xc2, 0xff,0xc9, 0x75,0xf2};
  for (auto* c:{&n,&p}) {
    c->memory.write_block(entry,code.data(),code.size());
    c->eip=entry; c->regs[1]=20000;
  }
  const auto start=n.ether_arm64_stats().steps;
  const auto base=n.translated_families();
  fd::cpu::Counts expected{};
  unsigned cleared=0;
  std::uint64_t expected_flag_writes = 0;
  for (unsigned t=0;t<120;++t) {
    const unsigned done=n.try_ether_arm64_block(117);
    const auto before=p.scalar_families();
    const auto flags_before = p.scalar_contexts().flags;
    if (!done) require(n.step()==StepResult::Executed,"JIT fallback");
    for (unsigned i=0;i<(done?done:1);++i) require(p.step()==StepResult::Executed,"translated peer step");
    if (done) for (unsigned i=0;i<expected.size();++i) expected[i]+=p.scalar_families()[i]-before[i];
    if (done) expected_flag_writes += p.scalar_contexts().flags - flags_before;
    n.materialize_ether_flags(); p.materialize_ether_flags();
    require(n.regs==p.regs && n.eip==p.eip && n.instructions==p.instructions &&
            n.eflags==p.eflags,"translated architectural differential");
    if (t==55) {
      const auto before_trim=n.translated_families();
      n.trim_ether_arm64_cache();
      require(n.translated_families().retired==before_trim.retired,"eviction lost translated work");
      ++cleared;
    }
    const auto actual=n.translated_families();
    for (unsigned row = 0; row < fd::cpu::closure_families.size(); ++row) {
      const unsigned f = unsigned(fd::cpu::closure_families[row]);
      const auto& causes = actual.native_law.unprojected[row];
      const auto& initial = base.native_law.unprojected[row];
      require(std::accumulate(causes.begin(), causes.end(), std::uint64_t{}) -
                  std::accumulate(initial.begin(), initial.end(), std::uint64_t{}) +
                  (actual.closed[f] - base.closed[f]) == expected[f],
              "native closure causes must reconcile with independently stepped guest");
    }
    require(actual.contexts.flags == base.contexts.flags + expected_flag_writes,
            "real translated flag effects disagree with corresponding scalar retirements");
    for (unsigned i=0;i<expected.size();++i)
      require(actual.retired[i]-base.retired[i]==expected[i],"translated per-family differential");
  }
  const auto count=n.ether_arm64_stats().steps-start;
  require(count>0 && std::accumulate(expected.begin(),expected.end(),std::uint64_t{})==count,"no native translation observed");
  // Retire an interval with no intermediate observation, then evict it before reading it.
  const auto prior_families = n.translated_families();
  const auto& live = n.ether_arm64_stats();
  const auto prior_steps = live.steps;
  const auto frozen = live;
  fd::cpu::Counts interval{};
  unsigned interval_steps = 0;
  for (unsigned i = 0; i < 12; ++i) {
    const auto done = n.try_ether_arm64_block(117);
    const auto baseline = p.scalar_families();
    if (!done) require(n.step() == StepResult::Executed, "interval fallback");
    for (unsigned j = 0; j < (done ? done : 1); ++j)
      require(p.step() == StepResult::Executed, "interval reference");
    if (done) for (unsigned f = 0; f < interval.size(); ++f)
      interval[f] += p.scalar_families()[f] - baseline[f];
    interval_steps += done;
  }
  n.trim_ether_arm64_cache();
  require(live.steps == prior_steps + interval_steps && frozen.steps == prior_steps,
          "borrowed and copied translation totals after eviction");
  const auto archived = n.translated_families();
  for (unsigned f = 0; f < interval.size(); ++f)
    require(archived.retired[f] == prior_families.retired[f] + interval[f], "unobserved eviction");
  require(interval_steps > 0 && n.ether_arm64_stats().steps == prior_steps + interval_steps,
          "translated step totals after eviction");
  n.materialize_ether_flags(); p.materialize_ether_flags();
  require(n.regs == p.regs && n.eip == p.eip && n.eflags == p.eflags &&
          n.instructions == p.instructions, "unobserved interval changed architectural state");
  n.reset();
  require(n.ether_arm64_stats().steps == 0 && n.translated_families().retired == fd::cpu::Counts{},
          "old translation visible after INIT");
  std::cout<<"ETHER_FAMILY_DIFFERENTIAL_PASS translated_retirements="<<count<<" checked_dispatches=120 trims="<<cleared<<'\n';
}

static void projected_family_differential() {
  if (!Cpu::ether_arm64_host()) return;
  // ADD RAX,RSI; INC RSI; SUB ECX,1; JNZ back. Use the old countdown law.
  const std::array<std::uint8_t,11> program{0x48,0x01,0xf0,0x48,0xff,0xc6,0x83,0xe9,1,0x75,0xf5};
  auto fast = guest(), scalar = guest();
  auto& native = fast->cpu;
  auto& peer = scalar->cpu;
  for (auto* cpu : {&native,&peer}) {
    cpu->set_law_composer(false);
    cpu->memory.write_block(entry,program.data(),program.size());
    cpu->eip = entry;
    cpu->regs[Cpu::ECX] = 10000;
    cpu->regs[Cpu::ESI] = UINT64_MAX - 7;
    cpu->regs[Cpu::EAX] = UINT64_MAX - 2;
  }
  native.enable_ether_arm64_blocks(true);
  const auto start = native.ether_arm64_stats();
  const auto before = native.translated_families();
  unsigned retired = 0;
  for (unsigned iteration = 0; iteration < 12; ++iteration) {
    const auto steps = native.try_ether_arm64_block(512);
    retired += steps;
    if (!steps) require(native.step() == StepResult::Executed,"countdown fallback");
    for (unsigned i = 0; i < (steps ? steps : 1); ++i)
      require(peer.step() == StepResult::Executed,"countdown reference");
  }
  native.materialize_ether_flags();
  require(native.regs == peer.regs && native.eflags == peer.eflags && native.eip == peer.eip &&
          native.instructions == peer.instructions,"countdown changed architectural state");
  const auto& stats = native.ether_arm64_stats();
  require(stats.steps - start.steps == retired,"exact native step counter");
  const auto skipped = stats.state_vector_steps - start.state_vector_steps;
  require(skipped && skipped % 4 == 0,"old countdown was not resolved");
  const auto after = native.translated_families();
  require(native.translated_families().retired == after.retired,"family observation counted twice");
  for (unsigned i = 0; i < after.retired.size(); ++i) {
    const auto want = i == unsigned(fd::Family::Arithmetic) ? skipped / 4 * 3 :
                      i == unsigned(fd::Family::Control) ? skipped / 4 : 0;
    require(after.closed[i] - before.closed[i] == want &&
            after.governed[i] - before.governed[i] == want &&
            after.expressed[i] - before.expressed[i] == want &&
            after.retired[i] - before.retired[i] >= want,
            "countdown closed work must also be expressed and governed");
  }
  std::cout << "ETHER_PROJECTED_FAMILY_PASS steps=" << retired << " closed=" << skipped << '\n';
}

// PREFETCH and NOP share a translated Kind. Compare every committed native
// instruction to its independently labelled guest address, including cache hints.
static void translated_hint_differential(std::ostream* report) {
  if (!Cpu::ether_arm64_host()) {
    require(!report, "native ARM64 required for a translated report");
    return;
  }
  using F = fd::Family;
  const std::array<std::uint8_t,18> program{
    0x0f,0x18,0x07, 0x90, 0x83,0xc0,1, 0x31,0xc3, 0x8d,0x76,1, 0xd1,0xc2, 0xff,0xc9, 0x75,0xee
  };
  const std::array<unsigned,8> offsets{0,3,4,7,9,12,14,16};
  const std::array<F,8> labels{F::Cache,F::Registers,F::Arithmetic,F::Logic,F::Registers,F::Bits,F::Arithmetic,F::Control};
  auto fast = guest(), scalar = guest();
  auto& n = fast->cpu;
  auto& peer = scalar->cpu;
  for (auto* cpu : {&n,&peer}) {
    cpu->memory.write_block(entry,program.data(),program.size());
    cpu->eip = entry;
    cpu->regs[1] = 20000;
    cpu->regs[7] = 0x18000;
  }
  n.enable_ether_arm64_blocks(true);
  const auto initial = n.instructions;
  const auto native_steps = n.ether_arm64_stats().steps;
  const auto native_base = n.translated_families();
  const auto scalars = n.scalar_families();
  const auto minima = n.scalar_law_minimum();
  fd::cpu::Counts expected{};
  for (unsigned i = 0; i < 120; ++i) {
    const auto done = n.try_ether_arm64_block(117);
    if (!done) require(n.step() == StepResult::Executed, "hint fallback");
    for (unsigned j = 0; j < (done ? done : 1); ++j) {
      const auto pos = std::find(offsets.begin(),offsets.end(),peer.eip-entry);
      require(pos != offsets.end(), "unexpected guest address in hint loop");
      if (done) ++expected[unsigned(labels[pos-offsets.begin()])];
      require(peer.step() == StepResult::Executed,"hint reference step");
    }
    n.materialize_ether_flags(); peer.materialize_ether_flags();
    require(n.regs == peer.regs && n.eip == peer.eip && n.instructions == peer.instructions &&
            n.eflags == peer.eflags,"hint program changed architectural state");
  }
  fd::Snapshot snapshot;
  snapshot.has_instruction_detail = true;
  snapshot.retired = n.instructions - initial;
  snapshot.translated = n.ether_arm64_stats().steps - native_steps;
  snapshot.blocks = n.translated_families();
  for (unsigned i = 0; i < expected.size(); ++i) {
    snapshot.blocks.retired[i] -= native_base.retired[i];
    snapshot.blocks.expressed[i] -= native_base.expressed[i];
    snapshot.blocks.governed[i] -= native_base.governed[i];
    snapshot.blocks.closed[i] -= native_base.closed[i];
  }
  require(snapshot.blocks.retired == expected && expected[unsigned(F::Cache)] > 0 &&
          expected[unsigned(F::Registers)] > 0,"PREFETCH and NOP family differential");
  for (unsigned i = 0; i < expected.size(); ++i) {
    snapshot.scalar[i] = n.scalar_families()[i] - scalars[i];
    snapshot.scalar_minimum[i] = n.scalar_law_minimum()[i] - minima[i];
  }
  require(std::accumulate(expected.begin(),expected.end(),std::uint64_t{}) == snapshot.translated,
          "translated hint ledger conservation");
  if (report) { snapshot.write(*report); *report << '\n'; }
}

int main(int argc, char** argv) {
  try {
    if (argc == 2 && std::string(argv[1]) == "--scalar-fallback") {
      scalar_fallback_differential();
      return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--json-ether") {
      translated_hint_differential(&std::cout);
      return 0;
    }
    require(argc == 1, "unexpected test argument");
    family_closure_partition_test();
    scalar_fallback_differential();
    execution_context_differential();
    translated_differential();
    projected_family_differential();
    translated_hint_differential(nullptr);
    auto observed = guest(), reference = guest();
    std::mt19937_64 random(0x435055);
    struct Word { std::vector<std::uint8_t> bytes; fd::Family family; };
    using F = fd::Family;
    const std::vector<Word> vocabulary{
      {{0x48,0x01,0xd8},F::Arithmetic}, {{0x48,0x29,0xc1},F::Arithmetic}, {{0x48,0x11,0xd8},F::Arithmetic},
      {{0x48,0x89,0xc3},F::Registers}, {{0x48,0x8d,0x43,0x10},F::Registers},
      {{0x74,0},F::Control}, {{0x0f,0x95,0xc0},F::Control},
      {{0xf8},F::Flags}, {{0xf9},F::Flags},
      {{0xc4,0xe2,0xfb,0xf6,0xd9},F::Arithmetic}, {{0x66,0x0f,0x38,0xf6,0xc1},F::Arithmetic},
      {{0x31,0xc0},F::Logic}, {{0xd1,0xc0},F::Bits}, {{0x87,0xc1},F::Atomic},
      {{0x0f,0xb1,0xd9},F::Atomic}, {{0x0f,0xc1,0xd9},F::Atomic},
      {{0x0f,0xae,0xe8},F::Atomic}, {{0x0f,0xae,0xf0},F::Atomic}, {{0x0f,0xae,0xf8},F::Atomic},
      {{0x98},F::Registers}, {{0x99},F::Registers}, {{0x63,0xc0},F::Registers},
      {{0x9e},F::Flags}, {{0x9f},F::Flags}, {{0x8c,0xd8},F::Modes},
      {{0x66,0x0f,0x38,0xdc,0xc1},F::Crypto}, {{0x0f,0x38,0xcb,0xc1},F::Crypto},
      {{0x66,0x0f,0x3a,0x44,0xc1,0},F::Crypto},{{0xf,0x3a,0xcc,0xc1,0},F::Crypto},
      {{0x66,0x0f,0xef,0xc1},F::Simd},{{0xd9,0xd0},F::X87},
      {{0x83,0xe0,3},F::Logic},{{0x83,0xc0,3},F::Arithmetic},{{0x90},F::Registers}};
    std::array<fd::Count,fd::names.size()> oracle{};
    const auto initial = observed->cpu.interpreted_opcodes();
    const auto families_before=observed->cpu.scalar_families();
    const auto maps_before=observed->cpu.retired_escapes();
    std::array<std::array<unsigned,256>,2> map_oracle{};
    for (unsigned i = 0; i < 8192; ++i) {
      const auto& choice = vocabulary[random() % vocabulary.size()];
      for (auto* machine : {observed.get(),reference.get()}) {
        auto& cpu = machine->cpu;
        cpu.memory.write_block(entry,choice.bytes.data(),choice.bytes.size());
        cpu.eip = entry;
        require(cpu.step() == StepResult::Executed && !cpu.fault,"retirement");
      }
      ++oracle[unsigned(choice.family)];
      for (unsigned b=0;b+2<choice.bytes.size();++b)
        if (choice.bytes[b]==0x0f && (choice.bytes[b+1]==0x38||choice.bytes[b+1]==0x3a))
          ++map_oracle[choice.bytes[b+1]==0x3a][choice.bytes[b+2]];
      if (i % 47 == 0 || i == 8191) {
        fd::Snapshot snap;
        snap.retired = i + 1;
        std::array<fd::Count,fd::names.size()> actual{};
        for (unsigned op = 0; op < initial.size(); ++op) {
          snap.bins[op] = observed->cpu.interpreted_opcodes()[op] - initial[op];

        }
        snap.has_instruction_detail=true;
        for (unsigned f=0;f<actual.size();++f)
          actual[f]=snap.scalar[f]=observed->cpu.scalar_families()[f]-families_before[f];
        for (unsigned m=0;m<2;++m) for (unsigned b=0;b<256;++b)
          require(observed->cpu.retired_escapes().bins[m][b]-maps_before.bins[m][b]==map_oracle[m][b],"three-byte retirement");
        const auto first = encode(snap);
        require(first == encode(snap) && actual == oracle,"family differential");
        require(observed->cpu.regs == reference->cpu.regs && observed->cpu.eflags == reference->cpu.eflags &&
                observed->cpu.instructions == reference->cpu.instructions && observed->cpu.eip == reference->cpu.eip,
                "observation changed architectural state");
      }
    }
    require(fd::opcode_family(0xc4)==F::Unknown && fd::opcode_family(0x138)==F::Unknown,"family differential");
    for (unsigned i = 0; i < 1000; ++i) {
      fd::Snapshot s;
      s.counting = random()%999; s.memory = 1 + random()%999;
      s.rsa = 1 + random()%999; s.translated = random()%999;
      s.products = random()%99999; s.bins[0xc4] = 1 + random()%999;
      const auto governed = s.counting + s.rsa + s.memory;
      const auto rest = s.bins[0xc4] + s.translated;
      s.retired = governed + rest;
      const auto json = encode(s);
      require(json.find("\"sin_atribucion_de_gobierno\":"+std::to_string(rest)+",")!=std::string::npos,
              "mixed units counted as retired");
      require(json.find("\"memoria_regiones_compuestas\":{\"expresado\":"+std::to_string(s.memory)+
                        ",\"gobernado\":"+std::to_string(s.memory)+",\"resuelto_sin_recorrer\":null}")!=std::string::npos,
              "dense memory counted as closed");
      require(json.find("\"rsa_filas_de_reduccion\":{\"expresado\":"+std::to_string(s.rsa)+
                        ",\"gobernado\":"+std::to_string(s.rsa)+",\"resuelto_sin_recorrer\":0}")!=std::string::npos,
              "walked RSA counted as closed");
    }
    // CPU-11 already includes the RSA row. The governance total may also contain
    // projected native or batched work. Neither may be subtracted again from the gap.
    fd::Snapshot partition;
    partition.has_instruction_detail = true;
    partition.retired = 100;
    partition.rsa = 5;
    partition.zero = 20;
    partition.scalar[unsigned(F::Arithmetic)] = 40;
    partition.blocks.retired[unsigned(F::Control)] = 10;
    partition.batches.note(F::Simd, 20);
    partition.scalar[unsigned(F::Cache)] = 2;
    partition.blocks.retired[unsigned(F::Cache)] = 1;
    partition.batches.note(F::Cache, 1);
    partition.batches.cycle_without_kinds = 6;
    partition.batches.rsa_without_laplace = 2;
    partition.batches.fault_deliveries = 3;
    partition.scalar[unsigned(F::Unknown)] = 1;
    partition.blocks.retired[unsigned(F::Unknown)] = 2;
    const auto mixed = encode(partition);
    require(mixed.find(R"("con_codigo_cpu":75,"sin_codigo_cpu":25,"mem05":4,"sin_codigo_con_operador":8,"pasos_sin_retiro":3,"sin_atribuir":10)") != std::string::npos &&
            mixed.find(R"("opcode_escalar_sin_familia":1,"instruccion_traducida_sin_familia":2,"incremento_del_contador_de_maquina_sin_origen_registrado":7)") != std::string::npos,
            "overlapping governance, MEM-05, faults and opaque operators must reconcile exactly once");
    partition.retired += 1;
    partition.batches.note(F::Arithmetic, 11);
    partition.scalar[unsigned(F::Unknown)] = 0;
    partition.blocks.retired[unsigned(F::Unknown)] = 0;
    require(encode(partition).find(R"("cobertura":"total")") != std::string::npos, "total attribution not detected");
    partition.batches.note(F::Bits, 1);
    require(encode(partition).find(R"("consistente":false)") != std::string::npos &&
            encode(partition).find(R"("sin_atribuir":null)") != std::string::npos, "corrupt ledger hid excess steps");
    fd::Snapshot arithmetic;
    arithmetic.android_laplace_arithmetic = true;
    arithmetic.bins[0x10] = 5; arithmetic.bins[0x1d] = 7;
    require(encode(arithmetic).find("\"CPU-01\":{\"canonicas_observadas\":12,\"expresado\":12,\"gobernado\":12,\"resuelto_sin_recorrer\":0") != std::string::npos,
            "separately retired ADC/SBB were not credited");
    arithmetic.bins[0x83] = 3;
    arithmetic.has_instruction_detail=true;
    arithmetic.scalar[unsigned(F::Arithmetic)]=15;
    arithmetic.scalar_minimum[unsigned(F::Arithmetic)]=12;
    require(encode(arithmetic).find("\"CPU-01\":{\"canonicas_observadas\":15,\"expresado\":null,\"gobernado\":null,\"resuelto_sin_recorrer\":0,\"expresado_minimo\":12") != std::string::npos,
            "ambiguous group was credited");
    for (unsigned op = 0x90; op <= 0x99; ++op)
      require(fd::cpu::classify(op) == F::Registers, "short-register taxonomy");
    static_assert(fd::cpu::classify(0x63,0xc1,256,256,false,0,true)==F::Registers);
    static_assert(fd::cpu::classify(0x63,0xc1,256,256,false,0,false)==F::Privilege);
    static_assert(fd::cpu::classify(0x0f,0xae,0xe8)==F::Atomic);
    static_assert(fd::cpu::classify(0x0f,0xae,0x10)==F::Simd);
    static_assert(fd::cpu::classify(0x0f,0xc7,0x08)==F::Atomic);
    static_assert(fd::cpu::classify(0x0f,0xc7,0xf0)==F::Unknown);
    for (const auto op:{0xc8,0xc9,0x8f}) require(fd::cpu::classify(op)==F::Stack,"stack taxonomy");
    for (const auto op:{0x6c,0x6d,0x6e,0x6f}) require(fd::cpu::classify(op)==F::Privilege,"I/O taxonomy");
    auto bad=guest();
    const auto prior=bad->cpu.scalar_families();
    const auto raw=bad->cpu.retired_escapes().bins;
    const std::uint8_t invalid[]={0x0f,0x38,0xff,0xc0};
    bad->cpu.memory.write_block(entry,invalid,sizeof(invalid));bad->cpu.eip=entry;
    bad->cpu.step();
    require(bad->cpu.scalar_families()==prior && bad->cpu.retired_escapes().bins==raw,"fault credited as retirement");
    auto cache_guest = guest();
    auto& cache_cpu = cache_guest->cpu;
    cache_cpu.regs[Cpu::EDI] = 0x18000;
    const auto cache_before = cache_cpu.scalar_families();
    instruction(cache_cpu,{0x0f,0x0d,0x0f}); // PREFETCHW
    instruction(cache_cpu,{0x0f,0x18,0x07}); // PREFETCHNTA
    instruction(cache_cpu,{0x0f,0xae,0x3f}); // CLFLUSH
    require(cache_cpu.scalar_families()[unsigned(F::Cache)] == cache_before[unsigned(F::Cache)] + 3 &&
            cache_cpu.scalar_families()[unsigned(F::Atomic)] == cache_before[unsigned(F::Atomic)],
            "cache hints credited to atomic fences");
    fd::Snapshot crypto;
    crypto.has_instruction_detail = true;
    crypto.retired = 11;
    crypto.rsa = 7;
    crypto.scalar[unsigned(F::Crypto)] = 4;  // SHA, AES, PCLMUL scalar handlers
    require(encode(crypto).find("\"retiros_clasificados\":11,\"expresado\":7,\"gobernado\":7,\"resuelto_sin_recorrer\":0")
            != std::string::npos, "mixed crypto retirement accounting");
    fd::Snapshot scanned;
    scanned.retired = 90;
    scanned.memory = 70;
    scanned.memory_scan = 40;
    scanned.ordered_memory = 6;
    scanned.memory_rule_sum = 4;
    scanned.data_search = 2; scanned.data_search_rule = 3; scanned.fixed_word_rmw = 5;
    scanned.composed = 14;
    scanned.ordered_registers = 9;
    require(scanned.memory_steps_walked() == 48 && scanned.memory_steps_closed() == 12 &&
            scanned.memory_steps_with_unknown_traversal() == 10,
            "memory traversal subtotals must reconcile with committed memory steps");
    const auto scan_json = encode(scanned);
    require(scan_json.find(R"("memoria_acumuladores_por_barrido":{"expresado":40,"gobernado":40,"resuelto_sin_recorrer":0})")
            != std::string::npos, "a scan was credited as closed work or not counted");
    require(scan_json.find(R"("memoria_regiones_compuestas":{"expresado":10,"gobernado":10,"resuelto_sin_recorrer":null})")
            != std::string::npos, "scan work was counted twice");
    require(scan_json.find(R"("memoria_ciclos_en_orden":{"expresado":6,"gobernado":6,"resuelto_sin_recorrer":0})")
            != std::string::npos, "ordered memory work was credited as closed");
    require(scan_json.find(R"("memoria_acumuladores_por_regla":{"expresado":4,"gobernado":4,"resuelto_sin_recorrer":4})")
            != std::string::npos, "a QRAM rule was not counted as closed work");
    require(scan_json.find(R"("memoria_busquedas_por_barrido":{"expresado":2,"gobernado":2,"resuelto_sin_recorrer":0})") != std::string::npos &&
            scan_json.find(R"("memoria_busquedas_por_regla":{"expresado":3,"gobernado":3,"resuelto_sin_recorrer":3})") != std::string::npos &&
            scan_json.find(R"("memoria_actualizacion_de_palabra_fija":{"expresado":5,"gobernado":5,"resuelto_sin_recorrer":5})") != std::string::npos,
            "searches and in-place word recurrences must have disjoint operator counters");
    require(scan_json.find(R"("registros_ciclos_en_orden":{"expresado":9,"gobernado":9,"resuelto_sin_recorrer":0})")
            != std::string::npos, "ordered register work was credited as closed");
    require(scan_json.find(R"("registros_ciclos_compuestos":{"expresado":5,"gobernado":5,"resuelto_sin_recorrer":5})")
            != std::string::npos, "ordered register work was counted twice");
    fd::Snapshot overflow;
    overflow.retired = UINT64_MAX; overflow.rsa = 1; overflow.cyclic = UINT64_MAX;
    require(encode(overflow).find("\"sin_atribucion_de_gobierno\":null")!=std::string::npos,"overflow");
    std::cout << "LAPLACE_FAMILY_DIAGNOSTIC_PASS guest_retirements=8192 paired_snapshots=176 mixed_ledgers=1000\n";
  } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
