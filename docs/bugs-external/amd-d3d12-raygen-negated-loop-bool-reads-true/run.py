#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.14"
# dependencies = []
# ///
"""Drive the negated-loop-bool reproduction.

Standalone: no shaped-core imports, no dev.py.
It builds repro.cc with clang-cl and runs four pipelines on every hardware adapter DXGI lists, and on WARP:
the raygen as `xor reachable, true`; the same with `icmp eq reachable, false`; the first with a closest hit that traces nothing;
and DXC's own compile of shader.hlsl.
Windows only, since the bug is D3D12's.

    uv run run.py

Exits 1 when an AMD adapter runs the `xor` raygen wrong and every control right, 0 when every adapter runs all four right,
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
    "dxc": ["dxc.dxil"],
}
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


def run(exe: Path, libraries: list[str], adapter: list[str]) -> tuple[int, str]:
    try:
        out = subprocess.run([str(exe), *[str(HERE / l) for l in libraries], *adapter], capture_output=True, text=True, timeout=60)
    except subprocess.TimeoutExpired:
        return 2, "timed out"
    return out.returncode, out.stdout.strip()


def adapter_of(line: str) -> str:
    """The adapter and driver a result line names, after its values."""
    return line.split(" | ", 1)[1] if " | " in line else line


def main() -> int:
    if sys.platform != "win32":
        print("D3D12 runs on Windows alone")
        return 2
    # results[adapter][pipeline] is repro.exe's exit code: 0 right, 1 wrong, 2 failed to run
    results: dict[str, dict[str, int]] = {}
    with tempfile.TemporaryDirectory() as tmp:
        exe = build(Path(tmp))
        if exe is None:
            return 2
        selections = [["--adapter-index", str(i)] for i in range(MAX_ADAPTERS)] + [["--warp"]]
        for selection in selections:
            first = None
            for pipeline, libraries in PIPELINES.items():
                code, line = run(exe, libraries, selection)
                if code == 3:
                    break
                adapter = adapter_of(line) if code in (0, 1) else f"{' '.join(selection)} ({line})"
                if first is None:
                    # DXGI lists one GPU more than once where a virtual display sits on it
                    if adapter in results:
                        break
                    first = adapter
                    print(adapter)
                results.setdefault(first, {})[pipeline] = code
                print(f"    {({0: 'right', 1: 'WRONG'}).get(code, 'failed'):6} {pipeline}: {line.split(' | ', 1)[0]}")
    amd = {a: r for a, r in results.items() if "AMD" in a or "Radeon" in a}
    warp = next((r for a, r in results.items() if "Microsoft Basic Render" in a), None)
    if not amd or warp is None or any(c != 0 for c in warp.values()):
        print("inconclusive: no AMD adapter ran, or WARP did not run every pipeline right")
        return 2
    for adapter, r in amd.items():
        if r.get("xor") == 1 and all(r.get(p) == 0 for p in PIPELINES if p != "xor"):
            print(f"REPRODUCED on {adapter}: the raygen reads `not reachable` as true where `reachable` is true")
            return 1
    if all(all(c == 0 for c in r.values()) for r in amd.values()):
        print("not reproduced: every AMD adapter runs all four pipelines right")
        return 0
    print("inconclusive: an AMD adapter failed a control")
    return 2


if __name__ == "__main__":
    sys.exit(main())
