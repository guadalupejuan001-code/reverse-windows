"""Recorta solo telemetría del arranque de prueba. Omite pantallas, memoria y registros de Windows."""
import json,sys,csv
from pathlib import Path
p=Path(sys.argv[1])
for side in ('A','B'):
 d=p/side
 rows=list(csv.DictReader((d/'tiempos.csv').open()))
 for r in rows:
  q=json.load((d/r['id']/'estado.json').open())
  t=q['cpu_topology']
  sel={k:v for k,v in t.items() if k.startswith('laplace_joint_') or k in ('logical_processors','started','host_workers','host_workers_capacity','pause_yields','multi_worker_guest_steps','coordinator_shared_bus_rounds')}
  filt=lambda a,keys:{k:v for k,v in q.get(a,{}).items() if k in keys}
  x={'side':side,'time_ms':int(r['ms']),'capture':r['id'],'state':q['status'],'source':q['source'],'iso_bytes':q['iso_bytes'],
     'iso_reads':q['iso_file_pread_calls'],'exited':q['uefi_boot']['exited_boot_services'],'topology':sel,'session_steps':q['boot_progress']['session_steps'],
     'stage':filt('windows_boot',['stage','build']),'pnp':filt('windows_pnp',['nodes_read','status']),
     'drivers':{k:{a:b for a,b in (q.get('windows_pnp',{}).get(k) or {}).items() if a in ['service','state','problem','problem_status']} for k in ['xhci','nvme','gpu']},
     'vram':filt('guest_gpu',['enabled','attached']),'ram':filt('ram_profile',['memory_backend','field_seed','ram_bus_transfer_bytes','resident_ceiling_bytes','resident_budget_bytes','resident_bytes','spill_limit_bytes','spilled_bytes']),
     'disk':filt('disk',['logical_bytes','transport','read_sectors','write_sectors','commits']),
     'nvme':filt('qssd_nvme',['ready','commands','errors']),'arm64':filt('ether_arm64',['host_supported','enabled','executed_blocks']),
     'restarts':q['boot_progress']['restarts'],'tpm':filt('tpm2',['commands','transport_errors']),
     'bugcheck':dict(code=(q['windows_bugcheck'].get('decoded') or {}).get('bugcheck_code'),confirmed=q['windows_bugcheck'].get('new_bugcheck_confirmed')) if q.get('windows_bugcheck') else None}
  print(json.dumps(x,ensure_ascii=False,separators=(',',':')))
