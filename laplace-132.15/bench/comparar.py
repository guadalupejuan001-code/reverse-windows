"""Compara hitos observados, sin interpolación y sin sumar dos rutas de resolución."""
import csv,sys,json
from pathlib import Path
root=Path(sys.argv[1])
def data(p):
  rows=[{k:int(v) for k,v in a.items()} for a in csv.DictReader((p/'hitos.csv').open())]
  ops=list(csv.DictReader((p/'operaciones.csv').open()))
  def first(pred): return next((x for x in rows if pred(x)),None)
  def op(device,phase,opcode=None):
    return next((int(x['ms']) for x in ops if x['device']==device and x['phase']==phase and
         x['rejected']=='0' and (opcode is None or x['opcode']==str(opcode))),None)
  s=first(lambda r:r['started']==16)
  times={'ExitBootServices':rows[-1]['ebs_ms'],'primera_AP':first(lambda r:r['started']>=2),'SMP16':s,
         'primer_NVMe_admin':op('nvme','admin',6),'primer_xHCI':op('xhci','command'),
         'primera_lectura_NVMe':op('nvme','io',2),'primera_muestra_CPL3':first(lambda r:r['user_mask']!=0)}
  for n in [3,3.2,3.3,3.4,3.5,3.6,4,5,6,8,9.5,10,10.5,11,12,13,14,15,16,18,20,22,24]:
    times[str(n)+' G']=first(lambda r:r['steps']>=int(n*1e9))
  return times
a,b=[data(root/k) for k in 'AB']
o=csv.writer(sys.stdout)
o.writerow(['hito','ms_A','ms_B','diferencia_B_menos_A_ms','diferencia_pct','cpu_ms_A','cpu_ms_B','ms_desde_SMP16_A','ms_desde_SMP16_B'])
for k in a:
  if a[k] is None or b[k] is None: continue
  def extract(x):
    return (x['ms'],x['cpu_ms']) if isinstance(x,dict) else (x,None)
  x,u=extract(a[k])
  y,v=extract(b[k])
  if min(x,y)<0:continue
  da,db=x-a['SMP16']['ms'],y-b['SMP16']['ms']
  o.writerow([k,x,y,y-x,round(100*(y/x-1),3),u,v,da if da>=0 else None,db if db>=0 else None])
