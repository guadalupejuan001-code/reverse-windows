#!/usr/bin/env python3
"""Compare variable MemoryFabric reads against an exact source snapshot."""
import argparse
import collections
import datetime
import hashlib
import json
import os
from pathlib import Path
import platform
import random
import shutil
import statistics
import subprocess
import time

HERE = Path(__file__).resolve().parent
FIXTURES = ("dense", "zero_plain", "seeded_plain", "zero_packed8", "seeded_packed8",
            "zero_spread16", "seeded_spread16")
PRINCIPAL = (8, 16, 32, 64, 128, 256, 4096)
EXTRAS = (1, 2, 4, 17, 33, 65, 129)
ORDER_SEED = 3276416


def case_matrix(profile):
    if profile == "smoke":
        cases = [(fixture, size, 0) for fixture in ("zero_packed8", "seeded_packed8", "dense")
                 for size in (8, 16, 32, 64, 256, 4096)]
        cases += [(fixture, size, 0) for fixture in ("zero_spread16", "seeded_spread16")
                  for size in (256, 4096)]
        return cases
    if profile == "full":
        return [(fixture, size, offset) for fixture in FIXTURES
                for size in sorted(PRINCIPAL + EXTRAS) for offset in (0, 3, 7)]
    cases = [(fixture, size, 0) for fixture in FIXTURES for size in PRINCIPAL]
    cases += [(fixture, size, 0) for fixture in ("zero_packed8", "seeded_packed8") for size in EXTRAS]
    cases += [(fixture, size, offset) for fixture in ("zero_packed8", "seeded_packed8", "dense")
              for size in (8, 32, 128, 4096) for offset in (3, 7)]
    return cases


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def source_snapshot(root):
    """Hash every local header that could participate in this header-only build."""
    suffixes = {".h", ".hpp", ".inc", ".ipp", ".tpp", ".def"}
    files = sorted(p for sub in ("pc-android/native", "native/include")
                   for p in (root / sub).rglob("*") if p.is_file() and p.suffix in suffixes)
    return {str(path.relative_to(root)): sha(path) for path in files}


def git_state(root):
    head = subprocess.run(["git", "-C", str(root), "rev-parse", "HEAD"], capture_output=True, text=True)
    diff = subprocess.run(["git", "-C", str(root), "diff", "HEAD"], capture_output=True)
    return {"head": head.stdout.strip() if head.returncode == 0 else None,
            "tracked_dirty": bool(diff.stdout), "tracked_diff_sha256": hashlib.sha256(diff.stdout).hexdigest()}


def iteration_count(size, override):
    return override if override is not None else 200000 if size <= 32 else 100000 if size <= 256 else 50000


def stats(values):
    middle = statistics.median(values)
    return {"min": min(values), "median": middle, "max": max(values),
            "median_absolute_deviation": statistics.median(abs(x - middle) for x in values)}


def summarize(rows):
    groups = collections.defaultdict(list)
    for row in rows:
        groups[(row["variant"], row["fixture"], row["request_bytes"], row["source_offset"])].append(row)
    metrics = ("ns_per_operation", "effective_MiB_per_second", "latency_mean_ns", "latency_p50_ns",
               "latency_p95_ns", "latency_p99_ns", "clock_pair_p50_ns", "payload_before_bytes",
               "payload_after_bytes", "metadata_before_bytes", "metadata_after_bytes",
               "rss_before_fixture_bytes", "rss_before_measurements_bytes", "rss_after_measurements_bytes",
               "process_peak_rss_bytes")
    output = []
    for key, values in sorted(groups.items()):
        row = dict(zip(("variant", "fixture", "request_bytes", "source_offset"), key))
        row.update(repetitions=len(values), iterations=values[0]["iterations"],
                   logical_bytes=values[0]["logical_bytes"], active_pages=values[0]["active_pages"],
                   workload_seed=values[0]["workload_seed"], checksum=values[0]["checksum"],
                   latency_checksum=values[0]["latency_checksum"], verified=all(x["verified"] for x in values))
        for metric in metrics:
            row[metric] = stats([x[metric] for x in values])
        output.append(row)
    return output


