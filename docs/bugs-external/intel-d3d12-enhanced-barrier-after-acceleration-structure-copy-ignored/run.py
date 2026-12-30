#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.14"
# dependencies = []
# ///
"""Drive the reproduction of Intel's dx12 driver ignoring an enhanced barrier after an acceleration-structure copy.

Standalone: no shaped-core imports, no dev.py.
It builds repro.cc with clang-cl and compiles trace.hlsl with the dxc that --dxc names, else the DXC environment
variable, else dxc on PATH; dxil.dll must stand beside it so the shader is signed.
It runs on the system's D3D12 runtime, on the first hardware adapter whose name holds --adapter (default "Intel").
Windows only, since the harness is D3D12's.

    uv run run.py [--adapter <name part>] [--dxc <dxc.exe>]

Exits 1 when the legacy barrier orders the copy and an enhanced one does not, 0 when every barrier does,
2 when inconclusive.
"""

from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).parent
SOURCE = HERE / "repro.cc"
SHADER = HERE / "trace.hlsl"

# (mode, barrier); the first two are controls, the rest enhanced barriers, and "none" the negative control
RUNS = (
    ("plain", "uav"),
    ("compact", "uav"),
    ("compact-update", "uav"),
    ("compact", "buffer"),
    ("compact", "global"),
    ("compact", "all"),
    ("compact-update", "buffer"),
    ("compact", "none"),
)


def find_dxc(given: Path | None) -> Path | None:
    if given is not None:
        return given
    if os.environ.get("DXC"):
        return Path(os.environ["DXC"])
    found = shutil.which("dxc")
    return Path(found) if found else None


def build(workdir: Path) -> Path | None:
    exe = workdir / "repro.exe"
    if not shutil.which("clang-cl"):
        print("no clang-cl on PATH", file=sys.stderr)
        return None
    cmd = ["clang-cl", "/O2", "/std:c++20", "/EHsc", "/MD", "/nologo", str(SOURCE), f"/Fe:{exe}",
           f"/Fo:{workdir / 'repro.obj'}"]
    out = subprocess.run(cmd, capture_output=True, text=True, cwd=workdir)
    if out.returncode != 0 or not exe.is_file():
        print(out.stdout, out.stderr, file=sys.stderr)
        return None
    return exe


def run(exe: Path, shader: Path, adapter: str, mode: str, barrier: str) -> tuple[int, str]:
    cmd = [str(exe), str(shader), "--mode", mode, "--barrier", barrier, "--adapter", adapter]
    try:
        out = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
    except subprocess.TimeoutExpired:
        return 4, "timeout"
    return out.returncode, out.stdout.strip()


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--adapter", default="Intel", help="a part of the adapter's name")
    parser.add_argument("--dxc", type=Path)
    args = parser.parse_args()
    if sys.platform != "win32":
        print("D3D12 runs on Windows alone")
        return 2
    dxc = find_dxc(args.dxc)
    if dxc is None:
        print("no dxc found; pass --dxc or set DXC")
        return 2
    with tempfile.TemporaryDirectory() as tmp:
        workdir = Path(tmp)
        exe = build(workdir)
        if exe is None:
            return 2
        shader = workdir / "trace.dxil"
        out = subprocess.run([str(dxc), "-nologo", "-T", "cs_6_5", "-E", "main", "-Fo", str(shader), str(SHADER)],
                             capture_output=True, text=True)
        if out.returncode != 0:
            print(out.stdout, out.stderr, file=sys.stderr)
            return 2

        codes: dict[tuple[str, str], int] = {}
        for mode, barrier in RUNS:
            code, line = run(exe, shader, args.adapter, mode, barrier)
            codes[(mode, barrier)] = code
            print(f"{mode:15} {barrier:7} {line}")
            if code in (3, 4):
                print("inconclusive: the run could not set up")
                return 2

    if any(codes[r] != 0 for r in RUNS[:3]):
        print("inconclusive: a control with the legacy barrier is wrong too")
        return 2
    enhanced = [codes[r] for r in RUNS[3:7]]
    if any(c != 0 for c in enhanced):
        print("REPRODUCED: an enhanced barrier after the compacted copy does not order it, a legacy UAV barrier does")
        return 1
    print("not reproduced: every enhanced barrier orders the copy as the legacy one does")
    return 0


if __name__ == "__main__":
    sys.exit(main())
