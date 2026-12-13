"""Check guest-observed completion for every trial, then report raw host timings."""
from pathlib import Path
from statistics import median
import re,json,sys
import verify

root=Path(sys.argv[1])
N=int(sys.argv[2])
rows={mode:[] for mode in ('base','threads','adaptive')}
for line in (root/'tiempo.log').read_text().splitlines():
    m=re.fullmatch(r'(base|threads|adaptive)(\d+) limit=(\d+) us=(\d+) steps=(\d+) serial=PC_SMP_START PC_SMP_OK',line)
    assert m,line
    mode,number,limit,us,steps=m.groups()
    assert int(number)==len(rows[mode])
    run=json.loads((root/(mode+number+'.json')).read_text())
    verify.smp(run,mode!='base')
    t=run['cpu_topology']
    assert int(limit)==t['host_workers_capacity']
    if mode!='adaptive': assert not t['bus_backoff_rounds']
    rows[mode].append({'us':int(us),'steps':int(steps),**{k:t[k] for k in (
        'started','host_workers_capacity','host_workers_peak_dispatch','multi_worker_dispatches',
        'multi_worker_guest_steps','worker_private_steps','parallel_register_steps','parallel_ram_steps',
        'phase_ether_arm64_steps','bus_backoff_rounds','pause_yields','sampled_bus_wait_ns')}})
assert all(len(vals)==N for vals in rows.values())
medians={k:median(r['us'] for r in vals) for k,vals in rows.items()}
print('HOST_COMPARE_PASS',medians)
(root/'medidas.json').write_text(json.dumps(dict(median_us=medians,measurements=rows),indent=2)+'\n')
