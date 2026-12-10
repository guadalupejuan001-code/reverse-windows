#!/usr/bin/env python3
"""Run paired measurements of the 108 and 109 counter on one CPU."""
import csv
import io
import json
import os
from pathlib import Path
import statistics
import subprocess
import sys


def execute(path):
    rows = csv.DictReader(io.StringIO(subprocess.check_output([path], text=True)))
    return {
        row["scenario"]: {key: int(value) for key, value in row.items() if key != "scenario"}
        for row in rows
    }


previous, candidate = map(Path, sys.argv[1:])
measurements = ("read_median_ns", "read_p95_ns", "dispatch_median_ns", "combined_median_ns")
core = min(os.sched_getaffinity(0))
os.sched_setaffinity(0, {core})
pairs = []
for repetition in range(7):
    ordered = [("108", previous), ("109", candidate)]
    if repetition % 2:
        ordered.reverse()
    a, b = (all_runs := {label: execute(binary) for label, binary in ordered})["108"], all_runs["109"]
    assert set(a) == set(b) == {"chica", "grande"}
    for scenario, baseline in a.items():
        stable = baseline.keys() - set(measurements)
        assert all(baseline[key] == b[scenario][key] for key in stable), (baseline, b[scenario])
    pairs.append(all_runs)

summary = {
    scenario: {
        name: {rev: statistics.median(pair[rev][scenario][name] for pair in pairs) for rev in ("108", "109")}
        for name in measurements
    }
    for scenario in ("chica", "grande")
}
assert summary["grande"]["read_median_ns"]["109"] * 5 < summary["grande"]["read_median_ns"]["108"], summary
print(json.dumps({"nucleo": core, "pares": pairs, "medianas_entre_corridas_ns": summary}, indent=2))
