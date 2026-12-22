"""Target discovery via the CMake File API (codemodel-v2).

An empty query file written before configure makes CMake emit a codemodel; after configure the reply describes every target, its type, and the real paths of its built artifacts.
That is generator-agnostic and needs no project-specific knowledge — no `bin/` assumption, no name globbing — which makes it the authoritative source for what got built and where.
"""

from __future__ import annotations

import json
import os
from collections.abc import Callable
from pathlib import Path

from ..core import profile
from ..core.models import RuntimeInputs, Target


class NotConfiguredError(Exception):
    """Raised when the File API reply is missing — i.e. configure hasn't run."""


_API_DIR = Path(".cmake") / "api" / "v1"
# Non-executable artifact suffixes we never want to treat as the runnable file.
_NON_EXE_SUFFIXES = {".pdb", ".ilk", ".lib", ".exp", ".manifest", ".dll.a"}


def write_query(build_dir: Path) -> None:
    """Request a codemodel-v2 reply on the next configure.

    The query is a marker file; its mere existence makes CMake write the reply.
    Safe to call repeatedly and before the build dir otherwise exists.
    """
    query_dir = build_dir / _API_DIR / "query"
    query_dir.mkdir(parents=True, exist_ok=True)
    (query_dir / "codemodel-v2").touch()


def _reply_dir(build_dir: Path) -> Path:
    return build_dir / _API_DIR / "reply"


def _read_json(path: Path) -> dict:
    """Parse one reply file, which may lie past Windows' 260-character path limit.

    A reply names each file after its target, so a build dir nested in a worktree crosses the limit by itself.
    The extended form of an absolute path, `\\\\?\\` in front, is exempt from the limit whether or not the machine enables long paths.
    """
    name = str(path.resolve())
    if os.name == "nt" and not name.startswith("\\\\?\\"):
        name = "\\\\?\\" + name
    with open(name, encoding="utf-8") as f:
        return json.load(f)


def _load_index(build_dir: Path) -> dict:
    reply_dir = _reply_dir(build_dir)
    indices = sorted(reply_dir.glob("index-*.json"))
    if not indices:
        raise NotConfiguredError(
            f"No CMake File API reply in {reply_dir}. Run configure first."
        )
    return _read_json(indices[-1])


def _codemodel_file(build_dir: Path, index: dict) -> Path:
    reply_dir = _reply_dir(build_dir)
    for obj in index.get("objects", []):
        if obj.get("kind") == "codemodel":
            return reply_dir / obj["jsonFile"]
    raise NotConfiguredError("CMake File API index has no codemodel object.")


def _pick_configuration(codemodel: dict, build_type: str) -> dict:
    configs = codemodel.get("configurations", [])
    if not configs:
        raise NotConfiguredError("CMake codemodel has no configurations.")
    if build_type:
        for cfg in configs:
            if cfg.get("name", "").lower() == build_type.lower():
                return cfg
    return configs[0]  # single-config generators have exactly one


def _primary_artifact(target_data: dict, build_dir: Path) -> Path | None:
    """Resolve the primary runnable/linkable artifact path, skipping side files."""
    artifacts = target_data.get("artifacts", [])
    paths = [a["path"] for a in artifacts if "path" in a]
    # Prefer an artifact whose suffix is not a known side file (.pdb/.lib/...).
    primary = next(
        (p for p in paths if Path(p).suffix.lower() not in _NON_EXE_SUFFIXES),
        paths[0] if paths else None,
    )
    if primary is None:
        return None
    p = Path(primary)
    return p if p.is_absolute() else (build_dir / p).resolve()


