"""Preserve every build 111 test and checks count for the same architecture."""
import json
from pathlib import Path
import re
import sys
import xml.etree.ElementTree as ET

# Some executables report multiple independently labelled assertion counts.
def counts(output):
    counters = {}
    for line in output.splitlines():
        hits = re.findall(r'(?:\bchecks=|"checks"\s*:\s*)(\d+)', line)
        if hits:
            label = line.split()[0]
            if line.lstrip().startswith("{"):
                # A compact JSON report can be a single word. Its numeric
                # payload can grow without changing its counter identity.
                label = "JSON:" + next(iter(json.loads(line)))
            counters.setdefault(label, []).extend(map(int, hits))
    return counters

def read_suite(xml):
    cases = {}
    for case in ET.fromstring(xml).findall("testcase"):
        name = case.attrib["name"]
        if name in cases:
            raise ValueError(f"duplicate test {name}")
        cases[name] = {
            "ran": case.find("skipped") is None and case.get("status") != "notrun",
            "checks": counts(case.findtext("system-out", "")),
        }
    return cases

def read_round(output):
    rows = {}
    for line in output.splitlines():
        row = re.fullmatch(r"(reverse_windows_\w+) rc=(\d+) [^:]+: (.*)", line)
        if row:
            name, rc, summary = row.groups()
            if name in rows or rc != "0":
                raise ValueError(line)
            rows[name] = {"ran": True, "checks": counts(summary)}
    if len(rows) != 14:
        raise ValueError(f"expected 14 round executables, got {len(rows)}")
    return rows

def verify(baseline, candidate):
    checked = 0
    for name, target in baseline.items():
        test = candidate.get(name)
        if test is None or (target["ran"] and not test["ran"]):
            raise ValueError(f"missing or skipped baseline test {name}")
        for label, ref in target["checks"].items():
            observed = test["checks"].get(label, [])
            if len(observed) < len(ref) or any(v < floor for v, floor in zip(observed, ref)):
                raise ValueError(f"{name} {label}: measured={observed} build111={ref}")
            checked += len(ref)
    return checked

if __name__ == '__main__':
    lane, xml, *round_path = sys.argv[1:]
    base = json.loads(Path(__file__).with_name("baseline111.json").read_text())
    suite = read_suite(Path(xml).read_bytes())
    n = verify(base[lane], suite)
    print("BUILD111_SUITE_FLOOR_PASS", lane, f"baseline_tests={len(base[lane])}", f"checks_fields={n}")
    if round_path:
        round_data = read_round(Path(round_path[0]).read_text())
        nr = verify(base["ronda"], round_data)
        print("BUILD111_ROUND_FLOOR_PASS", f"programs={len(round_data)}", f"checks_fields={nr}")
