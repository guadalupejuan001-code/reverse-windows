"""Reúne únicamente los archivos verificados del ensayo. El token de Actions solo requiere lectura."""
from pathlib import Path
import json,subprocess,hashlib,shutil,sys,os
base=Path('etapa1/w132i/informe')
items=json.loads((base/'origen.json').read_text())
dest=Path('informe')
dest.mkdir()
def copyfile(p,t):
 t.parent.mkdir(exist_ok=True,parents=True)
 shutil.copyfile(p,t)
for f in ['LEEME.txt','origen.json','verificar.py','visor.html.in']:copyfile(base/f,dest/f)
def download(item,path):
 path.parent.mkdir(parents=True,exist_ok=True)
 url='repos/'+os.environ['GITHUB_REPOSITORY']+'/actions/artifacts/'+str(item['id'])+'/zip'
 with path.open('wb') as out:
  subprocess.run(['gh','api',url],stdout=out,check=True)
 if path.stat().st_size!=item['bytes'] or 'sha256:'+hashlib.sha256(path.read_bytes()).hexdigest()!=item['digest']:raise ValueError(path)
 print('SHA256_OK',path,item['digest'])
for rec in items['arranques']:
 download(rec,dest/'arranques'/(rec['tag']+'.zip'))
download(items['fuzz'],dest/'pruebas/fuzz-132g.zip')
src=['carriles','w123/windows-app.patch','w124/guest-lanes.patch','w128/nvme-test.patch','w129','w130','w131','w132','w132g','w132h','w132i']
for name in subprocess.check_output(['git','ls-files','--']+['etapa1/'+s for s in src],text=True).splitlines():
 if name.startswith(str(base)+'/'):continue
 f=Path(name)
 if not f.is_file() or f.is_symlink(): raise ValueError(name)
 copyfile(f,dest/'codigo'/name)
