#!/usr/bin/env -S uv run
# /// script
# requires-python = ">=3.14"
# ///

"""Self-test for tools/dev/lib/core/visual_studio.py — finding Visual Studio, and the Windows SDK its environment must hold.

Every case mocks the subprocess and builds the install trees it names in a temporary directory, so it runs on any OS.
The vswhere JSON and the `set` dumps follow captured output, with the install roots replaced by the temporary ones.

    uv run tools/dev/msvc-env-self-test.py [-v]
"""

from __future__ import annotations

import contextlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
import traceback
import types
from collections.abc import Callable, Iterator
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))

from tools.dev.lib.core import visual_studio as vs  # noqa: E402

VERBOSE = "-v" in sys.argv

_ROOT_VARS = ("ProgramW6432", "ProgramFiles", "ProgramFiles(x86)", "VSCMD_DEBUG")


def _instance(path: Path, *, product: str, version: str, display: str, prerelease: bool = False) -> dict:
    """One instance as `vswhere -format json` writes it, trimmed to the fields that matter plus a few that do not."""
    return {
        "instanceId": "0f4b7a1c",
        "installDate": "2025-11-12T09:41:03Z",
        "installationName": f"VisualStudio/{version}",
        "installationPath": str(path),
        "installationVersion": version,
        "productId": f"Microsoft.VisualStudio.Product.{product}",
        "productPath": str(path / "Common7" / "IDE" / "devenv.exe"),
        "isComplete": True,
        "isLaunchable": True,
        "isPrerelease": prerelease,
        "isRebootRequired": False,
        "displayName": display,
        "catalog": {"productDisplayVersion": version, "productLineVersion": "2022"},
    }


def _install(path: Path, toolsets: tuple[str, ...] = ("14.44.35207",)) -> Path:
    """An install tree with VsDevCmd.bat and the MSVC toolset folders."""
    (path / "Common7" / "Tools").mkdir(parents=True)
    (path / "Common7" / "Tools" / "VsDevCmd.bat").write_text("@echo off\n", encoding="utf-8")
    for t in toolsets:
        (path / "VC" / "Tools" / "MSVC" / t).mkdir(parents=True)
    return path


@contextlib.contextmanager
def _machine(base: Path, instances: list[dict] | None) -> Iterator[list[list[str]]]:
    """Program Files roots under `base`, with vswhere answering `instances`, or absent where None; yields vswhere's argv per call."""
    pf, pf86 = base / "Program Files", base / "Program Files (x86)"
    pf.mkdir(exist_ok=True)
    pf86.mkdir(exist_ok=True)
    if instances is not None:
        (pf86 / "Microsoft Visual Studio" / "Installer").mkdir(parents=True, exist_ok=True)
        (pf86 / "Microsoft Visual Studio" / "Installer" / "vswhere.exe").write_bytes(b"")
    calls: list[list[str]] = []

    def run(argv, **_):
        calls.append(argv)
        return subprocess.CompletedProcess(argv, 0, stdout=json.dumps(instances), stderr="")

    saved_env = {k: os.environ.get(k) for k in _ROOT_VARS}
    saved_sub = vs.subprocess
    try:
        for k in _ROOT_VARS:
            os.environ.pop(k, None)
        os.environ["ProgramFiles"], os.environ["ProgramFiles(x86)"] = str(pf), str(pf86)
        vs.subprocess = types.SimpleNamespace(run=run)
        yield calls
    finally:
        vs.subprocess = saved_sub
        for k, v in saved_env.items():
            if v is None:
                os.environ.pop(k, None)
            else:
                os.environ[k] = v


# ---------------------------------------------------------------------------
# Finding Visual Studio

def test_every_vswhere_query_asks_for_every_product(base: Path) -> None:
    with _machine(base, []) as calls:
        vs.query_instances(requires_cpp=True)
        vs.query_instances(requires_cpp=False)
    for argv in calls:
        i = argv.index("-products")
        assert argv[i + 1] == "*", argv
    assert calls[0][calls[0].index("-requires") + 1:] == [*vs.CPP_TOOLS_COMPONENTS, "-requiresAny"], calls[0]
    assert "-requires" not in calls[1], "listing shows instances without C++ too, with no toolsets"


