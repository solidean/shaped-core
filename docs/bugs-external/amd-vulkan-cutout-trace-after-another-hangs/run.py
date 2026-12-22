#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.14"
# dependencies = []
# ///
"""Drive the untaken-branch reproduction.

Standalone: no shaped-core imports, no dev.py.
It builds repro.cc against the Vulkan SDK and replays shaped-viewer's cutout dispatch from modules/ and data/ three ways,
on every vulkan device:
- `block at 0`: the panel's parameter block at offset 0, as a resource manager of its own places it;
- `block at 112`: the same block at 112, as a manager shared with an earlier scene places it, the bytes below it another block's;
- `block at 112, 16 bytes below zeroed`: the same, with only the 16 bytes an untaken branch would read set to zero.
The image must be the same all three ways.

    uv run run.py [--vulkan-sdk <dir>]

Exits 1 when an AMD device draws `block at 112` differently from the other two, 0 when every device draws all three alike,
2 when the run is inconclusive.
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).parent
MAX_DEVICES = 8
BLOCK_SIZE = 292


def find_vulkan(given: str | None) -> Path | None:
    candidates = [given, os.environ.get("VULKAN_SDK")]
    tools = Path.home() / "tools" / "vulkan-sdk"
    if tools.is_dir():
        candidates += [str(p) for p in sorted(tools.iterdir(), reverse=True)]
    for candidate in candidates:
        if candidate and (Path(candidate) / "include" / "vulkan" / "vulkan.h").is_file():
            return Path(candidate)
    return None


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
        print(out.stdout)
        print(out.stderr, file=sys.stderr)
        return None
    return exe


def variant(workdir: Path, name: str, block_offset: int, zero_below: bool) -> Path:
    """A dispatch directory: the modules, the layout and the data, the parameter block moved to `block_offset`."""
    out = workdir / name
    out.mkdir()
    for f in (HERE / "modules").iterdir():
        shutil.copy(f, out / f.name)
    for f in (HERE / "data").iterdir():
        shutil.copy(f, out / f.name)
    shutil.copy(HERE / "layout.txt", out / "layout.txt")
    if block_offset:
        record = bytearray((out / "instances.bin").read_bytes())
        params = bytearray((out / "slot3_params.bin").read_bytes())
        start = struct.unpack_from("<I", record, 4)[0]  # word 1: the block's offset
        params[block_offset:block_offset + BLOCK_SIZE] = params[start:start + BLOCK_SIZE]
        # below it, the tail of another block: four floats of 0.9, as a shared manager leaves them
        params[block_offset - 16:block_offset] = struct.pack("<4f", 0.9, 0.9, 0.9, 0.9)
        if zero_below:
            params[block_offset - 16:block_offset] = bytes(16)
        struct.pack_into("<I", record, 4, block_offset)
        (out / "instances.bin").write_bytes(bytes(record))
        (out / "slot3_params.bin").write_bytes(bytes(params))
    return out


def run(exe: Path, directory: Path, device: int) -> tuple[str | None, float | None]:
    try:
        out = subprocess.run([str(exe), str(directory), "--device-index", str(device)], capture_output=True, text=True, timeout=120)
    except subprocess.TimeoutExpired:
        return "timed out", None
    if out.returncode == 3:
        return None, None
    m = re.search(r"^(.*) \| mean ([0-9.]+)$", out.stdout, re.M)
    if not m:
        return out.stdout.strip() or "failed", None
    return m.group(1), float(m.group(2))


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--vulkan-sdk")
    options = parser.parse_args()
    sdk = find_vulkan(options.vulkan_sdk)
    if sdk is None:
        print("no Vulkan SDK found; pass --vulkan-sdk <dir>")
        return 2
    verdicts: dict[str, bool] = {}
    with tempfile.TemporaryDirectory() as tmp:
        workdir = Path(tmp)
        exe = build(workdir, sdk)
        if exe is None:
            return 2
        variants = [("block at 0", variant(workdir, "at0", 0, False)),
                    ("block at 112", variant(workdir, "at112", 112, False)),
                    ("block at 112, 16 bytes below zeroed", variant(workdir, "at112z", 112, True))]
        for device in range(MAX_DEVICES):
            means = {}
            name = None
            for label, directory in variants:
                name, mean = run(exe, directory, device)
                if name is None:
                    break
                means[label] = mean
            if name is None:
                break
            print(name)
            for label, mean in means.items():
                print(f"    {label:38} mean {mean if mean is not None else 'none'}")
            reference = means["block at 0"]
            if reference is None or means["block at 112, 16 bytes below zeroed"] is None:
                continue
            same = lambda m: m is not None and abs(m - reference) < 1e-4
            if not same(means["block at 112, 16 bytes below zeroed"]):
                continue
            verdicts[name] = same(means["block at 112"])
    amd = {n: ok for n, ok in verdicts.items() if "AMD" in n or "Radeon" in n}
    if not amd:
        print("inconclusive: no AMD device ran all three variants with the controls agreeing")
        return 2
    wrong = [n for n, ok in amd.items() if not ok]
    if wrong:
        print(f"REPRODUCED on {', '.join(wrong)}: the bytes an untaken branch would read change the image")
        return 1
    print("not reproduced: every AMD device draws all three variants alike")
    return 0


if __name__ == "__main__":
    sys.exit(main())
