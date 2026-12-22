#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.14"
# dependencies = []
# ///
"""Drive the WARP procedural-refit reproduction.

Standalone: no shaped-core imports, no dev.py.
It builds repro.cc with clang-cl and compiles shader.hlsl with the dxc that --dxc names, else the DXC environment
variable, else dxc on PATH; dxil.dll must stand beside it so the shader is signed.
Every mode runs twice: on the system's WARP, and on the d3d10warp.dll --warp names, copied beside the executable.
Windows only, since the harness is D3D12's.

    uv run run.py --warp <d3d10warp.dll> [--dxc <dxc.exe>]

Exits 1 when the given WARP gets the in-place refit wrong while every control is right, 0 when it gets it right,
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
SHADER = HERE / "shader.hlsl"

MODES = ("--built", "--built-moved", "--refit-into-another", "--refit-in-place")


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
    cmd = ["clang-cl", "/O2", "/std:c++17", "/EHsc", "/MD", "/nologo", str(SOURCE), f"/Fe:{exe}",
           f"/Fo:{workdir / 'repro.obj'}"]
    out = subprocess.run(cmd, capture_output=True, text=True, cwd=workdir)
    if out.returncode != 0 or not exe.is_file():
        print(out.stdout, out.stderr, file=sys.stderr)
        return None
    return exe


def run(exe: Path, shader: Path, mode: str) -> tuple[int, str]:
    try:
        out = subprocess.run([str(exe), str(shader), mode], capture_output=True, text=True, timeout=120)
    except subprocess.TimeoutExpired:
        return 4, "timeout"
    return out.returncode, out.stdout.strip()


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--warp", type=Path, required=True, help="the d3d10warp.dll to test against the system's")
    parser.add_argument("--dxc", type=Path)
    args = parser.parse_args()
    if sys.platform != "win32":
        print("D3D12 runs on Windows alone")
        return 2
    if not args.warp.is_file():
        print(f"no such file: {args.warp}")
        return 2
    dxc = find_dxc(args.dxc)
    if dxc is None:
        print("no dxc found; pass --dxc or set DXC")
        return 2
    with tempfile.TemporaryDirectory() as tmp:
        workdir = Path(tmp)
        system_exe = build(workdir)
        if system_exe is None:
            return 2
        shader = workdir / "shader.dxil"
        out = subprocess.run([str(dxc), "-nologo", "-T", "cs_6_5", "-E", "main", "-Fo", str(shader), str(SHADER)],
                             capture_output=True, text=True)
        if out.returncode != 0:
            print(out.stdout, out.stderr, file=sys.stderr)
            return 2
        pinned_dir = workdir / "pinned"
        pinned_dir.mkdir()
        pinned_exe = pinned_dir / "repro.exe"
        shutil.copy2(system_exe, pinned_exe)
        shutil.copy2(args.warp, pinned_dir / "d3d10warp.dll")

        codes: dict[tuple[str, str], int] = {}
        for which, exe in (("system", system_exe), ("given", pinned_exe)):
            for mode in MODES:
                code, line = run(exe, shader, mode)
                codes[(which, mode)] = code
                print(f"{which:7} {mode:22} {line}")

    if any(c not in (0, 2) for c in codes.values()):
        print("inconclusive: a run did not finish")
        return 2
    controls = [codes[(w, m)] for w in ("system", "given") for m in MODES[:3]] + [codes[("system", "--refit-in-place")]]
    if any(c != 0 for c in controls):
        print("inconclusive: a control is wrong too")
        return 2
    if codes[("given", "--refit-in-place")] == 2:
        print("REPRODUCED: the given WARP's in-place refit keeps boxes where they were built")
        return 1
    print("not reproduced: the given WARP refits in place as it builds")
    return 0


if __name__ == "__main__":
    sys.exit(main())
