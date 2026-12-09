#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.14"
# dependencies = []
# ///
"""Drive the vertex-shader ray query reproduction.

Standalone: D3D12 and DXC's own output, nothing of ours, no dev.py.
It builds repro.cc with clang-cl and runs each case on every hardware adapter DXGI lists and on WARP.
Every case compares a stage's answers with a compute shader's, over the same rays and the same structure.
Windows only, since the bug is D3D12's.

    uv run run.py
    uv run run.py --adapter "9070" --hang    # the case that hangs too

**`--hang` hangs the GPU into a TDR**; nothing else here has.

Exits 1 when an AMD adapter's vertex shader answers wrong for 64 rays in one draw and right for them 32 at a time,
0 when every AMD adapter answers right, 2 when the run is inconclusive.
"""

from __future__ import annotations

import argparse
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).parent
MAX_ADAPTERS = 16
TOGETHER = "64 rays, one draw"
APART = "the same, 32 a draw"
# name: the arguments; the rest are repro.exe's defaults, a vertex shader, one instance, 32 triangles and 64 rays
CASES = {
    TOGETHER: [],
    APART: ["--batch", "32"],
    "from a pixel shader": ["--stage", "pixel"],
    "never traced": ["--never"],
}
HANG = {"3 instances, 4096 rays, 32 a draw": ["--instances", "3", "--rays", "4096", "--batch", "32"], "the same, one draw": ["--instances", "3", "--rays", "4096"]}


def build(workdir: Path) -> Path | None:
    exe = workdir / "repro.exe"
    if not shutil.which("clang-cl"):
        print("no clang-cl on PATH", file=sys.stderr)
        return None
    cmd = ["clang-cl", "/O2", "/std:c++20", "/EHsc", "/MD", "/nologo", str(HERE / "repro.cc"), f"/Fe:{exe}", f"/Fo:{workdir / 'repro.obj'}"]
    out = subprocess.run(cmd, capture_output=True, text=True, cwd=workdir)
    if out.returncode != 0 or not exe.is_file():
        print(out.stdout, out.stderr, file=sys.stderr)
        return None
    return exe


def run(exe: Path, arguments: list[str]) -> tuple[int, str, str]:
    try:
        out = subprocess.run([str(exe), str(HERE), *arguments], capture_output=True, text=True, timeout=60)
    except subprocess.TimeoutExpired:
        return 1, "HUNG: repro.exe did not return in 60 s", ""
    result, _, name = out.stdout.strip().partition(" | ")
    return out.returncode, result, name


def main() -> int:
    if sys.platform != "win32":
        print("D3D12 runs on Windows alone")
        return 2
    parser = argparse.ArgumentParser(description="the vertex-shader ray query reproduction")
    parser.add_argument("--adapter", help="run on the one adapter whose name holds this, rather than on every adapter and WARP")
    parser.add_argument("--hang", action="store_true", help="also run the case that hangs the GPU")
    args = parser.parse_args()
    selections = [["--adapter", args.adapter]] if args.adapter else [["--adapter-index", str(i)] for i in range(MAX_ADAPTERS)] + [["--warp"]]
    # results[adapter][case] is repro.exe's exit code: 0 right, 1 hung, 2 wrong, 4 setup failed
    results: dict[str, dict[str, int]] = {}
    with tempfile.TemporaryDirectory() as tmp:
        exe = build(Path(tmp))
        if exe is None:
            return 2
        for selection in selections:
            adapter = None
            for case, arguments in (CASES | HANG if args.hang else CASES).items():
                code, result, name = run(exe, [*arguments, *selection])
                # DXGI lists one GPU more than once where a virtual display sits on it
                if code == 3 or (adapter is None and name in results):
                    break
                if adapter is None:
                    adapter = name
                    results[adapter] = {}
                    print(adapter)
                results[adapter][case] = code
                print(f"    {case:34} {result}")
                if code == 1:
                    break
    amd = {a: r for a, r in results.items() if "AMD" in a or "Radeon" in a}
    reproduced = [a for a, r in amd.items() if r.get(TOGETHER) == 2 and r.get(APART) == 0]
    if reproduced:
        print("REPRODUCED: " + "; ".join(reproduced))
        return 1
    if amd and all(code == 0 for r in amd.values() for code in r.values()):
        print("not reproduced: every AMD adapter answers right")
        return 0
    print("inconclusive: no AMD adapter ran, or one failed in another way")
    return 2


if __name__ == "__main__":
    sys.exit(main())
