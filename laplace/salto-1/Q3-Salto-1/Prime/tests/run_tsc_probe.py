#!/usr/bin/env python3
"""Compile the real board TSC harness; no Android build or production edits.

The optional reused quantum RAM archive is accepted only with a matching source
tree. Omitting it builds that one support translation unit from current sources.
All commands, source hashes and results are preserved in --out.
"""
import argparse
import csv
import hashlib
import json
import os
from pathlib import Path
import shlex
import subprocess
import time


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def command(argv, log):
    with log.open("w") as stream:
        result = subprocess.run([str(a) for a in argv], stdout=stream, stderr=subprocess.STDOUT)
    if result.returncode:
        raise RuntimeError(f"command failed ({result.returncode}): {shlex.join(map(str, argv))}; see {log}")


def git(source, *args):
    return subprocess.check_output(["git", "-C", str(source), *args], text=True).strip()


def function(text, name):
    start = text.index("void " + name + "(")
    opening = text.index("{", start)
    depth = 0
    for i in range(opening, len(text)):
        if text[i] == "{":
            depth += 1
        elif text[i] == "}":
            depth -= 1
            if not depth:
                return text[start:i + 1]
    raise ValueError(name)


def snapshot(source):
    roots = [source / "src", source / "deps/mundo-X/pc-android/native",
             source / "deps/mundo-X/native/include", source / "deps/Virtual-qSSD-/include",
             source / "deps/GPU-VIRTUAL/include", source / "deps/REVERSE-PC/src"]
    paths = {p for root in roots for p in root.rglob("*")
             if p.is_file() and p.suffix in {".hpp", ".h", ".inc", ".cpp"}}
    paths |= {source / "tests/tsc_probe.cpp", source / "tests/run_tsc_probe.py", source / "tests/smp_guest_test.cpp"}
    return {str(p.relative_to(source)): sha(p) for p in sorted(paths)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--source", type=Path, default=Path(__file__).resolve().parents[1])
    parser.add_argument("--seconds", type=int, default=60)
    parser.add_argument("--compiler", default="g++")
    parser.add_argument("--quantum-library", type=Path)
    parser.add_argument("--library-source", type=Path)
    args = parser.parse_args()
    source, out = args.source.resolve(), args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    before = snapshot(source)
    manifest = {"prime_head": git(source, "rev-parse", "HEAD"),
                "mundo_head": git(source / "deps/mundo-X", "rev-parse", "HEAD"),
                "prime_dirty": bool(git(source, "status", "--porcelain")),
                "mundo_dirty": bool(git(source / "deps/mundo-X", "status", "--porcelain")),
                "hashes_before": before}
    (out / "source-hashes.json").write_text(json.dumps(manifest, indent=2) + "\n")
    original = (source / "tests/smp_guest_test.cpp").read_text()
    subset = "\n\n".join(function(original, n) for n in
                          ("install_protected32_entry", "test_tsc_deadline_on_parked_cpus"))
    (out / "deadline_regression.inc").write_text("// Exact functions extracted from tests/smp_guest_test.cpp.\n" + subset + "\n")
    commands = []
    defines = ["-DMUNDO_X_EXPERIMENTAL_RAM_READ_SPANS=1", "-DMUNDO_X_PC_STATE_RAM=1", "-DMUNDO_X_RAM_BUS_BITS=256"]
    includes = [source / "src", source / "deps/mundo-X/pc-android/native", source / "deps/mundo-X/native/include",
                source / "deps/Virtual-qSSD-/include", source / "deps/GPU-VIRTUAL/include", out]
    common = [args.compiler, "-std=c++17", "-O2", "-DNDEBUG", "-frounding-math", "-pthread", *defines]
    if args.quantum_library:
        if not args.library_source:
            raise ValueError("--quantum-library requires --library-source")
        library = args.quantum_library.resolve()
        for rel in ["src/quantum_ram_authority.cpp", "src/quantum_ram_authority.hpp"]:
            if sha(source / rel) != sha(args.library_source / rel):
                raise ValueError("reused quantum library source differs: " + rel)
        manifest["reused_quantum_archive"] = {"path": str(library), "sha256": sha(library),
            "source": str(args.library_source), "authority_sources_identical": True}
    else:
        compat = out / "quantum-ram-compat"
        prep = ["python3", source / "scripts/prepare_quantum_ram_compat.py", "--mundo-x", source / "deps/mundo-X",
                "--reverse-pc", source / "deps/REVERSE-PC", "--output", compat]
        commands.append(prep)
        command(prep, out / "prepare-quantum.log")
        library = out / "quantum_ram_authority.o"
        compile_support = [*common, "-ffp-contract=off", "-I" + str(compat), "-I" + str(source / "deps/REVERSE-PC/src"),
            *["-I" + str(p) for p in includes], "-c", source / "src/quantum_ram_authority.cpp", "-o", library]
        commands.append(compile_support)
        command(compile_support, out / "compile-quantum.log")
    compile_probe = [*common, *["-I" + str(p) for p in includes], "-MMD", "-MF", out / "tsc_probe.d",
        source / "tests/tsc_probe.cpp", library, "-lz", "-o", out / "tsc_probe"]
    commands.append(compile_probe)
    (out / "compile-commands.json").write_text(json.dumps([[str(a) for a in cmd] for cmd in commands], indent=2) + "\n")
    command(compile_probe, out / "compile.log")
    run = [out / "tsc_probe", str(args.seconds), out / "tsc-samples.csv"]
    (out / "run-command.json").write_text(json.dumps([str(a) for a in run], indent=2) + "\n")
    started = time.monotonic_ns()
    command(run, out / "run.log")
    elapsed = time.monotonic_ns() - started
    events = [json.loads(line) for line in (out / "run.log").read_text().splitlines() if line.startswith("{")]
    after = snapshot(source)
    manifest["hashes_after"] = after
    manifest["sources_unchanged"] = before == after
    manifest["binary_sha256"] = sha(out / "tsc_probe")
    (out / "source-hashes.json").write_text(json.dumps(manifest, indent=2) + "\n")
    if before != after:
        raise RuntimeError("source changed during validation")
    result = {"pass": events[-1].get("pass") is True, "host": os.uname().machine,
        "scope": "Actual Prime motherboard and x86 instruction handlers on a native Linux host; no Android or Windows execution; no ARM64 JIT timing claim",
        "duration_ns": elapsed, "events": events, "sources_unchanged": True,
        "deadline_regressions": [line for line in (out / "run.log").read_text().splitlines() if line.startswith("PRIME_SMP_TSC_DEADLINE_PASS")],
        "all_instruction_log": "tsc-samples.csv.all-reads.csv"}
    if args.seconds:
        rows = list(csv.DictReader((out / "tsc-samples.csv").open()))
        result["live_rows"] = len(rows)
        result["live_log_covers_all_probe_timestamp_instructions"] = len(rows) == (args.seconds + 1) * 3 + 2
    (out / "result.json").write_text(json.dumps(result, indent=2) + "\n")
    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    main()
