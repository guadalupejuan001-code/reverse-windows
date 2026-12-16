"""Extrae hitos y motivos de rechazo sin incluir el disco, el contenido de memoria ni pantallas."""
import sys,csv,json
from pathlib import Path
root=Path(sys.argv[1])
def load(side):
 rows=list(csv.DictReader((side/'hitos.csv').open()))
 rows=[{k:int(v) for k,v in r.items()} for r in rows]
 tag=(side/'ultimo').read_text().strip()
 x=json.load((side/tag/'estado.json').open())
 t=x['cpu_topology']
 events={'ebs_ms':rows[-1]['ebs_ms']}
 for k,f in [('ap',lambda r:r['started']>1),('smp16',lambda r:r['started']==16),('user',lambda r:r['user_mask']>0),('first_wave',lambda r:r['waves']>0)]:
  events[k]=next((r for r in rows if f(r)),None)
 joints={k:v for k,v in t.items() if k.startswith('laplace_joint_')}
 if 'laplace_joint_common' in t:
  assert t['laplace_joint_common']['accepted']+t['laplace_joint_frontier']['accepted']==t['laplace_joint_waves']
  assert sum(t['laplace_joint_common'].values())==t['laplace_joint_common_attempts']
  assert sum(t['laplace_joint_frontier'].values())==t['laplace_joint_frontier_attempts']
  assert t['laplace_joint_common_attempts']+t['laplace_joint_frontier_attempts']==t['laplace_joint_attempts']
  assert sum(t['laplace_joint_common_rejected_first_byte'].values())==t['laplace_joint_common_attempts']-t['laplace_joint_common']['accepted']
  assert t['laplace_joint_projected']+t['laplace_joint_decoded_steps']<=t['laplace_joint_steps']
 r={'events':events,'tag':tag,'last_sample':rows[-1],'topology':{k:t[k] for k in ['logical_processors','started','host_workers','host_workers_capacity']},'joint':joints,'stop':(side/'fin').read_text().strip() if (side/'fin').exists() else None}
 for k in ('boot_progress','windows_boot','windows_bugcheck','windows_halt'):
  v=x.get(k)
  if v is not None:r[k]={a:b for a,b in v.items() if a in ['stage','build','session_steps','handed_off','restarts','code','detected','count','bugcheck']} if isinstance(v,dict) else v
 check=x.get('windows_bugcheck') or {}
 r['windows_bugcheck']={'code':(check.get('decoded') or {}).get('bugcheck_code'),'confirmed':check.get('new_bugcheck_confirmed')} if check else None
 if r.get('stop')=='screen_observed':r['stop']='manual_time_cut'
 return r
result={k:load(root/k) for k in ['A','B']}
print(json.dumps(result,indent=2))
