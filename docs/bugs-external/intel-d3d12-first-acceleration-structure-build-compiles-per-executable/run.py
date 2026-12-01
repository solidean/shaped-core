#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.14"
# dependencies = []
# ///
"""Drive the first-acceleration-structure-build reproduction.

Standalone: no shaped-core imports, no dev.py.
It builds repro.cc with clang-cl once, then runs that one binary under executable names the driver has never seen.
Windows only, since the bug is in a D3D12 driver.

    uv run run.py [--vendor <hex PCI id>]

`--vendor` runs on the first adapter of one PCI vendor, `1002` for AMD, instead of the high-performance one.

Exits 1 when a never-seen executable name pays seconds at its first build and its second run pays milliseconds,
0 when the first build is fast under a new name, 2 when the run is inconclusive.
"""

from __future__ import annotations

import argparse
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).parent
SOURCE = HERE / "repro.cc"

# a first build this slow is the compile; a healthy driver records one triangle in milliseconds
SLOW_S = 5.0
FAST_S = 1.0


def build(workdir: Path) -> Path | None:
    """Compile repro.cc with clang-cl, which finds the Windows SDK and the MSVC libraries on its own."""
    exe = workdir / "repro.exe"
    if not shutil.which("clang-cl"):
        print("no clang-cl on PATH", file=sys.stderr)
        return None
    cmd = ["clang-cl", "/O2", "/std:c++20", "/EHsc", "/MD", "/nologo", str(SOURCE), f"/Fe:{exe}", f"/Fo:{workdir / 'repro.obj'}"]
    out = subprocess.run(cmd, capture_output=True, text=True, cwd=workdir)
    if out.returncode != 0 or not exe.is_file():
        print(out.stdout)
        print(out.stderr, file=sys.stderr)
        return None
    return exe


def run(exe: Path, vendor: str | None) -> dict[str, float] | None:
    """One fresh process; the call timings it printed, or None where it failed."""
    try:
        out = subprocess.run([str(exe), *([vendor] if vendor else [])], capture_output=True, text=True, timeout=180)
    except subprocess.TimeoutExpired:
        print("    timed out")
        return None
    print(f"    {out.stdout.strip().replace(chr(10), '  ')}")
    if out.returncode != 0:
        return None
    return {k: float(v) for k, v in re.findall(r"(\w+)=([0-9.]+)", out.stdout)}


def fresh_name(exe: Path) -> Path:
    """The same binary under a name no earlier run used, so the driver's cache has nothing for it."""
    copy = exe.with_name(f"repro-{time.time_ns()}.exe")
    shutil.copyfile(exe, copy)
    return copy


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--vendor", help="hex PCI vendor of the adapter to run on, 1002 for AMD")
    vendor = parser.parse_args().vendor
    if sys.platform != "win32":
        print("the bug is in a D3D12 driver, so this runs on Windows alone")
        return 2
    # one stable directory rather than a fresh temporary one, so reruns leave no litter
    workdir = Path(tempfile.gettempdir()) / "intel-first-acceleration-structure-build-repro"
    workdir.mkdir(exist_ok=True)
    for stale in workdir.glob("repro-*.exe"):
        stale.unlink(missing_ok=True)
    exe = build(workdir)
    if exe is None:
        return 2

    first = fresh_name(exe)
    second = fresh_name(exe)
    print(f"a new executable name ({first.name}):")
    cold = run(first, vendor)
    print("the same name again:")
    warm = run(first, vendor)
    print(f"the identical binary under another new name ({second.name}):")
    renamed = run(second, vendor)
    for copy in (first, second):
        copy.unlink(missing_ok=True)
    if cold is None or warm is None or renamed is None:
        print("inconclusive: a run did not complete")
        return 2

    print(f"first build: {cold['first']:.3f} s cold, {warm['first']:.3f} s warm, {renamed['first']:.3f} s renamed")
    if cold["first"] > SLOW_S and renamed["first"] > SLOW_S and warm["first"] < FAST_S:
        print("REPRODUCED: the first acceleration-structure build compiles for seconds once per executable name")
        return 1
    if cold["first"] < FAST_S and renamed["first"] < FAST_S:
        print("not reproduced: the first build is fast under a new executable name")
        return 0
    print("inconclusive: neither clearly fast nor clearly slow")
    return 2


if __name__ == "__main__":
    sys.exit(main())