def test_a_build_tools_only_install_is_found(base: Path) -> None:
    bt = _install(base / "Program Files (x86)" / "Microsoft Visual Studio" / "2022" / "BuildTools")
    found = [_instance(bt, product="BuildTools", version="17.14.36518.9", display="Visual Studio Build Tools 2022")]
    with _machine(base, found):
        assert vs.find_vsdevcmd() == bt / "Common7" / "Tools" / "VsDevCmd.bat"
        assert vs.find_vsdevcmd("14.44") == bt / "Common7" / "Tools" / "VsDevCmd.bat"
        assert vs.find_vsdevcmd("14.51") is None, "a pinned toolset no instance has"


def test_the_newest_of_an_ide_and_build_tools_is_the_latest(base: Path) -> None:
    ide = _install(base / "Program Files" / "Microsoft Visual Studio" / "18" / "Community", ("14.51.36231",))
    bt = _install(base / "Program Files (x86)" / "Microsoft Visual Studio" / "2022" / "BuildTools", ("14.44.35207",))
    found = [
        _instance(bt, product="BuildTools", version="17.14.36518.9", display="Visual Studio Build Tools 2022"),
        _instance(ide, product="Community", version="18.0.11205.157", display="Visual Studio Community 2026"),
    ]
    assert vs.latest_instance(found) == ide
    assert vs.instance_with_toolset(found, "14.44") == bt, "a pinned toolset finds the instance that has it"
    assert vs.instance_with_toolset(found, "14.51") == ide


def test_a_release_is_preferred_over_a_newer_prerelease(base: Path) -> None:
    rel = _install(base / "Program Files" / "Microsoft Visual Studio" / "2022" / "Community", ("14.44.35207",))
    pre = _install(base / "Program Files" / "Microsoft Visual Studio" / "18" / "Insiders", ("14.51.36231", "14.44.35207"))
    release = _instance(rel, product="Community", version="17.14.36518.9", display="Visual Studio Community 2022")
    preview = _instance(pre, product="Community", version="18.1.11312.151", display="Visual Studio Community 2026 Insiders",
                        prerelease=True)
    assert vs.latest_instance([preview, release]) == rel
    assert vs.latest_instance([preview]) == pre, "a prerelease alone is still found"
    assert vs.instance_with_toolset([preview, release], "14.44") == rel, "both have it, and the release wins"
    assert vs.instance_with_toolset([preview, release], "14.51") == pre, "only the prerelease has it"
    assert vs.latest_instance([dict(release, isComplete=False)]) is None, "an incomplete install is not used"


def test_without_vswhere_the_fallback_finds_build_tools_under_program_files_x86(base: Path) -> None:
    bt = _install(base / "Program Files (x86)" / "Microsoft Visual Studio" / "2022" / "BuildTools")
    with _machine(base, None) as calls:
        assert vs.find_vsdevcmd() == bt / "Common7" / "Tools" / "VsDevCmd.bat"
        candidates = vs.fallback_vsdevcmd_candidates()
    assert calls == [], "no vswhere, no call"
    roots = {c.parents[5] for c in candidates}
    assert roots == {base / "Program Files", base / "Program Files (x86)"}, roots
    assert {c.parents[2].name for c in candidates} == {"Enterprise", "Professional", "Community", "BuildTools"}
    assert {c.parents[3].name for c in candidates} == {"18", "2022"}


def test_the_fallback_guesses_no_root_the_environment_does_not_name(base: Path) -> None:
    with _machine(base, None):
        for k in _ROOT_VARS:
            os.environ.pop(k, None)
        assert vs.fallback_vsdevcmd_candidates() == []
        assert vs.vswhere_path() is None


# ---------------------------------------------------------------------------
# The Windows SDK in the developer environment

def _kits(base: Path) -> tuple[Path, Path]:
    """A Windows Kits 10 tree with SDK 10.0.26100.0's um\\x64 and ucrt\\x64, and the .NET SDK's um\\x64 without kernel32.lib."""
    kits = base / "Windows Kits" / "10"
    um = kits / "Lib" / "10.0.26100.0" / "um" / "x64"
    um.mkdir(parents=True)
    (um / "kernel32.lib").write_bytes(b"")
    (kits / "Lib" / "10.0.26100.0" / "ucrt" / "x64").mkdir(parents=True)
    (base / "Windows Kits" / "NETFXSDK" / "4.8" / "lib" / "um" / "x64").mkdir(parents=True)
    return kits, um


