"""Doctor: lightweight, read-only environment sanity checks.

Returns a list of (label, ok, detail) tuples, so the caller decides how to print and what exit code to use.
No side effects.
"""

from __future__ import annotations

import json
import os
import platform
import re
import shutil
import subprocess
from pathlib import Path

from . import clangd, graphics, jsruntime, known_issues, network
from .llvm_tools import find_tool, resolve_tool
from ..core.models import Preset
from ..core.visual_studio import MsvcEnvError
from ..core.process import (
    default_emsdk_root,
    emsdk_env,
    emsdk_toolchain_file,
    find_emsdk_root,
    installed_emsdk_version,
    msvc_env,
    pinned_emsdk_version,
)
from ..project.presets import PresetError, load_presets, resolve_cache_variable


def _parse_version(text: str) -> tuple[int, ...] | None:
    """Extract the first dotted version number (e.g. '3.27.7') from text."""
    m = re.search(r"(\d+)\.(\d+)(?:\.(\d+))?", text)
    if m is None:
        return None
    return tuple(int(g) for g in m.groups() if g is not None)


def required_cmake_version(root: Path) -> tuple[int, ...] | None:
    """The minimum CMake declared by the top-level CMakeLists.txt.

    Parsed from `cmake_minimum_required(VERSION X.Y[...])`, so doctor enforces exactly what configure will require with no second constant to keep in sync.
    """
    cml = root / "CMakeLists.txt"
    try:
        text = cml.read_text(encoding="utf-8")
    except OSError:
        return None
    m = re.search(r"cmake_minimum_required\s*\(\s*VERSION\s+([0-9.]+)", text, re.IGNORECASE)
    return _parse_version(m.group(1)) if m else None


def _cmake_check(root: Path) -> tuple[str, bool, str]:
    """Verify cmake is present and new enough to configure this project.

    Reporting cmake as merely 'found' is not enough: a too-old cmake fails configure with a cryptic 'CMake X required' error that a bare version check never surfaced.
    """
    exe = shutil.which("cmake")
    if exe is None:
        return ("cmake", False, "not found on PATH")
    try:
        out = subprocess.run(["cmake", "--version"], capture_output=True, text=True, timeout=15)
        first = out.stdout.splitlines()[0].strip() if out.stdout else exe
    except (OSError, subprocess.TimeoutExpired) as e:
        return ("cmake", False, f"failed to run ({e})")

    have = _parse_version(first)
    need = required_cmake_version(root)
    if have is not None and need is not None and have < need:
        need_str = ".".join(str(p) for p in need)
        return (
            "cmake",
            False,
            f"{first} too old - this project needs >= {need_str}; upgrade CMake (docs/requirements.md)",
        )
    return ("cmake", True, first)


def _pick_sample_source(entries: list[dict]) -> Path | None:
    """Pick a representative first-party TU for the clangd smoke test.

    Prefers a clean-core source over vendored or extern code such as mimalloc's static.c, whose clangd diagnostics are not ours to fix and must not drive the toolchain verdict.
    Falls back to any libs/ source, then to anything in the database.
    """
    files = [Path(e["file"]) for e in entries if "file" in e]

    def score(p: Path) -> int:
        s = p.as_posix().lower()
        if "/extern/" in s:
            return 3  # vendored — avoid
        if "/libs/base/clean-core/" in s and p.suffix == ".cc":
            return 0
        if "/libs/" in s and p.suffix == ".cc":
            return 1
        return 2

    files.sort(key=score)
    return files[0] if files else None


