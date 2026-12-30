#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.14"
# dependencies = []
# ///
"""Drive the branching-loads-after-a-ray-query reproduction.

Standalone: D3D12, the DXIL committed beside this file, and DXC's validator, nothing of ours, no dev.py.
It builds repro.cc with clang-cl and runs each container on the first AMD adapter DXGI lists, and on WARP at a size WARP finishes.
Windows only, since the bug is D3D12's.

    uv run run.py
    uv run run.py --hang    # the case that hangs too, three times

**`--hang` hangs the GPU into a TDR**, which resets it for every process on the machine; nothing else here has.

Exits 1 when the AMD adapter loses its device on a container that branches, SGL's or DXC's at -Od, at least once in three runs
while every other container completes there, 0 when it completes every one, 2 when the run is inconclusive.
"""

from __future__ import annotations

import argparse
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).parent
DXC_BIN = HERE / ".." / ".." / ".." / "extern" / "dxc" / ".install"
# container: what it is; each hangs where the bug is
HANGS = {
    "branching_sgl": "shader.sgl, SGL's DXIL",
    "branching_dxc_od": "the same source, through DXC at -Od, which keeps the branches",
}
# container: what it is; each compiled from shader.sgl or a variant of it, as the readme says
SAFE = {
    "branching_dxc": "the same source, through DXC",
    "hoisted_dxc": "DXC, the buffer's handle taken once before the branches, as SGL's DXIL does",
    "branchless_sgl": "SGL's DXIL, each color loaded unconditionally and decoded by the format",
    "one_corner_sgl": "SGL's DXIL, one corner's color instead of three",
    "no_trace_sgl": "SGL's DXIL, the same reads with no ray traced before them",
    "workaround_sgl": "SGL's DXIL under ray_query_load_workaround, each load beside its branch",
}
AMD_RUN = ["--lanes", "65536", "--dispatches", "4", "--instances", "256"]
WARP_RUN = ["--lanes", "1024", "--dispatches", "1", "--instances", "64"]


def build(workdir: Path, source: str, exe_name: str, include: Path | None = None) -> Path | None:
    exe = workdir / exe_name
    if not shutil.which("clang-cl"):
        print("no clang-cl on PATH", file=sys.stderr)
        return None
    cmd = ["clang-cl", "/O2", "/std:c++20", "/EHsc", "/MD", "/nologo", str(HERE / source), f"/Fe:{exe}", f"/Fo:{workdir / (exe_name + '.obj')}"]
    if include is not None:
        cmd.insert(1, f"/I{include}")
    out = subprocess.run(cmd, capture_output=True, text=True, cwd=workdir)
    if out.returncode != 0 or not exe.is_file():
        print(out.stdout, out.stderr, file=sys.stderr)
        return None
    return exe


def run(exe: Path, dxil: str, arguments: list[str], timeout: int) -> tuple[int, str]:
    try:
        out = subprocess.run([str(exe), str(HERE / f"{dxil}.dxil"), *arguments], capture_output=True, text=True, timeout=timeout)
    except subprocess.TimeoutExpired:
        return 1, f"HUNG: repro.exe did not return in {timeout} s"
    return out.returncode, out.stdout.strip()


def main() -> int:
    if sys.platform != "win32":
        print("D3D12 runs on Windows alone")
        return 2
    parser = argparse.ArgumentParser(description="the branching-loads-after-a-ray-query reproduction")
    parser.add_argument("--hang", action="store_true", help="also run the containers that hang the GPU, three times each")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        workdir = Path(tmp)
        exe = build(workdir, "repro.cc", "repro.exe")
        if exe is None:
            return 2
        # DXC's validator, which must accept every container, so none is invalid input
        validator = build(workdir, "repro_validate.cc", "validate.exe", DXC_BIN / "include")
        if validator is not None:
            for dll in ("dxil.dll", "dxcompiler.dll"):
                if (DXC_BIN / "bin" / dll).is_file():
                    shutil.copy(DXC_BIN / "bin" / dll, workdir)
            containers = [str(HERE / f"{name}.dxil") for name in [*HANGS, *SAFE]]
            checked = subprocess.run([str(validator), *containers], capture_output=True, text=True, cwd=workdir)
            print(checked.stdout.strip().replace(str(HERE) + "\\", "").replace(str(HERE) + "/", ""))
        else:
            print("no validator built: DXC's include folder or dxil.dll is missing; the containers were checked when committed")

        results: dict[str, list[int]] = {}
        print("AMD:")
        for name, what in SAFE.items():
            code, line = run(exe, name, ["--adapter", "Radeon", *AMD_RUN], 120)
            if code == 3:
                print("    no AMD adapter")
                return 2
            results[name] = [code]
            print(f"    {name:16} {line.split(' | ')[0][:70]}   ({what})")
        if args.hang:
            for name, what in HANGS.items():
                results[name] = []
                for _ in range(3):
                    code, line = run(exe, name, ["--adapter", "Radeon", *AMD_RUN], 120)
                    results[name].append(code)
                    print(f"    {name:16} {line.split(' | ')[0][:70]}   ({what})")
        print("WARP:")
        for name in [*HANGS, *SAFE]:
            code, line = run(exe, name, ["--warp", *WARP_RUN], 900)
            print(f"    {name:16} {line.split(' | ')[0][:70]}")

    if any(code != 0 for name, codes in results.items() if name not in HANGS for code in codes):
        print("inconclusive: a container that should complete did not")
        return 2
    if not any(name in results for name in HANGS):
        print("not run: pass --hang to run the containers that hang")
        return 2
    hung = [name for name in HANGS if any(code == 1 for code in results[name])]
    if hung:
        print(f"REPRODUCED: {', '.join(hung)} lost the device, and every other container completed")
        return 1
    print("not reproduced: every container that branches completed every time")
    return 0


if __name__ == "__main__":
    sys.exit(main())
