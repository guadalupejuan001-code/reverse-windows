from hashlib import sha256
from pathlib import Path
from copy import deepcopy
import json
import sys
import xml.etree.ElementTree as ET

source, oracles, output = map(Path, sys.argv[1:])
mates = {'tests.xml':'c20b06baa2f72990b54843afd04f6cbf4b4bbc5a1daa6faa82c12a0ef3b56f6b',
         'ronda.stdout':'73062360c56885be22bcb7764d6c1227c26152abac8c8582fdf87b82d80ae169',
         'lscpu.txt':'d893a2e1fe38c883e9c6304826742490a3e71cb4324cac80c4809870147219b4'}
for name,value in mates.items():
    assert sha256((source/name).read_bytes()).hexdigest()==value, name
doc = ET.parse(source/'tests.xml')
root = doc.getroot()
fuzz = "reverse_windows_x86_native_fuzz"
prior=[case for case in root.findall('testcase') if case.get('name')==fuzz]
assert len(prior)==1 and prior[0].get('status')=='notrun'
assert 'AuthenticAMD' in prior[0].findtext('system-out') and 'AuthenticAMD' in (source/'lscpu.txt').read_text()
records = sorted(oracles.rglob('intel.xml'))
if not records: raise RuntimeError("No GenuineIntel runner answered")
for path in records:
    cpu=(path.parent/'lscpu.txt').read_text()
    assert 'GenuineIntel' in cpu
    cases=ET.parse(path).findall('testcase')
    assert len(cases)==1 and cases[0].get('name')==fuzz
    assert cases[0].get('status')=='run' and cases[0].find('failure') is None and cases[0].find('skipped') is None
    log=cases[0].findtext('system-out')
    assert all(word in log for word in ('cases=200000','equal_executed=183452','equal_faults=5969','unadvertised=10579','mismatches=0','unimplemented=0','unadvertised_different=0','skipped_host_lacks_feature=0')), log
    print(path,log.strip())
replacement=ET.parse(records[0]).find('testcase')
i=list(root).index(prior[0])
root.remove(prior[0])
root.insert(i, deepcopy(replacement))
root.set('skipped',str(sum(c.get('status')=='notrun' or c.find('skipped') is not None for c in root.findall('testcase'))))
root.set('disabled',str(sum(c.get('status')=='notrun' for c in root.findall('testcase'))))
doc.write(output,encoding='UTF-8',xml_declaration=True)
print('Original AMD rows, one original Intel testcase. Exact Prime 311f0ce609ef45ff8d94db294a12da156e28fb33.')
