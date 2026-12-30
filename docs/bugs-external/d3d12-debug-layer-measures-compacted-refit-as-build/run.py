#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.14"
# dependencies = []
# ///
"""Drive the reproduction of the D3D12 debug layer measuring a compacted structure's update as a fresh build.

Standalone: no shaped-core imports, no dev.py.
It builds repro.cc with clang-cl and runs it on every adapter with ray tracing.
The D3D12 runtime is the system's, or the Agility SDK's in the directory given: the one holding D3D12Core.dll.
Windows only, with the Graphics Tools feature, which holds the debug layer.

    uv run run.py [extern/agility/.install/bin]

Exits 1 when the update of a compacted structure alone is reported, 0 when nothing is, 2 when the run is inconclusive.
"""

from __future__ import annotations

import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

SOURCE = Path(__file__).parent / "repro.cc"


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


def main() -> int:
    if sys.platform != "win32":
        print("D3D12 runs on Windows alone")
        return 2
    agility = [str(Path(arg).resolve()) for arg in sys.argv[1:2]]
    with tempfile.TemporaryDirectory() as tmp:
        exe = build(Path(tmp))
        if exe is None:
            return 2
        try:
            out = subprocess.run([str(exe), *agility], capture_output=True, text=True, timeout=120)
        except subprocess.TimeoutExpired:
            print("inconclusive: repro.exe timed out")
            return 2
    print(out.stdout.rstrip())
    if out.returncode == 1:
        print("REPRODUCED: the debug layer reports a compacted structure's update in place as writing past its buffer")
        return 1
    if out.returncode == 0:
        print("not reproduced: no update is reported")
        return 0
    print("inconclusive: an adapter failed, or a control was reported")
    return 2


if __name__ == "__main__":
    sys.exit(main())
