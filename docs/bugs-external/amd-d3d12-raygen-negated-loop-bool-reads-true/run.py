#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.14"
# dependencies = []
# ///
"""Drive the negated-loop-bool reproduction.

Standalone: no shaped-core imports, no dev.py.
It builds repro.cc with clang-cl and runs three pipelines on every hardware adapter whose name holds one of the vendor
names below, and on WARP:
the raygen as `xor reachable, true`, the same with `icmp eq reachable, false`, and the first with a closest hit that traces nothing.
Windows only, since the bug is D3D12's.

    uv run run.py

Exits 1 when an AMD adapter runs the `xor` raygen wrong and both controls right, 0 when it runs all three right,
2 when the run is inconclusive.
"""

from __future__ import annotations

import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).parent
SOURCE = HERE / "repro.cc"
PIPELINES = {
    "xor": ["rg-xor.dxil", "ms.dxil", "ch.dxil"],
    "icmp": ["rg-icmp.dxil", "ms.dxil", "ch.dxil"],
    "xor, a hit without a trace": ["rg-xor.dxil", "ms.dxil", "ch-without-trace.dxil"],
}
ADAPTERS = ["AMD", "Intel", "NVIDIA", "--warp"]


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


def run(exe: Path, libraries: list[str], adapter: str) -> tuple[int, str]:
    args = [adapter] if adapter == "--warp" else ["--adapter", adapter]
    try:
        out = subprocess.run([str(exe), *[str(HERE / l) for l in libraries], *args], capture_output=True, text=True, timeout=60)
    except subprocess.TimeoutExpired:
        return 2, "timed out"
    return out.returncode, out.stdout.strip()


def main() -> int:
    if sys.platform != "win32":
        print("D3D12 runs on Windows alone")
        return 2
    results: dict[tuple[str, str], int] = {}
    with tempfile.TemporaryDirectory() as tmp:
        exe = build(Path(tmp))
        if exe is None:
            return 2
        for pipeline, libraries in PIPELINES.items():
            print(pipeline)
            for adapter in ADAPTERS:
                code, line = run(exe, libraries, adapter)
                if code == 3:
                    continue
                results[(pipeline, adapter)] = code
                print(f"    {adapter.lstrip('-'):7} {({0: 'right', 1: 'WRONG'}).get(code, 'failed'):6} {line}")
    negated = results.get(("xor", "AMD"))
    controls = [results.get((p, "AMD")) for p in PIPELINES if p != "xor"]
    if negated not in (0, 1) or controls != [0, 0] or results.get(("xor", "--warp")) != 0:
        print("inconclusive: no AMD adapter ran, a control failed there, or WARP ran the `xor` raygen wrong")
        return 2
    if negated == 1:
        print("REPRODUCED: the AMD adapter reads `not reachable` as true where `reachable` is true")
        return 1
    print("not reproduced: the AMD adapter runs all three pipelines right")
    return 0


if __name__ == "__main__":
    sys.exit(main())
