#!/usr/bin/env python3
"""Run the six existing QRAM/x86 regressions and optional sanitizer checks.

This runner does not run ram_bus_bench or interpret upstream test timings as
performance results. Use a fresh --out directory to preserve prior evidence.
The x86_ether_arm64_test executable exercises host fallback paths on x86 hosts;
its name alone does not establish native ARM64 validation.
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
TESTS = (
    "ether_state_ram_test",
    "pc_memory_fabric_test",
    "x86_lock_rmw_test",
    "x86_windows10_c09r_cpu_readiness_test",
    "x86_ether_arm64_test",
    "pc_memory_test",
)
REGRESSION_FLAGS = (
    "-std=c++17", "-O2", "-frounding-math", "-pthread",
    "-DMUNDO_X_PC_STATE_RAM=1", "-DMUNDO_X_PC_ETHER_NEXT=1",
    "-DMUNDO_X_RAM_BUS_BITS=256",
)
SANITIZER_FLAGS = (
    "-std=c++17", "-O1", "-g", "-fno-omit-frame-pointer", "-pthread",
    "-DMUNDO_X_PC_STATE_RAM=1", "-DMUNDO_X_RAM_BUS_BITS=256",
)
SOURCE_EXTENSIONS = {".h", ".hpp", ".inc", ".cpp", ".cc", ".c", ".tpp"}


def write_json(path, value):
    path.write_text(json.dumps(value, indent=2, sort_keys=True) + "\n", encoding="utf-8")


def file_hash(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def source_manifest(root):
    """Hash the source inputs, including transitive native headers, not just the test."""
    paths = set()
    for directory in (root / "pc-android/native", root / "native/include/mundo_x"):
        if directory.is_dir():
            paths.update(path for path in directory.rglob("*")
                         if path.is_file() and path.suffix in SOURCE_EXTENSIONS)
    paths.update(root / relative for relative in (
        "native/src/ether_transform.cpp", "native/src/ether_neon.cpp"))
    hashes = {str(path.relative_to(root)): file_hash(path) if path.is_file() else None
              for path in sorted(paths)}
    encoded = json.dumps(hashes, sort_keys=True, separators=(",", ":")).encode("utf-8")
    return {"root": str(root), "sha256": hashes,
            "manifest_sha256": hashlib.sha256(encoded).hexdigest()}


def compiler_info(compiler):
    result = {"executable": compiler}
    for key, flag in (("version", "--version"), ("target", "-dumpmachine")):
        try:
            proc = subprocess.run([compiler, flag], stdout=subprocess.PIPE,
                                  stderr=subprocess.STDOUT, text=True, timeout=15)
            result[key] = proc.stdout.strip()
            result[key + "_returncode"] = proc.returncode
        except subprocess.TimeoutExpired:
            result[key] = "compiler metadata request timed out"
            result[key + "_returncode"] = 124
        except OSError as error:
            result[key] = str(error)
            result[key + "_returncode"] = 127
    return result


def command_result(command, log_path, timeout, environment_overrides=None):
    command = [str(item) for item in command]
    result = {"command": command, "timeout_seconds": timeout,
              "log": str(log_path), "environment_overrides": environment_overrides or {}}
    env = os.environ.copy()
    env.update(environment_overrides or {})
    # Exclusive creation protects evidence even when two invocations mistakenly
    # select the same output directory.
    with log_path.open("x", encoding="utf-8") as output:
        output.write("COMMAND " + json.dumps(command) + "\n")
        if environment_overrides:
            output.write("ENVIRONMENT_OVERRIDES " + json.dumps(environment_overrides) + "\n")
        output.flush()
        try:
            proc = subprocess.run(command, stdout=output, stderr=subprocess.STDOUT,
                                  env=env, timeout=timeout)
            result["returncode"] = proc.returncode
        except subprocess.TimeoutExpired:
            result["returncode"] = 124
            result["timed_out"] = True
            output.write("\nTIMEOUT after " + str(timeout) + " seconds\n")
        except OSError as error:
            result["returncode"] = 127
            result["error"] = str(error)
            output.write("\nOS_ERROR " + str(error) + "\n")
    return result


def run_job(job, compiler, build, out, experimental_read_spans=False):
    label, root, test_name, sanitizer, leak_detection = job
    executable = build / (label + (".exe" if os.name == "nt" else ""))
    includes = ["-I" + str(root / "pc-android/native"),
                "-I" + str(root / "native/include")]
    if sanitizer:
        source_paths = [HERE / "ram_bus_test.cpp"]
        flags = list(SANITIZER_FLAGS) + ["-fsanitize=" + sanitizer]
        compile_timeout = run_timeout = 60
        environment = ({"ASAN_OPTIONS": "detect_leaks=" + str(int(leak_detection)) + ":halt_on_error=1",
                        "UBSAN_OPTIONS": "halt_on_error=1:print_stacktrace=1"}
                       if sanitizer == "address,undefined"
                       else {"TSAN_OPTIONS": "halt_on_error=1"})
    else:
        source_paths = [root / "pc-android/native/tests" / (test_name + ".cpp"),
                        root / "native/src/ether_transform.cpp",
                        root / "native/src/ether_neon.cpp"]
        flags = list(REGRESSION_FLAGS)
        compile_timeout, run_timeout = 240, 120
        environment = {}
    flags.append("-DMUNDO_X_EXPERIMENTAL_RAM_READ_SPANS=" + str(int(experimental_read_spans)))
    compile_command = [compiler, *flags, *includes,
                       *[str(path) for path in source_paths], "-lz", "-o", str(executable)]
    result = {"test": label, "source_root": str(root), "bus_bits": 256,
              "sanitizer": sanitizer, "experimental_read_spans": experimental_read_spans,
              "leak_detection": leak_detection if sanitizer == "address,undefined" else None,
              "direct_source_sha256": {str(path): file_hash(path) if path.is_file() else None
                                       for path in source_paths}}
    result["compile"] = command_result(compile_command, out / (label + ".compile.log"), compile_timeout)
    result["run"] = None
    if result["compile"]["returncode"] == 0:
        result["run"] = command_result([str(executable)], out / (label + ".run.log"),
                                       run_timeout, environment)
    result["passed"] = (result["compile"]["returncode"] == 0 and
                        result["run"] is not None and result["run"]["returncode"] == 0)
    write_json(out / (label + ".json"), result)
    print(json.dumps({"test": label, "passed": result["passed"],
                      "compile_returncode": result["compile"]["returncode"],
                      "run_returncode": result["run"]["returncode"] if result["run"] else None}), flush=True)
    return result


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--build-dir", type=Path, default=HERE / "build-regressions",
                        help="directory for rebuilt test executables")
    parser.add_argument("--out", type=Path, default=HERE / "regression-results",
                        help="new or empty directory for logs and summary.json")
    parser.add_argument("--compiler", default="g++", help="single C++ compiler executable, default: g++")
    parser.add_argument("--mundo-x-root", type=Path, default=HERE / "../../deps/mundo-X",
                        help="Mundo X source root; default resolves relative to this script")
    parser.add_argument("--baseline-root", type=Path,
                        help="optional baseline Mundo X root; also runs its pc_memory_fabric_test")
    parser.add_argument("--jobs", type=int, default=2, help="maximum parallel compile/test jobs, default: 2")
    parser.add_argument("--sanitizers", action="store_true",
                        help="also build/run ram_bus_test with ASan+UBSan and separately ThreadSanitizer")
    parser.add_argument("--disable-leak-detection", action="store_true",
                        help="explicitly disable LeakSanitizer for ptrace environments; ASan/UBSan remain enabled")
    parser.add_argument("--read-spans-experimental", action="store_true",
                        help="explicitly compile regressions and sanitizers with MUNDO_X_EXPERIMENTAL_RAM_READ_SPANS=1 (default: 0)")
    args = parser.parse_args(argv)
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    if args.disable_leak_detection and not args.sanitizers:
        parser.error("--disable-leak-detection requires --sanitizers")
    compiler = shutil.which(args.compiler)
    if not compiler:
        parser.error("compiler executable not found: " + args.compiler)
    compiler = str(Path(compiler).resolve())
    build, out, root = (path.resolve() for path in (args.build_dir, args.out, args.mundo_x_root))
    baseline = args.baseline_root.resolve() if args.baseline_root else None
    if not (root / "pc-android/native/memory_fabric.hpp").is_file():
        parser.error("--mundo-x-root must contain pc-android/native/memory_fabric.hpp")
    if baseline and not (baseline / "pc-android/native/tests/pc_memory_fabric_test.cpp").is_file():
        parser.error("--baseline-root must contain its pc_memory_fabric_test.cpp")
    if out.exists() and (not out.is_dir() or any(out.iterdir())):
        parser.error("--out already contains evidence; select a new or empty directory")
    if build == out:
        parser.error("--build-dir and --out must be different directories")
    out.mkdir(parents=True, exist_ok=True)
    build.mkdir(parents=True, exist_ok=True)
    info = compiler_info(compiler)
    write_json(out / "compiler.json", info)
    host_arch = platform.machine().lower()
    source_roots = {"candidate": root}
    if baseline:
        source_roots["baseline"] = baseline
    manifests_before = {key: source_manifest(path) for key, path in source_roots.items()}
    runner_hashes = {path.name: file_hash(path) for path in (Path(__file__), HERE / "ram_bus_test.cpp")}
    write_json(out / "source_manifest_before.json", {"sources": manifests_before, "runner_sha256": runner_hashes})
    jobs = [(test, root, test, None, True) for test in TESTS]
    if baseline:
        jobs.append(("baseline_pc_memory_fabric_test", baseline, "pc_memory_fabric_test", None, True))
    if args.sanitizers:
        jobs += [("ram_bus_asan_ubsan", root, "ram_bus_test", "address,undefined", not args.disable_leak_detection),
                 ("ram_bus_tsan", root, "ram_bus_test", "thread", True)]
    summary = {"schema": "reverse-windows-ram-bus-regressions-v1",
               "started_at_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(),
               "host_architecture": host_arch, "platform": platform.platform(),
               "compiler": info, "jobs": args.jobs, "bus_bits": 256,
               "experimental_read_spans": args.read_spans_experimental,
               "native_arm64_validation": False,
               "arm64_test_coverage": ("Native host target; inspect the retained test output."
                                       if host_arch in ("aarch64", "arm64") else
                                       "Host fallback only: x86_ether_arm64_test on this host does not execute native ARM64 code."),
               "leak_detection_requested": bool(args.sanitizers and not args.disable_leak_detection),
               "leak_detection_explicitly_disabled": args.disable_leak_detection,
               "notes": ["No benchmark executables are run.",
                         "Sanitizer failures and unsupported runtimes remain failures; there are no automatic retries or skips.",
                         "A passing host fallback test does not establish Android/ARM64 correctness."],
               "results": []}
    unexpected_errors = []
    # All source and evidence paths are fixed before workers start. Each worker
    # owns its executable and logs; no source mutation occurs here.
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as pool:
        futures = {pool.submit(run_job, job, compiler, build, out, args.read_spans_experimental): job[0] for job in jobs}
        for future in concurrent.futures.as_completed(futures):
            try:
                summary["results"].append(future.result())
            except Exception as error:
                unexpected_errors.append({"test": futures[future], "error": repr(error)})
    order = {job[0]: index for index, job in enumerate(jobs)}
    summary["results"].sort(key=lambda item: order[item["test"]])
    manifests_after = {key: source_manifest(path) for key, path in source_roots.items()}
    runner_after = {path.name: file_hash(path) for path in (Path(__file__), HERE / "ram_bus_test.cpp")}
    write_json(out / "source_manifest_after.json", {"sources": manifests_after, "runner_sha256": runner_after})
    summary["sources_unchanged"] = manifests_before == manifests_after and runner_hashes == runner_after
    summary["source_manifest_sha256"] = {key: value["manifest_sha256"] for key, value in manifests_before.items()}
    summary["unexpected_errors"] = unexpected_errors
    summary["passed"] = (not unexpected_errors and len(summary["results"]) == len(jobs) and
                         all(result["passed"] for result in summary["results"]) and
                         summary["sources_unchanged"])
    target = info.get("target", "").lower()
    native_target = host_arch in ("aarch64", "arm64") and ("aarch64" in target or "arm64" in target)
    summary["native_arm64_validation"] = bool(native_target and summary["passed"])
    summary["finished_at_utc"] = datetime.datetime.now(datetime.timezone.utc).isoformat()
    write_json(out / "summary.json", summary)
    print(("PASS" if summary["passed"] else "FAIL") + ": " + str(out / "summary.json"), flush=True)
    return 0 if summary["passed"] else 1


if __name__ == "__main__":
    sys.exit(main())
