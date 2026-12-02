"""Visual Studio discovery on Windows: which instance to use, its VsDevCmd.bat, and whether its environment holds a Windows SDK.

Every vswhere query passes `-products *`, because vswhere's default product set leaves out the Visual Studio Build Tools.
The selection functions take vswhere's JSON as data, so they are tested off Windows over captured output.
"""

from __future__ import annotations

import json
import os
import re
import shutil
import subprocess
from collections.abc import Mapping
from pathlib import Path

# The C++ tools of either host architecture: an instance with neither cannot build, and native arm64 installs may lack the x64 one.
CPP_TOOLS_COMPONENTS = (
    "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
    "Microsoft.VisualStudio.Component.VC.Tools.ARM64",
)

# The install folder names of the supported Visual Studio versions, newest first: VS 2026 installs as "18".
_FALLBACK_VERSIONS = ("18", "2022")
_FALLBACK_EDITIONS = ("Enterprise", "Professional", "Community", "BuildTools")


class MsvcEnvError(Exception):
    """The developer environment Visual Studio handed back cannot build, for a reason the message names."""


def vswhere_path() -> Path | None:
    root = os.environ.get("ProgramFiles(x86)")
    if not root:
        return None
    vswhere = Path(root) / "Microsoft Visual Studio" / "Installer" / "vswhere.exe"
    return vswhere if vswhere.is_file() else None


def query_instances(*, requires_cpp: bool) -> list[dict]:
    """Every Visual Studio instance vswhere knows, of any product and prerelease included, as its JSON objects.

    With `requires_cpp`, only instances that carry the C++ tools.
    Empty when vswhere is missing, fails, or answers with something other than a JSON list.
    """
    vswhere = vswhere_path()
    if vswhere is None:
        return []
    argv = [str(vswhere), "-all", "-prerelease", "-products", "*", "-format", "json", "-utf8"]
    if requires_cpp:
        argv += ["-requires", *CPP_TOOLS_COMPONENTS, "-requiresAny"]
    result = subprocess.run(argv, capture_output=True, text=True, encoding="utf-8", errors="replace")
    if result.returncode != 0:
        return []
    try:
        instances = json.loads(result.stdout)
    except json.JSONDecodeError:
        return []
    if not isinstance(instances, list):
        return []
    return [i for i in instances if isinstance(i, dict) and i.get("installationPath")]


def _version_key(instance: dict) -> tuple[int, ...]:
    return tuple(int(p) for p in re.findall(r"\d+", str(instance.get("installationVersion", ""))))


def _preference(instance: dict) -> tuple[bool, tuple[int, ...]]:
    """Sort key, highest preferred: a release over a prerelease, then the newer version."""
    return (not instance.get("isPrerelease", False), _version_key(instance))


def latest_instance(instances: list[dict]) -> Path | None:
    """The newest complete release instance, or the newest complete prerelease where no release exists.

    `vswhere -latest` without `-prerelease` would never pick a prerelease, so a machine with only a preview installed got nothing.
    """
    complete = [i for i in instances if i.get("isComplete", True)]
    if not complete:
        return None
    return Path(max(complete, key=_preference)["installationPath"])


def instance_with_toolset(instances: list[dict], toolset: str) -> Path | None:
    """The preferred instance whose VC\\Tools\\MSVC holds a folder starting with `toolset`, so "14.51" selects "14.51.36231"."""
    for inst in sorted(instances, key=_preference, reverse=True):
        path = Path(inst["installationPath"])
        msvc_dir = path / "VC" / "Tools" / "MSVC"
        if msvc_dir.is_dir() and any(d.name.startswith(toolset) for d in msvc_dir.iterdir()):
            return path
    return None


def vsdevcmd_of(instance: Path) -> Path | None:
    candidate = instance / "Common7" / "Tools" / "VsDevCmd.bat"
    return candidate if candidate.is_file() else None


def fallback_vsdevcmd_candidates() -> list[Path]:
    """Where VsDevCmd.bat lives in a default install of each supported version and edition, for when vswhere is unavailable.

    Build Tools install under Program Files (x86) and the IDE editions under Program Files, so both roots are searched for all of them.
    The roots come from the environment; a root it does not name is not guessed.
    """
    roots: list[Path] = []
    for var in ("ProgramW6432", "ProgramFiles", "ProgramFiles(x86)"):
        value = os.environ.get(var)
        if value and Path(value) not in roots:
            roots.append(Path(value))
    return [
        root / "Microsoft Visual Studio" / version / edition / "Common7" / "Tools" / "VsDevCmd.bat"
        for version in _FALLBACK_VERSIONS
        for edition in _FALLBACK_EDITIONS
        for root in roots
    ]


