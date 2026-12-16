#!/usr/bin/env python3
"""Compare exact native VRAM paths and independent optimization switches.

This is a host benchmark, not measured Android/Adreno/physical bus bandwidth.
The same C++ fixture is compiled against the previous and candidate sources.
"""
from __future__ import annotations
import argparse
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

TOGGLES = {
    'read': 'REVERSE_WINDOWS_GPU_READ_VIEW',
    'write': 'REVERSE_WINDOWS_GPU_WRITE_VIEW',
    'digest': 'REVERSE_WINDOWS_QSSD_DIGEST8',
}
OBSERVABLES = ('case_id', 'family', 'operation', 'count', 'offset', 'working_set_bytes',
               'working_set_kind', 'iterations', 'requested_bytes', 'checksum', 'expected_checksum',
               'exact', 'verified_every_operation', 'poison_outside_timing', 'changed_write_sources',
               'durable_commits', 'reopened_logical_checksum', 'journal_checksum', 'journal_bytes', 'stream_exceeds_vram_cache',
               'cold_vram_cache', 'borrowed_view_consumer')

def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()

def write_json(path, value):
    Path(path).write_text(json.dumps(value, indent=2, sort_keys=True) + '\n')

def source_state(root):
    def git(*args):
        return subprocess.check_output(['git', '-C', str(root), *args], text=True).strip()
    return {'commit': git('rev-parse', 'HEAD'), 'tree': git('rev-parse', 'HEAD^{tree}'),
            'status': git('status', '--porcelain', '--untracked-files=normal').splitlines()}

def macros(enabled, bits):
    result = {macro: int(key in enabled) for key, macro in TOGGLES.items()}
    result.update(MUNDO_X_PC_STATE_RAM=1, MUNDO_X_RAM_BUS_BITS=bits,
                  MUNDO_X_EXPERIMENTAL_RAM_READ_SPANS=0, MUNDO_X_ETHER_UNIFIED_READ_PROBE=1,
                  MUNDO_X_ETHER_BULK_RULE_READ=1, MUNDO_X_ETHER_DENSE_WRITE_REUSE=1,
                  MUNDO_X_RAM_BUS512_REFINEMENT=1, MUNDO_X_RAM_BUS512_BULK=0,
                  REVERSE_WINDOWS_QSSD_READ_EXTENTS=1, REVERSE_WINDOWS_QSSD_REPEAT_HASH=0,
                  REVERSE_WINDOWS_NVME_PRP_SCRATCH=1, REVERSE_WINDOWS_GPU_CONTIGUOUS_COPY=0,
                  REVERSE_WINDOWS_GPU_RESIDENT_PRESENT=1, REVERSE_WINDOWS_EXPERIMENTAL_VRAM_BUS512=0,
                  REVERSE_WINDOWS_VRAM_BUS512_REFINEMENT=1, REVERSE_WINDOWS_VRAM_BUS512_BULK=0)
    return result

def validate(rows):
    if not rows or len({r['case_id'] for r in rows}) != len(rows):
        raise RuntimeError('Missing or duplicate cases')
    for row in rows:
        missing = set(OBSERVABLES) - row.keys()
        if missing or row['exact'] is not True or row['verified_every_operation'] is not True:
            raise RuntimeError('Missing exact-operation oracle: ' + str(missing))
        if (row['checksum'] != row['expected_checksum'] or row['iterations'] <= 0 or
                row['requested_bytes'] != row['count'] * row['iterations'] or
                not math.isfinite(row['elapsed_ns']) or row['elapsed_ns'] <= 0):
            raise RuntimeError('Invalid work or timing: ' + row['case_id'])

