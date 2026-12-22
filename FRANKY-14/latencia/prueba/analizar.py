"""Uso: python3 analizar.py /ruta/rdl-run > resultados.json. Solo lectura."""
import json, re, sys
from pathlib import Path
folder = Path(sys.argv[1])
out = dict(revisiones={}, periodos={}, procesos=[])
def read(p):return json.loads((folder/p).read_bytes())
def delta(a,b):
    def change(key,sub):return b[key][sub]-a[key][sub]
    t=round(b['s']-a['s'], 4)
    clk=change('clock','active_clock_elapsed_ns')/1e9
    return dict(inicio=a['s'], fin=b['s'], pared_s=t, reloj_s=clk, factor=round(t/clk,4) if clk else None,
        pasos=b['steps']-a['steps'], Mpasos_s=round((b['steps']-a['steps'])/1e6/t,4),
        NVMe_ms=change('windows','nvme_service_ns')/1e6, ordenes=change('nvme','commands'),
        pread_ms=change('journal','pread_ns')/1e6, fsync_ms=change('journal','fsync_ns')/1e6,
        vencidas=change('windows','expired_bus_waits'), largas=change('windows','over_16_67_ms'),
        largas_con_nvme=change('windows','over_16_67_ms_with_nvme'), ventanas=change('windows','count'),
        consultas=change('screen','consultas'), cambios=change('screen','cuadros'), captura_ms=change('screen','ns')/1e6,
        reposo_ms=change('clock','idle_ns')/1e6, credito_s=change('clock','granted_ns')/1e9)
