#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.14"
# dependencies = []
# ///
"""Drive the procedural-BLAS-update reproduction.

Standalone: nothing of shaped-core's, no dev.py.
It builds repro.cc with clang-cl twice, on the system D3D12 runtime and on the Agility runtime,
and runs every mode on WARP, the system's and the NuGet package's, and on the first hardware adapter as the control.
Windows only, since the bug is WARP's.

    uv run run.py [--warp-dll <d3d10warp.dll>] [--agility-bin <folder holding D3D12Core.dll>] [--agility-version 621]

The two paths default to shaped-core's fetched copies, extern/warp/.install/bin and extern/agility/.install/bin, where they exist.

Exits 1 when an in-place update on the NuGet WARP traces wrong while it traces the built and rebuilt controls right,
0 when every run is right, 2 when the run is inconclusive.
"""

from __future__ import annotations

import argparse
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).parent
REPO = HERE.parents[2]
SOURCE = HERE / "repro.cc"
SHADER = HERE / "candidates.dxil"
MODES = [["built"], ["update-same"], ["rebuild"], ["update"], ["update", "--separate"]]
BOXES = [1, 2, 3, 4]


def build(out_dir: Path, defines: list[str]) -> Path | None:
    """Compile repro.cc with clang-cl, which finds the Windows SDK and the MSVC libraries on its own."""
    out_dir.mkdir(parents=True, exist_ok=True)
    exe = out_dir / "repro.exe"
    if not shutil.which("clang-cl"):
        print("no clang-cl on PATH", file=sys.stderr)
        return None
    cmd = ["clang-cl", "/O2", "/std:c++20", "/EHsc", "/MD", "/nologo", *defines, str(SOURCE), f"/Fe:{exe}", f"/Fo:{out_dir / 'repro.obj'}"]
    out = subprocess.run(cmd, capture_output=True, text=True, cwd=out_dir)
    if out.returncode != 0 or not exe.is_file():
        print(out.stdout)
        print(out.stderr, file=sys.stderr)
        return None
    return exe


def run(exe: Path, args: list[str]) -> tuple[int, str]:
    try:
        out = subprocess.run([str(exe), str(SHADER), *args], capture_output=True, text=True, timeout=120)
    except subprocess.TimeoutExpired:
        return 4, "HUNG: repro.exe did not return in 120 s"
    return out.returncode, out.stdout.strip()


def main() -> int:
    if sys.platform != "win32":
        print("D3D12 runs on Windows alone")
        return 2
    parser = argparse.ArgumentParser(description="the procedural-BLAS-update reproduction")
    parser.add_argument("--warp-dll", type=Path, default=REPO / "extern/warp/.install/bin/d3d10warp.dll")
    parser.add_argument("--agility-bin", type=Path, default=REPO / "extern/agility/.install/bin")
    parser.add_argument("--agility-version", default="621")
    args = parser.parse_args()

    runtimes = [("system runtime", [], None)]
    if (args.agility_bin / "D3D12Core.dll").is_file():
        runtimes.append((f"Agility {args.agility_version}", [f"/DREPRO_AGILITY={args.agility_version}"], args.agility_bin))
    else:
        print(f"no Agility runtime at {args.agility_bin}: the system runtime alone")
    if not args.warp_dll.is_file():
        print(f"no NuGet WARP at {args.warp_dll}: inconclusive")
        return 2

    # results[(runtime, device)][(boxes, mode)] is repro.exe's exit code: 0 right, 2 wrong, 3 no adapter, 4 setup failed
    results: dict[tuple[str, str], dict[tuple[int, str], int]] = {}
    with tempfile.TemporaryDirectory() as tmp:
        for runtime, defines, agility in runtimes:
            for device, warp_dll, select in [("system WARP", None, ["--warp"]), ("NuGet WARP", args.warp_dll, ["--warp"]),
                                             ("hardware", None, ["--adapter-index", "0"])]:
                folder = Path(tmp) / f"{runtime}-{device}".replace(" ", "-")
                exe = build(folder, defines)
                if exe is None:
                    return 2
                if agility is not None:
                    shutil.copytree(agility, folder / "D3D12")
                if warp_dll is not None:
                    shutil.copy2(warp_dll, folder / "d3d10warp.dll")
                key = (runtime, device)
                results[key] = {}
                label = None
                for boxes in BOXES:
                    for mode in MODES:
                        code, line = run(exe, ["--boxes", str(boxes), "--mode", *mode, *select])
                        if code == 3:
                            break
                        if label is None:
                            label = line.split(" | ", 1)[1] if " | " in line else device
                            print(f"{runtime}, {label}")
                        results[key][(boxes, " ".join(mode))] = code
                        print(f"    {boxes} boxes  {' '.join(mode):19} {line.split(' | ', 1)[0]}")
                    else:
                        continue
                    break

    nuget = [r for (runtime, device), r in results.items() if device == "NuGet WARP"]
    controls_right = all(r.get((b, m)) == 0 for r in nuget for b in BOXES for m in ["built", "rebuild"])
    updates = ["update-same", "update", "update --separate"]
    updates_wrong = any(r.get((b, m)) == 2 for r in nuget for b in BOXES for m in updates)
    if controls_right and updates_wrong:
        print("REPRODUCED: the NuGet WARP's in-place update of a procedural BLAS traces wrong, and the built and rebuilt controls right")
        return 1
    if all(c == 0 for r in results.values() for c in r.values()) and all(r for r in nuget):
        print("not reproduced: every run is right")
        return 0
    print("inconclusive: a control failed, or a run failed to set up")
    return 2


if __name__ == "__main__":
    sys.exit(main())
