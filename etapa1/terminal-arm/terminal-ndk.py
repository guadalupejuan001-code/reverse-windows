#!/usr/bin/env python3
"""Run complete retired-state comparisons against two exact historical engines on native ARM."""
import argparse
import hashlib
import io
import json
import os
from pathlib import Path
import platform
import statistics
import subprocess
import tarfile
import tempfile

PRIME = Path.cwd()
MUNDO = PRIME / 'deps/mundo-X'
REVS = {'110':'986362bcb834f3a85deb61739e361ea0e494fd18', '112':'d56e456fe565475ae7b4fa842e57edcc28eea4b9',
        'integrated':'0900f5cc563997d0ad2fc0d8811a417ba03a2198'}
PRIME_REVISIONS = {'410e827d0cd5d14409ae297abdb8dd7c9f7418f9','c05af5bbd5f452a0bdf69d9e7326db9fa814d3a5','1b09ef82739f24b21f1e91bcf1446167980204a8'}
FLAGS = ['-std=c++17','-O2','-DNDEBUG','-frounding-math','-pthread',
         '-DMUNDO_X_PC_STATE_RAM=1','-DMUNDO_X_RAM_BUS_BITS=512','-DMUNDO_X_RAM_BUS512_BULK=1']
EXPS = {'jit':PRIME/'experiments/jit-retirement-cost/benchmark.cpp',
        'windows':PRIME/'experiments/laplace12-boot-cost/benchmark.cpp'}


def quant(values):
    p = statistics.quantiles(values, n=10, method='inclusive')
    return {'median':statistics.median(values),'p10':p[0],'p90':p[8]}


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def git(root,*args):
    return subprocess.check_output(['git','-C',root,*args])