def _dump(base: Path, *, sdk: bool) -> str:
    """`set` after VsDevCmd.bat -arch=x64, as captured with and without the Windows SDK, trimmed to the variables that matter."""
    vc = base / "BuildTools" / "VC" / "Tools" / "MSVC" / "14.44.35207"
    kits = base / "Windows Kits" / "10"
    lib = [f"{vc}\\lib\\x64", f"{base}\\Windows Kits\\NETFXSDK\\4.8\\lib\\um\\x64", f"{kits}\\lib\\10.0.26100.0\\ucrt\\x64"]
    lines = [
        "ALLUSERSPROFILE=C:\\ProgramData",
        f"ExtensionSdkDir={base}\\Microsoft SDKs\\Windows Kits\\10\\ExtensionSDKs",
        "Framework40Version=v4.0",
        f"UniversalCRTSdkDir={kits}\\",
        "UCRTVersion=10.0.26100.0",
        f"VCToolsInstallDir={vc}\\",
        "VSCMD_ARG_TGT_ARCH=x64",
        "VSCMD_VER=17.14.13",
    ]
    if sdk:
        # vsdevcmd joins WindowsSdkDir, which ends in a separator, with another, so the um entry carries doubled ones.
        lib.append(f"{kits}\\\\lib\\10.0.26100.0\\\\um\\x64")
        lines += [f"WindowsSdkDir={kits}\\", "WindowsSDKLibVersion=10.0.26100.0\\", "WindowsSDKVersion=10.0.26100.0\\"]
    else:
        lines += ["WindowsSDKVersion=\\"]
    lines.append("LIB=" + ";".join(lib) + ";")
    return "\n".join(sorted(lines)) + "\n"


def _native(dump: str) -> str:
    """`dump` with this OS's separator, so its paths name the temporary tree off Windows too."""
    return dump.replace("\\", os.sep)


def _parse(dump: str) -> dict[str, str]:
    return dict(line.partition("=")[::2] for line in _native(dump).splitlines())


def test_a_dump_with_the_sdk_has_it(base: Path) -> None:
    _kits(base)
    env = _parse(_dump(base, sdk=True))
    assert vs.windows_sdk_lib_dir(env, "x64") is not None
    assert vs.windows_sdk_lib_dir(env, "amd64") is not None, "vcvars' other spelling of x64"
    assert vs.windows_sdk_lib_dir(env, "arm64") is None, "no arm64 libraries in this tree"
    assert vs.windows_sdk_lib_dir({k.upper(): v for k, v in env.items()}, "x64") is not None, "names match without case"


def test_a_dump_without_the_sdk_has_none(base: Path) -> None:
    _kits(base)
    env = _parse(_dump(base, sdk=False))
    assert vs.windows_sdk_lib_dir(env, "x64") is None, "the .NET SDK's um\\x64 holds no kernel32.lib"
    with_dir = _parse(_dump(base, sdk=True))
    with_dir.pop("WindowsSdkDir")
    assert vs.windows_sdk_lib_dir(with_dir, "x64") is None, "WindowsSdkDir must be set too"


def _fake_vsdevcmd(base: Path, answers: list[str | None]) -> tuple[Callable, list[dict | None]]:
    """A subprocess.run giving each `set` dump of `answers` in turn, None as a failed vsdevcmd; records each call's env."""
    envs: list[dict | None] = []

    def run(cmd, **kw):
        envs.append(kw.get("env"))
        answer = answers[len(envs) - 1]
        if answer is None:
            return subprocess.CompletedProcess(cmd, 1, stdout="", stderr="")
        return subprocess.CompletedProcess(cmd, 0, stdout=_native(answer), stderr="")

    return run, envs


@contextlib.contextmanager
def _vsdevcmd_answering(base: Path, answers: list[str | None]) -> Iterator[list[dict | None]]:
    run, envs = _fake_vsdevcmd(base, answers)
    saved_sub, saved_debug = vs.subprocess, os.environ.pop("VSCMD_DEBUG", None)
    vs.subprocess = types.SimpleNamespace(run=run)
    try:
        yield envs
    finally:
        vs.subprocess = saved_sub
        if saved_debug is not None:
            os.environ["VSCMD_DEBUG"] = saved_debug


def test_an_environment_with_the_sdk_is_used_as_it_is(base: Path) -> None:
    _kits(base)
    with _vsdevcmd_answering(base, [_dump(base, sdk=True)]) as envs:
        env = vs.load_developer_env(base / "VsDevCmd.bat", "-arch=x64", "x64")
    assert env is not None and len(envs) == 1 and envs[0] is None, "one quiet call, in the ambient environment"


