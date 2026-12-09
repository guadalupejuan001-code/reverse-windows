#!/usr/bin/env python3
"""Verify exact bus512 changes on the pinned Laplace 5 baseline, then construct isolated offline worktrees.

manifest.json and patches/ must be siblings of this script. --check-only never
changes the supplied working trees, indexes or refs. Applying requires a new
--output directory; its Prime/ checkout shares Git objects with the supplied
repositories, so it is not a standalone copy. No fetch, reset or clean is used.
"""
import argparse
import base64
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

SCHEMA = "reverse-prime-bus512-v1"
CHECKOUTS = {"prime": ".", "mundo_x": "deps/mundo-X", "qssd": "deps/Virtual-qSSD-",
             "gpu_virtual": "deps/GPU-VIRTUAL", "reverse_pc": "deps/REVERSE-PC"}
PATCHES = {key: "patches/" + key + ".patch" for key in CHECKOUTS}
ENV = {k: v for k, v in os.environ.items() if not k.startswith("GIT_")}
ENV.update(GIT_CONFIG_NOSYSTEM="1", GIT_CONFIG_GLOBAL=os.devnull,
           GIT_OPTIONAL_LOCKS="0", GIT_TERMINAL_PROMPT="0")
HOOKS = ""


def require(ok, why):
    if not ok:
        raise RuntimeError(why)


def git(repo, *args, data=None, env=None):
    command = ["git", "-c", "core.autocrlf=false", "-c", "core.filemode=false",
               "-c", "commit.gpgsign=false", "-c", "i18n.commitEncoding=UTF-8",
               "-c", "core.hooksPath=" + HOOKS, "-C", str(repo), *args]
    return subprocess.run(command, input=data, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, check=True,
                          env={**ENV, **(env or {})}).stdout.decode("utf-8").strip()


