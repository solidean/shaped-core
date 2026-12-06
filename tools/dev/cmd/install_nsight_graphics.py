"""`install nsight-graphics` — NVIDIA's Nsight Graphics at the version `tools/nsight-graphics.version` pins, in ~/tools/nsight-graphics/<version>.

It is the profiler for D3D12 and Vulkan work: GPU Trace, the shader profiler with per-instruction stall reasons, and frame capture.
Nsight Compute profiles CUDA kernels only, so it cannot see a graphics API's dispatches.

**It refuses to run without `--accept-license`**: the installer is under NVIDIA's license, and accepting it is a person's decision, never a build's.

The installer is checked against the pinned SHA-256 before anything runs.
It is unpacked by an administrative install (`msiexec /a`), which writes the files and registers nothing, so it needs no admin rights.
The tool runs from that folder as it is, and the folder is wholly the install's, so `--uninstall` removes it.
GPU Trace still needs access to the GPU's performance counters, which NVIDIA's driver grants to administrators alone by default.
"""

from __future__ import annotations

import argparse
import hashlib
import platform
import shutil
import subprocess
import sys
import urllib.request
from pathlib import Path

from tools.dev import console
from tools.dev.lib.core.layout import DRIVER_ROOT

from .context import Context

NAME = "nsight-graphics"
DESCRIPTION = "NVIDIA's profiler and debugger for D3D12 and Vulkan: GPU Trace, the shader profiler, frame capture"
LICENSE_URL = "https://docs.nvidia.com/nsight-graphics/CopyrightAndLicenses/index.html"
COUNTERS_URL = "https://developer.nvidia.com/ERR_NVGPUCTRPERM"

_DOWNLOADS = "https://developer.nvidia.com/downloads/assets/tools/secure/nsight-graphics"
# The kit per (system, machine), as platform reports them; NVIDIA's Linux kits are a .run and a .deb, which this does not unpack.
_KITS = {("Windows", "AMD64"): "windows_x64", ("Windows", "x86_64"): "windows_x64"}
# Where the executables sit inside an install.
_HOST = Path("host") / "windows-desktop-nomad-x64"


def pin() -> tuple[str, dict[str, str]]:
    """The pinned version, and the SHA-256 of its installer per kit.

    The driver's pin, like the Vulkan SDK's: tools/ of shaped-core, also when a consumer runs it.
    """
    lines = (DRIVER_ROOT / "tools" / "nsight-graphics.version").read_text(encoding="utf-8").split("\n")
    lines = [line.strip() for line in lines if line.strip()]
    return lines[0], dict(line.split() for line in lines[1:])


def default_root() -> Path:
    """Where `dev.py install nsight-graphics` installs, one folder per version."""
    return Path.home() / "tools" / "nsight-graphics"


def cli(version: str) -> Path:
    """The command line of an install of `version`, `ngfx.exe`; `ngfx-ui.exe` beside it is the application."""
    return default_root() / version / _HOST / "ngfx.exe"


def installed_cli() -> Path | None:
    """The pinned install's command line when it is installed, else None."""
    version, _ = pin()
    exe = cli(version)
    return exe if exe.is_file() else None


def list_state() -> None:
    version, _ = pin()
    print(f"{console.bold(NAME)}  {DESCRIPTION}, pinned to {version} in tools/nsight-graphics.version")
    exe = installed_cli()
    if exe is not None:
        print(f"  {console.green(f'{version} at {exe.parent}')}")
        return
    others = sorted(p.name for p in default_root().iterdir() if p.is_dir() and not p.name.startswith(".")) \
        if default_root().is_dir() else []
    if others:
        print(f"  {console.yellow(f'{', '.join(others)} in {default_root()}, not the pinned {version}')}")
    else:
        print(f"  {console.dim('not installed')}")


def _sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as f:
        while chunk := f.read(1 << 20):
            digest.update(chunk)
    return digest.hexdigest()