def main():
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--output',type=Path,required=True)
    ap.add_argument('--extra-patch',type=Path,help='additional unshipped control based on the integrated commit')
    ap.add_argument('--trials',type=int,default=12)
    ap.add_argument('--smoke',action='store_true')
    ndk=ap.add_mutually_exclusive_group(required=True)
    ndk.add_argument('--compile-ndk',type=Path)
    ndk.add_argument('--run-ndk',type=Path)
    args=ap.parse_args()
    if args.trials<3: ap.error('three paired trials minimum')
    if platform.machine() not in ('aarch64','arm64') and not args.compile_ndk: ap.error('native AArch64 required')
    compiler=os.getenv('CXX','c++')
    FLAGS.extend(['-fPIC','-fvisibility=hidden','-static','-Wl,-u,ndk_alignment_tls'])
    prime_sha=git(PRIME,'rev-parse','HEAD').decode().strip()
    assert prime_sha in PRIME_REVISIONS
    assert git(MUNDO,'rev-parse','HEAD').decode().strip()==REVS['integrated']
    # The fixture, shared byte sequences and window weights must be byte-for-byte the 112 fixtures.
    checked=[*EXPS.values(), PRIME/'experiments/jit-retirement-cost/fixtures.hpp', PRIME/'experiments/laplace12-boot-cost/windows.json']
    for path in checked:
        snapshot='933a121777ffdba07cf7919f1ef1c22f33ea3648' if 'laplace12-boot-cost' in str(path) else '311f0ce'
        assert path.read_bytes()==git(PRIME,'show',snapshot+':'+str(path.relative_to(PRIME)))
    windows=json.loads(checked[-1].read_text())['110']['checkpoints']
    mix=[str(c['scalar_steps']) for c in windows]
    cpu=min(os.sched_getaffinity(0))
    variants=REVS.copy()
    if args.extra_patch: variants['terminal']=REVS['integrated']
    EXPS['terminal'] = Path(__file__).resolve().with_name('terminal-bench.cpp')
    observations=[]
    samples={}
    with tempfile.TemporaryDirectory(prefix='stage1-final-compare-') as temp:
        tmp=Path(temp)
        artifact = args.compile_ndk or args.run_ndk
        build_info = artifact / 'manifest.json'
        artifact.mkdir(parents=True,exist_ok=True)
        executable_names = [kind+'-'+v for v in variants for kind in EXPS]
        if args.run_ndk:
            metadata = json.loads(build_info.read_text())
            assert metadata['prime'] == prime_sha and metadata['revisions'] == variants and metadata['flags'] == FLAGS
            assert metadata['hashes'] == {name:digest(artifact / name) for name in executable_names}
            assert metadata['sources'] == {key:digest(file) for key,file in EXPS.items()}
            for name in executable_names:
                binary=artifact / name
                binary.chmod(0o700)
                (tmp / name).symlink_to(binary)
        else:
            tls_source=tmp/'tls.cpp'
            tls_source.write_text('extern "C" { alignas(64) __thread int ndk_alignment_tls; }\n')
            subprocess.run([compiler,'-fno-emulated-tls','-c',tls_source,'-o',tmp/'tls.o'], check=True)
        builds=[]
        for v,rev in (variants.items() if args.compile_ndk else []):
            tree=tmp/v
            packed=git(MUNDO,'archive',rev,'pc-android/native','native/include')
            with tarfile.open(fileobj=io.BytesIO(packed)) as a: a.extractall(tree,filter='data')
            if v=='terminal':
                subprocess.run(['git','apply','--no-index','-'],cwd=tree,input=args.extra_patch.read_bytes(),check=True)
            for kind,source in EXPS.items():
                exe=artifact/(kind+'-'+v)
                cmd=[compiler,*FLAGS,tmp/'tls.o',f'-DHAVE_GENERATIONS={int(v!="110")}',f'-I{PRIME}',f'-I{tree}',f'-I{tree/"native/include"}',source,'-lz','-o',exe]
                builds.append(subprocess.Popen(cmd))
                if len(builds)==2:
                    for build in builds:
                        if build.wait():raise RuntimeError('compile failed')
                    builds=[]
            print('BUILT',v,flush=True)
        for build in builds:
            if build.wait():raise RuntimeError('compile failed')
        if args.compile_ndk:
            metadata = {
                'prime':prime_sha, 'revisions':variants, 'flags':FLAGS,
                'compiler':subprocess.check_output([compiler,'--version'],text=True).splitlines()[0],
                'hashes':{name:digest(artifact / name) for name in executable_names},
                'sources':{key:digest(file) for key,file in EXPS.items()}}
            build_info.write_text(json.dumps(metadata,sort_keys=True))
            return
        os.sched_setaffinity(0,{cpu})
        for t in range(args.trials+1):
            result={}
            states, routes={},{}
            expected_keys={}
            order=list(variants)
            order=order[t%len(order):]+order[:t%len(order)]
            if t%2:order.reverse()
            for v in order:
                result[v]={}
                for kind in (('jit','windows','terminal') if t%2 else ('terminal','windows','jit')):
                    args_for_exe=[str(t)]+(['--scalar-smoke'] if args.smoke else []) if kind=='jit' else [str(16384 if args.smoke else 128),str(t),*mix]
                    if kind=='terminal':
                        args_for_exe=['50000',str(t % 2)]
                    lines=subprocess.check_output([tmp/(kind+'-'+v),*args_for_exe],text=True).splitlines()
                    rows=[json.loads(line) for line in lines];result[v][kind]=rows
                    seen=set()
                    for row in rows:
                        k=(kind,row['fixture'],row.get('mode',''),row.get('reuse',row.get('window',-1)))
                        state_key=(k[0],k[1],k[3])
                        if states.setdefault(state_key,row['state'])!=row['state']: raise ValueError(f'architectural state mismatch {v} {k}')
                        if k in seen:raise ValueError(f'duplicate fixture {k}')
                        seen.add(k)
                        if kind=='jit':
                            route=tuple(row[x] for x in ('hits','blocks','translated','compiles'))
                            if routes.setdefault(k,route)!=route: raise ValueError(f'JIT dispatch changed {v} {k}')
                        if kind=='terminal':
                            if routes.setdefault(k,row['routes'])!=row['routes']: raise ValueError(f'terminal dispatch changed {v} {k}')
                            if row['routes'][0]!=100000 or row['state'][:2]!=[200000,200000]: raise ValueError('wrong terminal route')
                        if not t:continue
                        if kind=='jit' and row['reuse']!=(3 if args.smoke else 1000): continue
                        divisor=row['sites']*row['reuse'] if kind=='jit' else 50000 if kind=='terminal' else row['steps'] or 24
                        samples.setdefault(k,{}).setdefault(v,[]).append(row['ns']/divisor)
                    if expected_keys.setdefault(kind,seen)!=seen: raise ValueError(f'incomplete rows {v} {kind}')
                    if kind=='terminal' and len(seen)!=2: raise ValueError('terminal workload incomplete')
                    if kind=='windows' and len(seen)!=22: raise ValueError('windows workload incomplete')
                    if t and kind=='windows':
                        for name in ('window_register','window_memory'):
                            group=[r for r in rows if r['fixture']==name]
                            samples.setdefault(('windows',name,'pooled',-2),{}).setdefault(v,[]).append(sum(r['ns'] for r in group)/sum(r['steps'] for r in group))
            if t:observations.append(result)
            print('FINAL_TRIAL_PASS',t,flush=True)
    summary=[]
    for (kind,name,mode,w),values in sorted(samples.items()):
        for v,run in values.items():
            row={'experiment':kind,'fixture':name,'mode':mode,'index':w,'variant':v,'ns':quant(run)}
            for ref in ('110','112','integrated'):
                row['vs_'+ref+'_pct']=quant([100*(b/a-1) for a,b in zip(values[ref],run)])
            summary.append(row)
    output={'host':platform.machine(),'hardware':Path('/proc/cpuinfo').read_text()[:1800],'cpu':cpu,
            'compiler':metadata['compiler'],'ndk':metadata,
            'flags':FLAGS,'prime':prime_sha,'engines':variants,
            'terminal_fixture':digest(EXPS['terminal']),'experimental_patch':digest(args.extra_patch) if args.extra_patch else None,
            'fixtures':{str(p.relative_to(PRIME)):digest(p) for p in checked},'trials':args.trials,
            'scale':16384 if args.smoke else 128,'smoke':args.smoke,'summary':summary,'raw':observations}
    args.output.write_text(json.dumps(output,separators=(',',':'))+'\n')
    print('STAGE1_FINAL_PROBE_PASS')

if __name__=='__main__': main()
