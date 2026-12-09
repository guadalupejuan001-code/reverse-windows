#!/usr/bin/env python3
"""Restore verified Laplace 5 sources and construct the exact bus512 candidate.

The required --output directory must be new. It receives base/Fuentes/Prime,
candidate/Prime and receipts. Candidate worktrees share the restored base's
Git objects, so retain the whole output directory. No network is used.
"""
from __future__ import annotations

import argparse
import hashlib
import io
import json
import os
from pathlib import Path, PurePosixPath
import stat
import subprocess
import sys
import tempfile
import zipfile


SOURCE_SHA256 = "148b2dae0f5a73a592d135a7d6fb96b8432f24e980cd959b2ac9e20e69f830aa"
SOURCE_PARTS = 28
BASE_PINS = {
    ".": "9769a9c8b4fb65b141fc44777f089020ae562c3f",
    "deps/mundo-X": "e717cc0807e4d81ad986941aaef4e9f43ba25b2e",
    "deps/GPU-VIRTUAL": "d97b64a838113480898bde75b423c0e7ff3916c4",
    "deps/Virtual-qSSD-": "de67569bf1cbb37bff3eb283a417c09f61e1a854",
    "deps/REVERSE-PC": "d1f510eaa8d1122f5374c9a7cbbce2e62d5dbcb7",
}
ENV = {key: value for key, value in os.environ.items() if not key.startswith("GIT_")}
ENV.update(GIT_CONFIG_NOSYSTEM="1", GIT_CONFIG_GLOBAL=os.devnull,
           GIT_TERMINAL_PROMPT="0", GIT_OPTIONAL_LOCKS="0")


def require(condition, reason):
    if not condition:
        raise RuntimeError(reason)


def git(repo, hooks, *args):
    result = subprocess.run(
        ["git", "-c", "core.autocrlf=false", "-c", "core.filemode=true",
         "-c", "core.fsmonitor=false", "-c", "core.hooksPath=" + str(hooks),
         "-C", str(repo), *args], check=True, env=ENV,
        stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    return result.stdout


def validate_members(archive):
    names = set()
    for entry in archive.infolist():
        path = PurePosixPath(entry.filename)
        require(entry.filename and "\\" not in entry.filename and
                not path.is_absolute() and ".." not in path.parts and
                path.parts[0] == "Fuentes" and
                (len(path.parts) == 1 or path.parts[1] == "Prime"),
                "Unsafe source archive path: " + repr(entry.filename))
        require(entry.filename not in names, "Duplicate source archive entry")
        names.add(entry.filename)
        kind = stat.S_IFMT(entry.external_attr >> 16)
        require(kind in (0, stat.S_IFREG, stat.S_IFDIR),
                "Source archive contains a link or special file: " + entry.filename)


def restore_modes(repo, hooks):
    # ZipFile extraction does not restore executable bits. Git's index is the
    # authority for tracked file modes, including scripts used by later jobs.
    for record in git(repo, hooks, "ls-files", "--stage", "-z").split(b"\0"):
        if not record:
            continue
        metadata, raw_path = record.split(b"\t", 1)
        mode, _, stage = metadata.split()
        require(stage == b"0", "Restored Git index has conflicts")
        if mode in (b"100644", b"100755"):
            path = repo / os.fsdecode(raw_path)
            require(not path.is_symlink(), "Unexpected tracked-file symlink")
            path.chmod(0o755 if mode == b"100755" else 0o644)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    bundle = Path(__file__).resolve().parent
    parser.add_argument("--parts", type=Path,
                        default=bundle.parents[1] / "laplace-v5-source.parts")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    parts = args.parts.resolve(strict=True)
    require(parts.is_dir(), "Source parts must be a directory")
    expected_names = [f"{index:03d}.bin" for index in range(SOURCE_PARTS)]
    chunks = sorted(parts.glob("*.bin"))
    require([part.name for part in chunks] == expected_names,
            "Expected exactly the 28 numbered Laplace 5 source parts")
    payload = b"".join(part.read_bytes() for part in chunks)
    require(hashlib.sha256(payload).hexdigest() == SOURCE_SHA256,
            "Laplace 5 source archive SHA-256 mismatch")
    require(not args.output.exists() and not args.output.is_symlink(),
            "Output must be a new directory")
    output = args.output.resolve()
    require(output.parent.is_dir() and parts not in output.parents,
            "Output parent must exist and output must be outside source parts")
    with zipfile.ZipFile(io.BytesIO(payload)) as archive:
        validate_members(archive)
        output.mkdir()
        base = output / "base"
        base.mkdir()
        archive.extractall(base)
    prime = base / "Fuentes/Prime"
    identities = {}
    with tempfile.TemporaryDirectory(prefix="bus512-restore-hooks-") as hooks:
        for relative, commit in BASE_PINS.items():
            repo = prime / relative
            actual = git(repo, hooks, "rev-parse", "HEAD").decode().strip()
            require(actual == commit, "Restored source commit mismatch: " + relative)
            require(Path(git(repo, hooks, "rev-parse", "--show-toplevel").decode().strip()).resolve()
                    == repo.resolve(), "Source is not an independent checkout: " + relative)
            git(repo, hooks, "-c", "advice.detachedHead=false", "checkout",
                "--quiet", "--detach", "--force", "HEAD")
            restore_modes(repo, hooks)
            require(not git(repo, hooks, "status", "--porcelain=v1", "--untracked-files=all"),
                    "Restored source tree is dirty: " + relative)
            identities[relative] = {"commit": commit,
                "tree": git(repo, hooks, "rev-parse", "HEAD^{tree}").decode().strip()}
    subprocess.run([sys.executable, str(prime / "scripts/verify_deps.py")], check=True, env=ENV)
    subprocess.run([sys.executable, str(bundle / "apply_patches.py"),
                    "--prime", str(prime), "--output", str(output / "candidate")],
                   check=True, env=ENV)
    receipt = {
        "schema": "reverse-prime-bus512-restore-v1",
        "source_zip_sha256": SOURCE_SHA256,
        "source_parts_sha256": {part.name: hashlib.sha256(part.read_bytes()).hexdigest()
                                for part in chunks},
        "base_repositories": identities,
        "base_prime": str(prime),
        "candidate_prime": str(output / "candidate/Prime"),
        "application": json.loads((output / "candidate/receipt.json").read_text()),
    }
    (output / "restore-receipt.json").write_text(json.dumps(receipt, indent=2) + "\n")
    print("BUS512_RESTORE_PASS " + str(output), flush=True)


if __name__ == "__main__":
    try:
        main()
    except (RuntimeError, OSError, ValueError, KeyError, zipfile.BadZipFile,
            subprocess.CalledProcessError) as error:
        print("BUS512_RESTORE_REJECTED " + str(error), file=sys.stderr)
        if isinstance(error, subprocess.CalledProcessError) and error.stderr:
            print(error.stderr.decode("utf-8", errors="replace"), file=sys.stderr)
        sys.exit(1)
