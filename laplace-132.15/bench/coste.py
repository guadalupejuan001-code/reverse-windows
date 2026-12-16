from pathlib import Path
import sys,json,statistics as st
rows=list(map(json.loads,Path(sys.argv[1]).read_text().splitlines()))
out=[]
for k in range(4):
 a,b=[[r for r in rows if r['side']==side and r['kind']==k] for side in 'AB']
 assert len(a)==len(b)>0
 assert all((x['trial'],x['steps'],x['digest'])==(y['trial'],y['steps'],y['digest']) for x,y in zip(a,b))
 z=dict(kind=k,pairs=len(a),states_per_trial=b[0]['states'],steps_per_trial=b[0]['steps'],matching=True)
 for m in ['ns','cpu_ns']:
  av,bv=[st.median(r[m] for r in s) for s in [a,b]]
  z[m]={'A_ms':av/1e6,'B_ms':bv/1e6,'delta_pct':round((bv/av-1)*100,2),'wins_B':sum(y[m]<x[m] for x,y in zip(a,b))}
 for field in ('attempts','waves','projected','decoded','bytes','full16','partial'):
  z[field]=[sum(r.get(field,0) for r in s) for s in (a,b)]
 out.append(z)
print(json.dumps(out,indent=2))
