"""Check the paired runs and print medians. No external dependencies."""
import csv
import statistics as st
import sys
from pathlib import Path

rows=[]
assert len(sys.argv)>1
for file in sys.argv[1:]:
  with Path(file).open() as f:
    part=[{k: float(v) if k=='native_formula_mean_ns' else int(v) for k,v in r.items()}
          for r in csv.DictReader(f)]
  assert len(part)==60 and {r['grant'] for r in part}=={64,8190,8192,49152}
  for g in {64,8190,8192,49152}:
    assert sorted(r['pair'] for r in part if r['grant']==g)==list(range(1,16))
  rows.extend(part)
output=csv.writer(sys.stdout,lineterminator='\n')
output.writerow('grant,pairs,steps,q3_ns,salto_ns,native_loop_ns,native_formula_mean_ns,salto_steps,salto_percent,batches,degree,paired_q3_over_salto,paired_native_over_salto,wins_vs_q3,wins_vs_native'.split(','))
for g in sorted({r['grant'] for r in rows}):
    s=[r for r in rows if r['grant']==g]
    assert len(s)==15*(len(sys.argv)-1)
    for r in s:
        assert r['rounds']==1048576 and r['steps']==6*r['rounds']+1
        assert r['salto_steps']+r['salto_carry_steps']<=r['steps']
        assert r['q3_carry_steps'] and r['salto_steps']>0
        assert r['degree']==2
        assert all(r[k]>0 for k in ('native_loop_ns','native_formula_mean_ns','q3_ns','salto_ns'))
    med=lambda key: st.median(row[key] for row in s)
    relative=lambda key: round(st.median(row[key]/row['salto_ns'] for row in s),6)
    wins=lambda key: sum(row[key]>row['salto_ns'] for row in s)
    output.writerow([g,len(s),med('steps'),med('q3_ns'),med('salto_ns'),med('native_loop_ns'),
                     round(med('native_formula_mean_ns'),4),med('salto_steps'),
                     round(100*med('salto_steps')/med('steps'),6),med('batches'),med('degree'),
                     relative('q3_ns'),relative('native_loop_ns'),wins('q3_ns'),wins('native_loop_ns')])
