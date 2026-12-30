#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.10"
# dependencies = []
# ///
"""Drive the additive-blend reproduction.

Standalone: no shaped-core imports, no dev.py.
It builds repro.cc with clang-cl and compiles shader.hlsl with the newest Windows SDK's dxc, at -Gis.
Each configuration draws the same quads sixteen times in one command list and compares the images,
on the high-performance adapter (or the one named by --adapter) and on WARP.
Windows only, since the bug is D3D12's.

    uv run run.py [--adapter NAME]

Exits 1 when the hardware adapter's additive blend into a half target gives different images from the same draw
while WARP's does not, 0 when every image of it is the same, 2 when the run is inconclusive.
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

# (name, vertex shader, repro flags): the first is the bug, the rest isolate it
CONFIGURATIONS = [
    ("add, half target", "vs", []),
    ("add, float target", "vs", ["--f32"]),
    ("add, a draw call per quad", "vs", ["--split"]),
    ("add, 8 quads", "vs", ["--quads", "8"]),
    ("add, 7 quads", "vs", ["--quads", "7"]),
    ("add, whole numbers", "vs-exact", []),
    ("max", "vs", ["--max"]),
    ("no blend", "vs", ["--overwrite"]),
]


def find_dxc() -> Path | None:
    """The newest Windows SDK's dxc, which signs DXIL through the dxil.dll beside it."""
    kits = Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")) / "Windows Kits" / "10" / "bin"
    candidates = sorted(kits.glob("10.*/x64/dxc.exe"), key=lambda p: tuple(int(x) for x in p.parent.parent.name.split(".")))
    return candidates[-1] if candidates else None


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


def compile_shader(dxc: Path, profile: str, entry: str, defines: list[str], out_path: Path) -> bool:
    cmd = [str(dxc), "-nologo", "-T", profile, "-E", entry, "-O3", "-WX", "-Gis", *defines, "-Fo", str(out_path), str(SHADER)]
    out = subprocess.run(cmd, capture_output=True, text=True)
    if out.returncode != 0:
        print(out.stdout)
        print(out.stderr, file=sys.stderr)
        return False
    return True


def run(exe: Path, vs: Path, ps: Path, flags: list[str]) -> tuple[int, str]:
    try:
        out = subprocess.run([str(exe), str(vs), str(ps), *flags], capture_output=True, text=True, timeout=120)
    except subprocess.TimeoutExpired:
        return 2, "timed out"
    return out.returncode, out.stdout.strip()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--adapter", help="the hardware adapter to run on, by a part of its name (the high-performance one)")
    args = parser.parse_args()
    if sys.platform != "win32":
        print("D3D12 runs on Windows alone")
        return 2
    dxc = find_dxc()
    if dxc is None:
        print("no Windows SDK dxc found")
        return 2
    hardware = ["--adapter", args.adapter] if args.adapter else []
    with tempfile.TemporaryDirectory() as tmp:
        workdir = Path(tmp)
        exe = build(workdir)
        if exe is None:
            return 2
        shaders = {
            "vs": (workdir / "vs.cso", "vs_6_0", "vs", []),
            "vs-exact": (workdir / "vs-exact.cso", "vs_6_0", "vs", ["-D", "EXACT_VALUES"]),
            "ps": (workdir / "ps.cso", "ps_6_0", "ps", []),
        }
        for path, profile, entry, defines in shaders.values():
            if not compile_shader(dxc, profile, entry, defines, path):
                return 2
        ps = shaders["ps"][0]
        results = {}
        for name, vs, flags in CONFIGURATIONS:
            for adapter, adapter_flags in (("hardware", hardware), ("WARP", ["--warp"])):
                code, line = run(exe, shaders[vs][0], ps, [*adapter_flags, *flags])
                results[(name, adapter)] = code
                verdict = {0: "same", 1: "DIFFER"}.get(code, "failed")
                print(f"{name:27} {adapter:9} {verdict:7} {line}")
    bug_hardware = results[(CONFIGURATIONS[0][0], "hardware")]
    bug_warp = results[(CONFIGURATIONS[0][0], "WARP")]
    if 2 in (bug_hardware, bug_warp):
        print("inconclusive: the additive blend's run did not complete")
        return 2
    if bug_hardware == 1 and bug_warp == 0:
        print("REPRODUCED: the same additive blend gives different images on the hardware adapter, the same on WARP")
        return 1
    print("not reproduced: every image of the additive blend is the same")
    return 0


if __name__ == "__main__":
    sys.exit(main())
