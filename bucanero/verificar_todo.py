"""Verificación completa de Bucanero: cada función con su comprobación real."""
import os, sys, http.server, threading, tempfile, json, time, stat, hashlib, subprocess
BASE = tempfile.mkdtemp(); os.environ["XDG_DATA_HOME"] = BASE
os.environ["QTWEBENGINE_CHROMIUM_FLAGS"] = "--use-angle=swiftshader --enable-unsafe-swiftshader --ignore-gpu-blocklist"
sys.argv = ["bucanero"]; sys.path.insert(0, "/home/claude/bucanero")
import bucanero as C
from PyQt6.QtCore import QTimer, QUrl, QPoint, Qt
from PyQt6.QtWidgets import QApplication, QMessageBox, QInputDialog
from PyQt6.QtTest import QTest
from PyQt6.QtWebEngineCore import QWebEngineScript

WEB = tempfile.mkdtemp()
def pag(nombre, html): open(os.path.join(WEB, nombre), "w", encoding="utf-8").write(html)
pag("ads.html", """<meta charset=utf-8><title>Anuncios</title><div class="ad-banner" id=a1>AD</div><div id=ad_slot>AD2</div><p id=ok>normal</p>
<script src="https://pagead2.googlesyndication.com/pagead/js/adsbygoogle.js"></script><script src="https://www.google-analytics.com/analytics.js"></script>""")
pag("login.html", "<title>Entrar</title><form onsubmit='return false'><input type=email id=u><input type=password id=p><button id=b>Entrar</button></form>")
pag("nota.html", "<meta charset=utf-8><title>Nota</title><article><h1>Gran noticia</h1>" + "<p>" + "Texto del artículo. " * 50 + "</p>" * 6 + "</article>")
pag("texto.html", "<meta charset=utf-8><title>Texto</title><p>tesoro tesoro tesoro</p>")
pag("pop.html", "<title>Popups</title><button id=b style='position:fixed;left:0;top:0;width:300px;height:200px' onclick=\"window.open('/texto.html')\">abrir</button><script>setTimeout(()=>window.open('/spam.html'),700)</script>")
pag("geo.html", "<title>Geo</title><script>navigator.geolocation.getCurrentPosition(()=>{},()=>{})</script>")
pag("marcadores.html", '<!DOCTYPE NETSCAPE-Bookmark-file-1><DL><DT><A HREF="https://ejemplo.com/a">Ejemplo A</A><DT><A HREF="https://ejemplo.com/b">Ejemplo B</A></DL>')
open(os.path.join(WEB, "programa.sh"), "w").write("#!/bin/sh\necho hola\n")
open(os.path.join(WEB, "datos.bin"), "wb").write(os.urandom(2_000_000))
srv = http.server.ThreadingHTTPServer(("127.0.0.1", 8765), lambda *a, **k: http.server.SimpleHTTPRequestHandler(*a, directory=WEB, **k))
threading.Thread(target=srv.serve_forever, daemon=True).start()
U = lambda p: "http://127.0.0.1:8765/" + p

# diálogos automáticos
RESP = {"warning": QMessageBox.StandardButton.Yes, "question": QMessageBox.StandardButton.Yes}
QMessageBox.warning = staticmethod(lambda *a, **k: RESP["warning"])
QMessageBox.question = staticmethod(lambda *a, **k: RESP["question"])
QMessageBox.information = staticmethod(lambda *a, **k: None)
ENTRADAS = []
QInputDialog.getText = staticmethod(lambda *a, **k: (ENTRADAS.pop(0), True) if ENTRADAS else ("", False))

