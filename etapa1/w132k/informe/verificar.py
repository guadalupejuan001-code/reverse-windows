"""Verificar los arranques completos y reconstruir el informe sin internet."""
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
def stamp(ms):return '%02d:%02d'%((ms+500)//60000,((ms+500)//1000)%60)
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
check(len(manifest['arranques'])==15 and manifest['iso']==analizar.ISO,'origen e ISO')
vis=[];shots=[];results=[];families=[];reasons=[];phases=[];paired=[];photos=[];indexes={};switches=None
pares={};rechazos=[];perfiles=[]
for rec in manifest['arranques']:
 tag=rec['tag']
 caso=rec.get('caso')
 nueva=rec.get('lado')=='candidata'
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
  tiempos={r['id']:r for r in csv.DictReader(io.StringIO(get('tiempos.csv')))}
  if caso:
   banco=Path('bancos')/caso
   carpeta=Path('codigo/etapa1')/('w132'+caso if nueva else 'w130')
   fichero=carpeta/('fuentes.sha256' if nueva else 'fuentes-iso.sha256')
   check(get('prime.tree')==rec['prime'] and mx==rec['mx'],tag+' huella de Prime y Mundo X')
   check(z.read('fuentes.sha256')==fichero.read_bytes(),tag+' manifiesto de fuentes')
   arr=(carpeta if nueva else banco/'ensayo-w132')/'arranque.cpp'
   check(sha(arr)==get('arranque.sha256'),tag+' código del banco')
   cmd=get('compilador.txt')
   check(all(x in cmd.split() for x in ('-O3','-DNDEBUG','-mcpu=native')),tag+' optimización y CPU')
   par=pares.setdefault(caso,{})
   par[rec['lado']]=dict(tag=tag,run=rec['run'],sha=h['ejecucion'],host=hashlib.sha256(z.read('host.txt')).hexdigest(),binario=get('binario.sha256'),inicio=get('inicio.utc'),fin=get('fin.utc'))
   if nueva:
    for name in ('cadenas.txt','equipo-arm64.txt'):
     line=get(name)
     check(line==(carpeta/'evidencia'/name).read_text().strip(),tag+' control '+name)
     check('mismatches=0' in line and ('programs=4096' in line if name=='cadenas.txt' else 'comparisons=384' in line),tag+' resultado '+name)
    check('mismatches=0' in (carpeta/'evidencia/smp-x64.txt').read_text(),tag+' x64')

    if caso in ('j','k'):
     def totals(a):return {k:int(v) for k,v in (y.split('=') for y in a.split()[1:])}
     reference=totals(Path('codigo/etapa1/w132g/evidencia/cadenas.txt').read_text())
     new=totals(get('cadenas.txt'))
     check(new.pop('consults')<reference.pop('consults') and new==reference,tag+' mismas respuestas en cadenas con menos consultas')
    if caso=='k':
     from datetime import datetime
     check('-fprofile-use=' in cmd and '-fprofile-generate' not in cmd,tag+' binario con perfil')
     flags=get('compilador-generacion.txt')
     check('-fprofile-generate=' in flags and '-fprofile-update=atomic' in flags,tag+' contadores del perfil')
     check(get('generador.sha256')!=get('binario.sha256') and 'arranque128.cpp.gcda' in get('contadores.sha256'),tag+' perfil y ejecutables separados')
     check(get('perfil-inicio.utc')<get('perfil-fin.utc')<get('inicio.utc'),tag+' cronología del perfil')
     inicio,fin=[datetime.strptime(get(k),'%Y-%m-%dT%H:%M:%SZ') for k in ['perfil-inicio.utc','perfil-fin.utc']]
     train=list(csv.DictReader(io.StringIO(get('perfil.csv'))))[-1]
     check(get('perfil-fin.txt')=='step_limit' and int(train['steps'])>=2700000000,tag+' fin del perfil')
     par['perfil']=dict(duracion_s=int((fin-inicio).total_seconds()),motor_ms=int(train['ms']),pasos=int(train['steps']),fin=get('perfil-fin.txt'))
     check('checks=265216 mismatches=0' in (carpeta/'evidencia/comparacion-x64.txt').read_text(),tag+' igualdad por posición')
   else:
    check('-fprofile-' not in cmd,tag+' configuración de control')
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
   if nueva or tag in ('v132-7','v132-8','v132-9'):
    check(c['attached']==c['private_enabled']==16 and c['adaptive_bus'],label+' circuito')
    check(0<=x['inside']<=x['steps']<=r['sustitucion']+r['terminal'] and 0<=q['shift_steps']<=q['of_them']['composed_laws'],label+' cadena')
   if nueva or tag in ('v132-8','v132-9'):check(c['session_selects_bus'] and not t['bus_backoff_rounds'],label+' reparto')
   if nueva or tag=='v132-9':
    check(e['smp_over_budget_steps']==e['smp_over_budget_dispatches']==0,label+' exceso')
    check(e['zero_fill_worker_bursts']+e['zero_fill_coordinator_bursts']==e['zero_fill_extended_bursts'],label+' ampliaciones')
    check(e['zero_fill_worker_extra_steps']+e['zero_fill_coordinator_extra_steps']<=e['zero_fill_steps'],label+' saldo')
   r.update(directos_sin_ceros=r['directos']-r['ceros'],conectadas=c.get('attached'),con_respuestas=c.get('cpus_with_answers'),
            consultas_cadena=x.get('consults',0),pasos_cadena=x.get('steps',0),interiores=x.get('inside',0),desplazamientos=q.get('shift_steps',0),
            varios=t['multi_worker_guest_steps'],aplazados=t['bus_backoff_rounds'],ampliaciones=e['zero_fill_extended_bursts'],
            coordinador=e.get('zero_fill_coordinator_bursts'),trabajadores=e.get('zero_fill_worker_bursts'),
            extra_coord=e.get('zero_fill_coordinator_extra_steps'),extra_trab=e.get('zero_fill_worker_extra_steps'),
            despachos_excedidos=e.get('smp_over_budget_dispatches'),pasos_excedidos=e.get('smp_over_budget_steps'))
   ruta=t.get('laplace_dispatch',{}).get('routes',{}).get('ether',{})
   te=q.get('terminal',{})
   cc=tiempos[r['id']]
   muestra=ruta.get('sample_steps',0)
   gasto=ruta.get('sample_ns',0)
   r.update(ensayos_bus=int(cc.get('trials',0)),solo=int(cc.get('coordinator',0)),tasa_solo=int(cc.get('alone_per_s',0)),tasa_varios=int(cc.get('lanes_per_s',0)),ether_muestra=muestra,ether_ns=gasto,
      ns_por_paso=round(gasto/muestra,4) if muestra else None,banderas=s['ether_jit_totals'].get('lazy_flag_materializations',0),
      consultas_terminal=te.get('trials',0),memorizaciones=te.get('saved',0),salidas_nativas=te.get('native_exits'),diferidas=te.get('chain_deferred'),
      wim_verificados=t['laplace_codec'].get('wim_verified',0))
   r['porcentaje_sin_ceros']=round(100*r['directos_sin_ceros']/(r['total']-r['ceros']),6) if r['total']>r['ceros'] else None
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
  if caso or tag in ('v130','v132-9'):
   ops=list(csv.DictReader(io.StringIO(get('operaciones.csv'))))
   malas=[v for v in ops if v['rejected']=='1' and int(v['ms'])<=b['ms']]
   for entry in malas:rechazos.append(dict(version=tag,**entry))
   equipos=json.loads(z.read(b['id']+'/estado.json'))
   nv=equipos['qssd_nvme']['errors']
   usb=equipos['installer_media']['xhci_errors']
   scsi=equipos['installer_media']['usb_scsi_errors']
   check(len([r for r in malas if r['device']=='nvme'])==nv and len([r for r in malas if r['device']=='xhci'])==usb,tag+' trazas y errores')
   check(equipos['cpu_topology']['laplace_codec']['wim_blocks']==3048 and equipos['cpu_topology']['laplace_codec']['wim_verified']==46,tag+' WIM')
   for op in [o for o in malas if o['device']=='usb3']:
    check(any(r['device']=='xhci' and abs(int(r['ms'])-int(op['ms']))<=2 for r in malas),tag+' correlación USB')
   perfiles.append(dict(version=tag,nvme=nv,xhci=usb,scsi=scsi,registros_rechazados=len(malas),
     lid_nvme=','.join(x['nvme_lid'] for x in malas if x['nvme_lid']),opcion_nvme=','.join(x['nvme_cdw10'] for x in malas if x['nvme_cdw10']),
     usb_valor=','.join(x['usb_value'] for x in malas if x['usb_value'])))
  f,why=familias.clasificar(json.loads(z.read(b['id']+'/estado.json')))
  families.extend(dict(version=tag,**x) for x in f)
  reasons.extend(dict(version=tag,**x) for x in why)
  nr=sum(v['pasos'] for v in why if v['codigo'] in ('CPU-04','CPU-02') and v['motivo']=='bloque_sin_salto_a_su_inicio')
  last=None
  marca_ms=0
  for phase,bound in [('UEFI',a),('Modo usuario',u),('Instalador',b)]:
   dif={k:bound[k]-(last[k] if last else 0) for k in ('ms','total','directos','ceros','directos_sin_ceros','sustitucion','terminal','exclusion','induccion','ensayos_induccion')}
   actual_ms=bound['salida_uefi'] if phase=='UEFI' else bound['ms']
   dif['ms']=actual_ms-marca_ms
   marca_ms=actual_ms
   check(all(v>=0 for v in dif.values()),tag+' fases')
   phases.append(dict(version=tag,hasta=phase,id=bound['id'],porcentaje=round(100*dif['directos']/dif['total'],6),**dif))
   last=bound
  if caso or tag in ('v132-6','v132-7','v132-8','v132-9'):
   v=min(rr,key=lambda r:abs(r['total']-24570000000))
   paired.append(dict(version=tag,desviacion=v['total']-24570000000,**v))
  label=tag[1:].replace('131-perfil','131 · perfil').replace('132-','132.')
  if caso and not nueva:label='130 · control de '+('132.10' if caso=='j' else '132.11')
  if nueva:
   check(b['con_respuestas']==16 and b['interiores']>0 and b['desplazamientos']>0 and b['salidas_nativas']>0,tag+' rutas al llegar a Setup')
  anterior=rr[rr.index(b)-1]
  check(not anterior['instalador'] and anterior['ms']<b['ms'],tag+' inicio de intervalo')
  item=dict(previo_ms=anterior['ms'],previo_id=anterior['id'],version=tag,nombre=label,run=rec['run'],prime_tree=get('prime.tree'),mundo_x=mx,capturas=len(rr),uefi_ms=a['salida_uefi'],usuario_ms=u['ms'],setup_ms=b['ms'],primer_usuario=u['id'],porcentaje_desde_usuario=phases[-1]['porcentaje'],registros_logica_sin_retorno=nr,**b)
  results.append(item)
  vis.append(dict(summary=item,rows=shown,family=f,segments=phases[-3:]))
  print('HITO',tag,stamp(a['salida_uefi']),stamp(u['ms']),stamp(b['ms']),b['id'],b['total'],b['directos'],b['porcentaje'],b['ceros'],b['directos_sin_ceros'],b['faltan'],b['ensayos_induccion'],b['induccion'],b['varios'],b['aplazados'],len(rr))
  if tag=='v132-9':
   print('DETALLE',json.dumps(item,separators=(',',':')))
   print('FAMILIAS',[(x['codigo'],x['traducido_sin_cierre']) for x in f])
   print('OCR',get(b['id']+'/ocr.txt')[:280].replace('\n',' '))
for caso,par in pares.items():
 a=par['candidata'];b=par['control']
 check(a['host']==b['host'] and a['run']==b['run'] and a['sha']==b['sha'] and a['binario']!=b['binario'],'pareja de binarios')
 check(a['inicio']<a['fin']<=b['inicio']<b['fin'],'ejecuciones sucesivas')
 x,y=[next(t for t in results if t['version']==k['tag']) for k in (a,b)]
 par['ahorro_ms']=y['ms']-x['ms']
 par['ahorro_minimo_ms']=y['previo_ms']-x['ms']
 par['ahorro_maximo_ms']=y['ms']-x['previo_ms']
 par['ahorro_historico_ms']=results[0]['ms']-x['ms']
 par['mejora_pct']=round(100*par['ahorro_ms']/y['ms'],6)
 print('COMPARACIÓN',caso,par['ahorro_ms'],'ms frente al control y',par['ahorro_historico_ms'],'ms frente a la 130 histórica')
if 'k' in pares:
 prueba=next(x for x in results if x['version']=='v132-11')
 base9=next(x for x in results if x['version']=='v132-9')
 check(prueba['png_sha256']==results[0]['png_sha256']==next(x['png_sha256'] for x in results if x['version']=='v130-control-k'),'pantallas de instalación de la pareja y la referencia histórica')
 check(prueba['porcentaje']>base9['porcentaje'] and prueba['porcentaje_sin_ceros']>base9['porcentaje_sin_ceros'],'cobertura y resolución sin ceros')
 c9=[r for r in shots if r['version']=='v132-9']
 inferior=max((r for r in c9 if r['total']<=prueba['total']),key=lambda r:r['total'])
 superior=min((r for r in c9 if r['total']>=prueba['total']),key=lambda r:r['total'])
 comparables=[{k:r[k] for k in ['version','id','ms','total','directos','ceros','directos_sin_ceros','porcentaje_sin_ceros']} for r in (inferior,prueba,superior)]
 table('trabajo_comparable.csv',comparables)
 pares['k']['cortes']=comparables
 print('MISMO_TRAMO',[(c['id'],c['total'],c['directos_sin_ceros']) for c in comparables])
if perfiles:
 table('rechazos.csv',rechazos)
 table('dispositivos.csv',perfiles)
 if 'k' in pares:
  check(sha('Instalador-132.11.png')==prueba['png_sha256'],'imagen viva de la 132.11')
  print('DISPOSITIVOS',[(v['version'],v['nvme'],v['xhci'],v['scsi']) for v in perfiles])
if 'k' in pares:
 por_version={t['version']:t for t in results}
 balance=[]
 for ref,dest in [('v130','v132-9'),('v130-control-j','v132-10'),('v132-9','v132-11'),('v130','v132-11'),('v130-control-k','v132-11')]:
  ori,fin=[por_version[x] for x in [ref,dest]]
  # Descomponer la diferencia de tiempo con el ritmo inicial como referencia.
  n0,n1=ori['total'],fin['total']
  t0,t1=ori['ms'],fin['ms']
  esperado=t0*n1/n0
  por_cantidad=round(esperado-t0)
  por_ritmo=round(t1-esperado)
  check(por_cantidad+por_ritmo==t1-t0,dest+' balance del tiempo de reloj')
  balance.append(dict(base=ref,version=dest,base_ns_por_paso=round(t0*1e6/n0,6),
    ns_por_paso=round(t1*1e6/n1,6),variacion_ns_pct=round((t1*n0/(t0*n1)-1)*100,6),
    variacion_pasos=n1-n0,variacion_pasos_pct=round(100*(n1/n0-1),6),
    a_ritmo_base_ms=round(esperado),por_cantidad_ms=por_cantidad,por_ritmo_ms=por_ritmo,diferencia_ms=t1-t0))
 table('tiempo_por_paso.csv',balance)
 rutas=[]
 for key in ('ceros','sustitucion','terminal','terminal_con_lectura','memoria_reutilizada',
             'convergencia','sufijo','identidad','exclusion','desplazamientos','pasos_cadena',
             'interiores','consultas_cadena','bits_indiferentes','bloques_cortos','induccion',
             'ensayos_induccion','interpretados','bloques_wim'):
  valores={p:por_version[p][key] for p in ('v132-9','v132-10','v132-11')}
  antes=valores['v132-9']
  final=valores['v132-11']
  check(not antes or final>0,'actividad de '+key)
  rutas.append(dict(contador=key,**valores,diferencia_11_9=final-antes,
                    por_millon_9=round(1e6*antes/base9['total'],3),
                    por_millon_11=round(1e6*final/prueba['total'],3)))
 table('actividad.csv',rutas)
 check(pares['k']['ahorro_minimo_ms']>0 and results[0]['previo_ms']>prueba['ms'],'intervalos de las dos referencias')
 check(len(results)==15 and len(families)==15*14,'cobertura del informe')
reg=manifest['diferencial_11']
pack=Path('pruebas/regresion-132-11.zip')
check('sha256:'+sha(pack)==reg['digest'] and pack.stat().st_size==reg['bytes'],'huella de la prueba de CPU')
with zipfile.ZipFile(pack) as z:
 def tokens(line):return dict(tok.split('=',1) for tok in line.split() if '=' in tok)
 check(z.testzip() is None and z.read('ensayo.sha').decode().strip()==reg['commit'],'procedencia de la CPU')
 check(z.read('prime.tree').decode().strip()==prueba['prime_tree'] and z.read('mundo.sha').decode().strip()==prueba['mundo_x'],'fuentes de la CPU de la 132.11')
 check(z.read('fuentes.sha256')==Path('codigo/etapa1/w132k/fuentes.sha256').read_bytes(),'manifiesto de la CPU')
 check(z.read('perfil.sha256').strip(),'perfil independiente de CPU')
 total=0;programas=0
 for mode in ['on','off']:
  archivo='maquina-'+mode+'.txt'
  ref=tokens((Path('codigo/etapa1/w132g/evidencia')/archivo).read_text())
  res=tokens(z.read(archivo).decode())
  perfil=tokens(z.read('perfil-'+mode+'.txt').decode())
  check(all(res[k]==ref[k] for k in ('seed','programs','comparisons','mismatches','reference_steps','arm64_blocks')),'equivalencia histórica '+mode)
  check(perfil['seed']!=res['seed'] and perfil['programs']=='128' and perfil['mismatches']=='0','control del perfil '+mode)
  check(res['arm64_blocks']=='yes' and res['mismatches']=='0','CPU nativa '+mode)
  programas+=int(res['programs']);total+=int(res['comparisons'])
 check((programas,total)==(20000,60000),'volumen de comparación')
 print('CPU_ARM64_OK',programas,total,'diferencias=0')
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
data=dict(pares=pares,iso=analizar.ISO,bytes=5827438592,controles=bench,smp=smp,comparacion=results,origen=manifest,configuracion=switches)
out['resultados.json']=dump(data).encode()
page=Path('visor.html.in').read_text(encoding='utf8').replace('__DATA__',json.dumps(dict(pares=pares,runs=vis,photos=photos,bench=bench,smp=smp,paired=paired,iso=analizar.ISO),ensure_ascii=False,separators=(',',':')).replace('</','<\\/'))
out['Windows10-Laplace132-11.html']=page.encode()
for p,v in out.items():
 if produce:Path(p).write_bytes(v)
 else:check(Path(p).read_bytes()==v,p+' verificación contra los registros')
if produce:
 files=sorted(f for f in root.rglob('*') if f.is_file() and f.name!='SHA256SUMS')
 Path('SHA256SUMS').write_text(''.join(sha(f)+'  '+f.relative_to(root).as_posix()+'\n' for f in files))
print('VERIFICADO',len(results),'arranques',len(shots),'capturas',len(indexes),'imágenes únicas',len(bench),'series del códec',sha('Windows10-Laplace132-11.html'))
