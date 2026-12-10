import os, statistics, subprocess, json, sys
old,new=sys.argv[1:]
os.sched_setaffinity(0,{min(os.sched_getaffinity(0))})
results={}
for budget in (6,117):
    rows=[]
    for k in range(11):
        pair={}
        for label,binary in ((('antes',old),('despues',new)) if k%2==0 else (('despues',new),('antes',old))):
            ns,*state=map(int,subprocess.check_output([binary,str(budget)],text=True).split());pair[label]={'ns':ns,'state':state}
        assert pair['antes']['state']==pair['despues']['state'];rows.append(pair)
    ratios=[p['despues']['ns']/p['antes']['ns'] for p in rows]
    results[str(budget)]={'host':'Linux ARM64 (GitHub Actions)','pares':rows,'mediana_cociente':statistics.median(ratios),'rango':[min(ratios),max(ratios)],'llamadas_por_muestra':100000}
print(json.dumps(results,indent=2))