esq = C.QWebEngineUrlScheme(b"bucanero"); esq.setSyntax(C.QWebEngineUrlScheme.Syntax.Host); esq.setFlags(C.QWebEngineUrlScheme.Flag.SecureScheme); C.QWebEngineUrlScheme.registerScheme(esq)
app = QApplication(sys.argv)
C.ALMACEN = C.Almacen(); C.ALMACEN.ajustes["carpeta"] = os.path.join(BASE, "Descargas"); C.preparar_icono_x()
C.ESCUDO = C.escudo_mod.Escudo(C.ALMACEN.dir, "/home/claude/bucanero"); C.ESCUDO.cargar()
C.ESCUDO.js_reglas.setdefault("127.0.0.1", []).append((("set-constant.js", "pruebaScriptlet", "true"), ()))
C.BOVEDA = C.Boveda(C.ALMACEN.dir / "boveda.json"); C.RELOJ_BOVEDA = QTimer(app, singleShot=True)
w = C.abrir_ventana(); w.resize(1280, 800)
V = lambda: w.vista()

RES = []
def ok(nombre, cond, detalle=""):
    RES.append((nombre, bool(cond), detalle)); print(("PASA " if cond else "FALLA") + " | " + nombre + (" | " + str(detalle) if detalle else ""), flush=True)
JS = {}
def js(clave, codigo, mundo=None):
    cb = lambda r: JS.__setitem__(clave, r)
    if mundo is None: V().page().runJavaScript(codigo, cb)
    else: V().page().runJavaScript(codigo, mundo, cb)

PASOS = []
def paso(espera, fn): PASOS.append((espera, fn))
def correr(i=0):
    if i >= len(PASOS): return fin()
    espera, fn = PASOS[i]
    def hacer():
        try: fn()
        except Exception as e: ok("error interno en paso %d" % i, False, repr(e))
        correr(i + 1)
    QTimer.singleShot(int(espera * 1000), hacer)

# ── 1. inicio 3D ──
paso(9, lambda: js("3d", "!!window.Bucanero3D+'|'+!!document.getElementById('lienzo')+'|'+document.getElementById('placa').getBoundingClientRect().width"))
paso(0.5, lambda: ok("Inicio 3D: escena y buscador del barco", str(JS.get("3d", "")).startswith("true|true|") and float(str(JS["3d"]).split("|")[2]) > 200, JS.get("3d")))
paso(0.2, lambda: w.vista().setUrl(QUrl("bucanero://puerto/2d")))
paso(3, lambda: js("2d", "!!document.getElementById('nave')+'|'+!!document.getElementById('q')"))
paso(0.5, lambda: ok("Inicio 2D de respaldo", JS.get("2d") == "true|true", JS.get("2d")))
# ── 2. navegación, historial, limpieza de rastreo ──
paso(0.2, lambda: (w.url.setText(U("texto.html?utm_source=x&fbclid=y&a=1")), w.zarpar()))
paso(3, lambda: ok("Navegar y quitar rastreo del enlace", V().url().toString() == U("texto.html?a=1"), V().url().toString()))
paso(0.2, lambda: ok("Historial guardado", any("texto.html" in r[1] for r in C.ALMACEN.visitas())))
paso(0.2, lambda: (w.abrir_busqueda(), w.busca_txt.setText("tesoro")))
paso(1, lambda: ok("Buscar en la página", w.busca_n.text().endswith("de 3"), w.busca_n.text()))
paso(0.2, lambda: w.cerrar_busqueda())
# ── 3. zoom por sitio ──
paso(0.2, lambda: w.zoom(+0.2))
paso(0.3, lambda: ok("Zoom recordado por sitio", abs(C.ALMACEN.ajustes["zoom"].get("127.0.0.1", 0) - 1.2) < 0.01, C.ALMACEN.ajustes["zoom"]))
paso(0.1, lambda: w.zoom(0))
# ── 4. marcadores ──
paso(0.2, lambda: w.alternar_mapa())
paso(0.3, lambda: ok("Guardar marcador", C.ALMACEN.es_mapa(V().url().toString())))
def importar():
    from PyQt6.QtWidgets import QFileDialog
    QFileDialog.getOpenFileName = staticmethod(lambda *a, **k: (os.path.join(WEB, "marcadores.html"), ""))
    QFileDialog.getSaveFileName = staticmethod(lambda *a, **k: (os.path.join(BASE, "export.html"), ""))
    w.importar_marcadores(); w.exportar_marcadores()
