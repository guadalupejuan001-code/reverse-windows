#!/usr/bin/env python3
"""Require the complete alpha-v1 test suite and every newly registered test.

Produce the two inventories from identically configured, separate checkouts:

    ctest --test-dir BASE_BUILD --show-only=json-v1 > baseline-tests.json
    ctest --test-dir NEW_BUILD --show-only=json-v1 > candidate-tests.json
    ctest --test-dir NEW_BUILD --output-junit candidate-tests.xml
    python3 scripts/verify_arm64_suite.py \
        --baseline-list baseline-tests.json \
        --candidate-list candidate-tests.json --junit candidate-tests.xml \
        --ctest-exit-code "$ctest_exit_code" --require-aarch64

Capture the actual CTest exit code if the shell continues after CTest fails.
Generate all three files afresh for the same build; do not filter the inventory
or test execution. The default requires exactly 157 tests in the unchanged
alpha-v1 baseline. All baseline names must remain registered in the candidate,
and every candidate test must have exactly one successful JUnit result. A
successful old 42-test gate is insufficient.

The inventories establish coverage, not source identity. The caller must also
verify the baseline/candidate commits, configure the same test profile and run
on a native ARM64 host. --require-aarch64 checks this script's execution host;
it does not turn cross-compiled or historical results into a native execution.
"""

from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import platform
import sys
import xml.etree.ElementTree as ET


class GateError(ValueError):
    """A report is incomplete, inconsistent, malformed or unsuccessful."""