def _clangd_checks(root: Path) -> list[tuple[str, bool, str]]:
    """Check that clangd is installed and can parse the project.

    Verifies, in order: clangd is found, the published build/compile_commands.json exists — what the editor's clangd reads — and clangd can `--check` a real file from it cleanly.
    That last step is what catches a missing or stale database, which silently breaks IDE code intelligence.
    """
    clangd_bin = clangd.find_clangd()
    if clangd_bin is None:
        return [("clangd", False, "not found on PATH (needed for IDE code intelligence)")]

    ver = clangd.version(clangd_bin) or clangd_bin
    checks: list[tuple[str, bool, str]] = [("clangd", True, ver)]

    cc_file = root / "build" / "compile_commands.json"
    if not cc_file.is_file():
        checks.append(
            ("clangd database", False, "build/compile_commands.json missing - run: uv run dev.py configure")
        )
        return checks
    checks.append(("clangd database", True, "build/compile_commands.json"))

    # Pick a real file from the database and confirm clangd parses it cleanly.
    try:
        entries = json.loads(cc_file.read_text(encoding="utf-8"))
        sample = _pick_sample_source(entries)
    except (OSError, ValueError, KeyError, IndexError):
        sample = None
    if sample is None or not sample.is_file():
        checks.append(("clangd check", False, "could not pick a sample file from the database"))
        return checks

    # Let clangd discover the database exactly as the editor does, through .clangd and its upward search.
    # Forcing --compile-commands-dir would mask a broken .clangd.
    try:
        result = clangd.check_file(clangd_bin, sample, timeout=60)
    except (OSError, subprocess.TimeoutExpired) as e:
        checks.append(("clangd check", False, f"failed to run clangd --check ({e})"))
        return checks

    rel = sample.name
    if not result.found_database:
        checks.append(
            ("clangd check", False, f"clangd did not discover the database for {rel} - check .clangd CompilationDatabase")
        )
    elif result.ok:
        checks.append(("clangd check", True, f"{rel} parses cleanly ({len(result.warnings)} warning(s))"))
    else:
        checks.append(
            ("clangd check", False, f"{len(result.errors)} error(s) in {rel} - debug: uv run dev.py diagnose clangd <file>")
        )
    return checks


def _tool_version(name: str) -> tuple[bool, str]:
    exe = shutil.which(name)
    if exe is None:
        return False, "not found on PATH"
    try:
        out = subprocess.run([name, "--version"], capture_output=True, text=True, timeout=15)
        first = out.stdout.splitlines()[0] if out.stdout else exe
        return True, first.strip()
    except (OSError, subprocess.TimeoutExpired) as e:
        return False, f"failed to run ({e})"


def _exe_version(exe: str) -> tuple[bool, str]:
    """`--version` banner for a compiler given by name OR absolute path, unlike _tool_version, which only resolves PATH names."""
    if not (Path(exe).is_file() or shutil.which(exe)):
        return False, f"not found: {exe}"
    try:
        out = subprocess.run([exe, "--version"], capture_output=True, text=True, timeout=15)
        first = out.stdout.splitlines()[0].strip() if out.stdout else exe
        return True, f"{first}  [{exe}]"
    except (OSError, subprocess.TimeoutExpired) as e:
        return False, f"failed to run {exe} ({e})"


def resolve_cxx(root: Path, preset: Preset) -> tuple[str | None, str | None]:
    """The C++ compiler `preset` (plus any pinned --toolset) configures, as (path, error).

    Resolves exactly what configure will use, in configure's own order: a --toolset-pinned binary, the preset's
    CMAKE_CXX_COMPILER cache variable, then a bare PATH probe.
    Returns (None, reason) when it cannot be resolved, and (None, None) for MSVC, whose compiler is reached through an
    environment rather than a path — a caller wanting to *run* the compiler has nothing to run there.
    """
    from . import toolset as ts

    if preset.family == "msvc":
        return (None, None)

    cxx: str | None = None
    if preset.toolset:
        try:
            cxx = ts.compiler_defines(preset, root).get("CMAKE_CXX_COMPILER")
        except ts.ToolsetError as e:
            return (None, str(e))
    if cxx is None:
        cxx = resolve_cache_variable(root, preset.configure_preset, "CMAKE_CXX_COMPILER")
    if cxx is None:
        cxx = shutil.which("clang++") or shutil.which("g++")
    if cxx is None:
        return (None, "no C++ compiler resolved for this preset")
    return (cxx, None)


