"""Verifica los cortes de la ISO. El hito de Setup es la primera imagen legible."""
import csv, io, json, re, sys, statistics, zipfile
from pathlib import Path

ISO = 'bf02c401644a4a9249ee206faa9fd1691f4ec18bb37a9ea4ffe5c010dc147492'

def verificar(condicion, mensaje):
    if not condicion:
        raise ValueError(mensaje)

def medida(archivo):
    with zipfile.ZipFile(archivo) as z:
        verificar(z.read('iso.sha256').decode().split()[0] == ISO, 'ISO distinta')
        verificar(int(z.read('bytes.txt')) == 5827438592, 'Tamaño distinto')
        filas = list(csv.DictReader(io.StringIO(z.read('tiempos.csv').decode())))
        anterior = -1
        salida = []
        for f in filas:
            k = f['id']
            if k+'/estado.json' not in z.namelist():
                continue
            s = json.loads(z.read(k+'/estado.json'))
            r = s['mundo_x_state']['resolution']
            l = s['laplace']['steps']
            d = r['desglose_resolucion']
            n = l['phase']
            verificar(n == int(f['steps']) == r['governed_steps'] and n >= anterior, k+' contador')
            anterior = n
            verificar(sum(l[y] for y in ('law','translated','interpreted','cycle_closed_form','codec_fresh','reuse')) == n, k+' balance CPU')
            verificar(sum(d.values()) == r['resolved_by_law_steps'] == sum(r['of_them'].values()), k+' balance fórmulas')
            q = r.get('substitution',{}).get('steps',0)
            g = r.get('induction',{}).get('steps',0)
            h = r.get('read_proof',{}).get('steps',0)
            verificar(q <= l['translated'] and g <= r['of_them']['composed_laws'] and h <= r['of_them']['composed_memory_laws'], k+' desglose')
            # La inducción y las respuestas de lectura ya figuran en el primer sumando.
            # Las sustituciones de bloques sin bucle se contabilizan en Éter por separado.
            if 'convergence' in r:
                verificar(r['convergence']['steps']+h+r['column']['identity_steps']<=d['sin_recorrer_confirmados'], k+' nuevos cierres')
                verificar(r['convergence']['suffix_steps']+r['column']['steps']<=d['recorridos_confirmados'], k+' recorrido interno')
            # Only previously indexed ranges bypassed on a subsequent grant.
            # The directory scan predates the composer and belongs to batched
            # work, outside resolution.of_them. It never runs on a JIT turn.
            e = r.get('exclusion', {})
            excl = e.get('steps', 0)
            scan = s['cpu_topology']['laplace_dispatch']['governor']['operators']['scan']['steps']
            verificar(excl%8 == 0 and 16*e.get('ranges',0)<=excl<=scan and e.get('ranges',0)<=e.get('trials',0), k+' exclusión')
            verificar(excl<=l['law'], k+' cobertura agrupada')
            learned = r.get('terminal', {})
            memo = learned.get('steps',0)
            verificar(0<=learned.get('reads',0)<=memo and memo+q<=l['translated'], k+' terminal')
            verificar(0<=learned.get('extended',0)<=memo and 0<=learned.get('short',0)<=memo and learned.get('short',0)%2==0, k+' soporte')
            verificar(memo<=16*learned.get('trials',0) and learned.get('saved',0)<=learned.get('trials',0), k+' terminal attempts')
            directos = d['sin_recorrer_confirmados'] + q + excl + memo
            verificar(0 <= directos <= n, k+' cobertura')
            ocr = k+'/ocr.txt'
            texto = z.read(ocr).decode().casefold() if ocr in z.namelist() else ''
            setup = s['windows_boot']['stage']=='windows_userspace' and any(all(w in texto for w in grupo) for grupo in (
                ('teclado','idioma','formato'),('idioma','teclado','siguiente'),('instalar ahora','reparar')))
            co = s['cpu_topology']['laplace_codec']
            verificar(not co['wim_invalidated'] and not co['mismatches'], k+' WIM')
            verificar(co['wim_entries']==co['wim_observed']+co['wim_blocks']+co['wim_declined'], k+' entradas WIM')
            verificar(co['wim_bytes']==(co['wim_blocks']-co['wim_partial_blocks'])*32768+co['wim_partial_bytes'], k+' bytes WIM')
            salida.append(dict(id=k, ms=int(f['ms']), salida_uefi=int(f['exit_ms']), etapa=s['windows_boot']['stage'],
                instalador=setup, total=n, directos=directos, porcentaje=round(100*directos/n,6) if n else None,
                meta_90=bool(n and directos*10>=n*9), faltan=max(0,(9*n+9)//10-directos),
                ceros=r['of_them']['zero_regions'], induccion=g, memoria_reutilizada=h, sustitucion=q,
                convergencia=r.get('convergence',{}).get('steps',0),
                sufijo=r.get('convergence',{}).get('suffix_steps',0),
                bits_indiferentes=learned.get('extended',0),bloques_cortos=learned.get('short',0),
                ensayos_induccion=r.get('induction',{}).get('trials',0),terminal=memo, terminal_con_lectura=learned.get('reads',0), sin_recorrer=d['sin_recorrer_confirmados'],
                exclusion=excl, rangos=e.get('ranges',0), barridos=scan,
                columnas=r.get('column',{}).get('steps',0),
                identidad=r.get('column',{}).get('identity_steps',0),
                traducidos=l['translated'], agrupados=l['law'], interpretados=l['interpreted'],
                bloques_wim=co['wim_blocks'], bytes_wim=co['wim_bytes'], series=s['cpu_topology']['laplace_dispatch']['governor']['operators']['series']['steps'],
                bugcheck=s.get('windows_halt',{}).get('bugcheck_code')))
        hitos={'ejecucion':z.read('ensayo.sha').decode().strip() if 'ensayo.sha' in z.namelist() else None,
            'muestras':len(salida),'ultima':salida[-1],
            'uefi':next((v for v in salida if v['salida_uefi']>=0),None),
            'usuario':next((v for v in salida if v['etapa']=='windows_userspace'),None),
            'instalador':next((v for v in salida if v['instalador']),None)}
        i=hitos['instalador']
        if i:
            verificar(i['bloques_wim']>0 and int(i['bugcheck'],16)==0, 'Estado al mostrar Setup')
        return hitos, salida

def banco(f):
    tiempos={v:[] for v in (130,131,132)}
    filas=Path(f).read_text().splitlines()
    verificar(len(filas)==63,'Faltan ejecuciones')
    for i,lin in enumerate(filas):
        v=int(re.search(r' v=(\d+)',lin)[1])
        verificar(v==130+'ABC'.index(lin[0]) and lin.endswith('calls=216 takeovers=201 verified=3 mismatches=0 steps=44109824 PASS'),'Ensayo no equivalente')
        if i%21>=3:
            tiempos[v].append(int(re.search(r'elapsed_ms=(\d+)',lin)[1]))
    verificar(all(len(x)==18 for x in tiempos.values()),'Orden incompleto')
    return {v:{'mediana_ms':statistics.median(x),'muestras_ms':x} for v,x in tiempos.items()}

if __name__=='__main__':
    for f in sys.argv[1:]:
        info=medida(f)[0] if zipfile.is_zipfile(f) else banco(f)
        print(json.dumps(info,ensure_ascii=False,indent=2))