def comparisons(summary, rows):
    indexed = {(x["variant"], x["fixture"], x["request_bytes"], x["source_offset"]): x for x in summary}
    samples = {(x["variant"], x["fixture"], x["request_bytes"], x["source_offset"], x["repetition"]): x for x in rows}
    result = []
    for key, candidate in indexed.items():
        if key[0] == "baseline":
            continue
        baseline = indexed.get(("baseline",) + key[1:])
        if not baseline:
            continue
        ratio = baseline["ns_per_operation"]["median"] / candidate["ns_per_operation"]["median"]
        paired_ratios = []
        for repeat in range(1, candidate["repetitions"] + 1):
            before = samples.get(("baseline",) + key[1:] + (repeat,))
            after = samples.get(key + (repeat,))
            if before and after:
                paired_ratios.append(before["ns_per_operation"] / after["ns_per_operation"])
        result.append({"variant": key[0], "fixture": key[1], "request_bytes": key[2], "source_offset": key[3],
                       "ratio_baseline_over_candidate_medians": ratio,
                       "candidate_time_change_percent": (1 / ratio - 1) * 100,
                       "paired_ratios": stats(paired_ratios) if paired_ratios else None,
                       "baseline_ns": baseline["ns_per_operation"], "candidate_ns": candidate["ns_per_operation"],
                       "ranges_overlap": baseline["ns_per_operation"]["min"] <= candidate["ns_per_operation"]["max"] and
                           candidate["ns_per_operation"]["min"] <= baseline["ns_per_operation"]["max"],
                       "interpretation": "measured synthetic QRAM reads only; no Windows/Android speedup inferred"})
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--candidate-root", type=Path, default=HERE / "../../deps/mundo-X")
    parser.add_argument("--baseline-root", type=Path, required=True)
    parser.add_argument("--build-dir", type=Path, default=HERE / "build")
    parser.add_argument("--out", type=Path, default=HERE / "results")
    parser.add_argument("--compiler", default="g++")
    parser.add_argument("--profile", choices=("smoke", "core", "full"), default="core")
    parser.add_argument("--variants", default="baseline,candidate",
                        help="Comma-separated baseline(macro0),candidate(macro1),stable(current source,macro0)")
    parser.add_argument("--repetitions", type=int, default=5)
    parser.add_argument("--iterations", type=int, help="Override adaptive 200k/100k/50k operations per request size")
    parser.add_argument("--latency-samples", type=int, default=2048)
    parser.add_argument("--pages", type=int, default=256)
    parser.add_argument("--cpu", type=int, help="One permitted CPU; default first CPU in inherited affinity mask")
    parser.add_argument("--no-pin", action="store_true")
    parser.add_argument("--order-seed", type=int, default=ORDER_SEED)
    parser.add_argument("--skip-build", action="store_true")
    parser.add_argument("--build-only", action="store_true")
    args = parser.parse_args()
    variants = args.variants.split(",")
    if len(variants) != len(set(variants)) or any(x not in ("baseline", "candidate", "stable") for x in variants):
        parser.error("--variants must contain baseline, candidate and/or stable once each")
    if (args.repetitions < 1 or (args.iterations is not None and not 1 <= args.iterations <= 100000000) or
            not 1 <= args.latency_samples <= 65536 or not 2 <= args.pages <= 512 or args.pages & (args.pages - 1)):
        parser.error("invalid repetitions/iterations/sample count or pages (power of two,2..512)")
    if args.cpu is not None and args.no_pin:
        parser.error("--cpu and --no-pin cannot be combined")
    roots = {"baseline": args.baseline_root.resolve(), "candidate": args.candidate_root.resolve(),
             "stable": args.candidate_root.resolve()}
    for root in roots.values():
        if not (root / "pc-android/native/memory_fabric.hpp").is_file():
            parser.error(f"MemoryFabric not found under {root}")
    out, build = args.out.resolve(), args.build_dir.resolve()
    if (out / "raw.jsonl").exists():
        parser.error("output contains raw.jsonl; choose another output directory")
    out.mkdir(parents=True, exist_ok=True)
    build.mkdir(parents=True, exist_ok=True)
    affinity = sorted(os.sched_getaffinity(0)) if hasattr(os, "sched_getaffinity") else []
    cpu = args.cpu if args.cpu is not None else affinity[0] if affinity else None
    if args.cpu is not None and args.cpu not in affinity:
        parser.error("requested CPU is outside inherited affinity mask")
    cpus = affinity if args.no_pin else [cpu] if cpu is not None else []
    version = subprocess.run([args.compiler, "--version"], text=True, capture_output=True, check=True).stdout
    compiler_path = shutil.which(args.compiler)
    compiler = {"argument": args.compiler, "resolved_path": compiler_path, "version": version,
                "executable_sha256": sha(Path(compiler_path)) if compiler_path else None}
    source_snapshots = {variant: source_snapshot(root) for variant, root in roots.items()}
    benchmark_hash = sha(HERE / "ram_reads_bench.cpp")
    runner_hash = sha(Path(__file__))

    def source_gate(stage):
        unchanged = (all(source_snapshot(root) == source_snapshots[variant] for variant, root in roots.items()) and
                     sha(HERE / "ram_reads_bench.cpp") == benchmark_hash and sha(Path(__file__)) == runner_hash)
        (out / "source_gate.json").write_text(json.dumps({"stage": stage, "unchanged": unchanged,
            "checked_at_utc": datetime.datetime.now(datetime.timezone.utc).isoformat()}, indent=2) + "\n")
        if not unchanged:
            raise RuntimeError("source/benchmark/runner changed during this run; results cannot describe one fixed candidate")

    compile_commands = []
    manifests = {}
    for variant in variants:
        root = roots[variant]
        command = [args.compiler, "-std=c++17", "-O3", "-DNDEBUG", "-frounding-math", "-pthread",
                   "-DMUNDO_X_PC_STATE_RAM=1", "-DMUNDO_X_RAM_BUS_BITS=256",
                   f"-DMUNDO_X_EXPERIMENTAL_RAM_READ_SPANS={1 if variant == 'candidate' else 0}",
                   "-I", str(root / "pc-android/native"),
                   "-I", str(root / "native/include"), str(HERE / "ram_reads_bench.cpp"), "-lz", "-o",
                   str(build / ("ram_reads_" + variant))]
        compile_commands.append({"directory": str(HERE), "arguments": command,
                                 "file": str(HERE / "ram_reads_bench.cpp"), "output": command[-1]})
        manifest_file = build / ("ram_reads_" + variant + ".manifest.json")
        expected_manifest = {"schema": "reverse-ram-reads-build-v1", "variant": variant,
                             "compiler": compiler, "arguments": command,
                             "source_root": str(root), "source_sha256": source_snapshots[variant],
                             "benchmark_sha256": benchmark_hash}
        if not args.skip_build:
            print(f"Building {variant}", flush=True)
            with (out / "build.log").open("a") as log:
                log.write("COMMAND " + json.dumps(command) + "\n")
                log.flush()
                subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, check=True)
            source_gate("after-compile-" + variant)
            manifest = dict(expected_manifest, executable_sha256=sha(Path(command[-1])),
                            built_at_utc=datetime.datetime.now(datetime.timezone.utc).isoformat())
            manifest_file.write_text(json.dumps(manifest, indent=2) + "\n")
        else:
            if not manifest_file.is_file():
                raise RuntimeError(f"--skip-build requires {manifest_file}; rebuild once to record provenance")
            manifest = json.loads(manifest_file.read_text())
            if any(manifest.get(key) != value for key, value in expected_manifest.items()):
                raise RuntimeError(f"--skip-build refused stale sources/compiler/arguments for {variant}; rebuild")
            if not Path(command[-1]).is_file() or sha(Path(command[-1])) != manifest.get("executable_sha256"):
                raise RuntimeError(f"--skip-build refused missing/changed executable for {variant}; rebuild")
        manifests[variant] = manifest
    (out / "compile_commands.json").write_text(json.dumps(compile_commands, indent=2) + "\n")
    (out / "build_manifests.json").write_text(json.dumps(manifests, indent=2) + "\n")
    if "baseline" in manifests and "stable" in manifests:
        stable_check = {"baseline_executable_sha256": manifests["baseline"]["executable_sha256"],
                        "stable_executable_sha256": manifests["stable"]["executable_sha256"],
                        "byte_identical": manifests["baseline"]["executable_sha256"] == manifests["stable"]["executable_sha256"],
                        "meaning": "SHA-256 equality verifies the complete compiled binary, not a timing inference"}
        (out / "stable_binary_comparison.json").write_text(json.dumps(stable_check, indent=2) + "\n")
        print(f"Stable/default binary byte-identical to baseline: {stable_check['byte_identical']}", flush=True)
    source_gate("before-measurements")
    if args.build_only:
        print(f"Build complete: {build}", flush=True)
        return
    cases = case_matrix(args.profile)
    source_hashes = {}
    for variant, root in roots.items():
        source_hashes[variant] = {name: sha(root / "pc-android/native" / name) for name in
                                  ("memory_fabric.hpp", "ether_state_ram.hpp", "ram_bus.hpp", "ether_coordinate_field.hpp")}
    environment = {"started_at_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(),
                   "platform": platform.platform(), "architecture": platform.machine(), "cpu_count": os.cpu_count(),
                   "available_affinity": affinity, "process_cpu_affinity": cpus, "compiler": args.compiler,
                   "compiler_version": version, "source_roots": {k: str(v) for k, v in roots.items()},
                   "candidate_git": git_state(roots["candidate"]), "source_sha256": source_hashes,
                   "all_header_sha256": source_snapshots,
                   "benchmark_sha256": benchmark_hash, "runner_sha256": runner_hash,
                   "executable_sha256": {v: sha(build / ("ram_reads_" + v)) for v in variants},
                   "profile": args.profile, "case_count": len(cases), "repetitions": args.repetitions,
                   "variants": variants, "order_seed": args.order_seed, "active_pages": args.pages,
                   "latency_samples": args.latency_samples,
                   "adaptive_iterations": {str(n): iteration_count(n, args.iterations) for n in sorted({x[1] for x in cases})},
                   "notes": ["Real QRAM authority with 64 GiB logical RAM, no backing; no Windows boot timing.",
                             "Each case runs in its own process on one CPU unless --no-pin is explicit.",
                             "Compact seeded fixtures use zero_prefix=0 and field_writes=true; no dense pages allowed.",
                             "Throughput includes address generation, sparse checksum and compiler memory barrier; no clock per operation.",
                             "Latency uses individual raw clock pairs; p50/p95/p99 include timer overhead.",
                             "Full scalar byte oracle checks every possible source range before timing.",
                             "Baseline/candidate run consecutively per case/repetition in randomized order; cases are shuffled reproducibly.",
                             "Build manifests bind compiler arguments, compiler identity, all local headers, benchmark source and executable hash.",
                             "The candidate alone enables MUNDO_X_EXPERIMENTAL_RAM_READ_SPANS; baseline and stable compile macro0.",
                             "A final gate rejects results if any relevant source changed while measurements ran.",
                             "RSS includes independent oracle, process and latency vector, not only QRAM payload."]}
    for name in ("/proc/cpuinfo", "/sys/fs/cgroup/cpu.max", "/sys/fs/cgroup/memory.max"):
        if Path(name).exists():
            environment[name] = Path(name).read_text().split("\n\n")[0]
    (out / "environment.json").write_text(json.dumps(environment, indent=2) + "\n")
    rng, rows, checksums = random.Random(args.order_seed), [], {}
    sequence = 0
    with (out / "raw.jsonl").open("w") as raw, (out / "commands.jsonl").open("w") as commands:
        for repeat in range(1, args.repetitions + 1):
            trial_order = list(cases)
            rng.shuffle(trial_order)
            group_start = time.monotonic()
            print(f"repeat={repeat}/{args.repetitions} starting {len(trial_order)} randomized case pairs", flush=True)
            for fixture, size, offset in trial_order:
                order = list(variants)
                rng.shuffle(order)
                for variant in order:
                    iterations = iteration_count(size, args.iterations)
                    command = [str(build / ("ram_reads_" + variant)), "--fixture", fixture, "--bytes", str(size),
                               "--offset", str(offset), "--pages", str(args.pages), "--iterations", str(iterations),
                               "--latency-samples", str(args.latency_samples)]
                    setup = (lambda: os.sched_setaffinity(0, cpus)) if cpus and not args.no_pin else None
                    commands.write(json.dumps({"sequence": sequence, "variant": variant, "repetition": repeat,
                                               "arguments": command, "process_cpu_affinity": cpus}) + "\n")
                    commands.flush()
                    started = time.monotonic()
                    process = subprocess.run(command, text=True, capture_output=True, preexec_fn=setup)
                    if process.returncode:
                        (out / "failure.log").write_text(json.dumps(command) + "\n" + process.stdout + process.stderr)
                        raise RuntimeError("benchmark failed; see failure.log")
                    lines = process.stdout.splitlines()
                    if len(lines) != 1:
                        raise RuntimeError("expected exactly one JSON result per process")
                    row = json.loads(lines[0])
                    if (row.get("schema") != "reverse-ram-reads-bench-v1" or not row.get("verified") or
                            row["fixture"] != fixture or row["request_bytes"] != size or row["source_offset"] != offset or
                            row["iterations"] != iterations or row["active_pages"] != args.pages or
                            row["latency_samples"] != args.latency_samples or row["transport_bits"] != 256 or
                            row["experimental_read_spans"] != (variant == "candidate") or
                            row["logical_bytes"] != 64 << 30 or row["has_page_backing"] or row["spilled_pages"] or
                            row["backing_reads"] or row["backing_writes"] or
                            row["payload_before_bytes"] != row["payload_after_bytes"] or
                            row["metadata_before_bytes"] != row["metadata_after_bytes"] or
                            (fixture != "dense" and row["dense_pages"]) or
                            (fixture.startswith("seeded_") and (not row["generated_background"] or row["seeded_zero_prefix_bytes"]))):
                        raise RuntimeError("workload/capacity/no-spill/generated-rule contract mismatch")
                    key = (fixture, size, offset, iterations, args.latency_samples, row["workload_seed"])
                    digest = (row["checksum"], row["latency_checksum"])
                    if checksums.setdefault(key, digest) != digest:
                        raise RuntimeError("checksum differs across source variants/repetitions")
                    row.update(variant=variant, repetition=repeat, sequence=sequence,
                               process_cpu_affinity=cpus, process_elapsed_seconds=time.monotonic() - started)
                    rows.append(row)
                    raw.write(json.dumps(row, separators=(",", ":")) + "\n")
                    raw.flush()
                    sequence += 1
            print(f"repeat={repeat}/{args.repetitions} verified={len(trial_order)*len(variants)} "
                  f"seconds={time.monotonic()-group_start:.2f}", flush=True)
    source_gate("after-measurements")
    summary = summarize(rows)
    (out / "summary.json").write_text(json.dumps(summary, indent=2) + "\n")
    (out / "comparisons.json").write_text(json.dumps(comparisons(summary, rows), indent=2) + "\n")
    environment["finished_at_utc"] = datetime.datetime.now(datetime.timezone.utc).isoformat()
    environment["verified_measurements"] = len(rows)
    (out / "environment.json").write_text(json.dumps(environment, indent=2) + "\n")
    print(f"PASS: {len(rows)} verified rows, {len(summary)} summary groups; {out}", flush=True)


if __name__ == "__main__":
    main()
