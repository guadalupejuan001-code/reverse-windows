#!/usr/bin/env python3
"""Export exact v87 sources and an offline-restorable minimal Git identity.

Only Python's standard library and Git are required. Source repositories are
read-only. The final ZIP is extracted into a fresh temporary directory and its
bundles, worktrees and dependency pins are verified before it is delivered.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import re
import shutil
import stat
import subprocess
import sys
import tarfile
import tempfile
import time
import zipfile


PRIME = "7406af325eb63084f9d765abe97a3a755664d71e"
PINS = {
    "mundo_x": "1969c8bf6f216ca862e3224721bc9856e63b4159",
    "gpu_virtual": "d97b64a838113480898bde75b423c0e7ff3916c4",
    "qssd": "de67569bf1cbb37bff3eb283a417c09f61e1a854",
    "reverse_pc": "d1f510eaa8d1122f5374c9a7cbbce2e62d5dbcb7",
}
BASELINE = "5510a3f3a9bb4487cee7a42dfb34b9894bf7b339"
BASELINE_TREE = "8bce78934169851761fc45fa4d491e7fa4d6e043"
PACKAGE = "FUENTES-v87"
ZIP_NAME = "01-FUENTES-EXACTAS-v87.zip"
MANIFEST_NAME = "MANIFIESTO-FUENTES-v87.json"
RESTORER_NAME = "RESTAURAR-GIT-OFFLINE.py"
REF_CURRENT = "refs/heads/claude-v87"
REF_BASELINE = "refs/heads/benchmark-v86"


RESTORER = r'''#!/usr/bin/env python3
"""Restore the exact exported Git identities using only local bundle files."""
import argparse
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import subprocess
import sys

ROOT = Path(__file__).resolve().parent

def require(value, message):
    if not value:
        raise RuntimeError(message)

def environment():
    result = {k: v for k, v in os.environ.items() if not k.startswith("GIT_")}
    result.update(GIT_CONFIG_NOSYSTEM="1", GIT_CONFIG_GLOBAL=os.devnull,
                  GIT_NO_REPLACE_OBJECTS="1", GIT_TERMINAL_PROMPT="0")
    return result

def git(directory, *args):
    result = subprocess.run(["git", "-c", "protocol.allow=never", "-c", "core.autocrlf=false",
                             "-C", str(directory), *args], env=environment(),
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    if result.returncode:
        raise RuntimeError("git " + " ".join(args) + ": " + result.stderr.strip())
    return result.stdout.strip()

def local_path(relative):
    value = PurePosixPath(relative)
    require(not value.is_absolute() and ".." not in value.parts and ".git" not in value.parts,
            "Unsafe manifest path: " + relative)
    return ROOT.joinpath(*value.parts)

def content(path, mode):
    if mode == "120000":
        if path.is_symlink():
            return os.readlink(path).encode("utf-8", "surrogateescape")
        # Python/Windows ZIP extraction may retain a symlink as its target text.
        return path.read_bytes()
    require(path.is_file() and not path.is_symlink(), "Missing/non-regular source: " + str(path))
    return path.read_bytes()

def verify_files(component, fix_modes):
    base = local_path(component["path"])
    for item in component["files"]:
        relative = PurePosixPath(item["path"])
        require(not relative.is_absolute() and ".." not in relative.parts and ".git" not in relative.parts,
                "Unsafe source path")
        path = base.joinpath(*relative.parts)
        data = content(path, item["mode"])
        require(len(data) == item["bytes"] and hashlib.sha256(data).hexdigest() == item["sha256"],
                "Exported source differs: " + component["key"] + "/" + item["path"])
        require(hashlib.sha1(b"blob " + str(len(data)).encode() + b"\0" + data).hexdigest() == item["git_blob"],
                "Git blob identity differs: " + item["path"])
        if fix_modes and item["mode"] == "120000" and not path.is_symlink():
            target = data.decode("utf-8", "surrogateescape")
            require(not Path(target).is_absolute(), "Absolute symlink is not supported")
            path.unlink()
            path.symlink_to(target)
        elif fix_modes and os.name != "nt" and item["mode"] != "120000":
            path.chmod(0o755 if item["mode"] == "100755" else 0o644)

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--verify-only", action="store_true", help="Verify an already restored export")
    args = parser.parse_args()
    manifest = json.loads((ROOT / "MANIFIESTO-FUENTES-v87.json").read_text())
    require(manifest["schema"] == "reverse-v87-exact-source-export-v1", "Unknown manifest schema")
    bundles = {item["path"]: item for item in manifest["bundles"]}
    for item in bundles.values():
        data = local_path(item["path"]).read_bytes()
        require(len(data) == item["bytes"] and hashlib.sha256(data).hexdigest() == item["sha256"],
                "Bundle checksum differs: " + item["path"])
    # Validate all files before initializing any repository. Never reset or
    # overwrite an existing checkout or silently discard a Claude/user edit.
    for component in manifest["components"]:
        verify_files(component, fix_modes=not args.verify_only)
    for component in manifest["components"]:
        base = local_path(component["path"])
        bundle = bundles[component["bundle"]]
        directory = base / ".git"
        if not directory.exists():
            require(not args.verify_only, "Git identity not restored: " + component["key"])
            git(base, "-c", "init.defaultBranch=claude-v87", "init", "--quiet", "--template=")
            # Bundle v2 carries objects and refs, not a shallow boundary. The
            # explicit sidecar boundary is essential before importing objects.
            (directory / "shallow").write_text("".join(sha + "\n" for sha in bundle["shallow_boundaries"]))
            git(base, "bundle", "unbundle", str(local_path(component["bundle"])))
            for ref, sha in bundle["refs"].items():
                git(base, "update-ref", ref, sha)
            git(base, "symbolic-ref", "HEAD", component["ref"])
            git(base, "read-tree", "HEAD")
        require(git(base, "rev-parse", "HEAD") == component["commit"], "Wrong HEAD: " + component["key"])
        require(git(base, "rev-parse", "HEAD^{tree}") == component["tree"], "Wrong tree: " + component["key"])
        require(git(base, "write-tree") == component["tree"], "Wrong index: " + component["key"])
        require(not git(base, "status", "--porcelain", "--untracked-files=no"),
                "Tracked worktree is modified: " + component["key"])
        git(base, "bundle", "verify", str(local_path(component["bundle"])))
        git(base, "fsck", "--full", "--no-reflogs")
        print("SOURCE_VERIFIED", component["key"], component["commit"], component["tree"],
              "files=" + str(component["file_count"]), "bytes=" + str(component["source_bytes"]), flush=True)
    process = subprocess.run([sys.executable, str(ROOT / "Prime/scripts/verify_deps.py")],
                             cwd=ROOT, env=environment())
    require(process.returncode == 0, "Pinned dependency verification failed")
    print("FUENTES_V87_OFFLINE_RESTORE_VERIFIED checkouts=" + str(len(manifest["components"])) +
          " network=0 source_files=" + str(manifest["source_file_count"]), flush=True)

if __name__ == "__main__":
    try:
        main()
    except (RuntimeError, OSError, ValueError, KeyError) as error:
        raise SystemExit("FUENTES_V87_REJECTED: " + str(error)) from error
'''


README = """# Fuentes exactas de REVERSE Windows / Mundo X v87

