"""Check the entire x86 lane, preserving the original XML and Intel oracle case."""
from copy import deepcopy
from pathlib import Path
import sys
import xml.etree.ElementTree as ET

base, extras, output = map(Path, sys.argv[1:])
suite = ET.parse(base/'tests.xml')
fuzz = "reverse_windows_x86_native_fuzz"
required = ('cases=200000', 'equal_executed=183452', 'equal_faults=5969', 'unadvertised=10579',
            'mismatches=0', 'unimplemented=0', 'unadvertised_different=0', 'skipped_host_lacks_feature=0')
def check_case(test, host):
    assert 'GenuineIntel' in (host/'lscpu.txt').read_text(), host
    assert test.get('status') == 'run' and test.find('failure') is None and test.find('skipped') is None
    summary = test.findtext('system-out')
    assert all(token in summary for token in required), summary

original = next(test for test in suite.findall('testcase') if test.get('name') == fuzz)
if original.get('status') == 'run':
    check_case(original,base)
    print('Single Intel host ran all x86 controls.')
else:
    assert 'AuthenticAMD' in (base/'lscpu.txt').read_text() and 'AuthenticAMD' in original.findtext('system-out') and original.get('status') == 'notrun'
    files = sorted(extras.rglob('intel.xml'))
    assert files, 'No genuine Intel test result is available'
    for path in files:
        tests = ET.parse(path).findall('testcase')
        assert len(tests) == 1 and tests[0].get('name') == fuzz
        check_case(tests[0],path.parent)
    root = suite.getroot()
    pos = list(root).index(original)
    root.remove(original)
    root.insert(pos, deepcopy(ET.parse(files[0]).find('testcase')))
    root.set('skipped',str(sum(t.get('status') == 'notrun' or t.find('skipped') is not None for t in root.findall('testcase'))))
    root.set('disabled',str(sum(t.get('status') == 'notrun' for t in root.findall('testcase'))))
    print('Combined original AMD suite and genuine Intel oracle case:', files[0])
suite.write(output, encoding='UTF-8',xml_declaration=True)
