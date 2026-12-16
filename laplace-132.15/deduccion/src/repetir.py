"""Independent confirmation with longer batches and additional fresh seeds."""
from pathlib import Path
import json,statistics,subprocess,sys,random
root=Path(__file__).resolve().parents[1]
log=root/'logs'/'confirmacion.jsonl'
modes=('uniform','changed','dense','mutated','mixed')
buses=('nvme','ahci')
m=24
n=208
def run(name,bus,mode,seed):
    r=subprocess.check_output([root/'bin'/name,bus,str(n),str(seed),mode],timeout=90,text=True)
    if not r.startswith("JOINT_PASS "):raise ValueError(r)
    return {k:(int(v) if v.isdigit() else v) for k,v in (token.split("=",1) for token in r.split()[1:])}
if '--read' not in sys.argv:
    with log.open('w') as fp:
        rng=random.Random(6118)
        for i in range(m):
            jobs=[(bus,mode) for bus in buses for mode in modes]
            rng.shuffle(jobs)
            for bus,mode in jobs:
                order=['anterior','equipo']
                if (i+modes.index(mode)+buses.index(bus))%2:order.reverse()
                sample={name:run(name,bus,mode,71371+991*i) for name in order}
                print(json.dumps(sample),file=fp,flush=True)
rows=[json.loads(line) for line in log.read_text().splitlines()]
if len(rows)!=2*5*m:raise RuntimeError(len(rows))
print('CONFIRMACION_PASS pairs='+str(len(rows))+' commands_per_sample='+str(n))
for bus in buses:
    for mode in modes:
        pairs=[]
        for r in rows:
            a,b=r['anterior'],r['equipo']
            if a['bus']!=bus or a['mode']!=mode:continue
            for k in ['bus','mode','commands','seed','source_bytes','checked','signature','disk_commits','video_commits','reopened','mismatches']:
                if a[k]!=b[k]:raise ValueError((k,r))
            if a['mismatches'] or a['commands']!=n:raise ValueError(r)
            pairs.append((a['cpu_ns']/n/1000,b['cpu_ns']/n/1000))
        if len(pairs)!=m:raise ValueError(pairs)
        b,c=[statistics.median(z) for z in zip(*pairs)]
        pct=statistics.median((y/x-1)*100 for x,y in pairs)
        print(f'{bus} {mode} before_us={b:.3f} after_us={c:.3f} change_pct={(c/b-1)*100:.2f} paired_pct={pct:.2f} wins={sum(y<x for x,y in pairs)}/{m}')
