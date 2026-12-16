"""Paired CPU times with identical seeds. Run after building both binaries."""
import json
from pathlib import Path
from statistics import median
import subprocess

ROOT = Path(__file__).resolve().parents[1]
SAMPLES = 192
PAIRS = 12

def bench(name, seed):
    result = subprocess.run(
        [ROOT / "bin" / name, str(seed), str(SAMPLES)],
        stdout=subprocess.PIPE, text=True, timeout=30, check=True
    )
    tag, *fields = result.stdout.strip().split()
    row = {k: int(v) for k, v in (f.split("=") for f in fields)}
    if tag != "CPU_COST" or row["seed"] != seed or row["samples"] != SAMPLES:
        raise ValueError(result.stdout)
    return row

def main():
    ratios, old_ns, new_ns = [], [], []
    steps = ordered = decoded = inferred = reused = learned = rebuilt = 0
    with (ROOT / "logs" / "coste_cpu.jsonl").open("w") as log:
        for i in range(PAIRS):
            seed = 336619 + 1009 * i
            order = ["antes_cpu", "coste_cpu"]
            if i % 2:
                order.reverse()
            pair = {name: bench(name, seed) for name in order}
            a, b = pair["antes_cpu"], pair["coste_cpu"]
            if a["steps"] != b["steps"] or a["signature"] != b["signature"]:
                raise RuntimeError(f"guest mismatch at seed {seed}")
            if not (a["ordered"] + a["decoded"] and b["deduced"] and b["warm_tables"] and b["reuses"]):
                raise RuntimeError(f"acceleration missing at seed {seed}")
            print(json.dumps(pair), file=log, flush=True)
            ratios.append(a["cpu_ns"] / b["cpu_ns"])
            old_ns.append(a["cpu_ns"])
            new_ns.append(b["cpu_ns"])
            steps += b["steps"]
            ordered += a["ordered"]
            decoded += a["decoded"]
            learned += b["warm_tables"]
            rebuilt += b["tables"]
            inferred += b["deduced"]
            reused += b["reuses"]
    print(f"CPU_COST_PASS vcpus=1 pairs={PAIRS} states_per_tree={PAIRS*SAMPLES} "
          f"steps_per_tree={steps} previous_ordered={ordered} previous_decoded={decoded} "
          f"deduced={inferred} warm_tables={learned} tables_in_timed_calls={rebuilt} "
          f"reuses={reused} identical_signatures={PAIRS} "
          f"median_previous_ms={median(old_ns)/1e6:.3f} "
          f"median_current_ms={median(new_ns)/1e6:.3f} "
          f"median_paired_speedup={median(ratios):.3f} "
          f"faster_pairs={sum(r>1 for r in ratios)}")

if __name__ == "__main__":
    main()
