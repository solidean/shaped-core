#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.14"
# dependencies = []
# ///
"""Drive the WARP null-BLAS-instance reproduction.

Standalone: no shaped-core imports, no dev.py.
It builds repro.cc with clang-cl and compiles shader.hlsl with the dxc that --dxc names, else the DXC environment
variable, else dxc on PATH; dxil.dll must stand beside it so the shader is signed.
Every mode runs on the system's WARP, and on the d3d10warp.dll --warp names, copied beside the executable, where given.
Each run repeats, since the fault does not come every time on every WARP.
Windows only, since the harness is D3D12's.

    uv run run.py [--warp <d3d10warp.dll>] [--dxc <dxc.exe>] [--runs N]

Exits 1 when a WARP faults or traces wrong on an instance naming no BLAS while every control is right,
0 when none does, 2 when inconclusive.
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

CONTROL = "--valid"
TRIGGERS = ("--null-build-only", "--null")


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
        return -1, "timeout"
    line = out.stdout.strip() or f"no output, exit 0x{out.returncode & 0xFFFFFFFF:08X}"
    return out.returncode, line


def summarize(codes: list[int]) -> str:
    right = codes.count(0)
    wrong = codes.count(2)
    faulted = len(codes) - right - wrong
    return f"{right} right, {wrong} wrong, {faulted} faulted or removed"


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--warp", type=Path, help="a d3d10warp.dll to test beside the system's")
    parser.add_argument("--dxc", type=Path)
    parser.add_argument("--runs", type=int, default=10)
    args = parser.parse_args()
    if sys.platform != "win32":
        print("D3D12 runs on Windows alone")
        return 2
    if args.warp is not None and not args.warp.is_file():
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
        exes = [("system", system_exe)]
        if args.warp is not None:
            given_dir = workdir / "given"
            given_dir.mkdir()
            given_exe = given_dir / "repro.exe"
            shutil.copy2(system_exe, given_exe)
            shutil.copy2(args.warp, given_dir / "d3d10warp.dll")
            exes.append(("given", given_exe))

        codes: dict[tuple[str, str], list[int]] = {}
        for which, exe in exes:
            for mode in (CONTROL, *TRIGGERS):
                runs = [run(exe, shader, mode) for _ in range(args.runs)]
                codes[(which, mode)] = [code for code, _ in runs]
                lines = sorted({line for _, line in runs})
                print(f"{which:7} {mode:18} {summarize(codes[(which, mode)])}")
                for line in lines:
                    print(f"{'':27}{line}")

    if any(code != 0 for which, _ in exes for code in codes[(which, CONTROL)]):
        print("inconclusive: an instance naming a BLAS is wrong too")
        return 2
    broken = [which for which, _ in exes if any(code != 0 for mode in TRIGGERS for code in codes[(which, mode)])]
    if broken:
        print(f"REPRODUCED on {', '.join(broken)}: an instance naming no BLAS faults or traces wrong")
        return 1
    print("not reproduced: every WARP takes an instance naming no BLAS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
