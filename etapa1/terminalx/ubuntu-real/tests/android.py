"""Abre la lectura real de la APK y extrae su JSON del emulador limpio de CI."""
import json
from pathlib import Path
import re
import subprocess
import time
import xml.etree.ElementTree as xml


def adb(*args):
    return subprocess.check_output(['adb', *map(str, args)], text=True, timeout=90).strip()


def tap(label):
    for _ in range(6):
        try:
            adb('shell', 'uiautomator', 'dump', '/sdcard/tx-ubuntu.xml')
            ui = xml.fromstring(adb('exec-out', 'cat', '/sdcard/tx-ubuntu.xml'))
            for node in ui.iter('node'):
                if node.get('text', '').strip().casefold() != label.casefold():
                    continue
                x, y, u, v = map(int, re.findall(r'\d+', node.get('bounds')))
                adb('shell', 'input', 'tap', (x + u) // 2, (y + v) // 2)
                time.sleep(2)
                return
        except (subprocess.CalledProcessError, subprocess.TimeoutExpired, xml.ParseError):
            pass
        time.sleep(2)
    raise RuntimeError('No se encontró ' + label)


tap('⋮')
tap('Máquina y Laplace')
tap('Guardar JSON')
for attempt in range(30):
    paths = adb('shell', 'find /sdcard/Download -name "Terminal-X-Ubuntu-*.json"').splitlines()
    if paths:
        adb('pull', paths[-1], 'terminalx-emulador.json')
        break
    time.sleep(1)
d = json.loads(Path('terminalx-emulador.json').read_text())
r, c, lp = d['ram_profile'], d['cpu_topology'], d['laplace']
assert r['memory_backend'] == 'qram-seeded' and r['field_seeded'] and r['field_writes']
assert r['usable_bytes'] == 64 << 30
assert r['ram_bus_width_bits'] == 512 and r['spill_mode'] == 'disabled'
assert (c['cores'], c['threads_per_core'], c['logical_processors']) == (8, 2, 16)
assert lp['mode'] == 'act' and lp['steps']['phase'] > 0
assert d['disk']['logical_bytes'] == 2_000_000_000_000
assert c['mmio_end_exclusive']==1<<32 and c['mmio_start']==0xe0000000
assert d['guest_gpu']['laplace_frame_enabled']
assert d['hal_observed']['work_clock']['configured_steps_per_second'] == 128000000
assert d['qssd_nvme']['attached'] and 'laplace_stream' in d
print('TERMINALX_ANDROID_PROFILE_PASS', r['usable_bytes'], c['logical_processors'],
      lp['mode'], lp['steps']['phase'])