def _unique_json_object(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise GateError(f"duplicate JSON key: {key!r}")
        result[key] = value
    return result


def read_json(path: Path):
    try:
        return json.loads(path.read_text(encoding="utf-8"), object_pairs_hook=_unique_json_object)
    except (OSError, UnicodeError, json.JSONDecodeError) as error:
        raise GateError(f"cannot read JSON {path}: {error}") from error


def inventory_names(document, label: str) -> set[str]:
    if not isinstance(document, dict) or document.get("kind") != "ctestInfo":
        raise GateError(f"{label}: expected CTest --show-only=json-v1 output")
    version = document.get("version")
    if not isinstance(version, dict) or version.get("major") != 1:
        raise GateError(f"{label}: unsupported CTest JSON version")
    tests = document.get("tests")
    if not isinstance(tests, list) or not tests:
        raise GateError(f"{label}: missing or empty test inventory")
    names = set()
    for test in tests:
        if not isinstance(test, dict):
            raise GateError(f"{label}: malformed test entry")
        name = test.get("name")
        if not isinstance(name, str) or not name.strip():
            raise GateError(f"{label}: test without a nonempty name")
        if name in names:
            raise GateError(f"{label}: duplicate test name: {name}")
        names.add(name)
        properties = test.get("properties", [])
        if not isinstance(properties, list):
            raise GateError(f"{label}: malformed properties for {name}")
        for prop in properties:
            if not isinstance(prop, dict):
                raise GateError(f"{label}: malformed property for {name}")
            if prop.get("name") == "DISABLED":
                value = prop.get("value")
                if value not in (False, 0, "0", "FALSE", "OFF", "NO", ""):
                    raise GateError(f"{label}: disabled test: {name}")
    return names


def _tag(element: ET.Element) -> str:
    return element.tag.rsplit("}", 1)[-1]


def _case_name(case: ET.Element) -> str:
    name = case.get("name")
    if name is None or not name.strip():
        raise GateError("JUnit: testcase without a nonempty name")
    return name


def junit_passed_names(document: ET.Element) -> set[str]:
    if _tag(document) not in ("testsuite", "testsuites"):
        raise GateError("JUnit: root must be testsuite or testsuites")
    cases = [element for element in document.iter() if _tag(element) == "testcase"]
    if not cases:
        raise GateError("JUnit: no testcases")
    names = set()
    for case in cases:
        name = _case_name(case)
        if name in names:
            raise GateError(f"JUnit: duplicate result: {name}")
        names.add(name)
        children = {_tag(element) for element in case}
        unsuccessful = children.intersection({"failure", "error", "skipped"})
        if unsuccessful:
            raise GateError(f"JUnit: {name} has {', '.join(sorted(unsuccessful))}")
        # CTest writes status="run" on successful testcases. Standard JUnit
        # may omit it; tolerate an explicit pass, but fail closed on unknown,
        # skipped, disabled, notrun, failed or interrupted statuses.
        status = case.get("status")
        if status not in (None, "run", "pass", "passed"):
            raise GateError(f"JUnit: unsuccessful or unknown status for {name}: {status!r}")
        result = case.get("result")
        if result not in (None, "pass", "passed", "completed"):
            raise GateError(f"JUnit: unsuccessful or unknown result for {name}: {result!r}")
        for attribute in ("disabled", "skipped"):
            if case.get(attribute) not in (None, "false", "False", "0"):
                raise GateError(f"JUnit: {name} is marked {attribute}")
    # Do not trust a green list of testcase elements when an enclosing suite
    # explicitly reports a failure, skip, disabled test or incomplete count.
    for suite in document.iter():
        if _tag(suite) not in ("testsuite", "testsuites"):
            continue
        observed = sum(_tag(element) == "testcase" for element in suite.iter())
        for attribute in ("tests", "failures", "errors", "skipped", "disabled"):
            value = suite.get(attribute)
            if value is None:
                continue
            try:
                count = int(value)
            except ValueError as error:
                raise GateError(f"JUnit: invalid suite {attribute}={value!r}") from error
            required = observed if attribute == "tests" else 0
            if count != required:
                raise GateError(f"JUnit: suite {attribute}={count}, expected {required}")
    return names


def verify_suite(baseline, candidate, junit_root: ET.Element,
                 expected_baseline_count: int = 157, ctest_exit_code: int = 0) -> dict:
    if expected_baseline_count < 1:
        raise GateError("expected baseline count must be positive")
    if ctest_exit_code != 0:
        raise GateError(f"CTest exited with code {ctest_exit_code}")
    baseline_names = inventory_names(baseline, "baseline")
    if len(baseline_names) != expected_baseline_count:
        raise GateError(f"baseline: found {len(baseline_names)} tests; expected exactly {expected_baseline_count}")
    candidate_names = inventory_names(candidate, "candidate")
    removed = baseline_names - candidate_names
    if removed:
        raise GateError(f"candidate removed baseline tests: {', '.join(sorted(removed))}")
    passed_names = junit_passed_names(junit_root)
    missing = candidate_names - passed_names
    unexpected = passed_names - candidate_names
    if missing:
        raise GateError(f"JUnit missing registered tests: {', '.join(sorted(missing))}")
    if unexpected:
        raise GateError(f"JUnit contains unregistered tests: {', '.join(sorted(unexpected))}")
    return {
        "schema": "reverse-alpha-arm64-suite-gate-v1",
        "status": "pass",
        "baseline_tests": len(baseline_names),
        "candidate_tests": len(candidate_names),
        "passed_tests": len(passed_names),
        "added_tests": sorted(candidate_names - baseline_names),
        "ctest_exit_code": ctest_exit_code,
    }


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--baseline-list", required=True, type=Path)
    parser.add_argument("--candidate-list", required=True, type=Path)
    parser.add_argument("--junit", required=True, type=Path)
    parser.add_argument("--expected-baseline-count", type=int, default=157)
    parser.add_argument("--ctest-exit-code", type=int, default=0)
    parser.add_argument("--require-aarch64", action="store_true")
    args = parser.parse_args(argv)
    try:
        architecture = platform.machine().lower()
        if args.require_aarch64 and architecture not in ("aarch64", "arm64"):
            raise GateError(f"gate host is {architecture}, expected native ARM64")
        baseline = read_json(args.baseline_list)
        candidate = read_json(args.candidate_list)
        try:
            junit = ET.parse(args.junit).getroot()
        except (OSError, ET.ParseError) as error:
            raise GateError(f"cannot read JUnit {args.junit}: {error}") from error
        result = verify_suite(baseline, candidate, junit,
                              args.expected_baseline_count, args.ctest_exit_code)
        result["gate_host_architecture"] = architecture
        result["inputs_sha256"] = {
            key: hashlib.sha256(path.read_bytes()).hexdigest()
            for key, path in (("baseline_list", args.baseline_list),
                              ("candidate_list", args.candidate_list), ("junit", args.junit))
        }
        print(json.dumps(result, sort_keys=True))
        print(f"ARM64_SUITE_GATE_PASS original={result['baseline_tests']} "
              f"new={len(result['added_tests'])} total={result['passed_tests']}")
        return 0
    except (GateError, OSError) as error:
        print(f"ARM64_SUITE_GATE_REJECTED: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
