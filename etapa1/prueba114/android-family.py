"""Read the diagnostic produced by the installed release APK after starting its own UEFI check."""
import json
import hashlib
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
previous_package = app.removesuffix('.m114') + '.m112'
assert previous_package != app
previous_files = list(Path('previous-apk').rglob('*.apk'))
assert previous_files
if previous_files:
    previous, = previous_files
    assert hashlib.sha256(previous.read_bytes()).hexdigest() == 'edd44a945c2a9d4b43a73c98d4271d136074703ae14d8b6db0e2dc04201914f9'
    adb('install', '-g', previous)
    marker = f'/data/user/0/{previous_package}/files/laplace-ci-marker'
    adb('shell', 'mkdir', '-p', f'/data/user/0/{previous_package}/files')
    adb('shell', 'touch', marker)
adb('install','-g',apk)
if previous_files:
    assert 'versionCode=112 ' in adb('shell', 'dumpsys', 'package', previous_package)
    adb('shell', 'test', '-f', marker)
    print('ANDROID_COEXISTENCE_PASS 112 and 114, data marker intact', flush=True)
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
            assert fam['version']==3 and n==fam['gobernados_atribuidos']+fam['sin_atribucion_de_gobierno']
            attr = fam['atribucion_exclusiva']
            partition = ('con_codigo_cpu', 'mem05', 'sin_codigo_con_operador', 'pasos_sin_retiro', 'sin_atribuir')
            assert attr['consistente'] and all(type(attr[key]) is int and attr[key] >= 0 for key in partition), attr
            assert n == sum(attr[key] for key in partition) == attr['con_codigo_cpu'] + attr['sin_codigo_cpu'], attr
            assert attr['sin_atribuir'] == sum(attr['motivos_sin_atribuir'].values()), attr
            assert attr['sin_codigo_con_operador'] == sum(attr['operadores_sin_codigo'].values()), attr
            observed = fam['familias_con_contador_de_retiro']
            names = {'memoria_acumuladores_y_listas', 'memoria_salidas_por_dato', 'memoria_leer_operar_escribir',
                     'codigo_fuera_de_ciclos', 'efectos_de_banderas', 'gpu_vram', 'planificacion_smp'}
            assert names <= observed.keys() and not fam['familias_sin_contador_de_retiro'], observed
            assert all(type(observed[key]['retirados_observados']) is int and observed[key]['retirados_observados'] >= 0 for key in names), observed
            composer = machine['mundo_x_state']['composer']
            short = {}
            for key, route in (('registers', composer), ('memory', composer['memory'])):
                row = route['medicion_few_rounds']
                bins = row['intentos_por_vueltas_hasta_salida'] + row['intentos_por_vueltas_concedidas']
                assert bins and all(type(v) is int and v >= 0 for v in bins), row
                assert row['otros_intentos'] == 0 and sum(bins) + row['otros_intentos'] == route['not_answered']['few_rounds'], (route, row)
                assert 0 <= row['retiros_posteriores_observados_sin_duplicar'] <= n, row
                short[key] = row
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
                ('memoria_busquedas_por_barrido', False),
                ('memoria_busquedas_por_regla', True),
                ('memoria_actualizacion_de_palabra_fija', True),
            ):
                row = operators[key]
                assert row['expresado'] == row['gobernado'], (key, row)
                assert row['resuelto_sin_recorrer'] == (row['gobernado'] if closed else 0), (key, row)

            assert machine['processor_identity']['identity_level']==4, machine['processor_identity']
            extra = fam['memoria_etapa_1_subpartes_4_y_5']
            for cause in ['salida_no_afin','registro_fuera_de_dominio']:
                route = extra['salidas_y_registros'][cause]
                assert set(route)=={'compositor_en_orden','escalar_observado','eter_observado','bloque_portatil_observado'}
                assert all(type(v) is int and v>=0 for v in route.values())
            layout = extra['disposicion_memoria']
            assert layout['consistente'] and layout['etiquetas_solapables']
            dedup=layout['retiros_con_al_menos_una_disposicion_probada']
            overlap=layout['copias_solapadas']
            holes=layout['escrituras_con_huecos']
            assert 0<=max(overlap,holes)<=dedup<=overlap+holes and dedup<=layout['retiros_totales_del_compositor_memoria_en_orden']
            assert layout['retiros_totales_del_compositor_memoria_en_orden']==operators['memoria_ciclos_en_orden']['gobernado']
            mem = composer['memory']
            extra_steps={k:mem[k] for k in ('data_search_steps','data_search_rule_steps','fixed_word_rmw_steps','memory_multi_sum_steps')}
            assert all(type(v) is int and v>=0 for v in extra_steps.values())
            for field,key in [('data_search_steps','memoria_busquedas_por_barrido'),('data_search_rule_steps','memoria_busquedas_por_regla'),('fixed_word_rmw_steps','memoria_actualizacion_de_palabra_fija')]:
                assert extra_steps[field]==operators[key]['gobernado']
            print('ANDROID_LEVEL4_AND_MEMORY_STAGE1_FIELDS_PASS',extra_steps,flush=True)
            histogram = machine['ether_jit_totals']['generation_histogram']
            assert histogram['reconciles'] is True, histogram
            numeric = ('generations', 'dispatches', 'guest_steps', 'code_bytes', 'compile_ns')
            def bucket_totals(rows):
                assert set(rows) == {'0', '1', '2-9', '10-99', '100-999', '1000+'}, rows
                assert all(type(row[k]) is int and row[k] >= 0 for row in rows.values() for k in numeric), rows
                assert rows['0']['dispatches'] == rows['0']['guest_steps'] == 0
                assert rows['1']['dispatches'] == rows['1']['generations']
                for bucket, low, high in (('2-9',2,9),('10-99',10,99),('100-999',100,999),('1000+',1000,None)):
                    row = rows[bucket]
                    assert low*row['generations'] <= row['dispatches'], row
                    assert high is None or row['dispatches'] <= high*row['generations'], row
                return {key:sum(r[key] for r in rows.values()) for key in numeric}
            regular = bucket_totals(histogram['by_executions'])
            joint = bucket_totals(histogram['joint_by_executions'])
            jit = machine['ether_jit_totals']
            assert regular['generations'] == jit['translated_blocks'] and regular['compile_ns'] == jit['native_compile_ns'], regular
            assert joint['generations'] == histogram['joint_generations'] and joint['compile_ns'] == histogram['joint_compile_ns'], joint
            for metric, total in (('generations',histogram['published_generations']),('code_bytes',histogram['emitted_code_bytes']),
                                  ('dispatches',jit['executed_blocks']),('guest_steps',jit['guest_steps'])):
                assert regular[metric] + joint[metric] == total, (metric,regular,joint,total)
            closure = fam['causas_de_cierre_por_familia']
            assert set(closure) == {'CPU-02','CPU-04'}, closure
            for key, row in closure.items():
                native_retired = row['retiros_traducidos_con_cierre'] + row['retiros_traducidos_sin_cierre']
                assert native_retired == fam['eter']['desglose_por_instruccion'][key]['retirados'], row
                assert row['retiros_escalares_sin_cierre'] == scalars[key]['canonicas_observadas'], row
                assert row['desglose_nativo_completo'] and sum(row['forma_o_plan_de_los_traducidos_sin_cierre'].values()) == row['retiros_traducidos_sin_cierre'], row
                assert native_retired + row['retiros_escalares_sin_cierre'] + row['retiros_en_lotes_sin_desglose_de_cierre'] == fam['cpu_por_familia'][key]['retiros_clasificados'], row
            fallback = fam['scalar_fallback_by_family']['rows']
            for key in ('CPU-01', 'CPU-02', 'CPU-03', 'CPU-04', 'CPU-07'):
                row = fallback[key]
                assert row['reconciles'] and sum(row['by_cause'].values()) == row['retired'] == scalars[key]['canonicas_observadas'], row

            Path('android-family.json').write_text(json.dumps({'source':machine['source'],'version_code':version_code,'package':app,'previous_112_preserved':True,'processor_identity':machine['processor_identity'],'steps':extra_steps,'mundo':machine['ether_arm64']['mundo_x_source_sha'],'machine_status':machine['status'],'family_work':fam,'mediciones_few_rounds':short,'generation_histogram':histogram},indent=2))
            print('ANDROID_FAMILY_EXPORT_PASS',n,'retired,',len(scalars),'interpreter families')
            raise SystemExit(0)
        except (KeyError,TypeError,ValueError): pass
    if i in (5,12,25,40):
        items=screen()
        last=[i.get('text') for i in items if i.get('text')]
        tap(items,'diagnóstico','guardar json completo','controles')
    time.sleep(1)
raise RuntimeError(str(last)+' '+adb('shell','ls','-l',f'/data/user/0/{app}/files',check=False))