paso(0.2, importar)
paso(0.5, lambda: ok("Importar y exportar marcadores", C.ALMACEN.es_mapa("https://ejemplo.com/a") and "Ejemplo B" in open(os.path.join(BASE, "export.html")).read()))
# ── 5. bloqueador ──
paso(0.2, lambda: w.ir(U("ads.html")))
paso(4, lambda: js("ads", "getComputedStyle(document.getElementById('ok')).display+'|'+window.pruebaScriptlet"))
paso(0.5, lambda: ok("Bloqueador: anuncios por red", C.ESCUDO.por_sitio.get("127.0.0.1", 0) >= 2, C.ESCUDO.por_sitio.get("127.0.0.1")))
paso(0.1, lambda: ok("Bloqueador: scriptlets de uBlock", str(JS.get("ads", "")).endswith("|true"), JS.get("ads")))
paso(0.1, lambda: ok("Bloqueador: CSS genérico", "display:none" in C.ESCUDO.css_generico([], ["ad_slot"], []), "#ad_slot"))
paso(0.1, lambda: ok("Bloqueador: listas cargadas", C.ESCUDO.listo and C.ESCUDO.reglas > 150000, C.ESCUDO.estado))
# ── 6. sitio peligroso, HTTPS ──
paso(0.2, lambda: w.ir("https://vlc.de/"))
paso(3, lambda: ok("Aviso de sitio peligroso (malware)", V().url().toString().startswith("bucanero://peligro"), V().url().toString()[:40]))
paso(0.2, lambda: w.ir("http://example.com/"))
paso(5, lambda: ok("Forzar HTTPS en sitios http://", "example.com" in (C.PERFIL_NORMAL.vigia.subidos | C.PERFIL_NORMAL.vigia.https_ok) or V().url().scheme() in ("https", "bucanero"), V().url().toString()[:40]))
# ── 7. contraseñas ──
def boveda():
    C.BOVEDA.crear("maestra-de-prueba-123")
    crudo = open(C.BOVEDA.ruta).read()
    C.BOVEDA.datos.append({"sitio": "127.0.0.1", "usuario": "kongo", "clave": "Secreta123!"}); C.BOVEDA.guardar()
    ok("Bóveda cifrada (no se lee en el archivo)", "Secreta123!" not in open(C.BOVEDA.ruta).read() and "kongo" not in open(C.BOVEDA.ruta).read())
    ok("Bóveda solo para tu usuario (permisos 600)", oct(stat.S_IMODE(os.stat(C.BOVEDA.ruta).st_mode)) == "0o600")
    C.BOVEDA.cerrar(); mala = C.BOVEDA.abrir("otra"); buena = C.BOVEDA.abrir("maestra-de-prueba-123")
    ok("Bóveda: rechaza clave mala y abre con la buena", (not mala) and buena)
paso(0.2, boveda)
paso(0.2, lambda: w.ir(U("login.html")))
paso(3, lambda: ok("Llave de rellenar visible en páginas con login", w.a_llave.isVisible()))
paso(0.2, lambda: w.rellenar_login())
paso(1, lambda: js("rell", "document.getElementById('u').value+'|'+document.getElementById('p').value"))
paso(0.5, lambda: ok("Rellenar usuario y contraseña", JS.get("rell") == "kongo|Secreta123!", JS.get("rell")))
paso(0.2, lambda: js("x", "document.getElementById('p').value='NuevaClave9!';document.getElementById('b').click()"))
paso(1.5, lambda: ok("Ofrecer guardar contraseña nueva", w.aviso.isVisible() and "Guardar" in w.aviso_txt.text(), w.aviso_txt.text()[:60]))
paso(0.1, lambda: w.aviso.hide())
# ── 8. descargas ──
paso(0.2, lambda: V().page().download(QUrl(U("datos.bin"))))
paso(0.2, lambda: V().page().download(QUrl(U("programa.sh"))))
def descargas():
    f = os.path.join(BASE, "Descargas", "datos.bin"); g = os.path.join(BASE, "Descargas", "programa.sh")
    ok("Descarga completa", os.path.exists(f) and os.path.getsize(f) == 2_000_000)
    ok("Archivo peligroso: aviso y sin permiso de ejecutar", os.path.exists(g) and not (os.stat(g).st_mode & 0o111))
    fila = w.p_botin.lista.itemWidget(w.p_botin.lista.item(w.p_botin.lista.count() - 1))
    real = hashlib.sha256(open(f, "rb").read()).hexdigest()
    filas = [w.p_botin.lista.itemWidget(w.p_botin.lista.item(i)) for i in range(w.p_botin.lista.count())]
    for fl in filas:
        if fl.ruta == f: fl._huella(); ok("Huella SHA-256 de la descarga", real in fl.estado.text())
