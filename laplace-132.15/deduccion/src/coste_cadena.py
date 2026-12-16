"""Compare the same guest program, including the first discovery at each code site."""
from pathlib import Path
from statistics import median
import json,subprocess,sys
root=Path(__file__).resolve().parents[1]
wide='--wide' in sys.argv
log=root/'logs'/('holgura.jsonl' if wide else 'cadena.jsonl')
old='antes_cadena'
new='cadena'
def run(name,seed):
    row=subprocess.check_output([root/'bin'/name,str(seed)]+(['wide'] if wide else []),text=True,timeout=90).strip().split()
    if row[0]!='CADENA_PASS':raise ValueError(row)
    return {k:int(v) for k,v in (kv.split('=',1) for kv in row[1:])}
if '--read' not in sys.argv:
    with log.open('w') as fp:
        for i in range(12):
            pair=[old,new]
            if i%2:pair.reverse()
            print(json.dumps({name:run(name,44182+i*3571) for name in pair}),file=fp,flush=True)
data=[json.loads(r) for r in log.read_text().splitlines()]
if len(data)!=12:raise ValueError('missing pairs')
for i,r in enumerate(data):
    a,b=r[old],r[new]
    for k in ('cases','seed','clock','ticks','tsc','rewrites','steps','signature','gpu_commands','nvme_commands','reopened_bytes','mismatches'):
        if a[k]!=b[k]:raise ValueError((k,r))
    if b['mismatches'] or b['seed']!=44182+i*3571 or b['learned']!=36 or b['reused']!=36 or b['cpu_deduced']==0 or b['cycles']<12:
        raise ValueError(r)
print('CADENA_PAIRED_PASS pairs=12 cases=432 rewrites=132 mismatches=0')
for k in ('cpu_ns','io_ns','total_ns'):
    a,b=([r[name][k]/1e6 for r in data] for name in (old,new))
    print(f'{k[:-3]} previous_ms={median(a):.4f} current_ms={median(b):.4f} median_ratio={median(x/y for x,y in zip(a,b)):.3f} wins={sum(y<x for x,y in zip(a,b))}/12')
