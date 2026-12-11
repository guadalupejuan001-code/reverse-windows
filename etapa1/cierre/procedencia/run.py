#!/usr/bin/env python3
"""Reproduce Samsung checkpoint scalar proportions on pinned native ARM64 with exact historical engines."""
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
MUNDO = HERE.parent / 'Prime/deps/mundo-X'
REVISIONS = {
    '110': '986362bcb834f3a85deb61739e361ea0e494fd18',
    '111': '00bd2767fbe5874d9faed3d77d8ee8619a42875b',
    '112': 'd56e456fe565475ae7b4fa842e57edcc28eea4b9'
}
VARIANTS = ['110','112','112_fixed_prefix','112_compact_prefix']
FLAGS = ['-std=c++17', '-O2', '-DNDEBUG', '-pthread', '-frounding-math', '-DMUNDO_X_PC_STATE_RAM=1',
         '-DMUNDO_X_RAM_BUS_BITS=512', '-DMUNDO_X_RAM_BUS512_BULK=1']


def remove_body(source, signature, replacement):
    if source.count(signature) != 1:
        raise ValueError(f'ambiguous signature {signature}')
    start = source.index('{', source.index(signature))
    depth = 1
    index = start + 1
    while depth:
        depth += (source[index] == '{') - (source[index] == '}')
        index += 1
    return source[:start+1] + replacement + source[index-1:]


def ablate(source, variant):
    if variant == '112_without_scalar_provenance':
        for name, body in [('unsigned decline_scalar(Fallback', 'return 0;'),
                           ('Fallback take_scalar_fallback(Fallback', 'return Fallback::NoOrdinaryAttempt;'),
                           ('void record_scalar_fallback(retirement::Family', '')]:
            source = remove_body(source, name, body)
    if variant == '112_without_direct_memory_tags':
        marker = 'if (observed_loop_.active || memory_families)'
        if source.count(marker) != 1:
            raise ValueError('direct memory tag mutation missing')
        # Keep the pending loop observer and all few_rounds decisions intact.
        source = source.replace(marker, 'if (observed_loop_.active)')
    return source


def optimize_prefix(root, compact):
    cpu = root / 'pc-android/native/x86_cpu.hpp'
    arm = root / 'pc-android/native/x86_ether_arm64.inc'
    c = cpu.read_text()
    e = arm.read_text()
    old = 'const std::uint8_t* bytes = nullptr, unsigned checked = 0,'
    assert c.count(old) == 1 and e.count('reason, evidence->bytes.data(), evidence->checked_bytes') == 1
    c = c.replace(old, 'const std::array<std::uint8_t, ether_arm64::Block::kMaxBytes>* bytes = nullptr, unsigned checked = 0,')
    c = c.replace('if (p.checked) std::copy_n(bytes, p.checked, p.bytes.begin());',
                  'if (p.checked) std::memcpy(p.bytes.data(), bytes->data(), p.bytes.size());')
    if compact:
        old = '''  struct {
    Fallback reason = Fallback::NoOrdinaryAttempt;
    std::uint64_t sequence = 0, rip = 0, root = 0, epoch = 0, physical = 0, version = 0;
    std::uint16_t cs = 0;
    bool long_mode = false;
    unsigned checked = 0;
    std::array<std::uint8_t, 15> bytes{};
  } pending_fallback_;'''
        new = '''  struct {
    std::uint64_t sequence = 0, rip = 0, root = 0, epoch = 0, physical = 0, version = 0;
    std::uint16_t cs = 0;
    Fallback reason = Fallback::NoOrdinaryAttempt;
    bool long_mode = false;
    std::uint8_t checked = 0;
    std::array<std::uint8_t, 15> bytes{};
  } pending_fallback_;'''
        assert c.count(old) == 1
        c = c.replace(old, new)
    e = e.replace('reason, evidence->bytes.data(), evidence->checked_bytes',
                  'reason, &evidence->bytes, evidence->checked_bytes')
    cpu.write_text(c)
    arm.write_text(e)


