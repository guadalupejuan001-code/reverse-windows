#!/usr/bin/env python3
"""Build, verify and measure real QRAM; standard-library-only reproducible runner."""
import argparse
import collections
import concurrent.futures
import datetime
import hashlib
import json
import os
from pathlib import Path
import platform
import random
import statistics
import subprocess
import time

HERE = Path(__file__).resolve().parent
SCENARIOS = ("dense_read", "dense_write", "dense_roundtrip", "random_read", "latency",
             "compact_read", "compact_write", "seeded_read", "parallel_read", "contended")
MODES = ("same_api", "api_granularity")
ORDER_SEED = 25664128


def checked(command, log, *, cwd=None):
    with log.open("a") as output:
        output.write("COMMAND " + json.dumps([str(x) for x in command]) + "\n")
        output.flush()
        subprocess.run([str(x) for x in command], cwd=cwd, stdout=output,
                       stderr=subprocess.STDOUT, check=True)


def revision(path):
    proc = subprocess.run(["git", "-C", str(path), "rev-parse", "HEAD"],
                          text=True, capture_output=True)
    diff = subprocess.run(["git", "-C", str(path), "diff", "HEAD"], capture_output=True)
    return {"head": proc.stdout.strip() if proc.returncode == 0 else None,
            "tracked_diff_sha256": hashlib.sha256(diff.stdout).hexdigest(),
            "tracked_dirty": bool(diff.stdout)}


def direct_build_commands(build, mundo, baseline, compiler):
    """Match CMake's Release targets without depending on CMake being installed."""
    definitions = []
    for width in (64, 128, 256):
        for kind in ("test", "bench"):
            definitions.append((f"ram_bus_{kind}_{width}", f"ram_bus_{kind}.cpp", width, mundo))
    # The original header predates the new template test API. As with CMake,
    # the original source is an optional benchmark baseline, not a new test target.
    if baseline:
        definitions.append(("ram_bus_bench_baseline256", "ram_bus_bench.cpp", 256, baseline))
    commands = []
    for target, source, width, root in definitions:
        arguments = [compiler, "-std=c++17", "-O3", "-DNDEBUG", "-frounding-math", "-pthread",
                     "-DMUNDO_X_PC_STATE_RAM=1", f"-DMUNDO_X_RAM_BUS_BITS={width}",
                     "-I", str(root / "pc-android/native"), "-I", str(root / "native/include"),
                     str(HERE / source), "-lz", "-o", str(build / target)]
        commands.append({"directory": str(HERE), "file": str(HERE / source),
                         "output": str(build / target), "arguments": arguments})
    return commands


def build_direct(commands, build, out, jobs):
    build.mkdir(parents=True, exist_ok=True)
    (build / "compile_commands.json").write_text(json.dumps(commands, indent=2) + "\n")
    print(f"Building {len(commands)} targets directly ({jobs} compiler jobs)", flush=True)
    logs = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as executor:
        pending = []
        for command in commands:
            log = out / (Path(command["output"]).name + ".compile.log")
            logs.append(log)
            pending.append(executor.submit(checked, command["arguments"], log, cwd=HERE))
        failures = []
        for job in pending:
            try:
                job.result()
            except Exception as error:
                failures.append(error)
    with (out / "build.log").open("w") as combined:
        for log in logs:
            combined.write(log.read_text())
    if failures:
        raise RuntimeError(f"{len(failures)} compilation(s) failed; see build.log") from failures[0]


