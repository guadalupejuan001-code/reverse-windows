"""After android_probe.py: photograph the renewed console and its Windows shortcuts."""
import os, re, subprocess, time
import xml.etree.ElementTree as ET
from pathlib import Path

def adb(*args, text=True):
    return subprocess.check_output(['adb', *map(str, args)], text=text, timeout=45)

def shot(name):
    Path('capturas').mkdir(exist_ok=True)
    Path('capturas', name).write_bytes(adb('exec-out', 'screencap', '-p', text=False))
    print('captura', name, flush=True)

def tap(desc):
    adb('shell', 'uiautomator', 'dump', '/sdcard/c.xml')
    for node in ET.fromstring(adb('exec-out', 'cat', '/sdcard/c.xml')).iter('node'):
        # Rail buttons read "icon\nWord"; their description can change with state.
        seen = (node.get('text', '') + ' ' + node.get('content-desc', '')).casefold()
        if node.get('class', '').endswith('Button') and desc.casefold() in seen:
            x, y, r, b = map(int, re.findall(r'\d+', node.attrib['bounds']))
            if x < r and y < b:
                adb('shell', 'input', 'tap', (x + r) // 2, (y + b) // 2)
                return True
    return False

shot('1-prueba.png')
for _ in range(3):
    adb('shell', 'input', 'keyevent', 'KEYCODE_BACK'); time.sleep(1)
app = os.environ['APP_PACKAGE']
adb('shell', 'am', 'start', '-W', '-n', app + '/com.reversewindows.android.MainActivity')
time.sleep(2)
shot('2-consola.png')
assert tap('Atajos'), 'falta el botón Atajos'
time.sleep(1)
shot('3-atajos.png')
assert tap('Ratón'), 'falta el botón Ratón'
time.sleep(1)
shot('4-raton.png')
