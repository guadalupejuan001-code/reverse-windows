"""Retain every executable and labelled per-test count of the held stage 1 candidate."""
import json, runpy, sys
from pathlib import Path
floor = runpy.run_path('etapa1/candidate-tests/check-floor.py')
base = json.loads(Path(__file__).with_name('held-floor.json').read_text())
lane, xml, *args = sys.argv[1:]
suite = floor['read_suite'](Path(xml).read_bytes())
n = floor['verify'](base[lane],suite)
print('HELD_STAGE1_FLOOR_PASS',lane,'tests='+str(len(base[lane])),'counter_fields='+str(n))
if args:
    r = floor['read_round'](Path(args[0]).read_text())
    print('HELD_STAGE1_ROUND_PASS',len(r),'executables',floor['verify'](base['ronda'], r),'counter fields')
