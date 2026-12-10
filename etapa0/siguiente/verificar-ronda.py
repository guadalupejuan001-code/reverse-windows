#!/usr/bin/env python3
"""Check the recorded 14 executables and five Laplace 11 counters."""
import re
import sys
from pathlib import Path

report = Path(sys.argv[1]).read_text()
runs = re.findall(r"^(reverse_windows_\w+) rc=(\d+) ", report, re.MULTILINE)
assert len(runs) == len({name for name, _ in runs}) == 14, runs
assert all(rc == "0" for _, rc in runs), runs
minimums = {
    "MEMORY_LAW": 85902,
    "LAPLACE_COMPOSER": 981872,
    "LAW_COMPOSER": 172816646,
    "EVOLUTION_LAW": 71392244,
    "ZERO_REGION": 7072182,
}
for name, minimum in minimums.items():
    match = re.search(rf"\b{name}_PASS[^\n]*?checks=(\d+)", report)
    assert match and int(match[1]) >= minimum, (name, match and int(match[1]), minimum)
print("LAPLACE_RONDA_PASS tests=14 counters_gte_laplace11=5")
