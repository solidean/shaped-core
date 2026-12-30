"""`install sgl` — SGL's command-line tool, as a copy outside every build directory.

A program that runs sgl (an editor's language server, a highlighter, a script) should not point into build/:
a build directory is removed when it goes stale, rebuilt on a reconfigure, and locked against relinking while sgl runs.
The copy goes to SGL_INSTALL_DIR where that is set, else to %LOCALAPPDATA%\\sgl\\bin on Windows and ~/.local/share/sgl/bin elsewhere.
Running the install again is the update, and `sgl version` names the commit a copy was built from.

The binary is swapped in by renaming, never by overwriting: Windows lets a running executable be renamed but not replaced,
so an sgl that is running keeps running from the renamed file, and the next start picks up the new one.
"""

from __future__ import annotations

import argparse
import os
import platform
import shutil
import subprocess
import sys
from pathlib import Path

from tools import dev
from tools.dev import console

from .context import Context

NAME = "sgl"
DESCRIPTION = "SGL's command-line tool (compiler, formatter, language server), copied out of the build"

_TARGET = "sgl"
_ENV_DIR = "SGL_INSTALL_DIR"


def _default_preset() -> str:
    system = platform.system()
    if system == "Windows":
        return "release-clang"
    if system == "Darwin":
        return "macos-arm-llvm-release"
    return "release-linux-clang"


def install_dir() -> Path:
    if os.environ.get(_ENV_DIR):
        return Path(os.environ[_ENV_DIR])
    if platform.system() == "Windows":
        return Path(os.environ.get("LOCALAPPDATA", Path.home() / "AppData" / "Local")) / "sgl" / "bin"
    return Path(os.environ.get("XDG_DATA_HOME", Path.home() / ".local" / "share")) / "sgl" / "bin"


def _exe_name() -> str:
    return f"{_TARGET}.exe" if platform.system() == "Windows" else _TARGET


def _version_of(exe: Path) -> str | None:
    """What `sgl version` prints, or None where the binary does not run or predates the command."""
    try:
        result = subprocess.run([str(exe), "version"], capture_output=True, text=True, timeout=30)
    except (OSError, subprocess.TimeoutExpired):
        return None
    line = result.stdout.strip()
    return line if result.returncode == 0 and line.startswith("sgl ") else None


def list_state() -> None:
    print(f"{console.bold(NAME)}  {DESCRIPTION}")
    exe = install_dir() / _exe_name()
    if not exe.is_file():
        print(f"  {console.dim(f'not installed; it would go to {exe}')}")
        return
    version = _version_of(exe)
    print(f"  {console.green(f'installed at {exe}')}{console.dim(f', {version}' if version else ', its version unknown')}")


def _swap_in(source: Path, target: Path) -> None:
    """Puts `source` at `target`, moving a present `target` aside first, since a running binary cannot be overwritten."""
    staged = target.with_name(target.name + ".new")
    shutil.copy2(source, staged)
    if target.exists():
        retired = target.with_name(target.name + ".old")
        # The last install's leftover, still held where an sgl started before that install runs yet.
        try:
            retired.unlink(missing_ok=True)
        except OSError:
            retired = target.with_name(f"{target.name}.old-{os.getpid()}")
        os.replace(target, retired)
    os.replace(staged, target)


def _uninstall(ctx: Context) -> None:
    directory = install_dir()
    exe = directory / _exe_name()
    removed = []
    # Only what an install puts there: SGL_INSTALL_DIR may be a folder shared with other tools.
    for path in [exe, exe.with_suffix(".pdb"), *directory.glob(f"{_exe_name()}.old*"), *directory.glob(f"{_exe_name()}.new")]:
        if not path.is_file():
            continue
        try:
            path.unlink()
            removed.append(path.name)
        except OSError:
            ctx.die(f"{path} is in use: stop every running sgl (an editor's language server too), then uninstall again")
    print(f"  removed {', '.join(removed)} from {directory}" if removed else f"  {console.dim('nothing installed')}")


def run(args: argparse.Namespace, ctx: Context) -> None:
    if args.uninstall:
        _uninstall(ctx)
        return

    presets = ctx.resolve_presets(args.preset or [_default_preset()])
    preset = presets[0]
    if not args.no_build:
        results = dev.build([preset], [_TARGET], root=ctx.root, auto_configure=True,
                            mirror=args.mirror_output, verbose=args.verbose, emsdk_path=None, keep_going=False,
                            server=ctx.build_server(args))
        if not all(r.ok for r in results):
            ctx.fail_build(results, [preset])
    built = next((t.artifact for t in ctx.discover(preset) if t.name == _TARGET and t.artifact), None)
    if built is None or not built.is_file():
        ctx.die(f"{_TARGET} has no built binary for preset {preset.name!r}; build it, or drop --no-build")

    directory = install_dir()
    directory.mkdir(parents=True, exist_ok=True)
    exe = directory / _exe_name()
    _swap_in(built, exe)
    # The debug info, so a crash of the installed copy still resolves to source lines.
    symbols = built.with_suffix(".pdb")
    if symbols.is_file():
        _swap_in(symbols, exe.with_suffix(".pdb"))

    version = _version_of(exe)
    if version is None:
        ctx.die(f"the copy at {exe} does not answer `sgl version`")
    print(f"  {console.green('installed')} {exe}, built with {preset.name}")
    print(f"  {version}")
    if _ENV_DIR not in os.environ:
        print(console.dim(f"  {_ENV_DIR} puts it elsewhere; the install adds nothing to PATH"))
    sys.stdout.flush()
