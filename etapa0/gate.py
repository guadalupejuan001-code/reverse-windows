import sys
from pathlib import Path
from xml.etree import ElementTree
arch, filename = sys.argv[1:]
cases = {c.get('name'): c for c in ElementTree.parse(filename).getroot().findall('.//testcase')}
for label,path,expected in [(arch.upper()+'_GATE',f'laplace-rsa/original-{arch}-gate.txt',69 if arch=='arm64' else 39),('LAPLACE12_GATE',f'laplace-v12/{arch}-gate.txt',70 if arch=='arm64' else 40)]:
    entries = [s.strip() for s in Path(path).read_text().splitlines() if s.strip() and not s.lstrip().startswith('#')]
    assert len({s.lstrip('?') for s in entries})==len(entries)==expected
    passed=[];skipped=[];failed=[]
    for entry in entries:
        name=entry.lstrip('?');case=cases.get(name)
        if case is None or case.find('failure') is not None or case.find('error') is not None: failed.append(name)
        elif case.find('skipped') is not None or case.get('status') in ('notrun','disabled'):
            if entry.startswith('?'): skipped.append(name)
            else: failed.append(name)
        elif case.get('status') in ('run','pass','passed'): passed.append(name)
        else: failed.append(name)
    print(label,len(passed),'of',len(entries),flush=True)
    if skipped: print('OPTIONAL_SKIPPED',*skipped)
    if failed: raise SystemExit('FAILED '+str(failed))
for name in ('reverse_windows_laplace_wide_arithmetic','reverse_windows_laplace_family_diagnostic','reverse_windows_diagnostic_session_snapshot'):
    c=cases[name];assert c.get('status') in ('run','passed') and all(c.find(k) is None for k in ('failure','error','skipped')),name
