#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.14"
# dependencies = []
# ///
"""Drive the transposed const row_major local reproduction.

Standalone: no shaped-core imports, no dev.py.
It compiles shader.hlsl with every dxc it finds, once per row of the matrix, and reads the twelve floats the shader
stores from the DXIL text: the rows (1 0 0 4) (0 1 0 0) (0 0 1 2) are right, and anything else is not.

    uv run run.py

`$DXC` may name one dxc, or several separated by the path separator, to add to the ones found.
Exits 1 when any dxc found stores the first row wrong, 0 when none does, 2 when no dxc was found.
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
RIGHT = [1.0, 0.0, 0.0, 4.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 2.0]

# (row, dxc flags); the first row is the failing shader, every other changes one ingredient
ROWS = [
    ("as written, cs_6_8 -O3", ["-T", "cs_6_8"]),
    ("cs_6_0", ["-T", "cs_6_0"]),
    ("-Od", ["-T", "cs_6_8", "-Od"]),
    ("row_major, not const", ["-T", "cs_6_8", "-DQUALIFIER=row_major"]),
    ("const, no order", ["-T", "cs_6_8", "-DQUALIFIER=const"]),
    ("const column_major", ["-T", "cs_6_8", "-DQUALIFIER=const column_major"]),
    ("static const row_major", ["-T", "cs_6_8", "-DQUALIFIER=static const row_major"]),
    ("from a buffer", ["-T", "cs_6_8", "-DFROM_BUFFER=1"]),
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


def stored_floats(listing: str) -> list[float] | None:
    """The constant floats the shader stores, in store order, or None where they are not constants."""
    values: list[float] = []
    for line in listing.splitlines():
        if not re.search(r"\b(raw)?[bB]ufferStore\.f32\(", line) or line.lstrip().startswith("declare"):
            continue
        floats = re.findall(r"float (-?[0-9.]+e[+-][0-9]+|%\w+)", line)
        if any(f.startswith("%") for f in floats):
            return None
        values.extend(float(f) for f in floats)
    return values


def compile_row(dxc: Path, flags: list[str]) -> tuple[str, bool]:
    """What DXC stores for the row, and whether that is wrong."""
    with tempfile.TemporaryDirectory() as tmp:
        listing = Path(tmp) / "out.txt"
        out = subprocess.run([str(dxc), "-E", "main", "-HV", "2021", *flags, str(SHADER), "-Fc", str(listing)],
                             capture_output=True, text=True)
        if out.returncode != 0:
            first = next((line for line in (out.stdout + out.stderr).splitlines() if "error" in line), "")
            return f"refused: {first.strip()[:60]}", False
        values = stored_floats(listing.read_text(encoding="utf-8", errors="replace"))
    if values is None:
        return "stores values not folded to constants, so nothing to compare", False
    if values == RIGHT:
        return "stores the rows", False
    return "stores " + " ".join(f"{v:g}" for v in values), True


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
            result, wrong = compile_row(dxc, flags)
            reproduced = reproduced or (i == 0 and wrong)
            print(f"{row:<26}  {result}")
    print("\nreproduced" if reproduced else "\nnot reproduced")
    return 1 if reproduced else 0


if __name__ == "__main__":
    sys.exit(main())