def quantiles(values):
    q = statistics.quantiles(values, n=10, method='inclusive')
    return {'median': statistics.median(values), 'p10': q[0], 'p90': q[8]}


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--output', required=True, type=Path)
    ap.add_argument('--trials', type=int, default=10)
    ap.add_argument('--scale', type=int, default=128,
                    help='scale applied to physical 50,000,000 guest-step windows')
    ap.add_argument('--scalar-smoke', action='store_true')
    args = ap.parse_args()
    if args.trials < 3 or not 1 <= args.scale <= 16384:
        ap.error('at least three trials and a scale between 1 and 16384 are required')
    if not args.scalar_smoke and platform.machine() not in ('aarch64', 'arm64'):
        ap.error('native ARM64 required for timings')
    cpu = min(os.sched_getaffinity(0))
    os.sched_setaffinity(0, {cpu})
    windows = json.loads((HERE/'windows.json').read_text())
    assert all(c['to_steps'] - c['from_steps'] == 50_000_000 for w in windows.values() for c in w['checkpoints'])
    assert [c['from_steps'] for c in windows['110']['checkpoints']] == [c['from_steps'] for c in windows['112']['checkpoints']]
    weights = [str(c['scalar_steps']) for c in windows['110']['checkpoints']]
    scale = 16384 if args.scalar_smoke else args.scale
    trials = []
    distributions = {}
    comparisons = [('110','112'), *[('112',v) for v in VARIANTS[2:]], *[('110',v) for v in VARIANTS[2:]]]
    with tempfile.TemporaryDirectory(prefix='boot-cost-') as tmp:
        directory = Path(tmp)
        for variant in VARIANTS:
            root = directory / f'{variant}-src'
            revision = REVISIONS[variant[:3]]
            data = subprocess.check_output(['git', '-C', MUNDO, 'archive', revision, 'pc-android/native', 'native/include'])
            with tarfile.open(fileobj=io.BytesIO(data)) as pack:
                pack.extractall(root, filter='data')
            if variant not in REVISIONS:
                optimize_prefix(root, variant.endswith('compact_prefix'))
            subprocess.run([os.getenv('CXX', 'c++'), *FLAGS, f'-DHAVE_GENERATIONS={int(variant.startswith("112"))}',
                            f'-I{root}', f'-I{root/"native/include"}', HERE/'benchmark.cpp',
                            '-lz', '-o', directory/variant], check=True)
        for trial in range(args.trials+1):
            result = {}
            keys = None
            states = {}
            versions = VARIANTS[trial%len(VARIANTS):]+VARIANTS[:trial%len(VARIANTS)]
            if trial%2:
                versions.reverse()
            for version in versions:
                out = subprocess.check_output([directory/version, str(scale), str(trial), *weights], text=True)
                points = {}
                for line in out.splitlines():
                    row = json.loads(line)
                    key = (row['fixture'], row['window'])
                    if key in points or states.setdefault(key,row['state']) != row['state']:
                        raise ValueError(f'architectural state or retirement diverged at {key} in {version}')
                    points[key] = row
                if keys is None:
                    keys = set(points)
                if keys != set(points) or len(keys) != 22:
                    raise ValueError(f'fixture omitted at {version}')
                result[version] = points
            if not args.scalar_smoke:
                for version in versions:
                    pts = result[version]
                    if pts[('native_memory_repeated',-1)]['native'] == 0 or pts[('scalar_call_ret',-1)]['scalar'] == 0:
                        raise ValueError(f'native memory or scalar fallback did not execute in {version}')
            if not trial:
                continue
            trials.append({v:list(points.values()) for v,points in result.items()})
            for key in sorted(keys):
                comp = distributions.setdefault(key,{})
                for a,b in comparisons:
                    before, after = (result[v][key]['ns'] for v in (a,b))
                    comp.setdefault(f'{b}_vs_{a}_pct',[]).append(100*(after/before-1))
            print(f'BOOT_COST_TRIAL_PASS {trial}/{args.trials}', flush=True)
    summary = [{'fixture':k[0], 'window':k[1], **{name:quantiles(values) for name,values in cs.items()}}
               for k,cs in distributions.items()]
    report = {'revisions':REVISIONS,'host':platform.machine(),'pinned_cpu':cpu,'flags':FLAGS,
              'compiler':subprocess.check_output([os.getenv('CXX','c++'),'--version'],text=True).splitlines()[0],
              'physical_windows':windows,'scale':scale,'raw':trials,'scalar_smoke':args.scalar_smoke,
              'summary':[] if args.scalar_smoke else summary}
    args.output.write_text(json.dumps(report, separators=(',',':'))+'\n')
    for s in report['summary']:
        if s['window'] == -1 or s['fixture'] == 'snapshot':
            print(s['fixture'],s['window'],{k:v for k,v in s.items() if k.endswith('_pct')})
    print(f"BOOT_COST_PASS variants={len(VARIANTS)} trials={args.trials} windows=8")

if __name__ == '__main__':
    main()
