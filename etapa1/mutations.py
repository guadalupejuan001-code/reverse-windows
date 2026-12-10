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
    ("discard_overlay", cpu, "if (changed) value |=", "if (false && changed) value |=", "read-operate-write"),
    ("discard_data_exit", plan, "    if (round + 1 == limit || !values[law_.taken]) {",
     "    if (!values[law_.taken]) return decline(Decline::Guard);\n    if (round + 1 == limit) {",
     "data-dependent search"),
    ("commit_final_round", plan, "if (!memory.commit(prefix))", "if (!memory.commit(memory.size()))",
     "read-operate-write"),
    ("bad_repeating_phase", cpu, "(*bus & 4) ? high : low", "(*bus & 4) ? low : high", "repeating rules"),
)
with tempfile.TemporaryDirectory() as raw:
    work = Path(raw)
    source = work / "target.cpp"
    source.write_text(
        '#define main previous_suite\n'
        f'#include "{tests / "x86_memory_law_test.cpp"}"\n'
        '#undef main\n'
        'int main() {\n'
        '  try { memory_accumulators(); ordered_regions(); }\n'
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
            assert result.returncode == 1 and expected in result.stderr, (label, result)
            print(f"{label}: DETECTED {result.stderr.strip()}", flush=True)
        finally:
            path.write_bytes(original)
