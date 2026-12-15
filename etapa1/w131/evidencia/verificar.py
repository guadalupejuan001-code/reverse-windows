"""Check committed diagnostics. Run from any directory with Python 3."""
import json
import re
from pathlib import Path
from statistics import median
here=Path(__file__).resolve().parent
def check(v,reason):
    if not v: raise SystemExit(reason)
def stats(s):
    return {k:int(v) for k,v in re.findall(r'(\w+)=(\d+)',s)}
out={}
for f in ['arm64','x86-64']:
    data=(here/(f+'.txt')).read_text().splitlines()
    check(any('LAPLACE_131_PASS' in x for x in data),f)
    check(any('SCALAR_130_VS_131_PASS' in x for x in data),'baseline '+f)
    results=[stats(x) for x in data if x.startswith('STATE ')]
    check(sorted(x['trials'] for x in results)==[4096,4096,10000,10000],f+' states')
    check(sorted(x['cpl'] for x in results)==[0,0,3,3],f+' modes')
    r={}
    for k in [0,1]:
        a,b=[stats(x) for x in data if x.startswith('NET_PASS swap='+str(k))]
        check(a['network']==0 and b['network']==1 and b['updates']>0,'model '+f)
        r[['stable','reversal'][k]]=dict(failed=[a['failures'],b['failures']],hits=[a['hits'],b['hits']],
            fewer_failed_pct=round(100*(1-b['failures']/a['failures']),2),
            lower_time_pct=round(100*(1-b['ns']/a['ns']),2))
    for line in data:
        if not line.startswith('LOOP_PASS '):continue
        kind=line.split()[1].split('=')[1]
        a,b,c=map(int,line.split(' ns ')[0].split()[-3:])
        r[kind]=dict(ns=[a,b,c],time_saved_vs_off_pct=round(100*(1-c/a),2),
                     net_only_time_saved_pct=round(100*(1-c/b),2))
    check('mixed' in r and 'xor' in r,'timings '+f)
    out[f]=r
rows=(here/'codec.txt').read_text().splitlines()
check(len(rows)==63,'codec sample count')
samples={p:[] for p in 'ABC'}
sessions=[]
for i in range(0,63,21):
    trial={}
    for p in 'ABC':
        group=[stats(z) for z in rows[i:i+21] if z.startswith(p+' AB_WIM ') and z.endswith(' PASS')]
        check(len(group)==7 and all(g['calls']==216 and g['mismatches']==0 and g['takeovers']==201 for g in group),'codec answers')
        if p!='A':
            check(all(g['predicted']==g['extended']==g['folds']==0 for g in group),'unexpected WIM workload')
        times=[z['elapsed_ms'] for z in group[1:]]
        samples[p]+=times
        trial[p]=median(times)
    sessions.append(trial)
out['codec']=dict(ms_by_session=sessions,pooled_median_ms={k:median(v) for k,v in samples.items()})
print(json.dumps(out,indent=2))
