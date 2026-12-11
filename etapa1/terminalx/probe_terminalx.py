"""Abre Terminal-X en el emulador y exige que la máquina de Linux se abra y
avance: la línea de estado debe mostrar pasos que crecen y ningún error.
El emulador x86_64 corre la APK arm64 traducida, así que Linux no alcanza a
terminar de arrancar aquí; el arranque completo se prueba en el anfitrión."""
from pathlib import Path
import os, re, subprocess, time
import xml.etree.ElementTree as ET

app = os.environ['APP_PACKAGE']
def adb(*args, timeout=60):
    return subprocess.check_output(['adb', *map(str, args)], text=True, timeout=timeout).strip()
def texts():
    adb('shell', 'uiautomator', 'dump', '/sdcard/probe.xml')
    return [n.get('text', '') for n in ET.fromstring(adb('exec-out', 'cat', '/sdcard/probe.xml')).iter('node')]
def status():
    for t in texts():
        if t.startswith('Terminal-X'):
            return t
    return ''
def steps(s):
    m = re.search(r'([\d,.]+) M pasos', s)
    return int(re.sub(r'\D', '', m.group(1))) if m else -1

print('ABIs', adb('shell', 'getprop', 'ro.product.cpu.abilist'), flush=True)
apk, = Path('apk').glob('*.apk')
print(adb('install', '-g', apk, timeout=180))
adb('logcat', '-c')
adb('shell', 'am', 'start', '-W', '-n', app + '/com.reversewindows.android.TerminalActivity')
log = []
first = last = -1
for _ in range(36):
    time.sleep(5)
    s = status()
    log.append(s)
    print(s, flush=True)
    assert 'error' not in s and 'detenida' not in s, s
    n = steps(s)
    if n >= 0:
        first = n if first < 0 else first
        last = n
    if first >= 0 and last > first + 5:
        break
adb('shell', 'screencap', '-p', '/sdcard/terminalx.png')
subprocess.run(['adb', 'pull', '/sdcard/terminalx.png', 'terminalx-emulador.png'], check=False)
crash = subprocess.run(['adb', 'logcat', '-d', '-b', 'crash'], text=True, capture_output=True).stdout
# Diagnóstico en el propio registro: textos en pantalla, actividad al frente,
# avisos de la app y la captura en base64 (los artefactos piden permisos).
print('TEXTOS', [t for t in texts() if t][:20], flush=True)
print(subprocess.run(['adb', 'shell', 'dumpsys', 'activity', 'activities'], text=True,
                     capture_output=True).stdout.count('TerminalActivity'), 'TerminalActivity en dumpsys', flush=True)
for line in subprocess.run(['adb', 'shell', 'dumpsys', 'activity', 'activities'], text=True,
                           capture_output=True).stdout.splitlines():
    if 'mResumedActivity' in line or 'topResumedActivity' in line:
        print(line.strip(), flush=True)
logcat = subprocess.run(['adb', 'logcat', '-d'], text=True, capture_output=True).stdout
for line in logcat.splitlines():
    if 'TerminalX' in line or 'AndroidRuntime' in line or ('terminalx' in line and 'ActivityManager' in line):
        print('LOG', line[:300], flush=True)
import base64
if Path('terminalx-emulador.png').exists():
    print('CAPTURA_B64', base64.b64encode(Path('terminalx-emulador.png').read_bytes()).decode(), flush=True)
log.append(crash)
Path('terminalx-emulador.txt').write_text('\n'.join(log))
assert adb('shell', 'pidof', app), 'el proceso de Terminal-X murio'
assert 'FATAL' not in crash, crash
assert first >= 0 and last > first, 'la maquina no avanza: %d -> %d' % (first, last)
print('TERMINALX_EMULADOR_PASS pasos %d M -> %d M' % (first, last))
