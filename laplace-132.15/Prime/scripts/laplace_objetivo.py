"""Evaluate an existing Windows installer run. The numerator is the historical
132.10 metric. New subsets never get added a second time. No network or VM.
Exit 0 = target met, 1 = valid run below target, 2 = incomplete or inconsistent.
"""
import argparse
import csv
import json
import sys
from pathlib import Path

def require(v, why):
    if not v:
        raise ValueError(why)

def count(x):
    require(type(x) is int and x>=0,'contador inválido')
    return x

def measures(st, n):
    q=st['mundo_x_state']['resolution']
    l=st['laplace']
    steps=l['steps']
    total=count(q['governed_steps'])
    require(total==count(steps['phase'])==n and n>0,'denominador')
    require(total==sum(count(steps[k]) for k in
        ('law','cycle_closed_form','reuse','codec_fresh','translated','interpreted')),'doble conteo de rutas')
    split=q['desglose_resolucion']
    require(sum(map(count,split.values()))==q['resolved_by_law_steps']==sum(map(count,q['of_them'].values())),'desglose')
    direct=count(split['sin_recorrer_confirmados'])
    sub=q['substitution']
    require(count(q['terminal']['steps'])+count(sub['steps'])<=steps['translated'],'bloques')
    direct+=q['terminal']['steps']+sub['steps']+count(q['exclusion']['steps'])
    zeros=count(q['of_them']['zero_regions'])
    require(zeros<=direct<=total,'directos')
    if 'direct_132_10' in q:
        live=q['direct_132_10']
        target=(total*9+9)//10
        require(live==dict(steps=direct,target_steps=target,remaining=max(0,target-direct),
                           within_total=True,coverage_met=direct>=target),'métrica directa de la VM')
    indu=q['induction']
    if 'bit_steps' in indu:
        require(count(indu['bit_steps'])<=count(indu['steps'])<=count(q['of_them']['composed_laws']),'inducción')
        require(count(sub['boolean_read_steps'])<=count(sub['boolean_steps'])<=sub['steps'],'álgebra booleana')
        fam=indu['new_direct_subsets_by_family']
        require(all(f'CPU-{i:02d}' in fam for i in range(1,15)),'faltan familias')
        for k,t in [('boolean',sub['boolean_steps']),('bit_induction',indu['bit_steps'])]:
            require(sum(count(v[k]) for v in fam.values())==t,'atribución por familia')
        require(count(indu['bit_fast_answers'])<=count(indu['bit_fast_trials']),'inducción de bits')
        require(sum(map(count,indu['polynomial_rejections_without_bit_proof'].values()))+
                count(indu['answers'])==count(indu['trials']),'intentos de inducción')
    require(l['mode']=='act' and st['cpu_topology']['logical_processors']==16,'configuración')
    codec=st['cpu_topology']['laplace_codec']
    require(codec['mismatches']==codec['wim_invalidated']==0,'integridad WIM')
    require(not int(str(st.get('windows_halt',{}).get('bugcheck_code') or '0'),16),'bugcheck')
    e=st['ether_next']
    require(e['smp_over_budget_steps']==e['smp_over_budget_dispatches']==0,'exceso de turno')
    return total,direct,zeros

def evaluate(root,baseline):
    def text(p):return (root/p).read_text(encoding='utf-8').strip()
    require(baseline>0,'referencia')
    require(text('fin')=='screen_observed' and text('retorno')=='0','ejecución incompleta')
    require(text('iso.sha256').split()[0]=='bf02c401644a4a9249ee206faa9fd1691f4ec18bb37a9ea4ffe5c010dc147492'
            and int(text('bytes.txt'))==5827438592,'ISO')
    user=None;previous=(0,0,0)
    with (root/'tiempos.csv').open(encoding='utf-8-sig') as f:
        for row in csv.DictReader(f):
            tag=row['id']
            require(tag.startswith('c') and tag[1:].isdigit(),'identificador')
            ms=int(row['ms']);st=json.loads(text(tag+'/estado.json'))
            n,d,z=measures(st,int(row['steps']))
            require(ms>previous[0] and n>=previous[1] and d>=previous[2],'serie decreciente')
            previous=(ms,n,d)
            if st['windows_boot']['stage']!='windows_userspace':continue
            if user is None:user=previous
            if not (root/tag/'ocr.txt').is_file():continue
            words=text(tag+'/ocr.txt').casefold()
            if not any(all(x in words for x in group) for group in [
                ('teclado','idioma','formato'),('idioma','teclado','siguiente'),('instalar ahora','reparar')]):continue
            target=(9*n+9)//10
            # Comparing the total or the userspace-only interval is explicit.
            # No inference about an unseen screen between OCR samples.
            left=n-user[1];late=d-user[2]
            require(0<=late<=left,'intervalo final')
            return dict(corte=tag,selector_ms=ms,referencia_ms=baseline,diferencia_ms=ms-baseline,
                usuario_ms=user[0],total=n,directos=d,sin_resolver=n-d,
                porcentaje=100*d/n,objetivo=target,faltan=max(0,target-d),
                ceros=z,porcentaje_ceros_entre_directos=100*z/d if d else None,
                porcentaje_inicial=100*user[2]/user[1],porcentaje_final=100*late/left if left else None,
                induccion=st['mundo_x_state']['resolution']['induction'],
                ciclos=st['laplace']['cycles'],cumple_cobertura=d>=target,supera_control=ms<baseline,
                cumple=d>=target and ms<baseline)
    raise ValueError('sin selector de instalación legible')

if __name__=='__main__':
    p=argparse.ArgumentParser()
    p.add_argument('registro',type=Path)
    p.add_argument('--control-ms',type=int,default=4770003)
    args=p.parse_args()
    try:
        report=evaluate(args.registro,args.control_ms)
        print(json.dumps(report,ensure_ascii=False,indent=2))
        sys.exit(0 if report['cumple'] else 1)
    except (ValueError,KeyError,OSError,TypeError,IndexError) as ex:
        print('Registro inválido',ex,file=sys.stderr)
        sys.exit(2)
