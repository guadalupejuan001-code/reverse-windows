"""Observa solo los diagnósticos y el framebuffer del equipo aislado."""
import json, os, shutil, subprocess, sys, time
from pathlib import Path
from PIL import Image

root = Path(os.environ["RUNNER_TEMP"])
out = root / "capturas"
work = root / "disco"
dest = root / "registro"
limit = int(sys.argv[1])
stop = time.monotonic() + (limit or 9300) + 180
started = time.monotonic()
while True:
    finished = (root / "retorno").exists()
    for item in sorted(out.glob("c[0-9]*/listo")):
        shot = item.parent
        target = dest / shot.name
        if (target / "estado.json").exists():
            continue
        target.mkdir(exist_ok=True)
        state = json.loads((shot / "estado.json").read_text())
        boot = state["windows_boot"]
        print(shot.name, item.read_text().strip(), boot, state["laplace"]["steps"], flush=True)
        for name in ("detalle.json", "listo", "formas.txt"):
            if (shot / name).exists():
                shutil.copyfile(shot / name, target / name)
        if (shot / "pantalla.ppm").exists():
            with Image.open(shot / "pantalla.ppm") as frame:
                frame.save(target / "pantalla.png")
            if boot["stage"] == "windows_userspace":
                try:
                    result = subprocess.run(["tesseract", str(target / "pantalla.png"), "stdout", "-l", "spa", "--psm", "11"],
                                            stdout=subprocess.PIPE, timeout=12, text=True)
                    text = result.stdout
                    (target / "ocr.txt").write_text(text)
                    recogn = text.casefold()
                    # Parar solo si se reconocen los controles del instalador. Sin pulsaciones.
                    if (("idioma" in recogn and "teclado" in recogn and "siguiente" in recogn) or
                        ("instalar ahora" in recogn and "reparar" in recogn) or
                        ("teclado" in recogn and "idioma" in recogn and "formato" in recogn)):
                        (work / "detener").touch()
                except (OSError, subprocess.TimeoutExpired):
                    print("No se pudo leer el texto. Se conserva la captura.")
        shutil.copyfile(shot / "estado.json", target / "estado.json")
    for name in ("tiempos.csv", "operaciones.csv", "ultimo", "fin"):
        if (out / name).exists():
            shutil.copyfile(out / name, dest / name)
    if finished:
        shutil.copyfile(root / "retorno", dest / "retorno")
        print((dest / "motor.log").read_text()[-1400:])
        if (root / "retorno").read_text().strip() != "0":
            raise SystemExit("Fallo de la prueba. Consultar motor.log.")
        if not (dest / "fin").exists():
            raise SystemExit("Fin sin diagnóstico")
        break
    if limit and (out / "ultimo").exists():
        elapsed = int((out / (out / "ultimo").read_text().strip() / "listo").read_text())
        if elapsed >= limit * 1000:
            break
    if time.monotonic() > stop:
        raise SystemExit("Sin avance del motor")
    time.sleep(3)