def _download(url: str, dest: Path, expected_sha256: str, ctx: Context) -> None:
    """Streams `url` into `dest`, which is removed again unless its SHA-256 is the pinned one."""
    print(console.dim(f"  download {url}"), flush=True)
    request = urllib.request.Request(url, headers={"User-Agent": "shaped-core-dev"})
    digest = hashlib.sha256()
    try:
        with urllib.request.urlopen(request, timeout=300) as response, dest.open("wb") as out:  # noqa: S310 (fixed NVIDIA host)
            while chunk := response.read(1 << 20):
                digest.update(chunk)
                out.write(chunk)
    except OSError as e:
        dest.unlink(missing_ok=True)
        ctx.die(f"downloading {url} failed: {e}")
    if digest.hexdigest() != expected_sha256:
        dest.unlink(missing_ok=True)
        ctx.die(f"{dest.name} does not match the SHA-256 tools/nsight-graphics.version pins; nothing was installed")


def _unpack(installer: Path, version: str, ctx: Context) -> None:
    """Unpacks the installer beside the install, then moves its one product folder into place."""
    staged = default_root() / f".{version}.new"
    if staged.exists():
        shutil.rmtree(staged)
    staged.mkdir(parents=True)
    log = default_root() / f".{version}.msiexec.log"
    command = ["msiexec", "/a", str(installer), "/qn", f"TARGETDIR={staged}", "/L*v", str(log)]
    print(console.dim(f"  {' '.join(command)}"), flush=True)
    code = subprocess.run(command).returncode
    if code != 0:
        ctx.die(f"msiexec exited with {code} unpacking {installer.name}; its log is {log}")
    # The package installs to Program Files\NVIDIA Corporation\Nsight Graphics <version without its build>.
    products = list((staged / "ProgramFiles64Folder" / "NVIDIA Corporation").glob("Nsight Graphics *"))
    if len(products) != 1:
        ctx.die(f"{installer.name} unpacked to no single Nsight Graphics folder under {staged}")
    shutil.move(products[0], default_root() / version)
    shutil.rmtree(staged)
    log.unlink(missing_ok=True)


def run(args: argparse.Namespace, ctx: Context) -> None:
    version, digests = pin()
    target = default_root() / version
    if args.uninstall:
        if target.exists():
            shutil.rmtree(target)
            print(f"  removed {target}")
        else:
            print(f"  {console.dim(f'{target} is not there; nothing to remove')}")
        return

    kit = _KITS.get((platform.system(), platform.machine()))
    if kit is None:
        ctx.die(f"dev.py installs Nsight Graphics on Windows x64 only, not {platform.system()} {platform.machine()}")
    if not args.accept_license:
        print(f"  Nsight Graphics is under NVIDIA's license: read it at {LICENSE_URL},")
        print(f"  then: uv run dev.py install {NAME} --accept-license")
        sys.exit(1)

    if cli(version).is_file():
        print(f"  {console.green('already installed')} Nsight Graphics {version} at {target}")
        return
    if target.exists():
        print(console.dim(f"  removing the incomplete install at {target}"), flush=True)
        shutil.rmtree(target)

    default_root().mkdir(parents=True, exist_ok=True)
    # The download's folder is the version's first three parts: 2026.4.1.26327 is in 2026_4_1.
    release = "_".join(version.split(".")[:3])
    name = f"nvidia_nsight_graphics_{version}-{kit}.msi"
    # Kept until an install succeeds, so a failed one is retried without downloading it again.
    download = default_root() / f".{name}"
    if download.is_file() and _sha256(download) == digests[kit]:
        print(console.dim(f"  reusing the verified {download}"), flush=True)
    else:
        _download(f"{_DOWNLOADS}/{release}/{kit}/{name}", download, digests[kit], ctx)
    _unpack(download, version, ctx)
    download.unlink(missing_ok=True)

    exe = cli(version)
    if not exe.is_file():
        ctx.die(f"{target} holds no {_HOST / 'ngfx.exe'} after unpacking {name}")
    print(f"  {console.green('installed')} Nsight Graphics {version} at {target}")
    print(console.dim(f"  {exe.with_name('ngfx-ui.exe')} is the application, {exe} its command line"))
    print(console.dim(f"  GPU Trace reads the GPU's performance counters, which the driver keeps for administrators unless allowed: {COUNTERS_URL}"))
