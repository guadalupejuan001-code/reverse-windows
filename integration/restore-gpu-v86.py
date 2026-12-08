#!/usr/bin/env python3
"""Restore the preserved v82 sources and apply the reviewed GPU integration.

This repository's top-level source is older than the preserved v82 milestone.
Build only the checkout restored here; exact archive, patch, dependency and tree
hashes are verified before returning a clean, reproducible source checkout.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import shutil
import stat
import subprocess
import zipfile


def sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def git(repo, *args, data=None, env=None):
    return subprocess.run(
        ["git", "-c", "core.autocrlf=false", "-c", "core.filemode=false",
         "-c", "commit.gpgsign=false", "-C", str(repo), *args],
        # Keep commit-message bytes identical on Windows and POSIX. Text-mode
        # stdin would translate LF into CRLF on Windows and change the commit.
        input=None if data is None else data.encode("utf-8"), stdout=subprocess.PIPE,
        check=True, env=env).stdout.decode("utf-8").strip()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source-root", required=True, type=Path)
    parser.add_argument("--archive", type=Path,
                        help="Use the original joined source ZIP (local verification)")
    args = parser.parse_args()
    integration = Path(__file__).resolve().parent
    manifest = json.loads((integration / "gpu-v86-manifest.json").read_text(encoding="utf-8"))
    if manifest["schema"] != "reverse-prime-gpu-integration-v1":
        raise RuntimeError("Unexpected integration manifest")
    root = args.source_root.resolve()
    if root.exists() and any(root.iterdir()):
        raise RuntimeError(f"Source root must be empty: {root}")
    root.mkdir(parents=True, exist_ok=True)
    archive = args.archive.resolve() if args.archive else root / "v82-reloj-source.zip"
    if not args.archive:
        parts = integration.parent / manifest["archive"]["parts_directory"]
        expected = [f"{index:03d}.bin" for index in range(manifest["archive"]["part_count"])]
        if sorted(path.name for path in parts.glob("*.bin")) != expected:
            raise RuntimeError("Missing or extra preserved source archive parts")
        with archive.open("wb") as joined:
            for name in expected:
                with (parts / name).open("rb") as part:
                    shutil.copyfileobj(part, joined)
    if sha256(archive) != manifest["archive"]["sha256"]:
        raise RuntimeError("Preserved source archive SHA256 mismatch")
    patch = integration / manifest["patch"]["file"]
    if sha256(patch) != manifest["patch"]["sha256"]:
        raise RuntimeError("Integration patch SHA256 mismatch")
    with zipfile.ZipFile(archive) as sources:
        for item in sources.infolist():
            path = PurePosixPath(item.filename)
            mode = item.external_attr >> 16
            if (path.is_absolute() or ".." in path.parts or "\\" in item.filename
                    or not path.parts or path.parts[0] != "Fuentes"
                    or stat.S_ISLNK(mode)):
                raise RuntimeError(f"Unsafe source archive entry: {item.filename}")
        sources.extractall(root)
    prime = root / "Fuentes" / "Prime"
    for relative, expected in manifest["repositories"].items():
        repo = prime / relative
        if git(repo, "rev-parse", "HEAD") != expected:
            raise RuntimeError(f"Preserved source commit mismatch: {relative}")
        git(repo, "config", "core.autocrlf", "false")
        git(repo, "checkout", "--quiet", "--force", "--detach", expected)
    git(prime, "apply", "--check", "--index", str(patch))
    git(prime, "apply", "--index", str(patch))
    source = manifest["source"]
    tree = git(prime, "write-tree")
    if tree != source["tree"]:
        raise RuntimeError(f"Patched source tree mismatch: {tree}")
    env = dict(os.environ)
    for role in ("AUTHOR", "COMMITTER"):
        env[f"GIT_{role}_NAME"] = source["identity"]["name"]
        env[f"GIT_{role}_EMAIL"] = source["identity"]["email"]
        env[f"GIT_{role}_DATE"] = source["date"]
    commit = git(prime, "commit-tree", tree, "-p", manifest["repositories"]["."],
                 data=source["message"] + "\n", env=env)
    if commit != source["commit"]:
        raise RuntimeError(f"Reconstructed source commit mismatch: {commit}")
    git(prime, "update-ref", "HEAD", commit, manifest["repositories"]["."])
    if git(prime, "status", "--porcelain", "--untracked-files=normal"):
        raise RuntimeError("Reconstructed source checkout is not clean")
    for relative, expected in manifest["repositories"].items():
        if relative != "." and git(prime / relative, "rev-parse", "HEAD") != expected:
            raise RuntimeError(f"Dependency changed: {relative}")
    subprocess.run([os.sys.executable, str(prime / "scripts" / "verify_deps.py")], check=True)
    receipt = {"schema": manifest["schema"], "source": str(prime),
               "commit": commit, "tree": tree,
               "archive_sha256": sha256(archive), "patch_sha256": sha256(patch)}
    (root / "restore-receipt.json").write_text(json.dumps(receipt, indent=2) + "\n", encoding="utf-8")
    print("PRIME_GPU_SOURCE_RESTORE_PASS " + json.dumps(receipt), flush=True)


if __name__ == "__main__":
    main()
