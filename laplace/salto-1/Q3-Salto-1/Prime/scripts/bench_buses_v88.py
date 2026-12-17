#!/usr/bin/env python3
"""Reproduce v87/v88 bus and read measurements with identical harnesses.

Run on native ARM64 for target-ISA evidence. x86_64 is accepted and labeled;
neither platform is an Android/Windows end-to-end performance measurement.
Every result, including slower cases and 512-bit OFF/ON, is retained.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import statistics
import subprocess
import sys


def git(path, *args):
    return subprocess.check_output(["git", "-C", str(path), *args], text=True).strip()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--candidate", type=Path, default=Path(__file__).resolve().parents[1])
    parser.add_argument("--baseline", type=Path, required=True, help="Clean Prime v87, including its dependencies")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--cxx", default="g++")
    parser.add_argument("--repetitions", type=int, default=5)
    parser.add_argument("--iterations", type=int, default=60000)
    parser.add_argument("--require-arm64", action="store_true")
    args = parser.parse_args()
    if args.require_arm64 and platform.machine().lower() not in ("aarch64", "arm64"):
        parser.error("Native ARM64 is required for this run")
    if not 3 <= args.repetitions <= 9 or not 1000 <= args.iterations <= 1000000:
        parser.error("Use 3..9 repetitions and 1000..1000000 RAM iterations")
    candidate, baseline, out = args.candidate.resolve(), args.baseline.resolve(), args.output.resolve()
    out.mkdir(parents=True, exist_ok=True)
    bins = out / "binaries"
    bins.mkdir(exist_ok=True)
    mx = {"baseline": baseline / "deps/mundo-X", "candidate": candidate / "deps/mundo-X"}
    manifest = {"schema": "prime-buses-v88-benchmark-v1", "platform": platform.platform(),
                "machine": platform.machine(), "native_arm64": platform.machine().lower() in ("aarch64", "arm64"),
                "scope": "synthetic native host measurements; not Android, Windows or physical PCIe bandwidth",
                "compiler": subprocess.check_output([args.cxx, "--version"], text=True).splitlines()[0],
                "repetitions": args.repetitions, "ram_iterations": args.iterations, "sources": {},
                "vram_paired_invocations": 3, "vram_internal_trials_per_invocation": 5,
                "commands": []}
    for name, path in {"baseline_prime": baseline, "candidate_prime": candidate,
                       "baseline_mundo_x": mx["baseline"], "candidate_mundo_x": mx["candidate"]}.items():
        if git(path, "status", "--porcelain", "--untracked-files=normal"):
            raise RuntimeError(name + " must be clean")
        manifest["sources"][name] = {"commit": git(path, "rev-parse", "HEAD"),
                                     "tree": git(path, "rev-parse", "HEAD^{tree}")}
    if manifest["sources"]["baseline_prime"]["commit"] != "7406af325eb63084f9d765abe97a3a755664d71e":
        raise RuntimeError("Prime baseline is not exact v87")
    if manifest["sources"]["baseline_mundo_x"]["commit"] != "1969c8bf6f216ca862e3224721bc9856e63b4159":
        raise RuntimeError("Mundo X baseline is not exact v87")
    harnesses = {"ram": mx["candidate"] / "pc-android/native/tests/ether_seeded_read_bench.cpp",
                 "nvme": candidate / "tests/qssd_nvme_dma_bench.cpp",
                 "vram": candidate / "tests/gpu_vram_bus512_benchmark.cpp"}
    manifest["harness_sha256"] = {k: hashlib.sha256(p.read_bytes()).hexdigest() for k, p in harnesses.items()}

    def save_manifest():
        (out / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")

    def run(name, command):
        command = list(map(str, command))
        log = out / (name + ".log")
        with log.open("w") as stream:
            proc = subprocess.run(command, stdout=stream, stderr=subprocess.STDOUT)
        manifest["commands"].append({"name": name, "argv": command, "exit_code": proc.returncode})
        save_manifest()
        if proc.returncode:
            print(log.read_text()[-9000:], flush=True)
            raise RuntimeError(name + " failed")
        print(name + " PASS", flush=True)
        return log

    common = ["-std=c++17", "-O2", "-DNDEBUG", "-pthread", "-DMUNDO_X_PC_STATE_RAM=1",
              "-DMUNDO_X_EXPERIMENTAL_RAM_READ_SPANS=1"]
    for name, tree, bits in (("base256", mx["baseline"], 256),
                             ("candidate256", mx["candidate"], 256),
                             ("candidate512", mx["candidate"], 512)):
        run("compile-ram-" + name, [args.cxx, *common, "-DMUNDO_X_RAM_BUS_BITS=" + str(bits),
            "-I" + str(tree / "pc-android/native"), "-I" + str(tree / "native/include"),
            harnesses["ram"], "-o", bins / name])
    # An identical benchmark source and SPANS=ON for baseline and candidate.
    run("ram-comparison", [sys.executable, candidate / "scripts/compare_ram_reads_v88.py",
        "--bin-dir", bins, "--output", out / "ram", "--repetitions", args.repetitions,
        "--iterations", args.iterations, "--pages", "64", "--include-512", "--cxx", args.cxx])

    for name, prime in (("baseline", baseline), ("candidate", candidate)):
        # Keep Mundo X v87 fixed here to isolate the NVMe change from the QRAM reader change.
        flags = [*common, "-DMUNDO_X_RAM_BUS_BITS=256", "-I" + str(prime / "src"),
                 "-I" + str(candidate / "tests"), "-I" + str(mx["baseline"] / "native/include"),
                 "-I" + str(mx["baseline"] / "pc-android/native"),
                 "-I" + str(baseline / "deps/Virtual-qSSD-/include")]
        run("compile-nvme-" + name, [args.cxx, *flags, harnesses["nvme"], "-o", bins / ("nvme-" + name)])
    for name, prime in (("baseline", baseline), ("default", candidate), ("experimental", candidate)):
        flags = [*common, "-DMUNDO_X_RAM_BUS_BITS=256", "-I" + str(prime / "src"),
                 "-I" + str(mx["baseline"] / "native/include"),
                 "-I" + str(mx["baseline"] / "pc-android/native"),
                 "-I" + str(baseline / "deps/Virtual-qSSD-/include")]
        # Same real resident-GpuVram harness. Baseline omits only new selector/counter APIs.
        if name == "baseline":
            flags.append("-DPRIME_VRAM_BASELINE_7406=1")
        if name == "experimental":
            flags.append("-DREVERSE_WINDOWS_EXPERIMENTAL_VRAM_BUS512=1")
        flags.append("-I" + str(baseline / "deps/GPU-VIRTUAL/include"))
        run("compile-vram-" + name, [args.cxx, *flags, harnesses["vram"], "-o", bins / ("vram-" + name)])

    rows = []
    with (out / "nvme-rows.jsonl").open("w") as stream:
        for backend in ("memcpy", "canonical"):
            for repetition in range(args.repetitions):
                order = ("baseline", "candidate") if repetition % 2 == 0 else ("candidate", "baseline")
                for name in order:
                    log = run(f"nvme-{backend}-{repetition}-{name}",
                              [bins / ("nvme-" + name), "--benchmark", "1"] +
                              (["--canonical-ram"] if backend == "canonical" else []))
                    records = [json.loads(line) for line in log.read_text().splitlines() if line.startswith("{")]
                    if len(records) != 4:
                        raise RuntimeError("NVMe benchmark omitted a scenario")
                    for row in records:
                        row.update(variant=name, paired_repetition=repetition)
                        rows.append(row)
                        stream.write(json.dumps(row) + "\n")
                    stream.flush()
    summaries = []
    for backend in sorted({r["ram_backend"] for r in rows}):
        for scenario in sorted({r["scenario"] for r in rows}):
            selected = [r for r in rows if r["ram_backend"] == backend and r["scenario"] == scenario]
            if len({(r["checksum"], r["logical_bytes"], r["reference_bytes"],
                     r["service_slices"], r["interrupts"]) for r in selected}) != 1:
                raise RuntimeError("NVMe A/B workload or observable completion work differs")
            med = {name: statistics.median(r["host_ns"] for r in selected if r["variant"] == name)
                   for name in ("baseline", "candidate")}
            summaries.append({"backend": backend, "scenario": scenario,
                "baseline_median_ns": med["baseline"], "candidate_median_ns": med["candidate"],
                "change_percent": 100 * (med["candidate"] / med["baseline"] - 1),
                "exact_payload": True, "equal_service_slices_and_interrupts": True})
    (out / "nvme-summary.json").write_text(json.dumps(summaries, indent=2) + "\n")

    vram = []
    for repetition in range(3):
        order = ("baseline", "default", "experimental") if repetition % 2 == 0 else ("experimental", "default", "baseline")
        for name in order:
            log = run(f"vram-{repetition}-{name}", [bins / ("vram-" + name)])
            records = [json.loads(line) for line in log.read_text().splitlines() if line.startswith("{")]
            if len(records) != (80 if name == "experimental" else 40) or not all(r["exact"] for r in records):
                raise RuntimeError("VRAM resident benchmark lost exact-state evidence")
            if not all(r["compiled"] == (name == "experimental") for r in records):
                raise RuntimeError("VRAM benchmark lost its compile-time control")
            for row in records:
                row.update(variant=name, paired_repetition=repetition)
                vram.append(row)
    (out / "vram-rows.jsonl").write_text("".join(json.dumps(r) + "\n" for r in vram))
    summary = []
    for size in sorted({r["bytes_per_read"] for r in vram}):
        item = {"bytes_per_read": size}
        for label, variant, enabled in (("baseline", "baseline", False),
                                        ("production", "default", False),
                                        ("experimental_off", "experimental", False),
                                        ("experimental_on", "experimental", True)):
            values = [r["ns_per_read"] for r in vram if r["bytes_per_read"] == size and
                      r["variant"] == variant and r["enabled"] == enabled]
            item[label + "_median_ns"] = statistics.median(values)
        item["default_change_percent"] = 100 * (item["production_median_ns"] / item["baseline_median_ns"] - 1)
        item["on_vs_off_change_percent"] = 100 * (item["experimental_on_median_ns"] / item["experimental_off_median_ns"] - 1)
        summary.append(item)
    (out / "vram-summary.json").write_text(json.dumps(summary, indent=2) + "\n")
    manifest["status"] = "PASS"
    save_manifest()
    print("BUS_READ_BENCHMARK_PASS " + str(out), flush=True)


if __name__ == "__main__":
    main()
