#!/usr/bin/python3
"""franky-puente · une a FRANKY (dentro de Reverse Linux) con la app «franky» del teléfono.

La app escucha en el teléfono (127.0.0.1:5152), que dentro de Linux es 10.0.2.2:5152 por el NAT de la máquina.
Este puente corre como el usuario franky y hace tres cosas, en bucle:
  1. Pide trabajo a la app:     GET  /franky/siguiente   (espera hasta ~20 s; 204 = nada)
  2. Se lo da a FRANKY 53:       bash ~/REVERSE/iniciar --chat  (un solo FRANKY, siempre abierto)
  3. Devuelve lo que dijo:      POST /franky/respuesta
Y avisa en qué anda:            POST /franky/estado  (despierto, pensando, estudiando, trabajando, esperando)

Tipos de trabajo: mensaje (un turno de chat), estudiar (un PDF o texto: se baja a mesa/despensa y se le pide
/estudiar con el contexto que dio X), orden (una orden de FRANKY tal cual: /repasar, /lecciones, /exportar-modelo…).
"""
import json, os, re, select, signal, subprocess, sys, time, urllib.parse, urllib.request
from pathlib import Path

APP = os.environ.get('FRANKY_APP', 'http://10.0.2.2:5152')
CASA = Path.home()
REVERSE = CASA / 'REVERSE'
DESPENSA = REVERSE / 'mesa' / 'despensa'
VERSION = '1'


def pedir(ruta, datos=None, espera=30):
    cuerpo = None if datos is None else json.dumps(datos, ensure_ascii=False).encode()
    req = urllib.request.Request(APP + ruta, data=cuerpo, method='POST' if cuerpo is not None else 'GET',
                                 headers={'Content-Type': 'application/json'} if cuerpo is not None else {})
    with urllib.request.urlopen(req, timeout=espera) as r:
        return r.status, r.read()


def estado(nombre, detalle=''):
    try: pedir('/franky/estado', {'estado': nombre, 'detalle': detalle, 'puente': VERSION})
    except OSError: pass


class Franky:
    """Un FRANKY 53 en modo chat, con su entrada y salida por tuberías."""
    def __init__(self):
        self.p = None
        self.chat = None

    def vivo(self):
        return self.p is not None and self.p.poll() is None

    def abrir(self):
        env = dict(os.environ, LANG='es_MX.UTF-8', TERM='dumb', NO_COLOR='1')
        self.p = subprocess.Popen(['bash', str(REVERSE / 'iniciar'), '--chat'], stdin=subprocess.PIPE,
                                  stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env, cwd=str(CASA))
        os.set_blocking(self.p.stdout.fileno(), False)
        return self.leer(primera=20.0)   # el saludo de FRANKY

    def leer(self, primera=90.0, calma=0.8):
        """Lo que FRANKY escribe: espera la primera salida y luego hasta que se calle `calma` segundos."""
        partes, fin, hubo = [], time.time() + primera, False
        while True:
            espera = (fin - time.time()) if not hubo else calma
            if espera <= 0: break
            r, _, _ = select.select([self.p.stdout], [], [], espera)
            if not r:
                if hubo: break
                continue
            trozo = self.p.stdout.read(65536)
            if not trozo:   # FRANKY se cerró
                break
            partes.append(trozo)
            hubo = True
        return b''.join(partes).decode('utf-8', 'replace').strip()

    def decir(self, linea, chat=None):
        if not self.vivo():
            self.abrir()
            self.chat = None
        # Cada chat de la app es un hilo: al cambiar de chat, FRANKY empieza un hilo nuevo (/nuevo).
        if chat is not None and chat != self.chat:
            if self.chat is not None:
                self.p.stdin.write(b'/nuevo\n'); self.p.stdin.flush(); self.leer(primera=10.0)
            self.chat = chat
        self.p.stdin.write(linea.replace('\n', ' ').strip().encode() + b'\n')
        self.p.stdin.flush()
        return self.leer() or 'FRANKY no contestó esta vez.'


def bajar(id_, nombre):
    # FRANKY solo trabaja en carpetas privadas (0700) a su nombre: la mesa y la despensa también.
    for d in (REVERSE, DESPENSA.parent, DESPENSA):
        d.mkdir(mode=0o700, exist_ok=True)
        os.chmod(d, 0o700)
    limpio = re.sub(r'[^\w.\- ]+', '_', nombre).strip(' ._') or 'documento'
    destino = DESPENSA / limpio
    n = 2
    while destino.exists():
        destino = DESPENSA / f'{Path(limpio).stem}-{n}{Path(limpio).suffix}'; n += 1
    with urllib.request.urlopen(APP + '/franky/archivo/' + urllib.parse.quote(id_), timeout=300) as r, open(destino, 'wb') as f:
        while (b := r.read(1 << 20)): f.write(b)
    return destino


def atender(franky, t):
    tipo = t.get('tipo')
    if tipo == 'mensaje':
        estado('pensando', t.get('texto', '')[:80])
        return franky.decir(t.get('texto', ''), t.get('chat'))
    if tipo == 'estudiar':
        estado('estudiando', t.get('nombre', ''))
        p = bajar(t['archivo'], t.get('nombre', 'documento'))
        rel = 'despensa/' + p.name
        contexto = (t.get('contexto') or '').replace('|', '/').strip()
        respuesta = franky.decir(f'/estudiar {rel}' + (f' | {contexto}' if contexto else ''), t.get('chat'))
        return f'Guardé {p.name} en mi despensa (mesa/{rel}).\n\n{respuesta}'
    if tipo == 'orden':
        estado('trabajando', t.get('texto', '')[:80])
        return franky.decir(t.get('texto', ''), t.get('chat'))
    return 'No conozco ese tipo de trabajo: ' + str(tipo)


def main():
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(0))
    franky = Franky()
    pausa = 1
    while True:
        try:
            if not franky.vivo():
                saludo = franky.abrir()
                estado('despierto', saludo.splitlines()[-1] if saludo else '')
            estado('esperando')
            codigo, cuerpo = pedir('/franky/siguiente', espera=40)
            pausa = 1
            if codigo == 204 or not cuerpo: continue
            t = json.loads(cuerpo)
            try:
                texto, ok = atender(franky, t), True
            except Exception as e:   # noqa: BLE001 — X ve el error tal cual en su chat
                texto, ok = f'FRANKY · no pude: {e}', False
            pedir('/franky/respuesta', {'id': t.get('id'), 'texto': texto, 'ok': ok})
        except (OSError, ValueError):
            time.sleep(pausa); pausa = min(pausa * 2, 30)   # la app está cerrada: espera y reintenta


if __name__ == '__main__':
    main()