paso(4, descargas)
# ── 9. herramientas ──
paso(0.2, lambda: w.ir(U("nota.html")))
paso(3, lambda: w.modo_lectura())
paso(2.5, lambda: ok("Modo lectura", V().title() == "Gran noticia", V().title()))
paso(0.2, lambda: w.cerrar_vela(w.velas.currentIndex()))
paso(0.5, lambda: w.captura())
paso(1, lambda: ok("Captura de pantalla", any(n.startswith("Captura") for n in os.listdir(os.path.join(BASE, "Descargas")))))
def pdf():
    from PyQt6.QtWidgets import QFileDialog
    QFileDialog.getSaveFileName = staticmethod(lambda *a, **k: (os.path.join(BASE, "pagina.pdf"), ""))
    w.imprimir_pdf()
paso(0.2, pdf)
paso(3, lambda: ok("Guardar como PDF", os.path.exists(os.path.join(BASE, "pagina.pdf")) and os.path.getsize(os.path.join(BASE, "pagina.pdf")) > 1000))
paso(0.2, lambda: w.ver_fuente())
paso(2, lambda: ok("Ver código fuente", V().url().toString().startswith("view-source:")))
paso(0.2, lambda: w.cerrar_vela(w.velas.currentIndex()))
paso(0.2, lambda: w.traducir())
paso(0.5, lambda: ok("Traducir página (abre el traductor)", "translate.google.com" in V().url().toString()))
paso(0.2, lambda: V().back())
paso(1, lambda: (w.a_oscuro.setChecked(True)))
paso(0.3, lambda: ok("Modo oscuro en páginas", C.ALMACEN.ajustes["oscuro"] is True))
paso(0.1, lambda: w.a_oscuro.setChecked(False))
# ── 10. pestañas ──
paso(0.2, lambda: (w.nueva_vela(QUrl(U("texto.html?1"))), w.nueva_vela(QUrl(U("texto.html?2")))))
paso(2, lambda: (w.fijar(w.velas.widget(w.velas.count() - 1))))
paso(0.3, lambda: ok("Fijar pestaña", w.velas.widget(0).fijada))
paso(0.2, lambda: w.velas.widget(1).page().setAudioMuted(True))
paso(0.3, lambda: ok("Silenciar pestaña", w.velas.widget(1).page().isAudioMuted()))
def cerrar_reabrir():
    n = w.velas.count(); w.cerrar_vela(n - 1); ok("Cerrar pestaña", w.velas.count() == n - 1)
    w.reabrir()
paso(0.2, cerrar_reabrir)
paso(1.5, lambda: ok("Reabrir pestaña cerrada", w.velas.count() >= 3, w.velas.count()))
# ── 11. emergentes, permisos ──
paso(0.2, lambda: w.ir(U("pop.html")))
paso(2.5, lambda: ok("Bloquear ventanas emergentes automáticas", w.aviso.isVisible() and "emergente" in w.aviso_txt.text()))
def clic():
    w.aviso.hide(); n = w.velas.count(); JS["n"] = n
    QTest.mouseClick(V().focusProxy() or V(), Qt.MouseButton.LeftButton, Qt.KeyboardModifier.NoModifier, QPoint(100, 100))