def compare(records, definitions, repetitions):
    groups = {}
    for entry in records:
        group = groups.setdefault(entry['variant'], {})
        key = (entry['repetition'], entry['result']['case_id'])
        if key in group:
            raise RuntimeError('Duplicate sample')
        group[key] = entry['result']
    pairs = []
    names = list(definitions)
    for i, before in enumerate(names):
        for after in names[i+1:]:
            old, new = definitions[before], definitions[after]
            changed = [k for k in old['defines'] if old['defines'][k] != new['defines'][k]]
            one = old['source'] == new['source'] and len(changed) == 1
            if one or (before, after) in [('baseline256','control256'), ('baseline256','all256'),
                                         ('baseline256','views256')]:
                pairs.append((before, after, changed, one))
    comparisons = []
    for before, after, changed, one in pairs:
        left, right = groups[before], groups[after]
        if left.keys() != right.keys():
            raise RuntimeError('Different work inventories: ' + before + '/' + after)
        case_ids = sorted({key[1] for key in left})
        for case in case_ids:
            samples = [(left[(r,case)], right[(r,case)]) for r in range(1,repetitions+1)]
            for a,b in samples:
                if {k:a[k] for k in OBSERVABLES} != {k:b[k] for k in OBSERVABLES}:
                    raise RuntimeError('Different work, durability, or payload: ' + case)
            a = statistics.median(x['elapsed_ns'] for x,y in samples)
            b = statistics.median(y['elapsed_ns'] for x,y in samples)
            requested = samples[0][0]['requested_bytes']
            comparisons.append({'case_id':case, 'before':before, 'after':after,
                'one_variable':one, 'changed_macros':changed, 'samples':repetitions,
                'before_median_ns':a, 'after_median_ns':b,
                'time_change_percent':100 * (b/a-1), 'throughput_change_percent':100 * (a/b-1),
                'before_mib_per_second':requested * 1e9 / a / (1<<20),
                'after_mib_per_second':requested * 1e9 / b / (1<<20),
                'faster_pairs':sum(y['elapsed_ns'] < x['elapsed_ns'] for x,y in samples),
                'pair_time_change_percent':[100*(y['elapsed_ns']/x['elapsed_ns']-1) for x,y in samples],
                'equal_work_payload_and_commits':True,
                'work':{k:samples[0][0][k] for k in OBSERVABLES}})
    return comparisons

