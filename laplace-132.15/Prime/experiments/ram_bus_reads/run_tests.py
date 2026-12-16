#!/usr/bin/env python3
"""Build variable-read correctness tests for 64/128/256-bit QRAM, without benchmarks.

Candidate builds explicitly enable experimental read spans; stable256 and the
optional baseline256 explicitly disable them. Sanitizers use the enabled candidate.

Use fresh output/build directories. LeakSanitizer is disabled only by the
explicit --disable-leak-detection option; failures are never skipped or retried.
"""
import argparse
import concurrent.futures
import datetime
import hashlib
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent


def write_json(path, value):
    path.write_text(json.dumps(value, indent=2, sort_keys=True) + "\n", encoding="utf-8")


def sha256(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def manifest(root):
    paths = sorted(path for directory in (root / "pc-android/native", root / "native/include/mundo_x")
                   for path in directory.rglob("*")
                   if path.is_file() and path.suffix in {".h", ".hpp", ".inc", ".cpp", ".tpp"})
    hashes = {str(path.relative_to(root)): sha256(path) for path in paths}
    return {"root": str(root), "sha256": hashes,
            "manifest_sha256": hashlib.sha256(json.dumps(hashes, sort_keys=True).encode()).hexdigest()}


def invoke(command, log, timeout, env_override=None):
    command = [str(item) for item in command]
    overrides = env_override or {}
    result = {"command": command, "environment_overrides": overrides,
              "timeout_seconds": timeout, "log": str(log)}
    environment = os.environ.copy()
    environment.update(overrides)
    with log.open("x", encoding="utf-8") as output:
        output.write("COMMAND " + json.dumps(command) + "\n")
        if overrides:
            output.write("ENVIRONMENT_OVERRIDES " + json.dumps(overrides) + "\n")
        output.flush()
        try:
            proc = subprocess.run(command, stdout=output, stderr=subprocess.STDOUT,
                                  env=environment, timeout=timeout)
            result["returncode"] = proc.returncode
        except subprocess.TimeoutExpired:
            result.update(returncode=124, timed_out=True)
            output.write("\nTIMEOUT\n")
        except OSError as error:
            result.update(returncode=127, error=str(error))
            output.write("\nOS_ERROR " + str(error) + "\n")
    return result


def run_case(case, args, compiler, build, out):
    label, root, width, sanitizer, experimental = case
    executable = build / (label + (".exe" if os.name == "nt" else ""))
    flags = ["-std=c++17", "-O1" if sanitizer else "-O2", "-pthread",
             "-DMUNDO_X_PC_STATE_RAM=1", "-DMUNDO_X_RAM_BUS_BITS=" + str(width),
             "-DMUNDO_X_EXPERIMENTAL_RAM_READ_SPANS=" + str(int(experimental))]
    environment = {}
    if sanitizer:
        flags += ["-g", "-fno-omit-frame-pointer", "-fsanitize=" + sanitizer]
        environment = ({"ASAN_OPTIONS": "detect_leaks=" + str(int(not args.disable_leak_detection)) + ":halt_on_error=1",
                        "UBSAN_OPTIONS": "halt_on_error=1:print_stacktrace=1"}
                       if sanitizer == "address,undefined" else {"TSAN_OPTIONS": "halt_on_error=1"})
    command = [compiler, *flags, "-I" + str(root / "pc-android/native"),
               "-I" + str(root / "native/include"), str(HERE / "ram_reads_test.cpp"),
               "-lz", "-o", str(executable)]
    result = {"label": label, "source_root": str(root), "bus_bits": width,
              "sanitizer": sanitizer, "experimental_read_spans": experimental,
              "compile_flags": flags, "test_sha256": sha256(HERE / "ram_reads_test.cpp")}
    result["compile"] = invoke(command, out / (label + ".compile.log"), 120)
    result["run"] = None
    if result["compile"]["returncode"] == 0:
        result["run"] = invoke([executable], out / (label + ".run.log"), 120, environment)
    result["passed"] = (result["compile"]["returncode"] == 0 and
                        result["run"] is not None and result["run"]["returncode"] == 0)
    write_json(out / (label + ".json"), result)
    print(json.dumps({"label": label, "passed": result["passed"],
                      "compile_returncode": result["compile"]["returncode"],
                      "run_returncode": result["run"]["returncode"] if result["run"] else None}), flush=True)
    return result


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--mundo-x", type=Path, default=HERE / "../../deps/mundo-X")
    parser.add_argument("--baseline-root", type=Path)
    parser.add_argument("--out", type=Path, default=HERE / "test-results", help="new or empty evidence directory")
    parser.add_argument("--build-dir", type=Path, default=HERE / "build-tests", help="new or empty executable directory")
    parser.add_argument("--compiler", default="g++")
    parser.add_argument("--jobs", type=int, default=2)
    parser.add_argument("--sanitizers", action="store_true", help="also run ASan+UBSan on candidate 256")
    parser.add_argument("--disable-leak-detection", action="store_true", help="explicit ptrace-compatible ASan option; requires --sanitizers")
    parser.add_argument("--tsan", action="store_true", help="also run ThreadSanitizer; this suite has no worker threads")
    args = parser.parse_args(argv)
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    if args.disable_leak_detection and not args.sanitizers:
        parser.error("--disable-leak-detection requires --sanitizers")
    compiler = shutil.which(args.compiler)
    if not compiler:
        parser.error("compiler executable not found: " + args.compiler)
    compiler = str(Path(compiler).resolve())
    root, out, build = (path.resolve() for path in (args.mundo_x, args.out, args.build_dir))
    baseline = args.baseline_root.resolve() if args.baseline_root else None
    for source in [root] + ([baseline] if baseline else []):
        if not (source / "pc-android/native/memory_fabric.hpp").is_file():
            parser.error("invalid Mundo X source root: " + str(source))
    if out == build:
        parser.error("--out and --build-dir must be separate")
    for path in (out, build):
        if path.exists() and (not path.is_dir() or any(path.iterdir())):
            parser.error("directory already contains files; choose a fresh path: " + str(path))
    out.mkdir(parents=True, exist_ok=True)
    build.mkdir(parents=True, exist_ok=True)
    compiler_metadata = {}
    for label, flag in (("version", "--version"), ("target", "-dumpmachine")):
        compiler_metadata[label] = invoke([compiler, flag], out / ("compiler_" + label + ".log"), 15)
    sources = {"candidate": root}
    if baseline:
        sources["baseline"] = baseline
    before = {label: manifest(path) for label, path in sources.items()}
    test_files = [HERE / "ram_reads_test.cpp", Path(__file__).resolve()]
    test_before = {path.name: sha256(path) for path in test_files}
    write_json(out / "source_manifest_before.json", {"sources": before, "test_files_sha256": test_before})
    summary = {"schema": "reverse-windows-variable-reads-tests-v1",
               "started_at_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(),
               "platform": platform.platform(), "host_architecture": platform.machine(),
               "python": sys.version, "compiler": compiler_metadata, "jobs": args.jobs,
               "native_android_validation": False,
               "profiles": {"candidate64/128/256": {"MUNDO_X_EXPERIMENTAL_RAM_READ_SPANS": 1},
                            "stable256/baseline256": {"MUNDO_X_EXPERIMENTAL_RAM_READ_SPANS": 0}},
               "leak_detection_explicitly_disabled": args.disable_leak_detection,
               "notes": ["No benchmarks or Android execution are performed.",
                         "No automatic retries or sanitizer exclusions.",
                         "The allocation probe counts ordinary C++ new; aligned new is not counted.",
                         "Retained payload and metadata are checked independently on every read."],
               "results": [], "unexpected_errors": []}
    cases = [("candidate" + str(width), root, width, None, True) for width in (64,128,256)]
    cases.append(("stable256", root, 256, None, False))
    if baseline:
        cases.append(("baseline256", baseline, 256, None, False))
    if args.sanitizers:
        cases.append(("candidate256_asan_ubsan", root, 256, "address,undefined", True))
    if args.tsan:
        cases.append(("candidate256_tsan", root, 256, "thread", True))
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as pool:
        futures = {pool.submit(run_case, case, args, compiler, build, out): case[0] for case in cases}
        for future in concurrent.futures.as_completed(futures):
            try:
                summary["results"].append(future.result())
            except Exception as error:
                summary["unexpected_errors"].append({"label": futures[future], "error": repr(error)})
    order = {case[0]: index for index, case in enumerate(cases)}
    summary["results"].sort(key=lambda item: order[item["label"]])
    after = {label: manifest(path) for label, path in sources.items()}
    test_after = {path.name: sha256(path) for path in test_files}
    write_json(out / "source_manifest_after.json", {"sources": after, "test_files_sha256": test_after})
    summary["sources_unchanged"] = before == after and test_before == test_after
    summary["source_manifest_sha256"] = {label: value["manifest_sha256"] for label, value in before.items()}
    summary["passed"] = (len(summary["results"]) == len(cases) and not summary["unexpected_errors"] and
                         all(result["passed"] for result in summary["results"]) and summary["sources_unchanged"])
    summary["finished_at_utc"] = datetime.datetime.now(datetime.timezone.utc).isoformat()
    write_json(out / "summary.json", summary)
    print(("PASS" if summary["passed"] else "FAIL") + ": " + str(out / "summary.json"), flush=True)
    return 0 if summary["passed"] else 1


if __name__ == "__main__":
    sys.exit(main())