Este paquete contiene los archivos versionados exactos de Prime v87, sus cuatro
dependencias fijadas y el baseline Mundo X v86 usado para comparar el JIT.
Incluye código, pruebas, documentación, assets propios y scripts versionados.
Cada árbol de trabajo procede de `git archive` del commit indicado.

## Restaurar la identidad Git sin Internet

Extrae todo el ZIP y, desde `FUENTES-v87`, ejecuta:

```bash
python3 RESTAURAR-GIT-OFFLINE.py
```

Requiere Python 3 y Git. No instala herramientas, no compila y no utiliza red.
Comprueba checksums y blobs, importa los bundles, restaura HEAD/tree/index de
los seis checkouts, ejecuta `git fsck` y termina con la verificación de las
cuatro dependencias de Prime. La segunda ejecución sólo verifica identidades
ya restauradas. Para exigir que existan previamente:

```bash
python3 RESTAURAR-GIT-OFFLINE.py --verify-only
python3 Prime/scripts/verify_deps.py
```

Haz la restauración antes de editar. El script rechaza archivos cambiados y
HEADs distintos; no hace reset ni sobrescribe modificaciones. Linux, macOS o
WSL conservan naturalmente los permisos ejecutables; el restaurador también
repone los modos Git después de una extracción ZIP que los haya omitido.