def test_an_environment_without_the_sdk_is_retried_once_in_debug_mode(base: Path) -> None:
    _kits(base)
    debug_dump = _dump(base, sdk=True) + "VSCMD_DEBUG=3\n"
    with _vsdevcmd_answering(base, [_dump(base, sdk=False), debug_dump]) as envs:
        env = vs.load_developer_env(base / "VsDevCmd.bat", "-arch=x64", "x64")
    assert len(envs) == 2 and envs[1] is not None and envs[1]["VSCMD_DEBUG"] == "3", envs
    assert env is not None and vs.windows_sdk_lib_dir(env, "x64") is not None
    assert "VSCMD_DEBUG" not in env, "the retry's switch does not leak into the builds"


def test_an_environment_without_the_sdk_either_way_fails_clearly(base: Path) -> None:
    _kits(base)
    with _vsdevcmd_answering(base, [_dump(base, sdk=False), _dump(base, sdk=False)]) as envs:
        try:
            vs.load_developer_env(base / "VsDevCmd.bat", "-arch=x64", "x64")
        except vs.MsvcEnvError as e:
            message = str(e)
        else:
            raise AssertionError("no error raised")
    assert len(envs) == 2, envs
    assert "no Windows SDK" in message and "kernel32.lib" in message and "Windows SDK" in message.splitlines()[-1], message


def test_a_failing_vsdevcmd_is_not_retried(base: Path) -> None:
    with _vsdevcmd_answering(base, [None]) as envs:
        assert vs.load_developer_env(base / "VsDevCmd.bat", "-arch=x64", "x64") is None
    assert len(envs) == 1


# ---------------------------------------------------------------------------
# The cache across runs
# ---------------------------------------------------------------------------

def test_a_delta_replays_vsdevcmd_over_another_environment(base: Path) -> None:
    parent = {"PATH": "a", "X": "1", "GONE": "z"}
    captured = {"Path": "vs;a;tail", "X": "2", "NEW": "n", "__VSCMD_PREINIT_PATH": "a"}
    delta = vs.environment_delta(parent, captured)
    assert vs.apply_environment_delta(parent, delta) == captured, "the same environment comes back, in captured's case"
    other = vs.apply_environment_delta({"PATH": "b", "X": "1"}, delta)
    assert other["Path"] == "vs;b;tail", "a prepend wraps the current PATH, not the captured one"
    assert other["__VSCMD_PREINIT_PATH"] == "b", other
    assert "PATH" not in other and "GONE" not in other, other


@contextlib.contextmanager
def _capturing(base: Path) -> Iterator[list[int]]:
    """A load_developer_env standing in for vsdevcmd: the current environment, an SDK and a cl.exe on PATH; counts its calls."""
    _kits(base)
    tools = base / "VC" / "Tools" / "MSVC" / "14.44.35207" / "bin"
    tools.mkdir(parents=True)
    for name in ("cl", "cl.exe"):
        (tools / name).write_text("")
        (tools / name).chmod(0o755)
    calls = [0]

    def load(vsdevcmd, args, arch):
        calls[0] += 1
        env = dict(os.environ) | _parse(_dump(base, sdk=True))
        env["PATH"] = f"{tools}{os.pathsep}{os.environ.get('PATH', '')}"
        return env

    saved = vs.load_developer_env
    vs.load_developer_env = load
    try:
        yield calls
    finally:
        vs.load_developer_env = saved


def _vsdevcmd(base: Path) -> Path:
    path = base / "Common7" / "Tools" / "VsDevCmd.bat"
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text("")
    return path


def test_a_second_run_is_answered_from_the_cache(base: Path) -> None:
    cache, bat = base / "cache.json", _vsdevcmd(base)
    with _capturing(base) as calls:
        first = vs.cached_developer_env(bat, "-arch=x64", "x64", cache)
        second = vs.cached_developer_env(bat, "-arch=x64", "x64", cache)
        assert vs.cached_developer_env(bat, "-arch=arm64", "x64", cache) is not None
    assert calls[0] == 2, "other arguments are an entry of their own"
    assert first == second, "the cached environment is the captured one"


