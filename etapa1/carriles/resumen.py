#!/usr/bin/env python3
"""Summarize the lane A/B of prime_pc_hosts: median microseconds per mode."""
import json, re, statistics, sys
from pathlib import Path

rows = {}
for log in sys.argv[1:]:
    lanes = 'carriles' if '-1-' in Path(log).name else 'candado'
    for line in Path(log).read_text().splitlines():
        m = re.match(r'(\w+?)(\d+) limit=(\d+) us=(\d+) steps=(\d+) serial=(.*)', line)
        if not m:
            continue
        mode, _, limit, us, steps, serial = m.groups()
        ok = 'PC_SMP_OK' in serial
        rows.setdefault((mode, lanes), []).append((int(us), ok, int(limit)))
modes = ['base', 'threads', 'adaptive', 'fixed', 'circuit']
print(f"{'modo':10} {'candado ms':>11} {'carriles ms':>12} {'cambio':>8}  correctas")
for mode in modes:
    a = rows.get((mode, 'candado'), [])
    b = rows.get((mode, 'carriles'), [])
    if not a or not b:
        continue
    ma = statistics.median(x[0] for x in a) / 1000
    mb = statistics.median(x[0] for x in b) / 1000
    ok = sum(x[1] for x in a + b)
    print(f"{mode:10} {ma:11.1f} {mb:12.1f} {100 * (mb - ma) / ma:+7.1f}%  {ok}/{len(a) + len(b)}  hilos={a[0][2]}")