paso(0.2, clic)
paso(2, lambda: ok("Abrir emergentes cuando haces clic", w.velas.count() == JS["n"] + 1))
def permiso():
    C.ALMACEN.ajustes["permisos"]["127.0.0.1|Geolocation"] = False
    ok("Permisos recordados por sitio", V()._decidir("127.0.0.1", "Geolocation") is False)
paso(0.2, permiso)
# ── 12. sesión, dormir, actualización, DRM ──
paso(0.2, lambda: (C.guardar_sesion_ahora(), ok("Sesión guardada para recuperar", len(json.load(open(C.ALMACEN.dir / "sesion.json"))) >= 2)))
def dormir():
    actual = w.velas.currentIndex()
    for i in range(w.velas.count()): w.velas.widget(i).ultima_vez -= 20 * 60
    C.dormir_pestanas()
    dormidas = [w.velas.widget(i) for i in range(w.velas.count()) if w.velas.widget(i).dormida]
    ok("Dormir pestañas sin usar", len(dormidas) >= 1, "%d dormidas" % len(dormidas))
    JS["dorm"] = dormidas[0] if dormidas else None
paso(0.5, dormir)
def despertar():
    v = JS.get("dorm")
    if v: w.velas.setCurrentIndex(w.velas.indexOf(v)); ok("Despertar al volver a la pestaña", not v.dormida)
paso(0.3, despertar)
paso(0.2, lambda: (C.AVISOS.append(("6.10.0", "6.12.0")), C.avisar_motor(), ok("Aviso de actualización del motor", "actualización" in w.aviso_txt.text())))
paso(0.2, lambda: (w.aviso.hide(), C.revisar_drm(w, QUrl("https://www.netflix.com/")), ok("Ofrecer Widevine en Netflix", "Widevine" in w.aviso_txt.text())))
paso(0.2, lambda: w.aviso.hide())
# ── 13. configuración, borrar datos, extensiones, privada ──
def config():
    d = C.DialogoTimon(w); d.casillas["limpiar_params"].setChecked(True); d._guardar()
    ok("Configuración se guarda", json.load(open(C.ALMACEN.dir / "ajustes.json"))["limpiar_params"] is True)
    dl = C.DialogoExtensiones(w); ok("Administrador de extensiones disponible", dl.gestor is not None); dl.close()
    b = C.DialogoBorrar(w); b.rango.setCurrentIndex(4); b._borrar()
    ok("Borrar datos de navegación", len(C.ALMACEN.visitas()) == 0)
paso(0.3, config)
def privada():
    f = C.abrir_ventana(True); JS["priv"] = f; f.ir(U("texto.html?privado"))
paso(0.2, privada)
paso(3, lambda: ok("Ventana privada no deja historial", not any("privado" in r[1] for r in C.ALMACEN.visitas())))
paso(0.2, lambda: JS["priv"].close())
# ── 14. inicio 3D escondido suelta su escena ──
paso(0.2, lambda: (w.nueva_vela(QUrl("bucanero://puerto/"), fondo=True)))
def chequeo3d():
    v = w.velas.widget(w.velas.count() - 1)
    v.page().runJavaScript("(()=>{const c=document.getElementById('lienzo');const g=c&&(c.getContext('webgl2')||c.getContext('webgl'));return g?g.isContextLost():'sin'})()", lambda r: JS.__setitem__("lib", r))
paso(24, chequeo3d)
paso(1, lambda: ok("Inicio 3D en segundo plano suelta la memoria", JS.get("lib") is True, JS.get("lib")))

def fin():
    pasan = sum(1 for r in RES if r[1])
    print("\nRESUMEN: %d de %d pasan" % (pasan, len(RES)))
    json.dump(RES, open("/home/claude/resultado_verificacion.json", "w"), ensure_ascii=False)
    app.quit()

QTimer.singleShot(500, correr)
app.exec()
