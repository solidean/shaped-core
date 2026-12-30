#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.14"
# dependencies = []
# ///
"""Drive the cross-API harness: D3D12 on the Agility SDK beside a Vulkan device, on one AMD adapter.

Standalone: no shaped-core imports, no dev.py.
It builds repro.cc against the Windows SDK and the Vulkan SDK and runs it, by default for 60 s on the Agility SDK.
The harness does not reproduce the defect yet; this script is what says so, and what says it once it does.

    uv run run.py --agility <dir holding D3D12Core.dll> [--vulkan-sdk <dir>] [--adapter <substring>] [--seconds 60]

Exits 1 when the harness reports a D3D12 device removal, wrong values or an overlap, 0 when it runs clean, 2 when the
run is inconclusive.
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


def find_vulkan(given: str | None) -> Path | None:
    candidates = [given, os.environ.get("VULKAN_SDK")]
    tools = Path.home() / "tools" / "vulkan-sdk"
    if tools.is_dir():
        candidates += [str(p) for p in sorted(tools.iterdir(), reverse=True)]
    for candidate in candidates:
        if candidate and (Path(candidate) / "include" / "vulkan" / "vulkan.h").is_file():
            return Path(candidate)
    return None


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--agility", help="the directory holding the Agility SDK's D3D12Core.dll")
    parser.add_argument("--agility-version", default="620")
    parser.add_argument("--vulkan-sdk")
    parser.add_argument("--adapter", default="Radeon(TM) Graphics")
    parser.add_argument("--seconds", default="60")
    options, extra = parser.parse_known_args()

    if sys.platform != "win32":
        print("D3D12 only runs on Windows")
        return 2
    sdk = find_vulkan(options.vulkan_sdk)
    if sdk is None:
        print("no Vulkan SDK found; pass --vulkan-sdk <dir>")
        return 2
    if not shutil.which("clang-cl"):
        print("no clang-cl on PATH")
        return 2

    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        exe = work / "repro.exe"
        build = subprocess.run(["clang-cl", "/O2", "/std:c++20", "/EHsc", "/MD", "/nologo", f"/I{sdk / 'include'}",
                                str(HERE / "repro.cc"), f"/Fe:{exe}", f"/Fo:{work / 'repro.obj'}", "/link",
                                f"/LIBPATH:{sdk / 'Lib'}", "vulkan-1.lib"], capture_output=True, text=True, cwd=work)
        if build.returncode != 0 or not exe.is_file():
            print(build.stdout, build.stderr)
            return 2
        for name in ("cs.dxil", "vs.dxil", "ps.dxil", "rq.dxil", "add.spv", "draw-vert.spv", "draw-frag.spv", "rq-comp.spv"):
            shutil.copy(HERE / name, work / name)

        command = [str(exe), "--adapter", options.adapter, "--seconds", options.seconds] + extra
        if options.agility:
            directory = str(Path(options.agility).resolve()) + "\\"
            command += ["--agility", directory, "--agility-version", options.agility_version]
        else:
            print("no --agility given: the run uses the system runtime, where shaped-graphics never faulted")
        try:
            out = subprocess.run(command, capture_output=True, text=True, cwd=work, timeout=int(options.seconds) + 120)
        except subprocess.TimeoutExpired:
            print("the harness did not finish: inconclusive")
            return 2
        print(out.stdout.strip())
        if out.returncode == 1:
            print("REPRODUCED")
            return 1
        if out.returncode == 0:
            print("not reproduced: the harness ran clean")
            return 0
        print(out.stderr.strip())
        return 2


if __name__ == "__main__":
    sys.exit(main())
