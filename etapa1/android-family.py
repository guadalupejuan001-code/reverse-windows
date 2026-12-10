"""Read the diagnostic produced by the installed release APK after starting its own UEFI check."""
import json
from pathlib import Path
import os
import re
import subprocess
import time
import xml.etree.ElementTree as ET

app = os.environ['APP_PACKAGE']
def adb(*args,check=True):
    r=subprocess.run(['adb',*map(str,args)],text=True,stdout=subprocess.PIPE,stderr=subprocess.PIPE,timeout=45)
    if check and r.returncode: raise RuntimeError((args,r.stderr[-400:]))
    return r.stdout
def screen():
    adb('shell','uiautomator','dump','/sdcard/family-ui.xml')
    return list(ET.fromstring(adb('exec-out','cat','/sdcard/family-ui.xml')).iter('node'))
def tap(items,*labels):
    for label in labels:
        for item in items:
            if label not in (item.get('text','').casefold(),item.get('content-desc','').casefold()):continue
            x,y,r,b=map(int,re.findall(r'\d+',item.get('bounds','')))
            if r>x and b>y:
                adb('shell','input','tap',(r+x)//2,(b+y)//2)
                return True
    return False
def swipe():
    adb('shell','input','swipe',370,720,370,270,350)
def root_section(raw):
    j=json.loads(raw)
    for _ in range(4):
        if 'mundo_x_state' in j: return j
        j=j['last_machine_diagnostic']
    raise KeyError('family_work')
apk,=Path('apk').glob('*.apk')
adb('root')
adb('wait-for-device')
adb('install','-g',apk)
version_code = int(re.search(r'versionCode=(\d+)', adb('shell','dumpsys','package',app)).group(1))
assert version_code == int(os.environ['APP_VERSION_CODE'])
adb('shell','wm','size','850x1150')
adb('shell','wm','density','190')
adb('shell','am','start','-W','-n',app+'/com.reversewindows.android.MainActivity')
for name,labels in [('settings',['ajustes','configurar arranque']),('equipment',['equipo','equipo virtual']),('boot',['probar uefi'])]:
    for _ in range(12):
        items=screen()
        if tap(items,*labels):break
        if not tap(items,'got it','ok','entendido','permitir','allow','controles'):
            if name=='boot':swipe()
        time.sleep(.5)
    else:raise RuntimeError(name+str([i.get('text') for i in items if i.get('text')]))
last=''; files=[f'/data/user/0/{app}/files/ultimo-diagnostico.json',f'/data/user/0/{app}/cache/session-diagnostic-export.json']
for i in range(75):
    for f in files:
        raw=adb('exec-out','cat',f,check=False)
        try:
            machine=root_section(raw)
            fam=machine['mundo_x_state']['family_work']
            assert machine['source'] == 'uefi-check', machine['source']
            assert machine['ether_arm64']['mundo_x_source_sha'] == os.environ['MUNDO_X_SHA'], machine['ether_arm64']
            n=fam['retirados']
            if not n:continue
            assert fam['version']==2 and n==fam['gobernados_atribuidos']+fam['sin_atribucion_de_gobierno']
            scalars=fam['interprete_por_familia']
            assert sum(f['canonicas_observadas'] for f in scalars.values())==machine['interpreted_opcodes']['steps']
            assert all(f['resuelto_sin_recorrer']==0 for f in scalars.values())
            ids={f'CPU-{n:02d}' for n in range(1,15)}
            assert ids=={row['codigo'] for row in scalars.values() if row['codigo']}
            assert sum(r['retirados'] for r in fam['eter']['desglose_por_instruccion'].values())==fam['eter']['pasos_traducidos']
            assert set(fam['cpu_por_familia'])==ids|{'sin_clasificar'}
            operators = fam['familias_con_operador']
            for key, closed in (
                ('memoria_acumuladores_por_barrido', False),
                ('memoria_ciclos_en_orden', False),
                ('registros_ciclos_en_orden', False),
                ('memoria_acumuladores_por_regla', True),
            ):
                row = operators[key]
                assert row['expresado'] == row['gobernado'], (key, row)
                assert row['resuelto_sin_recorrer'] == (row['gobernado'] if closed else 0), (key, row)

            Path('android-family.json').write_text(json.dumps({'source':machine['source'],'version_code':version_code,'machine_status':machine['status'],'family_work':fam},indent=2))
            print('ANDROID_FAMILY_EXPORT_PASS',n,'retired,',len(scalars),'interpreter families')
            raise SystemExit(0)
        except (KeyError,TypeError,ValueError): pass
    if i in (5,12,25,40):
        items=screen()
        last=[i.get('text') for i in items if i.get('text')]
        tap(items,'diagnóstico','guardar json completo','controles')
    time.sleep(1)
raise RuntimeError(str(last)+' '+adb('shell','ls','-l',f'/data/user/0/{app}/files',check=False))
