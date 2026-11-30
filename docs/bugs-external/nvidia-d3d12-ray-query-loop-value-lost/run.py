#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.14"
# dependencies = []
# ///
"""Drive the NVIDIA D3D12 ray query loop reproduction.

Standalone: no shaped-core imports, no dev.py.
It builds repro.cc with clang-cl and compiles shader.hlsl's variants with dxc 1.9 (the one --dxc names, else the DXC
environment variable, else dxc on PATH); dxil.dll must stand beside dxcompiler.dll so the libraries are signed.
The Windows SDK 10.0.26100's dxc 1.8.2502.11 stops on this source with an internal error.
Each library runs in a process of its own, on the first adapter whose name contains --adapter (NVIDIA by default).
Windows only, since the harness is D3D12's.

    uv run run.py [--dxc <dxc.exe>] [--adapter <name substring>]

Exits 1 when the failing shader loses the nearest t while every control keeps it, 0 when nothing is lost, 2 when
inconclusive.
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

# label, dxc flags; the first two are the bug, the rest are controls
VARIANTS = (
    ("candidate loop, then TraceRay", []),
    ("the same at -Od", ["-Od"]),
    ("no skip-procedural flag", ["-D", "NO_SKIP_PROCEDURAL"]),
    ("skip-procedural in the trace's", ["-D", "SKIP_IN_TRACE"]),
    ("no TraceRay after the loop", ["-D", "NO_TRACERAY"]),
    ("committed, CommittedRayT after", ["-D", "COMMITTED"]),
)
BUG_COUNT = 2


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
           f"/Fo:{workdir / 'repro.obj'}", "/link", "d3d12.lib", "dxgi.lib"]
    out = subprocess.run(cmd, capture_output=True, text=True, cwd=workdir)
    if out.returncode != 0 or not exe.is_file():
        print(out.stdout, out.stderr, file=sys.stderr)
        return None
    return exe


def run(exe: Path, adapter: str, library: Path) -> tuple[str, str]:
    try:
        out = subprocess.run([str(exe), adapter, str(library)], capture_output=True, text=True, timeout=120)
    except subprocess.TimeoutExpired:
        return "timeout", ""
    lines = out.stdout.strip().splitlines()
    name = lines[0].removeprefix("adapter: ") if lines and lines[0].startswith("adapter: ") else ""
    last = lines[-1] if lines else ""
    if last.endswith("-> ok"):
        return "kept", name
    if last.endswith("-> FAIL"):
        detail = last.split(": ", 1)[1].split(";")[0] if ": " in last else ""
        return f"lost ({detail})", name
    return f"no result ({last or out.returncode})", name


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--dxc", type=Path)
    parser.add_argument("--adapter", default="NVIDIA")
    args = parser.parse_args()
    if sys.platform != "win32":
        print("D3D12 runs on Windows alone")
        return 2
    dxc = find_dxc(args.dxc)
    if dxc is None:
        print("no dxc 1.9 found; pass --dxc or set DXC")
        return 2
    results: list[str] = []
    with tempfile.TemporaryDirectory() as tmp:
        workdir = Path(tmp)
        exe = build(workdir)
        if exe is None:
            return 2
        print(f"dxc: {dxc}")
        for i, (label, flags) in enumerate(VARIANTS):
            library = workdir / f"v{i}.dxil"
            out = subprocess.run([str(dxc), "-nologo", "-T", "lib_6_5", *flags, "-Fo", str(library), str(SHADER)],
                                 capture_output=True, text=True)
            if out.returncode != 0:
                print(out.stdout, out.stderr, file=sys.stderr)
                return 2
            verdict, adapter = run(exe, args.adapter, library)
            results.append(verdict)
            print(f"{label:32} {verdict:48} {adapter}")
    if any(not v.startswith(("kept", "lost")) for v in results):
        print("inconclusive: no such adapter, no pipeline, or a run did not finish")
        return 2
    bug, controls = results[:BUG_COUNT], results[BUG_COUNT:]
    if all(v.startswith("lost") for v in bug) and all(v == "kept" for v in controls):
        print("REPRODUCED: the float carried out of the candidate loop reads 0 after the TraceRay")
        return 1
    if all(v == "kept" for v in results):
        print("not reproduced: every variant keeps the nearest t")
        return 0
    print("inconclusive: the failing shader and the controls disagree with the known pattern")
    return 2


if __name__ == "__main__":
    sys.exit(main())