def _compiler_check(root: Path, preset: Preset, cxx: str | None, error: str | None) -> tuple[str, bool, str]:
    """Report the compiler `preset` resolved to, or why it did not resolve.

    So a missing or wrong toolchain shows up here rather than as a confusing configure failure.
    The report reflects the build compiler, not whatever bare clang++/g++ happens to sit on PATH.
    """
    from . import toolset as ts

    if preset.family == "msvc":
        # A pinned toolset must resolve to a real VS install.
        # An ambient cl or clang-cl on PATH must not mask its absence, which is the silent fall-through --toolset exists to prevent.
        if preset.toolset and not ("/" in preset.toolset or "\\" in preset.toolset):
            inst = ts.find_msvc_instance(preset.toolset)
            if inst is None:
                return ("compiler", False, f"MSVC toolset {preset.toolset} not found in any VS install")
            return ("compiler", True, f"MSVC toolset {preset.toolset}  [{inst}]")
        try:
            env = msvc_env(preset.toolset, preset.arch)
        except MsvcEnvError as e:
            return ("compiler", False, str(e))
        ok = env is not None or shutil.which("cl") is not None or shutil.which("clang-cl") is not None
        return ("compiler", ok, "MSVC env reachable" if ok else "no MSVC/clang-cl compiler found")

    if cxx is None:
        return ("compiler", False, error or "no C++ compiler resolved for this preset")
    ok, detail = _exe_version(cxx)
    return ("compiler", ok, detail)


def _driver_sysroot(cxx: str) -> str | None:
    """The SDK `cxx` would compile against with no -isysroot of ours: the last -isysroot in its `-###` output, as tools/cmake/MacosSdk.cmake reads it."""
    try:
        out = subprocess.run([cxx, "-###", "-x", "c++", "-c", "/dev/null"], capture_output=True, text=True, timeout=15)
    except (OSError, subprocess.TimeoutExpired):
        return None
    found = re.findall(r'"-isysroot" "([^"]+)"', out.stderr)
    return found[-1] if out.returncode == 0 and found else None


def _macos_sdk_check(preset: Preset | None, cxx: str | None) -> tuple[str, bool | str, str] | None:
    """Whether the preset's build directory is still on the SDK the compiler would pick now.

    configure records the SDK it put on the command line as SC_MACOS_SDK.
    An OS update moves the compiler's own choice without touching the build, so a mismatch is a warning, never a failure: the build stays consistent until someone reconfigures.
    """
    if platform.system() != "Darwin" or preset is None or cxx is None:
        return None
    try:
        lines = (preset.build_dir / "CMakeCache.txt").read_text(encoding="utf-8", errors="replace").splitlines()
    except OSError:
        return None
    configured = next((ln.partition("=")[2].strip() for ln in lines if ln.startswith("SC_MACOS_SDK:")), None)
    if not configured:
        return None
    now = _driver_sysroot(cxx)
    if now is None or now == configured:
        return ("macOS SDK", True, configured)
    return ("macOS SDK", known_issues.WARN,
            f"{preset.build_dir} was configured against {configured}, and the compiler now picks {now} - "
            f"reconfigure to move to it, which rebuilds everything")


