#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
BUCANERO - Navegador de mares
Navegador web para Linux con tematica pirata original.
Motor: Qt WebEngine (Chromium).  Requiere: PyQt6 + PyQt6-WebEngine

Uso:  python3 bucanero.py [url ...] [--privado]
"""
import base64
import hashlib
import json
import os
import secrets
import shutil
import sqlite3
import re
import string
import sys
import threading
import time
from datetime import datetime
from html import escape
from pathlib import Path

ES_ROOT = hasattr(os, "geteuid") and os.geteuid() == 0
os.umask(0o077)  # todo lo que escriba el navegador es solo para tu usuario

# ───────── DNS cifrado (antes de que arranque el motor) ─────────
DOH = {"Cloudflare": "https://cloudflare-dns.com/dns-query",
       "Quad9": "https://dns.quad9.net/dns-query",
       "Mullvad": "https://dns.mullvad.net/dns-query",
       "AdGuard (bloquea anuncios)": "https://dns.adguard-dns.com/dns-query"}


def _ajustes_previos():
    base = os.environ.get("XDG_DATA_HOME") or os.path.join(
        os.path.expanduser("~"), ".local", "share")
    try:
        with open(os.path.join(base, "bucanero", "ajustes.json"), encoding="utf-8") as f:
            return json.load(f)
    except Exception:
        return {}


def _datos_base():
    return os.path.join(os.environ.get("XDG_DATA_HOME") or os.path.join(
        os.path.expanduser("~"), ".local", "share"), "bucanero")


def buscar_widevine():
    """Busca la llave de video protegido (Widevine) ya instalada en el sistema."""
    import glob
    casa = os.path.expanduser("~")
    patrones = [
        os.path.join(_datos_base(), "widevine", "*", "_platform_specific", "linux_x64", "libwidevinecdm.so"),
        os.path.join(_datos_base(), "widevine", "*", "libwidevinecdm.so"),
        "/opt/google/chrome/WidevineCdm/_platform_specific/linux_x64/libwidevinecdm.so",
        "/opt/google/chrome-beta/WidevineCdm/_platform_specific/linux_x64/libwidevinecdm.so",
        "/usr/lib/chromium/WidevineCdm/_platform_specific/linux_x64/libwidevinecdm.so",
        "/usr/lib/chromium/libwidevinecdm.so", "/usr/lib/chromium-browser/libwidevinecdm.so",
        casa + "/.config/google-chrome/WidevineCdm/*/_platform_specific/linux_x64/libwidevinecdm.so",
        casa + "/.config/chromium/WidevineCdm/*/_platform_specific/linux_x64/libwidevinecdm.so",
        casa + "/.mozilla/firefox/*/gmp-widevinecdm/*/libwidevinecdm.so",
        casa + "/snap/firefox/common/.mozilla/firefox/*/gmp-widevinecdm/*/libwidevinecdm.so",
    ]
    for pat in patrones:
        hallados = sorted(glob.glob(pat), reverse=True)
        if hallados:
            return hallados[0]
    return None


WIDEVINE = buscar_widevine()


def _banderas_motor():
    aj = _ajustes_previos()
    proveedor = aj.get("doh", "Cloudflare")
    b = (["--widevine-path=" + WIDEVINE] if WIDEVINE and " " not in WIDEVINE else []) + [
         "--ignore-gpu-blocklist",  # en máquinas virtuales sin GPU real, el 3D usa el OpenGL por software
         "--disable-background-networking", "--disable-domain-reliability",
         "--disable-breakpad", "--no-pings", "--disable-features=MediaRouter"]
    if proveedor in DOH:
        plantilla = DOH[proveedor]
        if proveedor != "Quad9":  # segundo servidor de respaldo, tambien cifrado
            plantilla += " " + DOH["Quad9"]
        respaldo = "true" if aj.get("doh_respaldo", False) else "false"
        b += ["--enable-features=DnsOverHttps<DoHTrial,EncryptedClientHello,"
              "UseDnsHttpsSvcbAlpn",
              "--force-fieldtrials=DoHTrial/Activo",
              "--force-fieldtrial-params=DoHTrial.Activo:Fallback/%s/Templates/%s"
              % (respaldo, QUrl_codificar(plantilla))]
    previas = os.environ.get("QTWEBENGINE_CHROMIUM_FLAGS", "")
    os.environ["QTWEBENGINE_CHROMIUM_FLAGS"] = (previas + " " + " ".join(b)).strip()


def QUrl_codificar(texto):
    from urllib.parse import quote
    return quote(texto, safe="")


_banderas_motor()
for _d in (os.path.join(os.environ.get("XDG_DATA_HOME") or os.path.join(
        os.path.expanduser("~"), ".local", "share"), "bucanero", "diccionarios"),
        "/usr/share/qt6/qtwebengine_dictionaries", "/usr/lib/qt6/qtwebengine_dictionaries"):
    if os.path.isdir(_d) and any(f.endswith(".bdic") for f in os.listdir(_d)):
        os.environ.setdefault("QTWEBENGINE_DICTIONARIES_PATH", _d)
        break

# Chromium no arranca como root con sandbox; se ajusta solo en ese caso.
if hasattr(os, "geteuid") and os.geteuid() == 0:
    _f = os.environ.get("QTWEBENGINE_CHROMIUM_FLAGS", "")
    if "--no-sandbox" not in _f:
        os.environ["QTWEBENGINE_CHROMIUM_FLAGS"] = (_f + " --no-sandbox").strip()

from PyQt6.QtCore import (QBuffer, QByteArray, QIODevice, QSize, QStandardPaths,
                          QStringListModel, Qt, QTimer, QUrl, QUrlQuery)
from PyQt6.QtNetwork import QLocalServer, QLocalSocket
from PyQt6.QtCore import QFile, QObject, pyqtSignal, pyqtSlot
from PyQt6.QtWebChannel import QWebChannel
from PyQt6.QtPrintSupport import QPrintDialog, QPrinter
from PyQt6.QtGui import (QAction, QDesktopServices, QIcon, QKeySequence,
                         QPixmap, QShortcut)
from PyQt6.QtWidgets import (QAbstractItemView, QApplication, QCheckBox, QComboBox, QCompleter,
                             QDialog, QDialogButtonBox, QDockWidget,
                             QFileDialog, QFormLayout, QHBoxLayout,
                             QInputDialog, QLabel,
                             QLineEdit, QListWidget, QListWidgetItem,
                             QMainWindow, QMenu, QMessageBox, QProgressBar,
                             QPushButton, QTabWidget, QToolBar, QToolButton,
                             QTreeWidget, QTreeWidgetItem, QVBoxLayout,
                             QWidget, QPlainTextEdit, QStackedWidget, QSplitter, QGroupBox)
from PyQt6.QtWebEngineCore import (QWebEngineDownloadRequest, QWebEnginePage,
                                   QWebEngineProfile, QWebEngineSettings,
                                   QWebEngineUrlRequestInfo,
                                   QWebEngineUrlRequestInterceptor,
                                   QWebEngineUrlScheme,
                                   QWebEngineUrlSchemeHandler)

try:
    from PyQt6.QtWebEngineCore import qWebEngineChromiumVersion
except ImportError:
    def qWebEngineChromiumVersion():
        return ""

try:
    from cryptography.hazmat.primitives.ciphers.aead import AESGCM
except ImportError:  # la boveda avisa si falta
    AESGCM = None
from PyQt6.QtWebEngineWidgets import QWebEngineView
from PyQt6.QtWebEngineCore import QWebEngineScript

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
_VENDOR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "vendor")
if os.path.isdir(_VENDOR):  # bloqueador precompilado incluido en el paquete .deb
    sys.path.insert(1, _VENDOR)
import escudo as escudo_mod  # noqa: E402

APP = "Bucanero"
VERSION = "1.0"
HOME_URL = "bucanero://puerto"

# ───────────────────────────── paleta ─────────────────────────────
MAR, MAR2, MADERA, MADERA2 = "#0b1d2a", "#12303f", "#2c1b10", "#4a2f1a"
PERGAMINO, ORO, ROJO, ESPUMA = "#ead9b0", "#d9a441", "#a8322a", "#9fd3c7"
FANTASMA = "#2a2140"

BUSCADORES = {
    "DuckDuckGo": "https://duckduckgo.com/?q={}",
    "Google": "https://www.google.com/search?q={}",
    "Bing": "https://www.bing.com/search?q={}",
    "Brave": "https://search.brave.com/search?q={}",
    "Startpage": "https://www.startpage.com/do/search?q={}",
}

# Anuncios y rastreadores mas comunes (se bloquea el dominio y subdominios).
BLOQUEADOS = {
    "doubleclick.net", "googlesyndication.com", "googleadservices.com",
    "adservice.google.com", "google-analytics.com", "scorecardresearch.com",
    "taboola.com", "outbrain.com", "adnxs.com", "criteo.com", "criteo.net",
    "amazon-adsystem.com", "moatads.com", "rubiconproject.com", "pubmatic.com",
    "openx.net", "quantserve.com", "hotjar.com", "zedo.com", "adsrvr.org",
    "adform.net", "casalemedia.com", "smartadserver.com", "bidswitch.net",
    "popads.net", "propellerads.com", "mgid.com", "revcontent.com",
    "exoclick.com", "adcolony.com", "chartbeat.com", "mixpanel.com",
    "googletagmanager.com", "googletagservices.com", "facebook.net",
    "connect.facebook.com", "analytics.tiktok.com", "ads-twitter.com",
    "analytics.twitter.com", "bat.bing.com", "clarity.ms", "segment.io",
    "segment.com", "amplitude.com", "fullstory.com", "mouseflow.com",
    "newrelic.com", "nr-data.net", "branch.io", "appsflyer.com",
    "adjust.com", "onesignal.com", "yandex.ru", "mc.yandex.ru",
    "demdex.net", "omtrdc.net", "everesttech.net", "bluekai.com",
    "krxd.net", "rlcdn.com", "tapad.com", "agkn.com", "crwdcntrl.net",
    "adsafeprotected.com", "doubleverify.com", "teads.tv", "media.net",
    "3lift.com", "sharethrough.com", "yieldmo.com", "indexww.com",
    "lijit.com", "sovrn.com", "gumgum.com", "33across.com",
    "coinhive.com", "coin-hive.com", "cryptoloot.pro", "jsecoin.com",
}

# Parametros que solo sirven para seguirte entre sitios: se quitan de la URL.
RASTREO = {"fbclid", "gclid", "dclid", "gbraid", "wbraid", "msclkid", "yclid",
           "twclid", "igshid", "mc_eid", "mc_cid", "_hsenc", "_hsmi",
           "mkt_tok", "vero_id", "oly_enc_id", "oly_anon_id", "s_cid"}

# Archivos que pueden ejecutar codigo al abrirse: se avisa antes de bajarlos.
PELIGROSOS = {".sh", ".bash", ".run", ".bin", ".appimage", ".deb", ".rpm",
              ".py", ".pl", ".rb", ".jar", ".exe", ".msi", ".bat", ".cmd",
              ".ps1", ".vbs", ".js", ".scr", ".com", ".desktop", ".elf",
              ".apk", ".dmg", ".pkg", ".iso", ".img", ".docm", ".xlsm"}


def es_local(host):
    """Equipos de tu propia red: ahi no se fuerza HTTPS."""
    if host in ("", "localhost", "::1") or host.endswith(
            (".localhost", ".local", ".test", ".lan", ".home")):
        return True
    p = host.split(".")
    if len(p) == 4 and all(x.isdigit() for x in p):
        a, b = int(p[0]), int(p[1])
        return a in (10, 127) or (a == 192 and b == 168) or \
            (a == 172 and 16 <= b <= 31) or (a == 169 and b == 254)
    return False


# ───────────────────────────── boveda cifrada ─────────────────────────────
class Boveda:
    """Contrasenas y llaves guardadas con AES-256-GCM.
    La clave sale de tu contrasena maestra con scrypt (lento a proposito,
    para que adivinarla por fuerza bruta cueste). La maestra nunca se guarda."""
    AAD = b"bucanero-boveda-v1"

    def __init__(self, ruta):
        self.ruta, self.clave, self.sal, self.datos = Path(ruta), None, None, []

    def existe(self): return self.ruta.exists()
    def abierta(self): return self.clave is not None

    @staticmethod
    def _kdf(maestra, sal):
        return hashlib.scrypt(maestra.encode("utf-8"), salt=sal, n=2 ** 15,
                              r=8, p=1, maxmem=2 ** 26, dklen=32)

    def crear(self, maestra):
        self.sal = secrets.token_bytes(16)
        self.clave, self.datos = self._kdf(maestra, self.sal), []
        self.guardar()

    def abrir(self, maestra):
        try:
            d = json.loads(self.ruta.read_text("utf-8"))
            sal = base64.b64decode(d["sal"])
            clave = self._kdf(maestra, sal)
            claro = AESGCM(clave).decrypt(base64.b64decode(d["nonce"]),
                                          base64.b64decode(d["datos"]), self.AAD)
        except Exception:
            return False
        self.sal, self.clave, self.datos = sal, clave, json.loads(claro)
        return True

    def guardar(self):
        nonce = secrets.token_bytes(12)  # uno nuevo en cada guardado
        ct = AESGCM(self.clave).encrypt(
            nonce, json.dumps(self.datos, ensure_ascii=False).encode("utf-8"), self.AAD)
        tmp = self.ruta.with_suffix(".tmp")
        fd = os.open(str(tmp), os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
        with os.fdopen(fd, "w") as f:
            json.dump({"v": 1, "kdf": "scrypt-32768-8-1", "cifrado": "AES-256-GCM",
                       "sal": base64.b64encode(self.sal).decode(),
                       "nonce": base64.b64encode(nonce).decode(),
                       "datos": base64.b64encode(ct).decode()}, f)
        tmp.replace(self.ruta)

    def cerrar(self):
        self.clave, self.datos = None, []


def generar_clave(n=20):
    abc = string.ascii_letters + string.digits + "!#$%&*+-=?@_"
    while True:
        c = "".join(secrets.choice(abc) for _ in range(n))
        if (any(x.islower() for x in c) and any(x.isupper() for x in c)
                and any(x.isdigit() for x in c) and any(not x.isalnum() for x in c)):
            return c

# ───────────────────────────── iconos (SVG propios) ─────────────────────────────
_P = {
    "atras": '<path d="M15 5l-7 7 7 7"/>',
    "adelante": '<path d="M9 5l7 7-7 7"/>',
    "recargar": '<path d="M20 12a8 8 0 1 1-2.6-5.9"/><path d="M20 4v5h-5"/>',
    "parar": '<path d="M6 6l12 12M18 6L6 18"/>',
    "ancla": '<circle cx="12" cy="5" r="2"/><path d="M12 7v14M8 11h8M4 14c0 4 4 7 8 7s8-3 8-7M4 14l-1.5 2M20 14l1.5 2"/>',
    "mas": '<path d="M12 5v14M5 12h14"/>',
    "estrella": '<path d="M12 3l2.7 5.8 6.3.8-4.6 4.3 1.2 6.2L12 17l-5.6 3.1 1.2-6.2L3 9.6l6.3-.8z"/>',
    "bitacora": '<path d="M5 4h11a3 3 0 0 1 3 3v13H8a3 3 0 0 1-3-3z"/><path d="M9 9h6M9 13h6"/>',
    "botin": '<path d="M12 3v11M7 10l5 5 5-5"/><path d="M4 17v3h16v-3"/>',
    "mapa": '<path d="M3 6l6-2 6 2 6-2v14l-6 2-6-2-6 2z"/><path d="M9 4v14M15 6v14"/>',
    "fantasma": '<path d="M5 21V10a7 7 0 0 1 14 0v11l-2.3-2-2.3 2-2.4-2-2.4 2-2.3-2z"/><circle cx="9.5" cy="10.5" r="1"/><circle cx="14.5" cy="10.5" r="1"/>',
    "timon": '<circle cx="12" cy="12" r="6"/><circle cx="12" cy="12" r="1.6"/><path d="M12 2v6M12 16v6M2 12h6M16 12h6M5 5l4 4M15 15l4 4M19 5l-4 4M9 15l-4 4"/>',
    "menu": '<path d="M4 7h16M4 12h16M4 17h16"/>',
    "candado": '<rect x="5" y="11" width="14" height="9" rx="2"/><path d="M8 11V8a4 4 0 0 1 8 0v3"/>',
    "abierto": '<rect x="5" y="11" width="14" height="9" rx="2"/><path d="M8 11V8a4 4 0 0 1 7.5-2"/>',
    "bucanero": '<circle cx="10" cy="10" r="6"/><path d="M14.5 14.5L21 21"/>',
    "escudo": '<path d="M12 3l8 3v6c0 5-3.5 8-8 9-4.5-1-8-4-8-9V6z"/>',
    "cerrar": '<path d="M7 7l10 10M17 7L7 17"/>',
    "llave": '<circle cx="8" cy="15" r="4"/><path d="M11 12l9-9M17 6l3 3M14.5 8.5l2 2"/>',
}
_ICACHE = {}


def icono(nombre, color=ORO, relleno=False):
    k = (nombre, color, relleno)
    if k not in _ICACHE:
        svg = ('<svg xmlns="http://www.w3.org/2000/svg" width="48" height="48" '
               'viewBox="0 0 24 24" fill="%s" stroke="%s" stroke-width="1.8" '
               'stroke-linecap="round" stroke-linejoin="round">%s</svg>'
               % (color if relleno else "none", color, _P[nombre]))
        pm = QPixmap()
        pm.loadFromData(QByteArray(svg.encode()), "SVG")
        _ICACHE[k] = QIcon(pm)
    return _ICACHE[k]


# ───────────────────────────── datos persistentes ─────────────────────────────
class Almacen:
    """Ajustes, marcadores, historial y registro de descargas."""
    DEF = {"buscador": "DuckDuckGo", "inicio": HOME_URL, "carpeta": "",
           "preguntar": False, "bloqueo": True, "dnt": True,
           "restaurar": True, "barra_mapas": True,
           "https": True, "cookies3": True, "cache_mem": True,
           "limpiar_params": True, "limpiar_salir": False,
           "doh": "Cloudflare", "doh_respaldo": False, "https_estricto": True,
           "sin_escudo": [], "permisos": {}, "nunca_guardar": [],
           "ofrecer_claves": True, "oscuro": False, "zoom": {},
           "popups_ok": [], "revisado_motor": 0}
    MAPAS_DEF = [["Google", "https://www.google.com"],
                 ["YouTube", "https://www.youtube.com"],
                 ["Gmail", "https://mail.google.com"],
                 ["WhatsApp", "https://web.whatsapp.com"],
                 ["Facebook", "https://www.facebook.com"],
                 ["Wikipedia", "https://es.wikipedia.org"]]

    def __init__(self):
        base = QStandardPaths.writableLocation(
            QStandardPaths.StandardLocation.AppDataLocation)
        self.dir = Path(base or Path.home() / ".local/share/bucanero")
        self.dir.mkdir(parents=True, exist_ok=True)
        try:
            os.chmod(self.dir, 0o700)
        except OSError:
            pass
        self.ajustes = json.loads(json.dumps(self.DEF))
        self.ajustes.update(self._leer("ajustes.json", {}))
        if not self.ajustes["carpeta"]:
            self.ajustes["carpeta"] = QStandardPaths.writableLocation(
                QStandardPaths.StandardLocation.DownloadLocation) or str(Path.home())
        self.mapas = self._leer("mapas.json", self.MAPAS_DEF)
        self.botin = self._leer("botin.json", [])
        self.sesion = self._leer("sesion.json", [])
        self.db = sqlite3.connect(str(self.dir / "bitacora.db"))
        self.db.execute("CREATE TABLE IF NOT EXISTS visitas("
                        "id INTEGER PRIMARY KEY, url TEXT, titulo TEXT, ts REAL)")
        self.db.execute("CREATE INDEX IF NOT EXISTS i_ts ON visitas(ts)")
        self.db.commit()

    def _leer(self, nombre, defecto):
        try:
            return json.loads((self.dir / nombre).read_text("utf-8"))
        except Exception:
            return defecto

    def _escribir(self, nombre, dato):
        tmp = self.dir / (nombre + ".tmp")
        tmp.write_text(json.dumps(dato, ensure_ascii=False, indent=1), "utf-8")
        tmp.replace(self.dir / nombre)

    def guardar_ajustes(self): self._escribir("ajustes.json", self.ajustes)
    def guardar_mapas(self): self._escribir("mapas.json", self.mapas)
    def guardar_botin(self): self._escribir("botin.json", self.botin[-200:])
    def guardar_sesion(self, urls): self._escribir("sesion.json", urls)

    # historial
    def anotar(self, url, titulo):
        u = self.db.execute(
            "SELECT id,url FROM visitas ORDER BY id DESC LIMIT 1").fetchone()
        if u and u[1] == url:
            self.db.execute("UPDATE visitas SET titulo=?,ts=? WHERE id=?",
                            (titulo, time.time(), u[0]))
        else:
            self.db.execute("INSERT INTO visitas(url,titulo,ts) VALUES(?,?,?)",
                            (url, titulo, time.time()))
        self.db.commit()

    def visitas(self, filtro="", limite=500):
        f = "%" + filtro + "%"
        return self.db.execute(
            "SELECT id,url,titulo,ts FROM visitas WHERE url LIKE ? OR titulo "
            "LIKE ? ORDER BY ts DESC LIMIT ?", (f, f, limite)).fetchall()

    def sugerencias(self):
        r = self.db.execute("SELECT url FROM visitas GROUP BY url "
                            "ORDER BY COUNT(*) DESC, MAX(ts) DESC LIMIT 400")
        return [x[0] for x in r] + [m[1] for m in self.mapas]

    def borrar_visita(self, vid):
        self.db.execute("DELETE FROM visitas WHERE id=?", (vid,))
        self.db.commit()

    def borrar_bitacora(self, desde=0):
        self.db.execute("DELETE FROM visitas WHERE ts>=?", (desde,))
        self.db.commit()

    def frecuentes(self, n=8):
        r = self.db.execute(
            "SELECT url, titulo, COUNT(*) c FROM visitas GROUP BY url ORDER BY c DESC, "
            "MAX(ts) DESC LIMIT ?", (n * 3,)).fetchall()
        vistos, salida = set(), []
        for url, titulo, _c in r:
            h = QUrl(url).host()
            if h in vistos:
                continue
            vistos.add(h)
            salida.append([titulo or h, url])
            if len(salida) >= n:
                break
        return salida

    # marcadores
    def es_mapa(self, url): return any(m[1] == url for m in self.mapas)

    def alternar_mapa(self, titulo, url):
        if self.es_mapa(url):
            self.mapas = [m for m in self.mapas if m[1] != url]
        else:
            self.mapas.append([titulo or url, url])
        self.guardar_mapas()

    def buscar_url(self, texto):
        patron = BUSCADORES.get(self.ajustes["buscador"], BUSCADORES["DuckDuckGo"])
        return patron.format(bytes(QUrl.toPercentEncoding(texto)).decode())


# ───────────────────────────── pagina de inicio ─────────────────────────────
PUERTO_HTML = r"""<!doctype html><html lang="es-419"><head><meta charset="utf-8">
<title>Inicio</title><style>
*{box-sizing:border-box}html,body{height:100%;margin:0}
body{font-family:Georgia,'DejaVu Serif',serif;color:#ead9b0;overflow:hidden;
background:radial-gradient(ellipse at 50% 0%,#1d4a5c 0%,#0f2c3b 45%,#07131c 100%)}
body.fantasma{background:radial-gradient(ellipse at 50% 0%,#3d2f63 0%,#1e1733 50%,#0b0814 100%)}
.cielo{position:fixed;inset:0;background-image:radial-gradient(#fff8 1px,transparent 1.2px);
background-size:90px 70px;opacity:.35}
.luna{position:fixed;top:7%;right:11%;width:86px;height:86px;border-radius:50%;
background:radial-gradient(circle at 35% 35%,#fff7d6,#e7c873);box-shadow:0 0 60px #e7c87366}
main{position:relative;z-index:3;height:100%;display:flex;flex-direction:column;
align-items:center;padding-top:7vh}
h1{font-size:54px;letter-spacing:10px;margin:8px 0 0;color:#d9a441;
text-shadow:0 3px 0 #2c1b10,0 0 26px #d9a44155}
.lema{font-style:italic;opacity:.8;margin:4px 0 22px;letter-spacing:2px}
.rosa{width:96px;height:96px;animation:giro 60s linear infinite}
@keyframes giro{to{transform:rotate(360deg)}}
form{display:flex;width:min(640px,86vw);background:#ead9b0;border-radius:30px;
border:3px solid #d9a441;box-shadow:0 8px 30px #0008;overflow:hidden}
input{flex:1;border:0;background:transparent;padding:14px 22px;font:18px Georgia,serif;
color:#2c1b10;outline:none}
button{border:0;background:#2c1b10;color:#d9a441;padding:0 26px;font:bold 15px Georgia,serif;
letter-spacing:2px;cursor:pointer}button:hover{background:#4a2f1a}
.islas{display:grid;grid-template-columns:repeat(auto-fit,112px);gap:14px;
justify-content:center;width:min(780px,92vw);margin-top:30px}
.isla{display:flex;flex-direction:column;align-items:center;gap:8px;padding:14px 6px;
text-decoration:none;color:#ead9b0;border-radius:14px;background:#0b1d2a99;
border:1px solid #d9a44144;transition:.15s}
.isla:hover{transform:translateY(-4px);border-color:#d9a441;background:#12303fcc}
.moneda{width:46px;height:46px;border-radius:50%;display:grid;place-items:center;
font:bold 22px Georgia,serif;color:#2c1b10;
background:radial-gradient(circle at 35% 30%,#ffe9a8,#d9a441 60%,#9a6b1c);
box-shadow:inset 0 0 0 3px #b8862b,0 3px 6px #0007}
.isla span{font-size:12.5px;max-width:100px;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
.hora{position:fixed;left:26px;top:20px;z-index:4;font-size:15px;opacity:.85;letter-spacing:1px}
.aviso{margin-top:14px;font-size:13px;color:#c9b8ff}
.mar{position:fixed;left:0;bottom:0;width:200%;height:150px;z-index:1}
.o1{animation:ola 14s linear infinite;opacity:.55}.o2{animation:ola 9s linear infinite reverse;opacity:.85}
@keyframes ola{to{transform:translateX(-50%)}}
.barco{position:fixed;bottom:74px;left:-220px;width:190px;z-index:2;animation:zarpar 70s linear infinite}
@keyframes zarpar{0%{left:-220px;transform:rotate(-2deg)}25%{transform:rotate(2deg)}
50%{transform:rotate(-2deg)}75%{transform:rotate(2deg)}100%{left:105%;transform:rotate(-2deg)}}
</style></head><body class="__CLASE__">
<div class="cielo"></div><div class="luna"></div><div class="hora" id="hora"></div>
<main>
<svg class="rosa" viewBox="-50 -50 100 100"><circle r="46" fill="none" stroke="#d9a441" stroke-width="2"/>
<circle r="38" fill="none" stroke="#d9a44166" stroke-dasharray="2 4"/>
<g fill="#d9a441"><path d="M0-44L7 0 0 44-7 0z"/><path d="M-44 0L0-7 44 0 0 7z" opacity=".75"/>
<path d="M-26-26L4-4 26 26-4 4z" opacity=".4"/><path d="M26-26L4 4-26 26-4-4z" opacity=".4"/></g>
<circle r="4" fill="#a8322a"/></svg>
<h1>BUCANERO</h1><div class="lema">navegador de mares</div>
<form id="f"><input id="q" autofocus placeholder="Busca o escribe una dirección…">
<button>ZARPAR</button></form>
__AVISO__
<div class="islas" id="islas"></div>
</main>
<svg class="barco" viewBox="0 0 190 150"><g fill="#07131c" stroke="#07131c">
<path d="M18 108h154l-22 30H42z"/><rect x="62" y="20" width="4" height="90"/><rect x="112" y="8" width="4" height="102"/>
<path d="M68 28c26 8 34 34 34 62H68z"/><path d="M118 18c30 10 42 42 42 74h-42z"/><path d="M58 40c-22 10-30 30-30 50h30z"/>
<path d="M116 8l26 7-26 7z" fill="#a8322a" stroke="none"/></g></svg>
<svg class="mar o1" viewBox="0 0 2400 150" preserveAspectRatio="none"><path fill="#12303f"
d="M0 60q150-50 300 0t300 0 300 0 300 0 300 0 300 0 300 0 300 0v90H0z"/></svg>
<svg class="mar o2" viewBox="0 0 2400 150" preserveAspectRatio="none"><path fill="#07131c"
d="M0 95q100-35 200 0t200 0 200 0 200 0 200 0 200 0 200 0 200 0 200 0 200 0 200 0 200 0v55H0z"/></svg>
<script>
const MAPAS=__MAPAS__, BUSCA=__BUSCA__;
const islas=document.getElementById('islas');
MAPAS.filter(m=>/^https?:\/\//i.test(m[1])).slice(0,12).forEach(([t,u])=>{const a=document.createElement('a');a.className='isla';a.href=u;
const m=document.createElement('div');m.className='moneda';m.textContent=(t||'?').trim()[0].toUpperCase();
const s=document.createElement('span');s.textContent=t;a.append(m,s);islas.append(a)});
document.getElementById('f').onsubmit=e=>{e.preventDefault();
const v=document.getElementById('q').value.trim();if(!v)return;
const esUrl=/^[a-z]+:\/\//i.test(v)||(/^[^\s]+\.[^\s]{2,}$/.test(v));
location.href=esUrl?(/^[a-z]+:\/\//i.test(v)?v:'https://'+v):BUSCA.replace('{}',encodeURIComponent(v))};
function tic(){const d=new Date();document.getElementById('hora').textContent=
d.toLocaleDateString('es-419',{weekday:'long',day:'numeric',month:'long'})+' · '+
d.toLocaleTimeString('es-419',{hour:'2-digit',minute:'2-digit'})}tic();setInterval(tic,15000);
</script></body></html>"""


_AQUI = Path(__file__).resolve().parent
try:  # pagina de inicio: El Bucanero en 3D, con la version 2D de respaldo
    PUERTO_HTML = (_AQUI / "puerto.html").read_text("utf-8")
except OSError:
    pass
try:
    PUERTO_3D = (_AQUI / "puerto3d.html").read_text("utf-8")
    PUERTO_JS = (_AQUI / "puerto3d.js").read_bytes()
except OSError:
    PUERTO_3D, PUERTO_JS = None, b""


class Esquema(QWebEngineUrlSchemeHandler):
    """Sirve las paginas internas bucanero://"""

    def __init__(self, almacen, privado, parent=None):
        super().__init__(parent)
        self.almacen, self.privado = almacen, privado

    def _responder(self, job, html):
        buf = QBuffer(job)
        buf.setData(html.encode("utf-8"))
        buf.open(QIODevice.OpenModeFlag.ReadOnly)
        job.reply(b"text/html", buf)

    def requestStarted(self, job):
        a = self.almacen
        pedido = job.requestUrl()
        destino = QUrlQuery(pedido).queryItemValue(
            "u", QUrl.ComponentFormattingOption.FullyDecoded)
        if pedido.host() == "continuar" and destino.startswith(("http://", "https://")):
            self.vigia.peligro_ok.add(QUrl(destino).host().lower())
            job.redirect(QUrl(destino))
            return
        if pedido.host() == "peligro":
            q = QUrlQuery()
            q.addQueryItem("u", destino)
            seguir = QUrl("bucanero://continuar")
            seguir.setQuery(q)
            self._responder(job, (
                "<!doctype html><meta charset=utf-8><title>Sitio peligroso</title>"
                "<body style='background:#5a1410;color:#fff;font:17px/1.6 sans-serif;padding:8vh 10vw'>"
                "<h1>Sitio peligroso bloqueado</h1><p><b>%s</b> aparece en las listas de "
                "sitios de malware, estafas o robo de datos (phishing).</p><p>Si entras, "
                "podrían robarte contraseñas o datos de pago, o instalar programas dañinos.</p>"
                "<p><button onclick='history.back()' style='font-size:17px;padding:10px 22px;"
                "border-radius:8px;border:0;background:#fff;color:#5a1410;cursor:pointer'>"
                "Volver a un lugar seguro</button></p><p style='margin-top:40px;font-size:14px'>"
                "<a style='color:#fcc' href='%s'>Entiendo el riesgo, entrar de todos modos</a>"
                "</p></body>") % (escape(QUrl(destino).host()), escape(seguir.toString(), True)))
            return
        if pedido.host() == "puerto" and pedido.path() == "/app.js":
            buf = QBuffer(job)
            buf.setData(PUERTO_JS)
            buf.open(QIODevice.OpenModeFlag.ReadOnly)
            job.reply(b"text/javascript", buf)
            return
        plantilla = PUERTO_HTML if (pedido.path() == "/2d" or not PUERTO_3D) else PUERTO_3D
        islas = a.frecuentes(8) if not self.privado else []
        if len(islas) < 4:
            islas = a.mapas[:8]
        html = (plantilla
                .replace("__MAPAS__", json.dumps(islas).replace("</", "<\\/"))
                .replace("__BUSCA__", json.dumps(
                    BUSCADORES.get(a.ajustes["buscador"], BUSCADORES["DuckDuckGo"])))
                .replace("__CLASE__", "fantasma" if self.privado else "")
                .replace("__AVISO__", '<div class="aviso">Ventana privada: no se guarda historial, cookies ni caché.</div>'
                         if self.privado else ""))
        self._responder(job, html)


class Vigia(QWebEngineUrlRequestInterceptor):
    """Primera linea de defensa: revisa cada peticion antes de que salga."""

    def __init__(self, almacen, parent=None):
        super().__init__(parent)
        self.almacen, self.hundidos, self.cookies = almacen, 0, 0
        self.subidos, self.https_ok, self.exentos = set(), set(), set()
        self.peligro_ok = set()

    def interceptRequest(self, info):
        aj = self.almacen.ajustes
        url = info.requestUrl()
        host = url.host().lower()
        if url.scheme() not in ("http", "https", "ws", "wss"):
            return
        if aj["dnt"]:
            info.setHttpHeader(b"DNT", b"1")
            info.setHttpHeader(b"Sec-GPC", b"1")
        tipo = info.resourceType()
        principal = tipo == QWebEngineUrlRequestInfo.ResourceType.ResourceTypeMainFrame
        origen = info.firstPartyUrl()
        h_origen = (host if principal else origen.host().lower()) or host
        if principal:
            ESCUDO.por_sitio[h_origen] = 0
        if aj["bloqueo"] and h_origen not in aj["sin_escudo"]:
            if principal:
                # sitios de malware, estafas y phishing: aviso antes de entrar
                if host not in self.peligro_ok and ESCUDO.bloquear(
                        url.toString(), url.toString(), "ResourceTypeMainFrame", h_origen):
                    q = QUrlQuery()
                    q.addQueryItem("u", url.toString())
                    destino = QUrl("bucanero://peligro")
                    destino.setQuery(q)
                    info.redirect(destino)
                    return
            elif ESCUDO.listo:
                if ESCUDO.bloquear(url.toString(), origen.toString(),
                                   tipo.name, h_origen):
                    info.block(True)
                    self.hundidos += 1
                    return
            else:  # mientras cargan las listas: lista basica
                partes = host.split(".")
                for i in range(len(partes) - 1):
                    if ".".join(partes[i:]) in BLOQUEADOS:
                        info.block(True)
                        self.hundidos += 1
                        return
        if not principal or bytes(info.requestMethod()) != b"GET":
            return
        nuevo = None
        # 1) solo HTTPS: toda pagina http:// se intenta primero cifrada
        if (aj["https"] and url.scheme() == "http" and url.port() == -1
                and host not in self.exentos and not es_local(host)):
            nuevo = QUrl(url)
            nuevo.setScheme("https")
            self.subidos.add(host)
        # 2) quitar parametros de rastreo (utm_*, fbclid, gclid…)
        if aj["limpiar_params"] and url.hasQuery():
            q = QUrlQuery(nuevo or url)
            quitado = False
            for k, _v in q.queryItems():
                if k.lower().startswith("utm_") or k.lower() in RASTREO:
                    q.removeAllQueryItems(k)
                    quitado = True
            if quitado:
                nuevo = QUrl(nuevo or url)
                nuevo.setQuery(q)
        if nuevo is not None:
            info.redirect(nuevo)


# ───────────────────────────── scripts dentro de las paginas ─────────────────────────────
def _qwebchannel_js():
    f = QFile(":/qtwebchannel/qwebchannel.js")
    if f.open(QFile.OpenModeFlag.ReadOnly):
        return bytes(f.readAll()).decode("utf-8")
    return ""


QWEBCHANNEL_JS = None

CONTENIDO_JS = r"""
(function(){
if (window.__bucanero) return; window.__bucanero = true;
const CSS = __CSS__, GENERICO = __GENERICO__, CON_PUENTE = __PUENTE__;
function estilo(t){ if(!t) return; const s=document.createElement('style');
  s.textContent=t; (document.head||document.documentElement).appendChild(s); }
function cuando(fn){ if(document.documentElement){fn();return;}
  new MutationObserver((m,o)=>{ if(document.documentElement){o.disconnect();fn();} })
    .observe(document,{childList:true}); }
cuando(()=>estilo(CSS));
if (!CON_PUENTE || typeof QWebChannel === 'undefined' || !window.qt) return;
new QWebChannel(qt.webChannelTransport, function(c){ const P=c.objects.puente; if(!P) return;
  // anuncios genericos: clases e ids que aparecen en la pagina
  if (GENERICO) {
    const vc=new Set(), vi=new Set(); let pc=[], pi=[], t=null;
    function anotar(el){
      if (el.id && !vi.has(el.id)) { vi.add(el.id); pi.push(el.id); }
      const cl = el.classList; if (cl) for (const k of cl) if(!vc.has(k)){ vc.add(k); pc.push(k); }
    }
    function enviar(){ t=null; if(!pc.length && !pi.length) return;
      const a=pc, b=pi; pc=[]; pi=[]; P.generico(location.href, a, b, estilo); }
    function revisar(raiz){ if(raiz.nodeType!==1) return; anotar(raiz);
      for (const el of raiz.querySelectorAll('[id],[class]')) anotar(el);
      if(!t) t=setTimeout(enviar, 120); }
    cuando(()=>{ revisar(document.documentElement);
      new MutationObserver(ms=>{ for(const m of ms) for(const n of m.addedNodes) revisar(n); })
        .observe(document.documentElement,{childList:true,subtree:true}); });
  }
  if (window.top !== window) return;
  // inicio de sesion: avisar si hay campo de contrasena y ofrecer guardarla
  let avisado=false;
  function hayLogin(){ if(!avisado && document.querySelector('input[type=password]')){
      avisado=true; P.login(location.href, true); } }
  function capturar(raiz){
    const pws=[...(raiz.querySelectorAll ? raiz.querySelectorAll('input[type=password]') : [])]
      .filter(x=>x.value); if(!pws.length) return;
    const pw=pws[0], zona=pw.form||document;
    const campos=[...zona.querySelectorAll('input[type=email],input[type=text],input[type=tel],input:not([type])')]
      .filter(x=>x.value);
    const antes=campos.filter(x=>x.compareDocumentPosition(pw) & Node.DOCUMENT_POSITION_FOLLOWING);
    const us=antes.length ? antes[antes.length-1] : campos[0];
    P.guardar(location.href, us ? us.value : '', pw.value);
  }
  document.addEventListener('submit', e=>capturar(e.target), true);
  document.addEventListener('keydown', e=>{ if(e.key==='Enter' && e.target && e.target.type==='password')
    capturar(e.target.form||document); }, true);
  document.addEventListener('click', e=>{ const b=e.target.closest &&
      e.target.closest('button,input[type=submit],[role=button]'); if(!b) return;
    const z=b.form||document; if(z.querySelector && z.querySelector('input[type=password]')) capturar(z); }, true);
  cuando(()=>{ hayLogin(); new MutationObserver(hayLogin)
    .observe(document.documentElement,{childList:true,subtree:true}); });
});
})();
"""

LECTOR_JS = r"""
(function(){
const malos='script,style,noscript,iframe,form,nav,footer,aside,header,button,input,svg,[aria-hidden=true]';
let mejor=null, puntos=0;
for (const el of document.querySelectorAll('article,main,section,div')) {
  const ps=el.querySelectorAll(':scope > p, :scope > div > p'); let t=0;
  for (const p of ps) t+=p.textContent.trim().length;
  if (t>puntos) { puntos=t; mejor=el; }
}
if (!mejor || puntos<400) return null;
const c=mejor.cloneNode(true);
c.querySelectorAll(malos).forEach(x=>x.remove());
c.querySelectorAll('*').forEach(x=>{ for (const a of [...x.attributes])
  if (!['src','href','alt','title'].includes(a.name)) x.removeAttribute(a.name);
  if (x.hasAttribute('href') && /^\s*javascript:/i.test(x.getAttribute('href'))) x.removeAttribute('href'); });
const h=document.querySelector('h1');
const titulo=(h?h.textContent:document.title).trim();
const h1=c.querySelector('h1'); if (h1 && h1.textContent.trim()===titulo) h1.remove();
return {titulo:titulo, html:c.innerHTML, sitio:location.hostname};
})();
"""


class Puente(QObject):
    """Lo unico que las paginas pueden pedirle al navegador (desde un mundo aislado)."""

    def __init__(self, vista):
        super().__init__(vista)
        self.vista = vista
        self.excepciones = []

    @pyqtSlot(str, list, list, result=str)
    def generico(self, url, clases, ids):
        if self.vista.ventana.almacen.ajustes["bloqueo"] and \
                QUrl(url).host().lower() not in self.vista.ventana.almacen.ajustes["sin_escudo"]:
            return ESCUDO.css_generico(clases[:3000], ids[:3000], self.excepciones)
        return ""

    @pyqtSlot(str, bool)
    def login(self, url, hay):
        if QUrl(url).host() == self.vista.url().host():
            self.vista.hay_login = hay
            self.vista.ventana.pintar_url(self.vista.url())

    @pyqtSlot(str, str, str)
    def guardar(self, url, usuario, clave):
        u = QUrl(url)
        if clave and u.host() == self.vista.url().host():
            self.vista.ventana.ofrecer_guardar(u, usuario, clave)


class Pagina(QWebEnginePage):
    """Pagina que, antes de cada navegacion, prepara el bloqueo cosmetico."""

    def __init__(self, perfil, vista):
        super().__init__(perfil, vista)
        self.vista = vista
        self.canal = QWebChannel(self)
        self.puente = Puente(vista)
        self.canal.registerObject("puente", self.puente)
        self.setWebChannel(self.canal, QWebEngineScript.ScriptWorldId.ApplicationWorld)
        self.renderProcessTerminated.connect(self._caida)
        self._preparado, self._reintentos = None, 0

    def acceptNavigationRequest(self, url, tipo, principal):
        if principal and url.scheme() in ("http", "https"):
            host = url.host().lower()
            T = QWebEnginePage.NavigationType
            if host != self._preparado and self._reintentos < 2 and tipo in (
                    T.NavigationTypeLinkClicked, T.NavigationTypeTyped,
                    T.NavigationTypeOther, T.NavigationTypeRedirect):
                # al cambiar de sitio el motor crea un proceso nuevo: los filtros
                # tienen que estar listos antes, asi que se relanza la navegacion
                self.preparar(url)
                self._reintentos += 1
                QTimer.singleShot(0, lambda: self.setUrl(url))
                return False
            self.preparar(url)
        self._reintentos = 0
        return super().acceptNavigationRequest(url, tipo, principal)

    def preparar(self, url):
        global QWEBCHANNEL_JS
        if QWEBCHANNEL_JS is None:
            QWEBCHANNEL_JS = _qwebchannel_js()
        aj = self.vista.ventana.almacen.ajustes
        host = url.host().lower()
        self._preparado = host
        activo = aj["bloqueo"] and host not in aj["sin_escudo"]
        css, scriptlets, generichide, excep = ESCUDO.cosmetico(url.toString()) \
            if activo else ("", "", True, [])
        self.puente.excepciones = excep
        col = self.scripts()
        for viejo in col.find("bucanero-scriptlets") + col.find("bucanero-contenido"):
            col.remove(viejo)
        if scriptlets:
            sc = QWebEngineScript()
            sc.setName("bucanero-scriptlets")
            sc.setInjectionPoint(QWebEngineScript.InjectionPoint.DocumentCreation)
            sc.setWorldId(QWebEngineScript.ScriptWorldId.MainWorld)
            sc.setRunsOnSubFrames(False)
            sc.setSourceCode(scriptlets)
            col.insert(sc)
        sc = QWebEngineScript()
        sc.setName("bucanero-contenido")
        sc.setInjectionPoint(QWebEngineScript.InjectionPoint.DocumentCreation)
        sc.setWorldId(QWebEngineScript.ScriptWorldId.ApplicationWorld)
        sc.setRunsOnSubFrames(True)
        sc.setSourceCode(QWEBCHANNEL_JS + CONTENIDO_JS
                         .replace("__CSS__", json.dumps(css))
                         .replace("__GENERICO__", "true" if activo and not generichide else "false")
                         .replace("__PUENTE__", "true"))
        col.insert(sc)

    def _caida(self, estado, codigo):
        if estado == QWebEnginePage.RenderProcessTerminationStatus.NormalTerminationStatus:
            return
        u = self.url().toString()
        QTimer.singleShot(0, lambda: self.setHtml(
            "<title>La página dejó de funcionar</title><body style='background:#0b1d2a;"
            "color:#ead9b0;font-family:serif;padding:60px'><h1 style='color:#d9a441'>"
            "La página dejó de funcionar</h1><p>Se cerró de forma inesperada "
            "(código %d). Tus otras pestañas siguen bien.</p><p><a style='color:#d9a441'"
            " href='%s'>Volver a cargarla</a></p></body>" % (codigo, escape(u, True)),
            QUrl("bucanero://caida")))


# ───────────────────────────── vista web ─────────────────────────────
class Vista(QWebEngineView):
    def __init__(self, ventana):
        super().__init__()
        self.ventana = ventana
        self.hay_login = False
        self.fijada = False
        self.dormida = False
        self.url_guardada = QUrl()
        self.ultima_vez = time.time()
        pag = Pagina(ventana.perfil, self)
        self.setPage(pag)
        s = pag.settings()
        A = QWebEngineSettings.WebAttribute
        s.setAttribute(A.FullScreenSupportEnabled, True)
        s.setAttribute(A.PluginsEnabled, True)
        s.setAttribute(A.PdfViewerEnabled, True)
        s.setAttribute(A.ScrollAnimatorEnabled, True)
        pag.fullScreenRequested.connect(ventana.pantalla_completa_web)
        pag.certificateError.connect(self._certificado)
        if hasattr(pag, "desktopMediaRequested"):
            pag.desktopMediaRequested.connect(self._pantalla)
        if hasattr(pag, "permissionRequested"):
            pag.permissionRequested.connect(self._permiso)
        else:
            pag.featurePermissionRequested.connect(self._permiso_viejo)
        pag.linkHovered.connect(lambda u: ventana.statusBar().showMessage(u))
        pag.newWindowRequested.connect(self._nueva)
        pag.recentlyAudibleChanged.connect(lambda _a: ventana._icono_audio(self))
        pag.audioMutedChanged.connect(lambda _a: ventana._icono_audio(self))

    def setUrl(self, url):
        if url.scheme() in ("http", "https"):
            self.page().preparar(url)
        elif url.scheme() == "view-source":  # el codigo fuente no se relanza como pagina normal
            self.page().preparar(QUrl(url.toString()[len("view-source:"):]))
        super().setUrl(url)

    def load(self, url):
        self.setUrl(url)

    def _nueva(self, peticion):
        ven = self.ventana
        origen = self.url().host().lower()
        destino = peticion.requestedUrl()
        permitido = origen in ven.almacen.ajustes["popups_ok"]
        if not peticion.isUserInitiated() and not permitido:
            # ventana que el sitio intentó abrir sola, sin que hicieras clic: bloqueada
            ven.bloqueadas += 1
            ven.mostrar_aviso(
                "Se bloqueó una ventana emergente de <b>%s</b>%s" % (
                    escape(origen or "esta página"),
                    " hacia %s" % escape(destino.host()) if destino.host() else ""),
                [("Abrirla esta vez", lambda u=QUrl(destino): ven.nueva_vela(u)),
                 ("Permitir siempre en este sitio", lambda: (
                     ven.almacen.ajustes["popups_ok"].append(origen), ven.almacen.guardar_ajustes())),
                 ("Cerrar", lambda: None)])
            return
        v = ven.nueva_vela(None, cargar=False, fondo=(
            peticion.destination() ==
            peticion.DestinationType.InNewBackgroundTab))
        peticion.openIn(v.page())

    def _pantalla(self, peticion):
        m = peticion.screensModel()
        nombres = [str(m.data(m.index(i, 0)) or "Pantalla %d" % (i + 1))
                   for i in range(m.rowCount())]
        if not nombres:
            peticion.cancel()
            return
        elegido, ok = QInputDialog.getItem(
            self, "Compartir pantalla", "¿Qué pantalla quieres compartir?",
            nombres, 0, False)
        if ok:
            peticion.selectScreen(m.index(nombres.index(elegido), 0))
        else:
            peticion.cancel()

    def _certificado(self, error):
        # certificado falso, vencido o de otro sitio: nunca se acepta
        error.rejectCertificate()
        self.ventana.statusBar().showMessage(
            "Conexión rechazada: certificado no válido en %s (%s)"
            % (error.url().host(), error.description()), 10000)

    PERMISOS = {"Geolocation": "saber tu ubicación", "MediaAudioCapture": "usar tu micrófono",
                "MediaVideoCapture": "usar tu cámara",
                "MediaAudioVideoCapture": "usar tu cámara y micrófono",
                "Notifications": "mostrarte notificaciones",
                "DesktopVideoCapture": "ver tu pantalla",
                "DesktopAudioVideoCapture": "ver tu pantalla y oír su audio",
                "MouseLock": "bloquear el puntero del ratón",
                "ClipboardReadWrite": "leer tu portapapeles",
                "LocalFontsAccess": "ver las fuentes instaladas"}

    def _decidir(self, origen, tipo):
        """True/False si ya hay decision guardada; si no, pregunta."""
        aj = self.ventana.almacen.ajustes
        clave = "%s|%s" % (origen, tipo)
        if clave in aj["permisos"]:
            return aj["permisos"][clave]
        caja = QMessageBox(self)
        caja.setWindowTitle("Permiso del sitio")
        caja.setIcon(QMessageBox.Icon.Question)
        caja.setText("<b>%s</b> quiere %s." % (escape(origen), self.PERMISOS.get(tipo, tipo)))
        recordar = QCheckBox("Recordar mi decisión para este sitio")
        recordar.setChecked(True)
        caja.setCheckBox(recordar)
        si = caja.addButton("Permitir", QMessageBox.ButtonRole.AcceptRole)
        caja.addButton("Bloquear", QMessageBox.ButtonRole.RejectRole)
        caja.exec()
        r = caja.clickedButton() is si
        if recordar.isChecked() and not self.ventana.privado:
            aj["permisos"][clave] = r
            self.ventana.almacen.guardar_ajustes()
        return r

    def _permiso(self, p):
        if self._decidir(p.origin().host(), p.permissionType().name):
            p.grant()
        else:
            p.deny()

    def _permiso_viejo(self, url, feature):
        P = QWebEnginePage.PermissionPolicy
        self.page().setFeaturePermission(
            url, feature, P.PermissionGrantedByUser if self._decidir(url.host(), feature.name)
            else P.PermissionDeniedByUser)

    def contextMenuEvent(self, ev):
        v = self.ventana
        m = self.createStandardContextMenu()
        d = self.lastContextMenuRequest()
        primero = m.actions()[0] if m.actions() else None
        nuevas = []
        if d and d.linkUrl().isValid():
            enlace = d.linkUrl()
            for texto, fn in (
                    ("Abrir enlace en pestaña nueva", lambda: v.nueva_vela(enlace, fondo=True)),
                    ("Abrir enlace en ventana nueva", lambda: abrir_ventana(False, [enlace.toString()])),
                    ("Abrir enlace en ventana privada", lambda: abrir_ventana(True, [enlace.toString()]))):
                a = QAction(texto, m)
                a.triggered.connect(fn)
                nuevas.append(a)
        sel = (d.selectedText() if d else "").strip()
        if sel:
            corto = sel if len(sel) < 30 else sel[:28] + "…"
            a = QAction("Buscar «%s» en %s" % (corto, v.almacen.ajustes["buscador"]), m)
            a.triggered.connect(lambda: v.nueva_vela(QUrl(v.almacen.buscar_url(sel))))
            b = QAction("Traducir «%s»" % corto, m)
            b.triggered.connect(lambda: v.nueva_vela(QUrl(
                "https://translate.google.com/?sl=auto&tl=es&op=translate&text="
                + bytes(QUrl.toPercentEncoding(sel[:4000])).decode())))
            nuevas += [a, b]
        if d and d.mediaType() == d.MediaType.MediaTypeImage and d.mediaUrl().isValid():
            a = QAction("Abrir imagen en pestaña nueva", m)
            img = d.mediaUrl()
            a.triggered.connect(lambda: v.nueva_vela(img, fondo=True))
            nuevas.append(a)
        if nuevas:
            m.insertActions(primero, nuevas)
            m.insertSeparator(primero)
        m.addSeparator()
        m.addAction("Traducir esta página al español", v.traducir)
        m.addAction("Modo lectura", v.modo_lectura)
        m.addAction("Captura de pantalla", v.captura)
        m.addAction("Imprimir…", v.imprimir)
        m.addAction("Ver código fuente", v.ver_fuente)
        m.addAction("Inspeccionar (F12)", v.herramientas)
        m.exec(ev.globalPos())


# ───────────────────────────── fila de descarga ─────────────────────────────
def tam(n):
    for u in ("B", "KB", "MB", "GB"):
        if n < 1024 or u == "GB":
            return ("%.1f %s" % (n, u)) if u != "B" else "%d B" % n
        n /= 1024


class FilaBotin(QWidget):
    def __init__(self, panel, item=None, registro=None):
        super().__init__()
        self.panel, self.item = panel, item
        self.ruta = registro["ruta"] if registro else ""
        lay = QVBoxLayout(self)
        lay.setContentsMargins(8, 6, 8, 6)
        self.nombre = QLabel()
        self.nombre.setStyleSheet("font-weight:bold")
        self.estado = QLabel()
        self.barra = QProgressBar()
        self.barra.setFixedHeight(8)
        self.barra.setTextVisible(False)
        fila = QHBoxLayout()
        self.b_pausa = QPushButton("Pausar")
        self.b_cancel = QPushButton("Cancelar")
        self.b_abrir = QPushButton("Abrir")
        self.b_carpeta = QPushButton("Carpeta")
        self.b_huella = QPushButton("Huella SHA-256")
        self.b_huella.setToolTip("Calcula la huella del archivo y la copia, para "
                                 "compararla con la que publica el sitio oficial")
        self.b_huella.clicked.connect(self._huella)
        for b in (self.b_pausa, self.b_cancel, self.b_abrir, self.b_carpeta,
                  self.b_huella):
            fila.addWidget(b)
        fila.addStretch()
        lay.addWidget(self.nombre)
        lay.addWidget(self.barra)
        lay.addWidget(self.estado)
        lay.addLayout(fila)
        self.b_abrir.clicked.connect(
            lambda: QDesktopServices.openUrl(QUrl.fromLocalFile(self.ruta)))
        self.b_carpeta.clicked.connect(lambda: QDesktopServices.openUrl(
            QUrl.fromLocalFile(str(Path(self.ruta).parent))))
        if item:
            self.t0, self.b0 = time.time(), 0
            self.ruta = str(Path(item.downloadDirectory()) / item.downloadFileName())
            self.nombre.setText(item.downloadFileName())
            self.b_pausa.clicked.connect(self._pausa)
            self.b_cancel.clicked.connect(item.cancel)
            item.receivedBytesChanged.connect(self._avance)
            item.totalBytesChanged.connect(self._avance)
            item.stateChanged.connect(self._cambio)
            self._cambio(item.state())
        else:
            self.nombre.setText(Path(self.ruta).name)
            self._fin(registro["estado"], registro.get("fecha", ""))

    def _huella(self):
        try:
            h = hashlib.sha256()
            with open(self.ruta, "rb") as f:
                for trozo in iter(lambda: f.read(1 << 20), b""):
                    h.update(trozo)
                    QApplication.processEvents()
        except OSError as e:
            self.estado.setText("No se pudo leer: %s" % e)
            return
        QApplication.clipboard().setText(h.hexdigest())
        self.estado.setText("SHA-256 (copiada): " + h.hexdigest())
        self.estado.setWordWrap(True)

    def _pausa(self):
        if self.item.isPaused():
            self.item.resume()
            self.b_pausa.setText("Pausar")
        else:
            self.item.pause()
            self.b_pausa.setText("Reanudar")

    def _avance(self):
        r, t = self.item.receivedBytes(), self.item.totalBytes()
        dt = max(time.time() - self.t0, 0.001)
        vel = r / dt
        if t > 0:
            self.barra.setRange(0, 1000)
            self.barra.setValue(int(r * 1000 / t))
            falta = (t - r) / vel if vel > 0 else 0
            self.estado.setText("%s de %s · %s/s · faltan %d s"
                                % (tam(r), tam(t), tam(vel), falta))
        else:
            self.barra.setRange(0, 0)
            self.estado.setText("%s · %s/s" % (tam(r), tam(vel)))

    def _cambio(self, estado):
        E = QWebEngineDownloadRequest.DownloadState
        if estado == E.DownloadCompleted:
            self._registrar("ok")
        elif estado == E.DownloadCancelled:
            self._registrar("cancelada")
        elif estado == E.DownloadInterrupted:
            self._registrar("fallida: " + self.item.interruptReasonString())
        else:
            self.b_abrir.hide()
            self.b_huella.hide()

    def _registrar(self, estado):
        fecha = datetime.now().strftime("%d/%m/%Y %H:%M")
        if estado == "ok":  # lo bajado nunca queda con permiso de ejecucion
            try:
                os.chmod(self.ruta, os.stat(self.ruta).st_mode & ~0o111)
            except OSError:
                pass
        if not self.panel.ventana.privado:
            a = self.panel.ventana.almacen
            a.botin.append({"ruta": self.ruta, "estado": estado, "fecha": fecha})
            a.guardar_botin()
        self._fin(estado, fecha)
        if estado == "ok":
            self.panel.ventana.statusBar().showMessage(
                "Descarga completa: " + Path(self.ruta).name, 6000)

    def _fin(self, estado, fecha):
        self.barra.hide()
        self.b_pausa.hide()
        self.b_cancel.hide()
        ok = estado == "ok"
        self.b_abrir.setVisible(ok)
        self.b_huella.setVisible(ok)
        self.estado.setText(("Completada" if ok else estado.capitalize())
                            + (" · " + fecha if fecha else ""))


# ───────────────────────────── paneles laterales ─────────────────────────────
class PanelBitacora(QWidget):
    def __init__(self, ventana):
        super().__init__()
        self.ventana = ventana
        lay = QVBoxLayout(self)
        self.filtro = QLineEdit(placeholderText="Buscar en el historial…")
        self.filtro.textChanged.connect(self.cargar)
        self.arbol = QTreeWidget()
        self.arbol.setHeaderLabels(["Página", "Cuándo"])
        self.arbol.setRootIsDecorated(False)
        self.arbol.setColumnWidth(0, 250)
        self.arbol.itemActivated.connect(
            lambda it, _c: ventana.nueva_vela(QUrl(it.data(0, Qt.ItemDataRole.UserRole + 1))))
        fila = QHBoxLayout()
        b1 = QPushButton("Borrar selección")
        b2 = QPushButton("Borrar todo el historial")
        b1.clicked.connect(self.borrar_sel)
        b2.clicked.connect(self.borrar_todo)
        fila.addWidget(b1)
        fila.addWidget(b2)
        lay.addWidget(self.filtro)
        lay.addWidget(self.arbol)
        lay.addLayout(fila)

    def cargar(self):
        self.arbol.clear()
        for vid, url, titulo, ts in self.ventana.almacen.visitas(self.filtro.text()):
            it = QTreeWidgetItem([titulo or url,
                                  datetime.fromtimestamp(ts).strftime("%d/%m %H:%M")])
            it.setData(0, Qt.ItemDataRole.UserRole, vid)
            it.setData(0, Qt.ItemDataRole.UserRole + 1, url)
            it.setToolTip(0, url)
            self.arbol.addTopLevelItem(it)

    def borrar_sel(self):
        for it in self.arbol.selectedItems():
            self.ventana.almacen.borrar_visita(it.data(0, Qt.ItemDataRole.UserRole))
        self.cargar()

    def borrar_todo(self):
        if QMessageBox.question(self, APP, "¿Borrar todo el historial?") == \
                QMessageBox.StandardButton.Yes:
            self.ventana.almacen.borrar_bitacora()
            self.cargar()


class PanelBotin(QWidget):
    def __init__(self, ventana):
        super().__init__()
        self.ventana = ventana
        lay = QVBoxLayout(self)
        self.lista = QListWidget()
        fila = QHBoxLayout()
        b1 = QPushButton("Abrir carpeta de descargas")
        b2 = QPushButton("Limpiar lista")
        b1.clicked.connect(lambda: QDesktopServices.openUrl(
            QUrl.fromLocalFile(ventana.almacen.ajustes["carpeta"])))
        b2.clicked.connect(self.limpiar)
        fila.addWidget(b1)
        fila.addWidget(b2)
        lay.addWidget(self.lista)
        lay.addLayout(fila)
        if not ventana.privado:
            for reg in ventana.almacen.botin[-60:]:
                self._poner(FilaBotin(self, registro=reg))

    def _poner(self, fila):
        it = QListWidgetItem()
        it.setSizeHint(QSize(100, 112))
        self.lista.insertItem(0, it)
        self.lista.setItemWidget(it, fila)

    def agregar(self, item):
        self._poner(FilaBotin(self, item=item))

    def limpiar(self):
        self.lista.clear()
        if not self.ventana.privado:
            self.ventana.almacen.botin = []
            self.ventana.almacen.guardar_botin()


class PanelMapas(QWidget):
    def __init__(self, ventana):
        super().__init__()
        self.ventana = ventana
        lay = QVBoxLayout(self)
        self.lista = QListWidget()
        self.lista.itemActivated.connect(
            lambda it: ventana.ir(it.data(Qt.ItemDataRole.UserRole)))
        fila = QHBoxLayout()
        b1 = QPushButton("Abrir en pestaña nueva")
        b2 = QPushButton("Renombrar")
        b3 = QPushButton("Eliminar")
        b1.clicked.connect(lambda: self._sel(lambda u: ventana.nueva_vela(QUrl(u))))
        b2.clicked.connect(self.renombrar)
        b3.clicked.connect(self.quitar)
        for b in (b1, b2, b3):
            fila.addWidget(b)
        lay.addWidget(self.lista)
        lay.addLayout(fila)

    def cargar(self):
        self.lista.clear()
        for t, u in self.ventana.almacen.mapas:
            it = QListWidgetItem(icono("mapa"), t)
            it.setData(Qt.ItemDataRole.UserRole, u)
            it.setToolTip(u)
            self.lista.addItem(it)

    def _sel(self, fn):
        it = self.lista.currentItem()
        if it:
            fn(it.data(Qt.ItemDataRole.UserRole))

    def quitar(self):
        def f(u):
            a = self.ventana.almacen
            a.mapas = [m for m in a.mapas if m[1] != u]
            a.guardar_mapas()
            self.ventana.refrescar_mapas()
        self._sel(f)

    def renombrar(self):
        it = self.lista.currentItem()
        if not it:
            return
        nuevo, ok = QInputDialog.getText(self, APP, "Nombre del marcador:", text=it.text())
        if ok and nuevo.strip():
            for m in self.ventana.almacen.mapas:
                if m[1] == it.data(Qt.ItemDataRole.UserRole):
                    m[0] = nuevo.strip()
            self.ventana.almacen.guardar_mapas()
            self.ventana.refrescar_mapas()


# ───────────────────────────── ajustes ─────────────────────────────
class DialogoTimon(QDialog):
    """Configuracion por secciones, como cualquier navegador."""

    def __init__(self, ventana):
        super().__init__(ventana)
        self.v = ventana
        aj = ventana.almacen.ajustes
        self.setWindowTitle("Configuración")
        self.resize(940, 580)
        raiz = QVBoxLayout(self)
        tabs = QTabWidget(objectName="config")
        raiz.addWidget(tabs)

        def hoja(nombre):
            w = QWidget()
            f = QFormLayout(w)
            tabs.addTab(w, nombre)
            return f

        def casilla(texto, clave):
            c = QCheckBox(texto)
            c.setChecked(bool(aj[clave]))
            self.casillas[clave] = c
            return c
        self.casillas = {}

        # General
        f = hoja("General")
        self.inicio = QLineEdit(aj["inicio"])
        self.inicio.setPlaceholderText(HOME_URL)
        self.buscador = QComboBox()
        self.buscador.addItems(BUSCADORES)
        self.buscador.setCurrentText(aj["buscador"])
        self.carpeta = QLineEdit(aj["carpeta"])
        bc = QPushButton("Escoger…")
        bc.clicked.connect(self._elegir)
        hc = QHBoxLayout()
        hc.addWidget(self.carpeta)
        hc.addWidget(bc)
        f.addRow("Página de inicio", self.inicio)
        f.addRow("Buscador", self.buscador)
        f.addRow("", casilla("Al abrir, seguir donde lo dejé (restaurar pestañas)", "restaurar"))
        f.addRow("Descargas", hc)
        f.addRow("", casilla("Preguntar dónde guardar cada descarga", "preguntar"))
        f.addRow("Apariencia", casilla("Modo oscuro también en las páginas web", "oscuro"))
        f.addRow("", casilla("Mostrar barra de marcadores", "barra_mapas"))
        pred = QPushButton("Hacer de Bucanero mi navegador predeterminado")
        pred.clicked.connect(self._predeterminado)
        f.addRow("", pred)

        # Privacidad y seguridad
        f = hoja("Privacidad y seguridad")
        self.doh = QComboBox()
        self.doh.addItems(list(DOH) + ["Apagado (DNS normal, sin cifrar)"])
        self.doh.setCurrentText(aj["doh"] if aj["doh"] in DOH else "Apagado (DNS normal, sin cifrar)")
        f.addRow("Conexión", casilla("Usar siempre conexión cifrada (HTTPS)", "https"))
        f.addRow("", casilla("Modo estricto: no abrir sitios sin cifrar", "https_estricto"))
        f.addRow("DNS cifrado", self.doh)
        f.addRow("", casilla("Si el DNS cifrado falla, usar el normal (para wifi de hoteles)",
                             "doh_respaldo"))
        f.addRow("Rastreo", casilla("Bloquear cookies de terceros", "cookies3"))
        f.addRow("", casilla("Quitar parámetros de rastreo de los enlaces", "limpiar_params"))
        f.addRow("", casilla("Pedir a los sitios que no me rastreen (DNT/GPC)", "dnt"))
        f.addRow("Datos", casilla("Caché solo en memoria (nada en el disco)", "cache_mem"))
        f.addRow("", casilla("Al cerrar, borrar historial, cookies, caché y sesión", "limpiar_salir"))
        bd = QPushButton("Borrar datos de navegación…")
        bd.clicked.connect(ventana.borrar_datos)
        f.addRow("", bd)

        # Bloqueador
        f = hoja("Bloqueador")
        f.addRow("", casilla("Bloquear anuncios, rastreadores, malware, avisos de cookies "
                             "y ventanas molestas", "bloqueo"))
        self.est = QLabel("Estado: " + ESCUDO.estado)
        self.est.setWordWrap(True)
        f.addRow("", self.est)
        f.addRow("Listas", QLabel("uBlock Origin (filtros, malware, privacidad, cookies, "
                                  "molestias), EasyList, EasyPrivacy, Peter Lowe y EasyList "
                                  "Español.\nSe actualizan solas cada 4 días."))
        ba = QPushButton("Actualizar listas ahora")
        ba.clicked.connect(lambda: (ventana.actualizar_escudo(forzar=True),
                                    self.est.setText("Estado: actualizando…")))
        f.addRow("", ba)
        self.excepciones = QListWidget()
        self.excepciones.addItems(aj["sin_escudo"])
        bq = QPushButton("Volver a bloquear en el sitio elegido")
        bq.clicked.connect(lambda: [self.excepciones.takeItem(self.excepciones.row(i))
                                    for i in self.excepciones.selectedItems()])
        f.addRow("Sitios sin bloqueo", self.excepciones)
        f.addRow("", bq)

        # Permisos
        f = hoja("Permisos")
        self.permisos = QTreeWidget()
        self.permisos.setHeaderLabels(["Sitio", "Permiso", "Decisión"])
        self.permisos.setRootIsDecorated(False)
        self.permisos.setColumnWidth(0, 260)
        self.permisos.setColumnWidth(1, 240)
        for clave, val in sorted(aj["permisos"].items()):
            sitio, tipo = clave.split("|", 1)
            it = QTreeWidgetItem([sitio, Vista.PERMISOS.get(tipo, tipo),
                                  "Permitido" if val else "Bloqueado"])
            it.setData(0, Qt.ItemDataRole.UserRole, clave)
            self.permisos.addTopLevelItem(it)
        bp = QPushButton("Olvidar decisión elegida (volverá a preguntar)")
        bp.clicked.connect(lambda: [self.permisos.takeTopLevelItem(
            self.permisos.indexOfTopLevelItem(i)) for i in self.permisos.selectedItems()])
        f.addRow(self.permisos)
        f.addRow(bp)

        f.addRow("Video protegido", QLabel(
            "Widevine: " + ("instalado (" + escape(WIDEVINE) + ")" if WIDEVINE else
                            "no instalado (se ofrece al entrar a Netflix, Spotify, Disney+…)") +
            "<br>Códecs H.264/AAC: " + {True: "sí", False: "no (usa el motor del sistema con apt)",
                                         None: "revisando…"}[CODECS["h264"]]))
        bw = QPushButton("Instalar la llave Widevine ahora")
        bw.clicked.connect(lambda: (threading.Thread(target=instalar_widevine, daemon=True).start(),
                                    ventana.statusBar().showMessage("Descargando Widevine…", 8000)))
        bw.setEnabled(not WIDEVINE)
        f.addRow("", bw)

        # Contraseñas
        f = hoja("Contraseñas")
        f.addRow("", casilla("Ofrecer guardar contraseñas en la bóveda", "ofrecer_claves"))
        bb = QPushButton("Abrir la bóveda de llaves")
        bb.clicked.connect(ventana.abrir_boveda)
        f.addRow("", bb)
        self.nunca = QListWidget()
        self.nunca.addItems(aj["nunca_guardar"])
        bn = QPushButton("Quitar de la lista")
        bn.clicked.connect(lambda: [self.nunca.takeItem(self.nunca.row(i))
                                    for i in self.nunca.selectedItems()])
        f.addRow("Nunca guardar en", self.nunca)
        f.addRow("", bn)

        # Extensiones
        f = hoja("Extensiones")
        be = QPushButton("Administrar extensiones…")
        be.clicked.connect(ventana.extensiones)
        f.addRow("", QLabel("Instala extensiones de Chrome (.zip, .crx o carpeta)."))
        f.addRow("", be)

        # Acerca de
        f = hoja("Acerca de")
        f.addRow("", QLabel("<h2>%s %s</h2><p>Motor Chromium %s (Qt WebEngine).</p>"
                            "<p>Bloqueador: adblock-rust con listas de uBlock Origin y "
                            "EasyList (licencias GPLv3 / CC BY-SA).</p>"
                            % (APP, VERSION, qWebEngineChromiumVersion())))

        bb = QDialogButtonBox(QDialogButtonBox.StandardButton.Save |
                              QDialogButtonBox.StandardButton.Cancel)
        bb.button(QDialogButtonBox.StandardButton.Save).setText("Guardar")
        bb.button(QDialogButtonBox.StandardButton.Cancel).setText("Cancelar")
        bb.accepted.connect(self._guardar)
        bb.rejected.connect(self.reject)
        raiz.addWidget(bb)

    def _elegir(self):
        d = QFileDialog.getExistingDirectory(self, "Carpeta de descargas", self.carpeta.text())
        if d:
            self.carpeta.setText(d)

    def _predeterminado(self):
        import subprocess
        ok = False
        for cmd in (["xdg-settings", "set", "default-web-browser", "bucanero.desktop"],
                    ["xdg-mime", "default", "bucanero.desktop", "x-scheme-handler/http",
                     "x-scheme-handler/https", "text/html"]):
            try:
                ok = subprocess.run(cmd, timeout=10).returncode == 0
            except Exception:
                ok = False
            if ok:
                break
        QMessageBox.information(self, APP, "Listo: Bucanero es tu navegador predeterminado."
                                if ok else "No se pudo cambiar desde aquí. Ejecuta instalar.sh.")

    def _guardar(self):
        aj = self.v.almacen.ajustes
        for clave, c in self.casillas.items():
            aj[clave] = c.isChecked()
        aj.update(buscador=self.buscador.currentText(),
                  inicio=self.inicio.text().strip() or HOME_URL,
                  carpeta=self.carpeta.text().strip() or aj["carpeta"],
                  doh=self.doh.currentText() if self.doh.currentText() in DOH else "no",
                  sin_escudo=[self.excepciones.item(i).text()
                              for i in range(self.excepciones.count())],
                  nunca_guardar=[self.nunca.item(i).text() for i in range(self.nunca.count())],
                  permisos={self.permisos.topLevelItem(i).data(0, Qt.ItemDataRole.UserRole):
                            aj["permisos"][self.permisos.topLevelItem(i).data(
                                0, Qt.ItemDataRole.UserRole)]
                            for i in range(self.permisos.topLevelItemCount())})
        self.v.almacen.guardar_ajustes()
        for w in VENTANAS:
            w.aplicar_ajustes()
        self.accept()


class DialogoBorrar(QDialog):
    def __init__(self, ventana):
        super().__init__(ventana)
        self.v = ventana
        self.setWindowTitle("Borrar datos de navegación")
        f = QFormLayout(self)
        self.rango = QComboBox()
        self.rango.addItems(["Última hora", "Últimas 24 horas", "Últimos 7 días",
                             "Últimas 4 semanas", "Desde siempre"])
        self.rango.setCurrentIndex(4)
        self.hist = QCheckBox("Historial")
        self.cook = QCheckBox("Cookies y datos de sitios (te cierra las sesiones)")
        self.cache = QCheckBox("Imágenes y archivos en caché")
        self.desc = QCheckBox("Lista de descargas (los archivos no se borran)")
        self.perm = QCheckBox("Permisos de sitios")
        for c in (self.hist, self.cache, self.desc):
            c.setChecked(True)
        f.addRow("Intervalo", self.rango)
        for c in (self.hist, self.cook, self.cache, self.desc, self.perm):
            f.addRow("", c)
        bb = QDialogButtonBox()
        bb.addButton("Borrar datos", QDialogButtonBox.ButtonRole.AcceptRole)
        bb.addButton("Cancelar", QDialogButtonBox.ButtonRole.RejectRole)
        bb.accepted.connect(self._borrar)
        bb.rejected.connect(self.reject)
        f.addRow(bb)

    def _borrar(self):
        a = self.v.almacen
        desde = [time.time() - x for x in (3600, 86400, 7 * 86400, 28 * 86400)] + [0]
        desde = desde[self.rango.currentIndex()]
        if self.hist.isChecked():
            a.borrar_bitacora(desde)
        if self.cook.isChecked():
            self.v.perfil.cookieStore().deleteAllCookies()
            if hasattr(self.v.perfil, "clearAllVisitedLinks"):
                self.v.perfil.clearAllVisitedLinks()
        if self.cache.isChecked():
            self.v.perfil.clearHttpCache()
        if self.desc.isChecked():
            a.botin = []
            a.guardar_botin()
            self.v.p_botin.lista.clear()
        if self.perm.isChecked():
            a.ajustes["permisos"] = {}
            a.guardar_ajustes()
        self.v.statusBar().showMessage("Datos de navegación borrados", 5000)
        self.accept()


class DialogoExtensiones(QDialog):
    def __init__(self, ventana):
        super().__init__(ventana)
        self.v = ventana
        self.gestor = ventana.perfil.extensionManager() if hasattr(
            ventana.perfil, "extensionManager") else None
        self.setWindowTitle("Extensiones")
        self.resize(620, 420)
        lay = QVBoxLayout(self)
        lay.addWidget(QLabel("Extensiones de Chrome (función nueva del motor: muchas "
                             "funcionan, algunas no)."))
        self.lista = QTreeWidget()
        self.lista.setHeaderLabels(["Extensión", "Estado"])
        self.lista.setRootIsDecorated(False)
        self.lista.setColumnWidth(0, 380)
        lay.addWidget(self.lista)
        fila = QHBoxLayout()
        for texto, fn in (("Instalar desde archivo…", self.instalar_archivo),
                          ("Cargar carpeta…", self.cargar_carpeta),
                          ("Abrir", self.abrir), ("Activar / desactivar", self.alternar),
                          ("Quitar", self.quitar)):
            b = QPushButton(texto)
            b.clicked.connect(lambda _=False, fn=fn: fn())
            fila.addWidget(b)
        lay.addLayout(fila)
        self.aviso = QLabel("")
        self.aviso.setWordWrap(True)
        lay.addWidget(self.aviso)
        if self.gestor is None:
            self.aviso.setText("Este motor no admite extensiones. Actualízalo con instalar.sh.")
        else:
            for sen in ("installFinished", "loadFinished", "uninstallFinished", "unloadFinished"):
                getattr(self.gestor, sen).connect(lambda *_: self.cargar())
        self.cargar()

    def cargar(self):
        self.lista.clear()
        if not self.gestor:
            return
        for e in self.gestor.extensions():
            estado = "Activa" if e.isEnabled() else "Desactivada"
            if e.error():
                estado = "Error: " + e.error()
            it = QTreeWidgetItem([e.name() or e.id(), estado])
            it.setToolTip(0, e.description())
            it.setData(0, Qt.ItemDataRole.UserRole, e.id())
            self.lista.addTopLevelItem(it)

    def _actual(self):
        it = self.lista.currentItem()
        if not it or not self.gestor:
            return None
        return next((e for e in self.gestor.extensions()
                     if e.id() == it.data(0, Qt.ItemDataRole.UserRole)), None)

    def instalar_archivo(self):
        if not self.gestor:
            return
        ruta, _ = QFileDialog.getOpenFileName(self, "Instalar extensión", str(Path.home()),
                                              "Extensiones (*.zip *.crx)")
        if ruta:
            self.gestor.installExtension(ruta)
            self.aviso.setText("Instalando…")

    def cargar_carpeta(self):
        if not self.gestor:
            return
        d = QFileDialog.getExistingDirectory(self, "Carpeta de la extensión", str(Path.home()))
        if d:
            self.gestor.loadExtension(d)

    def abrir(self):
        e = self._actual()
        if e and e.actionPopupUrl().isValid():
            self.v.nueva_vela(e.actionPopupUrl())
        elif e:
            self.aviso.setText("Esta extensión no tiene ventana propia.")

    def alternar(self):
        e = self._actual()
        if e:
            self.gestor.setExtensionEnabled(e, not e.isEnabled())
            self.cargar()

    def quitar(self):
        e = self._actual()
        if e:
            (self.gestor.uninstallExtension if e.isInstalled() else self.gestor.unloadExtension)(e)


class DialogoLlave(QDialog):
    def __init__(self, padre, sitio=""):
        super().__init__(padre)
        self.setWindowTitle("Nueva llave")
        self.setMinimumWidth(430)
        f = QFormLayout(self)
        self.sitio = QLineEdit(sitio)
        self.sitio.setPlaceholderText("ejemplo.com")
        self.usuario = QLineEdit()
        self.clave = QLineEdit()
        self.clave.setEchoMode(QLineEdit.EchoMode.Password)
        ver = QPushButton("Ver")
        ver.setCheckable(True)
        ver.toggled.connect(lambda v: self.clave.setEchoMode(
            QLineEdit.EchoMode.Normal if v else QLineEdit.EchoMode.Password))
        gen = QPushButton("Generar segura")
        gen.clicked.connect(lambda: (self.clave.setText(generar_clave()), ver.setChecked(True)))
        h = QHBoxLayout()
        for w in (self.clave, ver, gen):
            h.addWidget(w)
        f.addRow("Sitio", self.sitio)
        f.addRow("Usuario", self.usuario)
        f.addRow("Contraseña", h)
        bb = QDialogButtonBox(QDialogButtonBox.StandardButton.Save |
                              QDialogButtonBox.StandardButton.Cancel)
        bb.button(QDialogButtonBox.StandardButton.Save).setText("Guardar")
        bb.button(QDialogButtonBox.StandardButton.Cancel).setText("Cancelar")
        bb.accepted.connect(self.accept)
        bb.rejected.connect(self.reject)
        f.addRow(bb)


def sitio_coincide(host, sitio):
    host, sitio = host.lower(), sitio.lower()
    return host == sitio or host.endswith("." + sitio) or sitio.endswith("." + host)


def rellenar_en(vista, e, avisar):
    """Pone usuario y contraseña en la pagina, solo si es el sitio correcto y es HTTPS."""
    u = vista.url()
    host = u.host().lower()
    if not sitio_coincide(host, e["sitio"]):
        avisar("No se rellena: esta página es «%s», no «%s»." % (host or "interna", e["sitio"]))
        return
    if u.scheme() != "https" and not es_local(host):
        avisar("No se rellena: la conexión de esta página no es segura.")
        return
    js = """(function(u,p){var pw=[...document.querySelectorAll('input[type=password]')]
.find(x=>x.offsetParent!==null)||document.querySelector('input[type=password]');
if(!pw)return false;var f=pw.form||document;
var cs=[...f.querySelectorAll('input[type=email],input[type=text],input[type=tel],input:not([type])')]
.filter(x=>x.compareDocumentPosition(pw)&Node.DOCUMENT_POSITION_FOLLOWING);
var us=cs.length?cs[cs.length-1]:null;
var d=Object.getOwnPropertyDescriptor(HTMLInputElement.prototype,'value').set;
function pon(e,v){e.focus();d.call(e,v);e.dispatchEvent(new Event('input',{bubbles:true}));
e.dispatchEvent(new Event('change',{bubbles:true}));}
if(us&&u)pon(us,u);pon(pw,p);return true;})(%s,%s)""" % (
        json.dumps(e["usuario"]), json.dumps(e["clave"]))
    vista.page().runJavaScript(js, QWebEngineScript.ScriptWorldId.ApplicationWorld,
                               lambda ok: avisar("Listo: datos puestos en la página." if ok
                                                 else "Esta página no tiene campo de contraseña."))


class DialogoBoveda(QDialog):
    def __init__(self, ventana):
        super().__init__(ventana)
        self.v = ventana
        self.setWindowTitle("Bóveda de llaves (cifrada)")
        self.resize(560, 420)
        lay = QVBoxLayout(self)
        lay.addWidget(QLabel("Cifrado AES-256. Se bloquea sola a los 5 minutos."))
        self.arbol = QTreeWidget()
        self.arbol.setHeaderLabels(["Sitio", "Usuario"])
        self.arbol.setRootIsDecorated(False)
        self.arbol.setColumnWidth(0, 260)
        lay.addWidget(self.arbol)
        fila = QHBoxLayout()
        for texto, fn in (("Agregar", self.agregar),
                          ("Copiar usuario", lambda: self.copiar("usuario")),
                          ("Copiar contraseña", lambda: self.copiar("clave")),
                          ("Rellenar en la página", self.rellenar),
                          ("Eliminar", self.eliminar),
                          ("Bloquear", self.bloquear)):
            b = QPushButton(texto)
            b.clicked.connect(lambda _=False, fn=fn: fn())
            fila.addWidget(b)
        lay.addLayout(fila)
        self.aviso = QLabel("")
        lay.addWidget(self.aviso)
        self.cargar()

    def cargar(self):
        self.arbol.clear()
        for i, e in enumerate(BOVEDA.datos):
            it = QTreeWidgetItem([e["sitio"], e["usuario"]])
            it.setData(0, Qt.ItemDataRole.UserRole, i)
            self.arbol.addTopLevelItem(it)

    def _sel(self):
        it = self.arbol.currentItem()
        if it is None or not BOVEDA.abierta():
            return None
        return BOVEDA.datos[it.data(0, Qt.ItemDataRole.UserRole)]

    def agregar(self):
        host = self.v.vista().url().host() if self.v.vista() else ""
        d = DialogoLlave(self, host)
        if d.exec() and d.sitio.text().strip() and d.clave.text():
            BOVEDA.datos.append({"sitio": d.sitio.text().strip().lower(),
                                 "usuario": d.usuario.text(),
                                 "clave": d.clave.text()})
            BOVEDA.guardar()
            self.cargar()

    def copiar(self, campo):
        e = self._sel()
        if not e:
            return
        cb, valor = QApplication.clipboard(), e[campo]
        cb.setText(valor)
        if campo == "clave":  # no dejarla olvidada en el portapapeles
            QTimer.singleShot(20000, lambda: cb.clear() if cb.text() == valor else None)
            self.aviso.setText("Contraseña copiada. Se borra del portapapeles en 20 s.")
        else:
            self.aviso.setText("Usuario copiado.")

    def rellenar(self):
        e = self._sel()
        if e:
            rellenar_en(self.v.vista(), e, self.aviso.setText)

    def eliminar(self):
        e = self._sel()
        if e and QMessageBox.question(self, APP, "¿Eliminar la llave de %s?"
                                      % e["sitio"]) == QMessageBox.StandardButton.Yes:
            BOVEDA.datos.remove(e)
            BOVEDA.guardar()
            self.cargar()

    def bloquear(self):
        BOVEDA.cerrar()
        self.accept()


# ───────────────────────────── ventana principal ─────────────────────────────
VENTANAS = []
ALMACEN = None
ESCUDO = None
BOVEDA = None
RELOJ_BOVEDA = None
PERFIL_NORMAL = None


def crear_perfil(privado, parent):
    aj = ALMACEN.ajustes
    if privado:
        perfil = QWebEngineProfile(parent)  # sin nombre = nada toca el disco
    else:
        perfil = QWebEngineProfile("bucanero", parent)
        perfil.setPersistentStoragePath(str(ALMACEN.dir / "perfil"))
        perfil.setCachePath(str(ALMACEN.dir / "cache"))
        perfil.setPersistentCookiesPolicy(
            QWebEngineProfile.PersistentCookiesPolicy.AllowPersistentCookies)
        if aj["cache_mem"]:  # la cache vive en RAM y muere al cerrar
            perfil.setHttpCacheType(QWebEngineProfile.HttpCacheType.MemoryHttpCache)
    if hasattr(perfil, "setPersistentPermissionsPolicy"):  # camara, micro, ubicacion:
        perfil.setPersistentPermissionsPolicy(             # se pregunta siempre
            QWebEngineProfile.PersistentPermissionsPolicy.AskEveryTime)
    s, A = perfil.settings(), QWebEngineSettings.WebAttribute
    for nombre, valor in (
            ("WebRTCPublicInterfacesOnly", True),      # no filtra tu IP local
            ("HyperlinkAuditingEnabled", False),       # sin "pings" de rastreo
            ("AllowRunningInsecureContent", False),    # nada http dentro de https
            ("AllowGeolocationOnInsecureOrigins", False),
            ("JavascriptCanAccessClipboard", False),   # no leen tu portapapeles
            ("JavascriptCanPaste", False),
            ("LocalContentCanAccessRemoteUrls", False),
            ("LocalContentCanAccessFileUrls", False),
            ("DnsPrefetchEnabled", False),             # no delata enlaces sin abrir
            ("PlaybackRequiresUserGesture", True),
            ("NavigateOnDropEnabled", False),
            ("ReadingFromCanvasEnabled", True)):
        if hasattr(A, nombre):
            s.setAttribute(getattr(A, nombre), valor)
    if hasattr(A, "ForceDarkMode"):
        s.setAttribute(A.ForceDarkMode, bool(aj["oscuro"]))
    vigia = Vigia(ALMACEN, perfil)
    perfil.setUrlRequestInterceptor(vigia)
    perfil.vigia = vigia

    def filtro(peticion):  # cookies de terceros = rastreo entre sitios
        if ALMACEN.ajustes["cookies3"] and peticion.thirdParty:
            vigia.cookies += 1
            return False
        return True
    perfil.cookieStore().setCookieFilter(filtro)
    perfil.filtro = filtro
    esquema = Esquema(ALMACEN, privado, perfil)
    esquema.vigia = vigia
    perfil.installUrlSchemeHandler(b"bucanero", esquema)
    perfil.esquema = esquema
    perfil.setHttpAcceptLanguage("es-419,es;q=0.9,en;q=0.7")
    dic = os.environ.get("QTWEBENGINE_DICTIONARIES_PATH", "")
    idiomas = sorted({p.stem for p in Path(dic).glob("*.bdic")}) if dic else []
    if idiomas:
        perfil.setSpellCheckEnabled(True)
        perfil.setSpellCheckLanguages([i for i in idiomas if i.startswith("es")] or idiomas)
    mayor = (qWebEngineChromiumVersion() or "").split(".")[0]
    if mayor.isdigit():  # se presenta como Chrome comun: maxima compatibilidad
        perfil.setHttpUserAgent(
            "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like "
            "Gecko) Chrome/%s.0.0.0 Safari/537.36" % mayor)

    def aviso(n):  # notificaciones de los sitios
        if VENTANAS:
            VENTANAS[0].statusBar().showMessage(
                "%s: %s" % (n.title(), n.message()), 9000)
        n.show()
    perfil.setNotificationPresenter(aviso)
    perfil.aviso = aviso
    return perfil


def abrir_ventana(privado=False, urls=None):
    v = Ventana(privado, urls)
    VENTANAS.append(v)
    v.show()
    return v


class Ventana(QMainWindow):
    def __init__(self, privado=False, urls=None):
        super().__init__()
        global PERFIL_NORMAL
        self.privado, self.almacen = privado, ALMACEN
        self.cerradas, self.dev = [], None
        self.bloqueadas = 0
        if privado:
            self.perfil = crear_perfil(True, self)
        else:
            if PERFIL_NORMAL is None:
                PERFIL_NORMAL = crear_perfil(False, QApplication.instance())
            self.perfil = PERFIL_NORMAL
        self.perfil.downloadRequested.connect(self.descarga)
        self.setWindowTitle(APP + (" — Privado" if privado else ""))
        self.resize(1280, 820)
        self.setStyleSheet(estilo(privado))

        # velas (pestañas)
        self.velas = QTabWidget(documentMode=True, movable=True, tabsClosable=True)
        self.velas.setElideMode(Qt.TextElideMode.ElideRight)
        self.velas.tabBar().setExpanding(False)
        self.velas.tabCloseRequested.connect(self.cerrar_vela)
        self.velas.currentChanged.connect(self.cambio_vela)
        self.velas.tabBar().setContextMenuPolicy(Qt.ContextMenuPolicy.CustomContextMenu)
        self.velas.tabBar().customContextMenuRequested.connect(self.menu_vela)
        self.velas.tabBarDoubleClicked.connect(lambda i: self.nueva_vela() if i < 0 else None)
        self.velas.tabBar().installEventFilter(self)
        mas = QToolButton(icon=icono("mas"), toolTip="Pestaña nueva (Ctrl+T)")
        mas.setObjectName("mas")
        mas.clicked.connect(lambda: self.nueva_vela())
        self.velas.setCornerWidget(mas, Qt.Corner.TopRightCorner)

        # barra de busqueda en pagina
        self.busca = QWidget(objectName="busca")
        hb = QHBoxLayout(self.busca)
        hb.setContentsMargins(10, 4, 10, 4)
        self.busca_txt = QLineEdit(placeholderText="Buscar en esta página…")
        self.busca_txt.textChanged.connect(lambda: self.buscar_en_pagina())
        self.busca_txt.returnPressed.connect(lambda: self.buscar_en_pagina())
        self.busca_n = QLabel("")
        ant = QPushButton("Anterior")
        sig = QPushButton("Siguiente")
        cer = QToolButton(icon=icono("cerrar"))
        ant.clicked.connect(lambda: self.buscar_en_pagina(atras=True))
        sig.clicked.connect(lambda: self.buscar_en_pagina())
        cer.clicked.connect(self.cerrar_busqueda)
        for w in (self.busca_txt, self.busca_n, ant, sig, cer):
            hb.addWidget(w)
        self.busca.hide()

        centro = QWidget()
        vl = QVBoxLayout(centro)
        vl.setContentsMargins(0, 0, 0, 0)
        vl.setSpacing(0)
        self.progreso = QProgressBar(objectName="progreso", textVisible=False)
        self.progreso.setFixedHeight(3)
        vl.addWidget(self.progreso)
        self.aviso = QWidget(objectName="busca")
        ha = QHBoxLayout(self.aviso)
        ha.setContentsMargins(12, 6, 12, 6)
        self.aviso_txt = QLabel()
        self.aviso_txt.setWordWrap(True)
        ha.addWidget(self.aviso_txt, 1)
        self.aviso_botones = []
        for _ in range(3):
            b = QPushButton()
            ha.addWidget(b)
            self.aviso_botones.append(b)
        self.aviso.hide()
        vl.addWidget(self.aviso)
        vl.addWidget(self.velas)
        vl.addWidget(self.busca)
        self.setCentralWidget(centro)

        self._barra()
        self._paneles()
        self._atajos()

        self.zoom_lbl = QLabel("100%")
        self.caniones = QLabel()
        self.statusBar().addPermanentWidget(self.caniones)
        self.statusBar().addPermanentWidget(self.zoom_lbl)
        self.reloj = QTimer(self, interval=1500)
        self.reloj.timeout.connect(self._pulso)
        self.reloj.start()
        self.refrescar_mapas()

        for u in (urls or [self.almacen.ajustes["inicio"]]):
            self.nueva_vela(QUrl.fromUserInput(u) if "://" not in u else QUrl(u))

    # ── construccion ──
    def _accion(self, ic, texto, fn, atajo=None):
        a = QAction(icono(ic), texto, self)
        a.setToolTip(texto + (" (%s)" % atajo if atajo else ""))
        a.triggered.connect(lambda _=False: fn())
        if atajo:
            a.setShortcut(QKeySequence(atajo))
        return a

    def _barra(self):
        tb = QToolBar("Navegación", movable=False, objectName="nav")
        tb.setIconSize(QSize(22, 22))
        self.addToolBar(tb)
        self.tb = tb
        self.a_atras = self._accion("atras", "Atrás", lambda: self.vista().back(), "Alt+Left")
        self.a_adel = self._accion("adelante", "Adelante", lambda: self.vista().forward(), "Alt+Right")
        self.a_rec = self._accion("recargar", "Recargar", self.recargar_o_parar, "Ctrl+R")
        self.a_inicio = self._accion("ancla", "Inicio",
                                     lambda: self.ir(self.almacen.ajustes["inicio"]), "Alt+Home")
        for a in (self.a_atras, self.a_adel, self.a_rec, self.a_inicio):
            tb.addAction(a)

        self.url = QLineEdit(objectName="url", clearButtonEnabled=True)
        self.url.setPlaceholderText("Busca o escribe una dirección…")
        self.url.returnPressed.connect(self.zarpar)
        self.a_seg = self.url.addAction(icono("bucanero", MADERA),
                                        QLineEdit.ActionPosition.LeadingPosition)
        self.a_seg.triggered.connect(self.info_sitio)
        self.a_estrella = self.url.addAction(icono("estrella", MADERA),
                                             QLineEdit.ActionPosition.TrailingPosition)
        self.a_estrella.setToolTip("Guardar marcador (Ctrl+D)")
        self.a_estrella.triggered.connect(self.alternar_mapa)
        self.a_llave = self.url.addAction(icono("llave", MADERA),
                                          QLineEdit.ActionPosition.TrailingPosition)
        self.a_llave.setToolTip("Rellenar usuario y contraseña desde la bóveda")
        self.a_llave.triggered.connect(self.rellenar_login)
        self.a_llave.setVisible(False)
        self.modelo = QStringListModel(self)
        comp = QCompleter(self.modelo, self)
        comp.setCaseSensitivity(Qt.CaseSensitivity.CaseInsensitive)
        comp.setFilterMode(Qt.MatchFlag.MatchContains)
        comp.setMaxVisibleItems(8)
        self.url.setCompleter(comp)
        tb.addWidget(self.url)
        self.b_escudo = QToolButton(icon=icono("escudo"), toolTip="Bloqueador de anuncios")
        self.b_escudo.setToolButtonStyle(Qt.ToolButtonStyle.ToolButtonTextBesideIcon)
        self.b_escudo.setObjectName("escudo")
        self.b_escudo.setPopupMode(QToolButton.ToolButtonPopupMode.InstantPopup)
        self.m_escudo = QMenu(self)
        self.m_escudo.aboutToShow.connect(self.menu_escudo)
        self.b_escudo.setMenu(self.m_escudo)
        tb.addWidget(self.b_escudo)

        tb.addAction(self._accion("mapa", "Marcadores",
                                  lambda: self.panel(2), "Ctrl+Shift+O"))
        tb.addAction(self._accion("bitacora", "Historial",
                                  lambda: self.panel(0), "Ctrl+H"))
        tb.addAction(self._accion("botin", "Descargas",
                                  lambda: self.panel(1), "Ctrl+J"))

        menu = QMenu(self)
        menu.addAction(self._accion("mas", "Pestaña nueva", self.nueva_vela, "Ctrl+T"))
        menu.addAction(self._accion("timon", "Ventana nueva", abrir_ventana, "Ctrl+N"))
        menu.addAction(self._accion("fantasma", "Ventana privada",
                                    lambda: abrir_ventana(True), "Ctrl+Shift+N"))
        menu.addAction(self._accion("recargar", "Reabrir pestaña cerrada",
                                    self.reabrir, "Ctrl+Shift+T"))
        menu.addSeparator()
        menu.addAction(self._accion("bitacora", "Historial", lambda: self.panel(0), "Ctrl+H"))
        menu.addAction(self._accion("botin", "Descargas", lambda: self.panel(1), "Ctrl+J"))
        menu.addAction(self._accion("mapa", "Marcadores", lambda: self.panel(2), "Ctrl+Shift+O"))
        menu.addAction(self._accion("candado", "Contraseñas (bóveda)",
                                    self.abrir_boveda, "Ctrl+Shift+L"))
        menu.addAction(self._accion("timon", "Extensiones", self.extensiones))
        menu.addSeparator()
        menu.addAction(self._accion("bucanero", "Buscar en la página", self.abrir_busqueda, "Ctrl+F"))
        menu.addAction(self._accion("bitacora", "Traducir página al español", self.traducir))
        menu.addAction(self._accion("bitacora", "Modo lectura", self.modo_lectura, "F9"))
        self.a_oscuro = QAction("Modo oscuro en páginas", self, checkable=True,
                                checked=self.almacen.ajustes["oscuro"])
        self.a_oscuro.toggled.connect(self._oscuro)
        menu.addAction(self.a_oscuro)
        zm = menu.addMenu("Zoom")
        zm.addAction(self._accion("mas", "Acercar", lambda: self.zoom(+0.1), "Ctrl++"))
        zm.addAction(self._accion("cerrar", "Alejar", lambda: self.zoom(-0.1), "Ctrl+-"))
        zm.addAction(self._accion("bucanero", "Tamaño normal", lambda: self.zoom(0), "Ctrl+0"))
        menu.addAction(self._accion("timon", "Pantalla completa", self.pantalla_completa, "F11"))
        menu.addSeparator()
        menu.addAction(self._accion("bitacora", "Imprimir…", self.imprimir, "Ctrl+P"))
        menu.addAction(self._accion("bitacora", "Guardar como PDF…", self.imprimir_pdf))
        menu.addAction(self._accion("botin", "Guardar página como…", self.guardar_pagina, "Ctrl+S"))
        menu.addAction(self._accion("bucanero", "Captura de pantalla", self.captura, "Ctrl+Shift+S"))
        menu.addAction(self._accion("mapa", "Abrir archivo…", self.abrir_archivo, "Ctrl+O"))
        mas = menu.addMenu("Más herramientas")
        mas.addAction(self._accion("bitacora", "Ver código fuente", self.ver_fuente, "Ctrl+U"))
        mas.addAction(self._accion("timon", "Herramientas de desarrollo", self.herramientas, "F12"))
        mas.addAction(self._accion("mapa", "Importar marcadores (Chrome/Firefox)…",
                                   self.importar_marcadores))
        mas.addAction(self._accion("mapa", "Exportar marcadores…", self.exportar_marcadores))
        mas.addAction(self._accion("escudo", "Seguridad de este sitio", self.info_sitio))
        menu.addSeparator()
        menu.addAction(self._accion("cerrar", "Borrar datos de navegación…",
                                    self.borrar_datos, "Ctrl+Shift+Del"))
        self.a_barra = QAction("Mostrar barra de marcadores", self, checkable=True,
                               checked=self.almacen.ajustes["barra_mapas"])
        self.a_barra.setShortcut(QKeySequence("Ctrl+Shift+B"))
        self.a_barra.toggled.connect(self._ver_barra)
        menu.addAction(self.a_barra)
        menu.addAction(self._accion("timon", "Configuración", self.ajustes, "Ctrl+,"))
        menu.addAction(self._accion("ancla", "Acerca de", self.acerca))
        menu.addAction(self._accion("cerrar", "Salir", QApplication.closeAllWindows, "Ctrl+Q"))
        for sub in (zm, mas):
            self.addActions(sub.actions())
        self.addActions(menu.actions())
        bm = QToolButton(icon=icono("menu"), toolTip="Menú")
        bm.setMenu(menu)
        bm.setPopupMode(QToolButton.ToolButtonPopupMode.InstantPopup)
        tb.addWidget(bm)

        for b in tb.findChildren(QToolButton):
            b.setFocusPolicy(Qt.FocusPolicy.NoFocus)
        self.addToolBarBreak()
        self.barra_mapas = QToolBar("Mapas", movable=False, objectName="mapas")
        self.barra_mapas.setIconSize(QSize(14, 14))
        self.barra_mapas.setToolButtonStyle(Qt.ToolButtonStyle.ToolButtonTextBesideIcon)
        self.addToolBar(self.barra_mapas)
        self.barra_mapas.setVisible(self.almacen.ajustes["barra_mapas"])

    def _paneles(self):
        self.p_bitacora = PanelBitacora(self)
        self.p_botin = PanelBotin(self)
        self.p_mapas = PanelMapas(self)
        self.tabs_panel = QTabWidget(objectName="panel", documentMode=True)
        self.tabs_panel.addTab(self.p_bitacora, icono("bitacora"), "Historial")
        self.tabs_panel.addTab(self.p_botin, icono("botin"), "Descargas")
        self.tabs_panel.addTab(self.p_mapas, icono("mapa"), "Marcadores")
        self.dock = QDockWidget("Panel", self)
        self.dock.setWidget(self.tabs_panel)
        self.dock.setMinimumWidth(380)
        self.dock.setAllowedAreas(Qt.DockWidgetArea.RightDockWidgetArea |
                                  Qt.DockWidgetArea.LeftDockWidgetArea)
        self.addDockWidget(Qt.DockWidgetArea.RightDockWidgetArea, self.dock)
        self.dock.hide()

    def _atajos(self):
        for sec, fn in (("Ctrl+W", lambda: self.cerrar_vela(self.velas.currentIndex())),
                        ("Ctrl+L", self.enfocar_url), ("F6", self.enfocar_url),
                        ("F5", lambda: self.vista().reload()),
                        ("Ctrl+Shift+R", lambda: self.vista().triggerPageAction(
                            QWebEnginePage.WebAction.ReloadAndBypassCache)),
                        ("Ctrl+D", self.alternar_mapa),
                        ("Ctrl+=", lambda: self.zoom(+0.1)),
                        ("Ctrl+Tab", lambda: self.girar(+1)),
                        ("Ctrl+Shift+Tab", lambda: self.girar(-1)),
                        ("Escape", self.escape)):
            QShortcut(QKeySequence(sec), self, activated=fn)
        for n in range(1, 9):
            QShortcut(QKeySequence("Ctrl+%d" % n), self,
                      activated=lambda n=n: self.velas.setCurrentIndex(n - 1))

    # ── velas ──
    def vista(self):
        return self.velas.currentWidget()

    def nueva_vela(self, url=None, fondo=False, cargar=True):
        v = Vista(self)
        i = self.velas.addTab(v, icono("timon"), "Pestaña nueva")
        v.titleChanged.connect(lambda t, v=v: self._titulo(v, t))
        v.iconChanged.connect(lambda ic, v=v: self._icono(v, ic))
        v.urlChanged.connect(lambda u, v=v: self._url(v, u))
        v.loadProgress.connect(lambda p, v=v: self._progreso(v, p))
        v.loadFinished.connect(lambda ok, v=v: self._cargada(v, ok))
        if url is not None:
            v.setUrl(url if isinstance(url, QUrl) else QUrl(url))
        elif cargar:
            v.setUrl(QUrl(HOME_URL))
        if not fondo:
            self.velas.setCurrentIndex(i)
            if url is None and cargar:
                QTimer.singleShot(0, self.enfocar_url)
        return v

    def cerrar_vela(self, i):
        v = self.velas.widget(i)
        if v is None:
            return
        if v.fijada and self.sender() is not None and isinstance(self.sender(), QShortcut):
            return
        if v.url().scheme() != "bucanero":
            self.cerradas.append(v.url())
        if self.velas.count() == 1:
            self.close()
            return
        self.velas.removeTab(i)
        v.deleteLater()

    def reabrir(self):
        if self.cerradas:
            self.nueva_vela(self.cerradas.pop())

    def girar(self, d):
        n = self.velas.count()
        self.velas.setCurrentIndex((self.velas.currentIndex() + d) % n)

    def menu_vela(self, pos):
        i = self.velas.tabBar().tabAt(pos)
        if i < 0:
            return
        v = self.velas.widget(i)
        m = QMenu(self)
        m.addAction("Pestaña nueva a la derecha", lambda: self._nueva_en(i + 1))
        m.addSeparator()
        m.addAction("Recargar", v.reload)
        m.addAction("Duplicar", lambda: self.nueva_vela(v.url()))
        m.addAction("Desfijar" if v.fijada else "Fijar", lambda: self.fijar(v))
        silencio = v.page().isAudioMuted()
        m.addAction("Activar sonido del sitio" if silencio else "Silenciar sitio",
                    lambda: v.page().setAudioMuted(not silencio))
        m.addAction("Mover a ventana nueva", lambda: self._mover_a_ventana(v))
        m.addSeparator()
        m.addAction("Cerrar", lambda: self.cerrar_vela(self.velas.indexOf(v)))
        m.addAction("Cerrar las demás", lambda: self._cerrar_otras(v))
        m.addAction("Cerrar las de la derecha", lambda: self._cerrar_derecha(v))
        m.addAction("Reabrir pestaña cerrada", self.reabrir)
        m.exec(self.velas.tabBar().mapToGlobal(pos))

    def _nueva_en(self, pos):
        v = self.nueva_vela()
        self.velas.tabBar().moveTab(self.velas.indexOf(v), min(pos, self.velas.count() - 1))

    def _mover_a_ventana(self, v):
        u = v.url().toString()
        self.cerrar_vela(self.velas.indexOf(v))
        abrir_ventana(self.privado, [u])

    def _cerrar_derecha(self, v):
        for j in reversed(range(self.velas.indexOf(v) + 1, self.velas.count())):
            self.cerrar_vela(j)

    def fijar(self, v):
        v.fijada = not v.fijada
        i = self.velas.indexOf(v)
        fijas = sum(1 for j in range(self.velas.count()) if self.velas.widget(j).fijada
                    and self.velas.widget(j) is not v)
        self.velas.tabBar().moveTab(i, fijas if v.fijada else max(fijas, 0))
        i = self.velas.indexOf(v)
        boton = self.velas.tabBar().tabButton(i, self.velas.tabBar().ButtonPosition.RightSide)
        if boton:
            boton.setVisible(not v.fijada)
        self._titulo(v, v.title())

    def eventFilter(self, obj, ev):
        from PyQt6.QtCore import QEvent
        if obj is self.velas.tabBar() and ev.type() == QEvent.Type.MouseButtonRelease \
                and ev.button() == Qt.MouseButton.MiddleButton:
            i = obj.tabAt(ev.position().toPoint())
            if i >= 0:
                self.cerrar_vela(i)
                return True
        return super().eventFilter(obj, ev)

    def _icono_audio(self, v):
        i = self.velas.indexOf(v)
        if i < 0:
            return
        p = v.page()
        if p.isAudioMuted():
            self.velas.setTabToolTip(i, v.title() + " (silenciada)")
            self.velas.setTabText(i, ("🔇 " if not v.fijada else "🔇") +
                                  ("" if v.fijada else (v.title()[:24] or "Pestaña nueva")))
        elif p.recentlyAudible():
            self.velas.setTabText(i, ("🔊 " if not v.fijada else "🔊") +
                                  ("" if v.fijada else (v.title()[:24] or "Pestaña nueva")))
        else:
            self._titulo(v, v.title())

    def _cerrar_otras(self, v):
        for j in reversed(range(self.velas.count())):
            if self.velas.widget(j) is not v:
                self.cerrar_vela(j)

    def _titulo(self, v, t):
        i = self.velas.indexOf(v)
        if i >= 0:
            p = v.page()
            marca = "💤 " if v.dormida else ("🔇 " if p.isAudioMuted() else ("🔊 " if p.recentlyAudible() else ""))
            self.velas.setTabText(i, marca.strip() if v.fijada else
                                  marca + (t[:28] or "Pestaña nueva"))
            self.velas.setTabToolTip(i, t)
        if v is self.vista():
            self.setWindowTitle("%s — %s%s" % (t, APP, " (privado)" if self.privado else ""))

    def _icono(self, v, ic):
        i = self.velas.indexOf(v)
        if i >= 0:
            self.velas.setTabIcon(i, ic if not ic.isNull() else icono("timon"))

    def _url(self, v, u):
        v.hay_login = False
        if not self.privado:
            revisar_drm(self, u)
        if v is self.vista():
            self.pintar_url(u)

    def _progreso(self, v, p):
        if v is self.vista():
            self.progreso.setValue(p if p < 100 else 0)
            self.a_rec.setIcon(icono("parar" if p < 100 else "recargar"))
            self.cargando = p < 100

    def _cargada(self, v, ok):
        u = v.url()
        vig, host = self.perfil.vigia, v.url().host().lower()
        if ok and u.scheme() == "https":
            vig.https_ok.add(host)
        elif (not ok and u.scheme() == "https" and host in vig.subidos
              and host not in vig.https_ok and host not in vig.exentos):
            vig.subidos.discard(host)
            if self.almacen.ajustes["https_estricto"]:
                v.setHtml(
                    "<title>Sitio bloqueado</title><body style='background:#0b1d2a;color:#ead9b0;font-family:serif;"
                    "padding:60px'><h1 style='color:#d9a441'>Sitio bloqueado</h1>"
                    "<p><b>%s</b> no ofrece conexión cifrada (HTTPS).</p><p>Con el modo "
                    "estricto activado, Bucanero no abre sitios sin cifrar, para que "
                    "nunca escribas datos de pago o contraseñas donde otros puedan "
                    "leerlos.</p><p>Si confías en él, desactiva el modo estricto en "
                    "Menú &gt; Configuración.</p></body>" % escape(host),
                    QUrl("bucanero://bloqueado"))
                return
            r = QMessageBox.warning(
                self, "Sitio sin conexión segura",
                "%s no respondió por HTTPS.\n\nSi continúas, lo que escribas ahí "
                "(contraseñas, tarjetas) puede ser leído por otros en la red.\n\n"
                "¿Abrirlo sin cifrar solo por esta sesión?" % host,
                QMessageBox.StandardButton.Yes | QMessageBox.StandardButton.No,
                QMessageBox.StandardButton.No)
            if r == QMessageBox.StandardButton.Yes:
                vig.exentos.add(host)
                u2 = QUrl(u)
                u2.setScheme("http")
                v.setUrl(u2)
        if ok and not self.privado and u.scheme() in ("http", "https"):
            self.almacen.anotar(u.toString(), v.title())
        z = self.almacen.ajustes["zoom"].get(u.host())
        if z and abs(v.zoomFactor() - z) > 0.01:
            v.setZoomFactor(z)
        if v is self.vista():
            self.cambio_vela()

    def cambio_vela(self, *_):
        v = self.vista()
        if not v:
            return
        v.ultima_vez = time.time()
        if v.dormida or v.page().lifecycleState() != QWebEnginePage.LifecycleState.Active:
            despertar(v)
        if self.aviso.isVisible() and getattr(self, "aviso_de", None) is not v:
            self.aviso.hide()
        self.pintar_url(v.url())
        self._titulo(v, v.title())
        h = v.history()
        self.a_atras.setEnabled(h.canGoBack())
        self.a_adel.setEnabled(h.canGoForward())
        self.zoom_lbl.setText("%d%%" % round(v.zoomFactor() * 100))
        self.progreso.setValue(0)

    def pintar_url(self, u):
        interno = u.scheme() == "bucanero"
        if not self.url.hasFocus() or not interno:
            self.url.setText("" if interno else u.toString())
            self.url.setCursorPosition(0)
        if interno:
            self.a_seg.setIcon(icono("ancla", MADERA))
            self.a_seg.setToolTip("Página interna del navegador")
        elif "xn--" in u.host():
            self.a_seg.setIcon(icono("abierto", ROJO))
            self.a_seg.setToolTip("Cuidado: este dominio usa letras especiales y "
                                  "puede estar imitando a otro sitio")
        elif u.scheme() == "https":
            self.a_seg.setIcon(icono("candado", "#2d6a3e"))
            self.a_seg.setToolTip("Conexión segura (HTTPS)")
        else:
            self.a_seg.setIcon(icono("abierto", ROJO))
            self.a_seg.setToolTip("Conexión NO segura (sin cifrar)")
        v = self.vista()
        self.a_llave.setVisible(bool(v and v.hay_login and not interno and not self.privado))
        marcado = self.almacen.es_mapa(u.toString())
        self.a_estrella.setIcon(icono("estrella", ROJO if marcado else MADERA, marcado))
        h = self.vista().history() if self.vista() else None
        if h:
            self.a_atras.setEnabled(h.canGoBack())
            self.a_adel.setEnabled(h.canGoForward())

    # ── navegacion ──
    def enfocar_url(self):
        self.url.setFocus()
        self.url.selectAll()
        if not self.privado:
            self.modelo.setStringList(self.almacen.sugerencias())

    def zarpar(self):
        t = self.url.text().strip()
        if not t:
            return
        if QApplication.keyboardModifiers() & Qt.KeyboardModifier.ControlModifier \
                and " " not in t and "." not in t:
            t = "www.%s.com" % t
        if "://" in t or t.startswith(("about:", "view-source:", "file:", "data:")):
            u = QUrl(t)
        elif " " in t or ("." not in t and not t.startswith("localhost")):
            u = QUrl(self.almacen.buscar_url(t))
        else:
            u = QUrl.fromUserInput(t)
        self.vista().setUrl(u)
        self.vista().setFocus()

    def ir(self, url):
        self.vista().setUrl(QUrl(url) if "://" in url else QUrl.fromUserInput(url))

    def recargar_o_parar(self):
        self.vista().stop() if getattr(self, "cargando", False) else self.vista().reload()

    def zoom(self, d):
        v = self.vista()
        f = 1.0 if d == 0 else min(5.0, max(0.25, v.zoomFactor() + d))
        v.setZoomFactor(f)
        self.zoom_lbl.setText("%d%%" % round(f * 100))
        host = v.url().host()
        if host and not self.privado:
            zz = self.almacen.ajustes["zoom"]
            if abs(f - 1.0) < 0.01:
                zz.pop(host, None)
            else:
                zz[host] = round(f, 2)
            self.almacen.guardar_ajustes()

    def escape(self):
        if self.busca.isVisible():
            self.cerrar_busqueda()
        elif self.isFullScreen():
            self.pantalla_completa()
        else:
            self.vista().stop()

    # ── buscar en pagina ──
    def abrir_busqueda(self):
        self.busca.show()
        self.busca_txt.setFocus()
        self.busca_txt.selectAll()

    def cerrar_busqueda(self):
        self.busca.hide()
        self.vista().findText("")
        self.vista().setFocus()

    def buscar_en_pagina(self, atras=False):
        F = QWebEnginePage.FindFlag
        banderas = F.FindBackward if atras else F(0)

        def listo(r):
            n = r.numberOfMatches()
            self.busca_n.setText("%d de %d" % (r.activeMatch(), n) if n else "Sin resultados")
        self.vista().findText(self.busca_txt.text(), banderas, listo)

    # ── mapas del tesoro ──
    def alternar_mapa(self):
        v = self.vista()
        if v.url().scheme() == "bucanero":
            return
        self.almacen.alternar_mapa(v.title(), v.url().toString())
        self.refrescar_mapas()
        self.statusBar().showMessage(
            "Marcador guardado" if self.almacen.es_mapa(v.url().toString())
            else "Marcador eliminado", 3000)

    def refrescar_mapas(self):
        for w in VENTANAS + [self]:
            w.barra_mapas.clear()
            for t, u in w.almacen.mapas[:14]:
                a = w.barra_mapas.addAction(icono("mapa"), t[:22])
                a.setToolTip(u)
                a.triggered.connect(lambda _=False, u=u, w=w: w.ir(u))
            w.p_mapas.cargar()
            if w.vista():
                w.pintar_url(w.vista().url())

    def _ver_barra(self, ver):
        self.barra_mapas.setVisible(ver)
        self.almacen.ajustes["barra_mapas"] = ver
        self.almacen.guardar_ajustes()

    # ── paneles ──
    def panel(self, i):
        if self.dock.isVisible() and self.tabs_panel.currentIndex() == i:
            self.dock.hide()
            return
        self.p_bitacora.cargar()
        self.p_mapas.cargar()
        self.tabs_panel.setCurrentIndex(i)
        self.dock.show()

    # ── descargas ──
    def descarga(self, item):
        # una misma senal por perfil: la atiende la ventana activa de ese perfil
        mias = [w for w in VENTANAS if w.perfil is self.perfil]
        activa = QApplication.activeWindow()
        duenia = activa if activa in mias else (mias[0] if mias else self)
        if duenia is not self:
            return
        if item.isSavePageDownload():
            item.accept()
            return
        aj = self.almacen.ajustes
        carpeta, nombre = aj["carpeta"], item.downloadFileName()
        if aj["preguntar"]:
            ruta, _ = QFileDialog.getSaveFileName(
                self, "Guardar descarga", str(Path(carpeta) / nombre))
            if not ruta:
                item.cancel()
                return
            carpeta, nombre = str(Path(ruta).parent), Path(ruta).name
        nombre = Path(nombre).name  # nunca fuera de la carpeta elegida
        if Path(nombre).suffix.lower() in PELIGROSOS:
            r = QMessageBox.warning(
                self, "Archivo potencialmente peligroso",
                "«%s» viene de %s y es un tipo de archivo que puede ejecutar "
                "programas en tu computadora.\n\nBájalo solo si confías en el "
                "sitio. ¿Descargar de todos modos?" % (nombre, item.url().host()),
                QMessageBox.StandardButton.Yes | QMessageBox.StandardButton.No,
                QMessageBox.StandardButton.No)
            if r != QMessageBox.StandardButton.Yes:
                item.cancel()
                return
        Path(carpeta).mkdir(parents=True, exist_ok=True)
        item.setDownloadDirectory(carpeta)
        item.setDownloadFileName(nombre)
        item.accept()
        self.p_botin.agregar(item)
        self.tabs_panel.setCurrentIndex(1)
        self.dock.show()

    # ── utilidades ──
    def guardar_pagina(self):
        v = self.vista()
        ruta, _ = QFileDialog.getSaveFileName(
            self, "Guardar página", str(Path(self.almacen.ajustes["carpeta"]) /
                                        ((v.title() or "pagina")[:60] + ".mhtml")),
            "Página completa (*.mhtml);;Solo HTML (*.html)")
        if ruta:
            F = QWebEngineDownloadRequest.SavePageFormat
            v.page().save(ruta, F.SingleHtmlSaveFormat if ruta.endswith(".html")
                          else F.MimeHtmlSaveFormat)
            self.statusBar().showMessage("Página guardada en " + ruta, 5000)

    def imprimir_pdf(self):
        v = self.vista()
        ruta, _ = QFileDialog.getSaveFileName(
            self, "Guardar como PDF", str(Path(self.almacen.ajustes["carpeta"]) /
                                        ((v.title() or "pagina")[:60] + ".pdf")), "PDF (*.pdf)")
        if ruta:
            v.page().printToPdf(ruta)
            self.statusBar().showMessage("PDF guardado en " + ruta, 5000)

    def ver_fuente(self):
        self.nueva_vela(QUrl("view-source:" + self.vista().url().toString()))

    def herramientas(self):
        if self.dev and self.dev.isVisible():
            self.dev.close()
            return
        self.dev = QWebEngineView()
        self.dev.setWindowTitle("Herramientas — " + APP)
        self.dev.resize(1000, 640)
        self.dev.setPage(QWebEnginePage(self.perfil, self.dev))
        self.vista().page().setDevToolsPage(self.dev.page())
        self.dev.show()

    def pantalla_completa(self):
        self._fs(not self.isFullScreen())

    def pantalla_completa_web(self, peticion):
        peticion.accept()
        self._fs(peticion.toggleOn())

    def _fs(self, activar):
        for w in (self.findChild(QToolBar, "nav"), self.velas.tabBar(), self.statusBar()):
            w.setVisible(not activar)
        self.barra_mapas.setVisible(not activar and self.almacen.ajustes["barra_mapas"])
        self.showFullScreen() if activar else self.showNormal()

    def abrir_boveda(self):
        if self.desbloquear_boveda():
            DialogoBoveda(self).exec()

    def desbloquear_boveda(self):
        if AESGCM is None:
            QMessageBox.warning(self, APP, "Falta el módulo de cifrado.\n"
                                "Vuelve a ejecutar instalar.sh para agregarlo.")
            return False
        P = QLineEdit.EchoMode.Password
        if not BOVEDA.abierta():
            if not BOVEDA.existe():
                p1, ok = QInputDialog.getText(
                    self, "Crear bóveda", "Crea tu contraseña maestra (mínimo 10 "
                    "caracteres).\nNo se guarda en ningún lado: si la olvidas, "
                    "la bóveda no se puede recuperar.", P)
                if not ok:
                    return False
                if len(p1) < 10:
                    QMessageBox.warning(self, APP, "Muy corta: usa al menos 10 caracteres.")
                    return False
                p2, ok = QInputDialog.getText(self, "Crear bóveda", "Repítela:", P)
                if not ok or p1 != p2:
                    QMessageBox.warning(self, APP, "No coinciden. No se creó la bóveda.")
                    return False
                BOVEDA.crear(p1)
            else:
                p, ok = QInputDialog.getText(self, "Bóveda", "Contraseña maestra:", P)
                if not ok:
                    return False
                if not BOVEDA.abrir(p):
                    time.sleep(1.5)  # frena los intentos seguidos
                    QMessageBox.warning(self, APP, "Contraseña maestra incorrecta.")
                    return False
        RELOJ_BOVEDA.start(5 * 60 * 1000)
        return True

    # ── contraseñas en las paginas ──
    def mostrar_aviso(self, texto, botones):
        self.aviso_de = self.vista()
        if not hasattr(self, "_reloj_aviso"):
            self._reloj_aviso = QTimer(self, singleShot=True)
            self._reloj_aviso.timeout.connect(self.aviso.hide)
        self._reloj_aviso.start(45000)
        self.aviso_txt.setText(texto)
        for b, par in zip(self.aviso_botones, botones + [None] * 3):
            try:
                b.clicked.disconnect()
            except TypeError:
                pass
            if par:
                b.setText(par[0])
                b.clicked.connect(lambda _=False, fn=par[1]: (self.aviso.hide(), fn()))
                b.show()
            else:
                b.hide()
        self.aviso.show()

    def ofrecer_guardar(self, url, usuario, clave):
        aj = self.almacen.ajustes
        host = url.host().lower()
        if self.privado or not aj["ofrecer_claves"] or host in aj["nunca_guardar"]:
            return
        if url.scheme() != "https" and not es_local(host):
            return
        if BOVEDA.abierta() and any(sitio_coincide(host, e["sitio"]) and e["usuario"] == usuario
                                    and e["clave"] == clave for e in BOVEDA.datos):
            return

        def guardar():
            if not self.desbloquear_boveda():
                return
            for e in BOVEDA.datos:
                if sitio_coincide(host, e["sitio"]) and e["usuario"] == usuario:
                    e["clave"] = clave
                    break
            else:
                BOVEDA.datos.append({"sitio": host, "usuario": usuario, "clave": clave})
            BOVEDA.guardar()
            self.statusBar().showMessage("Contraseña guardada en la bóveda (cifrada)", 5000)

        def nunca():
            aj["nunca_guardar"].append(host)
            self.almacen.guardar_ajustes()
        self.mostrar_aviso("¿Guardar la contraseña%s de <b>%s</b> en la bóveda?" % (
            " de <b>%s</b>" % escape(usuario) if usuario else "", escape(host)),
            [("Guardar", guardar), ("Nunca en este sitio", nunca), ("Ahora no", lambda: None)])

    def rellenar_login(self):
        v = self.vista()
        if not v or not self.desbloquear_boveda():
            return
        host = v.url().host()
        opciones = [e for e in BOVEDA.datos if sitio_coincide(host, e["sitio"])]
        if not opciones:
            self.statusBar().showMessage("No hay contraseñas guardadas para " + host, 5000)
            return
        e = opciones[0]
        if len(opciones) > 1:
            nombres = ["%s (%s)" % (o["usuario"] or "sin usuario", o["sitio"]) for o in opciones]
            elegido, ok = QInputDialog.getItem(self, "Elegir cuenta", "¿Con qué cuenta entras?",
                                               nombres, 0, False)
            if not ok:
                return
            e = opciones[nombres.index(elegido)]
        rellenar_en(v, e, lambda t: self.statusBar().showMessage(t, 5000))

    # ── escudo ──
    def menu_escudo(self):
        m, v = self.m_escudo, self.vista()
        m.clear()
        host = v.url().host().lower() if v else ""
        aj = self.almacen.ajustes
        n = ESCUDO.por_sitio.get(host, 0)
        m.addAction("Bloqueados en esta página: %d" % n).setEnabled(False)
        m.addAction("Bloqueados desde que abriste: %d" % ESCUDO.bloqueados).setEnabled(False)
        m.addAction(ESCUDO.estado).setEnabled(False)
        m.addSeparator()
        if host and v.url().scheme() in ("http", "https"):
            apagado = host in aj["sin_escudo"]
            a = m.addAction("Activar el bloqueador en %s" % host if apagado
                            else "Desactivar el bloqueador en %s" % host)

            def alternar():
                if apagado:
                    aj["sin_escudo"].remove(host)
                else:
                    aj["sin_escudo"].append(host)
                self.almacen.guardar_ajustes()
                v.reload()
            a.triggered.connect(alternar)
        m.addAction("Actualizar listas ahora", lambda: self.actualizar_escudo(forzar=True))
        m.addAction("Configuración del bloqueador…", self.ajustes)

    def actualizar_escudo(self, forzar=False):
        if not forzar and not ESCUDO.necesita_actualizar():
            return
        self.statusBar().showMessage("Actualizando listas del bloqueador…", 4000)
        threading.Thread(target=ESCUDO.actualizar, daemon=True).start()

    # ── herramientas comunes ──
    def aplicar_ajustes(self):
        aj = self.almacen.ajustes
        self.a_oscuro.setChecked(aj["oscuro"])
        self.a_barra.setChecked(aj["barra_mapas"])
        self._oscuro(aj["oscuro"])

    def _oscuro(self, activo):
        A = QWebEngineSettings.WebAttribute
        if hasattr(A, "ForceDarkMode"):
            self.perfil.settings().setAttribute(A.ForceDarkMode, activo)
            for i in range(self.velas.count()):
                self.velas.widget(i).settings().setAttribute(A.ForceDarkMode, activo)
        if self.almacen.ajustes["oscuro"] != activo:
            self.almacen.ajustes["oscuro"] = activo
            self.almacen.guardar_ajustes()

    def traducir(self):
        u = self.vista().url()
        if u.scheme() in ("http", "https"):
            self.vista().setUrl(QUrl("https://translate.google.com/translate?sl=auto&tl=es&u="
                                     + bytes(QUrl.toPercentEncoding(u.toString())).decode()))

    def modo_lectura(self):
        v = self.vista()

        def listo(r):
            if not r:
                self.statusBar().showMessage("Esta página no tiene un artículo para leer", 5000)
                return
            html = ("<!doctype html><meta charset=utf-8><title>%s</title><style>"
                    "body{background:#f4ecd8;color:#2c1b10;font:20px/1.7 Georgia,serif;"
                    "max-width:720px;margin:40px auto;padding:0 24px}img{max-width:100%%;"
                    "height:auto}a{color:#7a3b12}h1{line-height:1.2}.s{color:#7a6a50;"
                    "font-size:15px}</style><div class=s>%s · modo lectura</div><h1>%s</h1>%s"
                    % (escape(r["titulo"]), escape(r["sitio"]), escape(r["titulo"]), r["html"]))
            n = self.nueva_vela(None, cargar=False)
            n.settings().setAttribute(QWebEngineSettings.WebAttribute.JavascriptEnabled, False)
            n.setHtml(html, v.url())
        v.page().runJavaScript(LECTOR_JS, QWebEngineScript.ScriptWorldId.ApplicationWorld, listo)

    def captura(self):
        v = self.vista()
        nombre = "Captura %s.png" % datetime.now().strftime("%Y-%m-%d %H.%M.%S")
        ruta = Path(self.almacen.ajustes["carpeta"]) / nombre
        ruta.parent.mkdir(parents=True, exist_ok=True)
        v.grab().save(str(ruta))
        QApplication.clipboard().setPixmap(v.grab())
        self.statusBar().showMessage("Captura guardada en %s (y copiada)" % ruta, 6000)

    def imprimir(self):
        v = self.vista()
        self._impresora = QPrinter(QPrinter.PrinterMode.HighResolution)
        d = QPrintDialog(self._impresora, self)
        if d.exec() == QDialog.DialogCode.Accepted:
            v.print(self._impresora)

    def abrir_archivo(self):
        ruta, _ = QFileDialog.getOpenFileName(
            self, "Abrir archivo", str(Path.home()),
            "Páginas y documentos (*.html *.htm *.mhtml *.pdf *.svg *.txt *.png *.jpg *.webp);;"
            "Todos (*)")
        if ruta:
            self.nueva_vela(QUrl.fromLocalFile(ruta))

    def borrar_datos(self):
        DialogoBorrar(self).exec()

    def extensiones(self):
        if self.privado:
            QMessageBox.information(self, APP, "Las extensiones no funcionan en ventana privada.")
            return
        DialogoExtensiones(self).exec()

    def importar_marcadores(self):
        ruta, _ = QFileDialog.getOpenFileName(
            self, "Importar marcadores", str(Path.home()),
            "Marcadores exportados de Chrome, Firefox o Edge (*.html *.htm)")
        if not ruta:
            return
        texto = Path(ruta).read_text("utf-8", "ignore")
        nuevos = 0
        for url, titulo in re.findall(r'<A[^>]+HREF="([^"]+)"[^>]*>(.*?)</A>', texto, re.I | re.S):
            if url.startswith(("http://", "https://")) and not self.almacen.es_mapa(url):
                titulo = re.sub(r"<[^>]+>", "", titulo)
                from html import unescape
                self.almacen.mapas.append([unescape(titulo).strip() or url, unescape(url)])
                nuevos += 1
        self.almacen.guardar_mapas()
        self.refrescar_mapas()
        QMessageBox.information(self, APP, "Se importaron %d marcadores." % nuevos)

    def exportar_marcadores(self):
        ruta, _ = QFileDialog.getSaveFileName(
            self, "Exportar marcadores", str(Path.home() / "marcadores-bucanero.html"),
            "HTML (*.html)")
        if not ruta:
            return
        filas = "\n".join('    <DT><A HREF="%s">%s</A>' % (escape(u, True), escape(t))
                          for t, u in self.almacen.mapas)
        Path(ruta).write_text(
            "<!DOCTYPE NETSCAPE-Bookmark-file-1>\n<META HTTP-EQUIV=\"Content-Type\" "
            "CONTENT=\"text/html; charset=UTF-8\">\n<TITLE>Bookmarks</TITLE>\n<H1>Bookmarks"
            "</H1>\n<DL><p>\n%s\n</DL><p>\n" % filas, "utf-8")
        self.statusBar().showMessage("Marcadores exportados a " + ruta, 5000)

    def info_sitio(self):
        u, vig = self.vista().url(), self.perfil.vigia
        host = u.host() or "página interna"
        if u.scheme() == "https":
            con = ("Cifrada (HTTPS/TLS). Nadie en la red puede leer ni cambiar lo que "
                   "envías, incluidos datos de pago.")
        elif u.scheme() == "bucanero":
            con = "Página del propio navegador. No sale a internet."
        else:
            con = "SIN CIFRAR. No escribas contraseñas ni datos de pago aquí."
        extra = ("<p><b>Cuidado:</b> el dominio usa letras especiales; revisa que "
                 "no imite a otro sitio.</p>" if "xn--" in u.host() else "")
        aj = self.almacen.ajustes
        si = lambda k: "activado" if aj[k] else "DESACTIVADO"
        QMessageBox.information(
            self, "Seguridad de este sitio",
            "<h3>%s</h3><p><b>Conexión:</b> %s</p>%s"
            "<p><b>En esta sesión:</b> %d anuncios/rastreadores bloqueados · "
            "%d cookies de terceros rechazadas.</p>"
            "<p>Solo HTTPS: %s<br>Bloqueo de rastreadores: %s<br>"
            "Cookies de terceros bloqueadas: %s<br>Caché solo en memoria: %s<br>"
            "Modo estricto: %s<br>DNS cifrado: %s<br>"
            "Aislamiento (sandbox) de Chromium: %s</p>"
            % (escape(host), con, extra, vig.hundidos, vig.cookies, si("https"),
               si("bloqueo"), si("cookies3"), si("cache_mem"), si("https_estricto"),
               (aj["doh"] + (" (con respaldo normal)" if aj["doh_respaldo"] else
                             " (sin respaldo: nada sale sin cifrar)"))
               if aj["doh"] in DOH else "DESACTIVADO",
               "DESACTIVADO (estás como root; usa un usuario normal)"
               if ES_ROOT else "activado"))

    def ajustes(self):
        if DialogoTimon(self).exec():
            self.statusBar().showMessage(
                "Configuración guardada (el DNS cifrado se aplica al reabrir el navegador)", 6000)

    def acerca(self):
        QMessageBox.about(self, "Acerca de " + APP,
                          "<h2>Bucanero %s</h2><p><i>Navegador de mares.</i></p>"
                          "<p>Motor: Qt WebEngine (Chromium %s).</p>" % (VERSION, qWebEngineChromiumVersion()))

    def _pulso(self):
        v = self.vista()
        if v:
            n = ESCUDO.por_sitio.get(v.url().host().lower(), 0)
            apagado = v.url().host().lower() in self.almacen.ajustes["sin_escudo"] \
                or not self.almacen.ajustes["bloqueo"]
            self.b_escudo.setIcon(icono("escudo", ESPUMA if apagado else ORO, not apagado))
            self.b_escudo.setText("" if apagado or not n else str(n))
            self.b_escudo.setToolTip("Bloqueador apagado en este sitio" if apagado else
                                     "%d anuncios y rastreadores bloqueados aquí" % n)
        n = self.perfil.vigia.hundidos
        self.caniones.setText("Bloqueados: %d  " % n if n else "")

    def closeEvent(self, ev):
        if not self.privado and sum(1 for w in VENTANAS if not w.privado) <= 1:
            guardar_sesion_ahora()
        if self.dev:
            self.dev.close()
        if self in VENTANAS:
            VENTANAS.remove(self)
        # las paginas deben morir antes que su perfil
        for i in range(self.velas.count()):
            self.velas.widget(i).page().deleteLater()
        super().closeEvent(ev)


# ───────────────────────────── estilo ─────────────────────────────
ICONO_X = ""


def preparar_icono_x():
    global ICONO_X
    import tempfile
    f = Path(tempfile.gettempdir()) / "bucanero-x.svg"
    f.write_text('<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" fill="none" '
                 'stroke="%s" stroke-width="2.4" stroke-linecap="round"><path d="M7 7l10 10M17 7L7 17"/></svg>' % PERGAMINO)
    ICONO_X = f.as_posix()


def estilo(privado):
    fondo = FANTASMA if privado else MADERA
    fondo2 = "#3b2f5c" if privado else MADERA2
    return """
QMainWindow,QDialog,QMessageBox{background:%(mar)s;color:%(per)s}
QWidget{font-family:'Noto Serif','DejaVu Serif',Georgia,serif;font-size:13px}
QToolBar{background:%(f)s;border:0;border-bottom:1px solid rgba(0,0,0,102);padding:5px 8px;spacing:4px}
QToolBar#mapas{background:%(f2)s;padding:2px 8px;border-bottom:2px solid %(oro)s}
QToolBar#mapas QToolButton{color:%(per)s;padding:3px 8px;border-radius:9px;font-size:12px}
QToolButton{border:0;border-radius:8px;padding:5px;color:%(per)s}
QToolButton:hover{background:rgba(255,255,255,34)}QToolButton:pressed{background:rgba(0,0,0,85)}
QToolButton:disabled{opacity:.3}QToolButton::menu-indicator{image:none}
QLineEdit{background:%(per)s;color:#2c1b10;border:2px solid %(oro)s;border-radius:15px;
 padding:5px 12px;selection-background-color:%(oro)s;selection-color:#2c1b10}
QLineEdit#url{font-size:14px;margin:0 8px}QLineEdit:focus{border-color:#fff0c0}
QTabWidget::pane{border:0}
QTabBar{background:%(mar)s;qproperty-drawBase:0}
QTabBar::tab{background:%(mar2)s;color:#cdbf9a;padding:7px 12px;margin:5px 2px 0 2px;
 border-top-left-radius:10px;border-top-right-radius:10px;min-width:110px;max-width:210px}
QTabBar::tab:selected{background:%(f)s;color:%(oro)s;border-top:2px solid %(oro)s}
QTabBar::tab:hover:!selected{background:#1b4558}
QToolButton#mas{margin:4px 8px}
QProgressBar{background:%(mar)s;border:0;border-radius:3px}
QProgressBar::chunk{background:%(oro)s;border-radius:3px}
QProgressBar#progreso{background:%(f)s;border-radius:0}
QStatusBar{background:%(mar)s;color:%(esp)s;font-size:12px}QStatusBar QLabel{color:%(esp)s}
QDockWidget{color:%(oro)s;font-weight:bold}
QDockWidget::title{background:%(f)s;padding:8px;border-bottom:2px solid %(oro)s}
QDockWidget QWidget{background:%(mar)s;color:%(per)s}
QDockWidget QLineEdit{background:%(per)s;color:#2c1b10}
QTreeWidget,QListWidget{background:#0f2836;border:1px solid rgba(217,164,65,68);border-radius:8px;
 alternate-background-color:#12303f;outline:0}
QTreeWidget::item,QListWidget::item{padding:4px;border-bottom:1px solid rgba(255,255,255,16)}
QTreeWidget::item:selected,QListWidget::item:selected{background:rgba(217,164,65,51);color:%(oro)s}
QHeaderView::section{background:%(f)s;color:%(oro)s;border:0;padding:5px}
QPushButton{background:%(f2)s;color:%(per)s;border:1px solid %(oro)s;border-radius:9px;padding:5px 12px}
QPushButton:hover{background:%(oro)s;color:#2c1b10}
QMenu{background:%(f)s;color:%(per)s;border:1px solid %(oro)s;padding:6px}
QMenu::item{padding:6px 26px 6px 10px;border-radius:6px}
QMenu::item:selected{background:%(oro)s;color:#2c1b10}
QMenu::separator{height:1px;background:rgba(217,164,65,85);margin:5px 8px}
QWidget#busca{background:%(f)s;border-top:2px solid %(oro)s}QWidget#busca QLabel{color:%(per)s}
QLabel,QCheckBox{color:%(per)s}
QComboBox{background:%(per)s;color:#2c1b10;border:2px solid %(oro)s;border-radius:9px;padding:4px 10px}
QComboBox QAbstractItemView{background:%(per)s;color:#2c1b10;selection-background-color:%(oro)s}
QAbstractItemView{background:%(per)s;color:#2c1b10;selection-background-color:%(oro)s}
QDockWidget QAbstractItemView{background:#0f2836;color:%(per)s}
QTabWidget#panel QTabBar::tab{min-width:60px;max-width:130px;padding:6px 8px}
QToolButton:focus{background:transparent;outline:0}
QTabBar::close-button{image:url(%(x)s);subcontrol-position:right;width:14px;height:14px;border-radius:7px}
QTabBar::close-button:hover{background:#a8322a}
QScrollBar:vertical{background:transparent;width:10px}
QScrollBar::handle:vertical{background:rgba(217,164,65,136);border-radius:5px;min-height:30px}
QScrollBar::add-line,QScrollBar::sub-line{height:0}
QToolTip{background:%(per)s;color:#2c1b10;border:1px solid %(oro)s;padding:4px}
""" % dict(x=ICONO_X, mar=MAR, mar2=MAR2, f=fondo, f2=fondo2, per=PERGAMINO, oro=ORO, esp=ESPUMA)


# ───────────────────────────── arranque ─────────────────────────────
CONGELAR_TRAS = 5 * 60   # sin usar 5 min: se congela (deja de gastar procesador)
DORMIR_TRAS = 15 * 60    # sin usar 15 min: se duerme (suelta la memoria; al volver se recarga)


def despertar(v):
    v.dormida = False
    P = QWebEnginePage.LifecycleState
    if v.page().lifecycleState() != P.Active:
        v.page().setLifecycleState(P.Active)
    i = v.ventana.velas.indexOf(v)
    if i >= 0:
        v.ventana._titulo(v, v.title())


def dormir_pestanas():
    """Libera la memoria de las pestañas que llevan 15 minutos sin usarse."""
    P = QWebEnginePage.LifecycleState
    ahora = time.time()
    for w in VENTANAS:
        actual = w.vista()
        for i in range(w.velas.count()):
            v = w.velas.widget(i)
            if v is actual:
                v.ultima_vez = ahora
                continue
            pag = v.page()
            quieta = ahora - v.ultima_vez
            if v.dormida or quieta < CONGELAR_TRAS or pag.recentlyAudible() or v.fijada:
                continue
            # el motor dice si es seguro: no toca páginas con sonido, cargando
            # o que otra ventana está usando
            if pag.recommendedState() == P.Active:
                continue
            if quieta >= DORMIR_TRAS:
                v.url_guardada = v.url()
                pag.setLifecycleState(P.Discarded)
                v.dormida = True
                w._titulo(v, v.title())
            elif pag.lifecycleState() == P.Active:
                pag.setLifecycleState(P.Frozen)


def _version(t):
    return tuple(int(x) for x in re.findall(r"\d+", t)[:3])


def revisar_motor():
    """Una vez al día compara el motor instalado con la última versión publicada."""
    if ALMACEN is None or time.time() - ALMACEN.ajustes["revisado_motor"] < 86400:
        return

    def trabajo():
        try:
            import urllib.request
            from PyQt6.QtWebEngineCore import PYQT_WEBENGINE_VERSION_STR as actual
            dato = json.loads(urllib.request.urlopen(
                "https://pypi.org/pypi/PyQt6-WebEngine/json", timeout=20).read())
            nueva = dato["info"]["version"]
        except Exception:
            return
        ALMACEN.ajustes["revisado_motor"] = time.time()
        PENDIENTE_GUARDAR.append(1)
        if _version(nueva) > _version(actual):
            AVISOS.append((actual, nueva))
    threading.Thread(target=trabajo, daemon=True).start()


AVISOS = []
PENDIENTE_GUARDAR = []


def avisar_motor():
    if not AVISOS or not VENTANAS:
        return
    actual, nueva = AVISOS.pop()
    w = next((x for x in VENTANAS if not x.privado), VENTANAS[0])
    en_venv = sys.prefix != getattr(sys, "base_prefix", sys.prefix) and os.access(sys.prefix, os.W_OK)

    def actualizar():
        import subprocess
        w.statusBar().showMessage("Actualizando el motor… (sigue navegando)", 8000)

        def correr():
            r = subprocess.run([sys.executable, "-m", "pip", "install", "-q", "--upgrade",
                                "PyQt6", "PyQt6-WebEngine"], capture_output=True)
            AVISOS_LISTOS.append(r.returncode == 0)
        threading.Thread(target=correr, daemon=True).start()
    if en_venv:
        w.mostrar_aviso("Hay una actualización de seguridad del motor del navegador "
                        "(versión %s, tienes la %s)." % (nueva, actual),
                        [("Actualizar ahora", actualizar), ("Después", lambda: None)])
    else:
        w.mostrar_aviso("Hay una actualización de seguridad del motor (versión %s, tienes la %s). "
                        "Instálala con: <b>sudo apt update && sudo apt upgrade</b>" % (nueva, actual),
                        [("Entendido", lambda: None)])


AVISOS_LISTOS = []


def avisar_listo():
    if AVISOS_LISTOS and VENTANAS:
        ok = AVISOS_LISTOS.pop()
        VENTANAS[0].mostrar_aviso(
            "Motor actualizado. Cierra y vuelve a abrir Bucanero para usarlo." if ok else
            "No se pudo actualizar el motor. Prueba ejecutando instalar.sh.",
            [("Entendido", lambda: None)])


SITIOS_DRM = ("netflix.com", "disneyplus.com", "spotify.com", "primevideo.com", "amazon.com",
              "max.com", "hbomax.com", "paramountplus.com", "crunchyroll.com", "deezer.com",
              "tidal.com", "music.apple.com", "tv.apple.com", "starplus.com", "vix.com")
DRM_ESTADO = {"instalando": False, "listo": None, "error": None, "avisado": set()}
CODECS = {"h264": None}
MANIFIESTO_WV = ("https://raw.githubusercontent.com/mozilla/gecko-dev/master/"
                 "toolkit/content/gmp-sources/widevinecdm.json")


def instalar_widevine():
    """Descarga la llave Widevine oficial de Google, la misma que usa Firefox.
    La lista de versiones y su huella SHA-512 vienen del manifiesto público de Mozilla;
    el archivo viene de los servidores de Google y se verifica antes de usarlo."""
    import urllib.request
    import zipfile
    import io
    DRM_ESTADO["instalando"] = True
    try:
        man = json.loads(urllib.request.urlopen(MANIFIESTO_WV, timeout=30).read())
        v = man["vendors"]["gmp-widevinecdm"]
        pl = v["platforms"]["Linux_x86_64-gcc3"]
        while "alias" in pl:
            pl = v["platforms"][pl["alias"]]
        datos = None
        for url in [pl["fileUrl"]] + pl.get("mirrorUrls", []):
            try:
                datos = urllib.request.urlopen(url, timeout=120).read()
                break
            except Exception:
                continue
        if datos is None:
            raise RuntimeError("no se pudo descargar de Google")
        if hashlib.new(man.get("hashFunction", "sha512"), datos).hexdigest() != pl["hashValue"]:
            raise RuntimeError("la huella no coincide: archivo descartado")
        destino = Path(_datos_base()) / "widevine" / v["version"]
        destino.mkdir(parents=True, exist_ok=True)
        with zipfile.ZipFile(io.BytesIO(datos)) as z:  # .crx3 = zip con cabecera
            for n in z.namelist():
                if n.endswith(("libwidevinecdm.so", "manifest.json")) and ".." not in n:
                    salida = destino / n
                    salida.parent.mkdir(parents=True, exist_ok=True)
                    salida.write_bytes(z.read(n))
        if not list(destino.rglob("libwidevinecdm.so")):
            raise RuntimeError("el paquete no trae la llave")
        DRM_ESTADO["listo"] = True
    except Exception as e:
        DRM_ESTADO["error"] = str(e)
    finally:
        DRM_ESTADO["instalando"] = False


def revisar_drm(ventana, url):
    host = url.host().lower()
    if not any(host == d or host.endswith("." + d) for d in SITIOS_DRM):
        return
    if host in DRM_ESTADO["avisado"] or DRM_ESTADO["instalando"]:
        return
    DRM_ESTADO["avisado"].add(host)
    falta_codec = CODECS["h264"] is False
    nota = (" Ojo: este motor no trae los códecs H.264/AAC; algunos sitios (como Disney+) "
            "necesitan el motor del sistema: <b>sudo apt install python3-pyqt6.qtwebengine</b> "
            "y vuelve a ejecutar instalar.sh." if falta_codec else "")
    if WIDEVINE or DRM_ESTADO["listo"]:
        if falta_codec:
            ventana.mostrar_aviso("La llave de video protegido está lista." + nota, [("Entendido", lambda: None)])
        return

    def instalar():
        ventana.statusBar().showMessage("Descargando la llave de video protegido de Google…", 10000)
        threading.Thread(target=instalar_widevine, daemon=True).start()
    ventana.mostrar_aviso(
        "Este sitio protege sus videos y música con la llave <b>Widevine</b> de Google "
        "(la misma que usan Chrome y Firefox). ¿Descargarla e instalarla? (~14 MB)" + nota,
        [("Descargar e instalar", instalar), ("Ahora no", lambda: None)])


def avisar_drm():
    if DRM_ESTADO["listo"] is True and VENTANAS:
        DRM_ESTADO["listo"] = "avisado"
        VENTANAS[0].mostrar_aviso("Llave de video protegido instalada. Cierra y vuelve a abrir "
                                  "Bucanero para usar Netflix, Spotify y similares.",
                                  [("Entendido", lambda: None)])
    if DRM_ESTADO["error"] and VENTANAS:
        err, DRM_ESTADO["error"] = DRM_ESTADO["error"], None
        VENTANAS[0].mostrar_aviso("No se pudo instalar la llave de video protegido: " + escape(err),
                                  [("Entendido", lambda: None)])


def medir_codecs():
    """Prueba en silencio si el motor reproduce H.264/AAC (lo necesitan algunos sitios)."""
    pag = QWebEnginePage(PERFIL_NORMAL or QWebEngineProfile.defaultProfile())

    def listo(ok):
        pag.runJavaScript("MediaSource.isTypeSupported('video/mp4; codecs=\"avc1.42E01E\"') && "
                          "MediaSource.isTypeSupported('audio/mp4; codecs=\"mp4a.40.2\"')",
                          lambda r: (CODECS.update(h264=bool(r)), pag.deleteLater()))
    pag.loadFinished.connect(listo)
    pag.setHtml("<p></p>", QUrl("bucanero://prueba"))
    CODECS["pagina"] = pag


def urls_de_sesion():
    urls = []
    for w in VENTANAS:
        if w.privado:
            continue
        for i in range(w.velas.count()):
            v = w.velas.widget(i)
            u = v.url_guardada if v.dormida else v.url()
            if u.scheme() in ("http", "https"):
                urls.append(u.toString())
    return urls


def guardar_sesion_ahora():
    """Se llama cada minuto y al cerrar: un apagón no te borra las pestañas."""
    if ALMACEN is None or ALMACEN.ajustes["limpiar_salir"]:
        return
    urls = urls_de_sesion()
    if urls or not any(not w.privado for w in VENTANAS):
        ALMACEN.guardar_sesion(urls)


def limpiar_rastros(solo_si_pedido=False):
    """Borra historial, cookies, caché, sesión y lista de descargas del disco."""
    if solo_si_pedido and not ALMACEN.ajustes["limpiar_salir"]:
        return
    ALMACEN.borrar_bitacora()
    ALMACEN.db.execute("VACUUM")
    ALMACEN.botin = []
    ALMACEN.guardar_botin()
    ALMACEN.guardar_sesion([])
    ALMACEN.sesion = []
    for carpeta in ("perfil", "cache"):
        shutil.rmtree(ALMACEN.dir / carpeta, ignore_errors=True)


def main():
    global ALMACEN, BOVEDA, RELOJ_BOVEDA, ESCUDO
    esq = QWebEngineUrlScheme(b"bucanero")
    esq.setSyntax(QWebEngineUrlScheme.Syntax.Host)
    esq.setFlags(QWebEngineUrlScheme.Flag.SecureScheme |
                 QWebEngineUrlScheme.Flag.ContentSecurityPolicyIgnored)
    QWebEngineUrlScheme.registerScheme(esq)

    args = sys.argv[1:]
    privado = "--privado" in args
    urls = [QUrl.fromLocalFile(os.path.abspath(a)).toString()
            if os.path.exists(a) else a for a in args if not a.startswith("--")]

    app = QApplication(sys.argv[:1])
    app.setApplicationName("bucanero")
    app.setApplicationDisplayName(APP)
    app.setDesktopFileName("bucanero")
    logo = Path(__file__).resolve().with_name("bucanero.svg")
    if logo.exists():
        app.setWindowIcon(QIcon(str(logo)))
    canal = "bucanero-%d" % (os.getuid() if hasattr(os, "getuid") else 0)
    s = QLocalSocket()
    s.connectToServer(canal)
    if s.waitForConnected(400):  # ya hay uno abierto: se le pasa el enlace
        s.write(json.dumps({"privado": privado, "urls": urls}).encode("utf-8"))
        s.waitForBytesWritten(1500)
        s.disconnectFromServer()
        sys.exit(0)
    QLocalServer.removeServer(canal)
    srv = QLocalServer(app)
    srv.setSocketOptions(QLocalServer.SocketOption.UserAccessOption)
    srv.listen(canal)

    def llegada():
        c = srv.nextPendingConnection()

        def leer():
            try:
                d = json.loads(bytes(c.readAll()).decode("utf-8"))
                us = [str(u) for u in d.get("urls", [])][:20]
            except Exception:
                return
            v = next((w for w in VENTANAS if not w.privado), None)
            if d.get("privado") or v is None:
                v = abrir_ventana(bool(d.get("privado")), us or None)
            else:
                for u in us or [ALMACEN.ajustes["inicio"]]:
                    v.nueva_vela(QUrl(u) if "://" in u else QUrl.fromUserInput(u))
            v.showNormal()
            v.raise_()
            v.activateWindow()
        c.readyRead.connect(leer)
    srv.newConnection.connect(llegada)

    ALMACEN = Almacen()
    ESCUDO = escudo_mod.Escudo(ALMACEN.dir, Path(__file__).resolve().parent)
    threading.Thread(target=ESCUDO.cargar, daemon=True).start()
    limpiar_rastros(solo_si_pedido=True)  # por si la vez pasada no se alcanzó
    BOVEDA = Boveda(ALMACEN.dir / "boveda.json")
    RELOJ_BOVEDA = QTimer(app, singleShot=True)
    RELOJ_BOVEDA.timeout.connect(BOVEDA.cerrar)
    preparar_icono_x()
    if not urls and not privado and ALMACEN.ajustes["restaurar"] and ALMACEN.sesion:
        urls = ALMACEN.sesion
    primera = abrir_ventana(privado, urls or None)
    QTimer.singleShot(20000, primera.actualizar_escudo)  # listas nuevas cada 4 dias
    sesion = QTimer(app, interval=60 * 1000)
    sesion.timeout.connect(guardar_sesion_ahora)
    sesion.timeout.connect(dormir_pestanas)
    sesion.start()
    vigia_avisos = QTimer(app, interval=5000)
    vigia_avisos.timeout.connect(avisar_motor)
    vigia_avisos.timeout.connect(avisar_listo)
    vigia_avisos.timeout.connect(avisar_drm)
    vigia_avisos.timeout.connect(lambda: (PENDIENTE_GUARDAR.clear(), ALMACEN.guardar_ajustes()) if PENDIENTE_GUARDAR else None)
    vigia_avisos.start()
    QTimer.singleShot(45000, revisar_motor)
    QTimer.singleShot(3000, medir_codecs)
    diario = QTimer(app, interval=6 * 3600 * 1000)
    diario.timeout.connect(revisar_motor)
    diario.start()
    actualizador = QTimer(app, interval=6 * 3600 * 1000)
    actualizador.timeout.connect(lambda: VENTANAS and VENTANAS[0].actualizar_escudo())
    actualizador.start()
    codigo = app.exec()
    BOVEDA.cerrar()
    limpiar_rastros(solo_si_pedido=True)
    sys.exit(codigo)


if __name__ == "__main__":
    main()