def sha256(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def identity(repo, expected, clean=True):
    require(Path(git(repo, "rev-parse", "--show-toplevel")).resolve() == repo.resolve(),
            "Not an independent checkout: " + str(repo))
    require(git(repo, "rev-parse", "HEAD") == expected["commit"], "HEAD mismatch: " + str(repo))
    require(git(repo, "rev-parse", "HEAD^{tree}") == expected["tree"], "Tree mismatch: " + str(repo))
    if clean:
        require(not git(repo, "status", "--porcelain=v1", "--untracked-files=all"),
                "Tracked or untracked changes: " + str(repo))


def lock_matches(prime, expected):
    lock = json.loads((prime / "config/dependencies.lock.json").read_text(encoding="utf-8"))
    components = lock["components"]
    actual = {c["checkout"]: c["commit"] for c in components}
    require(len(actual) == len(components) and actual == expected, "Dependency lock does not match manifest pins")


def commit_tree(repo, target, tree, extra_env=None):
    require(tree == target["tree"], "Patched tree mismatch: " + tree)
    env = dict(extra_env or {})
    for role in ("author", "committer"):
        for field in ("name", "email", "date"):
            env["GIT_" + role.upper() + "_" + field.upper()] = target[role][field]
    parents = [argument for parent in target["parents"] for argument in ("-p", parent)]
    message = base64.b64decode(target["message_base64"], validate=True)
    result = git(repo, "commit-tree", tree, *parents, data=message, env=env)
    require(result == target["commit"], "Exact commit reconstruction failed: " + result)
    return result


def preflight_patch(repo, spec, patch):
    # Validate working files and calculate the exact target using an isolated
    # index AND object directory (not the user's index or object DB). Archive
    # extraction and mode restoration can leave stale index stat data even
    # when every file is byte-identical; refresh only our disposable index.
    common = (repo / git(repo, "rev-parse", "--git-common-dir")).resolve()
    with tempfile.TemporaryDirectory(prefix="prime-patch-preflight-") as directory:
        temp = Path(directory)
        (temp / "objects").mkdir()
        env = {"GIT_INDEX_FILE": str(temp / "index"),
               "GIT_OBJECT_DIRECTORY": str(temp / "objects"),
               "GIT_ALTERNATE_OBJECT_DIRECTORIES": str(common / "objects")}
        git(repo, "read-tree", spec["base"]["commit"], env=env)
        git(repo, "update-index", "--refresh", env=env)
        git(repo, "apply", "--check", "--index", "--binary", str(patch), env=env)
        git(repo, "apply", "--cached", "--binary", str(patch), env=env)
        tree = git(repo, "write-tree", env=env)
        commit_tree(repo, spec["target"], tree, env)


def rollback(created, output):
    # Only this invocation's worktrees are eligible. Preserve any unexpected
    # working-file edits or untracked/ignored data instead of deleting it.
    for source, path in reversed(created):
        try:
            git(path, "diff-files", "--quiet")
            git(path, "diff-index", "--cached", "--quiet", "HEAD", "--")
            require(not git(path, "ls-files", "--others", "--exclude-standard"), "Untracked data")
            require(not git(path, "ls-files", "--others", "--ignored", "--exclude-standard"), "Ignored data")
            git(source, "worktree", "remove", "--force", str(path))
        except (RuntimeError, subprocess.CalledProcessError) as error:
            print("ROLLBACK_PRESERVED " + str(path) + ": " + str(error), file=sys.stderr)
    try:
        output.rmdir()  # Never recursive: preserve anything not removed above.
    except OSError:
        print("ROLLBACK_REMAINDER " + str(output), file=sys.stderr)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--prime", required=True, type=Path, help="Exact, clean Laplace 5 Prime with all four pinned dependencies")
    parser.add_argument("--output", type=Path, help="New directory, outside the input checkout; required to apply")
    parser.add_argument("--check-only", action="store_true")
    args = parser.parse_args()
    require(args.check_only or args.output is not None, "Applying requires --output")
    prime = args.prime.resolve(strict=True)
    bundle = Path(__file__).resolve().parent
    manifest_file = bundle / "manifest.json"
    manifest = json.loads(manifest_file.read_text(encoding="utf-8"))
    require(manifest["schema"] == SCHEMA, "Unexpected manifest schema")
    specs = manifest["repositories"]
    require({"prime"}.issubset(specs) and set(specs).issubset(CHECKOUTS), "Unexpected repositories")
    order = sorted(set(specs) - {"prime"}) + ["prime"]
    sources, patches = {}, {}
    for key, spec in specs.items():
        for value in (spec["base"], spec["target"]):
            require(all(re.fullmatch(r"[0-9a-f]{40}", value[k]) for k in ("commit", "tree")), "Invalid Git identity")
        target = spec["target"]
        require(target["parents"] == [spec["base"]["commit"]], "Patch must represent exactly one child commit")
        for role in ("author", "committer"):
            require(all(isinstance(target[role][f], str) and "\0" not in target[role][f]
                        for f in ("name", "email", "date")), "Invalid commit identity fields")
        base64.b64decode(target["message_base64"], validate=True)
        require(spec["patch"]["file"] == PATCHES[key], "Unexpected patch path")
        patch = (bundle / PATCHES[key]).resolve(strict=True)
        require(patch.parent == bundle / "patches", "Patch symlink escapes the bundle")
        require(sha256(patch) == spec["patch"]["sha256"], "Patch SHA256 mismatch: " + key)
        sources[key], patches[key] = prime / CHECKOUTS[key], patch
        identity(sources[key], spec["base"])
    dependencies = manifest["dependencies"]
    expected = {CHECKOUTS[key]: spec["base"]["commit"] for key, spec in specs.items() if key != "prime"}
    for dep in dependencies:
        path = dep["checkout"]
        require(re.fullmatch(r"deps/[A-Za-z0-9_.-]+", path) and path not in expected, "Invalid/duplicate dependency path")
        require(all(re.fullmatch(r"[0-9a-f]{40}", dep[k]) for k in ("commit", "tree")), "Invalid dependency identity")
        identity(prime / path, dep)
        expected[path] = dep["commit"]
    lock_matches(prime, expected)
    if args.output is not None:
        require(not args.output.exists() and not args.output.is_symlink(), "Output must not exist")
    output = args.output.resolve() if args.output else None
    if output is not None:
        require(not output.exists() and not output.is_symlink(), "Output must not exist")
        inputs = list(sources.values()) + [prime / d["checkout"] for d in dependencies]
        require(all(p.resolve() not in output.parents and output != p.resolve() for p in inputs),
                "Output must be outside every input checkout")
        require(output.parent.is_dir(), "Output parent directory must exist")
    for key in order:
        preflight_patch(sources[key], specs[key], patches[key])
    print("PATCH_PREFLIGHT_PASS exact bases, patches, target trees and commits", flush=True)
    if args.check_only:
        return
    output.mkdir()  # Refuse a path created by someone else after preflight.
    created = []
    try:
        def add(source, destination, commit):
            destination.parent.mkdir(parents=True, exist_ok=True)
            git(source, "worktree", "add", "--quiet", "--detach", str(destination), commit)
            created.append((source, destination))
        target_prime = output / "Prime"
        add(prime, target_prime, specs["prime"]["base"]["commit"])
        for key in order:
            if key != "prime":
                add(sources[key], target_prime / CHECKOUTS[key], specs[key]["base"]["commit"])
        for dep in dependencies:
            add(prime / dep["checkout"], target_prime / dep["checkout"], dep["commit"])
        for key in order:
            destination = target_prime / CHECKOUTS[key]
            spec = specs[key]
            git(destination, "apply", "--check", "--index", "--binary", str(patches[key]))
            git(destination, "apply", "--index", "--binary", str(patches[key]))
            commit = commit_tree(destination, spec["target"], git(destination, "write-tree"))
            git(destination, "update-ref", "HEAD", commit, spec["base"]["commit"])
            identity(destination, spec["target"])
        expected.update({CHECKOUTS[key]: spec["target"]["commit"] for key, spec in specs.items() if key != "prime"})
        lock_matches(target_prime, expected)
        subprocess.run([sys.executable, str(target_prime / "scripts/verify_deps.py")], check=True, env=ENV)
        for key, spec in specs.items():
            identity(sources[key], spec["base"])
            identity(target_prime / CHECKOUTS[key], spec["target"])
        for dep in dependencies:
            identity(prime / dep["checkout"], dep)
            identity(target_prime / dep["checkout"], dep)
        receipt = {"schema": SCHEMA, "prime": str(target_prime), "manifest_sha256": sha256(manifest_file),
                   "targets": {k: s["target"]["commit"] for k, s in specs.items()},
                   "patches_sha256": {k: sha256(p) for k, p in patches.items()}, "verify_deps": "passed"}
        (output / "receipt.json").write_text(json.dumps(receipt, indent=2) + "\n", encoding="utf-8")
        print("PATCH_APPLICATION_PASS " + json.dumps(receipt), flush=True)
    except BaseException:
        rollback(created, output)
        raise


if __name__ == "__main__":
    try:
        with tempfile.TemporaryDirectory(prefix="prime-empty-hooks-") as HOOKS:
            main()
    except (RuntimeError, OSError, ValueError, KeyError, subprocess.CalledProcessError) as error:
        print("PATCH_APPLICATION_REJECTED " + str(error), file=sys.stderr)
        if isinstance(error, subprocess.CalledProcessError) and error.stderr:
            print(error.stderr.decode("utf-8", errors="replace"), file=sys.stderr)
        sys.exit(1)
