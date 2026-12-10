"""Exercise the released APK through its visible Android diagnostic."""
from pathlib import Path
import os
import re
import subprocess
import time
import xml.etree.ElementTree as ET

app = os.environ['APP_PACKAGE']
def adb(*args):
    return subprocess.check_output(['adb', *map(str, args)], text=True, timeout=45).strip()

def nodes():
    adb('shell','uiautomator','dump','/sdcard/probe.xml')
    return list(ET.fromstring(adb('exec-out','cat','/sdcard/probe.xml')).iter('node'))

def rect(node):
    return list(map(int, re.findall(r'\d+', node.attrib['bounds'])))
def tap_named(items, names):
    for node in items:
        if node.get('text', '').casefold() in names or node.get('content-desc','').casefold() in names:
            x, y, right, bottom = rect(node)
            if x < right and y < bottom:
                adb('shell','input','tap',(x+right)//2,(y+bottom)//2)
                return True
    return False

print('ABIs', adb('shell','getprop','ro.product.cpu.abilist'), flush=True)
apk, = Path('apk').glob('*.apk')
print(adb('install','-g',apk))
installed = adb('shell','dumpsys','package',app)
assert int(re.search(r'versionCode=(\d+)', installed)[1]) == int(os.environ['APP_VERSION_CODE'])
adb('shell','wm','density','180')
adb('shell','am','start','-W','-n',app+'/com.reversewindows.android.MainActivity')
time.sleep(2)
for _ in range(8):
    view = nodes()
    if tap_named(view, ['ajustes','configurar arranque']): break
    if tap_named(view, ['ok','got it','entendido','permitir','allow','controles']): continue
    time.sleep(1)
else: raise RuntimeError('Android settings control missing: '+repr([n.get('text') for n in view]))
for _ in range(16):
    view = nodes()
    if tap_named(view, ['probar laplace y criptografía']): break
    _, _, w, h = rect(view[0])
    adb('shell','input','swipe',w*3//4,h*4//5,w*3//4,h//3,450)
else: raise RuntimeError('Diagnostic control missing: '+repr([n.get('text') for n in view]))
for _ in range(75):
    view = nodes()
    content = '\n'.join(n.get('text','') for n in view if n.get('text'))
    if 'de 11 correctas' in content:
        print(content)
        Path('android-result.txt').write_text(content)
        assert '11 de 11 correctas' in content and '2 válidas aceptadas, 6 alteradas rechazadas' in content
        assert re.search(r'[1-9]\d* filas de Laplace',content)
        break
    time.sleep(1)
else: raise RuntimeError('Diagnostic results missing: '+content)
