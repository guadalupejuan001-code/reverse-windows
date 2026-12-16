#!/usr/bin/env python3
"""Recrea el control A y la candidata B en directorios nuevos, sin editar el checkout."""
import argparse
from pathlib import Path
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parent
sources = json.loads((root / "origenes.json").read_text())
args = argparse.ArgumentParser(description=__doc__)
args.add_argument("--solo-banco", action="store_true", help="Fuentes locales para los ensayos de host, sin descargar otros proyectos")
args.add_argument("--destino", type=Path, default=root, help="Carpeta del banco de trabajo")
opts = args.parse_args()
target = opts.destino.resolve()
target.mkdir(exist_ok=True, parents=True)
env = dict(os.environ)
for key in ("GIT_DIR", "GIT_WORK_TREE", "GIT_INDEX_FILE", "GIT_OBJECT_DIRECTORY"):
    env.pop(key, None)
if any((target / path).exists() for path in ("base","lab")):
    sys.exit("Conservé base y lab. Usa --destino con otra carpeta para una copia nueva.")

def git(path, *arguments, stdin=None):
    return subprocess.check_output(["git","-c","core.autocrlf=false","-c","core.filemode=true",
                                    "-c","core.hooksPath=/dev/null", *arguments],
                                   input=stdin, cwd=path, env=env).decode().strip()

def verify(base, manifest):
    for line in manifest.read_text().splitlines():
        digest, file = line.split("  ", 1)
        path = base / file
        if not path.is_file() or hashlib.sha256(path.read_bytes()).hexdigest() != digest:
            sys.exit("Falla la huella SHA-256 de " + file)

def source_of(name):
    return root / "Prime" if name == "Prime" else root / "componentes" / name

def restore(name, path):
    spec = sources[name]
    source = source_of(name)
    path.mkdir(parents=True, exist_ok=True)
    if not opts.solo_banco:
        git(path, "init", "-q")
        if spec["origen"]:
            print("Recuperando", name, spec["origen"], flush=True)
            git(path, "fetch","-q","--depth=1","--no-tags",
                "https://github.com/guadalupejuan001-code/" + name + ".git", spec["origen"])
            if git(path,"rev-parse","FETCH_HEAD") != spec["origen"]:
                sys.exit("Referencia inesperada en " + name)
            git(path,"checkout","--detach","-q","FETCH_HEAD")
    shutil.copytree(source, path, dirs_exist_ok=True, ignore=shutil.ignore_patterns(".git","__pycache__"))
    for file in source.rglob("*"):
        if file.is_file() and ".git" not in file.parts and "__pycache__" not in file.parts:
            rel = file.relative_to(source)
            (path/rel).chmod(0o755 if rel.as_posix() in spec["ejecutables"] else 0o644)
    if opts.solo_banco:
        return
    # Solo se indexan las fuentes de esta entrega. El árbol completo debe coincidir.
    files = [x.relative_to(source).as_posix() for x in source.rglob("*")
             if x.is_file() and ".git" not in x.parts and "__pycache__" not in x.parts]
    git(path, "add", "-f", "--", *files)
    if git(path,"write-tree") != spec["tree"]:
        sys.exit("Árbol Git inesperado en " + name)
    if "metadatos" in spec:
        # Objeto original de la instantánea, con su padre histórico fuera del clon superficial.
        oid = git(path, "hash-object","-t","commit","-w","--stdin", stdin=spec["metadatos"].encode())
        if oid != spec["commit"]:
            sys.exit("Objeto original incorrecto en " + name)
        shallow = path / ".git/shallow"
        boundaries = set(shallow.read_text().splitlines()) if shallow.is_file() else set()
        parent = next(item.split()[1] for item in spec["metadatos"].splitlines() if item.startswith("parent "))
        if parent != spec["origen"]:
            boundaries.add(oid)
        shallow.write_text("".join(key+"\n" for key in sorted(boundaries)))
        git(path,"checkout","-q","--detach",oid)
    if git(path,"rev-parse","HEAD") != spec["commit"] or git(path,"status","--porcelain"):
        sys.exit("Revisión incorrecta o modificada en " + name)
    git(path,"fsck","--no-dangling","--no-progress")
    print("Verificado", name, spec["commit"], flush=True)

def reverse_patch(directory, name):
    for check in (["--check"], []):
        git(directory, "apply", "-R", *check, str(root/"parches"/(name+".patch")))

verify(root, root/"SHA256SUMS")
with tempfile.TemporaryDirectory(prefix="preparar-", dir=target) as temp:
    dest = Path(temp)
    env["GIT_CEILING_DIRECTORIES"] = str(dest)
    p = dest/"lab/Prime"
    for part in sources:
        restore(part, p if part=="Prime" else p/"deps"/part)
    verify(p, root/"parches/fuentes.sha256")
    if not opts.solo_banco:
        subprocess.run([sys.executable,"-B",str(p/"scripts/verify_deps.py")],cwd=p,env=env,check=True)
    base = dest/"base"
    shutil.copytree(p,base,ignore=shutil.ignore_patterns(".git"))
    reverse_patch(base/"deps/mundo-X", "mundo-X")
    reverse_patch(base, "Prime")
    reverse_patch(base, "config")
    verify(base, root/"parches/control.sha256")
    if (base/"deps/mundo-X/pc-android/native/x86_laplace_frontier.inc").exists():
        sys.exit("Se detectó la segunda fase en el control")
    shutil.copytree(root/"deduccion",dest/"lab/deduccion")
    shutil.copy2(root/"bench/build.sh",dest/"lab/build.sh")
    if target != root:
        shutil.copytree(root/"bench",target/"bench")
    (dest/"base").rename(target/"base")
    (dest/"lab").rename(target/"lab")
print("A", target/"base")
print("B", target/"lab/Prime")
if opts.solo_banco:
    print("Modo de banco local. Para CMake y Android prepara otra carpeta sin --solo-banco.")
