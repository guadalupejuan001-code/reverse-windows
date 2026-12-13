"""Validate the root pointers and extract tables from the live physical snapshot."""
import json
import re
import sys
from pathlib import Path

folder = Path(sys.argv[1])
out = Path(sys.argv[2])
out.mkdir(exist_ok=True, parents=True)
memory = (folder/'acpi.bin').read_bytes()
log = (folder/'serie.log').read_text()
base = int(re.search(r'^ACPI_BASE (\d+)$', log, re.M)[1])
assert 'PC_POWER_READY PC_POWER_OK' in log
assert json.loads((folder/'acpi-power.json').read_text())['uefi_boot']['exited_boot_services']

def number(data, pos, width=4):
    assert pos >= 0 and pos+width <= len(data)
    return int.from_bytes(data[pos:pos+width], 'little')

def check(block):
    assert sum(block) % 256 == 0

def table(addr, signature=None):
    offset = addr-base
    assert 0 <= offset <= len(memory)-8
    length = number(memory, offset+4)
    assert 36 <= length <= len(memory)-offset
    data = memory[offset:offset+length]
    name = data[:4].decode('ascii')
    assert re.fullmatch('[A-Z0-9_]{4}',name)
    assert signature in (None, name)
    if name != 'FACS':
        check(data)
    (out/(name+'.aml')).write_bytes(data)
    print(name, hex(addr), len(data))
    return data

root = memory[:36]
assert root[:8] == b'RSD PTR ' and number(root,20) == 36
check(root[:20])
check(root)
(out/'RSDP.bin').write_bytes(root)
rsdt = table(number(root,16),'RSDT')
xsdt = table(number(root,24,8),'XSDT')
pointers = [number(xsdt,i,8) for i in range(36,len(xsdt),8)]
assert pointers == [number(rsdt,i) for i in range(36,len(rsdt),4)]
tables = [table(a) for a in pointers]
by_name = {t[:4]:t for t in tables}
assert {b'FACP',b'APIC',b'HPET',b'MCFG'} <= by_name.keys()
f = by_name[b'FACP']
assert number(f,36) == number(f,132,8) and number(f,40) == number(f,140,8)
table(number(f,36),'FACS')
dsdt = table(number(f,40),'DSDT')
assert number(f,112) & 0x410 == 0x400 and number(f,46,2) == 9
assert number(f,116)==0x01000801 and number(f,120,8)==0x92 and f[128]==3
assert all(token in dsdt for token in (b'_S5_',b'CP0F',b'PIC0',b'RTC0',b'TIMR',b'KBD0',b'COM1',b'MOU0'))
assert not any(i < j+len(t) and j < i+len(u) for i,u in zip(pointers,tables) for j,t in zip(pointers,tables) if i!=j)
assert len(set(pointers))==len(pointers)
print('ACPI_LIVE_PASS roots=2 entries='+str(len(pointers))+' reset=1 sci=9')
