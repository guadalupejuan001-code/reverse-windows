"""Veinte repeticiones por variante en orden ABBA, mismo procesador lógico."""
import json, statistics as st, csv, os, subprocess, sys, platform
from pathlib import Path
path=Path(__file__).resolve().parent
core=int(sys.argv[1]) if len(sys.argv)>1 else min(os.sched_getaffinity(0))
os.sched_setaffinity(0,{core})
tables={}
with open(path/'tiempos.csv','w') as out:
    print('motor,programa,cortes,pasos,mx,escalar,saltos,proyecciones,bloques,aciertos,ns,rip,eflags,'+','.join('r'+str(i) for i in range(16)),file=out)
    for variant in ['original','cubo','cubo','original']*10:
        data=subprocess.check_output([str(path/variant),variant],text=True)
        print(data,file=out,end='',flush=True)
        for row in csv.reader(data.splitlines()):
            name,test=row[:2]
            tables.setdefault(test,{}).setdefault(name,[]).append(list(map(int,row[2:])))
result={'procesador':core,'sistema':platform.machine(),'compilador':subprocess.check_output(['g++','-dumpfullversion'],text=True).strip(),'ensayos':{}}
for test,v in tables.items():
    assert all(len(rows)==20 for rows in v.values())
    assert len({tuple(row[9:]) for rows in v.values() for row in rows})==1
    summary=result['ensayos'][test]={}
    for name,rows in v.items():
        assert len({tuple(row[:8]) for row in rows})==1
        times=sorted(row[8]/1e6 for row in rows)
        summary[name]=dict(mediana_ms=st.median(times),p95_ms=times[18],min_ms=min(times),max_ms=max(times),cortes=rows[0][0],pasos=rows[0][1],recorridos_mx=rows[0][2],escalares=rows[0][3],salto=rows[0][4],proyeccion=rows[0][5],bloques=rows[0][6],aciertos=rows[0][7])
    summary['razon']=summary['original']['mediana_ms']/summary['cubo']['mediana_ms']
print(json.dumps(result,ensure_ascii=False,indent=2))
