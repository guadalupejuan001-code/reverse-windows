#!/usr/bin/env python3
"""Restore v86, then apply the exact canonical Mundo X runtime refinement.

The top-level repository is an archive carrier. Build the restored checkout,
never its older top-level sources. This script verifies both the prior milestone
and the candidate's dependency, source tree, commit, and patch before returning.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys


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
        input=data, stdout=subprocess.PIPE, check=True,
        env=env).stdout.decode("utf-8").strip()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source-root", required=True, type=Path)
    parser.add_argument("--archive", type=Path,
                        help="Original source ZIP for local reproduction")
    parser.add_argument("--mundo-x-object-source", type=Path,
                        help="Use a local Git object source; exact commit and tree remain mandatory")
    args = parser.parse_args()
    integration = Path(__file__).resolve().parent
    manifest_path = integration / "runtime-v87-manifest.json"
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    if manifest["schema"] != "reverse-prime-runtime-integration-v1":
        raise RuntimeError("Unexpected runtime manifest schema")
    baseline_path = integration / manifest["baseline"]["manifest"]
    if sha256(baseline_path) != manifest["baseline"]["manifest_sha256"]:
        raise RuntimeError("Baseline integration manifest SHA256 mismatch")
    restore = [sys.executable, str(integration / "restore-gpu-v86.py"),
               "--source-root", str(args.source_root.resolve())]
    if args.archive:
        restore += ["--archive", str(args.archive.resolve())]
    subprocess.run(restore, check=True)
    prime = args.source_root.resolve() / "Fuentes" / "Prime"
    baseline_commit = manifest["baseline"]["source_commit"]
    if git(prime, "rev-parse", "HEAD") != baseline_commit:
        raise RuntimeError("Restored baseline source mismatch")

    dependency = manifest["mundo_x"]
    mundo = prime / "deps" / "mundo-X"
    if git(mundo, "rev-parse", "HEAD") != dependency["archived_baseline_commit"]:
        raise RuntimeError("Archived Mundo X baseline mismatch")
    source = (str(args.mundo_x_object_source.resolve()) if args.mundo_x_object_source
              else "https://github.com/" + dependency["repository"] + ".git")
    git(mundo, "fetch", "--quiet", "--no-tags", "--depth=1", source, dependency["commit"])
    git(mundo, "checkout", "--quiet", "--detach", dependency["commit"])
    if git(mundo, "rev-parse", "HEAD^{tree}") != dependency["tree"]:
        raise RuntimeError("Canonical Mundo X tree mismatch")
    if git(mundo, "status", "--porcelain", "--untracked-files=normal"):
        raise RuntimeError("Canonical Mundo X checkout is not clean")

    patch = integration / manifest["patch"]["file"]
    if sha256(patch) != manifest["patch"]["sha256"]:
        raise RuntimeError("Runtime integration patch SHA256 mismatch")
    git(prime, "apply", "--check", "--index", str(patch))
    git(prime, "apply", "--index", str(patch))
    candidate = manifest["source"]
    tree = git(prime, "write-tree")
    if tree != candidate["tree"]:
        raise RuntimeError("Candidate source tree mismatch: " + tree)
    env = dict(os.environ)
    for role in ("AUTHOR", "COMMITTER"):
        env[f"GIT_{role}_NAME"] = candidate["identity"]["name"]
        env[f"GIT_{role}_EMAIL"] = candidate["identity"]["email"]
        env[f"GIT_{role}_DATE"] = candidate["date"]
    commit = git(prime, "commit-tree", tree, "-p", baseline_commit,
                 data=(candidate["message"] + "\n").encode("utf-8"), env=env)
    if commit != candidate["commit"]:
        raise RuntimeError("Reconstructed runtime commit mismatch: " + commit)
    git(prime, "update-ref", "HEAD", commit, baseline_commit)
    if git(prime, "status", "--porcelain", "--untracked-files=normal"):
        raise RuntimeError("Reconstructed runtime checkout is not clean")
    # These exact Windows packages already passed the v86 WDK/signature gates.
    if git(prime, "diff", "--name-only", baseline_commit, "HEAD", "--", "guest/windows"):
        raise RuntimeError("v87 unexpectedly changed the validated Windows driver sources")
    subprocess.run([sys.executable, str(prime / "scripts" / "verify_deps.py")], check=True)
    receipt = {"schema": manifest["schema"], "source": str(prime),
               "commit": commit, "tree": tree, "mundo_x": dependency,
               "patch_sha256": sha256(patch), "baseline_commit": baseline_commit}
    (args.source_root / "runtime-restore-receipt.json").write_text(
        json.dumps(receipt, indent=2) + "\n", encoding="utf-8")
    print("PRIME_RUNTIME_SOURCE_RESTORE_PASS " + json.dumps(receipt), flush=True)


if __name__ == "__main__":
    main()
