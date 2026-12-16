#!/usr/bin/env python3
"""Check that the complete-suite gate cannot silently lose test coverage."""

import copy
import importlib.util
import json
from pathlib import Path
import tempfile
import unittest
from unittest import mock
import xml.etree.ElementTree as ET


spec = importlib.util.spec_from_file_location(
    "verify_arm64_suite", Path(__file__).resolve().parents[1] / "scripts/verify_arm64_suite.py")
gate = importlib.util.module_from_spec(spec)
spec.loader.exec_module(gate)


def inventory(names):
    return {"kind": "ctestInfo", "version": {"major": 1, "minor": 0},
            "tests": [{"name": name, "properties": []} for name in names]}


def report(names):
    suite = ET.Element("testsuite", tests=str(len(names)), failures="0", errors="0", skipped="0", disabled="0")
    for name in names:
        ET.SubElement(suite, "testcase", name=name, status="run", time="0.001")
    return suite


class CompleteSuiteGateTest(unittest.TestCase):
    def setUp(self):
        self.names = [f"original_{number:03d}" for number in range(157)]
        self.baseline = inventory(self.names)
        self.candidate = inventory(self.names + ["new_contract"])
        self.xml = report(self.names + ["new_contract"])

    def verify(self, **kwargs):
        return gate.verify_suite(self.baseline, self.candidate, self.xml, **kwargs)

    def rejected(self, pattern, **kwargs):
        with self.assertRaisesRegex(gate.GateError, pattern):
            self.verify(**kwargs)

    def test_accepts_all_original_and_new_tests(self):
        result = self.verify()
        self.assertEqual(result["baseline_tests"], 157)
        self.assertEqual(result["passed_tests"], 158)
        self.assertEqual(result["added_tests"], ["new_contract"])

    def test_rejects_reduced_old_gate(self):
        self.baseline = inventory(self.names[:42])
        self.rejected("expected exactly 157")

    def test_rejects_wrong_baseline_profile(self):
        self.baseline["tests"].pop()
        self.rejected("expected exactly 157")

    def test_rejects_removed_baseline_registration(self):
        self.candidate["tests"].pop(2)
        self.rejected("removed baseline tests: original_002")

    def test_rejects_original_result_missing(self):
        self.xml.remove(self.xml[2])
        self.xml.set("tests", "157")
        self.rejected("missing registered tests: original_002")

    def test_rejects_new_result_missing(self):
        self.xml.remove(self.xml[-1])
        self.xml.set("tests", "157")
        self.rejected("missing registered tests: new_contract")

    def test_rejects_unregistered_result(self):
        ET.SubElement(self.xml, "testcase", name="unregistered", status="run")
        self.xml.set("tests", "159")
        self.rejected("unregistered tests: unregistered")

    def test_rejects_failure_error_and_skip_even_with_pass_status(self):
        for tag in ("failure", "error", "skipped"):
            with self.subTest(tag=tag):
                self.xml = report(self.names + ["new_contract"])
                self.xml[-1].set("status", "pass")
                ET.SubElement(self.xml[-1], tag)
                self.rejected("new_contract has " + tag)

    def test_rejects_unsuccessful_or_unknown_status(self):
        for status in ("notrun", "disabled", "skip", "fail", "error", "interrupted", "mystery"):
            with self.subTest(status=status):
                self.xml[-1].set("status", status)
                self.rejected("unsuccessful or unknown status")

    def test_rejects_inconsistent_result_attribute(self):
        self.xml[-1].set("result", "suppressed")
        self.rejected("unsuccessful or unknown result")

    def test_rejects_duplicate_result(self):
        ET.SubElement(self.xml, "testcase", name=self.names[0], status="run")
        self.xml.set("tests", "159")
        self.rejected("duplicate result")

    def test_rejects_duplicate_inventory_name(self):
        self.candidate["tests"].append(copy.deepcopy(self.candidate["tests"][0]))
        self.rejected("duplicate test name")

    def test_rejects_disabled_registration(self):
        self.candidate["tests"][-1]["properties"].append({"name": "DISABLED", "value": True})
        self.rejected("disabled test: new_contract")

    def test_rejects_summary_disagreement(self):
        for key, value in (("tests", "157"), ("failures", "1"), ("errors", "1"),
                           ("skipped", "1"), ("disabled", "1"), ("tests", "bad")):
            with self.subTest(key=key, value=value):
                self.xml = report(self.names + ["new_contract"])
                self.xml.set(key, value)
                self.rejected("suite")

    def test_rejects_nonzero_ctest_exit_code(self):
        self.rejected("CTest exited with code 8", ctest_exit_code=8)

    def test_accepts_nested_junit_and_checks_all_summaries(self):
        first = report(self.names)
        second = report(["new_contract"])
        self.xml = ET.Element("testsuites", tests="158", failures="0")
        self.xml.extend([first, second])
        self.assertEqual(self.verify()["passed_tests"], 158)
        second.set("errors", "1")
        self.rejected("suite errors=1")

    def test_accepts_standard_junit_without_status(self):
        for case in self.xml:
            del case.attrib["status"]
        self.assertEqual(self.verify()["passed_tests"], 158)

    def test_rejects_empty_and_malformed_inventory(self):
        for document in ({}, [], {"kind": "wrong"}, inventory([])):
            with self.subTest(document=document):
                self.candidate = document
                self.rejected("candidate:")

    def test_rejects_empty_wrong_root_and_unnamed_junit(self):
        for xml in (ET.Element("testsuite"), ET.Element("other"), report([""])):
            with self.subTest(root=xml.tag):
                self.xml = xml
                self.rejected("JUnit:")

    def test_cli_success_rejection_and_native_host_check(self):
        with tempfile.TemporaryDirectory(prefix="complete-suite-gate-") as tmp:
            paths = [Path(tmp) / name for name in ("base.json", "new.json", "results.xml")]
            paths[0].write_text(json.dumps(self.baseline))
            paths[1].write_text(json.dumps(self.candidate))
            ET.ElementTree(self.xml).write(paths[2], encoding="utf-8")
            args = ["--baseline-list", str(paths[0]), "--candidate-list", str(paths[1]),
                    "--junit", str(paths[2]), "--require-aarch64"]
            with mock.patch.object(gate.platform, "machine", return_value="aarch64"), \
                    mock.patch.object(gate.sys, "stdout"), mock.patch.object(gate.sys, "stderr"):
                self.assertEqual(gate.main(args), 0)
                paths[2].write_text("<testsuite>")
                self.assertEqual(gate.main(args), 1)
            with mock.patch.object(gate.platform, "machine", return_value="x86_64"), \
                    mock.patch.object(gate.sys, "stderr"):
                self.assertEqual(gate.main(args), 1)

    def test_rejects_duplicate_json_fields(self):
        with tempfile.TemporaryDirectory(prefix="complete-suite-json-") as tmp:
            path = Path(tmp) / "duplicate.json"
            path.write_text('{"tests": [], "tests": []}')
            with self.assertRaisesRegex(gate.GateError, "duplicate JSON key"):
                gate.read_json(path)


if __name__ == "__main__":
    unittest.main()