def find_vsdevcmd(toolset: str | None = None) -> Path | None:
    """VsDevCmd.bat of the instance to use: the one holding `toolset` when one is pinned, otherwise the latest.

    Only an unpinned lookup falls back to the default install paths, since a pinned toolset names one specific instance.
    """
    if toolset is not None:
        inst = instance_with_toolset(query_instances(requires_cpp=True), toolset)
        return vsdevcmd_of(inst) if inst is not None else None
    inst = latest_instance(query_instances(requires_cpp=True))
    if inst is not None and (found := vsdevcmd_of(inst)) is not None:
        return found
    return next((c for c in fallback_vsdevcmd_candidates() if c.is_file()), None)


# ---------------------------------------------------------------------------
# The developer environment and its Windows SDK
# ---------------------------------------------------------------------------

# vcvars' -arch spelling -> the architecture folder of the SDK's Lib\<version>\um.
_SDK_LIB_ARCH = {"x64": "x64", "amd64": "x64", "x86": "x86", "arm64": "arm64", "arm": "arm"}


def _env_get(env: Mapping[str, str], name: str) -> str:
    """`env[name]` matched without case, as Windows does: `set` prints a variable in whatever case first created it."""
    folded = name.casefold()
    return next((v for k, v in env.items() if k.casefold() == folded), "")


def windows_sdk_lib_dir(env: Mapping[str, str], arch: str) -> Path | None:
    """The Windows SDK's `um\\<arch>` directory on `env`'s LIB, when it holds kernel32.lib; None when `env` came without a Windows SDK.

    WindowsSdkDir must be set too.
    LIB entries may carry doubled separators, which vsdevcmd writes as it joins paths.
    """
    if not _env_get(env, "WindowsSdkDir"):
        return None
    lib_arch = _SDK_LIB_ARCH.get(arch.lower(), arch.lower())
    for entry in _env_get(env, "LIB").split(";"):
        parts = [p.lower() for p in re.split(r"[\\/]+", entry.strip()) if p]
        if parts[-2:] == ["um", lib_arch] and (Path(entry.strip()) / "kernel32.lib").is_file():
            return Path(entry.strip())
    return None


def capture_vsdevcmd_env(vsdevcmd: Path, args: str, *, debug: bool = False) -> dict[str, str] | None:
    """The environment `VsDevCmd.bat <args>` leaves behind, or None when it fails.

    With `debug`, vsdevcmd runs with VSCMD_DEBUG=3, its output discarded, and that variable is kept out of the result.
    """
    env = dict(os.environ, VSCMD_DEBUG="3") if debug else None
    result = subprocess.run(
        f'cmd /c "call "{vsdevcmd}" {args} >nul 2>&1 && set"',
        capture_output=True, text=True, errors="replace", shell=True, env=env,  # `set` writes in the console's code page
    )
    if result.returncode != 0:
        return None
    captured: dict[str, str] = {}
    for line in result.stdout.splitlines():
        if "=" in line:
            k, _, v = line.partition("=")
            captured[k] = v
    if debug and "VSCMD_DEBUG" not in os.environ:
        captured.pop("VSCMD_DEBUG", None)
    return captured


def _is_vs_llvm_dir(entry: str) -> bool:
    """Whether a PATH entry is a Visual Studio instance's own LLVM, its "C++ Clang tools" component under VC\\Tools\\Llvm."""
    parts = [p.casefold() for p in re.split(r"[\\/]+", entry.strip()) if p]
    return any(parts[i : i + 3] == ["vc", "tools", "llvm"] for i in range(len(parts) - 2))


