#!/usr/bin/env python3
import argparse, hashlib, io, json, os, platform, statistics, subprocess, tarfile, tempfile
from pathlib import Path
from variants import make, CPU, JIT, MEM
PRIME=Path.cwd()
MUNDO=PRIME/'deps/mundo-X'
SOURCE=PRIME/'experiments/jit-retirement-cost/benchmark.cpp'
BASE='d56e456fe565475ae7b4fa842e57edcc28eea4b9'
FULL='fad544b24e3cae7551614ea465abae474d37a6fd'
VARIANTS={'112':BASE,'110':'986362bcb834f3a85deb61739e361ea0e494fd18','held':FULL,
          **dict.fromkeys(('sidecar','abi','separate_sum','sidecar_abi','sidecar_abi_sum'),FULL)}
FILES=[CPU,JIT,MEM]
FLAGS=['-std=c++17','-O2','-DNDEBUG','-frounding-math','-pthread','-DMUNDO_X_PC_STATE_RAM=1','-DMUNDO_X_RAM_BUS_BITS=512','-DMUNDO_X_RAM_BUS512_BULK=1']
def git(*args): return subprocess.check_output(['git','-C',MUNDO,*args])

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
    with tempfile.TemporaryDirectory(prefix='stage1-core-probe-') as td:
        tmp=Path(td)
        builds=[]
        for variant,ref in VARIANTS.items():
            root=tmp/variant
            data=git('archive',ref,'native/include','pc-android/native')
            with tarfile.open(fileobj=io.BytesIO(data)) as archive: archive.extractall(root,filter='data')
            if variant not in ('110','112','held'): make(root,tmp/'112',variant)
            digests[variant]={f:hashlib.sha256((root/f).read_bytes()).hexdigest() for f in FILES}
            cmd=[compiler,*FLAGS,f'-I{root}',f'-I{root/"native/include"}',SOURCE,'-lz','-o',tmp/(variant+'.out')]
            builds.append(subprocess.Popen(cmd))
            if len(builds)==2:
                for build in builds:
                    if build.wait(): raise RuntimeError('compile failed')
                builds=[]
        for build in builds:
            if build.wait(): raise RuntimeError('compile failed')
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
    report=dict(reference=BASE,full=FULL,flags=FLAGS,compiler=subprocess.check_output([compiler,'--version'],text=True).splitlines()[0],host=platform.machine(),pinned_cpu=cpu,variant_headers=digests,trials=args.trials,smoke=args.smoke,hardware=Path("/proc/cpuinfo").read_text()[:1800],summary=summary,raw=observations)
    args.output.write_text(json.dumps(report,separators=(',',':'))+'\n')
    for row in summary:
        if row['mode']=='warm_jit': print(row['fixture'],row['variant'],row['ns']['median'],row['paired_pct'])
    print('STAGE1_SPLIT_PASS')

if __name__=='__main__': main()
