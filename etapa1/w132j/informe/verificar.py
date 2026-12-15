from pathlib import Path
import shutil,hashlib,os,json,base64,zipfile,sys,csv,subprocess
sys.dont_write_bytecode=True
source=Path(__file__).parent
out=Path('resultados')
make='--obtener' in sys.argv
if not make:
 os.chdir(source.resolve())
 out=Path('.')
 for line in Path('SHA256SUMS').read_text().splitlines():
  old,f=line.split('  ',1)
  assert Path(f).resolve().is_relative_to(Path.cwd()) and old==hashlib.sha256(Path(f).read_bytes()).hexdigest(),f
else:
 out.mkdir()
 for f in ['verificar.py','lotes.json','visor.html.in','LEEME.txt']:shutil.copyfile(source/f,out/f)
 shutil.move('informe',out/'historico')
known=out/'historico'
sys.path.insert(0,str((known/'codigo/etapa1/w132/evidencia').resolve()))
inputs=json.loads((out/'lotes.json').read_text())
from pathlib import Path
import os,sys,zipfile,csv,io,json,subprocess,hashlib
sys.path.insert(0,'etapa1/w132/evidencia')
from analizar import medida
def extract(path):
 h,rows=medida(path)
 with zipfile.ZipFile(path) as z:
  table={r['id']:r for r in csv.DictReader(io.StringIO(z.read('tiempos.csv').decode()))}
  def get(n):return z.read(n).decode().strip() if n in z.namelist() else ''
  def info(r):
   s=json.loads(z.read(r['id']+'/estado.json'))
   t=s['cpu_topology'];j=s['ether_jit_totals'];e=s['ether_next'];q=s['mundo_x_state']['resolution'];te=q.get('terminal',{});chain=q.get('chain',{})
   route=t['laplace_dispatch']['routes']['ether']
   co=t['laplace_codec']
   assert s['laplace']['mode']=='act' and t['logical_processors']==16
   assert not co['mismatches'] and not co['wim_invalidated'] and not int(r['bugcheck'] or '0',16)
   if e.get('smp_over_budget_steps') is not None:
    assert e['smp_over_budget_steps']==e['smp_over_budget_dispatches']==0 and t['bus_backoff_rounds']==0
    assert e['zero_fill_worker_bursts']+e['zero_fill_coordinator_bursts']==e['zero_fill_extended_bursts']
    assert e['zero_fill_worker_extra_steps']+e['zero_fill_coordinator_extra_steps']<=e['zero_fill_steps']
    assert s['laplace_circuit']['attached']==s['laplace_circuit']['private_enabled']==16
    assert chain['inside']<=chain['steps']<=te['steps']+q['substitution']['steps']
   return dict(id=r['id'],ms=r['ms'],total=r['total'],directos=r['directos'],ceros=r['ceros'],otros=r['directos']-r['ceros'],cobertura=r['porcentaje'],respuesta=s['laplace_circuit'].get('cpus_with_answers'),wim=co['wim_blocks'],verificados=co['wim_verified'],excesos=e.get('smp_over_budget_steps'),ns=round(route['sample_ns']/max(1,route['sample_steps']),3),banderas=j['lazy_flag_materializations'],intentos=te.get('trials',0),ramas=te.get('native_exits',0),diferidas=te.get('chain_deferred',0),cadena=chain.get('steps',0),interiores=chain.get('inside',0),desplazamientos=q.get('shift_steps',0),varios=t['multi_worker_guest_steps'],reparto=int(table[r['id']]['trials']),terminal=r['terminal'],sustitucion=r['sustitucion'],traducidos=r['traducidos'],interpretados=r['interpretados'])
  allrows=[info(r) for r in rows]
  r=h['instalador'] or h['ultima']
  b=info(r);b.update(previo_ms=allrows[rows.index(r)-1]['ms'],uefi=r['salida_uefi'],usuario=h['usuario']['ms'] if h['usuario'] else None,setup=bool(h['instalador']),fin=get('fin'),retorno=get('retorno'),capturas=len(rows),prime=get('prime.tree'),mx=get('mundo.sha'),commit=h['ejecucion'],inicio=get('inicio.utc'),final=get('fin.utc'),pantalla=hashlib.sha256(z.read(r['id']+'/pantalla.png')).hexdigest(),ocr=get(r['id']+'/ocr.txt').replace('\n',' ')[:330])
  print('LAPLACE_JSON',path.name,json.dumps(b,ensure_ascii=False))
  if b['setup']: assert b['fin']=='screen_observed' and b['retorno']=='0' and b['wim']>0 and b['verificados']>0
  return b,allrows
