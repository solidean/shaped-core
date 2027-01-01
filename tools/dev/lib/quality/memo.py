"""A cache of `check` verdicts, keyed on content rather than on git history.

Selection answers "could this change affect this gate"; the memo answers "has this gate already passed on exactly these inputs".
A gate whose key is one of those it passed with lately is skipped, and the run says so.
Several are kept, as a merge, a run over the change without it and a look at an older state each have their own.

A watched gate's key is the blob id of every tracked file its globs match, with a dirty or untracked file hashed from disk instead, plus a stamp naming the tool that runs it.
A test binary's key is the hash of its artifact, which already folds in every source it compiled from, plus the preset,
plus the ids of every file under the directories binaries read at run time, shader sources above all, which no artifact's bytes see.
The executables of the build it starts are hashed too, those its `sc_nexus_binary` names with STARTS.
Where these are unknown, a build configured before the manifest listed them, a test is never memoized.
An environment stamp is part of it too, the platform and the GPU driver, because a driver update is exactly the change git never sees.

Never memoized: an `always` gate, whose inputs are the whole tree, and a thorough trigger, which is a decision about this change.
`--all` and a gate named on the command line bypass the cache, so a deliberate full run stays full.

The cache lives under `build/`, and deleting it can never affect correctness: a miss is a run.
"""

from __future__ import annotations

import hashlib
import json
import os
import platform
import shutil
import subprocess
from collections.abc import Callable, Iterable, Mapping
from pathlib import Path

from ..core import git_files, profile
from ..core.models import RuntimeInputs
from .watch import Watch

_VERSION = 1

# The mode of a submodule in the index.
_GITLINK = "160000"

# How many passes of a gate, and of a test binary on a preset, are remembered.
_KEPT = 20


def _sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def _git(root: Path, args: list[str]) -> str | None:
    try:
        out = subprocess.run(["git", *args], cwd=str(root), capture_output=True, text=True,
                             encoding="utf-8", errors="replace", timeout=60)
    except (OSError, subprocess.TimeoutExpired):
        return None
    return out.stdout if out.returncode == 0 else None


def file_ids(root: Path) -> dict[str, str] | None:
    """Every file in the working tree as repo-relative POSIX path -> content id; None when git cannot answer.

    A clean tracked file carries its blob id straight from the index, one git call for the whole tree.
    A dirty or untracked file is hashed from disk, and a deleted one is left out.
    Which those are is known from the look that `git_files.held()` shares.
    """
    with profile.span("file ids", type="git"):
        listed = _git(root, ["ls-files", "-s", "-z"])
        if listed is None:
            return None
        try:
            differing = {*git_files.uncommitted(root), *git_files.untracked(root)}
        except (OSError, subprocess.SubprocessError):
            return None
    ids: dict[str, str] = {}
    submodules: list[str] = []
    for entry in listed.split("\0"):
        if not entry:
            continue
        # "<mode> <blob> <stage>\t<path>"
        meta, _, path = entry.partition("\t")
        parts = meta.split()
        if len(parts) >= 2 and path:
            ids[path] = parts[1]
            if parts[0] == _GITLINK and (root / path / ".git").exists():
                submodules.append(path)
    # The look says nothing of new files that a submodule has, and they are in its builds.
    try:
        differing.update(path for path in submodules if git_files.untracked(root / path))
    except (OSError, subprocess.SubprocessError):
        return None
    for path in sorted(differing):
        full = root / path
        if full.is_file():
            ids[path] = "disk:" + _sha256_file(full)
        elif path in ids and (full / ".git").exists():
            # A submodule that is moved or edited: what it has in it.
            within = file_ids(full)
            if within is None:
                return None
            ids[path] = "disk:" + hashlib.sha256("\n".join(f"{p}\0{i}" for p, i in sorted(within.items())).encode()).hexdigest()
        else:
            ids.pop(path, None)
    return ids


