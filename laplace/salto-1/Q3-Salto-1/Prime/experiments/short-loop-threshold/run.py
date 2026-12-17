#!/usr/bin/env python3
"""Compare memory admission minima in a temporary build of the real guest processor."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

experiment = Path(__file__).resolve().parent
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--mundo-x", type=Path, default=experiment.parents[1] / "deps/mundo-X")
parser.add_argument("--bus-bits", type=int, choices=[256, 512], default=512)
args = parser.parse_args()
mundo = args.mundo_x.resolve()

with tempfile.TemporaryDirectory(prefix="short-loop-benchmark-") as directory:
    build = Path(directory)
    native = build / "pc-android/native"
    shutil.copytree(mundo / "pc-android/native", native)
    header = native / "x86_memory_law.inc"
    code = header.read_text()
    default = "constexpr unsigned minimum_rounds = 4;"
    if code.count(default) != 1:
        raise RuntimeError("Update this experiment for the current memory threshold")
    header.write_text(code.replace(default, "const unsigned minimum_rounds = ::benchmark_minimum;"))
    executable = build / "benchmark"
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", "-O2", "-pthread", "-DMUNDO_X_PC_STATE_RAM=1",
                    f"-DMUNDO_X_RAM_BUS_BITS={args.bus_bits}", f"-I{build}", f"-I{mundo / 'native/include'}",
                    str(experiment / "benchmark.cpp"), "-lz", "-o", str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