## Qué conserva y qué no conserva Git

- `Prime/` y sus cuatro `deps/` conservan los SHA y árboles del manifiesto.
- `baselines/mundo-X-v86/` conserva el SHA 5510 usado por el A/B.
- Los bundles contienen sólo los commits exportados y sus árboles/blobs. El
  bundle Mundo X contiene dos referencias, actual y baseline; los otros,
  una. Las fronteras shallow se registran explícitamente en el manifiesto.
- No es una copia de toda la historia. Los objetos commit originales conservan
  sus identificadores y padres registrados; los ancestros no incluidos siguen
  ausentes. Usa el restaurador: un bundle aislado no transporta esa frontera.
- No se copia `.git/config`, remotes, credenciales, hooks, reflogs ni índices
  originales. El restaurador crea configuración Git local nueva sin remotes.
- No se incluyen directorios de compilación, caches, APK, ISO de Windows,
  discos de una VM, SDK/NDK/WDK ni binarios producidos durante esta sesión.
  La evidencia histórica y assets que ya forman parte de los commits sí se
  conservan para no alterar sus árboles.

## Repetir el benchmark ARM64

El baseline ya está incluido; no hace falta descargarlo. El benchmark exige
un host AArch64 nativo. No interpreta x86 o QEMU como evidencia equivalente.
Con CMake, C++17, Python, Git y los requisitos anfitriones de Prime instalados:

```bash
cmake -S Prime -B build-arm64 -DCMAKE_BUILD_TYPE=Release \\
  -DCMAKE_CXX_FLAGS_RELEASE='-O2 -DNDEBUG' -DBUILD_TESTING=ON \\
  -DREVERSE_WINDOWS_GLES_GUEST=OFF -DREVERSE_WINDOWS_RAM_BUS_BITS=256 \\
  -DREVERSE_WINDOWS_EXPERIMENTAL_RAM_READ_SPANS=ON \\
  -DREVERSE_WINDOWS_CI_MULSUB32_HOOK=ON
cmake --build build-arm64 --parallel 2 --target \\
  reverse_windows_mulx_adx_cache_test reverse_windows_qram_qssd_seed_dma_bench \\
  reverse_windows_ci_mulsub32_smp_test reverse_windows_ci_mulsub32_handoff_test
python3 Prime/scripts/bench_runtime_v87.py --candidate Prime \\
  --baseline-mundo-x baselines/mundo-X-v86 --candidate-build build-arm64 \\
  --output benchmark-v87 --repetitions 5
```

El exportador valida la restauración y las dependencias, sin compilar de nuevo
estos objetivos. Los resultados originales de CI y el APK van en los otros
ZIP del handoff. Este paquete no convierte la GPU parcial en un controlador
WDDM completo ni demuestra rendimiento nuevo en un teléfono.

## Inventario