def _available_compilers_checks() -> list[tuple[str, bool | None, str]]:
    """Every C++ compiler this machine offers, one advisory row per family: MSVC toolsets per VS install, clang, gcc.

    The `compiler` row above answers for the preset; these answer what else `--preset` or `--toolset` could reach.
    A family that is absent is advisory rather than a failure, since no single machine is expected to carry all three.
    """
    from . import toolset as ts

    try:
        data = ts.list_toolsets()
    except Exception as e:  # noqa: BLE001 - discovery is best-effort, and doctor must not crash on it
        return [("compilers", None, f"could not enumerate ({e})")]

    rows: list[tuple[str, bool | None, str]] = []
    if platform.system() == "Windows":
        installs = [i for i in data.get("msvc", []) if i.get("toolsets")]
        if installs:
            detail = "; ".join(
                f"{i['name']}{' (prerelease)' if i.get('prerelease') else ''}: {', '.join(i['toolsets'])}"
                for i in installs
            )
            rows.append(("msvc toolsets", True, detail))
        else:
            rows.append(("msvc toolsets", None, "none found (Visual Studio with the C++ workload)"))

    for family in ("clang", "gcc"):
        entries = data.get(family, [])
        if not entries:
            rows.append((f"{family} compilers", None, "none found on PATH"))
            continue
        versions = []
        for e in entries:
            m = re.search(r"version\s+(\S+)", e.get("version") or "")
            versions.append(f"{e['name']} {m.group(1)}" if m else e["name"])
        rows.append((f"{family} compilers", True, ", ".join(versions)))
    return rows


def _coverage_tool_check(
    label: str, name: str, env_var: str, build_dir: Path | None
) -> tuple[str, bool, str]:
    """Check an llvm-* coverage tool, resolved exactly as `dev.py coverage` does.

    Looks on PATH and via `env_var`, then beside the configured compiler, where clang-cl ships them on Windows.
    Reports the version line, so a mismatch with the compiler — which silently corrupts `llvm-cov` mapping — is visible.
    """
    resolved = resolve_tool(name, env_var, build_dir) if build_dir else find_tool(name, env_var)
    if resolved is None:
        return (label, False,
                f"not found (needed for `dev.py coverage` / `dev.py pgo`; install LLVM or set {env_var})")
    try:
        out = subprocess.run([resolved, "--version"], capture_output=True, text=True, timeout=15)
        ver = next((ln.strip() for ln in out.stdout.splitlines() if "version" in ln.lower()), resolved)
        return (label, True, ver)
    except (OSError, subprocess.TimeoutExpired) as e:
        return (label, False, f"failed to run ({e})")


def _emscripten_checks(emsdk_path: str | None) -> list[tuple[str, bool | None, str]]:
    """Validate the Emscripten/emsdk toolchain used by the wasm-emscripten-* presets.

    Emscripten is an optional (Tier 2) target, so this stays advisory.
    With nothing signalling intent to use it — no --emsdk-path, no SC_EMSDK_PATH or EMSDK, no emcc on PATH, nothing in the default place — it reports a single passing "not configured" line.
    That is so it never fails a native-only developer's doctor run.
    Once any of those signals is present it validates strictly: emsdk located, at the pinned version, emcc runnable, toolchain file present, emsdk's node reachable.
    """
    intent = bool(emsdk_path) or bool(os.environ.get("SC_EMSDK_PATH")) \
        or bool(os.environ.get("EMSDK")) or shutil.which("emcc") is not None or default_emsdk_root().is_dir()
    if not intent:
        return [("emscripten", None,
                 "not configured (optional) - `uv run dev.py install emsdk` for the WASM presets")]

    root = find_emsdk_root(emsdk_path)
    if root is None:
        return [("emscripten", False,
                 "emsdk requested but not located - check --emsdk-path / SC_EMSDK_PATH / EMSDK "
                 "(expected an emsdk dir with emsdk_env)")]

    checks: list[tuple[str, bool | None, str]] = [("emsdk", True, str(root))]

    pinned = pinned_emsdk_version()
    installed = installed_emsdk_version(root)
    checks.append(
        ("emscripten version", installed == pinned,
         pinned if installed == pinned
         else f"{installed or 'none'} activated, tools/emsdk.version pins {pinned} - run: uv run dev.py install emsdk")
    )

    toolchain = emsdk_toolchain_file(root)
    checks.append(
        ("emsdk toolchain", toolchain.is_file(),
         str(toolchain) if toolchain.is_file() else f"missing {toolchain} - run: uv run dev.py install emsdk")
    )

    # Resolve emcc and node through the emsdk environment rather than the ambient PATH, so an un-activated but present emsdk still validates green.
    env = emsdk_env(emsdk_path)
    search_path = env.get("PATH") if env else None
    for tool, hint in (("emcc", "uv run dev.py install emsdk"), ("node", "bundled with emsdk")):
        exe = shutil.which(tool, path=search_path)
        if exe is None:
            checks.append((f"emscripten {tool}", False, f"not reachable via emsdk env ({hint})"))
            continue
        try:
            out = subprocess.run([exe, "--version"], capture_output=True, text=True, timeout=30)
            first = out.stdout.splitlines()[0].strip() if out.stdout else exe
            checks.append((f"emscripten {tool}", True, first))
        except (OSError, subprocess.TimeoutExpired) as e:
            checks.append((f"emscripten {tool}", False, f"failed to run ({e})"))

    return checks