def environment_stamp(gpu_driver: str) -> str:
    """What a test's result depends on beyond its own bytes: the platform, and the GPU driver."""
    parts = [platform.platform(), platform.machine(), gpu_driver]
    return hashlib.sha256("\n".join(parts).encode()).hexdigest()[:16]


def gpu_driver_version() -> str | None:
    """The installed GPU driver version(s), best effort; None where no probe applies or one fails."""
    try:
        if os.name == "nt":
            out = subprocess.run(
                ["powershell", "-NoProfile", "-NonInteractive", "-Command",
                 "(Get-CimInstance Win32_VideoController | ForEach-Object { $_.Name + ' ' + $_.DriverVersion }) -join ';'"],
                capture_output=True, text=True, timeout=60)
            return out.stdout.strip() or None if out.returncode == 0 else None
        smi = shutil.which("nvidia-smi")
        if smi:
            out = subprocess.run([smi, "--query-gpu=driver_version", "--format=csv,noheader"],
                                 capture_output=True, text=True, timeout=60)
            return out.stdout.strip() or None if out.returncode == 0 else None
        nvidia = Path("/sys/module/nvidia/version")
        if nvidia.is_file():
            return nvidia.read_text(encoding="utf-8").strip() or None
    except (OSError, subprocess.SubprocessError):
        return None
    return None


