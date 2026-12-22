#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.14"
# dependencies = []
# ///
"""Self-test for tools/dev/lib/toolchain/toolset.py: the clang version floor configure enforces.

Every case answers the compiler's --version from a canned banner, so it runs on any OS without the compilers it names.

    uv run tools/dev/toolset-self-test.py [-v]
"""

from __future__ import annotations

import subprocess
import sys
import tempfile
import traceback
import types
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from tools.dev.lib.toolchain import toolset as ts  # noqa: E402

VERBOSE = "-v" in sys.argv[1:]


def _preset(family: str = "clang", *, emscripten: bool = False) -> types.SimpleNamespace:
    return types.SimpleNamespace(family=family, is_emscripten=emscripten, configure_preset="none", name="relwithdebinfo-clang")


def _violation(base: Path, banner: str, *, preset: types.SimpleNamespace | None = None) -> str | None:
    """The floor's verdict on a compiler file whose --version prints `banner`."""
    exe = base / "clang-cl.exe"
    exe.write_text("")
    saved = ts.subprocess.run

    def run(argv, **kwargs):
        assert argv == [str(exe), "--version"], argv
        return subprocess.CompletedProcess(argv, 0, stdout=f"{banner}\nTarget: x86_64-pc-windows-msvc\n", stderr="")

    ts.subprocess.run = run
    try:
        return ts.clang_floor_violation(preset or _preset(), base, {"CMAKE_CXX_COMPILER": str(exe)}, None)
    finally:
        ts.subprocess.run = saved


def test_the_build_tools_clang_19_is_refused_and_named(base: Path) -> None:
    reason = _violation(base, "clang version 19.1.5")
    assert reason is not None, "clang 19 is below the floor"
    assert "clang-cl.exe" in reason and "clang 19" in reason and f"clang {ts.CLANG_FLOOR}" in reason, reason


def test_the_floor_and_newer_pass(base: Path) -> None:
    assert _violation(base, f"clang version {ts.CLANG_FLOOR}.1.8") is None
    assert _violation(base, "clang version 23.1.3 (https://github.com/llvm/llvm-project 0d261d1)") is None
    assert _violation(base, "Ubuntu clang version 22.1.0 (1ubuntu1)") is None, "a distribution's prefix is read past"


def test_a_vendor_prefixed_old_clang_is_refused(base: Path) -> None:
    assert _violation(base, "Ubuntu clang version 18.1.3 (1ubuntu1)") is not None


def test_apple_and_emscripten_clang_are_not_checked(base: Path) -> None:
    assert _violation(base, "Apple clang version 17.0.0 (clang-1700.0.13.3)") is None, "Apple numbers its releases apart from LLVM"
    assert _violation(base, "clang version 19.0.0", preset=_preset(emscripten=True)) is None, "emsdk brings its own clang"


def test_other_families_and_unreadable_banners_are_left_alone(base: Path) -> None:
    assert _violation(base, "g++ (Ubuntu 13.3.0) 13.3.0", preset=_preset("gcc")) is None
    assert _violation(base, "something that is not a compiler") is None


def test_a_compiler_nowhere_on_path_is_left_to_configure(base: Path) -> None:
    preset = _preset()
    assert ts.clang_floor_violation(preset, base, {"CMAKE_CXX_COMPILER": "no-such-clang-cl"}, {"Path": str(base)}) is None


def main() -> int:
    tests = [v for k, v in globals().items() if k.startswith("test_")]
    failures = 0
    for t in tests:
        with tempfile.TemporaryDirectory(prefix="toolset-self-test-") as tmp:
            try:
                t(Path(tmp).resolve())
                if VERBOSE:
                    print(f"ok   {t.__name__}")
            except Exception as e:  # noqa: BLE001 — a self-test reports every failure rather than stopping at the first
                failures += 1
                print(f"FAIL {t.__name__}: {type(e).__name__}: {e}" + (f"\n{traceback.format_exc()}" if VERBOSE else ""))
    print(f"toolset-self-test: {len(tests) - failures} of {len(tests)} passed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
