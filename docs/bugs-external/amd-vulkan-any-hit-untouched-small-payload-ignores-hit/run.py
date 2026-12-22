#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.14"
# dependencies = []
# ///
"""Drive the untouched-payload any-hit reproduction.

Standalone: no shaped-core imports, no dev.py.
It assembles the .spvasm files with the Vulkan SDK's spirv-as, builds repro.cc against the SDK's headers and loader,
and runs three pipelines on every vulkan device:
the any-hit that never touches its payload; the same loading and storing it back; and the first where every payload is the small one.

    uv run run.py [--vulkan-sdk <dir>]

`--vulkan-sdk` defaults to $VULKAN_SDK, then to the newest `~/tools/vulkan-sdk/<version>`.

Exits 1 when an AMD device runs the untouched any-hit wrong and both controls right, 0 when every AMD device runs all three right,
2 when the run is inconclusive.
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
MODULES = ["rg", "sky", "open_sky", "ah", "ah-touched"]
PIPELINES = {
    "untouched payload": ["raygen=rg.spv", "miss=sky.spv", "miss=open_sky.spv", "hit=-,-", "hit=-,ah.spv"],
    "touched payload": ["raygen=rg.spv", "miss=sky.spv", "miss=open_sky.spv", "hit=-,-", "hit=-,ah-touched.spv"],
    "untouched, small payloads only": ["raygen=rg.spv", "miss=open_sky.spv", "miss=open_sky.spv", "hit=-,-", "hit=-,ah.spv"],
}
MAX_DEVICES = 8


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


def build(workdir: Path, sdk: Path) -> Path | None:
    for m in MODULES:
        out = subprocess.run([str(tool(sdk, "spirv-as")), "--target-env", "vulkan1.3", str(HERE / f"{m}.spvasm"), "-o", str(workdir / f"{m}.spv")],
                             capture_output=True, text=True)
        if out.returncode != 0:
            print(out.stdout, out.stderr)
            return None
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
        print(out.stdout)
        print(out.stderr, file=sys.stderr)
        return None
    return exe


def run(exe: Path, workdir: Path, arguments: list[str], device: int) -> tuple[int, str]:
    try:
        out = subprocess.run([str(exe), *arguments, "--device-index", str(device), "--expect", "1"], capture_output=True,
                             text=True, timeout=60, cwd=workdir)
    except subprocess.TimeoutExpired:
        return 2, "timed out"
    return out.returncode, out.stdout.strip()


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--vulkan-sdk")
    options = parser.parse_args()
    sdk = find_vulkan(options.vulkan_sdk)
    if sdk is None:
        print("no Vulkan SDK found; pass --vulkan-sdk <dir>")
        return 2
    # results[device][pipeline] is repro's exit code: 0 right, 1 wrong, 2 failed to run
    results: dict[str, dict[str, int]] = {}
    with tempfile.TemporaryDirectory() as tmp:
        workdir = Path(tmp)
        exe = build(workdir, sdk)
        if exe is None:
            return 2
        for device in range(MAX_DEVICES):
            name = None
            for pipeline, arguments in PIPELINES.items():
                code, line = run(exe, workdir, arguments, device)
                if code == 3:
                    break
                if name is None:
                    name = line.split(" | ", 1)[1] if " | " in line else f"device {device} ({line})"
                    print(name)
                results.setdefault(name, {})[pipeline] = code
                print(f"    {({0: 'right', 1: 'WRONG'}).get(code, 'failed'):6} {pipeline}: {line.split(' | ', 1)[0]}")
            if name is None:
                break
    amd = {d: r for d, r in results.items() if "AMD" in d or "Radeon" in d}
    if not amd:
        print("inconclusive: no AMD device ran")
        return 2
    for device, r in amd.items():
        if r.get("untouched payload") == 1 and all(r.get(p) == 0 for p in PIPELINES if p != "untouched payload"):
            print(f"REPRODUCED on {device}: a hit the any-hit accepts is ignored, so the occlusion ray's miss runs")
            return 1
    if all(all(c == 0 for c in r.values()) for r in amd.values()):
        print("not reproduced: every AMD device runs all three pipelines right")
        return 0
    print("inconclusive: an AMD device failed a control")
    return 2


if __name__ == "__main__":
    sys.exit(main())
