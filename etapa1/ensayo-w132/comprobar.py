"""Read the first legible Setup frame, not the later shutdown telemetry."""
import json,sys,csv
from pathlib import Path
def trial(root):
 def get(f):return (root/f).read_text().strip()
 assert get('fin')=='screen_observed' and get('retorno')=='0'
 assert get('iso.sha256').split()[0]=='bf02c401644a4a9249ee206faa9fd1691f4ec18bb37a9ea4ffe5c010dc147492'
 assert int(get('bytes.txt'))==5827438592
 cand=root.parent.name=='candidata'
 hit=None;user=None
 for a in csv.DictReader((root/'tiempos.csv').open()):
  p=root/a['id']
  st=json.loads((p/'estado.json').read_text())
  co=st['cpu_topology']['laplace_codec']
  assert not co['mismatches'] and not co['wim_invalidated']
  assert not int(st.get('windows_halt',{}).get('bugcheck_code') or '0',16)
  assert st['laplace']['mode']=='act' and st['cpu_topology']['logical_processors']==16
  steps=st['laplace']['steps'];q=st['mundo_x_state']['resolution']
  total=q['governed_steps']
  assert total==steps['phase']==int(a['steps'])
  assert total==sum(steps[k] for k in ('law','cycle_closed_form','reuse','codec_fresh','translated','interpreted'))
  law=q['desglose_resolucion']
  assert sum(law.values())==q['resolved_by_law_steps']==sum(q['of_them'].values())
  direct=law['sin_recorrer_confirmados']+sum(q.get(k,{}).get('steps',0) for k in ['terminal','substitution','exclusion'])
  assert 0<=direct<=total
  if cand:
   e=st['ether_next'];c=st['laplace_circuit']
   assert c['attached']==c['private_enabled']==16 and c['session_selects_bus'] and c['adaptive_bus']
   assert e['smp_over_budget_steps']==e['smp_over_budget_dispatches']==st['cpu_topology']['bus_backoff_rounds']==0
   assert e['zero_fill_worker_bursts']+e['zero_fill_coordinator_bursts']==e['zero_fill_extended_bursts']
   assert e['zero_fill_worker_extra_steps']+e['zero_fill_coordinator_extra_steps']<=e['zero_fill_steps']
   assert q['chain']['inside']<=q['chain']['steps']<=q['terminal']['steps']+q['substitution']['steps']<=steps['translated']
  if st['windows_boot']['stage']!='windows_userspace':continue
  user=user or int(a['ms'])
  text=(p/'ocr.txt').read_text().casefold() if (p/'ocr.txt').is_file() else ''
  if hit or not any(all(w in text for w in words) for words in [('teclado','idioma','formato'),('idioma','teclado','siguiente'),('instalar ahora','reparar')]):continue
  assert co['wim_blocks']>0 and co['wim_verified']>0 and co['wim_entries']==co['wim_observed']+co['wim_blocks']+co['wim_declined']
  hit=dict(version=root.parent.name,id=a['id'],ms=int(a['ms']),usuario=user,uefi=int(a['exit_ms']),pasos=total,directos=direct,cobertura=100*direct/total,ceros=q['of_them']['zero_regions'],wim=co['wim_blocks'])
  if cand:
   assert c['cpus_with_answers']==16 and q['chain']['inside'] and q['shift_steps'] and q['terminal']['native_exits']
   hit.update(cadena=q['chain'],bloques=q['terminal'],excesos=e['smp_over_budget_steps'],respuestas=c['cpus_with_answers'])
 assert hit
 print('SETUP_RESULT',json.dumps(hit))
 return hit
runs=[trial(Path(f)) for f in sys.argv[1:]]
if len(runs)==2:
 a,b=runs
 print('DIFERENCIA_MS',a['ms']-b['ms'],'HISTORICA_MS',a['ms']-4830000,'MEJOR_COBERTURA_QUE_130',a['cobertura']>b['cobertura'])