def keep_ambient_clang_first(parent: Mapping[str, str], env: dict[str, str]) -> dict[str, str]:
    """`env` with the VC\\Tools\\Llvm entries vsdevcmd added moved to the end of PATH, when `parent`'s PATH already finds a clang-cl.

    vsdevcmd prepends the Build Tools' clang-cl, which can be older than an LLVM installed beside it and crash where that one compiles.
    The clang-cl a user put on PATH wins, as it did before dev.py entered vsdevcmd; the Build Tools' stays as the fallback.
    """
    parent_path = _env_get(parent, "PATH")
    if shutil.which("clang-cl", path=parent_path) is None:
        return env
    name = next((k for k in env if k.casefold() == "path"), "PATH")
    ambient = {e.strip().casefold() for e in parent_path.split(os.pathsep)}
    entries = env.get(name, "").split(os.pathsep)
    moved = [e for e in entries if _is_vs_llvm_dir(e) and e.strip().casefold() not in ambient]
    if moved:
        env = dict(env)
        env[name] = os.pathsep.join([e for e in entries if e not in moved] + moved)
    return env


def load_developer_env(vsdevcmd: Path, args: str, arch: str) -> dict[str, str] | None:
    """The developer environment of `vsdevcmd`, checked to hold a Windows SDK; None when vsdevcmd itself fails.

    Raises MsvcEnvError when vsdevcmd succeeds but no Windows SDK came with it, since every link would then fail on kernel32.lib.
    """
    env = capture_vsdevcmd_env(vsdevcmd, args)
    if env is None or windows_sdk_lib_dir(env, arch) is not None:
        return env
    # vsdevcmd's quiet SDK detection (winsdk.bat's :GetWin10SdkDir, which silences its helper) can miss an installed SDK that its
    # VSCMD_DEBUG=3 path, otherwise the same lookup, finds.
    retried = capture_vsdevcmd_env(vsdevcmd, args, debug=True)
    if retried is not None and windows_sdk_lib_dir(retried, arch) is not None:
        return retried
    raise MsvcEnvError(
        f"no Windows SDK in the developer environment of {vsdevcmd} ({args.strip()}): "
        f"WindowsSdkDir is unset or LIB holds no SDK um\\{_SDK_LIB_ARCH.get(arch.lower(), arch)} directory with kernel32.lib, "
        "so linking would fail on kernel32.lib.\n"
        "Install the Windows SDK, or repair it, through the Visual Studio Installer."
    )


# ---------------------------------------------------------------------------
# The developer environment, cached across runs
# ---------------------------------------------------------------------------

# Bumped whenever an entry's shape changes, so a file an older driver wrote is captured again rather than misread.
_CACHE_VERSION = 1


def default_env_cache_file() -> Path:
    """Where developer environments are cached: one file per user, shared by every checkout, since what it holds depends on the machine alone."""
    root = os.environ.get("LOCALAPPDATA")
    return (Path(root) if root else Path.home() / ".cache") / "shaped-core" / "dev" / "msvc-env.json"


def environment_delta(parent: Mapping[str, str], captured: Mapping[str, str]) -> dict[str, list[str]]:
    """What vsdevcmd did to `parent` to leave `captured`, one operation per variable it touched, named in captured's case.

    `["wrap", before, after]` puts text around the variable's own value, as vsdevcmd prepends to PATH, INCLUDE and LIB.
    `["copy", "PATH"]` takes the PATH it started from, as `__VSCMD_PREINIT_PATH` does.
    `["set", value]` and `["unset"]` are the rest.
    """
    folded = {k.casefold(): v for k, v in parent.items()}
    path = folded.get("path", "")
    delta: dict[str, list[str]] = {}
    for k, v in captured.items():
        old = folded.get(k.casefold())
        if old == v:
            continue
        if old and old in v:
            before, _, after = v.partition(old)
            delta[k] = ["wrap", before, after]
        elif path and v == path:
            delta[k] = ["copy", "PATH"]
        else:
            delta[k] = ["set", v]
    kept = {k.casefold() for k in captured}
    for k in parent:
        if k.casefold() not in kept:
            delta[k] = ["unset"]
    return delta


def apply_environment_delta(parent: Mapping[str, str], delta: Mapping[str, list[str]]) -> dict[str, str]:
    """`parent` with `delta` applied, every name matched without case, as Windows does."""
    env = dict(parent)
    names = {k.casefold(): k for k in env}
    for k, (op, *args) in delta.items():
        old = env.pop(names.pop(k.casefold(), k), None)
        if op == "wrap":
            env[k] = args[0] + (old or "") + args[1]
        elif op == "copy":
            env[k] = _env_get(parent, args[0])
        elif op == "set":
            env[k] = args[0]
        if k in env:
            names[k.casefold()] = k
    return env


