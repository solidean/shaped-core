#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.14"
# dependencies = []
# ///
"""Drive the MSVC arm64 unsigned-to-float comparison reproduction.

Standalone: it does not import anything from shaped-core and does not use dev.py.
It finds every MSVC toolset of the newest Visual Studio, builds repro.cc for this machine's architecture under each,
at the flags shaped-core's test was built with and at /Od, runs it, and prints a table.
Exit 1 when any configuration disagrees.

    uv run run.py              # every toolset it can find, at /O2 /Ob2 and /Od
    uv run run.py --keep       # leave the binaries behind for disassembly
"""

from __future__ import annotations

import argparse
import os
import platform
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).parent
SOURCE = HERE / "repro.cc"

VSWHERE = Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")) / "Microsoft Visual Studio" / "Installer" / "vswhere.exe"

# what shaped-core's relwithdebinfo preset compiled the test with, and no optimization as the control
OPTIMIZATIONS = {"O2": "/O2 /Ob2", "Od": "/Od"}


def host_arch() -> str:
    """vcvarsall's name for this machine's architecture, so the binary runs here natively."""
    return "arm64" if platform.machine().lower() in ("arm64", "aarch64") else "x64"


def find_vs_install() -> Path | None:
    """The newest Visual Studio installation, via vswhere."""
    if not VSWHERE.is_file():
        return None
    out = subprocess.run([str(VSWHERE), "-latest", "-products", "*", "-property", "installationPath"],
                         capture_output=True, text=True)
    path = out.stdout.strip()
    return Path(path) if path else None


def find_msvc_toolsets(vs: Path) -> list[str]:
    """Every MSVC toolset installed under this VS as its full version, newest first."""
    root = vs / "VC" / "Tools" / "MSVC"
    if not root.is_dir():
        return []
    versions = [d.name for d in root.iterdir() if d.is_dir() and d.name[0].isdigit()]
    return sorted(versions, key=lambda v: [int(p) for p in v.split(".")], reverse=True)


def run_cl(vs: Path, arch: str, toolset: str, opt: str, workdir: Path, keep: bool) -> tuple[str, list[str]]:
    """Compile and run repro.cc under one toolset at one optimization level: its verdict and the repro's output."""
    stem = f"repro_{toolset.replace('.', '_')}_{opt}"
    vcvars = vs / "VC" / "Auxiliary" / "Build" / "vcvarsall.bat"
    # one .bat, which cds into the work directory so /Fe and /Fo take bare names
    script = workdir / f"{stem}.bat"
    script.write_text(
        "@echo off\r\n"
        f'cd /d "{workdir}"\r\n'
        f'call "{vcvars}" {arch} -vcvars_ver={toolset} >nul 2>&1\r\n'
        "if errorlevel 1 exit /b 90\r\n"
        f'cl /nologo {OPTIMIZATIONS[opt]} /EHsc -MD -std:c++latest "{SOURCE}" /Fe:"{stem}.exe" /Fo:"{stem}.obj"\r\n',
        encoding="ascii",
    )
    build = subprocess.run(["cmd", "/c", str(script)], capture_output=True, text=True)
    output = (build.stdout + build.stderr).strip()
    exe = workdir / f"{stem}.exe"
    if build.returncode == 90:
        return "no-toolset", [f"vcvarsall could not select {toolset} for {arch}"]
    if build.returncode != 0 or not exe.is_file():
        return "build-failed", output.splitlines()[-5:] or ["no output"]
    try:
        run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=300)
    except subprocess.TimeoutExpired:
        return "hung", ["the repro did not end in 300 s"]
    finally:
        if not keep:
            exe.unlink(missing_ok=True)
    lines = run.stdout.strip().splitlines()
    if run.returncode == 0:
        return "ok", lines
    if run.returncode == 1:
        return "MISCOMPILED", lines
    return "crashed", lines + [f"exit {run.returncode}"]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--keep", action="store_true", help="keep the built binaries for disassembly")
    args = parser.parse_args()

    if not SOURCE.is_file():
        print(f"missing {SOURCE}", file=sys.stderr)
        return 2
    vs = find_vs_install()
    if vs is None:
        print("no Visual Studio installation found (vswhere is missing)")
        return 2

    arch = host_arch()
    toolsets = find_msvc_toolsets(vs)
    print(f"Visual Studio: {vs}")
    print(f"architecture:  {arch}")
    print(f"toolsets:      {', '.join(toolsets) or '(none)'}\n")

    rows: list[tuple[str, str, str, str]] = []
    workdir = Path(tempfile.mkdtemp(prefix="msvc-u2f-"))
    try:
        for toolset in toolsets:
            for opt in OPTIMIZATIONS:
                verdict, lines = run_cl(vs, arch, toolset, opt, workdir, args.keep)
                rows.append((f"cl {toolset} {arch}", opt, verdict, lines[-1] if lines else ""))
                if verdict != "ok":
                    print(f"--- cl {toolset} {arch} {opt}: {verdict}")
                    for line in lines:
                        print(f"    {line}")
        if args.keep:
            print(f"binaries kept in {workdir}")
    finally:
        if not args.keep:
            shutil.rmtree(workdir, ignore_errors=True)

    width = max((len(r[0]) for r in rows), default=10)
    print(f"\n{'compiler':<{width}}  {'opt':<3}  {'verdict':<12}  detail")
    print(f"{'-' * width}  ---  ------------  ------")
    for compiler, opt, verdict, detail in rows:
        print(f"{compiler:<{width}}  {opt:<3}  {verdict:<12}  {detail}")

    miscompiled = [r for r in rows if r[2] == "MISCOMPILED"]
    print()
    if miscompiled:
        print(f"reproduced on {len(miscompiled)} configuration(s) - see readme.md")
        return 1
    print("not reproduced on any configuration available here")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