def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--baseline', type=Path, required=True)
    p.add_argument('--candidate', type=Path, required=True)
    p.add_argument('--output', type=Path, required=True)
    p.add_argument('--repetitions', type=int, default=6)
    p.add_argument('--cxx', default='g++')
    p.add_argument('--smoke', action='store_true')
    p.add_argument('--require-aarch64', action='store_true')
    p.add_argument('--full-factorial', action='store_true')
    p.add_argument('--variants', help='Comma-separated subset of configured variants')
    p.add_argument('--suite', choices=('all','direct','c08'), default='all')
    a = p.parse_args()
    native = platform.machine().lower() in ('aarch64','arm64')
    if (a.require_aarch64 or not a.smoke) and not native:
        p.error('Use native ARM64 for measurements; --smoke only checks the local fixture')
    if not (1 if a.smoke else 3) <= a.repetitions <= 20:
        p.error('Use 3..20 rounds (1..20 for smoke)')
    base, candidate, out = a.baseline.resolve(), a.candidate.resolve(), a.output.resolve()
    if base == candidate or not base.is_dir() or not candidate.is_dir() or out.exists():
        p.error('Supply two source directories and a new output directory')
    out.mkdir(parents=True); (out/'binaries').mkdir()
    source = candidate/'tests/vram_transport_benchmark.cpp'
    manifest = {'schema':'prime-vram-transport-v3', 'status':'running',
        'started_utc':datetime.now(timezone.utc).isoformat(), 'native_arm64':native,
        'smoke_only':a.smoke, 'architecture':platform.machine(), 'repetitions':a.repetitions,
        'scope':'native host payload path; not phone APK, Direct3D, Adreno, or physical bus bandwidth',
        'harness':{'path':str(source), 'sha256':sha(source)}, 'sources':{}, 'variants':{}, 'commands':[],
        'compiler':subprocess.check_output([a.cxx,'--version'],text=True)}
    for label,tree in [('baseline',base),('candidate',candidate)]:
        manifest['sources'][label] = {key:source_state(tree/relative) for key,relative in
            [('prime','.'),('mundo_x','deps/mundo-X'),('qssd','deps/Virtual-qSSD-'),
             ('gpu_virtual','deps/GPU-VIRTUAL'),('reverse_pc','deps/REVERSE-PC')]}
        if not a.smoke and any(s['status'] for s in manifest['sources'][label].values()):
            raise RuntimeError('Measured source must be committed and clean: ' + label)
    affinity = sorted(os.sched_getaffinity(0)) if hasattr(os,'sched_getaffinity') else []
    manifest.update(available_cpus=affinity, measurement_cpu=affinity[0] if affinity else None)
    try: (out/'host.txt').write_text(subprocess.check_output(['lscpu'],text=True))
    except (OSError,subprocess.CalledProcessError): (out/'host.txt').write_text(platform.platform()+'\n')
    choices = [('baseline256','baseline',[],256), ('control256','candidate',[],256),
               ('read256','candidate',['read'],256), ('write256','candidate',['write'],256),
               ('digest256','candidate',['digest'],256),
               ('views256','candidate',['read','write'],256),
               ('views512','candidate',['read','write'],512)]
    if a.full_factorial:
        choices += [('read-digest256','candidate',['read','digest'],256),
                    ('write-digest256','candidate',['write','digest'],256)]
    choices += [('all256','candidate',list(TOGGLES),256), ('all512','candidate',list(TOGGLES),512)]
    if a.variants:
        requested = set(a.variants.split(','))
        if not requested <= {x[0] for x in choices}: p.error('Unknown selected variant')
        choices = [x for x in choices if x[0] in requested]
    lock = threading.Lock()
    def run(name, argv, measured=False):
        log = out/(name+'.log'); start=time.monotonic()
        def pin():
            if affinity and measured: os.sched_setaffinity(0,{affinity[0]})
        with log.open('wb') as f:
            r=subprocess.run(argv,stdout=f,stderr=subprocess.STDOUT,
                             preexec_fn=pin if measured and affinity else None,timeout=1800)
        item={'name':name,'argv':list(map(str,argv)),'returncode':r.returncode,
              'elapsed_seconds':time.monotonic()-start,'log':log.name,'sha256':sha(log),
              'affinity':[affinity[0]] if measured and affinity else affinity}
        with lock: manifest['commands'].append(item)
        if r.returncode: raise RuntimeError(name+' failed: '+str(log))
        return log
    specs=[]; records=[]
    try:
        for name,label,enabled,bits in choices:
            tree=base if label=='baseline' else candidate; defines=macros(enabled,bits)
            binary=out/'binaries'/name
            argv=[a.cxx,'-std=c++17','-O3','-DNDEBUG','-pthread','-frounding-math']
            argv += ['-D'+key+'='+str(value) for key,value in defines.items()]
            argv += ['-I'+str(tree/rel) for rel in ('src','deps/mundo-X/pc-android/native',
                      'deps/mundo-X/native/include','deps/Virtual-qSSD-/include','deps/GPU-VIRTUAL/include')]
            argv += [str(source),'-lz','-o',str(binary)]
            manifest['variants'][name]={'source':label,'defines':defines,'binary':str(binary.relative_to(out))}
            specs.append((name,binary,argv))
        with ThreadPoolExecutor(max_workers=2) as pool:
            pending=[pool.submit(run,'compile-'+name,argv) for name,binary,argv in specs]
            for future in pending: future.result()
        for name,binary,argv in specs: manifest['variants'][name]['sha256']=sha(binary)
        with (out/'measurements.jsonl').open('w') as f:
            for repetition in range(1,a.repetitions+1):
                order=specs if repetition%2 else list(reversed(specs))
                for name,binary,_ in order:
                    argv=[str(binary),'--suite',a.suite] + (['--smoke'] if a.smoke else [])
                    log=run(f'run-{repetition}-{name}',argv,measured=True)
                    rows=[json.loads(line) for line in log.read_text().splitlines() if line.strip()]
                    validate(rows)
                    for row in rows:
                        entry={'variant':name,'repetition':repetition,'result':row}; records.append(entry)
                        f.write(json.dumps(entry,sort_keys=True)+'\n')
                    f.flush(); print(f'Round {repetition}/{a.repetitions}: {name}, {len(rows)} exact cases',flush=True)
        write_json(out/'comparisons.json',compare(records,manifest['variants'],a.repetitions))
        manifest.update(status='pass',rows=len(records))
    finally:
        manifest['finished_utc']=datetime.now(timezone.utc).isoformat()
        manifest['outputs_sha256']={x.name:sha(x) for x in out.iterdir() if x.is_file() and x.name!='manifest.json'}
        write_json(out/'manifest.json',manifest)
    print('VRAM_TRANSPORT_MEASUREMENTS_PASS '+str(out),flush=True)

if __name__=='__main__': main()
