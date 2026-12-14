"""Summarize every handoff independently, without using estimated savings."""
from pathlib import Path
import csv,json,sys,shutil,hashlib
out=Path('registro')
name=sys.argv[1]
code=name.split('-')[-1]
original=Path('tmp-'+name)
target=out/name
target.mkdir()
for f in ['fin','tiempos.csv','operaciones.csv']:
    shutil.copyfile(original/f,target/f)
last=original/(original/'ultimo').read_text().strip()
shutil.copyfile(last/'estado.json',target/'estado.json')
d=json.loads((last/'estado.json').read_text())
if (last/'pantalla.ppm').exists():
    from PIL import Image
    with Image.open(last/'pantalla.ppm') as im: im.save(target/'pantalla.png')
r=list(csv.DictReader((target/'tiempos.csv').open()))[-1]
co=d['cpu_topology']['laplace_codec']
u=d['uefi_boot']
assert (target/'fin').read_text().strip()=='ExitBootServices'
assert u['exited_boot_services'] and int(r['exit_ms'])>0
assert d['laplace']['mode']=='act' and d['iso_file_bytes']==5827438592
assert d['disk']['write_sectors']==0 and not co['mismatches']
assert u['block_reads']==2688 and u['block_bytes']==698531328
record=dict(test=name,exit_ms=int(r['exit_ms']),steps=int(r['steps']),wim=co.get('wim_blocks',0),
            bytes=co.get('wim_bytes',0),reused=co.get('wim_reused',0),checked=co.get('wim_observed',0),
            media_bytes=u['block_bytes'],media_reads=u['block_reads'],nvme_writes=d['disk']['write_sectors'])
if code=='128': assert not co['takeovers']
elif code=='129':
    assert co['wim_partial_blocks']>0 and co['wim_blocks']>0 and not co['wim_invalidated']
    assert co['wim_entries']==co['wim_blocks']+co['wim_observed']+co['wim_declined']
else:
    assert code=='cotejo' and not co['wim_blocks'] and not co['wim_invalidated']
    shutil.copyfile('cotejos.csv',target/'cotejos.csv')
    data=[tuple(map(int,row)) for row in csv.reader(open('cotejos.csv'))]
    assert len(data)==co['wim_observed'] and len(data)>0
    assert all(same==1 and 16<n<=32768 for n,same,steps in data)
    record['comparisons']=len(data)
    record['compared_bytes']=sum(n for n,_,_ in data)
    record['partial']=sum(n<32768 for n,_,_ in data)
    record['guest_codec_steps']=sum(steps for _,_,steps in data)
print(json.dumps(record))
(target/'medicion.json').write_text(json.dumps(record,indent=2)+'\n')
