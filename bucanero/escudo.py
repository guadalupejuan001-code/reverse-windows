# -*- coding: utf-8 -*-
"""
Escudo de Bucanero: bloqueador de anuncios, rastreadores, malware,
avisos de cookies y molestias.

- Motor de filtros: adblock-rust (el mismo de Brave), via el paquete `adblock`.
- Listas: las de uBlock Origin + EasyList + EasyPrivacy + Peter Lowe.
- Filtros cosmeticos (ocultar huecos de anuncios) especificos y genericos.
- Scriptlets de uBlock Origin (+js) para anuncios que se cuelan por JavaScript,
  como los de YouTube. Se leen como texto de los modulos de uBlock (GPLv3).
- Se actualiza solo cada 4 dias, en segundo plano.
"""
import hashlib
import json
import os
import re
import threading
import time
import urllib.request
from pathlib import Path

try:
    import adblock
except ImportError:  # sin el paquete el navegador sigue, con bloqueo basico
    adblock = None

UBO = "https://raw.githubusercontent.com/uBlockOrigin/uAssets/master/"
LISTAS = {
    # nombre local: (url, formato, ¿de confianza para scriptlets "trusted-"?)
    "ubo-filtros.txt": (UBO + "filters/filters.txt", "standard", True),
    "ubo-malware.txt": (UBO + "filters/badware.txt", "standard", True),
    "ubo-privacidad.txt": (UBO + "filters/privacy.txt", "standard", True),
    "ubo-arreglos.txt": (UBO + "filters/quick-fixes.txt", "standard", True),
    "ubo-desbloqueos.txt": (UBO + "filters/unbreak.txt", "standard", True),
    "ubo-cookies.txt": (UBO + "filters/annoyances-cookies.txt", "standard", True),
    "ubo-molestias.txt": (UBO + "filters/annoyances-others.txt", "standard", True),
    "easylist.txt": ("https://raw.githubusercontent.com/easylist/easylist/gh-pages/"
                     "easylist.txt", "standard", False),
    "easyprivacy.txt": ("https://raw.githubusercontent.com/easylist/easylist/gh-pages/"
                        "easyprivacy.txt", "standard", False),
    "peter-lowe.txt": (UBO + "thirdparties/pgl.yoyo.org/as/serverlist", "hosts", False),
    "easylist-espanol.txt": ("https://easylist-downloads.adblockplus.org/"
                             "easylistspanish.txt", "standard", False),
}
SCRIPTLETS_URL = "https://raw.githubusercontent.com/gorhill/uBlock/master/src/js/resources/"
CADA = 4 * 24 * 3600  # actualizar cada 4 dias

TIPOS = {  # tipo de recurso de Qt -> tipo de adblock
    "ResourceTypeMainFrame": "document", "ResourceTypeSubFrame": "subdocument",
    "ResourceTypeStylesheet": "stylesheet", "ResourceTypeScript": "script",
    "ResourceTypeImage": "image", "ResourceTypeFontResource": "font",
    "ResourceTypeObject": "object", "ResourceTypeMedia": "media",
    "ResourceTypeWorker": "script", "ResourceTypeSharedWorker": "script",
    "ResourceTypeServiceWorker": "script", "ResourceTypeFavicon": "image",
    "ResourceTypeXhr": "xmlhttprequest", "ResourceTypePing": "ping",
    "ResourceTypeCspReport": "csp_report", "ResourceTypePluginResource": "object",
    "ResourceTypeJson": "xmlhttprequest", "ResourceTypeWebSocket": "websocket",
}


