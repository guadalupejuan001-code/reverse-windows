"""Abre el Laboratorio en el emulador, corre los seis programas a x0.1 y exige
que los tres modos coincidan con el oráculo en todos."""
from pathlib import Path
import os, re, subprocess, time
import xml.etree.ElementTree as ET

app = os.environ['APP_PACKAGE']
def adb(*args, timeout=60):
    return subprocess.check_output(['adb', *map(str, args)], text=True, timeout=timeout).strip()
def nodes():
    adb('shell', 'uiautomator', 'dump', '/sdcard/probe.xml')
    return list(ET.fromstring(adb('exec-out', 'cat', '/sdcard/probe.xml')).iter('node'))
def rect(node):
    return list(map(int, re.findall(r'\d+', node.attrib['bounds'])))
def tap(text):
    for _ in range(10):
        for node in nodes():
            if node.get('text', '') == text:
                x, y, r, b = rect(node)
                adb('shell', 'input', 'tap', (x + r) // 2, (y + b) // 2)
                return
        time.sleep(1)
    raise RuntimeError('no aparece el boton ' + text)
def terminal():
    texts = [n.get('text', '') for n in nodes()]
    return max(texts, key=len) if texts else ''

print('ABIs', adb('shell', 'getprop', 'ro.product.cpu.abilist'), flush=True)
apk, = Path('apk').glob('*.apk')
print(adb('install', '-g', apk, timeout=180))
adb('shell', 'am', 'start', '-W', '-n', app + '/com.reversewindows.android.LabActivity')
time.sleep(3)
assert 'Laboratorio Mundo X' in ' '.join(n.get('text', '') for n in nodes()), 'no abrio el laboratorio'
tap('Tamano x1'); time.sleep(1); tap('Tamano x10'); time.sleep(1)  # x1 -> x10 -> x0.1
assert any(n.get('text', '') == 'Tamano x0.1' for n in nodes())
tap('Correr todos')
content = ''
for _ in range(240):
    time.sleep(5)
    content = terminal()
    if '$ listo' in content:
        break
Path('laboratorio-emulador.txt').write_text(content)
print(content)
assert '$ listo' in content, 'no termino en 20 minutos'
assert content.count('MISMO resultado') == 6, 'no coinciden los seis programas'
for bad in ('ERROR', 'MAL', 'NO TERMINO', 'DIFIEREN'):
    assert bad not in content, bad
print('LABORATORIO_EMULADOR_PASS')