def _deno_check() -> tuple[str, bool | None, str]:
    """Report the deno `--runtime deno` would launch, and whether it is the pinned one.

    Advisory either way: node is the default runtime, and a deno on PATH at another version still runs artifacts.
    """
    label = "deno (--runtime deno)"
    pinned = jsruntime.pinned_deno_version()
    rt = jsruntime.resolve(kind="deno")
    if rt is None:
        return (label, None, f"not installed (optional) - `uv run dev.py install deno` for {pinned}")
    found = jsruntime.deno_version_number(rt.version)
    if found == pinned:
        return (label, True, f"{found} at {rt.exe}")
    return (label, None, f"{found or 'unknown version'} at {rt.exe}, tools/deno.version pins {pinned} - run: uv run dev.py install deno")


def _windows_pmu_check() -> tuple[str, bool | None, str]:
    """Report whether non-admin PMU profiling (nexus/bench hardware counters) is set up on Windows.

    tools/setup-pmu-access.ps1 grants these together: Performance Log Users and Performance Monitor Users membership, SeSystemProfilePrivilege, and ETW session-GUID ACLs.
    The ACLs live under an admin-only registry key we cannot read here, but the script grants them all at once.
    So the groups and privilege in the current token are a faithful proxy for "the setup ran".
    Performance Monitor Users came later, for registering the PMU events the HAL lacks; a setup from before it still reads counters, only not the AMD cache misses.
    PMU counters are optional, since baseline timing and cycles work without them, so a missing setup is advisory (SKIP) rather than a hard failure.
    """
    label = "PMU profiling (nexus/bench)"
    # By path: under Git Bash, MSYS's own whoami comes first on PATH and knows no /groups.
    whoami = os.path.join(os.environ.get("SystemRoot", r"C:\Windows"), "System32", "whoami.exe")
    # Group names are localized and printed in the console code page; only the ASCII SIDs are read, so undecodable bytes are replaced.
    try:
        groups = subprocess.run([whoami, "/groups", "/fo", "csv", "/nh"],
                                capture_output=True, text=True, errors="replace", timeout=15).stdout or ""
        priv = subprocess.run([whoami, "/priv", "/fo", "csv", "/nh"],
                              capture_output=True, text=True, errors="replace", timeout=15).stdout or ""
    except (OSError, subprocess.TimeoutExpired) as e:
        return (label, None, f"could not query the process token ({e})")

    has_group = "S-1-5-32-559" in groups  # Performance Log Users (well-known, language-independent SID)
    has_monitor_group = "S-1-5-32-558" in groups  # Performance Monitor Users
    has_priv = "SeSystemProfilePrivilege" in priv
    if has_group and has_monitor_group and has_priv:
        return (label, True,
                "non-admin hardware counters configured (Performance Log and Monitor Users + SeSystemProfilePrivilege)")

    missing = []
    if not has_group:
        missing.append("Performance Log Users membership")
    if not has_monitor_group:
        missing.append("Performance Monitor Users membership")
    if not has_priv:
        missing.append("SeSystemProfilePrivilege")
    return (label, None,
            f"not set up ({' and '.join(missing)} missing) — run tools/setup-pmu-access.ps1 elevated, then "
            f"sign out and back in (see docs/guides/profiling.md). Baseline timing/cycles work without it.")


