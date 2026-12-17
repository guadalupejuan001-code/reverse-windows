#!/usr/bin/env python3
"""Reproduce alpha-v1 read/transport comparisons with identical harness sources.

Default: six alternating rounds, 50,000 JIT iterations per fixture and 32 MiB
of requested copy work per transport case. Every measured executable inherits
one CPU affinity. Negative change_percent means less elapsed time. Slower
results are retained and never fail this runner; incorrect results do fail it.

The native run is synthetic host evidence, not Android/Windows throughput or
physical bus bandwidth. --smoke is an explicitly non-release validation mode:
it uses small workloads and, on other hosts, the JIT fixture's interpreter
oracle. Interpreter smoke results cannot satisfy --require-aarch64 or serve as
JIT performance evidence. All JSONL, commands, compiler logs, source hashes and
summaries remain in --output, including when a later command fails.
"""

from __future__ import annotations

import argparse
from collections import defaultdict
from datetime import datetime, timezone
import hashlib
import json
import math
import os
from pathlib import Path
import platform
import shlex
import statistics
import subprocess
import sys
import time


FIXTURES = ("seeded_plain", "seeded_patched", "zero_patched", "dense_seeded", "mixed")
COPY_COUNTS = (1, 4, 8, 16, 31, 32, 33, 47, 63, 64, 65, 95, 96, 127, 128,
               129, 255, 256, 257, 4096, 65536)
GPU_COUNTS = (64, 65, 96, 127, 128, 256, 4096, 65536)
OPERATIONS = ("ram-copy", "ram-xor", "vram-copy", "libc-memmove")
COMMON_FLAGS = ["-std=c++17", "-O3", "-DNDEBUG", "-pthread", "-frounding-math",
                "-DMUNDO_X_PC_STATE_RAM=1", "-DMUNDO_X_EXPERIMENTAL_RAM_READ_SPANS=1"]