`MANIFIESTO-FUENTES-v87.json` contiene commits, árboles, modos Git, cantidad y
tamaño de archivos, SHA-256 por archivo, blob Git y checksum de cada bundle.
`SHA256SUMS` permite comprobar los archivos del paquete sin restaurar Git.
Las instrucciones AGENTS.md originales permanecen en los repos que las tienen.
"""


def require(value, message):
    if not value:
        raise RuntimeError(message)


def environment():
    result = {k: v for k, v in os.environ.items() if not k.startswith("GIT_")}
    result.update(GIT_CONFIG_NOSYSTEM="1", GIT_CONFIG_GLOBAL=os.devnull,
                  GIT_NO_REPLACE_OBJECTS="1", GIT_TERMINAL_PROMPT="0")
    return result


def run(command, env=None, binary=False):
    result = subprocess.run([str(x) for x in command], env=env or environment(),
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=not binary)
    if result.returncode:
        detail = result.stderr.decode(errors="replace") if binary else result.stderr
        raise RuntimeError("Command failed: " + " ".join(str(x) for x in command) + "\n" + detail)
    return result.stdout if binary else result.stdout.strip()


def git(repo, *args, **kwargs):
    return run(["git", "-C", repo, *args], **kwargs)


def sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def safe_path(value):
    path = PurePosixPath(value)
    require(not path.is_absolute() and ".." not in path.parts and ".git" not in path.parts,
            "Unsafe archived path: " + value)
    return path


def archive(repo, commit, destination, temporary):
    target = temporary / (destination.name + "-" + commit[:12] + ".tar")
    git(repo, "archive", "--format=tar", "--output=" + str(target), commit)
    destination.mkdir(parents=True, exist_ok=True)
    with tarfile.open(target) as source:
        for item in source:
            relative = safe_path(item.name)
            path = destination.joinpath(*relative.parts)
            if item.isdir():
                path.mkdir(parents=True, exist_ok=True)
            elif item.isfile():
                path.parent.mkdir(parents=True, exist_ok=True)
                with source.extractfile(item) as incoming, path.open("wb") as outgoing:
                    shutil.copyfileobj(incoming, outgoing)
                path.chmod(0o755 if item.mode & 0o111 else 0o644)
            elif item.issym():
                require(not PurePosixPath(item.linkname).is_absolute(), "Absolute symlink")
                path.parent.mkdir(parents=True, exist_ok=True)
                path.symlink_to(item.linkname)
                require(path.resolve().is_relative_to(destination.resolve()), "Symlink leaves source tree")
            else:
                raise RuntimeError("Unsupported archive entry: " + item.name)
    return target.stat().st_size


def inventory(repo, commit, destination):
    result = []
    raw = git(repo, "ls-tree", "-lr", "-z", commit, binary=True)
    token = re.compile(rb"(?:gh[pousr]_[A-Za-z0-9]{30,}|github_pat_[A-Za-z0-9_]{50,}|AKIA[0-9A-Z]{16}|xox[baprs]-[A-Za-z0-9-]{25,})")
    for line in raw.split(b"\0"):
        if not line:
            continue
        header, filename = line.split(b"\t", 1)
        mode, kind, oid, size = header.decode("ascii").split()
        name = filename.decode("utf-8")
        relative = safe_path(name)
        require(kind == "blob" and mode in ("100644", "100755", "120000"), "Unsupported Git entry: " + name)
        require(not any(p in ("build", "dist", "node_modules", "__pycache__", ".gradle", ".cache") for p in relative.parts[:-1]),
                "Tracked build/cache directory needs review: " + name)
        require(relative.name not in (".git-credentials", ".netrc", "id_rsa", "id_ed25519"),
                "Credential filename needs review: " + name)
        path = destination.joinpath(*relative.parts)
        data = os.readlink(path).encode("utf-8") if mode == "120000" else path.read_bytes()
        require(len(data) == int(size), "Archive size differs: " + name)
        require(hashlib.sha1(b"blob " + size.encode() + b"\0" + data).hexdigest() == oid,
                "Archive blob differs (export attributes?): " + name)
        require(not token.search(data), "Credential-shaped literal needs review: " + name)
        result.append({"path": name, "mode": mode, "bytes": len(data), "git_blob": oid,
                       "sha256": hashlib.sha256(data).hexdigest()})
    require(len(result) == sum(1 for p in destination.rglob("*") if p.is_file() or p.is_symlink()),
            "Archive inventory differs")
    return result


def make_bundle(repo, heads, destination, temporary):
    snapshot = temporary / (destination.stem + ".git")
    run(["git", "-c", "init.defaultBranch=claude-v87", "init", "--bare", "--quiet", "--template=", snapshot])
    boundaries = sorted(set(heads.values()))
    (snapshot / "shallow").write_text("".join(value + "\n" for value in boundaries))
    objects = Path(git(repo, "rev-parse", "--git-path", "objects"))
    if not objects.is_absolute():
        objects = repo / objects
    env = environment()
    env["GIT_ALTERNATE_OBJECT_DIRECTORIES"] = str(objects.resolve())
    for ref, commit in heads.items():
        git(snapshot, "update-ref", ref, commit, env=env)
    git(snapshot, "-c", "pack.threads=1", "bundle", "create", "--quiet", "--version=2",
        destination, *heads, env=env)
    refs = dict(line.split(" ", 1)[::-1] for line in git(repo, "bundle", "list-heads", destination).splitlines())
    require(refs == heads, "Bundle refs differ")
    return {"path": "git-bundles/" + destination.name, "format": "git-bundle-v2",
            "history": "explicit-shallow-snapshots", "shallow_boundaries": boundaries,
            "refs": heads, "included_commits": len(boundaries),
            "bytes": destination.stat().st_size, "sha256": sha256(destination)}


def make_zip(root, destination, epoch):
    date = time.gmtime(max(epoch, 315532800))[:6]
    with zipfile.ZipFile(destination, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as output:
        for path in sorted(p for p in root.rglob("*") if p.is_file() or p.is_symlink()):
            relative = path.relative_to(root.parent).as_posix()
            require(".git" not in PurePosixPath(relative).parts, "Git config/object directory leaked")
            data = os.readlink(path).encode() if path.is_symlink() else path.read_bytes()
            entry = zipfile.ZipInfo(relative, date_time=date)
            entry.create_system = 3
            mode = stat.S_IFLNK | 0o777 if path.is_symlink() else stat.S_IFREG | (0o755 if path.stat().st_mode & 0o111 else 0o644)
            entry.external_attr = mode << 16
            entry.compress_type = zipfile.ZIP_DEFLATED
            output.writestr(entry, data, compress_type=zipfile.ZIP_DEFLATED, compresslevel=9)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--prime", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    prime, output = args.prime.resolve(), args.output.resolve()
    require(git(prime, "rev-parse", "HEAD") == PRIME, "Prime HEAD differs from approved v87")
    require(not git(prime, "status", "--porcelain", "--untracked-files=normal"), "Prime tree is not clean")
    lock = json.loads((prime / "config/dependencies.lock.json").read_text())
    require({r["key"]: r["commit"] for r in lock["components"]} == PINS, "Dependency lock differs")
    components = [{"key": "prime", "path": "Prime", "commit": PRIME, "source": prime,
                   "bundle_key": "prime", "ref": REF_CURRENT, "role": "current-integration"}]
    for item in lock["components"]:
        source = prime / item["checkout"]
        require(git(source, "rev-parse", "HEAD") == item["commit"], "Dependency HEAD differs: " + item["key"])
        require(not git(source, "status", "--porcelain", "--untracked-files=normal"), "Dirty dependency: " + item["key"])
        components.append({"key": item["key"], "path": "Prime/" + item["checkout"],
                           "commit": item["commit"], "source": source, "bundle_key": item["key"],
                           "ref": REF_CURRENT, "role": "current-pinned-dependency"})
    mundo = prime / "deps/mundo-X"
    require(git(mundo, "rev-parse", BASELINE + "^{tree}") == BASELINE_TREE,
            "Captured baseline object is missing or differs")
    components.append({"key": "mundo_x_baseline_v86", "path": "baselines/mundo-X-v86",
                       "commit": BASELINE, "source": mundo, "bundle_key": "mundo_x",
                       "ref": REF_BASELINE, "role": "historical-benchmark-baseline"})
    epoch = int(git(prime, "show", "-s", "--format=%ct", PRIME))
    output.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="v87-source-export-") as temporary:
        temporary = Path(temporary)
        root = temporary / PACKAGE
        (root / "git-bundles").mkdir(parents=True)
        manifest = {"schema": "reverse-v87-exact-source-export-v1", "release": "runtime-v87",
                    "archive_method": "git archive exact commit", "components": [], "bundles": [],
                    "restore": RESTORER_NAME, "baseline_included": True,
                    "source_repository_configuration_included": False,
                    "history_scope": "only the six declared snapshot commits; no complete ancestral history"}
        # Prime is archived before dependencies are placed beneath it.
        for item in components:
            destination = root / item["path"]
            archive(item["source"], item["commit"], destination, temporary)
            files = inventory(item["source"], item["commit"], destination)
            record = {key: value for key, value in item.items() if key not in ("source", "bundle_key")}
            record.update(tree=git(item["source"], "rev-parse", item["commit"] + "^{tree}"),
                          bundle="git-bundles/" + item["bundle_key"] + ".bundle",
                          file_count=len(files), source_bytes=sum(value["bytes"] for value in files), files=files)
            manifest["components"].append(record)
            print("ARCHIVED", record["key"], record["commit"], "files=" + str(len(files)), flush=True)
        for key in ("prime", *PINS):
            selected = [item for item in components if item["bundle_key"] == key]
            heads = {item["ref"]: item["commit"] for item in selected}
            bundle = make_bundle(selected[0]["source"], heads, root / "git-bundles" / (key + ".bundle"), temporary)
            manifest["bundles"].append(bundle)
            print("BUNDLED", key, "commits=" + str(bundle["included_commits"]), "bytes=" + str(bundle["bytes"]), flush=True)
        manifest["source_file_count"] = sum(row["file_count"] for row in manifest["components"])
        manifest["source_bytes"] = sum(row["source_bytes"] for row in manifest["components"])
        manifest["bundle_bytes"] = sum(row["bytes"] for row in manifest["bundles"])
        (root / MANIFEST_NAME).write_text(json.dumps(manifest, indent=2, ensure_ascii=False) + "\n")
        (root / RESTORER_NAME).write_text(RESTORER)
        (root / RESTORER_NAME).chmod(0o755)
        (root / "LEEME-FUENTES.md").write_text(README)
        sums = []
        for path in sorted(p for p in root.rglob("*") if p.is_file() or p.is_symlink()):
            data = os.readlink(path).encode() if path.is_symlink() else path.read_bytes()
            sums.append(hashlib.sha256(data).hexdigest() + "  " + path.relative_to(root).as_posix())
        (root / "SHA256SUMS").write_text("\n".join(sums) + "\n")
        zip_path = temporary / ZIP_NAME
        make_zip(root, zip_path, epoch)
        verification_root = temporary / "extracted-check"
        with zipfile.ZipFile(zip_path) as package:
            require(package.testzip() is None, "ZIP CRC check failed")
            package.extractall(verification_root)
        restored = verification_root / PACKAGE
        log = run([sys.executable, restored / RESTORER_NAME]) + "\n"
        log += run([sys.executable, restored / RESTORER_NAME, "--verify-only"]) + "\n"
        # None of the six original checkouts was changed by export or validation.
        for item in components:
            if item["role"] != "historical-benchmark-baseline":
                require(git(item["source"], "rev-parse", "HEAD") == item["commit"] and
                        not git(item["source"], "status", "--porcelain", "--untracked-files=normal"),
                        "Source repository changed during export: " + item["key"])
        final = output / ZIP_NAME
        shutil.copyfile(zip_path, final)
        shutil.copyfile(root / MANIFEST_NAME, output / MANIFEST_NAME)
        (output / "FUENTES-v87-restore-verification.log").write_text(log)
        checksum = sha256(final)
        (output / (ZIP_NAME + ".sha256")).write_text(checksum + "  " + ZIP_NAME + "\n")
        result = {"status": "PASS", "zip": str(final), "zip_bytes": final.stat().st_size,
                  "zip_sha256": checksum, "source_files": manifest["source_file_count"],
                  "source_bytes": manifest["source_bytes"], "bundle_bytes": manifest["bundle_bytes"],
                  "checkouts": len(components), "bundles": len(manifest["bundles"]),
                  "restoration_verified": True, "verify_deps_passed": True, "compilation_run": False}
        (output / "FUENTES-v87-export-result.json").write_text(json.dumps(result, indent=2) + "\n")
        print(json.dumps(result), flush=True)


if __name__ == "__main__":
    try:
        main()
    except (RuntimeError, OSError, ValueError, KeyError) as error:
        raise SystemExit("V87_SOURCE_EXPORT_REJECTED: " + str(error)) from error
