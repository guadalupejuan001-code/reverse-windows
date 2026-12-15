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
for item in json.loads(Path(__file__).with_name('fuentes.json').read_text()):
 p=Path(item['name']+'.zip')
 download(item,p)
 extract(p)

 with zipfile.ZipFile(p) as z:
  def get(n):return z.read(n).decode().strip() if n in z.namelist() else ''
  if get('perfil.csv'):
   print('PERFIL',get('perfil-inicio.utc'),get('perfil-fin.utc'),get('perfil-fin.txt'),get('perfil.csv').splitlines()[-1])
   print('PERFIL_GCC',get('binario.sha256'),len(get('contadores.sha256').splitlines()),'-fprofile-use=' in get('compilador.txt'))
  for n in ('cadenas.txt','equipo-arm64.txt'):
   if get(n):print('CONTROLES',n,get(n))
  print('MODELO',[s for s in get('host.txt').splitlines() if s.startswith(('Model name:', 'CPU(s):','g++ ('))])