def checked_row(row, variant, mode, scenario, threads, iterations):
    """Reject mislabeled binaries, lost work or accidental backing use."""
    width = 256 if variant == "baseline256" else int(variant)
    if (row.get("schema") != "reverse-ram-bus-bench-v1" or not row.get("verified") or
            row["logical_bytes"] != 64 << 30 or row["scenario"] != scenario or
            row["comparison"] != mode or row["threads"] != threads or
            row["transport_bits"] != width or row["operations"] != threads * iterations or
            row["api_granule_bytes"] != (32 if mode == "same_api" else width // 8) or
            row["has_page_backing"] or row["spilled_pages"] or row["backing_reads"] or
            row["backing_writes"] or not row.get("seed") or not row.get("checksum")):
        raise RuntimeError("benchmark result violated workload, width, checksum or no-spill contract")


def summarize(rows):
    grouped = collections.defaultdict(list)
    for row in rows:
        key = (row["variant"], row["comparison"], row["scenario"], row["threads"])
        grouped[key].append(row)
    output = []
    metrics = ("ns_per_operation", "effective_MiB_per_second", "latency_p50_ns",
               "latency_p95_ns", "latency_p99_ns", "clock_pair_p50_ns",
               "contended_fraction", "lock_acquire_mean_ns", "lock_acquire_p95_ns",
               "lock_acquire_p99_ns", "blocked_wait_mean_contended_ns", "resident_payload_bytes", "metadata_bytes",
               "rss_current_bytes", "process_peak_rss_bytes")
    for key, samples in sorted(grouped.items()):
        item = dict(zip(("variant", "comparison", "scenario", "threads"), key))
        item["repetitions"] = len(samples)
        for metric in metrics:
            values = [s[metric] for s in samples]
            median = statistics.median(values)
            item[metric] = {"median": median, "min": min(values), "max": max(values),
                            "median_absolute_deviation": statistics.median(abs(x-median) for x in values)}
        item["logical_bytes"] = samples[0]["logical_bytes"]
        item["api_granule_bytes"] = samples[0]["api_granule_bytes"]
        item["workload_seed"] = samples[0]["workload_seed"]
        item["iterations_per_worker_actual"] = samples[0]["iterations_per_worker_actual"]
        item["operations"] = samples[0]["operations"]
        item["bytes_per_operation"] = samples[0]["bytes_per_operation"]
        item["checksum"] = samples[0]["checksum"]
        item["verified"] = all(s["verified"] and not s["has_page_backing"] and
                               not s["spilled_pages"] and not s["backing_reads"] and
                               not s["backing_writes"] for s in samples)
        output.append(item)
    return output


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, default=HERE / "build")
    parser.add_argument("--out", type=Path, default=HERE / "results")
    parser.add_argument("--mundo-x-root", type=Path, default=HERE / "../../deps/mundo-X")
    parser.add_argument("--baseline-root", type=Path)
    parser.add_argument("--build-system", choices=("direct", "cmake"), default="direct")
    parser.add_argument("--compiler", default="g++", help="C++ compiler executable (default: g++)")
    parser.add_argument("--repetitions", type=int, default=5)
    parser.add_argument("--iterations", type=int, default=500000,
                        help="Operations per worker for throughput scenarios (default: 500000)")
    parser.add_argument("--contention-iterations", type=int, default=50000,
                        help="RMW operations per worker for contended scenario (default: 50000)")
    parser.add_argument("--latency-iterations", type=int, default=100000,
                        help="Dependent reads for latency scenario (default: 100000)")
    parser.add_argument("--threads", default="1,2,4,8")
    parser.add_argument("--cpu-list", help="Comma-separated CPU IDs within the inherited affinity mask; use first N per trial")
    parser.add_argument("--jobs", type=int, default=2)
    parser.add_argument("--skip-build", action="store_true")
    parser.add_argument("--no-pin", action="store_true", help="Leave process CPU affinity unchanged")
    args = parser.parse_args()
    try:
        threads = sorted(set(int(t) for t in args.threads.split(",")))
    except ValueError:
        parser.error("--threads must contain comma-separated integers")
    if (args.repetitions < 1 or min(args.iterations, args.contention_iterations, args.latency_iterations) < 1 or
            max(args.iterations, args.contention_iterations, args.latency_iterations) > 100000000 or
            not threads or min(threads) < 1 or max(threads) > 64 or args.jobs < 1):
        parser.error("positive repetitions/jobs, iterations 1..100000000 and worker counts 1..64 required")
    if args.cpu_list and args.no_pin:
        parser.error("--cpu-list and --no-pin cannot be combined")
    build, out, mundo = (p.resolve() for p in (args.build_dir, args.out, args.mundo_x_root))
    out.mkdir(parents=True, exist_ok=True)
    if (out / "raw.jsonl").exists():
        parser.error("output already contains raw.jsonl; choose a new --out to preserve previous evidence")
    baseline = args.baseline_root.resolve() if args.baseline_root else None
    for root in (mundo, baseline):
        if root and not (root / "pc-android/native/memory_fabric.hpp").is_file():
            parser.error(f"MemoryFabric not found under {root}")
    affinity = sorted(os.sched_getaffinity(0)) if hasattr(os, "sched_getaffinity") else []
    selected_affinity = affinity
    if args.cpu_list:
        try:
            selected_affinity = sorted(set(int(cpu) for cpu in args.cpu_list.split(",")))
        except ValueError:
            parser.error("--cpu-list must contain comma-separated CPU IDs")
        if not selected_affinity or not set(selected_affinity).issubset(affinity):
            parser.error("--cpu-list must be a nonempty subset of the inherited CPU affinity mask")
    if selected_affinity and max(threads) > len(selected_affinity):
        print(f"WARNING: {max(threads)} workers on {len(selected_affinity)} selected CPUs", flush=True)
    compiler_version = subprocess.run([args.compiler, "--version"], text=True, capture_output=True, check=True).stdout
    started_at = datetime.datetime.now(datetime.timezone.utc).isoformat()
    command = ["cmake", "-S", HERE, "-B", build, "-DCMAKE_BUILD_TYPE=Release",
               "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON", f"-DRAM_BUS_MUNDO_X_ROOT={mundo}",
               f"-DRAM_BUS_BASELINE_ROOT={baseline or ''}", f"-DCMAKE_CXX_COMPILER={args.compiler}"]
    if not args.skip_build:
        if args.build_system == "direct":
            build_direct(direct_build_commands(build, mundo, baseline, args.compiler), build, out, args.jobs)
        else:
            checked(command, out / "build.log")
            checked(["cmake", "--build", build, "-j", str(args.jobs)], out / "build.log")
    if args.build_system == "direct":
        for width in (64, 128, 256):
            checked([build / f"ram_bus_test_{width}"], out / "correctness.log")
    else:
        checked(["ctest", "--test-dir", build, "--output-on-failure"], out / "correctness.log")
    print("Verified correctness at 64/128/256 bits; starting independent benchmark processes", flush=True)
    files = [mundo / "pc-android/native" / name for name in
             ("ram_bus.hpp", "memory_fabric.hpp", "ether_state_ram.hpp")]
    files += [HERE / "ram_bus_bench.cpp", HERE / "ram_bus_test.cpp", Path(__file__)]
    if baseline:
        files += [baseline / "pc-android/native" / name for name in
                  ("ram_bus.hpp", "memory_fabric.hpp", "ether_state_ram.hpp")]
    variants = ["64", "128", "256"] + (["baseline256"] if baseline else [])
    environment = {"started_at_utc": started_at,
        "platform": platform.platform(), "architecture": platform.machine(),
        "cpu_count": os.cpu_count(), "available_affinity": affinity,
        "selected_affinity": selected_affinity,
        "pin_process_to_first_n_permitted_cpus": not args.no_pin,
        "iterations_per_worker": args.iterations, "repetitions": args.repetitions,
        "contention_iterations_per_worker": args.contention_iterations,
        "latency_iterations": args.latency_iterations,
        "worker_counts": sorted(set([1] + threads)), "order_seed": ORDER_SEED,
        "build_system": args.build_system, "compiler": args.compiler, "compiler_version": compiler_version,
        "skip_build": args.skip_build, "jobs": args.jobs,
        "prime": revision(HERE.parent.parent), "mundo_x": revision(mundo),
        "baseline_root": str(baseline) if baseline else None,
        "source_sha256": {str(p): hashlib.sha256(p.read_bytes()).hexdigest() for p in files},
        "executable_sha256": {variant: hashlib.sha256((build / ("ram_bus_bench_" + variant)).read_bytes()).hexdigest()
                              for variant in variants},
        "notes": ["Synthetic MemoryFabric/QRAM workload; not a Windows boot measurement.",
                  "Timing/throughput of contended scenario includes clock and try_lock instrumentation.",
                  "Latency percentiles are raw and include timer overhead; no subtraction.",
                  "Each scenario/comparison/thread-count trial runs in its own process; RSS includes its fixture and measurement buffers.",
                  "Variant order and trial order within each variant are randomized reproducibly.",
                  "One-worker trials cover all ten scenarios; higher worker counts cover stable reads and contended RMW only.",
                  "CPU pinning restricts the whole process to the first N selected permitted CPUs, not each individual worker."]}
    for path in ("/proc/cpuinfo", "/sys/fs/cgroup/cpu.max", "/sys/fs/cgroup/memory.max"):
        if Path(path).exists():
            environment[path] = Path(path).read_text().split("\n\n")[0]
    compile_commands = build / "compile_commands.json"
    if compile_commands.exists():
        (out / "compile_commands.json").write_bytes(compile_commands.read_bytes())
    (out / "environment.json").write_text(json.dumps(environment, indent=2)+"\n")
    rng = random.Random(ORDER_SEED)
    rows = []
    run_order = 0
    checksums = {}
    with (out / "raw.jsonl").open("w") as raw, (out / "commands.jsonl").open("w") as commands:
        for repeat in range(args.repetitions):
            order = list(variants)
            rng.shuffle(order)
            for variant in order:
                group_started = time.monotonic()
                trials = [(1, scenario, mode) for scenario in SCENARIOS for mode in MODES]
                trials += [(n, scenario, mode) for n in threads if n != 1
                           for scenario in ("parallel_read", "contended") for mode in MODES]
                rng.shuffle(trials)
                print(f"repeat={repeat+1}/{args.repetitions} variant={variant} starting {len(trials)} isolated trials", flush=True)
                for n, scenario, mode in trials:
                    iterations = (args.contention_iterations if scenario == "contended" else
                                  args.latency_iterations if scenario == "latency" else args.iterations)
                    binary = build / ("ram_bus_bench_" + variant)
                    command = [str(binary), "--iterations", str(iterations), "--threads", str(n),
                               "--scenario", scenario, "--mode", mode]
                    cpus = selected_affinity[:n] if selected_affinity and not args.no_pin else affinity
                    setup = (lambda cpus=cpus: os.sched_setaffinity(0, cpus)) if cpus and not args.no_pin else None
                    before = time.monotonic()
                    commands.write(json.dumps({"run_order": run_order, "repetition": repeat+1,
                                               "variant": variant, "arguments": command,
                                               "process_cpu_affinity": cpus})+"\n")
                    commands.flush()
                    proc = subprocess.run(command, text=True, capture_output=True, preexec_fn=setup)
                    if proc.returncode:
                        (out / "failure.log").write_text(json.dumps(command)+"\n"+proc.stdout+proc.stderr)
                        raise RuntimeError(f"benchmark {variant}/{scenario}/{n} failed; see failure.log")
                    lines = proc.stdout.splitlines()
                    if len(lines) != 1:
                        raise RuntimeError("an isolated trial must return exactly one JSON row")
                    row = json.loads(lines[0])
                    checked_row(row, variant, mode, scenario, n, iterations)
                    checksum_key = (scenario, n, iterations, row["seed"])
                    if checksums.setdefault(checksum_key, row["checksum"]) != row["checksum"]:
                        raise RuntimeError("different variants/comparisons returned different workload checksums")
                    row.update(variant=variant, repetition=repeat+1, run_order=run_order,
                               process_cpu_affinity=cpus, workload_seed=row["seed"],
                               iterations_per_worker_requested=iterations,
                               iterations_per_worker_actual=row["operations"] // row["threads"],
                               process_elapsed_seconds=time.monotonic()-before)
                    rows.append(row)
                    raw.write(json.dumps(row, separators=(",", ":"))+"\n")
                    raw.flush()
                    run_order += 1
                print(f"repeat={repeat+1}/{args.repetitions} variant={variant} verified={len(trials)} "
                      f"seconds={time.monotonic()-group_started:.2f}", flush=True)
    summary = summarize(rows)
    (out / "summary.json").write_text(json.dumps(summary, indent=2)+"\n")
    print(f"PASS: {len(rows)} verified measurements; {len(summary)} summary groups; {out}", flush=True)


if __name__ == "__main__":
    main()