class CheckMemo:
    """The verdict cache for one repo, loaded once per run and written after every pass."""

    def __init__(self, root: Path, path: Path, *, read: bool = True) -> None:
        self.root = root
        self.path = path
        self.read = read
        self._ids: dict[str, str] | None = None
        self._within: dict[str, dict[str, str] | None] = {}
        self._ordered: list[str] = []
        self._ids_loaded = False
        self._env: str | None = None
        self._data: dict = {"version": _VERSION, "gates": {}, "tests": {}}
        try:
            data = json.loads(path.read_text(encoding="utf-8"))
            if data.get("version") == _VERSION:
                self._data = data
        except (OSError, ValueError):
            pass

    # -- gates -------------------------------------------------------------

    def invalidate_files(self) -> None:
        """Forget the working tree's ids, after a fixer rewrote files."""
        self._ids_loaded = False
        self._ids = None
        self._within = {}

    def _file_ids(self) -> dict[str, str] | None:
        if not self._ids_loaded:
            self._ids = file_ids(self.root)
            self._ordered = sorted(self._ids or ())
            self._ids_loaded = True
        return self._ids

    def gate_key(self, name: str, watch: Watch | None, stamp: Callable[[], str] | None,
                 within: Mapping[str, Watch] | None = None) -> str | None:
        """The key for a watched gate, or None when it cannot be keyed and must run.

        A submodule in `within` counts by those of its files that are watched there, and any other by its commit.
        """
        if watch is None:
            return None
        ids = self._file_ids()
        if ids is None:
            return None
        h = hashlib.sha256()
        h.update(f"gate:{name}\n".encode())
        h.update(((stamp() if stamp else "") + "\n").encode())
        for path in watch.covered(self._ordered):
            if within is None or path not in within:
                h.update(f"{path}\0{ids[path]}\n".encode())
                continue
            if path not in self._within:
                self._within[path] = file_ids(self.root / path) if (self.root / path / ".git").exists() else None
            inner = self._within[path]
            if inner is None:
                return None
            for p in within[path].covered(sorted(inner)):
                h.update(f"{path}/{p}\0{inner[p]}\n".encode())
        return h.hexdigest()

    def gate_passed_before(self, name: str, key: str | None) -> bool:
        return self.read and key is not None and key in self._kept("gates", name)

    def record_gate(self, name: str, key: str | None) -> None:
        if key is None:
            return
        self._keep("gates", name, key)
        self._save()

    def forget_gate(self, name: str, key: str | None) -> None:
        """A failure says that a pass on the same inputs was by chance, and nothing of any other."""
        if key in self._kept("gates", name):
            self._data["gates"][name] = [k for k in self._kept("gates", name) if k != key]
            self._save()

    def _kept(self, kind: str, name: str) -> list[str]:
        """The keys that passed, the last first."""
        kept = self._data[kind].get(name, [])
        return [kept] if isinstance(kept, str) else kept

    def _keep(self, kind: str, name: str, key: str) -> None:
        self._data[kind][name] = [key, *(k for k in self._kept(kind, name) if k != key)][:_KEPT]

    # -- tests -------------------------------------------------------------

    def _environment(self) -> str:
        """The environment stamp, with the driver string remembered in the cache.

        The probe is a subprocess that can time out on a loaded machine, and an empty answer would change every test key without a driver changing.
        So a failed probe reuses the last answer, and only a probe that answers differently moves the stamp.
        """
        if self._env is None:
            with profile.span("environment stamp", type="probe"):
                driver = gpu_driver_version()
            if driver is None:
                driver = str(self._data.get("gpu_driver", ""))
            elif driver != self._data.get("gpu_driver"):
                self._data["gpu_driver"] = driver
                self._save()
            self._env = environment_stamp(driver)
        return self._env

    def test_key(self, preset_name: str, name: str, artifact: Path, inputs: RuntimeInputs | None) -> str | None:
        """The key for one test binary on one preset, or None when it cannot be keyed and must run:
        the artifact or a program it starts is not there to hash, or what it may read at run time is unknown or unlisted by git.
        """
        if not artifact.is_file() or inputs is None:
            return None
        programs = inputs.programs.get(name, ())
        if not all(p.is_file() for p in programs):
            return None
        ids = self._file_ids()
        if ids is None:
            return None
        h = hashlib.sha256()
        h.update(f"test:{preset_name}\n{self._environment()}\n".encode())
        h.update(_sha256_file(artifact).encode())
        for program in programs:
            h.update(f"starts:{program.name}\0{_sha256_file(program)}\n".encode())
        # what a binary reads at run time, which its bytes never change with; the root itself is every file
        prefixes = tuple(sorted({d.strip("/") + "/" if d.strip("/") else "" for d in inputs.sources}))
        for path in sorted(ids):
            if any(path.startswith(p) for p in prefixes):
                h.update(f"{path}\0{ids[path]}\n".encode())
        # An emscripten artifact is a .js beside its .wasm, and the code is in the .wasm.
        wasm = artifact.with_suffix(".wasm")
        if wasm.is_file():
            h.update(_sha256_file(wasm).encode())
        return h.hexdigest()

    def tests_passed_before(self, preset_name: str, artifacts: Iterable[tuple[str, Path]],
                            inputs: RuntimeInputs | None) -> set[str]:
        """The binaries among `artifacts` (name, path) whose current key is recorded as passed."""
        if not self.read:
            return set()
        done: set[str] = set()
        for name, artifact in artifacts:
            key = self.test_key(preset_name, name, artifact, inputs)
            if key is not None and key in self._kept("tests", f"{preset_name}/{name}"):
                done.add(name)
        return done

    def record_tests(self, preset_name: str, passed: Iterable[tuple[str, Path]], failed: Iterable[str],
                     inputs: RuntimeInputs | None) -> None:
        for name in failed:
            self._data["tests"].pop(f"{preset_name}/{name}", None)
        for name, artifact in passed:
            key = self.test_key(preset_name, name, artifact, inputs)
            if key is not None:
                self._keep("tests", f"{preset_name}/{name}", key)
        self._save()

    # -- storage -----------------------------------------------------------

    def _save(self) -> None:
        try:
            self.path.parent.mkdir(parents=True, exist_ok=True)
            tmp = self.path.with_suffix(".tmp")
            tmp.write_text(json.dumps(self._data, indent=1, sort_keys=True), encoding="utf-8")
            os.replace(tmp, self.path)
        except OSError:
            pass  # a cache that cannot be written is a cache that misses next time
