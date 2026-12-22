#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.14"
# dependencies = []
# ///
"""Drive the null-acceleration-structure reproduction.

Standalone: nothing of shaped-core's, no dev.py.
It builds repro.cc with clang-cl and runs fourteen compute shaders, seven ray query shapes each compiled by SGL's DXIL writer and by DXC,
on every hardware adapter DXGI lists and on WARP: against a stand-in structure no ray meets first, then against the null one.
Windows only, since the bug is D3D12's.

    uv run run.py
    uv run run.py --adapter "9070" --shaders dxc-layered    # one adapter, chosen shaders

**A run that reproduces hangs the GPU into a TDR.**
So the null runs go from the shape least likely to hang to the most, and an adapter's first hang ends its runs.

Exits 1 when an AMD adapter hangs against the null structure and runs every stand-in right,
0 when every AMD adapter runs every shader right against both, 2 when the run is inconclusive.
"""

from __future__ import annotations

import argparse
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).parent
SOURCE = HERE / "repro.cc"
# least likely to hang first: no candidate loop, the shadow ray's first hit, the bounce's closest hit,
# then the same with degenerate rays, a second trace under a branch, one trace in a loop, and a light's re-traces through layers of glass in a loop
SHADERS = ["sgl-opaque", "dxc-opaque", "sgl-first_hit", "dxc-first_hit", "sgl-closest", "dxc-closest",
           "sgl-odd_rays", "dxc-odd_rays", "sgl-twice", "dxc-twice", "sgl-looped", "dxc-looped", "sgl-layered", "dxc-layered"]
MAX_ADAPTERS = 16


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


def run(exe: Path, shader: str, mode: str, adapter: list[str]) -> tuple[int, str]:
    try:
        out = subprocess.run([str(exe), str(HERE / f"{shader}.dxil"), mode, *adapter], capture_output=True, text=True, timeout=60)
    except subprocess.TimeoutExpired:
        return 1, "HUNG: repro.exe did not return in 60 s"
    return out.returncode, out.stdout.strip()


def main() -> int:
    if sys.platform != "win32":
        print("D3D12 runs on Windows alone")
        return 2
    parser = argparse.ArgumentParser(description="the null-acceleration-structure reproduction")
    parser.add_argument("--adapter", help="run on the one adapter whose name holds this, rather than on every adapter and WARP")
    parser.add_argument("--shaders", help="a comma-separated list of the shaders to run, in this order, rather than all of them")
    args = parser.parse_args()
    shaders = args.shaders.split(",") if args.shaders else SHADERS
    unknown = [s for s in shaders if s not in SHADERS]
    if unknown:
        print(f"no such shader: {', '.join(unknown)}")
        return 2
    selections = [["--adapter", args.adapter]] if args.adapter else [["--adapter-index", str(i)] for i in range(MAX_ADAPTERS)] + [["--warp"]]
    # results[adapter][(shader, mode)] is repro.exe's exit code: 0 right, 1 hung, 2 wrong, 4 setup failed
    results: dict[str, dict[tuple[str, str], int]] = {}
    with tempfile.TemporaryDirectory() as tmp:
        exe = build(Path(tmp))
        if exe is None:
            return 2
        for selection in selections:
            adapter = None
            for mode in ["--stand-in", "--null"]:
                for shader in shaders:
                    code, line = run(exe, shader, mode, selection)
                    if code == 3:
                        break
                    name = line.split(" | ", 1)[1] if " | " in line else " ".join(selection)
                    if adapter is None:
                        # DXGI lists one GPU more than once where a virtual display sits on it
                        if name in results:
                            break
                        adapter = name
                        print(adapter)
                    results.setdefault(adapter, {})[(shader, mode)] = code
                    print(f"    {mode:10} {shader:14} {line.split(' | ', 1)[0]}")
                    if code == 1 and mode == "--null":
                        break
                if adapter is None:
                    break
    amd = {a: r for a, r in results.items() if "AMD" in a or "Radeon" in a}
    if not amd:
        print("inconclusive: no AMD adapter ran")
        return 2
    for adapter, r in amd.items():
        stand_ins_right = all(r.get((s, "--stand-in")) == 0 for s in shaders)
        hung = [s for s in shaders if r.get((s, "--null")) == 1]
        if stand_ins_right and hung:
            print(f"REPRODUCED on {adapter}: {hung[0]} hangs against the null acceleration structure and misses right against the stand-in")
            return 1
    if all(all(c == 0 for c in r.values()) and len(r) == 2 * len(shaders) for r in amd.values()):
        print("not reproduced: every AMD adapter misses right against the null structure and the stand-in")
        return 0
    print("inconclusive: an AMD adapter failed a stand-in, or ran wrong without hanging")
    return 2


if __name__ == "__main__":
    sys.exit(main())
