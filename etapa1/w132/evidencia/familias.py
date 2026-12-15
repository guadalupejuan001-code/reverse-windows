from pathlib import Path
import json,sys,csv,zipfile
def clasificar(s):
 f=s['mundo_x_state']['family_work']
 t=f['eter']['desglose_por_instruccion']
 out=[]
 for k,v in f['cpu_por_familia'].items():
  if not k.startswith('CPU-'):continue
  a=t[k];ni=f['interprete_por_familia'][k]['canonicas_observadas']
  co=a['resuelto_sin_recorrer']
  n=v['retiros_clasificados']
  b=v['retiros_en_lotes_con_cuerpo_identificado']
  rsa=f["familias_con_operador"]["rsa_filas_de_reduccion"]["gobernado"] if k=="CPU-11" else 0
  if rsa<0 or n!=ni+a['retirados']+b+rsa:raise ValueError((k,n,ni,a['retirados'],b))
  out.append(dict(codigo=k,nombre=v['nombre'],clasificados=n,escalar=ni,traducido=a['retirados'],traducido_cerrado=co,traducido_sin_cierre=a['retirados']-co,lotes=b,rsa=rsa))
 if len(out)!=14 or sum(x["clasificados"] for x in out)!=f['atribucion_exclusiva']['con_codigo_cpu']:raise ValueError('CPU')
 reasons=[]
 for k,data in f['causas_de_cierre_por_familia'].items():
  if not data['desglose_nativo_completo']:continue
  counts=data['forma_o_plan_de_los_traducidos_sin_cierre']
  if sum(counts.values())!=data['retiros_traducidos_sin_cierre']:raise ValueError('causas')
  for reason,n in counts.items():
   if n:reasons.append(dict(codigo=k,motivo=reason,pasos=n))
 return out,reasons
if __name__=='__main__':
 for path in sys.argv[1:]:
  import analizar
  hitos,_=analizar.medida(path)
  dr=(hitos['instalador'] or hitos['ultima'])['id']
  with zipfile.ZipFile(path) as z:
   a=json.loads(z.read(dr+'/estado.json'))
  res,reasons=clasificar(a)
  print(path,[(x['codigo'],x['traducido_sin_cierre']) for x in sorted(res,key=lambda x:x['traducido_sin_cierre'],reverse=True)[:3]])
  print(sorted(reasons,key=lambda x:x['pasos'],reverse=True)[:2])
