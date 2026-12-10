#!/usr/bin/env python3
"""Force the invalid RSA accounting and require the family validator to reject it."""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

prime = Path(os.environ["P"]).resolve()
source = (prime / "src/laplace_family_diagnostic.hpp").read_text()
test = prime / "tests/laplace_family_diagnostic_test.cpp"
anchor = 'row("rsa_filas_de_reduccion",rsa,0)'
assert source.count(anchor) == 1

with tempfile.TemporaryDirectory() as folder:
    directory = Path(folder)
    (directory / "laplace_family_diagnostic.hpp").write_text(
        source.replace(anchor, 'row("rsa_filas_de_reduccion",rsa,rsa)')
    )
    copied_test = directory / test.name
    copied_test.write_text(test.read_text())
    executable = directory / "test"
    subprocess.run(["bash", sys.argv[1], str(copied_test), str(executable), "-lz"], check=True)
    result = subprocess.run([executable], capture_output=True, text=True, check=False)
    assert result.returncode == 1 and result.stderr.rstrip() == "walked RSA counted as closed", result
    print("native_rsa_as_closed DETECTED", result.stderr.rstrip())