# ───────────────────────── scriptlets (+js) ─────────────────────────
def extraer_scriptlets(carpeta):
    """Lee los modulos de uBlock como TEXTO (no los ejecuta) y arma el indice."""
    funciones, registros = {}, []
    for f in sorted(Path(carpeta).glob("*.js")):
        t = f.read_text("utf-8", "ignore")
        for m in re.finditer(r"^(?:export\s+)?(?:(?:async\s+)?function\s*\*?\s*|class\s+)"
                             r"([A-Za-z0-9_$]+)\b", t, re.M):
            fin = t.find("\n}", m.end())
            funciones[m.group(1)] = re.sub(r"^export\s+", "", t[m.start():fin + 2])
        bloques = [(m.group(1), m.group(2)) for m in re.finditer(
            r"registerScriptlet\(\s*([A-Za-z0-9_$]+)\s*,\s*\{(.*?)\n\}\);", t, re.S)]
        for m in re.finditer(r"builtinScriptlets\.push\(\{(.*?)\n\}\);", t, re.S):
            fn = re.search(r"fn:\s*([A-Za-z0-9_$]+)", m.group(1))
            if fn:
                bloques.append((fn.group(1), m.group(1)))
        for fn, cuerpo in bloques:
            nombre = re.search(r"name:\s*'([^']+)'", cuerpo)
            if not nombre:
                continue

            def lista(clave, cuerpo=cuerpo):
                r = re.search(clave + r":\s*\[(.*?)\]", cuerpo, re.S)
                return r.group(1) if r else ""
            registros.append(dict(
                name=nombre.group(1), fn=fn,
                aliases=re.findall(r"'([^']+)'", lista("aliases")),
                deps=re.findall(r"'([^']+)'|([A-Za-z0-9_$]+)", lista("dependencies")),
                trusted="requiresTrust: true" in cuerpo))
    por_nombre = {r["name"]: r["fn"] for r in registros}
    for r in registros:
        r["deps"] = [por_nombre.get(a, a) if a else b for a, b in r["deps"]]
    return {"funciones": funciones, "scriptlets": registros}


def _partir_args(texto):
    """'name, a, "b, c", /re,x/' -> ['name','a','b, c','/re,x/'] como uBlock."""
    args, actual, i, comilla = [], "", 0, None
    while i < len(texto):
        c = texto[i]
        if comilla:
            if c == "\\" and i + 1 < len(texto) and texto[i + 1] == comilla:
                actual += comilla
                i += 2
                continue
            if c == comilla:
                comilla = None
            else:
                actual += c
        elif c in "'\"`" and not actual.strip():
            comilla, actual = c, ""
        elif c == "\\" and i + 1 < len(texto) and texto[i + 1] == ",":
            actual += ","
            i += 2
            continue
        elif c == ",":
            args.append(actual.strip())
            actual = ""
        else:
            actual += c
        i += 1
    args.append(actual.strip())
    return args


def _dominios_de_host(host):
    """www.youtube.com -> claves para buscar: dominios y entidades (youtube.*)."""
    partes = host.split(".")
    dom = [".".join(partes[i:]) for i in range(len(partes))]
    ent = []
    for d in dom:
        p = d.split(".")
        for corte in (1, 2):
            if len(p) > corte:
                ent.append(".".join(p[:-corte]) + ".*")
    return dom, ent


