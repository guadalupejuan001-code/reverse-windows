"""Revisar el resultado de la ISO y la identidad de la APK sin ejecutar archivos recibidos."""
from pathlib import Path
from hashlib import sha256
from zipfile import ZipFile
import csv, json, os, re

def check(ok, what):
    if not ok:
        raise SystemExit("Entrega bloqueada por " + what)

root=Path(__file__).resolve().parent
run=Path('iso')
apk_dir=Path('paquete')
pin=json.loads((root/'entrega.json').read_text())
apk=apk_dir/pin['archivo']
check(sha256(apk.read_bytes()).hexdigest()==pin['sha256'],'huella APK')
check((apk_dir/'evidence/fuentes.sha256').read_bytes()==(root/'fuentes-iso.sha256').read_bytes()==(run/'fuentes.sha256').read_bytes(),'fuentes distintas')
check((run/'prime.tree').read_bytes()==(apk_dir/'evidence/prime.tree').read_bytes(),'árbol de Prime')
check((run/'ensayo.sha').read_text().strip()==pin['iso_sha'],'revisión ISO')
check((run/'iso.sha256').read_text().split()[0]==pin['medio'] and int((run/'bytes.txt').read_text())==5827438592,'medio')
check((run/'fin').read_text().strip()=='screen_observed' and int((run/'retorno').read_text())==0,'fin del ensayo')
m=json.loads((apk_dir/'evidence/integration-manifest.json').read_text())
check(m['version_code']==130 and m['application_id'].endswith('m130'),'identidad')
with ZipFile(apk) as z:
    deps=json.loads(z.read('assets/dependencies.lock.json'))
    check(any(c['key']=='mundo_x' and c['commit']==(run/'mundo.sha').read_text().strip() for c in deps['components']),'Mundo X')
    lib=z.read('lib/arm64-v8a/libreverse_windows_android.so')
    check(all(q in lib for q in (b'cpl3',b'rechecked',b'wim_blocks',b'written_bytes')),'biblioteca ARM64')
sig=(apk_dir/'evidence/apk-signature.txt').read_text()
check(all(re.search('Verified using '+v+r' scheme .*: true',sig) for v in ('v2','v3')),'firma')
for text in [(apk_dir/'evidence/host-tests.txt').read_text(),Path('arm/arm.txt').read_text()]:
    check(all(field in text for field in ['SERIES_EQUIVALENCE_PASS','SERIES_GUARDS_PASS','SERIES_AB_PASS','WIM_ENTRY_PASS','LAPLACE_NVME_PASS','SMP_PASS']),'pruebas')
check('11 de 11 correctas' in Path('android/android-result.txt').read_text(),'Android')
user=setup=None
for row in csv.DictReader((run/'tiempos.csv').open()):
    check(re.fullmatch('c[0-9]{4}',row['id']),'identificador')
    p=run/row['id']
    d=json.loads((p/'estado.json').read_text())
    t=int(row['ms'])
    l=d['laplace']['steps']
    check(l['phase']==int(row['steps'])==sum(l[k] for k in ('law','cycle_closed_form','translated','interpreted','codec_fresh','reuse')),'balance')
    cpu=d['cpu_topology']
    x=cpu['laplace_dispatch']
    s=x['series']
    c=cpu['laplace_codec']
    g=x['governor']['operators']['series']
    check(d['laplace']['mode']=='act' and cpu['logical_processors']==16 and cpu['ram_lanes']['enabled'],'configuración')
    check(not c['mismatches'] and not c['wim_invalidated'],'comparación WIM')
    check(g['steps']==s['boot']+s['secondary']+s['lane']==s['cpl0']+s['cpl3']==sum(s[k] for k in ('mulx','adx','sha','simd','other')),'contabilidad de series')
    if d['windows_boot']['stage']=='windows_userspace':
        if user is None:
            user=t
            initial=s['cpl3']
        if setup is None and (p/'ocr.txt').is_file() and all(k in (p/'ocr.txt').read_text().casefold() for k in ['idioma','teclado','siguiente']):
            check(sha256((p/'pantalla.png').read_bytes()).hexdigest()==pin['imagen'],'pantalla final')
            setup=t
            check(s['cpl3']>initial and c['wim_blocks']>0 and c['wim_verified']>0,'actividad real')
check(d['windows_halt']['read_success'] and int(d['windows_halt']['bugcheck_code'],16)==0,'parada de Windows')
check(user==pin['usuario_ms'] and setup==pin['selector_ms'] and user<setup<5610004,'tiempo hasta el selector de idioma frente a 129')
print('LAPLACE_130_RELEASE_GATE_PASS',user,setup,pin['sha256'])
