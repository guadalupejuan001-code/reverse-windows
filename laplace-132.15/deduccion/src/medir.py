"""Paired A/B measurements on the same local machine. No timing of Windows."""
import json, statistics, subprocess, sys
from pathlib import Path
root=Path(__file__).resolve().parents[1]
log=root/'logs'/'pares.jsonl'
def invoke(build,bus,n,seed,mode):
    p=subprocess.run([root/'bin'/build,bus,str(n),str(seed),mode],capture_output=True,text=True,timeout=90)
    if p.returncode or not p.stdout.startswith('JOINT_PASS '):
        raise RuntimeError((p.returncode,p.stdout,p.stderr[-500:]))
    return {k:(int(v) if v.isdigit() else v) for k,v in (item.split('=',1) for item in p.stdout.split()[1:])}
def pair_ok(record):
    a,b=record['anterior'],record['equipo']
    for key in ['bus','mode','commands','seed','source_bytes','checked','signature','disk_commits','video_commits','reopened','mismatches']:
        if a[key]!=b[key]: raise RuntimeError((key,record))
    if a['mismatches'] or a['reopened']!=2 or a['cpu_ns']<=0 or b['cpu_ns']<=0: raise RuntimeError(record)
    size=b['source_bytes']
    if b['mode']=='uniform':
        if b['gpu_operand']!=size or b['disk_operand']!=size or b['vram_return']!=size or b['builds']!=4: raise RuntimeError(record)
    if b['mode'] in ('dense','mutated'):
        changed=b['commands'] if b['mode']=='mutated' else 0
        if b['digest_hits']!=size//4096-changed or b['hashes']!=size//4096+changed:raise RuntimeError(record)
modes=('uniform','changed','dense','mutated','mixed')
buses=('nvme','ahci')
if '--read' not in sys.argv:
    with log.open('w') as fp:
        def run(bus,n,seed,mode,order):
            record={build:invoke(build,bus,n,seed,mode) for build in order}
            pair_ok(record)
            print(json.dumps(record),file=fp,flush=True)
        for i in range(6):
            for bus in buses:
                run(bus,192,2137+i*847,'verify',('anterior','equipo'))
        for i in range(12):
            for j,mode in enumerate(modes):
                for bus in buses:
                    pair=('anterior','equipo')
                    run(bus,144,5507+119*i,mode,pair[::-1] if (i+j)%2 else pair)
rows=[json.loads(row) for row in log.read_text().splitlines()]
for r in rows:pair_ok(r)
checks=[r['equipo'] for r in rows if r['equipo']['mode']=='verify']
if len(checks)!=12:raise RuntimeError('missing differential tests')
print('EQUIPO_PASS',*(key+'='+str(sum(r[key] for r in checks)) for key in ('commands','checked','disk_commits','video_commits','reopened','mismatches')))
for bus in buses:
    for mode in modes:
        samples=[r for r in rows if r['equipo']['mode']==mode and r['equipo']['bus']==bus]
        if len(samples)!=12:raise RuntimeError('missing samples')
        base=[r['anterior']['cpu_ns']/r['anterior']['commands']/1000 for r in samples]
        new=[r['equipo']['cpu_ns']/r['equipo']['commands']/1000 for r in samples]
        a,b=map(statistics.median,(base,new))
        print(f'{bus:4} {mode:8} before_us={a:.3f} after_us={b:.3f} change_pct={(b/a-1)*100:.2f} wins={sum(y<x for x,y in zip(base,new))}/12')
