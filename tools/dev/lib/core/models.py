"""Plain data containers shared across the dev tooling.

Frozen dataclasses with no behavior, so a function's inputs and outputs are visible rather than hidden in a method.
"""

from __future__ import annotations

from collections.abc import Mapping
from dataclasses import dataclass, field
from pathlib import Path


@dataclass(frozen=True)
class Preset:
    """A buildable preset, resolved from CMakePresets.json.

    `build_dir` is where CMake configures into (build/<configure_preset>);
    artifact paths are discovered from the CMake File API rather than guessed,
    so there is deliberately no bin_dir here.
    """

    name: str  # build preset name (what `cmake --build --preset` takes)
    configure_preset: str
    build_dir: Path
    build_type: str  # CMAKE_BUILD_TYPE, e.g. "RelWithDebInfo"
    toolset: str | None = None  # pinned compiler version/path (--toolset); None = preset default
    example_backend: str | None = None  # SC_EXAMPLE_BACKEND (--example-backend); None = the cache's own default
    agility_preview: bool = False  # SC_AGILITY_PREVIEW=ON (--agility-preview); False = the cache's own default

    @property
    def family(self) -> str:
        """Compiler family, inferred from the configure-preset name.

        It is what decides how a pinned --toolset is applied, and toolchain/toolset.py owns that.
        'unknown' when the name does not say.
        """
        cp = self.configure_preset
        if "msvc" in cp:
            return "msvc"
        if "gcc" in cp:
            return "gcc"
        if "clang" in cp or "llvm" in cp:  # clang-cl on Windows; macos-arm-llvm uses Homebrew LLVM clang
            return "clang"
        if "emscripten" in cp:
            return "emscripten"
        return "unknown"

    @property
    def arch(self) -> str:
        """Target CPU architecture, inferred from the configure-preset name.

        Only matters for MSVC, where it picks the vcvars `-arch` so a native arm64 Windows build gets the arm64 toolchain instead of x64.
        'x64' unless the preset name says otherwise.
        """
        return "arm64" if "arm64" in self.configure_preset else "x64"

    @property
    def is_cross_compiling(self) -> bool:
        """Whether this preset builds for a machine other than the one building it, so its own binaries cannot run here.

        What that costs is a host tool: whatever the build runs, `sgl` for one, has to come from a native preset instead.
        Keyed off the preset naming, like `is_emscripten`.
        """
        cp = self.configure_preset
        return self.is_emscripten or cp.startswith("android-") or cp.startswith("ios-")

    @property
    def is_emscripten(self) -> bool:
        """Whether this preset cross-compiles to WebAssembly via Emscripten.

        Such presets need the emsdk environment: emcc on PATH to configure and build, node to run the resulting .js/.wasm test artifacts (see process.emsdk_env).
        Keyed off the preset naming, so no extra metadata has to be threaded through.
        """
        return "emscripten" in self.configure_preset or self.name.startswith("emscripten-")


@dataclass(frozen=True)
class Target:
    """A CMake target discovered via the File API."""

    name: str
    kind: str  # "EXECUTABLE", "STATIC_LIBRARY", ...
    artifact: Path | None  # absolute path to the primary built artifact, if any
    # What a nexus binary carries — "tests", "examples", "tool" — from the build's nexus-binaries.json.
    # None when the build has no manifest, which is a build configured before it existed; empty for a non-nexus target.
    nexus_kinds: tuple[str, ...] | None = None
    # How long a test run of it may take, from sc_nexus_binary's TIMEOUT; None for dev.py's default.
    timeout_secs: float | None = None


@dataclass(frozen=True)
class RuntimeInputs:
    """What test binaries depend on that their own bytes never show, from the build's nexus-binaries.json."""

    # The source-tree directories binaries read, relative to the source root; which of them a binary reads is not known.
    sources: tuple[str, ...] = ()
    # Per binary, the executables of the build its tests start (sc_nexus_binary's STARTS).
    programs: Mapping[str, tuple[Path, ...]] = field(default_factory=dict)


@dataclass(frozen=True)
class CompileGroup:
    """One set of compile flags shared by a subset of a target's sources.

    CMake emits a separate group per distinct flag-set, so more than one group means the target's translation units do not all compile the same way.
    `sources` lists the files this group covers, and `flags` are the raw fragment strings as CMake passes them.
    """

    language: str | None  # "CXX", "C", ...
    std: str | None  # language standard, e.g. "23"
    defines: list[str]
    includes: list[tuple[str, bool]]  # (path, is_system)
    flags: list[str]
    sources: list[str]


@dataclass(frozen=True)
class TargetFlags:
    """Resolved compile and link flags for a target, from the CMake File API.

    `compile_groups` holds one entry per distinct flag-set (see CompileGroup).
    Link info is empty for a target with no link step, since a static library is archived rather than linked.
    """

    name: str
    kind: str  # "EXECUTABLE", "STATIC_LIBRARY", ...
    compile_groups: list[CompileGroup]
    link_flags: list[str]
    link_libraries: list[str]


@dataclass(frozen=True)
class StepResult:
    """Outcome of a single captured subprocess step.

    `step_type` is the kind of step ("configure"/"build"/"test") and `name` the specific thing it acted on — a target, "all", or a test binary.
    Together they drive the banner and the log-file name.
    """

    step_type: str
    name: str
    command: list[str]
    returncode: int
    duration_s: float
    stdout_log: Path
    stderr_log: Path
    timed_out: bool = False

    @property
    def ok(self) -> bool:
        return self.returncode == 0 and not self.timed_out


@dataclass(frozen=True)
class TestSummary:
    """Parsed totals from a JUnit XML report.

    `assertions` is the total number of checks evaluated: the nexus runner emits it, and a synthesized single-case sidecar reports 0.
    """

    binary: str
    tests: int
    failures: int
    errors: int
    skipped: int
    time_s: float
    assertions: int = 0

    # What the run cost the machine, as nexus measures it around its tests; None where the runner did not say.
    # cpu_load is the house scale, in [0, 1] where 1 is every core busy.
    cpu_load: float | None = None
    cores_used: float | None = None
    peak_resident_bytes: int | None = None

    # The part of the run no --jobs could shorten: exclusive() and non-shared phases, plus the largest exclusion group.
    serial_s: float | None = None
    serial_group: str | None = None
    serial_group_s: float | None = None

    # Each skipped test as (name, reason), read off its <skipped message="…"/>.
    # A skip passes, so this is the only way a summary can tell a test that never ran from one that did.
    skip_reasons: tuple[tuple[str, str], ...] = ()
