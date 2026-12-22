#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.14"
# dependencies = []
# ///
"""Drive the reproduction of a whole-array write of struct { float3; float } that a run-time index misreads.

Standalone: no shaped-core imports, no dev.py.
It assembles the three shaders with the Vulkan SDK's spirv-as, checks them with spirv-val, builds repro.cc with clang-cl
(clang++ elsewhere) against the SDK's headers and loader library, and reads table[0].b and table[1].b through each.

    uv run run.py [--vulkan-sdk <dir>] [--vendor <hex PCI id>]

`--vulkan-sdk` defaults to $VULKAN_SDK, then to the newest `~/tools/vulkan-sdk/<version>`.
`--vendor` picks the device, `10de` for NVIDIA; the first discrete GPU otherwise.

Exits 1 when table.spvasm reads wrong while both controls read right, 0 when all three read right, 2 when inconclusive.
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
# (shader, what it shows); each must read table[0].b = 9 and table[1].b = 19
ARMS = [
    ("table", "the table written whole by its initializer"),
    ("rows", "control: the same table written a row at a time"),
    ("float4", "control: struct { float4; float }, written whole"),
]
RIGHT = ["9", "19"]


def find_vulkan(given: str | None) -> Path | None:
    candidates = [given, os.environ.get("VULKAN_SDK")]
    tools = Path.home() / "tools" / "vulkan-sdk"
    if tools.is_dir():
        candidates += [str(p) for p in sorted(tools.iterdir(), reverse=True)]
    for candidate in candidates:
        if not candidate:
            continue
        for include in ("Include", "include"):
            if (Path(candidate) / include / "vulkan" / "vulkan.h").is_file():
                return Path(candidate)
    return None


def tool(sdk: Path, name: str) -> Path:
    for sub in ("Bin", "bin"):
        for suffix in (".exe", ""):
            if (sdk / sub / (name + suffix)).is_file():
                return sdk / sub / (name + suffix)
    return Path(name)


def assemble(workdir: Path, sdk: Path, name: str) -> Path | None:
    spv = workdir / f"{name}.spv"
    for cmd in ([str(tool(sdk, "spirv-as")), "--target-env", "vulkan1.3", str(HERE / f"{name}.spvasm"), "-o", str(spv)],
                [str(tool(sdk, "spirv-val")), "--target-env", "vulkan1.3", str(spv)]):
        out = subprocess.run(cmd, capture_output=True, text=True)
        if out.returncode != 0:
            print(out.stdout, out.stderr, file=sys.stderr)
            return None
    return spv


def build(workdir: Path, sdk: Path) -> Path | None:
    exe = workdir / ("repro.exe" if sys.platform == "win32" else "repro")
    include = sdk / ("Include" if (sdk / "Include").is_dir() else "include")
    if sys.platform == "win32":
        if not shutil.which("clang-cl"):
            print("no clang-cl on PATH", file=sys.stderr)
            return None
        cmd = ["clang-cl", "/O2", "/std:c++20", "/EHsc", "/MD", "/nologo", f"/I{include}", str(HERE / "repro.cc"),
               f"/Fe:{exe}", f"/Fo:{workdir / 'repro.obj'}", "/link", f"/LIBPATH:{sdk / 'Lib'}", "vulkan-1.lib"]
    else:
        cmd = ["clang++", "-O2", "-std=c++20", f"-I{include}", str(HERE / "repro.cc"), "-o", str(exe), f"-L{sdk / 'lib'}",
               "-lvulkan"]
    out = subprocess.run(cmd, capture_output=True, text=True, cwd=workdir)
    if out.returncode != 0 or not exe.is_file():
        print(out.stdout, out.stderr, file=sys.stderr)
        return None
    return exe


def read(exe: Path, spv: Path, index: int, vendor: str | None) -> tuple[str | None, str]:
    args = [str(exe), "--spirv", str(spv), "--params", str(index), "--words", "1"]
    args += ["--vendor", vendor] if vendor else []
    out = subprocess.run(args, capture_output=True, text=True, timeout=60)
    lines = out.stdout.strip().splitlines()
    device = lines[0] if lines else ""
    if out.returncode != 0 or not lines or not lines[-1].startswith("results="):
        print(out.stdout, out.stderr, file=sys.stderr)
        return None, device
    return lines[-1].removeprefix("results="), device


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--vulkan-sdk")
    parser.add_argument("--vendor", help="hex PCI vendor of the device, 10de for NVIDIA")
    options = parser.parse_args()
    sdk = find_vulkan(options.vulkan_sdk)
    if sdk is None:
        print("no Vulkan SDK found; pass --vulkan-sdk <dir>")
        return 2
    # one stable directory rather than a fresh temporary one, so reruns leave no litter
    workdir = Path(tempfile.gettempdir()) / "nvidia-vulkan-vec3-struct-array-composite-repro"
    workdir.mkdir(exist_ok=True)
    exe = build(workdir, sdk)
    if exe is None:
        return 2

    right = {}
    for name, label in ARMS:
        spv = assemble(workdir, sdk, name)
        if spv is None:
            return 2
        got = []
        for index in (0, 1):
            value, device = read(exe, spv, index, options.vendor)
            if value is None:
                print(f"{name}: the run failed")
                return 2
            got.append(value)
        if name == ARMS[0][0]:
            print(device)
        right[name] = got == RIGHT
        print(f"{name:7} table[0].b = {got[0]:>4}, table[1].b = {got[1]:>4}   {'right' if right[name] else 'WRONG'}   {label}")

    if not right["table"] and right["rows"] and right["float4"]:
        print("REPRODUCED: a whole-array write of struct { float3; float } is misread at a run-time index, "
              "while row stores and a float4 member read right")
        return 1
    if all(right.values()):
        print("not reproduced: every shader reads 9 and 19")
        return 0
    print("inconclusive: a control reads wrong too")
    return 2


if __name__ == "__main__":
    sys.exit(main())
