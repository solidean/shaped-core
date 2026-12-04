#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.14"
# dependencies = []
# ///
"""Drive the maximal-reconvergence atomic-loops reproduction.

Standalone: no shaped-core imports, no dev.py.
It assembles each .spvasm here with the Vulkan SDK's spirv-as, builds repro.cc with clang-cl (clang++ elsewhere) against the
SDK's headers and loader, and creates one compute pipeline of each module in a process of its own, so a crash inside the
driver ends that process alone.
No buffer is made and nothing is dispatched: the crash is in pipeline creation, so the run cannot hang the GPU.

    uv run run.py [--vulkan-sdk <dir>] [--vendor <hex PCI id>] [--name <part of the device name>]

`--vulkan-sdk` defaults to $VULKAN_SDK, then to the newest `~/tools/vulkan-sdk/<version>`.
`--vendor` picks the device, `1002` for AMD, the default; any vendor's device works for comparison.
`--name` picks one of several devices of that vendor by part of its name.

Exits 1 when a module as shaped-graphics compiled it crashes the driver, 0 when every module compiles, 2 when the run is inconclusive.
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
COUNT_OFF = "0:0:2,0:2:1"
TALLY = "0:0:2"

# (row, module, entry point, bindings, whether it is a module as compiled rather than a variant of one)
ROWS = [
    ("count_off as compiled", "count_off.spvasm", "count_off", COUNT_OFF, True),
    ("tally as compiled", "tally.spvasm", "tally", TALLY, True),
    ("count_off, no MaximallyReconvergesKHR", "count_off.spvasm!no-mr", "count_off", COUNT_OFF, False),
    ("tally, no MaximallyReconvergesKHR", "tally.spvasm!no-mr", "tally", TALLY, False),
    ("count_off, the add's leader loop alone", "count_off-add-loop-only.spvasm", "count_off", COUNT_OFF, False),
    ("count_off, the min's compare-exchange loop alone", "count_off-min-loop-only.spvasm", "count_off", COUNT_OFF, False),
]


def find_vulkan(given: str | None) -> Path | None:
    candidates = [given, os.environ.get("VULKAN_SDK")]
    tools = Path.home() / "tools" / "vulkan-sdk"
    if tools.is_dir():
        candidates += [str(p) for p in sorted(tools.iterdir(), reverse=True)]
    for candidate in candidates:
        if candidate and (Path(candidate) / "include" / "vulkan" / "vulkan.h").is_file():
            return Path(candidate)
    return None


def tool(sdk: Path, name: str) -> Path:
    for sub in ("Bin", "bin"):
        for suffix in (".exe", ""):
            if (sdk / sub / (name + suffix)).is_file():
                return sdk / sub / (name + suffix)
    return Path(name)


def assemble(sdk: Path, workdir: Path, spec: str) -> Path | None:
    """Assembles a module here; `name!no-mr` drops its SPV_KHR_maximal_reconvergence extension and execution mode."""
    name, _, variant = spec.partition("!")
    text = (HERE / name).read_text(encoding="utf-8")
    if variant == "no-mr":
        text = "\n".join(line for line in text.splitlines()
                         if "SPV_KHR_maximal_reconvergence" not in line and "MaximallyReconvergesKHR" not in line) + "\n"
    stem = workdir / spec.replace("!", "-").replace(".spvasm", "")
    stem.with_suffix(".spvasm").write_text(text, encoding="utf-8")
    out = subprocess.run([str(tool(sdk, "spirv-as")), "--target-env", "vulkan1.3", str(stem.with_suffix(".spvasm")), "-o",
                          str(stem.with_suffix(".spv"))], capture_output=True, text=True)
    if out.returncode != 0:
        print(out.stdout, out.stderr, file=sys.stderr)
        return None
    return stem.with_suffix(".spv")


def build(workdir: Path, sdk: Path) -> Path | None:
    exe = workdir / ("repro.exe" if sys.platform == "win32" else "repro")
    if sys.platform == "win32":
        if not shutil.which("clang-cl"):
            print("no clang-cl on PATH", file=sys.stderr)
            return None
        cmd = ["clang-cl", "/O2", "/std:c++20", "/EHsc", "/MD", "/nologo", f"/I{sdk / 'include'}", str(HERE / "repro.cc"),
               f"/Fe:{exe}", f"/Fo:{workdir / 'repro.obj'}", "/link", f"/LIBPATH:{sdk / 'Lib'}", "vulkan-1.lib"]
    else:
        cmd = ["clang++", "-O2", "-std=c++20", f"-I{sdk / 'include'}", str(HERE / "repro.cc"), "-o", str(exe),
               f"-L{sdk / 'lib'}", "-lvulkan"]
    out = subprocess.run(cmd, capture_output=True, text=True, cwd=workdir)
    if out.returncode != 0 or not exe.is_file():
        print(out.stdout, out.stderr, file=sys.stderr)
        return None
    return exe


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--vulkan-sdk")
    parser.add_argument("--vendor", default="1002", help="hex PCI vendor of the device, 1002 for AMD")
    parser.add_argument("--name", help="part of the device's name, to pick one of several of a vendor")
    options = parser.parse_args()
    sdk = find_vulkan(options.vulkan_sdk)
    if sdk is None:
        print("no Vulkan SDK found; pass --vulkan-sdk <dir>")
        return 2
    # one stable directory rather than a fresh temporary one, so reruns leave no litter
    workdir = Path(tempfile.gettempdir()) / "amd-vulkan-maximal-reconvergence-repro"
    workdir.mkdir(exist_ok=True)
    exe = build(workdir, sdk)
    if exe is None:
        return 2
    crashed_as_compiled = False
    complete = True
    device = ""
    print(f"{'module':<50}  result")
    print(f"{'-' * 50}  {'-' * 30}")
    for row, spec, entry, bindings, is_compiled in ROWS:
        spv = assemble(sdk, workdir, spec)
        if spv is None:
            print(f"{row:<50}  does not assemble")
            complete = False
            continue
        try:
            out = subprocess.run([str(exe), "--spirv", str(spv), "--entry", entry, "--bindings", bindings, "--descriptor-buffer",
                                  "--vendor", options.vendor, *(["--name", options.name] if options.name else [])],
                                 capture_output=True, text=True, timeout=120)
        except subprocess.TimeoutExpired:
            print(f"{row:<50}  timed out")
            complete = False
            continue
        device = next((line for line in out.stdout.splitlines() if line.startswith("device:")), device)
        if "created" in out.stdout:
            result = "created"
        elif out.returncode == 2:
            result = out.stdout.strip().splitlines()[-1][:60]
            complete = False
        else:
            result = f"CRASHED in vkCreateComputePipelines (exit {out.returncode & 0xFFFFFFFF:#x})"
            crashed_as_compiled = crashed_as_compiled or is_compiled
        print(f"{row:<50}  {result}")
    print(f"\n{device}")
    if crashed_as_compiled:
        print("reproduced")
        return 1
    if complete:
        print("not reproduced")
        return 0
    print("inconclusive")
    return 2


if __name__ == "__main__":
    sys.exit(main())
