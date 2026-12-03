#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.14"
# dependencies = []
# ///
"""Drive the reproduction of NGX failing to initialize in a process whose global D3D12 runtime never started.

Standalone: no shaped-core imports, no dev.py.
It builds repro.cc twice with clang-cl, against the Agility SDK's headers and NVIDIA's DLSS SDK:
once plain, and once exporting D3D12SDKVersion and D3D12SDKPath, with D3D12Core.dll copied into .\\D3D12\\ beside it.
Each arm is a fresh process that makes one device on the first NVIDIA adapter and initializes NGX on it.
Windows only, with an NVIDIA GPU.

    uv run run.py [--agility <install>] [--dlss <install>]

`--agility` is a directory holding the Agility SDK's `include/` and `bin/`;
it defaults to $AGILITY_SDK_DIR, then to the `extern/agility/.install` of the repository this entry lives in.
`--dlss` is a directory holding the DLSS SDK's `include/` and `lib/`;
it defaults to $DLSS_SDK_DIR, then to the repository's `extern/dlss/.install`.

Exits 1 when NGX fails on the Agility device factory's device alone and initializes once D3D12CreateDevice was asked first,
0 when it initializes on the factory's device anyway, 2 when the run is inconclusive.
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).parent
SOURCE = HERE / "repro.cc"

# (label, executable, arguments); AGILITY is replaced by the install's bin directory
ARMS = [
    ("system runtime, D3D12CreateDevice", "repro.exe", ["system"]),
    ("system runtime, global device factory", "repro.exe", ["global-factory"]),
    ("Agility runtime, device factory", "repro.exe", ["factory", "AGILITY"]),
    ("Agility runtime, device factory, after D3D12CreateDevice asked with no device to return", "repro.exe",
     ["check", "AGILITY"]),
    ("Agility runtime, device factory, after a WARP device of D3D12CreateDevice, released", "repro.exe",
     ["warp", "AGILITY"]),
    ("Agility runtime, device factory, after LoadLibrary of the system D3D12Core.dll", "repro.exe", ["load", "AGILITY"]),
    ("Agility runtime, exported D3D12SDKVersion, D3D12CreateDevice", "repro-exported.exe", ["exported"]),
    ("Agility runtime, exported D3D12SDKVersion, device factory on the same D3D12Core", "repro-exported.exe",
     ["factory", ".\\D3D12\\"]),
]


def find_sdk(given: str | None, variable: str, relative: str, marker: str) -> Path | None:
    for candidate in (given, os.environ.get(variable), str(HERE.parents[2] / relative)):
        if candidate and (Path(candidate) / marker).is_file():
            return Path(candidate)
    return None


def build(workdir: Path, agility: Path, dlss: Path) -> bool:
    """Compile both executables with clang-cl, which finds the Windows SDK and the MSVC libraries on its own."""
    if not shutil.which("clang-cl"):
        print("no clang-cl on PATH", file=sys.stderr)
        return False
    ngx_lib = dlss / "lib" / "Windows_x86_64" / "x64" / "nvsdk_ngx_d.lib"
    for name, defines in (("repro", []), ("repro-exported", ["/DREPRO_EXPORT_AGILITY"])):
        cmd = ["clang-cl", "/O2", "/std:c++20", "/EHsc", "/MD", "/nologo", *defines, f"/I{agility / 'include'}",
               f"/I{dlss / 'include'}", str(SOURCE), f"/Fe{workdir / (name + '.exe')}", f"/Fo{workdir / (name + '.obj')}",
               "/link", str(ngx_lib)]
        out = subprocess.run(cmd, capture_output=True, text=True, cwd=workdir)
        if out.returncode != 0:
            print(out.stdout)
            print(out.stderr, file=sys.stderr)
            return False
    # the exported arm's runtime, where its D3D12SDKPath points
    (workdir / "D3D12").mkdir(exist_ok=True)
    for dll in (agility / "bin").glob("*.dll"):
        shutil.copy2(dll, workdir / "D3D12" / dll.name)
    return True


def run(workdir: Path, exe: str, args: list[str]) -> str | None:
    """One fresh process; NGX's result as printed, or None where the process made no device."""
    out = subprocess.run([str(workdir / exe), *args], capture_output=True, text=True, timeout=120, cwd=workdir)
    for line in out.stdout.splitlines():
        # NGX looks for its core beside the executable before the driver store, which fails on every arm alike
        if ("error" in line and "NGXLoadLibrary" not in line) or line.startswith(("ngx=", "device luid", "check:", "load:")):
            print(f"    {line.strip()}")
    match = re.search(r"ngx=(0x[0-9a-f]+)", out.stdout)
    if out.returncode != 0 or match is None:
        print(f"    no device: {out.stdout.strip()}")
        return None
    return match.group(1)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--agility")
    parser.add_argument("--dlss")
    options = parser.parse_args()
    if sys.platform != "win32":
        print("the Agility SDK and NGX run on Windows alone")
        return 2
    agility = find_sdk(options.agility, "AGILITY_SDK_DIR", "extern/agility/.install", "bin/D3D12Core.dll")
    dlss = find_sdk(options.dlss, "DLSS_SDK_DIR", "extern/dlss/.install", "include/nvsdk_ngx.h")
    if agility is None or dlss is None:
        print("no Agility SDK or DLSS SDK found; pass --agility and --dlss")
        return 2
    # one stable directory rather than a fresh temporary one, so reruns leave no litter
    workdir = Path(tempfile.gettempdir()) / "nvidia-ngx-global-runtime-repro"
    workdir.mkdir(exist_ok=True)
    if not build(workdir, agility, dlss):
        return 2
    results = {}
    for label, exe, args in ARMS:
        print(f"{label}:")
        args = [str(agility / "bin") + os.sep if a == "AGILITY" else a for a in args]
        results[label] = run(workdir, exe, args)
    system = results["system runtime, D3D12CreateDevice"]
    factory = results["Agility runtime, device factory"]
    checked = results["Agility runtime, device factory, after D3D12CreateDevice asked with no device to return"]
    if system is None or factory is None or checked is None:
        print("inconclusive: an arm made no device (no NVIDIA adapter?)")
        return 2
    if system != "0x00000001":
        print(f"inconclusive: NGX fails on the system runtime too ({system})")
        return 2
    if factory == "0x00000001":
        print("not reproduced: NGX initializes on the Agility device factory's device")
        return 0
    if checked != "0x00000001":
        print(f"inconclusive: NGX fails on the factory's device ({factory}) even once D3D12CreateDevice was asked first")
        return 2
    print(f"reproduced: NGX fails on the Agility device factory's device ({factory}) until D3D12CreateDevice was asked once")
    return 1


if __name__ == "__main__":
    sys.exit(main())