def test_an_sdk_installed_since_the_capture_captures_again(base: Path) -> None:
    cache, bat = base / "cache.json", _vsdevcmd(base)
    with _capturing(base) as calls:
        env = vs.cached_developer_env(bat, "-arch=x64", "x64", cache)
        (Path(vs._env_get(env, "WindowsSdkDir")) / "Include" / "10.0.99999.0").mkdir(parents=True)
        vs.cached_developer_env(bat, "-arch=x64", "x64", cache)
    assert calls[0] == 2


def test_a_changed_ambient_variable_captures_again_and_a_changed_path_does_not(base: Path) -> None:
    cache, bat = base / "cache.json", _vsdevcmd(base)
    saved = {k: os.environ.get(k) for k in ("PATH", "VCToolsInstallDir")}
    try:
        with _capturing(base) as calls:
            os.environ.pop("VCToolsInstallDir", None)
            vs.cached_developer_env(bat, "-arch=x64", "x64", cache)
            os.environ["PATH"] = f"{base / 'elsewhere'}{os.pathsep}{saved['PATH'] or ''}"
            env = vs.cached_developer_env(bat, "-arch=x64", "x64", cache)
            assert calls[0] == 1 and str(base / "elsewhere") in vs._env_get(env, "PATH"), "the PATH of now, wrapped"
            os.environ["VCToolsInstallDir"] = "C:\\somewhere"
            vs.cached_developer_env(bat, "-arch=x64", "x64", cache)
        assert calls[0] == 2, "a variable the delta sets outright was set before vsdevcmd ran"
    finally:
        for k, v in saved.items():
            if v is None:
                os.environ.pop(k, None)
            else:
                os.environ[k] = v


def _clang_cl_in(d: Path) -> Path:
    d.mkdir(parents=True, exist_ok=True)
    for name in ("clang-cl", "clang-cl.exe"):
        (d / name).write_text("")
        (d / name).chmod(0o755)
    return d


def test_an_ambient_clang_cl_stays_ahead_of_the_build_tools_one(base: Path) -> None:
    llvm = _clang_cl_in(base / "LLVM" / "bin")
    vs_llvm = _clang_cl_in(base / "BuildTools" / "VC" / "Tools" / "Llvm" / "x64" / "bin")
    msvc = str(base / "BuildTools" / "VC" / "Tools" / "MSVC" / "14.44.35207" / "bin")
    parent = {"Path": os.pathsep.join([str(llvm), "tail"])}
    env = {"Path": os.pathsep.join([str(vs_llvm), msvc, str(llvm), "tail"]), "X": "1"}
    kept = vs.keep_ambient_clang_first(parent, env)
    assert kept["Path"].split(os.pathsep) == [msvc, str(llvm), "tail", str(vs_llvm)], kept["Path"]
    assert kept["X"] == "1" and env["Path"].startswith(str(vs_llvm)), "the rest is kept, and env itself is not changed"
    assert shutil.which("clang-cl", path=kept["Path"]) is not None
    assert Path(shutil.which("clang-cl", path=kept["Path"])).parent == llvm, "LLVM's clang-cl is the one found"

    without = vs.keep_ambient_clang_first({"Path": "tail"}, env)
    assert without == env, "with no clang-cl on the ambient PATH, the Build Tools' one stays where vsdevcmd put it"


def test_an_unreadable_cache_is_captured_again(base: Path) -> None:
    cache, bat = base / "cache.json", _vsdevcmd(base)
    cache.write_text("{not json")
    with _capturing(base) as calls:
        assert vs.cached_developer_env(bat, "-arch=x64", "x64", cache) is not None
        cache.write_text(json.dumps({"version": vs._CACHE_VERSION, "entries": {f"{bat}|-arch=x64|x64": {"delta": 3}}}))
        assert vs.cached_developer_env(bat, "-arch=x64", "x64", cache) is not None
    assert calls[0] == 2


# ---------------------------------------------------------------------------

def main() -> int:
    tests = [v for k, v in globals().items() if k.startswith("test_")]
    failures = 0
    for t in tests:
        with tempfile.TemporaryDirectory(prefix="msvc-env-self-test-") as tmp:
            try:
                t(Path(tmp).resolve())
                if VERBOSE:
                    print(f"ok   {t.__name__}")
            except Exception as e:  # noqa: BLE001 — a self-test reports every failure rather than stopping at the first
                failures += 1
                print(f"FAIL {t.__name__}: {type(e).__name__}: {e}" + (f"\n{traceback.format_exc()}" if VERBOSE else ""))
    print(f"msvc-env-self-test: {len(tests) - failures} of {len(tests)} passed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
