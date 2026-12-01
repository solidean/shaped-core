#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.14"
# dependencies = []
# ///
"""Drive the short-circuit over a constant-buffer struct copy reproduction.

Standalone: no shaped-core imports, no dev.py.
It compiles shader.hlsl with every dxc it finds, once per row of the matrix, and reports whether dxc crashes with
"llvm::cast<X>() argument of incompatible type", compiles, or refuses the shader with another message.

    uv run run.py

`$DXC` may name one dxc, or several separated by the path separator, to add to the ones found.
Exits 1 when the failing row crashes any dxc found, 0 when none crashes, 2 when no dxc was found.
"""

from __future__ import annotations

import os
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).parent
SHADER = HERE / "shader.hlsl"
MESSAGE = "argument of incompatible type"

BASE = ["-T", "ps_6_6", "-O3"]

# (row, dxc flags); the first row is the failing shader, every other changes one ingredient
ROWS = [
    ("as written, ps_6_6 -O3", BASE),
    ("ps_6_0 -O3", ["-T", "ps_6_0", "-O3"]),
    ("ps_6_6 -O1", ["-T", "ps_6_6", "-O1"]),
    ("ps_6_6 -Od", ["-T", "ps_6_6", "-Od"]),
    ("-HV 2018: && evaluates both", [*BASE, "-HV", "2018"]),
    ("-spirv", [*BASE, "-spirv"]),
    ("no short-circuit first", [*BASE, "-DLEFT=1"]),
    ("or() first", [*BASE, "-DLEFT=2"]),
    ("the copy ahead of it", [*BASE, "-DCOPY_FIRST=1"]),
    ("the member read in place", [*BASE, "-DCOPY=1"]),
    ("the member copied alone", [*BASE, "-DCOPY=2"]),
    ("and() second", [*BASE, "-DRIGHT=1"]),
    ("|| second", [*BASE, "-DRIGHT=2"]),
    ("a cbuffer block", [*BASE, "-DSOURCE=1"]),
    ("a StructuredBuffer", [*BASE, "-DSOURCE=2"]),
]


def find_dxcs() -> list[Path]:
    """`$DXC`, shaped-core's fetched dxc where this sits in the tree, the newest Windows SDK's, and the one on PATH."""
    found: list[Path] = []
    exe = "dxc.exe" if os.name == "nt" else "dxc"
    if os.environ.get("DXC"):
        found.extend(Path(p) for p in os.environ["DXC"].split(os.pathsep) if p)
    fetched = HERE.parents[2] / "extern" / "dxc" / ".install" / "bin" / exe
    if fetched.exists():
        found.append(fetched)
    kits = Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")) / "Windows Kits" / "10" / "bin"
    if kits.exists():
        sdks = sorted((p for p in kits.glob("10.*") if (p / "x64" / "dxc.exe").exists()), key=lambda p: p.name)
        if sdks:
            found.append(sdks[-1] / "x64" / "dxc.exe")
    if on_path := shutil.which("dxc"):
        found.append(Path(on_path))
    unique: list[Path] = []
    for path in found:
        if path.exists() and path.resolve() not in [u.resolve() for u in unique]:
            unique.append(path)
    return unique


def version_of(dxc: Path) -> str:
    out = subprocess.run([str(dxc), "--version"], capture_output=True, text=True)
    text = (out.stdout + out.stderr).strip().splitlines()
    return text[0].split(" - ")[-1] if text else "unknown"


def compile_row(dxc: Path, flags: list[str]) -> str:
    null = "NUL" if os.name == "nt" else "/dev/null"
    out = subprocess.run([str(dxc), "-E", "main", *flags, str(SHADER), "-Fo", null], capture_output=True, text=True)
    text = out.stdout + out.stderr
    if MESSAGE in text:
        return "crashes"
    if out.returncode == 0:
        return "compiles"
    first = next((line for line in text.splitlines() if "error" in line), text.strip()[:60])
    return f"refused: {first.strip()}"


def main() -> int:
    dxcs = find_dxcs()
    if not dxcs:
        print("no dxc found: set DXC, install a Windows SDK, or put dxc on PATH")
        return 2
    reproduced = False
    for dxc in dxcs:
        print(f"\n{dxc}  ({version_of(dxc)})\n")
        print(f"{'row':<30}  result")
        print(f"{'-' * 30}  {'-' * 34}")
        for i, (row, flags) in enumerate(ROWS):
            result = compile_row(dxc, flags)
            reproduced = reproduced or (i == 0 and result == "crashes")
            print(f"{row:<30}  {result}")
    print("\nreproduced" if reproduced else "\nnot reproduced")
    return 1 if reproduced else 0


if __name__ == "__main__":
    sys.exit(main())