def sha256(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def write_json(path, value):
    Path(path).write_text(json.dumps(value, indent=2, sort_keys=True) + "\n", encoding="utf-8")


def git_state(path):
    def query(*args):
        result = subprocess.run(["git", "-C", str(path), *args], capture_output=True)
        return result.stdout if result.returncode == 0 else None
    head, tree = query("rev-parse", "HEAD"), query("rev-parse", "HEAD^{tree}")
    status, diff = query("status", "--porcelain", "--untracked-files=normal"), query("diff", "--binary", "HEAD")
    return {"path": str(path), "commit": head.decode().strip() if head else None,
            "tree": tree.decode().strip() if tree else None,
            "status": status.decode(errors="replace").splitlines() if status is not None else None,
            "tracked_diff_sha256": hashlib.sha256(diff).hexdigest() if diff is not None else None}


def includes(tree):
    return ["-I" + str(tree / relative) for relative in (
        "src", "deps/mundo-X/pc-android/native", "deps/mundo-X/native/include",
        "deps/Virtual-qSSD-/include", "deps/GPU-VIRTUAL/include")]


def policy(bits=512, refinement=1, ram_bulk=0, vram_bulk=0, probe=0, experimental=0):
    return {"MUNDO_X_RAM_BUS_BITS": bits, "MUNDO_X_ETHER_UNIFIED_READ_PROBE": probe,
            "MUNDO_X_RAM_BUS512_REFINEMENT": refinement, "MUNDO_X_RAM_BUS512_BULK": ram_bulk,
            "REVERSE_WINDOWS_VRAM_BUS512_REFINEMENT": refinement,
            "REVERSE_WINDOWS_VRAM_BUS512_BULK": vram_bulk,
            "REVERSE_WINDOWS_EXPERIMENTAL_VRAM_BUS512": experimental}


def case_key(family, row, runtime_pair=False):
    if family == "jit":
        return (row["fixture"],)
    if family == "transport":
        return (row["operation"], row["count"], row["offset"])
    return (row["bytes_per_read"],) if runtime_pair else (row["bytes_per_read"], row["enabled"])


def case_description(family, key):
    names = {"jit": ("fixture",), "transport": ("operation", "count", "offset"),
             "gpu": ("bytes_per_read", "enabled")}[family]
    return dict(zip(names, key))


def metric(family, row):
    if family == "jit":
        return float(row["elapsed_ns"])
    if family == "transport":
        return row["elapsed_ns"] / row["iterations"]
    return row["ns_total"] / row["iterations"]


def observable(family, row):
    fields = {
        "jit": ("state_digest", "data_digest", "retired", "native_steps", "iterations",
                "total_loads", "requested_load_bytes", "widths", "run_grants", "max_run_grant"),
        "transport": ("checksum", "expected_checksum", "iterations", "count", "offset",
                      "slots", "stride", "active_working_set_bytes"),
        "gpu": ("checksum", "expected_checksum", "iterations", "bytes_per_read",
                "resident_input_bytes", "timed_write_commits"),
    }[family]
    return json.dumps({field: row[field] for field in fields}, sort_keys=True)


def validate_rows(family, rows, native, iterations):
    expected = ({(kind,) for kind in FIXTURES} if family == "jit" else
                {(op, count, offset) for op in OPERATIONS for count in COPY_COUNTS for offset in (0, 7)}
                if family == "transport" else {(count, enabled) for count in GPU_COUNTS for enabled in (False, True)})
    keys = [case_key(family, row) for row in rows]
    if len(keys) != len(set(keys)) or set(keys) != expected:
        raise RuntimeError(f"{family}: missing, duplicate or unexpected scenarios")
    for row in rows:
        value = metric(family, row)
        if not math.isfinite(value) or value <= 0:
            raise RuntimeError(f"{family}: invalid elapsed measurement")
        if family == "jit":
            if (row["status"] != "pass" or row["exact_retirement"] is not True
                    or row["iterations"] != iterations or row["retired"] != 6 * iterations + 1
                    or row["total_loads"] != 4 * iterations or row["requested_load_bytes"] != 15 * iterations
                    or row["widths"] != [1, 2, 4, 8] or row["native_arm64"] != native):
                raise RuntimeError("JIT workload or architectural retirement differs")
            if native and (row["native_steps"] != 6 * iterations or row["native_steps"] <= 0
                           or row["hits"] + row["callbacks"] != 4 * iterations):
                raise RuntimeError("JIT measurement did not execute the native read path")
        elif row["exact"] is not True or row["checksum"] != row["expected_checksum"]:
            raise RuntimeError(f"{family}: incorrect payload or digest")
        if family == "transport" and row["accounting"] != "off":
            raise RuntimeError("transport measurement unexpectedly includes asymmetric counters")
        if family == "gpu" and row["timed_write_commits"] != 0:
            raise RuntimeError("GPU resident read changed durable state")
        observable(family, row)  # Require every cross-build evidence field.


def medians(records):
    groups = defaultdict(list)
    for record in records:
        groups[(record["family"], record["variant"], case_key(record["family"], record["result"]))].append(record)
    result = []
    for (family, variant, key), group in sorted(groups.items()):
        values = [metric(family, item["result"]) for item in group]
        result.append({"family": family, "variant": variant, "case": case_description(family, key),
                       "samples": len(values), "median_ns": statistics.median(values),
                       "minimum_ns": min(values), "maximum_ns": max(values),
                       "unit": "ns_per_fixture" if family == "jit" else "ns_per_operation",
                       "paths": sorted({item["result"].get("path", "guest-scalar-read-callback") for item in group})})
    return result


def compare(records, family, before, after, name, repetitions, *, operations=None,
            before_enabled=None, after_enabled=None, isolated=True, description=""):
    runtime_pair = before_enabled is not None or after_enabled is not None
    sides = []
    for variant, enabled in ((before, before_enabled), (after, after_enabled)):
        selected = {}
        for record in records:
            row = record["result"]
            if record["family"] != family or record["variant"] != variant:
                continue
            if operations is not None and row["operation"] not in operations:
                continue
            if enabled is not None and row["enabled"] != enabled:
                continue
            key = (record["repetition"], case_key(family, row, runtime_pair))
            if key in selected:
                raise RuntimeError(name + ": duplicate paired measurement")
            selected[key] = row
        sides.append(selected)
    left, right = sides
    if not left or left.keys() != right.keys():
        raise RuntimeError(name + ": comparison workloads or repetitions differ")
    groups = defaultdict(list)
    for (repetition, key), old in left.items():
        new = right[(repetition, key)]
        if observable(family, old) != observable(family, new):
            raise RuntimeError(f"{name}: unequal digests/work for repetition {repetition}, {key}")
        groups[key].append((metric(family, old), metric(family, new), old, new))
    result = []
    for key, group in sorted(groups.items()):
        if len(group) != repetitions:
            raise RuntimeError(name + ": missing a paired repetition")
        old = statistics.median(pair[0] for pair in group)
        new = statistics.median(pair[1] for pair in group)
        result.append({"family": family, "comparison": name, "case": case_description(family, key),
                       "before": before, "after": after, "paired_samples": repetitions,
                       "before_median_ns": old, "after_median_ns": new,
                       "change_percent": 100 * (new / old - 1),
                       "paired_change_percent_median": statistics.median(100 * (p[1] / p[0] - 1) for p in group),
                       "equal_observable_digests_and_work": True, "isolated_active_policy": isolated,
                       "scope": description, "before_enabled": before_enabled, "after_enabled": after_enabled,
                       "before_paths": sorted({p[2].get("path", "guest-scalar-read-callback") for p in group}),
                       "after_paths": sorted({p[3].get("path", "guest-scalar-read-callback") for p in group})})
    return result


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--baseline", required=True, type=Path)
    parser.add_argument("--candidate", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--repetitions", type=int, default=6)
    parser.add_argument("--require-aarch64", action="store_true")
    parser.add_argument("--cxx", default=os.environ.get("CXX", "g++"))
    parser.add_argument("--smoke", action="store_true")
    args = parser.parse_args(argv)
    native = platform.machine().lower() in ("aarch64", "arm64")
    if args.require_aarch64 and not native:
        parser.error("--require-aarch64 requires a native ARM64 host")
    if not native and not args.smoke:
        parser.error("native JIT measurements require ARM64; use --smoke only for local validation")
    if not 1 <= args.repetitions <= 20 or (not args.smoke and args.repetitions < 3):
        parser.error("use 3..20 repetitions, or 1..20 for --smoke")
    base, candidate, out = args.baseline.resolve(), args.candidate.resolve(), args.output.resolve()
    if base == candidate or not base.is_dir() or not candidate.is_dir():
        parser.error("baseline and candidate must be distinct existing source trees")
    if not hasattr(os, "sched_getaffinity") or not hasattr(os, "sched_setaffinity"):
        parser.error("Linux CPU affinity is required")
    compiler = shlex.split(args.cxx)
    if not compiler:
        parser.error("empty compiler command")
    iterations, byte_budget = (64, 4096) if args.smoke else (50000, 32 * 1024 * 1024)
    out.mkdir(parents=True, exist_ok=True)
    binaries = out / "binaries"
    binaries.mkdir(exist_ok=True)
    original_affinity = sorted(os.sched_getaffinity(0))
    selected_cpu = original_affinity[0]
    manifest = {"schema": "alpha-read-fixes-benchmark-v1", "status": "running",
                "started_utc": datetime.now(timezone.utc).isoformat(), "platform": platform.platform(),
                "architecture": platform.machine(), "native_arm64": native, "smoke_only": args.smoke,
                "scope": "synthetic native host read/copy evidence; not Android/Windows or physical bandwidth",
                "repetitions": args.repetitions, "jit_iterations": iterations, "copy_byte_budget": byte_budget,
                "original_cpu_affinity": original_affinity, "measurement_cpu": selected_cpu,
                "common_flags": COMMON_FLAGS, "runner_sha256": sha256(__file__),
                "compiler_argv": compiler, "sources": {},
                "harnesses": {}, "commands": [], "variants": {},
                "ordering": "forward variant order on even rounds; reversed on odd rounds; no concurrent measurements",
                "notes": ["Negative change_percent is faster; no speed threshold controls success.",
                          "32-byte operands remain 32 bytes even in a 512-bit transport build.",
                          "Bulk RAM and bulk VRAM toggles are measured in separate executable variants.",
                          "Alpha real GpuVram has asymmetric Stats; its integration comparison is explicitly non-isolated."]}
    manifest_path = out / "manifest.json"
    records = []

    def save():
        write_json(manifest_path, manifest)

    def run(name, command, *, measured=False, timeout=600):
        argv = list(map(str, command))
        log = out / (name + ".log")
        print("START " + name, flush=True)
        started = time.monotonic()
        if measured:
            os.sched_setaffinity(0, {selected_cpu})
        try:
            with log.open("w", encoding="utf-8") as stream:
                proc = subprocess.run(argv, stdout=stream, stderr=subprocess.STDOUT, timeout=timeout,
                                      env={**os.environ, "LC_ALL": "C"})
        finally:
            if measured:
                os.sched_setaffinity(0, original_affinity)
        manifest["commands"].append({"name": name, "argv": argv, "returncode": proc.returncode,
                                     "elapsed_seconds": time.monotonic() - started,
                                     "cpu_affinity": [selected_cpu] if measured else original_affinity,
                                     "log": log.name, "log_sha256": sha256(log)})
        save()
        if proc.returncode:
            print(log.read_text(encoding="utf-8", errors="replace")[-12000:], flush=True)
            raise RuntimeError(f"{name} exited {proc.returncode}")
        print("PASS " + name, flush=True)
        return log

    def compile_variant(name, tree, harness, definitions, alpha=False):
        definitions = {**definitions, "TRANSPORT_BENCH_ALPHA": int(alpha)}
        flags = ["-D" + key + "=" + str(value) for key, value in definitions.items()]
        identity = manifest["sources"]["baseline_prime" if tree == base else "candidate_prime"]["commit"]
        flags.append('-DTRANSPORT_SOURCE_ID="' + (identity or "unversioned") + '"')
        command = [*compiler, *COMMON_FLAGS, *flags, *includes(tree), harness, "-pthread", "-lz", "-o", binaries / name]
        manifest["variants"][name] = {"tree": str(tree), "harness": str(harness), "definitions": definitions,
                                     "alpha_adapter": alpha}
        run("compile-" + name, command)
        manifest["variants"][name]["binary_sha256"] = sha256(binaries / name)
        save()

    try:
        compiler_info = subprocess.check_output([*compiler, "--version"], text=True)
        manifest["compiler_version"] = compiler_info
        (out / "compiler.txt").write_text(compiler_info, encoding="utf-8")
        for label, tree in (("baseline", base), ("candidate", candidate)):
            for component, relative in (("prime", "."), ("mundo_x", "deps/mundo-X"),
                                        ("qssd", "deps/Virtual-qSSD-"), ("gpu", "deps/GPU-VIRTUAL")):
                manifest["sources"][label + "_" + component] = git_state(tree / relative)
        harnesses = {"jit": candidate / "deps/mundo-X/pc-android/native/tests/x86_ether_compact_reads_test.cpp",
                     "transport": candidate / "tests/transport512_policy_benchmark.cpp",
                     "boundary": candidate / "tests/transport512_boundary_test.cpp",
                     "gpu_contract": candidate / "tests/gpu_vram_transport_contract_test.cpp",
                     "gpu": candidate / "tests/gpu_vram_bus512_benchmark.cpp"}
        manifest["harnesses"] = {name: {"path": str(path), "sha256": sha256(path)} for name, path in harnesses.items()}
        manifest["input_header_sha256"] = {
            label + "/" + relative: sha256(tree / relative)
            for label, tree in (("baseline", base), ("candidate", candidate)) for relative in (
                "src/vram_bus512.hpp", "src/graphics_memory.hpp",
                "deps/mundo-X/pc-android/native/ram_bus.hpp", "deps/mundo-X/pc-android/native/ether_state_ram.hpp",
                "deps/mundo-X/pc-android/native/memory_fabric.hpp", "deps/mundo-X/pc-android/native/x86_ether_arm64.inc",
                "deps/mundo-X/pc-android/native/x86_ether_arm64.hpp")}
        save()

        jit_variants = ("jit-alpha256", "jit-candidate256-probe0", "jit-candidate256-probe1")
        for name, tree, probe in ((jit_variants[0], base, 0), (jit_variants[1], candidate, 0),
                                  (jit_variants[2], candidate, 1)):
            compile_variant(name, tree, harnesses["jit"],
                            policy(bits=256, probe=probe, refinement=0 if tree == base else 1), tree == base)
            if native:
                log = run("contract-" + name, [binaries / name], measured=True)
                if "ETHER_COMPACT_JIT_PASS" not in log.read_text():
                    raise RuntimeError(name + ": native contract success marker absent")

        transport_specs = (
            ("transport-alpha256", base, policy(bits=256, refinement=0), True),
            ("transport-alpha512", base, policy(refinement=0), True),
            ("transport-candidate256", candidate, policy(bits=256), False),
            ("transport-candidate512-refine0", candidate, policy(refinement=0), False),
            ("transport-candidate512-refine1", candidate, policy(), False),
            ("transport-candidate512-ram-bulk1", candidate, policy(ram_bulk=1), False),
            ("transport-candidate512-vram-bulk1", candidate, policy(vram_bulk=1), False))
        for name, tree, definitions, alpha in transport_specs:
            compile_variant(name, tree, harnesses["transport"], definitions, alpha)
        for name, definitions in (("boundary512-refine0", policy(refinement=0)),
                                  ("boundary512-refine1", policy()),
                                  ("boundary512-bulk1", policy(ram_bulk=1, vram_bulk=1))):
            compile_variant(name, candidate, harnesses["boundary"], definitions)
            log = run("contract-" + name, [binaries / name], measured=True)
            if "TRANSPORT512_BOUNDARY_PASS" not in log.read_text():
                raise RuntimeError(name + ": boundary success marker absent")
        compile_variant("gpu-contract", candidate, harnesses["gpu_contract"], policy(bits=256, experimental=1))
        log = run("contract-gpu", [binaries / "gpu-contract"], measured=True)
        if "GPU_VRAM_TRANSPORT_CONTRACT_PASS" not in log.read_text() or "experimental_compiled=1" not in log.read_text():
            raise RuntimeError("experimental GpuVram contract was not executed")
        gpu_specs = (("gpu-alpha", base, policy(bits=256, refinement=0, experimental=1), True),
                     ("gpu-candidate-refine0", candidate, policy(bits=256, refinement=0, experimental=1), False),
                     ("gpu-candidate-refine1", candidate, policy(bits=256, experimental=1), False))
        for name, tree, definitions, alpha in gpu_specs:
            compile_variant(name, tree, harnesses["gpu"], definitions, alpha)

        families = (("jit", jit_variants), ("transport", tuple(spec[0] for spec in transport_specs)),
                    ("gpu", tuple(spec[0] for spec in gpu_specs)))
        with (out / "measurements.jsonl").open("w", encoding="utf-8") as raw:
            for repetition in range(args.repetitions):
                for family, variants in families:
                    order = variants if repetition % 2 == 0 else tuple(reversed(variants))
                    for variant in order:
                        command = [binaries / variant]
                        if family == "jit":
                            command += ["--benchmark" if native else "--validate-fixture",
                                        "--iterations", iterations, "--samples", 1]
                        else:
                            command += ["--trial", repetition, "--byte-budget", byte_budget]
                            if family == "transport":
                                command += ["--slots", 16]
                        log = run(f"measure-{family}-{repetition:02d}-{variant}", command, measured=True)
                        rows = [json.loads(line) for line in log.read_text().splitlines() if line.startswith("{")]
                        validate_rows(family, rows, native, iterations)
                        for row in rows:
                            record = {"family": family, "variant": variant, "repetition": repetition,
                                      "smoke_only": args.smoke, "result": row}
                            records.append(record)
                            raw.write(json.dumps(record, sort_keys=True) + "\n")
                        raw.flush()

        summaries = []
        def add(family, before, after, name, **kw):
            summaries.extend(compare(records, family, before, after, name, args.repetitions, **kw))
        add("jit", jit_variants[0], jit_variants[1], "alpha-vs-disabled-probe-control")
        add("jit", jit_variants[1], jit_variants[2], "unified-probe-only")
        add("jit", jit_variants[0], jit_variants[2], "alpha-vs-unified-probe")
        ram_ops = ("ram-copy", "ram-xor")
        add("transport", "transport-alpha256", "transport-alpha512", "alpha-width-256-to-512", operations=ram_ops)
        add("transport", "transport-alpha256", "transport-candidate256", "unchanged-256-control", operations=ram_ops)
        add("transport", "transport-alpha512", "transport-candidate512-refine0", "alpha-policy-control",
            operations=("ram-copy", "ram-xor", "vram-copy"))
        add("transport", "transport-candidate256", "transport-candidate512-refine1", "candidate-width-256-to-512", operations=ram_ops)
        add("transport", "transport-candidate512-refine0", "transport-candidate512-refine1", "bounded-policy-only",
            operations=("ram-copy", "ram-xor", "vram-copy"),
            description="Only the active operation's bounded payload policy changes; no Stats on either side.")
        add("transport", "transport-candidate512-refine1", "transport-candidate512-ram-bulk1", "ram-bulk-only", operations=("ram-copy",))
        add("transport", "transport-candidate512-refine1", "transport-candidate512-vram-bulk1", "vram-bulk-only", operations=("vram-copy",))
        add("gpu", "gpu-alpha", "gpu-candidate-refine0", "real-gpu-accounting-integration", isolated=False,
            description="Alpha OFF omits Stats and uses memcpy; candidate OFF uses matched Stats and memmove. Integration comparison, not bus-width attribution.")
        add("gpu", "gpu-candidate-refine0", "gpu-candidate-refine1", "real-gpu-bounded-policy-only")
        add("gpu", "gpu-candidate-refine1", "gpu-candidate-refine1", "real-gpu-runtime-policy-only",
            before_enabled=False, after_enabled=True,
            description="Same executable and matched Stats; runtime payload selection changes.")
        write_json(out / "medians.json", medians(records))
        write_json(out / "comparisons.json", summaries)
        for name, path in harnesses.items():
            if sha256(path) != manifest["harnesses"][name]["sha256"]:
                raise RuntimeError("harness changed during the run: " + name)
        manifest["status"] = "smoke-pass" if args.smoke else "pass"
        manifest["rows"] = len(records)
        manifest["comparison_cases"] = len(summaries)
        manifest["completed_utc"] = datetime.now(timezone.utc).isoformat()
        manifest["outputs_sha256"] = {name: sha256(out / name) for name in (
            "measurements.jsonl", "medians.json", "comparisons.json")}
        save()
        for summary in summaries:
            print("BENCH_COMPARISON " + json.dumps(summary, sort_keys=True), flush=True)
        print("ALPHA_READ_FIX_BENCH_PASS " + json.dumps({"native_arm64": native,
              "smoke_only": args.smoke, "rows": len(records), "comparisons": len(summaries),
              "repetitions": args.repetitions, "output": str(out)}, sort_keys=True), flush=True)
        return 0
    except Exception as error:
        manifest["status"] = "failed"
        manifest["error"] = str(error)
        manifest["completed_utc"] = datetime.now(timezone.utc).isoformat()
        save()
        print("ALPHA_READ_FIX_BENCH_FAILED: " + str(error), file=sys.stderr, flush=True)
        return 1


if __name__ == "__main__":
    sys.exit(main())
