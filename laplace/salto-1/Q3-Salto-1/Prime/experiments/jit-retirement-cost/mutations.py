#!/usr/bin/env python3
"""Check that each retirement telemetry regression is caught by its own assertion."""
import argparse
from dataclasses import dataclass
import os
from pathlib import Path
import platform
import shutil
import subprocess
import tempfile

PRIME = Path(__file__).resolve().parents[2]
MUNDO = PRIME / "deps/mundo-X"


@dataclass(frozen=True)
class Mutation:
    name: str
    header: str
    original: str
    replacement: str
    source: str
    arguments: tuple
    pass_marker: str
    fail_marker: str
    native_only: bool = False


CASES = (
    Mutation("dispatches_instead_of_rounds", "x86_ether_arm64.hpp",
             "rounds - generation_extra_rounds", "rounds + 1",
             "tests/x86_ether_arm64_test.cpp", ("--generation-histogram",),
             "JIT_GENERATION_HISTOGRAM_PASS", "JIT generation reconciliation failed", True),
    Mutation("drop_scalar_reason", "x86_cpu.hpp",
             "++scalar_fallbacks_.by_family[row][unsigned(reason)];", "(void)reason;",
             "laplace_family_diagnostic_test.cpp", ("--scalar-fallback",),
             "SCALAR_FALLBACK_DIFFERENTIAL_PASS", "scalar fallback grant retire"),
    Mutation("closure_double_counts_projected", "x86_ether_arm64.hpp",
             "histogram[unsigned(retirement::closure_families[f])] * not_projected",
             "histogram[unsigned(retirement::closure_families[f])] * committed_rounds",
             "ether_jit_cache_lazy_test.cpp", (),
             "JIT_CACHE_LAZY_PASS", "closure reasons mixed projections, stale generation or static block shape"),
)


def run_test(case, native, output):
    source = native / case.source if case.native_only else PRIME / "tests" / case.source
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", "-O0", "-DNDEBUG", "-frounding-math", "-pthread",
                    "-DMUNDO_X_PC_STATE_RAM=1", "-DMUNDO_X_RAM_BUS_BITS=512", "-DMUNDO_X_RAM_BUS512_BULK=1",
                    f"-I{native}", f"-I{MUNDO / 'native/include'}", f"-I{PRIME / 'src'}",
                    source, "-lz", "-o", output], check=True)
    return subprocess.run([output, *case.arguments], capture_output=True, text=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--portable-only", action="store_true", help="run the two host-independent tests")
    args = parser.parse_args()
    if not args.portable_only and platform.machine().lower() not in {"aarch64", "arm64"}:
        parser.error("native ARM64 is required unless --portable-only is supplied")
    killed = 0
    with tempfile.TemporaryDirectory(prefix="retirement-mutants-") as scratch:
        native = Path(scratch) / "pc-android/native"
        shutil.copytree(MUNDO / "pc-android/native", native)
        target = Path(scratch) / "test"
        for case in CASES:
            if case.native_only and args.portable_only:
                continue
            path = native / case.header
            source = path.read_text()
            if source.count(case.original) != 1:
                raise RuntimeError(f"{case.name}: mutation anchor is missing or ambiguous")
            reference = run_test(case, native, target)
            if reference.returncode != 0 or case.pass_marker not in reference.stdout:
                raise RuntimeError(f"{case.name}: reference failed: {reference.stdout}{reference.stderr}")
            path.write_text(source.replace(case.original, case.replacement))
            mutated = run_test(case, native, target)
            if mutated.returncode != 1 or case.fail_marker not in mutated.stderr:
                raise RuntimeError(f"{case.name}: expected assertion missing: {mutated.stdout}{mutated.stderr}")
            path.write_text(source)
            print(f"RETIREMENT_MUTANT_KILLED {case.name}: {case.fail_marker}", flush=True)
            killed += 1
    print(f"RETIREMENT_MUTATIONS_PASS killed={killed}")


if __name__ == "__main__":
    main()
