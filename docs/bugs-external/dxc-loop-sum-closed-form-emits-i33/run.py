#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.14"
# dependencies = []
# ///
"""Drive the closed-form loop sum reproduction.

Standalone: no shaped-core imports, no dev.py.
It compiles shader.hlsl with every dxc it finds, once per row of the matrix, with validation off, and reports the integer
types outside DXIL's i1, i8, i16, i32 and i64 that the module holds; where it holds one, also whether the validator takes it.

    uv run run.py

`$DXC` may name one dxc, or several separated by the path separator, to add to the ones found.
Exits 1 when any dxc found writes such a type for the failing row, whatever its validator says, 0 when none does, 2 when no dxc was found.
"""

from __future__ import annotations

import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).parent
SHADER = HERE / "shader.hlsl"
LEGAL = {1, 8, 16, 32, 64}

BASE = ["-T", "cs_6_0", "-O3"]

# (row, dxc flags); the first row is the failing shader, every other changes one ingredient
ROWS = [
    ("as written, cs_6_0 -O3", BASE),
    ("cs_6_6 -O3", ["-T", "cs_6_6", "-O3"]),
    ("cs_6_0 -O1", ["-T", "cs_6_0", "-O1"]),
    ("cs_6_0 -Od", ["-T", "cs_6_0", "-Od"]),
    ("a uint counter", [*BASE, "-DCOUNTER=uint"]),
    ("sum = sum * 3 + k", [*BASE, "-DSTEP=1"]),
    ("sum += 1", [*BASE, "-DSTEP=2"]),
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


def compile_row(dxc: Path, flags: list[str]) -> tuple[str, bool]:
    """The illegal widths DXC writes, read with validation off, and what its validator then says; and whether it wrote any."""
    with tempfile.TemporaryDirectory() as tmp:
        listing = Path(tmp) / "out.ll"
        out = subprocess.run([str(dxc), "-E", "main", *flags, "-Vd", str(SHADER), "-Fc", str(listing)],
                             capture_output=True, text=True)
        if out.returncode != 0:
            first = next((line for line in (out.stdout + out.stderr).splitlines() if "error" in line), "")
            return f"refused: {first.strip()[:60]}", False
        widths = {int(w) for w in re.findall(r"\bi(\d+)\b", listing.read_text(encoding="utf-8", errors="replace"))}
    illegal = sorted(widths - LEGAL)
    if not illegal:
        return "legal types only", False
    null = "NUL" if os.name == "nt" else "/dev/null"
    validated = subprocess.run([str(dxc), "-E", "main", *flags, str(SHADER), "-Fo", null], capture_output=True, text=True)
    verdict = "its validator accepts it" if validated.returncode == 0 else "its validator refuses it"
    return "writes " + ", ".join(f"i{w}" for w in illegal) + f"; {verdict}", True


def main() -> int:
    dxcs = find_dxcs()
    if not dxcs:
        print("no dxc found: set DXC, install a Windows SDK, or put dxc on PATH")
        return 2
    reproduced = False
    for dxc in dxcs:
        print(f"\n{dxc}  ({version_of(dxc)})\n")
        print(f"{'row':<26}  result")
        print(f"{'-' * 26}  {'-' * 44}")
        for i, (row, flags) in enumerate(ROWS):
            result, writes_illegal = compile_row(dxc, flags)
            reproduced = reproduced or (i == 0 and writes_illegal)
            print(f"{row:<26}  {result}")
    print("\nreproduced" if reproduced else "\nnot reproduced")
    return 1 if reproduced else 0


if __name__ == "__main__":
    sys.exit(main())
