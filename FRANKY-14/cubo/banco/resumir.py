#!/usr/bin/env python3
"""Uso: python3 resumir.py ../pruebas o python3 resumir.py ."""
import re, sys, statistics, json
from pathlib import Path

def load(p):
    text = (p/'medicion').read_text()
    serie = (p/'serie').read_text()
    assert 'TX_MEDIA /dev/sda2 exfat' in serie and 'TX_INIT kernel=6.8.0-155-generic' in serie
    assert 'TX_ERROR' not in serie and 'Kernel panic' not in serie
    marker=re.search(r'encontrado "TX_MEDIA /dev/sda2 exfat" en (\d+) pasos, ([\d.]+) s',text)
    assert marker and 'LINUX_PROBE_FOUND' in text
    d=json.loads((p/'guest/diagnostic.json').read_text())
    assert d['laplace']['mode']=='act'
    s=d['laplace']['steps']
    c=d['laplace']['cycles']
    w=d['hal_observed']['work_clock']
    assert w['turn_steps']==512 and w['steps_per_second']==128000000
    assert s['phase']==int(marker[1])
    assert s['phase']==sum(s.get(k,0) for k in ('interpreted','law','translated','cycle_closed_form','projected_closed_form','reuse','codec_fresh'))
    assert s.get('closed_form_total',0)==s['cycle_closed_form']+s.get('projected_closed_form',0)
    assert s.get('projected_closed_form',0)==sum(c.get(k,0) for k in ('countdown_steps','descriptor_steps','fill_steps'))
    assert c.get('descriptor_steps',0)%27 == 0
    return dict(corrida=p.name,segundos=float(marker[2]),pasos=s['phase'],
        forma_cerrada=s.get('closed_form_total',0), estado_identico=s['cycle_closed_form'],
        proyecciones=c.get('projections',0),descriptores=c.get('descriptor_steps',0),relleno=c.get('fill_steps',0),
        contador=c.get('countdown_steps',0),agrupados=s['law'],interpretados=s['interpreted'],
        reloj_activo_s=w['active_clock_elapsed_ns']/1e9,credito_concedido_s=w['granted_ns']/1e9)

def analyze(root):
    a=[load(p) for p in sorted(root.glob('base[0-9]*')) if p.is_dir()]
    b=[load(p) for p in sorted(root.glob('cubo[0-9]*')) if p.is_dir()]
    assert len(a)==len(b)>0
    assert all(x['corrida'][4:]==y['corrida'][4:] for x,y in zip(a,b))
    mean=lambda runs:statistics.mean(r['segundos'] for r in runs)
    return dict(original=a,cubo=b,original_media_s=mean(a),cubo_media_s=mean(b),
        ahorro_s=mean(a)-mean(b),reduccion_porcentaje=100*(1-mean(b)/mean(a)),
        factor=mean(a)/mean(b), pares=[100*(1-y['segundos']/x['segundos']) for x,y in zip(a,b)])
if __name__=='__main__':
    print(json.dumps(analyze(Path(sys.argv[1])),indent=2,ensure_ascii=False))