def _ambient_inputs(parent: Mapping[str, str], delta: Mapping[str, list[str]]) -> dict[str, str]:
    """The ambient values a delta rests on: those of the variables it sets outright or removes.

    A wrapped variable is not among them, since the delta wraps whatever value it has.
    """
    return {k.casefold(): _env_get(parent, k) for k, (op, *_) in delta.items() if op in ("set", "unset")}


def _install_stamps(vsdevcmd: Path, env: Mapping[str, str]) -> dict[str, str]:
    """What changes when the install does: vsdevcmd itself, the instance's default toolset and its toolsets, and the SDK versions.

    vsdevcmd picks the newest of each, so one installed beside the captured one changes its answer while the captured one still exists.
    """

    def listing(d: Path) -> str:
        try:
            return ";".join(sorted(p.name for p in d.iterdir()))
        except OSError:
            return ""

    def text(p: Path) -> str:
        try:
            return p.read_text(encoding="utf-8", errors="replace").strip()
        except OSError:
            return ""

    try:
        vsdevcmd_mtime = str(vsdevcmd.stat().st_mtime_ns)
    except OSError:
        vsdevcmd_mtime = ""
    install = vsdevcmd.parents[2]
    sdk = _env_get(env, "WindowsSdkDir")
    return {
        "vsdevcmd": vsdevcmd_mtime,
        "default_toolset": text(install / "VC" / "Auxiliary" / "Build" / "Microsoft.VCToolsVersion.default.txt"),
        "toolsets": listing(install / "VC" / "Tools" / "MSVC"),
        "sdk_versions": listing(Path(sdk) / "Include") if sdk else "",
    }


def _read_cache(cache_file: Path) -> dict:
    try:
        data = json.loads(cache_file.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return {}
    if not isinstance(data, dict) or data.get("version") != _CACHE_VERSION or not isinstance(data.get("entries"), dict):
        return {}
    return data["entries"]


def _write_cache(cache_file: Path, entries: dict) -> None:
    """Replaces the file whole, so a concurrent reader sees the old one or the new one; a failure only costs the next run a capture."""
    try:
        cache_file.parent.mkdir(parents=True, exist_ok=True)
        tmp = cache_file.with_name(f"{cache_file.name}.{os.getpid()}.tmp")
        tmp.write_text(json.dumps({"version": _CACHE_VERSION, "entries": entries}, indent=1), encoding="utf-8")
        os.replace(tmp, cache_file)
    except OSError:
        pass


def cached_developer_env(vsdevcmd: Path, args: str, arch: str, cache_file: Path) -> dict[str, str] | None:
    """`load_developer_env`, answered from `cache_file` while a capture of the same vsdevcmd and arguments still holds.

    vsdevcmd takes seconds, which every dev.py run would otherwise pay before its first step.
    The cache keeps what vsdevcmd changed, never a whole environment, and applies it over the current one.
    An entry holds while the install's stamps and the ambient values it rests on are unchanged, cl is on its PATH and the SDK's kernel32.lib exists.
    Otherwise vsdevcmd runs again and replaces the entry; a failed capture is never cached.
    """
    parent = dict(os.environ)
    key = f"{vsdevcmd}|{args}|{arch}"
    entries = _read_cache(cache_file)
    entry = entries.get(key)
    if isinstance(entry, dict):
        try:
            env = apply_environment_delta(parent, entry["delta"])
            if (
                entry["ambient"] == _ambient_inputs(parent, entry["delta"])
                and entry["stamps"] == _install_stamps(vsdevcmd, env)
                and shutil.which("cl", path=_env_get(env, "PATH")) is not None
                and windows_sdk_lib_dir(env, arch) is not None
            ):
                return keep_ambient_clang_first(parent, env)
        except (AttributeError, KeyError, TypeError, ValueError):  # an entry an older or broken write left
            pass

    env = load_developer_env(vsdevcmd, args, arch)
    if env is None:
        return None
    delta = environment_delta(parent, env)
    entries[key] = {"delta": delta, "ambient": _ambient_inputs(parent, delta), "stamps": _install_stamps(vsdevcmd, env)}
    _write_cache(cache_file, entries)
    return keep_ambient_clang_first(parent, env)
