import sys,xml.etree.ElementTree as ET
from pathlib import Path
arch,xml=sys.argv[1:]
cases={c.get('name'):c for c in ET.parse(xml).getroot().findall('.//testcase')}
def passed(c):
    return c is not None and c.get('status','run') in ('run','pass','passed') and all(c.find(k) is None for k in ('failure','error','skipped'))
for label,filename,expected in [(arch.upper()+'_GATE',f'laplace-rsa/original-{arch}-gate.txt',69 if arch=='arm64' else 39),('LAPLACE12_GATE',f'laplace-v12/{arch if arch=="arm64" else "x86"}-gate.txt',70 if arch=='arm64' else 40)]:
    gate=[line for line in Path(filename).read_text().splitlines() if line.strip() and not line.startswith('#')]
    assert len(gate)==len(set(gate))==expected,(filename,len(gate))
    failed=[k for k in gate if not passed(cases.get(k))]
    print(label,len(gate)-len(failed),'of',len(gate),flush=True)
    if failed:raise SystemExit(str(failed))
assert passed(cases.get('reverse_windows_laplace_wide_arithmetic'))
print('LAPLACE_WIDE_ARITHMETIC_PASS')
