#!/usr/bin/env python3
"""Measure real QRAM, storage and GPU payload paths with identical harnesses.

The baseline is the previously verified 162-test candidate. Isolated variants
enable one new optimization; aggregate variants run every new optimization at
256 or 512 bits. Working-set sizes come from the fixtures, not traffic budgets.
This measures native host code, not an Android APK or physical DRAM bandwidth.
"""
from __future__ import annotations

import argparse
from collections import defaultdict
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime, timezone
import hashlib
import json
import math
import os
from pathlib import Path
import platform
import statistics
import subprocess
import threading
import time

FLAGS = {
    'rule': 'MUNDO_X_ETHER_BULK_RULE_READ',
    'dense': 'MUNDO_X_ETHER_DENSE_WRITE_REUSE',
    'qssd_read': 'REVERSE_WINDOWS_QSSD_READ_EXTENTS',
    'qssd_hash': 'REVERSE_WINDOWS_QSSD_REPEAT_HASH',
    'nvme_prp': 'REVERSE_WINDOWS_NVME_PRP_SCRATCH',
    'vram': 'REVERSE_WINDOWS_GPU_CONTIGUOUS_COPY',
    'present': 'REVERSE_WINDOWS_GPU_RESIDENT_PRESENT',
}
DELIVERED_FLAGS = [name for name in FLAGS if name not in ('qssd_hash', 'vram')]
FAMILIES = {
    'ram': {'source': 'deps/mundo-X/pc-android/native/tests/ether_throughput_test.cpp',
            'arguments': ['--benchmark'], 'isolated': ['rule', 'dense']},
    'storage': {'source': 'tests/storage_throughput_bench.cpp', 'arguments': [],
                'isolated': ['qssd_read', 'qssd_hash', 'nvme_prp']},
    'gpu': {'source': 'tests/gpu_pipeline_throughput_benchmark.cpp', 'arguments': [],
            'isolated': ['vram', 'present']},
}
OBSERVABLES = ('case_id', 'iterations', 'requested_bytes', 'checksum', 'expected_checksum',
               'exact', 'count', 'offset', 'working_set_bytes', 'fixture_payload_bytes',
               'working_set_kind', 'unique_requested_bytes', 'logical_span_bytes',
               'pass_count', 'workload_kind', 'poisoned_passes', 'destination_poison_xor',
               'observed_poisoned_each_operation', 'write_destination_initialized_different')


