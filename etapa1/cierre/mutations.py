"""Differential fault injections for the Stage 1 loop executor."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

prime = Path(os.environ["P"]).resolve()
mundo = prime / "deps/mundo-X"
tests = mundo / "pc-android/native/tests"
native = mundo / "pc-android/native"
plan = mundo / "native/include/mundo_x/laplace/plan.hpp"
cpu = native / "x86_memory_law.inc"
mutations = (
    ("sum_streams_collapsed", plan, "write(sums_[i].place, sums_after[i]);",
     "write(sums_[i].place, sums_after[0]);", "two independent sums of dense streams: differs from single steps"),
    ("folded_xor_parity", plan, "case Op::Xor: if (rounds & 1) word ^= operand;",
     "case Op::Xor: if (!(rounds & 1)) word ^= operand;", "fixed word recurrence: differs from single steps"),
    ("discard_overlay", cpu, "if (changed) value |=", "if (false && changed) value |=", "read-operate-write"),
    ("discard_data_exit", plan, "    if (round + 1 == limit || !values[law_.taken]) {",
     "    if (!values[law_.taken]) return decline(Decline::Guard);\n    if (round + 1 == limit) {",
     ("data-dependent search", "search must credit actual data-exit rounds and canonical tail exactly once")),
    ("commit_final_round", plan, "if (!memory.commit(prefix))", "if (!memory.commit(memory.size()))",
     "read-operate-write"),
    ("bad_repeating_phase", cpu, "(words % 2 ? low : 0)", "(words % 2 ? high : 0)", ("repeating rules", "dense first and QRAM second: differs from single steps")),
    ("drop_unaligned_sum", cpu, "region.bytes % word_bytes ||", "region.address % word_bytes || region.bytes % word_bytes ||", ("unaligned sum retirement including canonical tail", "two moving sums failed to use a region or counted a loop twice")),
    ("lose_pattern_rotation", cpu, "(*pattern >> shift) | (*pattern << ((64 - shift) % 64))", "*pattern", ("repeating rules", "dense first and QRAM second: differs from single steps")),
    ("part4_wrong_plan_reason", native / "x86_cpu.hpp", "if (reason == Reject::NoExit) return &EvolutionStats::nonaffine_exit_work;", "if (reason == Reject::NoExit) return &EvolutionStats::outside_domain_work;", "non-affine exit work mixed routes or double counted its scalar tail"),
    ("part5_uncommitted_overlap", cpu, "first_overlap <= committed", "first_overlap <= committed + 1", "copy witness included tail or disjoint ranges"),
    ("part5_fault_prefix", cpu, "separation > (committed - 1)", "separation >= (committed - 1)", "verified physical overlap retired a different projected prefix"),
)
with tempfile.TemporaryDirectory() as raw:
    work = Path(raw)
    source = work / "target.cpp"
    source.write_text(
        '#define main previous_suite\n'
        f'#include "{tests / "x86_memory_law_test.cpp"}"\n'
        '#undef main\n'
        'int main() {\n'
        '  try { memory_accumulators(); ordered_regions(); folded_word_updates(); }\n'
        '  catch (const std::exception& error) { std::cerr << error.what() << "\\n"; return 1; }\n'
        '}\n'
    )
    binary = work / "target"
    compiler = ["bash", sys.argv[1], str(source), str(binary), "-lz"]
    subprocess.run(compiler, check=True)
    subprocess.run([binary], check=True)
    for label, path, before, after, expected in mutations:
        original = path.read_bytes()
        text = original.decode()
        assert text.count(before) == 1, (path, before)
        try:
            path.write_text(text.replace(before, after))
            subprocess.run(compiler, check=True)
            result = subprocess.run([binary], capture_output=True, text=True, timeout=60)
            allowed = (expected,) if isinstance(expected, str) else expected
            assert result.returncode == 1 and any(marker in result.stderr for marker in allowed), (label, result)
            print(f"{label}: DETECTED {result.stderr.strip()}", flush=True)
        finally:
            path.write_bytes(original)
