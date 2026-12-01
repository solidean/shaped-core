#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.14"
# dependencies = []
# ///
"""Drive the vkCreateInstance-against-a-pending-wait reproduction.

Standalone: no shaped-core imports, no dev.py.
It builds repro.cc with clang-cl against the Vulkan SDK, runs the three controls, then the case that hangs.
Windows only, since the driver is AMD's Windows one.

    uv run run.py [--device N] [--vulkan-sdk <dir>] [--cross]

`--device` is the physical device in the loader's order; by default the first AMD one reporting Vulkan 1.4 or newer.
`--vulkan-sdk` defaults to $VULKAN_SDK, then to the newest `~/tools/vulkan-sdk/<version>`.
`--cross` runs cross-api/repro.cc's matrix instead: a wait in one API, a creation in the other, on the same adapter.

**A hang leaves a process the OS cannot terminate until the next reboot**, holding its executable open.
So every run is a fresh copy of the executable, and this script never waits on a child past its deadline.

Exits 1 when the case hangs and every control finishes, 0 when the case finishes, 2 when the run is inconclusive.
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).parent

# Each run: its label, its arguments, and whether it is the case rather than a control.
RUNS = [
    ("control: the wait alone, nobody creates an instance", ["--no-create"], False),
    ("control: a wait with no work behind it", ["--no-work"], False),
    ("control: the signal submitted before the instance is created", ["--signal-first"], False),
    ("the case: a wait with work behind it, and a second instance", [], True),
]

# The cross-API matrix: the D3D12 wait against a Vulkan instance is the case, and every other run must finish.
CROSS_RUNS = [
    ("control: a vulkan wait alone", ["--wait", "vk", "--create", "none"], False),
    ("control: a d3d12 wait alone", ["--wait", "dx", "--create", "none"], False),
    ("control: a d3d12 wait with no work behind it, a vulkan instance", ["--wait", "dx", "--create", "vk-instance", "--no-work"], False),
    ("a vulkan wait with work, a d3d12 device", ["--wait", "vk", "--create", "dx-device"], False),
    ("a d3d12 wait with work, a vulkan device", ["--wait", "dx", "--create", "vk-device"], False),
    ("the case: a d3d12 wait with work, a vulkan instance", ["--wait", "dx", "--create", "vk-instance"], True),
]


def find_vulkan(given: str | None) -> Path | None:
    candidates = [given, os.environ.get("VULKAN_SDK")]
    tools = Path.home() / "tools" / "vulkan-sdk"
    if tools.is_dir():
        candidates += [str(p) for p in sorted(tools.iterdir(), reverse=True)]
    for candidate in candidates:
        if candidate and (Path(candidate) / "Include" / "vulkan" / "vulkan.h").is_file():
            return Path(candidate)
    return None


def build(workdir: Path, sdk: Path, source: Path, name: str) -> Path | None:
    exe = workdir / f"{name}.exe"
    if not shutil.which("clang-cl"):
        print("no clang-cl on PATH", file=sys.stderr)
        return None
    cmd = ["clang-cl", "/O2", "/std:c++20", "/EHsc", "/MD", "/nologo", f"/I{sdk / 'Include'}", str(source),
           f"/Fe:{exe}", f"/Fo:{workdir / (name + '.obj')}", "/link", str(sdk / "Lib" / "vulkan-1.lib")]
    out = subprocess.run(cmd, capture_output=True, text=True, cwd=workdir)
    if out.returncode != 0 or not exe.is_file():
        print(out.stdout)
        print(out.stderr, file=sys.stderr)
        return None
    return exe


def pick_device(exe: Path) -> int | None:
    """The first AMD device reporting Vulkan 1.4 or newer, as AMD's current driver does."""
    listing = subprocess.run([str(exe), "--list"], capture_output=True, text=True, timeout=60).stdout
    print(listing.rstrip())
    for line in listing.splitlines():
        m = re.match(r"(\d+) vendor=1002 api=1\.(\d+)", line)
        if m and int(m.group(2)) >= 4:
            return int(m.group(1))
    return None


def run(exe: Path, args: list[str], deadline_s: float) -> str:
    """One fresh copy, polled until it exits or the deadline passes; a process stuck in the kernel is left behind."""
    copy = exe.with_name(f"repro-{time.time_ns()}.exe")
    shutil.copyfile(exe, copy)
    log = copy.with_suffix(".log")
    with log.open("w") as out:
        child = subprocess.Popen([str(copy), *args], stdout=out, stderr=subprocess.STDOUT)
    until = time.monotonic() + deadline_s
    while child.poll() is None and time.monotonic() < until:
        time.sleep(0.2)
    text = log.read_text(errors="replace")
    print("    " + text.strip().replace("\n", "\n    "))
    if child.poll() is None:
        print(f"    (process {child.pid} did not exit; it is stuck in the kernel until a reboot)")
    if "HUNG" in text:
        return "hung"
    return "ok" if child.returncode == 0 else "failed"


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--device", type=int)
    parser.add_argument("--vulkan-sdk")
    parser.add_argument("--cross", action="store_true")
    options = parser.parse_args()
    if sys.platform != "win32":
        print("the affected driver is AMD's Windows one")
        return 2
    sdk = find_vulkan(options.vulkan_sdk)
    if sdk is None:
        print("no Vulkan SDK found; pass --vulkan-sdk <dir>")
        return 2
    # one stable directory rather than a fresh temporary one, so reruns leave no litter
    workdir = Path(tempfile.gettempdir()) / "amd-vulkan-instance-create-repro"
    workdir.mkdir(exist_ok=True)
    listing = build(workdir, sdk, HERE / "repro.cc", "repro")
    exe = build(workdir, sdk, HERE / "cross-api" / "repro.cc", "cross") if options.cross else listing
    if listing is None or exe is None:
        return 2
    device = options.device if options.device is not None else pick_device(listing)
    if device is None:
        print("no AMD device reporting Vulkan 1.4; pass --device N")
        return 2

    results = {}
    for label, args, is_case in CROSS_RUNS if options.cross else RUNS:
        print(f"{label}:")
        results[label] = (run(exe, ["--device", str(device), *args], deadline_s=25), is_case)
        if not is_case and results[label][0] != "ok":
            print("inconclusive: a control did not finish, so the case would not say anything")
            return 2

    case = next(result for result, is_case in results.values() if is_case)
    if case == "hung":
        print("REPRODUCED: vkCreateInstance deadlocks against a pending wait-before-signal with work behind it"
              + (", a D3D12 queue's included" if options.cross else ""))
        return 1
    if case == "ok":
        print("not reproduced: the second instance was created beside the pending wait")
        return 0
    print("inconclusive: the case failed rather than hung")
    return 2


if __name__ == "__main__":
    sys.exit(main())
