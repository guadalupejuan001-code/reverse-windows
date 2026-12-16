#!/usr/bin/env python3
"""Compare the v87 runtime on one native AArch64 runner, with exact-state checks.

Cache rings use one identical harness against the two Mundo X trees. MULX/ADX
and QRAM DMA use explicit optimization-off/on controls in the candidate binary.
These microbenchmarks do not measure Windows Setup or an Android device.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import statistics
import subprocess
import time


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def git(repo, *args):
    return subprocess.check_output(["git", "-C", str(repo), *args], text=True).strip()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--candidate", type=Path, default=Path(__file__).resolve().parents[1])
    parser.add_argument("--baseline-mundo-x", type=Path, required=True)
    parser.add_argument("--candidate-build", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--cxx", default="g++")
    parser.add_argument("--repetitions", type=int, default=5)
    args = parser.parse_args()
    if platform.machine().lower() not in ("aarch64", "arm64"):
        parser.error("This benchmark requires native AArch64 execution; x86/QEMU is not a substitute")
    if not 3 <= args.repetitions <= 9:
        parser.error("Use 3..9 alternating repetitions")
    prime = args.candidate.resolve()
    trees = {"baseline": args.baseline_mundo_x.resolve(), "candidate": prime / "deps/mundo-X"}
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    commands = []

    def run(name, command):
        start = time.monotonic_ns()
        logfile = output / (name + ".log")
        with logfile.open("w", encoding="utf-8") as stream:
            process = subprocess.run([str(value) for value in command], stdout=stream,
                                     stderr=subprocess.STDOUT, cwd=output)
        commands.append({"name": name, "argv": [str(value) for value in command],
                         "exit_code": process.returncode,
                         "elapsed_ns": time.monotonic_ns() - start, "log": logfile.name})
        (output / "commands.json").write_text(json.dumps(commands, indent=2) + "\n")
        if process.returncode:
            print(logfile.read_text()[-9000:], flush=True)
            raise RuntimeError(f"{name} failed: {process.returncode}")
        print(name + " PASS", flush=True)
        return logfile

    manifest = {
        "schema": "reverse-runtime-v87-benchmark-v1",
        "execution": "native AArch64 on hosted Linux runner",
        "scope": "synthetic exact-state microbenchmarks, not Windows or Android elapsed time",
        "platform": platform.platform(), "machine": platform.machine(),
        "cpu_count": os.cpu_count(), "page_bytes": os.sysconf("SC_PAGE_SIZE"),
        "compiler": subprocess.check_output([args.cxx, "--version"], text=True).splitlines()[0],
        "prime_commit": git(prime, "rev-parse", "HEAD"),
        "repetitions": args.repetitions, "trees": {},
    }
    if git(prime, "status", "--porcelain", "--untracked-files=normal"):
        raise RuntimeError("Candidate Prime tree must be clean")
    for name, tree in trees.items():
        manifest["trees"][name] = {"commit": git(tree, "rev-parse", "HEAD"),
                                    "tree": git(tree, "rev-parse", "HEAD^{tree}")}
        if git(tree, "status", "--porcelain", "--untracked-files=normal"):
            raise RuntimeError(f"{name} Mundo X tree must be clean")
    if manifest["trees"]["baseline"]["tree"] != "8bce78934169851761fc45fa4d491e7fa4d6e043":
        raise RuntimeError("Benchmark baseline differs from the captured v82/v86 runtime")
    ring_source = trees["baseline"] / "pc-android/native/tests/x86_ether_cache_bench.cpp"
    layout_source = prime / "tests/ether_jit_cache_layout_bench.cpp"
    manifest["identical_harness_sha256"] = {
        "ring": digest(ring_source), "layout": digest(layout_source),
        "layout_adapter": digest(prime / "tests/ether_jit_cache_metadata_host.hpp")}
    binaries = {}
    for name, tree in trees.items():
        target = output / name
        target.mkdir(exist_ok=True)
        flags = ["-std=c++17", "-O2", "-DNDEBUG", "-frounding-math", "-pthread",
                 "-DMUNDO_X_PC_STATE_RAM=1", "-DMUNDO_X_PC_ETHER_NEXT=1",
                 "-DMUNDO_X_RAM_BUS_BITS=256", "-DMUNDO_X_EXPERIMENTAL_RAM_READ_SPANS=1",
                 "-DMUNDO_X_CI_MULSUB32_HOOK=1", "-I" + str(tree / "pc-android/native"),
                 "-I" + str(tree / "native/include")]
        objects = []
        for module in ("ether_transform", "ether_neon"):
            obj = target / (module + ".o")
            run(name + "-compile-" + module,
                [args.cxx, *flags, "-c", tree / "native/src" / (module + ".cpp"), "-o", obj])
            objects.append(obj)
        ring = target / "cache-ring"
        layout = target / "cache-layout"
        run(name + "-compile-ring", [args.cxx, *flags, ring_source, *objects, "-lz", "-o", ring])
        run(name + "-compile-layout", [args.cxx, *flags, layout_source, "-o", layout])
        binaries[name] = {"ring": ring, "layout": layout}
    manifest["flags"] = flags
    (output / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")

    layout_results = []
    for workload in ("negative", "sparse", "dense", "mixed", "positive-probes"):
        for repetition in range(3):
            order = ("baseline", "candidate") if repetition % 2 == 0 else ("candidate", "baseline")
            for name in order:
                log = run(f"layout-{workload}-{repetition}-{name}", [binaries[name]["layout"], workload])
                rows = [json.loads(line) for line in log.read_text().splitlines() if line.startswith("{")]
                if len(rows) != 1 or rows[0].get("status") != "PASS":
                    raise RuntimeError("Metadata benchmark did not produce verified evidence")
                row = rows[0]
                row.update(variant=name, repetition=repetition)
                layout_results.append(row)
    with (output / "cache-layout.jsonl").open("w") as stream:
        for row in layout_results:
            stream.write(json.dumps(row) + "\n")

    results = []
    for blocks in (4096, 8192, 16384, 32768):
        for repetition in range(args.repetitions):
            order = ("baseline", "candidate") if repetition % 2 == 0 else ("candidate", "baseline")
            for name in order:
                log = run(f"ring-{blocks}-{repetition}-{name}",
                          [binaries[name]["ring"], str(blocks), "12"])
                rows = [json.loads(line) for line in log.read_text().splitlines() if line.startswith("{")]
                if len(rows) != 1:
                    raise RuntimeError("Ring benchmark must emit exactly one JSON result")
                row = rows[0]
                if (row.get("status") != "PASS" or row.get("execution") != "aarch64-native-JIT"
                        or not all(row.get(key) for key in ("exact_registers", "exact_steps", "exact_flags"))):
                    raise RuntimeError("Ring lost native execution or exact-state evidence")
                row.update(variant=name, repetition=repetition)
                row["cold_ns"] = row["per_round"][0]["elapsed_ns"]
                row["hot_ns"] = sum(value["elapsed_ns"] for value in row["per_round"][1:])
                results.append(row)
    with (output / "cache-rings.jsonl").open("w") as stream:
        for row in results:
            stream.write(json.dumps(row) + "\n")
    summary = []
    for blocks in (4096, 8192, 16384, 32768):
        grouped = {name: [row for row in results if row["variant"] == name and row["blocks"] == blocks]
                   for name in trees}
        record = {"blocks": blocks}
        for field in ("elapsed_ns", "cold_ns", "hot_ns", "cache_metadata_bytes", "translated_blocks"):
            medians = {name: statistics.median(row[field] for row in grouped[name]) for name in trees}
            record[field] = {**medians, "baseline_div_candidate": medians["baseline"] / medians["candidate"]
                             if medians["candidate"] else None}
        summary.append(record)
    (output / "cache-rings-summary.json").write_text(json.dumps(summary, indent=2) + "\n")
    run("mulx-adx", [args.candidate_build.resolve() / "reverse_windows_mulx_adx_cache_test",
                     "--benchmark", "50000"])
    run("qram-qssd-dma", [args.candidate_build.resolve() / "reverse_windows_qram_qssd_seed_dma_bench"])
    handoff_results = []
    handoff_binaries = {"off": "reverse_windows_ci_mulsub32_smp_test",
                       "on": "reverse_windows_ci_mulsub32_handoff_test"}
    for repetition in range(5):
        order = ("off", "on") if repetition % 2 == 0 else ("on", "off")
        for name in order:
            log = run(f"ci-handoff-{repetition}-{name}",
                      [args.candidate_build.resolve() / handoff_binaries[name], "--benchmark", "1"])
            sample_count = 0
            for line in log.read_text().splitlines():
                if line.startswith("{"):
                    row = json.loads(line)
                    if not row.get("native_arm64") or not row.get("hook_compiled"):
                        raise RuntimeError("CI handoff benchmark lost its native/hook configuration")
                    row.update(variant=name, paired_repetition=repetition)
                    handoff_results.append(row)
                    sample_count += 1
            if sample_count != 4:
                raise RuntimeError("CI handoff benchmark did not report every scheduler scenario")
    for threaded in (0, 1):
        for sleeping in (0, 1):
            states = {(row["guest_steps"], row["state_digest"]) for row in handoff_results
                      if row["threaded"] == threaded and row["sleeping"] == sleeping}
            if len(states) != 1:
                raise RuntimeError("CI handoff variants changed verified guest work/state")
    with (output / "ci-handoff.jsonl").open("w") as stream:
        for row in handoff_results:
            stream.write(json.dumps(row) + "\n")
    print("PRIME_RUNTIME_BENCHMARK_PASS " + json.dumps(summary), flush=True)


if __name__ == "__main__":
    main()