def doctor(
    root: Path, preset: Preset | None = None, emsdk_path: str | None = None
) -> list[tuple[str, bool | None | str, str]]:
    """Run sanity checks and return (label, ok, detail) for each.

    `ok` is True (pass), False (fail), or None for an advisory check that neither passes nor fails — an optional toolchain that simply is not configured.
    `preset`, resolved and carrying any pinned `.toolset`, drives the compiler check so it reports the toolchain the build will actually use.
    When None, the compiler check falls back to a generic PATH probe.
    """
    checks: list[tuple[str, bool | None | str, str]] = []

    checks.append(_cmake_check(root))

    ok, detail = _tool_version("ninja")
    checks.append(("ninja", ok, detail))

    # Resolved once: the compiler line reports it, and the graphics header probes run through it, so both describe the
    # same toolchain configure will use — which is the whole answer on a machine whose headers live in a sysroot.
    cxx, cxx_error = resolve_cxx(root, preset) if preset is not None else (None, None)

    if preset is not None:
        # Emscripten's real compiler is emcc, validated by _emscripten_checks below.
        # Skip the native compiler line for it, so it does not misreport a host clang++/g++.
        if preset.family != "emscripten":
            checks.append(_compiler_check(root, preset, cxx, cxx_error))
            sdk = _macos_sdk_check(preset, cxx)
            if sdk is not None:
                checks.append(sdk)
    elif platform.system() == "Windows":
        try:
            env = msvc_env()
        except MsvcEnvError as e:
            checks.append(("compiler", False, str(e)))
        else:
            # None means either cl.exe already on PATH (fine) or not found.
            compiler_ok = env is not None or shutil.which("cl") is not None or shutil.which("clang-cl") is not None
            checks.append(("compiler", compiler_ok,
                           "MSVC env reachable" if compiler_ok else "no MSVC/clang-cl compiler found"))
    else:
        cxx = shutil.which("clang++") or shutil.which("g++")
        checks.append(("compiler", cxx is not None, cxx or "no clang++/g++ on PATH"))

    checks.extend(_available_compilers_checks())

    cov_build_dir: Path | None = None
    try:
        presets = load_presets(root)
        checks.append(("presets parse", True, f"{len(presets)} build preset(s)"))
        if preset is not None:
            checks.append(("preset", True, f"{preset.name}" + (f" --toolset {preset.toolset}" if preset.toolset else "")))
        # Any configured build dir lets the llvm tools be resolved beside the compiler, matching how `dev.py coverage` finds them.
        cov_build_dir = next(
            (p.build_dir for p in presets if (p.build_dir / "CMakeCache.txt").is_file()), None
        )
    except PresetError as e:
        checks.append(("presets parse", False, str(e)))

    # LLVM toolchain (llvm-profdata / llvm-cov), needed for `dev.py coverage` and `dev.py pgo`.
    checks.append(_coverage_tool_check("llvm-profdata", "llvm-profdata", "LLVM_PROFDATA", cov_build_dir))
    checks.append(_coverage_tool_check("llvm-cov", "llvm-cov", "LLVM_COV", cov_build_dir))

    # Emscripten/WASM toolchain (optional; advisory unless emsdk is signalled).
    checks.extend(_emscripten_checks(emsdk_path))
    checks.append(_deno_check())

    # The graphics environment the sg backends, sr::window and the shader library need — advisory throughout.
    checks.extend(graphics.checks(root, cxx))

    # The networking environment cnet's TLS and HTTP backends resolve to — advisory throughout, for the same reason.
    checks.extend(network.checks(preset is not None and preset.family == "emscripten"))

    # What this machine carries that we already know misbehaves under our code — a warning, never a failure.
    checks.extend(known_issues.doctor_rows())

    checks.extend(_clangd_checks(root))

    if platform.system() == "Windows":
        checks.append(_windows_pmu_check())

    return checks
