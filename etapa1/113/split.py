#!/usr/bin/env python3
"""Exact engine change-group isolation using the unchanged 112 retirement-cost fixture."""
import argparse
import hashlib
import io
import json
import os
from pathlib import Path
import platform
import re
import statistics
import subprocess
import tarfile
import tempfile

PRIME = Path.cwd()
MUNDO = PRIME / 'deps/mundo-X'
SOURCE = PRIME / 'experiments/jit-retirement-cost/benchmark.cpp'
BASE = 'd56e456fe565475ae7b4fa842e57edcc28eea4b9'
FULL = 'fad544b24e3cae7551614ea465abae474d37a6fd'
PLAN = 'native/include/mundo_x/laplace/plan.hpp'
CPU = 'pc-android/native/x86_cpu.hpp'
MEM = 'pc-android/native/x86_memory_law.inc'
JIT = 'pc-android/native/x86_ether_arm64.inc'
FILES = [PLAN, CPU, MEM, JIT]
GROUPS = {
    PLAN: {'sum': {733}},
    MEM: {'sum': {63,77}, 'layout': {279,292,374}, 'part4': {350,414}},
    CPU: {'layout': {938,2563}, 'part4': {912,1645,2290,2394,2410,2426,2458,2468,5724,5736}},
    JIT: {'part4': {1147}},
}
VARIANTS = {'112': set(), 'full': {'sum','layout','part4'}, 'sum_only': {'sum'},
            'counter_only': {'layout','part4'}, 'layout_only': {'layout'}, 'part4_only': {'part4'},
            'full_static_route_tail_fields': {'sum','layout','part4'}}
FLAGS = ['-std=c++17','-O2','-DNDEBUG','-frounding-math','-pthread','-DMUNDO_X_PC_STATE_RAM=1',
         '-DMUNDO_X_RAM_BUS_BITS=512','-DMUNDO_X_RAM_BUS512_BULK=1']


def git(*args):
    return subprocess.check_output(['git','-C',MUNDO,*args])


def split_patch(groups):
    out = []
    for file in FILES:
        src = git('diff','--no-ext-diff',BASE,FULL,'--',file).decode().splitlines(keepends=True)
        starts = [i for i,l in enumerate(src) if l.startswith('@@ ')]
        selected = []
        seen = set()
        for i,nxt in zip(starts, starts[1:]+[len(src)]):
            pos = int(re.match(r'@@ -(\d+)',src[i]).group(1))
            matches = [g for g,poss in GROUPS[file].items() if pos in poss]
            if len(matches)!=1: raise ValueError(f'unmapped {file} line {pos}')
            seen.add(pos)
            if matches[0] in groups: selected.extend(src[i:nxt])
        assert seen == set.union(*GROUPS[file].values())
        if selected: out.extend(src[:starts[0]] + selected)
    return ''.join(out)


def change(s,old,new):
    if s.count(old)!=1: raise ValueError(f'anchor mismatch: {old}')
    return s.replace(old,new)


def static_route_tail(root):
    f=root/CPU
    s=f.read_text()
    s=change(s,'  void retire_ether_decoded_block(','  template<std::uint64_t ObservedPlanWork::*route = &ObservedPlanWork::decoded>\n  void retire_ether_decoded_block(')
    s=change(s,'unsigned memory_families = 0,\n                                  std::uint64_t ObservedPlanWork::*route = &ObservedPlanWork::decoded);','unsigned memory_families = 0);')
    s=change(s,'inline void Cpu::retire_ether_decoded_block(','template<std::uint64_t Cpu::ObservedPlanWork::*route>\ninline void Cpu::retire_ether_decoded_block(')
    s=change(s,'unsigned memory_families,\n                                            std::uint64_t ObservedPlanWork::*route) {','unsigned memory_families) {')
    work='    ObservedPlanWork nonaffine_exit_work{}, outside_domain_work{};\n'
    layouts='    std::uint64_t ordered_overlap_copy_steps = 0, ordered_gapped_store_steps = 0;\n    std::uint64_t ordered_layout_witnessed_steps = 0;  // union of these two tags\n'
    plan='    PlanGroup plan_group = nullptr;\n'
    s=change(change(change(s,work,''),layouts,''),plan,'')
    stats_end='  };\n  const EvolutionStats& evolution_stats()'
    s=change(s,stats_end,work+layouts+stats_end)
    s=change(s,'  } observed_loop_;',plan+'  } observed_loop_;')
    f.write_text(s)
    f=root/JIT
    s=f.read_text()
    s=change(s,'retire_ether_decoded_block(block, entry.bytes.data(), origin, taken, retired, entry.decoded->memory_family_mask,\n                            &ObservedPlanWork::translated);','retire_ether_decoded_block<&ObservedPlanWork::translated>(block, entry.bytes.data(), origin, taken, retired, entry.decoded->memory_family_mask);')
    f.write_text(s)