def download(item,path):
 path.parent.mkdir(exist_ok=True,parents=True)
 url='repos/'+os.environ['GITHUB_REPOSITORY']+'/actions/artifacts/'+str(item['id'])+'/zip'
 with path.open('wb') as o:subprocess.run(['gh','api',url],stdout=o,check=True)
 assert path.stat().st_size==item['bytes'] and 'sha256:'+hashlib.sha256(path.read_bytes()).hexdigest()==item['digest']

def verifying():
 old=json.loads((known/'origen.json').read_text())
 rep=[];series=[];pictures=[]
 def add(z,tag,meta):
  assert 'sha256:'+hashlib.sha256(z.read_bytes()).hexdigest()==meta['digest']
  b,rows=extract(z)
  assert b['setup'] and b['commit']==meta['commit'] and b['prime']==meta['prime'] and b['mx']==meta['mx']
  b.update(tag=tag,run=meta['run'])
  with zipfile.ZipFile(z) as f:
   assert f.testzip() is None
   pictures.append(base64.b64encode(f.read(b['id']+'/pantalla.png')).decode())
   for c in rows:series.append(dict(tag=tag,**c))
   rep.append(b)
   return {a:f.read(a) for a in f.namelist() if '/' not in a}
 for tag,title,prime,mx in [
   ('v130','130 histórica','1ef2b3c9dd06cb30773e214ad806e27e2fd0a835','3367a697c6004f575792aacc51282b30b1966b79'),
   ('v132-9','132.9','9741b874c9e04d89c95b0462295f93c66dd419f3','c9d6669fe5dc9e3616902599d0a12a4d61f818a3')]:
  item=next(x for x in old['arranques'] if x['tag']==tag)
  add(known/'arranques'/(tag+'.zip'),title,dict(item,prime=prime,mx=mx))
 for i,item in enumerate(inputs):
  folder=item['carpeta']
  folderpath=out/'codigo/etapa1'/folder
  base=out/'prueba'/folder
  if make:
   shutil.copytree(Path('etapa1')/folder,folderpath,ignore=shutil.ignore_patterns('informe','__pycache__'))
   shutil.copytree(Path('banco-'+folder)/'etapa1/ensayo-w132',base/'ensayo-w132')
   shutil.copyfile(Path('banco-'+folder)/'.github/workflows/w132-iso.yml',base/'w132-iso.yml')
  hw=[]; cfg=[]
  for side in ['control','candidata']:
   rec=item[side]
   file=out/'arranques'/(rec['name']+'.zip')
   if make:download(rec,file)
   cand=side=='candidata'
   info=add(file,item['version'] if cand else '130 con '+item['version'],dict(rec,run=item['run'],commit=item['commit']))
   defs=json.loads(info['compilacion.json'])
   assert defs.pop('REVERSE_MUNDO_X_SOURCE_SHA').strip('"')==rec['mx']
   if not cand:assert '-fprofile-' not in info['compilador.txt'].decode()
   cfg.append(defs)
   hw.append([s for s in info['host.txt'].decode().splitlines() if s.startswith(('Architecture:','CPU(s):','Model name:','g++ ('))])
   assert '-mcpu=native' in info['compilador.txt'].decode()
   checksrc=folderpath/'fuentes.sha256' if cand else known/'codigo/etapa1/w130/fuentes-iso.sha256'
   assert checksrc.read_bytes()==info['fuentes.sha256']
   src=(folderpath if cand else base/'ensayo-w132')/'arranque.cpp'
   assert hashlib.sha256(src.read_bytes()).hexdigest()==info['arranque.sha256'].decode().strip()
   if cand:
    for name in ['equipo-arm64.txt','cadenas.txt']:
     assert b'mismatches=0' in info[name] and (b'programs=4096' if name=='cadenas.txt' else b'comparisons=384') in info[name]
     if make:
      (folderpath/'evidencia').mkdir(exist_ok=True)
      (folderpath/'evidencia'/name).write_bytes(info[name])
     assert info[name]==(folderpath/'evidencia'/name).read_bytes()
    assert rep[-1]['respuesta']==16 and rep[-1]['ramas']>0 and rep[-1]['interiores']>0 and rep[-1]['desplazamientos']>0
    assert rep[-1]['excesos']==0
    if folder=='w132k':
     import datetime
     get=lambda k:info[k].decode().strip()
     assert '-fprofile-use=' in get('compilador.txt') and '-fprofile-generate=' in get('compilador-generacion.txt')
     assert '-fprofile-update=atomic' in get('compilador-generacion.txt')
     assert get('binario.sha256')!=get('generador.sha256') and 'arranque128.cpp.gcda' in get('contadores.sha256')
     assert get('perfil-inicio.utc')<get('perfil-fin.utc')<rep[-1]['inicio']
     moments=[datetime.datetime.strptime(get(k),'%Y-%m-%dT%H:%M:%SZ') for k in ('perfil-inicio.utc','perfil-fin.utc')]
     lasted=int((moments[1]-moments[0]).total_seconds())
     trained=list(csv.DictReader(io.StringIO(get('perfil.csv'))))[-1]
     print('PERFIL_VALIDADO',lasted,'segundos',trained['steps'],'pasos',get('perfil-fin.txt'))
     assert get('perfil-fin.txt') in ('step_limit','time_limit')
     assert int(trained['steps'])>0
     assert 'mismatches=0' in (folderpath/'evidencia/comparacion-x64.txt').read_text()
    if folder=='w132j':
     def counts(x):return {k:int(v) for k,v in (w.split('=') for w in x.split()[1:])}
     a=counts((known/'codigo/etapa1/w132g/evidencia/cadenas.txt').read_text())
     b=counts(info['cadenas.txt'].decode())
     assert a.pop('consults')>b.pop('consults') and a==b
  a,b=rep[-1],rep[-2]
  assert hw[0]==hw[1] and hw[0] and cfg[0]==cfg[1] and cfg[0]['MUNDO_X_RAM_BUS_BITS']=='512'
  assert a['inicio']<a['final']<=b['inicio']<b['final']
  print('PAR_VERIFICADO',item['version'],hw[0],'mejora_ms',b['ms']-a['ms'],'historica_ms',rep[0]['ms']-a['ms'],'minimo_ms',b['previo_ms']-a['ms'])
 import io
 for f,values in [('resumen.csv',rep),('capturas.csv',series)]:
  s=io.StringIO(newline='')
  w=csv.DictWriter(s,fieldnames=list(values[0]),lineterminator='\n')
  w.writeheader();w.writerows(values)
  if make:(out/f).write_bytes(s.getvalue().encode())
  else:assert (out/f).read_bytes()==s.getvalue().encode()
 page=(out/'visor.html.in').read_text().replace('__DATA__',json.dumps(dict(rows=rep,images=pictures,iso=old['iso']),ensure_ascii=False,separators=(',',':')).replace('</','<\\/'))
 html=out/'Windows10-Laplace.html'
 if make:
  html.write_text(page)
  (out/'SHA256SUMS').write_text(''.join(hashlib.sha256(p.read_bytes()).hexdigest()+'  '+p.relative_to(out).as_posix()+'\n' for p in sorted(out.rglob('*')) if p.is_file() and p!=out/'SHA256SUMS'))
 else:
  assert html.read_bytes()==page.encode()
  subprocess.run([sys.executable,str(known/'verificar.py')],check=True,stdout=subprocess.DEVNULL)
 print('VALIDADO',len(rep),'registros seleccionados',len(series),'capturas seleccionadas',hashlib.sha256(html.read_bytes()).hexdigest())
verifying()
