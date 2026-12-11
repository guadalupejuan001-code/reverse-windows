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
        'current':'4c993f90ec77b4443d66f6d26a287e78e9224024'}
PRIME_REVISIONS = {'bbfce9a9b0785eb4fd8bab3d74019a88040c35cc'}
COMMANDS_SHA256 = '1d25a3a0aedef4b94f8b55af1e3cfaaf3f8eba431175a9b9bfb932739bb95382'
FLAGS = ['--target=aarch64-none-linux-android26',
 '-DMUNDO_X_CI_MULSUB32_HOOK=1',
 '-DMUNDO_X_ETHER_BULK_RULE_READ=1',
 '-DMUNDO_X_ETHER_DENSE_WRITE_REUSE=1',
 '-DMUNDO_X_ETHER_UNIFIED_READ_PROBE=1',
 '-DMUNDO_X_EXPERIMENTAL_RAM_READ_SPANS=0',
 '-DMUNDO_X_PC_ETHER_NEXT=1',
 '-DMUNDO_X_PC_STATE_RAM=1',
 '-DMUNDO_X_RAM_BUS512_BULK=1',
 '-DMUNDO_X_RAM_BUS512_REFINEMENT=1',
 '-DMUNDO_X_RAM_BUS_BITS=512',
 '-DPRIME_HAVE_LIBTPMS=1',
 '-DPRIME_HAVE_OPENSSL=1',
 '-DREVERSE_WINDOWS_EXPERIMENTAL_VRAM_BUS512=1',
 '-DREVERSE_WINDOWS_GLES_GUEST=1',
 '-DREVERSE_WINDOWS_GPU_CONTIGUOUS_COPY=0',
 '-DREVERSE_WINDOWS_GPU_READ_VIEW=1',
 '-DREVERSE_WINDOWS_GPU_RESIDENT_PRESENT=1',
 '-DREVERSE_WINDOWS_GPU_WRITE_VIEW=1',
 '-DREVERSE_WINDOWS_JIT_CACHE_BUDGET_MIB=512ULL',
 '-DREVERSE_WINDOWS_NVME_PRP_SCRATCH=1',
 '-DREVERSE_WINDOWS_QRAM_ISO_REFERENCES=1',
 '-DREVERSE_WINDOWS_QRAM_PACKED=1',
 '-DREVERSE_WINDOWS_QSSD_DIGEST8=1',
 '-DREVERSE_WINDOWS_QSSD_READ_EXTENTS=1',
 '-DREVERSE_WINDOWS_QSSD_REPEAT_HASH=0',
 '-DREVERSE_WINDOWS_VRAM_BUS512_BULK=1',
 '-DREVERSE_WINDOWS_VRAM_BUS512_REFINEMENT=1',
 '-DREVERSE_WINDOWS_WORK_CLOCK_STEPS_PER_SECOND=32000000ULL',
 '-DREVERSE_WINDOWS_WORK_CLOCK_TURN_STEPS=512U',
 '-DREVERSE_WINDOWS_ZERO_FILL_BURST_PAGES=64U',
 '-Dreverse_windows_android_EXPORTS',
 '-g',
 '-DANDROID',
 '-fdata-sections',
 '-ffunction-sections',
 '-funwind-tables',
 '-fstack-protector-strong',
 '-no-canonical-prefixes',
 '-D__BIONIC_NO_PAGE_SIZE_MACRO',
 '-D_FORTIFY_SOURCE=2',
 '-Wformat',
 '-Werror=format-security',
 '-O3',
 '-DNDEBUG',
 '-fPIC',
 '-fvisibility=hidden',
 '-frounding-math',
 '-pthread']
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
    ap.add_argument('--cxx-flag',action='append',default=[])
    ap.add_argument('--trials',type=int,default=12)
    ap.add_argument('--smoke',action='store_true')
    ndk=ap.add_mutually_exclusive_group(required=True)
    ndk.add_argument('--compile-ndk',type=Path)
    ndk.add_argument('--run-ndk',type=Path)
    args=ap.parse_args()
    if args.trials<3: ap.error('three paired trials minimum')
    if platform.machine() not in ('aarch64','arm64') and not args.compile_ndk: ap.error('native AArch64 required')
    compiler=os.getenv('CXX','c++')
    FLAGS.extend(args.cxx_flag)
    FLAGS.extend(['-static','-Wl,-u,ndk_alignment_tls','-Wl,--strip-debug'])
    prime_sha=git(PRIME,'rev-parse','HEAD').decode().strip()
    assert prime_sha in PRIME_REVISIONS
    assert git(MUNDO,'rev-parse','HEAD').decode().strip()==REVS['current']
    # The fixture, shared byte sequences and window weights must be byte-for-byte the 112 fixtures.
    checked=[*EXPS.values(), PRIME/'experiments/jit-retirement-cost/fixtures.hpp', PRIME/'experiments/laplace12-boot-cost/windows.json']
    for path in checked:
        snapshot='933a121777ffdba07cf7919f1ef1c22f33ea3648' if 'laplace12-boot-cost' in str(path) else '311f0ce'
        assert path.read_bytes()==git(PRIME,'show',snapshot+':'+str(path.relative_to(PRIME)))
    windows=json.loads(checked[-1].read_text())['110']['checkpoints']
    mix=[str(c['scalar_steps']) for c in windows]
    cpu=min(os.sched_getaffinity(0))
    experiments={'empty_declines': {'patches': ['empty_declines.patch']}, 'probe_normal': {'patches': ['ablations.patch']}}
    patch_hashes={'ablations.patch': 'bce5d357b1bf11d78294137287d0b8d3e4719955699e118d027b3d9a78ae60d3',
 'empty_declines.patch': '193c6e92e518798ac7171fe746d872f4465fdc7699908a08a8279637ff00a3dc'}
    patch_dir = Path(__file__).resolve().parent
    for filename, expected in patch_hashes.items():
        if digest(patch_dir / filename) != expected:
            raise ValueError(f'Mismatched input patch: {filename}')
    variants=REVS.copy()
    variants.update(dict.fromkeys(experiments,REVS['current']))
    per_variant = {v:[*FLAGS, f'-DREVERSE_MUNDO_X_SOURCE_SHA="{r}"'] for v,r in variants.items()}
    for label, control in experiments.items():
        per_variant[label].extend(control.get('flags', []))
    controls = {'probe_normal':0, 'skip_publication':1, 'skip_validation':2, 'skip_bytes':3}
    candidates = [v for v in variants if v!='probe_normal'] + list(controls)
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
            assert metadata['compile_commands_sha256']==COMMANDS_SHA256 and metadata['per_variant_flags']==per_variant
            assert metadata['patches']==patch_hashes and metadata['experiments']==experiments
            assert '18.0.3' in metadata['compiler']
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
            packed=git(MUNDO,'archive',rev,'pc-android/native','native/include','native/src/ether_transform.cpp','native/src/ether_neon.cpp')
            with tarfile.open(fileobj=io.BytesIO(packed)) as a: a.extractall(tree,filter='data')
            for patch in experiments.get(v,{}).get('patches',[]):
                subprocess.run(['git','apply','--no-index',patch_dir/patch],cwd=tree,check=True)
            for kind,source in EXPS.items():
                exe=artifact/(kind+'-'+v)
                if v=='probe_normal':
                    wrapper=tmp/(kind+'-control.cpp')
                    wrapper.write_text(f'#include "{source}"\n'+'''#include <cstdlib>
namespace {
struct SetRuntimeProbe {
    SetRuntimeProbe() {
        const char *mode = std::getenv("STAGE1_CONTROL");
        if (!mode || mode[0] < '0' || mode[0] > '3' || mode[1]) std::abort();
        cosmic_pc::Cpu::fallback_cost_control = unsigned(mode[0]-'0');
    }
} set_runtime_probe;
}
''')
                    source=wrapper
                cmd=[compiler,*per_variant[v],tmp/'tls.o',f'-DHAVE_GENERATIONS={int(v!="110")}',f'-I{tree}',f'-I{tree/"native/include"}',source,tree/'native/src/ether_transform.cpp',tree/'native/src/ether_neon.cpp','-lz','-o',exe]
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
                'patches':patch_hashes,'experiments':experiments,
                'compile_commands_sha256':COMMANDS_SHA256, 'per_variant_flags':per_variant,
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
            order=list(candidates)
            # Each variant occupies each position once in each direction.
            shift = ((t-1) // 2) % len(order)
            order = order[shift:]+order[:shift]
            if t%2:order.reverse()
            for v in order:
                result[v]={}
                binary_name = 'probe_normal' if v in controls else v
                control = controls.get(v, 0)
                for kind in (('jit','windows') if t%2 else ('windows','jit')):
                    args_for_exe=[str(t)]+(['--scalar-smoke'] if args.smoke else []) if kind=='jit' else [str(16384 if args.smoke else 128),str(t),*mix]
                    lines=subprocess.check_output([tmp/(kind+'-'+binary_name),*args_for_exe],text=True,env={**os.environ,'STAGE1_CONTROL':str(control)}).splitlines()
                    rows=[json.loads(line) for line in lines];result[v][kind]=rows
                    seen=set()
                    for row in rows:
                        k=(kind,row['fixture'],row.get('mode',''),row.get('reuse',row.get('window')))
                        state_key=(k[0],k[1],k[3])
                        if states.setdefault(state_key,row['state'])!=row['state']: raise ValueError(f'architectural state mismatch {v} {k}')
                        if k in seen:raise ValueError(f'duplicate fixture {k}')
                        seen.add(k)
                        if kind=='jit':
                            route=tuple(row[x] for x in ('hits','blocks','translated','compiles'))
                            if routes.setdefault(k,route)!=route: raise ValueError(f'JIT dispatch changed {v} {k}')
                        if kind=='windows':
                            route=tuple(row[x] for x in ('steps','scalar','native','hits','native_blocks'))
                            if routes.setdefault(k,route)!=route:
                                raise ValueError(f'Windows dispatch changed {v} {k}')
                        if not t:continue
                        if kind=='jit' and row['reuse']!=(3 if args.smoke else 1000): continue
                        divisor=row['sites']*row['reuse'] if kind=='jit' else row['steps'] or 24
                        samples.setdefault(k,{}).setdefault(v,[]).append(row['ns']/divisor)
                    if expected_keys.setdefault(kind,seen)!=seen: raise ValueError(f'incomplete rows {v} {kind}')
                    if kind=='jit' and len(seen)!=54: raise ValueError('JIT workload incomplete')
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
            for ref in ('110','112','current','probe_normal'):
                row['vs_'+ref+'_pct']=quant([100*(b/a-1) for a,b in zip(values[ref],run)])
            summary.append(row)
    output={'host':platform.machine(),'hardware':Path('/proc/cpuinfo').read_text()[:1800],'cpu':cpu,
            'compiler':metadata['compiler'],'ndk':metadata,
            'flags':FLAGS,'prime':prime_sha,'engines':variants,'runtime_controls':controls,
            'experimental_patch':patch_hashes,
            'fixtures':{str(p.relative_to(PRIME)):digest(p) for p in checked},'trials':args.trials,
            'scale':16384 if args.smoke else 128,'smoke':args.smoke,'summary':summary,'raw':observations}
    args.output.write_text(json.dumps(output,separators=(',',':'))+'\n')
    print('STAGE1_FINAL_PROBE_PASS')

if __name__=='__main__': main()