def load_target_models(build_dir: Path, build_type: str) -> dict[str, dict]:
    """Map each target name to its raw File API target JSON for the build.

    The authoritative per-target description: compile groups, link fragments, sources, artifacts.
    `discover_targets` is the summarized view on top of it, and a caller needing the full detail — flag inspection, say — takes the raw dict.
    First definition wins on a duplicate name, matching discovery.
    **A reply naming a file that is not there is NotConfiguredError**, which `Context.discover` answers with a fresh configure.
    A configure from another process swaps the set mid-read, so one reread from the newest index comes first.
    """
    try:
        return _load_target_models_once(build_dir, build_type)
    except FileNotFoundError:
        pass
    try:
        return _load_target_models_once(build_dir, build_type)
    except FileNotFoundError as e:
        raise NotConfiguredError(f"the CMake File API reply in {_reply_dir(build_dir)} is incomplete: {e.filename} is missing") from e


def _load_target_models_once(build_dir: Path, build_type: str) -> dict[str, dict]:
    index = _load_index(build_dir)
    codemodel_path = _codemodel_file(build_dir, index)
    codemodel = _read_json(codemodel_path)

    config = _pick_configuration(codemodel, build_type)
    reply_dir = _reply_dir(build_dir)

    models: dict[str, dict] = {}
    for ref in config.get("targets", []):
        # CMake may list a target with no file of its own (SDL3-shared has been one); there is nothing of it to read
        if not ref.get("jsonFile"):
            continue
        target_data = _read_json(reply_dir / ref["jsonFile"])
        name = target_data["name"]
        if name not in models:
            models[name] = target_data
    return models


def load_nexus_kinds(build_dir: Path) -> dict[str, tuple[str, ...]] | None:
    """What each nexus binary carries, from the manifest configure writes; None when there is none.

    The CMake File API reports no custom target property, so the kinds live in a file of their own —
    libs/base/nexus/cmake/NexusBinaries.cmake is the writer.
    """
    path = build_dir / "nexus-binaries.json"
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None
    return {name: tuple(kinds) for name, kinds in data.get("binaries", {}).items()}