def main():
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--output',type=Path,required=True)
    ap.add_argument('--smoke',action='store_true')
    ap.add_argument('--trials',type=int,default=12)
    args=ap.parse_args()
    if not args.smoke and platform.machine() not in {'aarch64','arm64'}: ap.error('native ARM64 required')
    if args.trials<3: ap.error('three paired trials minimum')
    compiler=os.environ.get('CXX','c++')
    cpu=min(os.sched_getaffinity(0))
    observations=[]
    digests={}
    with tempfile.TemporaryDirectory(prefix='sum-observer-split-') as td:
        tmp=Path(td)
        data=git('archive',BASE,'native/include','pc-android/native')
        builds=[]
        # Compile on the allocated ARM runner's cores; pin timing to one core afterwards.
        for variant,groups in VARIANTS.items():
            root=tmp/variant
            with tarfile.open(fileobj=io.BytesIO(data)) as archive: archive.extractall(root,filter='data')
            patch=split_patch(groups)
            if patch:
                subprocess.run(['git','apply','--no-index','--whitespace=nowarn','-'],input=patch,text=True,cwd=root,check=True)
            if variant in ('112','full'):
                for f in FILES: assert (root/f).read_bytes()==git('show',(BASE if variant=='112' else FULL)+':'+f)
            if variant=='full_static_route_tail_fields': static_route_tail(root)
            digests[variant]={f:hashlib.sha256((root/f).read_bytes()).hexdigest() for f in FILES}
            cmd=[compiler,*FLAGS,f'-I{root}',f'-I{root/"native/include"}',SOURCE,'-lz','-o',tmp/(variant+'.out')]
            builds.append(subprocess.Popen(cmd))
            if len(builds)==2:
                for b in builds:
                    if b.wait(): raise RuntimeError('compile failed')
                builds=[]
        for b in builds:
            if b.wait(): raise RuntimeError('compile failed')
        os.sched_setaffinity(0,{cpu})
        for t in range(args.trials+1):
            results={}
            states={}
            routes={}
            variants=list(VARIANTS)
            order=variants[t%len(variants):]+variants[:t%len(variants)]
            if t%2: order.reverse()
            for v in order:
                cmd=[tmp/(v+'.out'),str(t)]
                if args.smoke: cmd+=['--scalar-smoke']
                rows=[]
                for line in subprocess.check_output(cmd,text=True).splitlines():
                    r=json.loads(line)
                    key=(r['fixture'],r['mode'],r['reuse'])
                    state=r['state']
                    if states.setdefault((key[0],key[2]),state)!=state: raise RuntimeError(f'guest state {v} {key}')
                    route=[r[x] for x in ('compiles','hits','blocks','translated')]
                    if routes.setdefault(key,route)!=route: raise RuntimeError(f'dispatch counter diverged {v} {key}')
                    rows.append(r)
                results[v]=rows
            if t: observations.append(results)
            print(f'SPLIT_TRIAL_PASS {t}/{args.trials}',flush=True)
    summary=[]
    def quant(values):
        p=statistics.quantiles(values,n=10,method='inclusive')
        return dict(median=statistics.median(values),p10=p[0],p90=p[8])
    for shape in ['memory','registers','call_ret']:
        for mode in ['scalar','cold_jit','warm_jit']:
            samples={v:[] for v in VARIANTS}
            for obs in observations:
                for v,rows in obs.items():
                    row=next(r for r in rows if r['fixture']==shape and r['mode']==mode and r['reuse']==(3 if args.smoke else 1000))
                    samples[v].append(row['ns']/(row['reuse']*row['sites']))
            for v,vals in samples.items():
                delta=[100*(a/b-1) for a,b in zip(vals,samples['112'])]
                summary.append(dict(fixture=shape,mode=mode,variant=v,ns=quant(vals),paired_pct=quant(delta)))
    report=dict(reference=BASE,full=FULL,flags=FLAGS,compiler=subprocess.check_output([compiler,'--version'],text=True).splitlines()[0],host=platform.machine(),pinned_cpu=cpu,variant_headers=digests,trials=args.trials,smoke=args.smoke,summary=summary,raw=observations)
    args.output.write_text(json.dumps(report,separators=(',',':'))+'\n')
    for row in summary:
        if row['mode']=='warm_jit': print(row['fixture'],row['variant'],row['ns']['median'],row['paired_pct'])
    print('STAGE1_SPLIT_PASS')

if __name__=='__main__': main()
