"""Install the 132.15 APK in the emulator, run its visible Laplace and crypto
diagnostic, photograph the console, and fail on any native or Java crash."""
from pathlib import Path
import os
import re
import subprocess
import time
import xml.etree.ElementTree as ET

app = os.environ['APP_PACKAGE']
out = Path('resultado')
out.mkdir(exist_ok=True)


def adb(*args, text=True, timeout=60):
    return subprocess.check_output(['adb', *map(str, args)], text=text, timeout=timeout)


def nodes():
    adb('shell', 'uiautomator', 'dump', '/sdcard/probe.xml')
    return list(ET.fromstring(adb('exec-out', 'cat', '/sdcard/probe.xml')).iter('node'))


def rect(node):
    return list(map(int, re.findall(r'\d+', node.attrib['bounds'])))


def tap(items, names):
    for node in items:
        seen = (node.get('text', '') + ' ' + node.get('content-desc', '')).casefold()
        if any(name in seen for name in names):
            x, y, right, bottom = rect(node)
            if x < right and y < bottom:
                adb('shell', 'input', 'tap', (x + right) // 2, (y + bottom) // 2)
                return True
    return False


def shot(name):
    (out / name).write_bytes(adb('exec-out', 'screencap', '-p', text=False))
    print('captura', name, flush=True)


def crashes():
    log = adb('logcat', '-d', '-b', 'crash', '-b', 'main', timeout=90)
    (out / 'logcat.txt').write_text(log)
    bad = [line for line in log.splitlines()
           if 'FATAL EXCEPTION' in line or 'Fatal signal' in line or
           ('libreverse_windows_android' in line and ('#0' in line or 'backtrace' in line))]
    return bad


print('ABIs', adb('shell', 'getprop', 'ro.product.cpu.abilist').strip(), flush=True)
apk, = Path('apk').glob('*.apk')
adb('logcat', '-c')
print(adb('install', '-g', apk, timeout=300))
installed = adb('shell', 'dumpsys', 'package', app)
assert int(re.search(r'versionCode=(\d+)', installed)[1]) == int(os.environ['APP_VERSION_CODE'])
adb('shell', 'wm', 'density', '180')
adb('shell', 'am', 'start', '-W', '-n', app + '/com.reversewindows.android.MainActivity')
time.sleep(3)
shot('1-inicio.png')
for _ in range(10):
    view = nodes()
    if tap(view, ['ajustes', 'configurar arranque']):
        break
    if tap(view, ['ok', 'got it', 'entendido', 'permitir', 'allow']):
        continue
    time.sleep(1)
else:
    raise RuntimeError('Android settings control missing: ' + repr([n.get('text') for n in view]))
time.sleep(1)
shot('2-ajustes.png')
for _ in range(20):
    view = nodes()
    if tap(view, ['probar laplace y criptografía']):
        break
    _, _, w, h = rect(view[0])
    adb('shell', 'input', 'swipe', w * 3 // 4, h * 4 // 5, w * 3 // 4, h // 3, 450)
else:
    raise RuntimeError('Diagnostic control missing: ' + repr([n.get('text') for n in view]))
content = ''
for _ in range(120):
    view = nodes()
    content = '\n'.join(n.get('text', '') for n in view if n.get('text'))
    found = re.search(r'(\d+) de (\d+) correctas', content)
    if found:
        break
    time.sleep(1)
else:
    shot('x-sin-resultado.png')
    raise RuntimeError('Diagnostic results missing: ' + content)
print(content, flush=True)
(out / 'diagnostico.txt').write_text(content)
shot('3-diagnostico.png')
passed, total = int(found[1]), int(found[2])
assert total > 0 and passed == total, f'diagnostic {passed} of {total}'
laplace = [line.strip() for line in content.splitlines() if 'Laplace ·' in line or 'por ley' in line]
assert len(laplace) >= 3 and all(line.startswith('✓') for line in laplace), 'Laplace rows: ' + repr(laplace)
assert re.search(r'[1-9]\d* pasos por ley', content), 'no steps retired by law'
assert 'válidas aceptadas' in content, 'no signature verdict'
for _ in range(3):
    adb('shell', 'input', 'keyevent', 'KEYCODE_BACK')
    time.sleep(1)
adb('shell', 'am', 'start', '-W', '-n', app + '/com.reversewindows.android.MainActivity')
time.sleep(3)
shot('4-consola.png')
view = nodes()
for button in ('atajos', 'ratón'):
    assert tap(view, [button]), 'missing button ' + button
    time.sleep(1)
    shot('5-' + button + '.png')
    view = nodes()
bad = crashes()
assert not bad, 'crash: ' + '\n'.join(bad[:20])
summary = f'APK_132_PASS diagnostic={passed}/{total} laplace_rows={len(laplace)} crashes=0'
print(summary, flush=True)
(out / 'resumen.txt').write_text(summary + '\n')
