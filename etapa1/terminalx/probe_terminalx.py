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
def nodes():
    # uiautomator a veces muere en el emulador lento (código 137): se reintenta, y si no
    # hay volcado esta vuelta no cuenta (no es un fallo de la app).
    for _ in range(3):
        try:
            adb('shell', 'uiautomator', 'dump', '/sdcard/probe.xml', timeout=90)
            return list(ET.fromstring(adb('exec-out', 'cat', '/sdcard/probe.xml')).iter('node'))
        except (subprocess.CalledProcessError, subprocess.TimeoutExpired, ET.ParseError) as e:
            print('uiautomator falló:', e, flush=True)
            time.sleep(3)
    return []
def texts():
    return [n.get('text', '') for n in nodes()]
def dismiss_anr():
    # The emulator is slow (arm64 translated to x86_64): a system "isn't responding"
    # dialog can cover the app. Press "Wait" and bring Terminal-X back to the front.
    found = False
    for n in nodes():
        # "Listo" cierra la ayuda que la app muestra la primera vez (tapa la barra de estado).
        # El tema de Android escribe los botones en mayúsculas ("LISTO", "WAIT").
        if n.get('text', '').strip().lower() in ('wait', 'esperar', 'listo'):
            b = re.findall(r'\d+', n.get('bounds', ''))
            if len(b) == 4:
                adb('shell', 'input', 'tap', (int(b[0]) + int(b[2])) // 2, (int(b[1]) + int(b[3])) // 2)
                found = True
    if found:
        time.sleep(2)
        adb('shell', 'am', 'start', '-n', app + '/com.reversewindows.android.TerminalActivity')
    return found
# 'Terminal-X ·' es el formato viejo de la barra; el título de la ayuda es solo 'Terminal-X'.
STATUS = ('Terminal-X ·', 'Preparando', 'Arrancando', 'Linux listo', 'Error', 'Detenida', 'Apagada')
def status():
    # La barra de arriba: "Arrancando · 0:42" y debajo "2.3 M/s · 98 M pasos".
    for t in texts():
        if t.startswith(STATUS) or 'M pasos' in t:
            return t.replace('\n', ' · ')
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
for _ in range(48):
    time.sleep(5)
    if dismiss_anr():
        print('dialogo de ANR cerrado', flush=True)
    s = status()
    log.append(s)
    print(s, flush=True)
    assert 'error' not in s.lower() and 'detenida' not in s.lower(), s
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