class Escudo:
    def __init__(self, dir_datos, dir_paquete):
        self.datos = Path(dir_datos) / "escudo"
        self.datos.mkdir(parents=True, exist_ok=True)
        self.paquete = Path(dir_paquete)
        self.motor = None
        self.js_reglas, self.js_excep, self.js_codigo = {}, {}, {}
        self.listo = False
        self.estado = "cargando"
        self.reglas = 0
        self.bloqueados = 0
        self.por_sitio = {}
        self._cache_cos = {}
        self._lock = threading.Lock()

    # ── carga ──
    def _carpeta_listas(self):
        propias = self.datos / "listas"
        if propias.exists() and any(propias.glob("*.txt")):
            return propias
        return self.paquete / "listas"

    def cargar(self):
        """Se llama en un hilo aparte al abrir el navegador."""
        if adblock is None:
            self.estado = "falta el paquete adblock: solo bloqueo basico"
            return
        try:
            carpeta = self._carpeta_listas()
            archivos = sorted(carpeta.glob("*.txt"))
            firma = hashlib.sha256(("%s|%s|" % (adblock.__version__ if hasattr(
                adblock, "__version__") else "", carpeta)).encode() + b"".join(
                ("%s:%d:%d;" % (a.name, a.stat().st_mtime, a.stat().st_size)).encode()
                for a in archivos)).hexdigest()[:16]
            dat = self.datos / ("motor-%s.dat" % firma)
            motor = adblock.Engine(adblock.FilterSet())
            textos = {a.name: a.read_text("utf-8", "ignore") for a in archivos}
            if dat.exists():
                motor.deserialize_from_file(str(dat))
            else:
                fs = adblock.FilterSet()
                for nombre, texto in textos.items():
                    fs.add_filter_list(texto, format=LISTAS.get(nombre, ("", "standard"))[1])
                motor = adblock.Engine(fs, optimize=True)
                for viejo in self.datos.glob("motor-*.dat"):
                    viejo.unlink()
                motor.serialize_to_file(str(dat))
            self._cargar_scriptlets()
            self._indexar_js(textos)
            self.reglas = sum(t.count("\n") for t in textos.values())
            with self._lock:
                self.motor, self._cache_cos = motor, {}
            self.listo = True
            self.estado = "activo: %d listas, %s reglas" % (
                len(archivos), "{:,}".format(self.reglas).replace(",", "."))
        except Exception as e:  # nunca tumbar el navegador por el bloqueador
            self.estado = "error al cargar las listas: %s" % e

    def _cargar_scriptlets(self):
        for f in (self.datos / "scriptlets.json", self.paquete / "scriptlets.json"):
            if f.exists():
                try:
                    d = json.loads(f.read_text("utf-8"))
                    break
                except Exception:
                    continue
        else:
            return
        self._funciones = d["funciones"]
        self._registro = {}
        for r in d["scriptlets"]:
            for n in [r["name"]] + r["aliases"]:
                self._registro[n] = r
        self.js_codigo = {}

    def _indexar_js(self, textos):
        reglas, excep = {}, {}
        patron = re.compile(r"^([^#\s]*)#(@?)#\+js\((.*)\)\s*$")
        for nombre, texto in textos.items():
            confiable = LISTAS.get(nombre, ("", "", False))[2]
            for linea in texto.splitlines():
                if "#+js(" not in linea:
                    continue
                m = patron.match(linea)
                if not m:
                    continue
                doms, es_exc, cuerpo = m.group(1), m.group(2) == "@", m.group(3)
                args = _partir_args(cuerpo) if cuerpo.strip() else []
                if args:
                    if not args[0].endswith(".js"):
                        args[0] += ".js"
                    if args[0].startswith("trusted-") and not confiable:
                        continue
                positivos = [d for d in doms.split(",") if d and not d.startswith("~")]
                negativos = tuple(d[1:] for d in doms.split(",") if d.startswith("~"))
                destino = excep if es_exc else reglas
                for d in positivos or ["*"]:
                    destino.setdefault(d, []).append((tuple(args), negativos))
        self.js_reglas, self.js_excep = reglas, excep

    # ── consultas ──
    def bloquear(self, url, origen, tipo_qt, host_origen):
        m = self.motor
        if m is None:
            return False
        try:
            r = m.check_network_urls(url, origen or url, TIPOS.get(tipo_qt, "other"))
        except Exception:
            return False
        if r.matched and not r.exception:
            self.bloqueados += 1
            self.por_sitio[host_origen] = self.por_sitio.get(host_origen, 0) + 1
            return True
        return False

    def _armar(self, lista):
        """Un solo bloque: dependencias compartidas una vez + cada llamada aislada."""
        reg = getattr(self, "_registro", {})
        partes, vistos, llamadas = [], set(), []
        por_fn = {r["fn"]: r for r in reg.values()}

        def agregar(ident):
            if ident in vistos or ident not in self._funciones:
                return
            vistos.add(ident)
            for d in por_fn.get(ident, {}).get("deps", []):
                agregar(d)
            partes.append(self._funciones[ident])
        for args in lista:
            r = reg.get(args[0])
            if not r:
                continue
            for d in r["deps"]:
                agregar(d)
            agregar(r["fn"])
            llamadas.append("try{%s(...%s);}catch(e){}" % (r["fn"], json.dumps(list(args[1:]))))
        if not llamadas:
            return ""
        return ("(function(){'use strict';const scriptletGlobals={};\n%s\n%s\n})();\n"
                % ("\n".join(partes), "\n".join(llamadas)))

    def scriptlets_para(self, host):
        if not self.js_reglas:
            return ""
        dom, ent = _dominios_de_host(host)
        claves = dom + ent + ["*"]

        def aplica(neg):
            return not any(host == n or host.endswith("." + n) for n in neg)
        excep = set()
        for k in claves:
            for args, neg in self.js_excep.get(k, ()):
                if aplica(neg):
                    excep.add(args)
        if () in excep:  # "#@#+js()" desactiva todos en ese sitio
            return ""
        lista, hechos = [], set()
        for k in claves:
            for args, neg in self.js_reglas.get(k, ()):
                if args in hechos or args in excep or not args or not aplica(neg):
                    continue
                hechos.add(args)
                lista.append(args)
        return self._armar(lista)

    def cosmetico(self, url):
        """CSS para ocultar huecos de anuncios + scriptlets, para una pagina."""
        m = self.motor
        if m is None:
            return "", "", True, []
        try:
            c = m.url_cosmetic_resources(url)
        except Exception:
            return "", "", True, []
        host = re.sub(r"^[a-z]+://([^/:?#]+).*$", r"\1", url).lower()
        css = "".join("%s{display:none!important}\n" % s for s in c.hide_selectors)
        return css, self.scriptlets_para(host), c.generichide, list(c.exceptions)

    def css_generico(self, clases, ids, excepciones):
        m = self.motor
        if m is None:
            return ""
        try:
            sel = m.hidden_class_id_selectors(list(clases), list(ids), set(excepciones))
        except Exception:
            return ""
        return "".join("%s{display:none!important}\n" % s for s in sel)

    # ── actualizacion ──
    def necesita_actualizar(self):
        marca = self.datos / "ultima-actualizacion"
        try:
            return time.time() - float(marca.read_text()) > CADA
        except Exception:
            return True

    def actualizar(self, aviso=None):
        """Baja listas y scriptlets nuevos y recarga el motor. Va en un hilo."""
        nuevas = self.datos / "listas.nuevas"
        nuevas.mkdir(exist_ok=True)
        ok = 0
        for nombre, (url, _f, _c) in LISTAS.items():
            try:
                req = urllib.request.Request(url, headers={"User-Agent": "Bucanero"})
                datos = urllib.request.urlopen(req, timeout=60).read()
                if len(datos) > 1000:
                    (nuevas / nombre).write_bytes(datos)
                    ok += 1
            except Exception:
                pass
        if ok >= 5:  # solo si llego lo principal
            final = self.datos / "listas"
            final.mkdir(exist_ok=True)
            for f in nuevas.glob("*.txt"):
                f.replace(final / f.name)
        try:
            self._actualizar_scriptlets()
        except Exception:
            pass
        (self.datos / "ultima-actualizacion").write_text(str(time.time()))
        self.cargar()
        if aviso:
            aviso(ok)

    def _actualizar_scriptlets(self):
        tmp = self.datos / "ubo-res"
        tmp.mkdir(exist_ok=True)
        pend, vistos = ["scriptlets.js"], set()
        while pend:
            f = pend.pop()
            if f in vistos or len(vistos) > 80:
                continue
            vistos.add(f)
            url = SCRIPTLETS_URL + f if not f.startswith("../") else \
                SCRIPTLETS_URL.rsplit("/", 2)[0] + "/" + f[3:]
            texto = urllib.request.urlopen(url, timeout=60).read().decode("utf-8")
            (tmp / Path(f).name).write_text(texto, "utf-8")
            for m in re.findall(r"""(?:import|from)\s+['"](\.\.?/[^'"]+\.js)['"]""", texto):
                pend.append(m[2:] if m.startswith("./") else m)
        d = extraer_scriptlets(tmp)
        if len(d["scriptlets"]) > 50:
            (self.datos / "scriptlets.json").write_text(json.dumps(d), "utf-8")