def digest(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def write_json(path, value):
    Path(path).write_text(json.dumps(value, indent=2, sort_keys=True) + '\n')


def source_state(path):
    def git(*args):
        return subprocess.check_output(['git', '-C', str(path), *args], text=True).strip()
    return {'commit': git('rev-parse', 'HEAD'), 'tree': git('rev-parse', 'HEAD^{tree}'),
            'status': git('status', '--porcelain', '--untracked-files=normal').splitlines()}


def observable(row):
    return {key: row.get(key) for key in OBSERVABLES}


def validate(rows):
    if not rows or len({r['case_id'] for r in rows}) != len(rows):
        raise RuntimeError('Missing cases or duplicate case_id')
    for row in rows:
        for field in OBSERVABLES[:6]:
            if field not in row:
                raise RuntimeError('Missing observable: ' + field)
        if (row['exact'] is not True or row['checksum'] != row['expected_checksum'] or
                row['iterations'] <= 0 or row['requested_bytes'] <= 0 or
                not math.isfinite(row['elapsed_ns']) or row['elapsed_ns'] <= 0):
            raise RuntimeError('Invalid payload oracle or timing: ' + row['case_id'])


def comparisons(records, rounds):
    groups = defaultdict(dict)
    for entry in records:
        key = (entry['family'], entry['variant'])
        pair = (entry['repetition'], entry['result']['case_id'])
        if pair in groups[key]:
            raise RuntimeError('Duplicate result')
        groups[key][pair] = entry['result']
    result = []
    for family, spec in FAMILIES.items():
        pairs = [('baseline256', 'control256', 'baseline-control', False),
                 ('baseline256', 'all256', 'aggregate-256', False),
                 ('baseline256', 'all512', 'aggregate-512', False),
                 ('all256', 'all512', 'width-only', True),
                 ('baseline256', 'delivered256', 'delivered-vs-alpha-profile', False),
                 ('delivered256', 'delivered512', 'delivered-width-only', True)]
        pairs.extend(('control256', name + '256', 'isolated-' + name, True)
                     for name in spec['isolated'])
        if family == 'ram':
            pairs.extend([
                ('all256-spans0', 'all256', 'spans-only-256', True),
                ('all512-spans0', 'all512', 'spans-only-512', True),
                ('baseline256-spans0', 'all256-spans0', 'aggregate-spans-off-256', False),
                ('baseline256-spans0', 'all512-spans0', 'aggregate-spans-off-512', False),
                ('baseline256-spans0', 'all256', 'aggregate-from-spans-off-256', False),
                ('baseline256-spans0', 'all512', 'aggregate-from-spans-off-512', False)])
            pairs.append(('baseline256-spans0', 'delivered256', 'delivered-vs-default-spans-off', False))
        for before, after, label, isolated in pairs:
            left, right = groups[(family, before)], groups[(family, after)]
            if not right or not set(right).issubset(left):
                raise RuntimeError('Unequal comparison inventories: ' + family + '/' + label)
            if not label.startswith('isolated-') and left.keys() != right.keys():
                raise RuntimeError('Missing aggregate case: ' + family + '/' + label)
            cases = defaultdict(list)
            for pair, new in right.items():
                old = left[pair]
                if observable(old) != observable(new):
                    raise RuntimeError('Unequal work or payload: ' + family + '/' + str(pair))
                cases[pair[1]].append((old, new))
            for case_id, samples in sorted(cases.items()):
                if len(samples) != rounds:
                    raise RuntimeError('Missing paired repetitions: ' + case_id)
                old = statistics.median(x['elapsed_ns'] for x, _ in samples)
                new = statistics.median(x['elapsed_ns'] for _, x in samples)
                count = samples[0][0]['requested_bytes']
                result.append({'family': family, 'comparison': label, 'case_id': case_id,
                               'before': before, 'after': after, 'samples': rounds,
                               'before_median_ns': old, 'after_median_ns': new,
                               'time_change_percent': 100 * (new / old - 1),
                               'throughput_change_percent': 100 * (old / new - 1),
                               'before_mib_per_second': count * 1e9 / old / (1024 * 1024),
                               'after_mib_per_second': count * 1e9 / new / (1024 * 1024),
                               'faster_pairs': sum(y['elapsed_ns'] < x['elapsed_ns'] for x, y in samples),
                               'pair_time_change_percent': [100 * (y['elapsed_ns'] / x['elapsed_ns'] - 1)
                                                            for x, y in samples],
                               'equal_work_and_payload': True, 'one_variable': isolated,
                               'work': observable(samples[0][0])})
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--baseline', type=Path, required=True)
    parser.add_argument('--candidate', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--repetitions', type=int, default=6)
    parser.add_argument('--cxx', default='g++')
    parser.add_argument('--require-aarch64', action='store_true')
    parser.add_argument('--smoke', action='store_true')
    args = parser.parse_args()
    native = platform.machine().lower() in ('aarch64', 'arm64')
    if (args.require_aarch64 or not args.smoke) and not native:
        parser.error('Native ARM64 is required; --smoke is only a local harness check')
    if not (1 if args.smoke else 3) <= args.repetitions <= 20:
        parser.error('Use 3..20 repetitions, or 1..20 for local --smoke')
    base, candidate, out = args.baseline.resolve(), args.candidate.resolve(), args.output.resolve()
    if base == candidate or not base.is_dir() or not candidate.is_dir() or out.exists():
        parser.error('Two existing source trees and a new output directory are required')
    out.mkdir(parents=True)
    (out / 'binaries').mkdir()
    started = datetime.now(timezone.utc).isoformat()
    manifest = {'schema': 'prime-throughput-v2-measurements', 'status': 'running',
                'started_utc': started, 'native_arm64': native, 'smoke_only': args.smoke,
                'architecture': platform.machine(), 'repetitions': args.repetitions,
                'scope': 'native host full payload paths; not APK or physical bus bandwidth',
                'sources': {}, 'harnesses': {}, 'commands': [], 'variants': {},
                'compiler': subprocess.check_output([args.cxx, '--version'], text=True)}
    for label, tree in (('baseline', base), ('candidate', candidate)):
        manifest['sources'][label] = {
            key: source_state(tree / rel) for key, rel in
            [('prime', '.'), ('mundo_x', 'deps/mundo-X'), ('qssd', 'deps/Virtual-qSSD-'),
             ('gpu_virtual', 'deps/GPU-VIRTUAL'), ('regraphics', 'deps/REVERSE-PC')]}
    for family, spec in FAMILIES.items():
        manifest['harnesses'][family] = {'path': spec['source'], 'sha256': digest(candidate / spec['source'])}
    affinity = sorted(os.sched_getaffinity(0)) if hasattr(os, 'sched_getaffinity') else []
    manifest['available_cpus'] = affinity
    manifest['measurement_cpu'] = affinity[0] if affinity else None
    # Preserve actual cache/core information to interpret large working sets.
    try:
        (out / 'host.txt').write_text(subprocess.check_output(['lscpu'], text=True))
    except (FileNotFoundError, subprocess.CalledProcessError):
        (out / 'host.txt').write_text(platform.platform() + '\n')
    commands_lock = threading.Lock()

    def run(name, argv, measured=False):
        log = out / (name + '.log')
        def pin():
            if measured and affinity:
                os.sched_setaffinity(0, {affinity[0]})
        t0 = time.monotonic()
        with log.open('wb') as stream:
            process = subprocess.run(argv, stdout=stream, stderr=subprocess.STDOUT,
                                     preexec_fn=pin if measured and affinity else None, timeout=1800)
        entry = {'name': name, 'argv': [str(x) for x in argv], 'returncode': process.returncode,
                 'elapsed_seconds': time.monotonic() - t0, 'log': log.name, 'log_sha256': digest(log),
                 'cpu_affinity': [affinity[0]] if measured and affinity else affinity}
        with commands_lock:
            manifest['commands'].append(entry)
        if process.returncode:
            raise RuntimeError(name + ' failed; see ' + str(log))
        return log

    def defines(enabled, bits):
        selected = {macro: int(name in enabled) for name, macro in FLAGS.items()}
        selected.update(MUNDO_X_PC_STATE_RAM=1, MUNDO_X_EXPERIMENTAL_RAM_READ_SPANS=1,
                        MUNDO_X_RAM_BUS_BITS=bits, MUNDO_X_ETHER_UNIFIED_READ_PROBE=1,
                        MUNDO_X_RAM_BUS512_REFINEMENT=1, MUNDO_X_RAM_BUS512_BULK=0,
                        REVERSE_WINDOWS_EXPERIMENTAL_VRAM_BUS512=0,
                        REVERSE_WINDOWS_VRAM_BUS512_REFINEMENT=1,
                        REVERSE_WINDOWS_VRAM_BUS512_BULK=0)
        return selected

    specs = []
    for family, family_spec in FAMILIES.items():
        variants = [('baseline256', base, [], 256), ('control256', candidate, [], 256),
                    ('all256', candidate, list(FLAGS), 256), ('all512', candidate, list(FLAGS), 512),
                    ('delivered256', candidate, DELIVERED_FLAGS, 256),
                    ('delivered512', candidate, DELIVERED_FLAGS, 512)]
        variants.extend((name + '256', candidate, [name], 256) for name in family_spec['isolated'])
        if family == 'ram':
            variants.extend([('baseline256-spans0', base, [], 256),
                             ('all256-spans0', candidate, list(FLAGS), 256),
                             ('all512-spans0', candidate, list(FLAGS), 512)])
        for name, tree, enabled, bits in variants:
            macros = defines(enabled, bits)
            if name.endswith('-spans0') or name.startswith('delivered'):
                macros['MUNDO_X_EXPERIMENTAL_RAM_READ_SPANS'] = 0
            binary = out / 'binaries' / (family + '-' + name)
            argv = [args.cxx, '-std=c++17', '-O3', '-DNDEBUG', '-pthread', '-frounding-math']
            argv.extend('-D' + key + '=' + str(value) for key, value in macros.items())
            argv.extend('-I' + str(tree / rel) for rel in
                        ('src', 'deps/mundo-X/pc-android/native', 'deps/mundo-X/native/include',
                         'deps/Virtual-qSSD-/include', 'deps/GPU-VIRTUAL/include'))
            argv.extend([str(candidate / family_spec['source']), '-pthread', '-lz', '-o', str(binary)])
            manifest['variants'][family + '-' + name] = {
                'tree': str(tree), 'defines': macros, 'binary': str(binary.relative_to(out))}
            specs.append((family, name, argv, binary))
    records = []
    try:
        print('Compiling identical fixtures for baseline, controls and independent switches', flush=True)
        with ThreadPoolExecutor(max_workers=2) as pool:
            futures = [pool.submit(run, 'compile-' + family + '-' + name, argv)
                       for family, name, argv, binary in specs]
            for future in futures:
                future.result()
        for family, name, argv, binary in specs:
            manifest['variants'][family + '-' + name]['sha256'] = digest(binary)
        with (out / 'measurements.jsonl').open('w') as stream:
            for repetition in range(args.repetitions):
                order = specs if repetition % 2 == 0 else list(reversed(specs))
                for family, name, compile_argv, binary in order:
                    argv = [str(binary), *FAMILIES[family]['arguments']]
                    if args.smoke:
                        argv.append('--smoke')
                    if family == 'storage' and name == 'qssd_read256':
                        argv.extend(['--suite', 'qssd-read'])
                    elif family == 'storage' and name == 'qssd_hash256':
                        argv.extend(['--suite', 'qssd-write'])
                    elif family == 'storage' and name == 'nvme_prp256':
                        # PRP parsing is shared by reads and writes; qssd suites
                        # are unrelated and are excluded from this isolated run.
                        argv.extend(['--suite', 'nvme-read'])
                    log = run(f'run-{repetition + 1}-{family}-{name}', argv, measured=True)
                    rows = [json.loads(line) for line in log.read_text().splitlines() if line.strip()]
                    validate(rows)
                    for row in rows:
                        entry = {'family': family, 'variant': name, 'repetition': repetition + 1, 'result': row}
                        records.append(entry)
                        stream.write(json.dumps(entry, sort_keys=True) + '\n')
                    stream.flush()
                    print(f'Round {repetition + 1}/{args.repetitions}: {family}/{name}, {len(rows)} verified cases', flush=True)
        write_json(out / 'comparisons.json', comparisons(records, args.repetitions))
        manifest['status'] = 'pass'
        manifest['rows'] = len(records)
    finally:
        manifest['finished_utc'] = datetime.now(timezone.utc).isoformat()
        manifest['outputs_sha256'] = {p.name: digest(p) for p in out.iterdir()
                                       if p.is_file() and p.name != 'manifest.json'}
        write_json(out / 'manifest.json', manifest)
    print('THROUGHPUT_MEASUREMENTS_PASS ' + str(out), flush=True)


if __name__ == '__main__':
    main()
