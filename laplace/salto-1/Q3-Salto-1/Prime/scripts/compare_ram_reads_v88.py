#!/usr/bin/env python3
"""Alternate unchanged-benchmark binaries; report descriptive host measurements."""
import argparse
import csv
import json
import os
import platform
import statistics
import subprocess
from pathlib import Path

p = argparse.ArgumentParser()
p.add_argument('--bin-dir', type=Path, required=True)
p.add_argument('--output', type=Path, required=True)
p.add_argument('--repetitions', type=int, default=5)
p.add_argument('--iterations', type=int, default=60000)
p.add_argument('--pages', type=int, default=64)
p.add_argument('--cpu', type=int)
p.add_argument('--include-512', action='store_true')
p.add_argument('--cxx', default='g++')
a = p.parse_args()
if a.cpu is not None:
    os.sched_setaffinity(0, {a.cpu})
a.output.mkdir(parents=True, exist_ok=True)
variants = ['base256', 'candidate256'] + (['candidate512'] if a.include_512 else [])
fixtures = ['seeded_plain', 'seeded_packed8', 'seeded_spread16',
            'seeded_spread64', 'seeded_spread128', 'dense', 'zero_plain', 'zero_spread16']
cases = [(f, n, o) for f in fixtures for n in [64, 256, 512, 1024, 4096] for o in [0, 7]]
cases += [(f, n, o) for f in ['dense', 'seeded_packed8'] for n in [32, 128] for o in [0, 7]]
rows = []
with (a.output / 'host-rows.jsonl').open('w') as stream:
    for ci, (fixture, size, offset) in enumerate(cases):
        for rep in range(a.repetitions):
            order = variants if rep % 2 == 0 else list(reversed(variants))
            for variant in order:
                command = [str(a.bin_dir / variant), '--fixture', fixture, '--bytes', str(size),
                           '--offset', str(offset), '--pages', str(a.pages),
                           '--iterations', str(a.iterations), '--latency-samples', '256']
                r = json.loads(subprocess.check_output(command, text=True))
                assert r['verified'] and r['experimental_read_spans']
                assert r['payload_before_bytes'] == r['payload_after_bytes']
                assert r['metadata_before_bytes'] == r['metadata_after_bytes']
                r.update(variant=variant, repetition=rep)
                rows.append(r)
                stream.write(json.dumps(r, sort_keys=True) + '\n')
                stream.flush()
        print(f'{ci+1}/{len(cases)} {fixture} {size} offset={offset}', flush=True)
summary = []
for fixture, size, offset in cases:
    selected = [r for r in rows if (r['fixture'], r['request_bytes'], r['source_offset']) == (fixture, size, offset)]
    assert len({(r['checksum'], r['latency_checksum'], r['payload_after_bytes'],
                 r['metadata_after_bytes']) for r in selected}) == 1, 'A/B state or workload mismatch'
    item = dict(fixture=fixture, bytes=size, offset=offset, exact=True)
    for variant in variants:
        times = [r['ns_per_operation'] for r in selected if r['variant'] == variant]
        item[variant + '_median_ns'] = statistics.median(times)
        item[variant + '_min_ns'] = min(times)
        item[variant + '_max_ns'] = max(times)
    for variant in variants[1:]:
        item[variant + '_change_percent'] = 100 * (item[variant + '_median_ns'] / item['base256_median_ns'] - 1)
    if a.include_512:
        item['width512_vs256_change_percent'] = 100 * (item['candidate512_median_ns'] / item['candidate256_median_ns'] - 1)
    summary.append(item)
report = dict(schema='mundo-x-ram-host-v88-v1', platform=platform.platform(),
              cpu_affinity=sorted(os.sched_getaffinity(0)), repetitions=a.repetitions,
              iterations=a.iterations, active_pages=a.pages, cases=len(cases), rows=len(rows),
              compiler=subprocess.check_output([a.cxx, '--version'], text=True).splitlines()[0],
              baseline='1969c8bf6f216ca862e3224721bc9856e63b4159',
              experiment='same benchmark; spans ON for all; bus256 isolates reader, candidate512 isolates width',
              summary=summary)
(a.output / 'host-summary.json').write_text(json.dumps(report, indent=2) + '\n')
with (a.output / 'host-summary.csv').open('w') as stream:
    writer = csv.DictWriter(stream, fieldnames=list(summary[0]))
    writer.writeheader()
    writer.writerows(summary)
print(json.dumps({k: report[k] for k in ['platform', 'cases', 'rows', 'repetitions']}))
