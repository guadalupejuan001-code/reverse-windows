"""Verificar las 11 capturas de arranque completas y reconstruir el informe sin internet."""
import os,sys,hashlib,zipfile,base64,json,csv,io
from pathlib import Path
sys.dont_write_bytecode=True
root=Path(__file__).resolve().parent
os.chdir(root)
E=Path('codigo/etapa1/w132/evidencia')
I=Path('codigo/etapa1/w132i/evidencia')
sys.path.insert(0,str(E.resolve()))
import analizar,familias
def check(v,k):
 if not v: raise ValueError(k)
sha=lambda p:hashlib.sha256(Path(p).read_bytes()).hexdigest()
read=lambda p:json.loads(Path(p).read_text(encoding='utf8'))
def dump(v):return json.dumps(v,ensure_ascii=False,indent=2)+'\n'
def stamp(ms):return '%02d:%02d'%(ms//60000,ms//1000%60)
out={}
def table(p,rows):
 w=io.StringIO(newline='')
 c=csv.DictWriter(w,fieldnames=list(rows[0]),lineterminator='\n')
 c.writeheader()
 c.writerows(rows)
 out[p]=w.getvalue().encode()
produce=sys.argv[1:]==['--generar']
if not produce:
 for line in Path('SHA256SUMS').read_text(encoding='utf8').splitlines():
  expected,f=line.split('  ',1)
  check(root in (root/f).resolve().parents and sha(f)==expected,f)
manifest=read('origen.json')
check(len(manifest['arranques'])==11 and manifest['iso']==analizar.ISO,'origen e ISO')
vis=[];shots=[];results=[];families=[];reasons=[];phases=[];paired=[];photos=[];indexes={};switches=None
for rec in manifest['arranques']:
 tag=rec['tag']
 path=Path('arranques')/(tag+'.zip')
 check('sha256:'+sha(path)==rec['digest'] and path.stat().st_size==rec['bytes'],tag+' SHA-256')
 h,rr=analizar.medida(path)
 with zipfile.ZipFile(path) as z:
  def get(k):return z.read(k).decode().strip()
  check(z.testzip() is None and get('fin')=='screen_observed' and get('retorno')=='0',tag+' estado')
  check(get('ultimo')==rr[-1]['id'] and len(rr)==len(get('tiempos.csv').splitlines())-1 and h['ejecucion']==rec['commit'],tag+' procedencia')
  config=json.loads(z.read('compilacion.json'))
  mx=config.pop('REVERSE_MUNDO_X_SOURCE_SHA').strip('"')
  if switches is None:switches=config
  check(config==switches,tag+' configuración')
  check(mx==get('mundo.sha') or tag=='v131-perfil',tag+' Mundo X')
  if tag in ('v132-7','v132-8','v132-9'):
   suffix={'v132-7':'g','v132-8':'h','v132-9':'i'}[tag]
   check(mx==manifest['fuzz']['mundo_x'] and z.read('fuentes.sha256')==Path('codigo/etapa1/w132'+suffix+'/fuentes.sha256').read_bytes(),tag+' motor')
  if tag=='v132-9':
   check(get('prime.tree')=='9741b874c9e04d89c95b0462295f93c66dd419f3','árbol de Prime 132.9')
   check(get('equipo-arm64.txt')==(I/'smp-arm64.txt').read_text().strip(),'prueba de ARM64')
  check(h['instalador'] and h['usuario'] and h['uefi'],tag+' hitos')
  shown=[]
  for r in rr:
   p=r['id']+'/'
   s=json.loads(z.read(p+'estado.json'))
   t=s['cpu_topology'];e=s['ether_next'];q=s['mundo_x_state']['resolution'];c=s['laplace_circuit']
   x=q.get('chain',{})
   label=tag+'/'+r['id']
   check(t['logical_processors']==16 and s['laplace']['mode']=='act' and not int(r['bugcheck'] or '0',16),label+' CPU')
   check(r['directos']==r['sin_recorrer']+r['sustitucion']+r['terminal']+r['exclusion'],label+' cobertura')
   check(sum(r[n] for n in ('ceros','induccion','sustitucion','memoria_reutilizada','convergencia','identidad','exclusion','terminal'))<=r['directos'],label+' subconjuntos')
   if tag in ('v132-7','v132-8','v132-9'):
    check(c['attached']==c['private_enabled']==16 and c['adaptive_bus'],label+' circuito')
    check(0<=x['inside']<=x['steps']<=r['sustitucion']+r['terminal'] and 0<=q['shift_steps']<=q['of_them']['composed_laws'],label+' cadena')
   if tag in ('v132-8','v132-9'):check(c['session_selects_bus'] and not t['bus_backoff_rounds'],label+' reparto')
   if tag=='v132-9':
    check(e['smp_over_budget_steps']==e['smp_over_budget_dispatches']==0,label+' exceso')
    check(e['zero_fill_worker_bursts']+e['zero_fill_coordinator_bursts']==e['zero_fill_extended_bursts'],label+' ampliaciones')
    check(e['zero_fill_worker_extra_steps']+e['zero_fill_coordinator_extra_steps']<=e['zero_fill_steps'],label+' saldo')
   r.update(directos_sin_ceros=r['directos']-r['ceros'],conectadas=c.get('attached'),con_respuestas=c.get('cpus_with_answers'),
            consultas_cadena=x.get('consults',0),pasos_cadena=x.get('steps',0),interiores=x.get('inside',0),desplazamientos=q.get('shift_steps',0),
            varios=t['multi_worker_guest_steps'],aplazados=t['bus_backoff_rounds'],ampliaciones=e['zero_fill_extended_bursts'],
            coordinador=e.get('zero_fill_coordinator_bursts'),trabajadores=e.get('zero_fill_worker_bursts'),
            extra_coord=e.get('zero_fill_coordinator_extra_steps'),extra_trab=e.get('zero_fill_worker_extra_steps'),
            despachos_excedidos=e.get('smp_over_budget_dispatches'),pasos_excedidos=e.get('smp_over_budget_steps'))
   steps=s['laplace']['steps']
   shared=q['of_them']['counting_loops']+q['of_them']['composed_laws']
   tr=max(0,r['traducidos']-r['sustitucion']-r['terminal']-shared)
   bat=max(0,r['agrupados']-r['sin_recorrer']-r['exclusion'])
   other=steps['cycle_closed_form']+steps['reuse']+steps['codec_fresh']
   uncertain=r['total']-r['directos']-tr-bat-r['interpretados']-other
   check(0<=uncertain<=shared,label+' balance')
   r.update(minimo_traducido=tr,minimo_agrupado=bat,otros=other,sin_separar=uncertain)
   ec=s['ether_coverage']
   ff=s['mundo_x_state']['family_work']['eter']['desglose_por_instruccion']
   check(sum(y['resuelto_sin_recorrer'] for y in ff.values())==ec['projected_steps']-ec['interpreter_projected_steps']+r['sustitucion']+r['terminal'],label+' solapamiento')
   png=z.read(p+'pantalla.png')
   check(png.startswith(bytes.fromhex('89504e470d0a1a0a')),label+' imagen')
   k=hashlib.sha256(png).hexdigest()
   if k not in indexes:
    indexes[k]=len(photos)
    photos.append(base64.b64encode(png).decode())
   r['png_sha256']=k
   shots.append(dict(version=tag,**r))
   shown.append(dict(img=indexes[k],**r))
  b=h['instalador'];u=h['usuario'];a=h['uefi']
  f,why=familias.clasificar(json.loads(z.read(b['id']+'/estado.json')))
  families.extend(dict(version=tag,**x) for x in f)
  reasons.extend(dict(version=tag,**x) for x in why)
  nr=sum(v['pasos'] for v in why if v['codigo'] in ('CPU-04','CPU-02') and v['motivo']=='bloque_sin_salto_a_su_inicio')
  last=None
  for phase,bound in [('UEFI',a),('Modo usuario',u),('Instalador',b)]:
   dif={k:bound[k]-(last[k] if last else 0) for k in ('ms','total','directos','ceros','directos_sin_ceros','sustitucion','terminal','exclusion','induccion','ensayos_induccion')}
   check(all(v>=0 for v in dif.values()),tag+' fases')
   phases.append(dict(version=tag,hasta=phase,id=bound['id'],porcentaje=round(100*dif['directos']/dif['total'],6),**dif))
   last=bound
  if tag in ('v132-6','v132-7','v132-8','v132-9'):
   v=min(rr,key=lambda r:abs(r['total']-24570000000))
   paired.append(dict(version=tag,desviacion=v['total']-24570000000,**v))
  label=tag[1:].replace('131-perfil','131 · perfil').replace('132-','132.')
  item=dict(version=tag,nombre=label,run=rec['run'],prime_tree=get('prime.tree'),mundo_x=mx,capturas=len(rr),uefi_ms=a['salida_uefi'],usuario_ms=u['ms'],setup_ms=b['ms'],primer_usuario=u['id'],porcentaje_desde_usuario=phases[-1]['porcentaje'],registros_logica_sin_retorno=nr,**b)
  results.append(item)
  vis.append(dict(summary=item,rows=shown,family=f,segments=phases[-3:]))
  print('HITO',tag,stamp(a['salida_uefi']),stamp(u['ms']),stamp(b['ms']),b['id'],b['total'],b['directos'],b['porcentaje'],b['ceros'],b['directos_sin_ceros'],b['faltan'],b['ensayos_induccion'],b['induccion'],b['varios'],b['aplazados'],len(rr))
  if tag=='v132-9':
   print('DETALLE',json.dumps(item,separators=(',',':')))
   print('FAMILIAS',[(x['codigo'],x['traducido_sin_cierre']) for x in f])
   print('OCR',get(b['id']+'/ocr.txt')[:280].replace('\n',' '))
bench=[]
for i in range(1,7):
 for v in ['codec']+(['codec-arm64'] if i>=4 else [])+(['codec-arm64-bis'] if i==6 else []):
  p=E/('revision-'+str(i))/(v+'.txt')
  result=analizar.banco(p)
  check(json.loads(dump(result))==read(p.with_suffix('.json')),'medianas '+str(i))
  bench.append(dict(revision=i,banco=v,medianas=[result[k]['mediana_ms'] for k in (130,131,132)]))
check(len(bench)==10,'controles')
fuzz=manifest['fuzz']
check('sha256:'+sha('pruebas/fuzz-132g.zip')==fuzz['digest'],'banco de la CPU')
with zipfile.ZipFile('pruebas/fuzz-132g.zip') as z:
 for name in ('cadenas.txt','maquina-off.txt','maquina-on.txt'):
  check(z.read(name).strip()==(Path('codigo/etapa1/w132g/evidencia')/name).read_bytes().strip(),name)
  check(b'mismatches=0' in z.read(name),name)
smp={}
for name,seeds in [('arm64',128),('x64',512)]:
 line=(I/('smp-'+name+'.txt')).read_text().strip()
 check(line.startswith('SMP_FILL_PASS '),name)
 v={a:int(b) for a,b in [f.split('=') for f in line.split()[1:]]}
 check(v['seeds']==seeds and v['first_seed']==1328000 and v['runs']==4*seeds and v['comparisons']==3*seeds and v['mismatches']==0 and v['worker_bursts']>0 and v['coordinator_bursts']>0 and v['verified_guard_bytes']==512*v['writer_runs'],name)
 smp[name]=v
check('granted=52248 retired=57562 FAIL seed=1328002' in (I/'antes.txt').read_text(),'regresión')
for f,rows in [('comparacion',results),('cortes',shots),('familias',families),('causas',reasons),('fases',phases),('progreso',paired)]:
 table(f+'.csv',rows)
data=dict(iso=analizar.ISO,bytes=5827438592,controles=bench,smp=smp,comparacion=results,origen=manifest,configuracion=switches)
out['resultados.json']=dump(data).encode()
page=Path('visor.html.in').read_text(encoding='utf8').replace('__DATA__',json.dumps(dict(runs=vis,photos=photos,bench=bench,smp=smp,paired=paired,iso=analizar.ISO),ensure_ascii=False,separators=(',',':')).replace('</','<\\/'))
out['Windows10-Laplace132.html']=page.encode()
for p,v in out.items():
 if produce:Path(p).write_bytes(v)
 else:check(Path(p).read_bytes()==v,p+' verificación contra los registros')
if produce:
 files=sorted(f for f in root.rglob('*') if f.is_file() and f.name!='SHA256SUMS')
 Path('SHA256SUMS').write_text(''.join(sha(f)+'  '+f.relative_to(root).as_posix()+'\n' for f in files))
print('VERIFICADO',len(results),'arranques',len(shots),'capturas',len(indexes),'imágenes únicas',len(bench),'series del códec',sha('Windows10-Laplace132.html'))