for tag in ['final11','final12','final13','bus13','bus14']:
    diag=read(tag+('/actual.json' if tag=='final12' else '/diagnostic.json'))
    log=(folder/(tag+'-estado.log')).read_text(errors='replace')
    serie=(folder/(tag+'-serie.log')).read_bytes()
    samples=[json.loads(x) for x in (folder/(tag+'-datos.jsonl')).read_bytes().splitlines(keepends=True) if x.endswith(b'\n')]
    attr=diag['mundo_x_state']['family_work']['atribucion_exclusiva']
    unknown=attr['motivos_sin_atribuir']['incremento_del_contador_de_maquina_sin_origen_registrado']
    counts=diag['laplace']['steps']
    assert counts['interpreted']==unknown+diag['interpreted_opcodes']['steps']+attr['pasos_sin_retiro']
    mx=re.search(r'Mundo X: pasos (\d+) .*? bloques (\d+) planes (\d+) aciertos (\d+).*?choques (\d+), codigo cambiado (\d+), sin version (\d+).*?cabezas de bucle (\d+) bucles seguidos (\d+)',log)
    if mx:
        executed,blocks,plans,hits,miss,stale,noversion,heads,loops=map(int,mx.groups())
        assert executed==unknown and plans==miss+stale+noversion
    clock=[p['clock'] for p in samples if p['clock']['enabled']]
    for c in clock:
        assert c['steps_per_second']==128000000
        assert c['steps']*125//16==c['granted_ns']+c['discarded_credit_ns']+c['credit_ns']
        assert c['host_ns']==c['granted_ns']+c['withheld_ns']+c['idle_ns']+c['stall_ns']
    assert len({c['active_clock_elapsed_ns']-c['granted_ns']-c['idle_ns']-c['stall_ns'] for c in clock})==1
    info=out['revisiones'][tag]=dict(muestras_reloj=len(clock),pasos=counts['phase'],agrupados=counts['law'],
         interpretados=counts['interpreted'],opcodes=diag['interpreted_opcodes']['steps'],sin_retiro=attr['pasos_sin_retiro'],
         sin_origen=unknown,pasos_mx=executed if mx else None,bloques=blocks if mx else None,
         pasos_por_bloque=round(executed/blocks,5) if mx else None, watchdog=diag['hal_observed']['hpet_clock_pacing'])
    if tag!='bus14':continue
    assert mx and counts['phase']==counts['interpreted']+counts['law']
    out['planes']=dict(creados=plans,aciertos=hits,direccion_distinta=miss,version_distinta=stale,sin_version=noversion,
        cabezas=heads,retornos_encadenados=loops)
    def at(t):return next(p for p in samples if p['s']==t)
    def marker(txt):return next(p for p in samples if p['serial_bytes']>=serie.index(txt)+len(txt))
    cambios=read('banco/cambios-bus14.json')
    panel=at(cambios['panel']['muestra_s'])
    fondo=at(cambios['avance']['muestra_s'])
    consola=marker(b'root@reverse:')
    x11=marker(b'\nX11_LISTO\r')
    tx=marker(b'TX_INIT')
    assert tx['nvme']['commands']==0
    for key,a,b in [('uefi_init',next(p for p in samples if p['uefi_exit']),tx),
                    ('init_consola',tx,consola),('consola_x11',consola,x11),('x11_panel',x11,panel),
                    ('panel_fondo',panel,fondo),('consola_fondo',consola,fondo),('fondo_fin',fondo,samples[-1]),
                    ('sin_io',at(682.23),at(707.26)),('sin_io_panel',at(1071.92),at(1097.02))]:
        out['periodos'][key]=delta(a,b)
    # Conservador. Excluir la última muestra sin avance y exigir contadores estables.
    def quiet(a,b):
        return (a['steps']<b['steps'] and all(a[k]==b[k] for k in ('nvme','journal','iso_read_us','qssd'))
            and a['windows']['nvme_service_ns']==b['windows']['nvme_service_ns'])
    qs=[delta(a,b) for a,b in zip(samples,samples[1:]) if quiet(a,b)]
    out['sin_io']=dict(intervalos=len(qs),segundos=round(sum(q['pared_s'] for q in qs),3),largas=sum(q['largas'] for q in qs))
    def first_peak(key):
        p=next(p for p in samples if p['windows'][key]==samples[-1]['windows'][key])
        return [p['s'],p['windows'][key]/1e6,p['nvme']['commands']]
    out['picos']={k:first_peak(k) for k in ['peak_ns','peak_nvme_slice_ns']}
    out['resolucion']=diag['mundo_x_state']['resolution']['desglose_resolucion']
    f=diag['cpu_topology']
    out['cpu']={k:f[k] for k in ('started','logical_processors','host_workers','laplace_joint_steps','laplace_joint_attempts','laplace_joint_waves','laplace_joint_frontier')}
    out['disco']=dict(reglas=samples[-1]['rules'],grupo=samples[-1]['joint'],descripciones=samples[-1]['descriptions'],sectores=samples[-1]['qssd']['read_sectors'],diario=samples[-1]['journal'])
    out['ventanas']=samples[-1]['windows']
    out['perfil']=[]
    for a,b in zip(samples,samples[1:]):
        if a['steps']<b['steps'] and a['clock']['enabled']:
            out['perfil'].append([a['s'],b['s'],round((b['clock']['active_clock_elapsed_ns']-a['clock']['active_clock_elapsed_ns'])/1e9,5),
               b['steps']-a['steps'],(b['windows']['nvme_service_ns']-a['windows']['nvme_service_ns'])/1e6,
               b['screen']['cuadros']-a['screen']['cuadros'],quiet(a,b)])
    for m in re.finditer(rb'(?m)^(Xorg|pcmanfm|tint2|openbox) +[A-Za-z+]+ +(\d+):(\d+):(\d+)\r?$',serie):
        p=next(p for p in samples if p['serial_bytes']>=m.end())
        out['procesos'].append([p['s'],m[1].decode(),int(m[2])*3600+int(m[3])*60+int(m[4])])
    out['uptime']=[[next(p['s'] for p in samples if p['serial_bytes']>=m.end()),float(m[1])] for m in re.finditer(rb'(?m)^(\d+\.\d+) \d+\.\d+\r?$',serie)]
print(json.dumps(out,ensure_ascii=False,indent=2))