def load_nexus_timeouts(build_dir: Path) -> dict[str, float]:
    """The timeouts nexus binaries declared, from the same manifest; empty when there is none."""
    try:
        data = json.loads((build_dir / "nexus-binaries.json").read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return {}
    return {name: float(secs) for name, secs in data.get("timeouts", {}).items()}


def load_runtime_inputs(build_dir: Path) -> RuntimeInputs | None:
    """What binaries read and start at run time, from the same manifest.

    None where the manifest predates either, which a caller treats as unknown rather than as none.
    """
    try:
        data = json.loads((build_dir / "nexus-binaries.json").read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None
    sources, starts = data.get("runtime_sources"), data.get("starts")
    if not isinstance(sources, list) or not isinstance(starts, dict):
        return None
    return RuntimeInputs(sources=tuple(sources), programs={name: tuple(map(Path, files)) for name, files in starts.items()})


def carries_tests(target: Target) -> bool:
    """A nexus binary with tests in it; by the `*-test` name only when the build predates the manifest."""
    if target.kind != "EXECUTABLE":
        return False
    if target.nexus_kinds is None:
        return target.name.endswith("-test")
    return "tests" in target.nexus_kinds


def carries_examples(target: Target) -> bool:
    """A nexus binary with examples in it; by the `*-example` name only when the build predates the manifest."""
    if target.kind != "EXECUTABLE":
        return False
    if target.nexus_kinds is None:
        return target.name.endswith("-example")
    return "examples" in target.nexus_kinds


def is_stub(target: Target) -> bool:
    """A stand-in for an example this build cannot make, which only says why: it answers no nexus query, so nothing probes or tests it."""
    return target.nexus_kinds is not None and "stub" in target.nexus_kinds


def is_tool(target: Target) -> bool:
    """A nexus binary that is also a program — apps or commands a user runs — whatever else it carries."""
    return target.nexus_kinds is not None and "tool" in target.nexus_kinds


def discover_targets(build_dir: Path, build_type: str) -> list[Target]:
    """Enumerate all CMake targets for the given build, with artifact paths and what each nexus binary carries."""
    with profile.span(build_dir.name, type="discover"):
        kinds = load_nexus_kinds(build_dir)
        timeouts = load_nexus_timeouts(build_dir)
        targets = [
            Target(
                name=name,
                kind=data.get("type", "UNKNOWN"),
                artifact=_primary_artifact(data, build_dir),
                nexus_kinds=None if kinds is None else kinds.get(name, ()),
                timeout_secs=timeouts.get(name),
            )
            for name, data in load_target_models(build_dir, build_type).items()
        ]
    targets.sort(key=lambda t: t.name)
    if kinds is not None:
        _refuse_unregistered_nexus_binaries(targets, build_dir, load_nexus_registered(build_dir))
    return targets


def load_nexus_registered(build_dir: Path) -> set[str]:
    """Every binary sc_nexus_binary registered, from the manifest's `paths`, which lists each one whatever kinds it kept.

    `binaries` is not that list: a test binary `all` does not build keeps no kinds there and is left out of it.
    """
    try:
        data = json.loads((build_dir / "nexus-binaries.json").read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return set()
    return set(data.get("binaries", {})) | set(data.get("paths", {}))


def _refuse_unregistered_nexus_binaries(targets: list[Target], build_dir: Path, registered: set[str]) -> None:
    """Stop when an executable named like a test or example binary was never registered with sc_nexus_binary.

    With a manifest, the name is a convention rather than the registration, so a binary that skipped
    sc_nexus_binary would otherwise build and pass while none of its tests run.
    A registered test binary `all` does not build carries no kinds, and is no such binary.
    """
    missing = [t.name for t in targets
               if t.kind == "EXECUTABLE" and t.name.endswith(("-test", "-example")) and not t.nexus_kinds
               and t.name not in registered]
    if missing:
        raise SystemExit(
            f"error: {', '.join(missing)} {'is' if len(missing) == 1 else 'are'} named like a nexus test or example "
            f"binary but missing from {build_dir / 'nexus-binaries.json'}, so dev.py would never run it.\n"
            f"Add `sc_nexus_binary(<target> KINDS tests)` (or `KINDS examples`) after its add_executable — "
            f"see libs/base/nexus/cmake/NexusBinaries.cmake.")


def executables(targets: list[Target]) -> list[Target]:
    """Filter to executable targets only."""
    return [t for t in targets if t.kind == "EXECUTABLE"]


def select_test_binaries(
    all_targets: list[Target],
    *,
    is_test: Callable[[Target], bool],
    wanted_names: list[str] | None = None,
    name_arg: str | None = None,
    target_label: object = None,
) -> tuple[list[str], str | None, str | None]:
    """Pick which test binaries to run and the optional test-name filter.

    Three modes, in order.
    `wanted_names` (from --target) selects matching test binaries, keeping `name_arg` as a test-name filter across them.
    A `name_arg` that names a test binary runs just that one.
    Otherwise `name_arg` is a name filter applied across every `is_test` binary.

    Returns `(binary_names, test_name, error)`, where `error` is a message string when nothing matched and None otherwise; the caller decides how to surface it.

    Both name lookups are restricted to `is_test` binaries.
    The repo also builds non-test executables under tools/, and running one as a test would just feed it `--junit-xml` and report the resulting usage error as a test failure.
    """
    test_targets = [t for t in all_targets if is_test(t)]

    if wanted_names is not None:
        wanted = set(wanted_names)
        names = [t.name for t in test_targets if t.name in wanted]
        if not names:
            return [], None, f"No test binary matches --target {target_label}"
        return names, name_arg, None

    if name_arg:
        named = next((t for t in test_targets if t.name == name_arg), None)
        if named is not None:
            return [named.name], None, None
        names = [t.name for t in test_targets]
        if not names:
            return [], None, "No test binaries found (expected '*-test' executables)"
        return names, name_arg, None

    names = [t.name for t in test_targets]
    if not names:
        return [], None, "No test binaries found (expected '*-test' executables)"
    return names, None, None
