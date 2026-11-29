#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.14"
# dependencies = []
# ///
"""Drive the Intel Vulkan reset-while-recording reproduction.

Standalone: no shaped-core imports, no dev.py.
It compiles query.comp with the Vulkan SDK's glslangValidator and repro.cc with clang-cl against the SDK's loader,
then runs each of repro's four modes in a process of its own on the first device of --vendor (Intel's unless named).

    uv run run.py [--sdk <VulkanSDK dir>] [--vendor <hex>]

Exits 1 when `recording` fails and the other three trace every ray, 0 when all four do, 2 when inconclusive.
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
MODES = ("fresh", "kept", "recording", "ended")


def build(sdk: Path, workdir: Path) -> Path | None:
    spv = workdir / "query.spv"
    glslang = sdk / "Bin" / "glslangValidator.exe"
    run = subprocess.run([str(glslang), "-V", "--target-env", "vulkan1.2", "-o", str(spv), str(HERE / "query.comp")],
                         capture_output=True, text=True)
    if run.returncode != 0:
        print(run.stdout, run.stderr, file=sys.stderr)
        return None
    if not shutil.which("clang-cl"):
        print("no clang-cl on PATH", file=sys.stderr)
        return None
    exe = workdir / "repro.exe"
    cmd = ["clang-cl", "/O2", "/EHsc", "/MD", "/nologo", f"/I{sdk / 'Include'}", str(HERE / "repro.cc"), f"/Fe:{exe}",
           f"/Fo:{workdir / 'repro.obj'}", "/link", f"/LIBPATH:{sdk / 'Lib'}", "vulkan-1.lib"]
    run = subprocess.run(cmd, capture_output=True, text=True, cwd=workdir)
    if run.returncode != 0 or not exe.is_file():
        print(run.stdout, run.stderr, file=sys.stderr)
        return None
    return exe


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--sdk", type=Path, default=os.environ.get("VULKAN_SDK"))
    parser.add_argument("--vendor", default="8086")
    args = parser.parse_args()
    if sys.platform != "win32":
        print("the build steps here are Windows'; repro.cc itself is portable")
        return 2
    if args.sdk is None:
        print("no Vulkan SDK: set VULKAN_SDK or pass --sdk")
        return 2

    with tempfile.TemporaryDirectory() as tmp:
        workdir = Path(tmp)
        exe = build(Path(args.sdk), workdir)
        if exe is None:
            return 2
        codes = {}
        for mode in MODES:
            try:
                run = subprocess.run([str(exe), str(workdir / "query.spv"), mode, args.vendor], capture_output=True,
                                     text=True, timeout=120)
            except subprocess.TimeoutExpired:
                codes[mode] = 2
                print(f"{mode:10} timed out")
                continue
            codes[mode] = run.returncode
            print(f"{mode:10} {run.stdout.strip().splitlines()[-1] if run.stdout.strip() else run.stderr.strip()}")
    if codes["recording"] == 1 and all(codes[m] == 0 for m in MODES if m != "recording"):
        print("REPRODUCED: a command buffer reset while recording, after what it referenced was destroyed, "
              "breaks what is recorded into it next")
        return 1
    if all(c == 0 for c in codes.values()):
        print("not reproduced: every mode traces every ray")
        return 0
    print("inconclusive")
    return 2


if __name__ == "__main__":
    sys.exit(main())
