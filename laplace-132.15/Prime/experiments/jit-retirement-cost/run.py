#!/usr/bin/env python3
"""Paired native ARM64 performance observations on identical x86 workloads."""
import argparse
import io
import json
import os
from pathlib import Path
import platform
import statistics
import subprocess
import tarfile
import tempfile

HERE = Path(__file__).resolve().parent
MUNDO = HERE.parents[1] / "deps/mundo-X"
FLAGS = ["-std=c++17", "-O2", "-DNDEBUG", "-frounding-math", "-pthread",
         "-DMUNDO_X_PC_STATE_RAM=1", "-DMUNDO_X_RAM_BUS_BITS=512", "-DMUNDO_X_RAM_BUS512_BULK=1"]


def build(source, executable, mundo):
    subprocess.run([os.environ.get("CXX", "c++"), *FLAGS, f"-I{mundo}", f"-I{mundo/'native/include'}",
                    source, "-lz", "-o", executable], check=True)


def quantiles(values):
    return dict(zip(("median", "p10", "p90"), [statistics.median(values),
                    *[statistics.quantiles(values, n=10, method="inclusive")[i] for i in (0, 8)]]))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--reference-revision", default="00bd2767fbe5874d9faed3d77d8ee8619a42875b")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--trials", type=int, default=12)
    parser.add_argument("--scalar-smoke", action="store_true", help="exercise the harness without reporting native timings")
    args = parser.parse_args()
    if args.trials < 3:
        parser.error("at least three paired trials are required")
    if not args.scalar_smoke and platform.machine().lower() not in {"aarch64", "arm64"}:
        parser.error("real ARM64 kernel required")
    cpu = min(os.sched_getaffinity(0))
    os.sched_setaffinity(0, {cpu})
    candidate = subprocess.check_output(["git", "-C", MUNDO, "rev-parse", "HEAD"], text=True).strip()
    trials = []
    samples, amortization = {}, {}
    with tempfile.TemporaryDirectory(prefix="jit-retirement-cost-") as scratch:
        directory = Path(scratch)
        baseline = directory / "ref"
        packed = subprocess.check_output(["git", "-C", MUNDO, "archive", args.reference_revision,
                                          "pc-android/native", "native/include"])
        with tarfile.open(fileobj=io.BytesIO(packed)) as archive:
            archive.extractall(baseline, filter="data")
        for version, tree in (("baseline", baseline), ("candidate", MUNDO)):
            build(HERE/"benchmark.cpp", directory/version, tree)
        counts = None
        if not args.scalar_smoke:
            build(HERE/"report.cpp", directory/"report", MUNDO)
            counts = json.loads(subprocess.check_output([directory/"report"], text=True))
            print("JIT_MIXED_WORKLOAD", json.dumps(counts, separators=(",", ":")), flush=True)
        # Alternate version order within a pair and rotate execution modes
        # within each binary. Trial zero primes the process' host page cache.
        for trial in range(args.trials + 1):
            order = ("candidate", "baseline") if trial % 2 else ("baseline", "candidate")
            reference_states, reference_routes, current = {}, {}, {}
            for version in order:
                command = [directory/version, str(trial)]
                if args.scalar_smoke:
                    command.append("--scalar-smoke")
                lines = subprocess.check_output(command, text=True).splitlines()
                for line in lines:
                    row = json.loads(line)
                    key = (row["fixture"], row["reuse"])
                    expected = reference_states.setdefault(key, row["state"])
                    if expected != row["state"]:
                        raise RuntimeError(f"guest state or clock diverged at {version} {key}")
                    shape = (row["compiles"], row["hits"], row["blocks"], row["translated"])
                    route = (*key, row["mode"])
                    if shape != reference_routes.setdefault(route, shape):
                        raise RuntimeError(f"dispatch behavior changed for {route} {version}")
                    current[(*route, version)] = row
            if trial == 0:
                continue
            for route in reference_routes:
                before, after = (current[(*route, v)] for v in ("baseline", "candidate"))
                vals = samples.setdefault(route, {"baseline_ns_per_execution": [], "candidate_ns_per_execution": [],
                                                  "paired_change_pct": [], "compile_ns_per_generation": []})
                invocations = before["reuse"] * before["sites"]
                vals["baseline_ns_per_execution"].append(before["ns"] / invocations)
                vals["candidate_ns_per_execution"].append(after["ns"] / invocations)
                vals["paired_change_pct"].append(100*(after["ns"] / before["ns"] - 1))
                if after["compiles"]:
                    vals["compile_ns_per_generation"].append(after["compile_ns"] / after["compiles"])
                if route[2] == "cold_jit" and route[0] != "call_ret":
                    # Same guest result and retired work, including compilation costs
                    # for every fresh site. A ratio below one favors compiled execution.
                    group = amortization.setdefault(route[:2], {"baseline": [], "candidate": []})
                    for version in group:
                        compiled = current[(*route, version)]["ns"]
                        scalar = current[(*route[:2], "scalar", version)]["ns"]
                        group[version].append(compiled / scalar)
            trials.append([dict(row, version=key[-1]) for key, row in current.items()])
    summary = []
    for (fixture, reuse, mode), values in sorted(samples.items()):
        summary.append({"fixture": fixture, "reuse": reuse, "mode": mode,
                        **{name: quantiles(v) for name, v in values.items() if v}})
    report = {"host": platform.machine(), "pinned_cpu": cpu, "trials": args.trials,
              "compiler": subprocess.check_output([os.environ.get("CXX","c++"), "--version"], text=True).splitlines()[0],
              "flags": FLAGS, "reference_revision": args.reference_revision, "candidate_revision": candidate,
              "sites_per_shape": 96, "scalar_smoke": args.scalar_smoke,
              "summary": [] if args.scalar_smoke else summary,
              "cold_jit_over_scalar": [] if args.scalar_smoke else [
                  {"fixture": fixture, "executions_per_site": reuse, **{v: quantiles(ns) for v, ns in group.items()}}
                  for (fixture, reuse), group in sorted(amortization.items())],
              "raw": trials, "mixed_workload": counts}
    args.output.write_text(json.dumps(report, separators=(",", ":")) + "\n")
    print(f"JIT_COST_PASS host={report['host']} pairs={args.trials} fixtures=3 scalar_smoke={args.scalar_smoke}")
    if not args.scalar_smoke:
        for row in summary:
            if row["reuse"] in (1, 1000) and row["mode"] != "scalar":
                print(row["fixture"], row["reuse"], row["mode"], row["paired_change_pct"])


if __name__ == "__main__":
    main()
