"""Per-command execution context: project policy plus the shared resolver glue.

`Policy` is pure project data, declared in dev.py; `Context` adds the repo root and the helpers every command needs.
dev.py builds one and hands it to each command's `run(args, ctx)`, so a command never reaches back into dev.py.
docs/dev-py-driver.md is the line this seam defends.
"""

from __future__ import annotations

import argparse
import fnmatch
import os
import platform
import sys
from collections.abc import Callable
from dataclasses import dataclass
from pathlib import Path

from tools import dev
from tools.dev import console
from tools.dev.lib.core import disk_guard, memory_guard
from tools.dev.lib.pipeline import build_server
from tools.dev.lib.project.targets import carries_examples, carries_tests, is_stub, is_tool

from . import args as a


@dataclass(frozen=True)
class Generated:
    """Committed files a command of the project writes from others of the tree, as an overview of measurements."""

    # Repository-relative, with forward slashes; the command writes every one of them, and nothing else.
    paths: tuple[str, ...]
    # Run at the root.
    command: tuple[str, ...]


@dataclass(frozen=True)
class Policy:
    """Project policy: which presets each command uses, keyed by platform.system(), and where the project keeps its files."""

    default_build: dict[str, str]
    default_debug: dict[str, str]
    default_release: dict[str, str]
    default_singlethreaded: dict[str, str]
    default_sanitize: dict[str, str]
    default_sanitize_thread: dict[str, str]
    coverage_build: dict[str, str]
    pgo_generate: dict[str, str]
    pgo_use: dict[str, str]
    pgo_baseline: dict[str, str]
    web_preset: str
    # Where the project's first-party tree is — what format, lint, crossrefs and coverage walk (lib/core/layout.py).
    layout: dev.Layout
    # The integration branch; `check` scopes itself to everything since its merge base.
    default_branch: str
    # The opt-in repositories `companions` clones into gitignored paths (lib/project/companions.py).
    companions: tuple[dev.Companion, ...] = ()
    # The optional local build server `build` and `test` build through when opted in (lib/pipeline/build_server.py).
    build_server: dev.BuildServer | None = None
    # Whether `ship` gates again what it merges when the remote moved during its gate; before that gate it merges in any case.
    # False gates once, then merges and pushes: for a busy branch whose every push was gated by whoever made it.
    ship_gates_merges: bool = True
    # With `ship_gates_merges` False, what a merge has to pass before it is pushed, given the context and the commit before the merge: a quick build.
    # It is called only where something came in, again for each later round, and False stops ship with the merge committed and nothing pushed.
    ship_tries_merge: Callable[[Context, str], bool] | None = None
    # How many hours old the oldest unpushed commit has to be before `ship` starts, 0 for no wait: for a branch where so many ship that each is late again.
    # It counts from when that commit was first written, so that work goes out in batches, and sessions at different times.
    ship_after_hours: float = 0.0
    # Globs of the paths that wait for nothing, as text that no build reads: a commit of these alone is no reason to wait.
    ship_at_once: tuple[str, ...] = ()
    # Builds all that the test gate would build for that preset, and every test binary, in a way of the project's own; False has the gate build as ever.
    gate_builds: Callable[[Context, dev.Preset], bool] | None = None
    # What `ship` writes again where its merge conflicts in nothing else, instead of stopping at a conflict nobody has to judge.
    generated: tuple[Generated, ...] = ()
    # The `check` registry, `(ctx, standard, *, memo, all_presets) -> list[Check]` over cmd/check.py's standard gates by name.
    # None runs every standard gate in order, which is what a project with no gates of its own wants.
    checks: Callable[..., list] | None = None
    # The project's own prerequisites, ensured before every configure after shaped-core's (lib/pipeline/prereqs.py).
    prerequisites: tuple[dev.Prerequisite, ...] = ()


@dataclass
class Context:
    """Everything a command needs from the project: the root, the policy, and glue."""

    root: Path
    policy: Policy
    # A --toolset every preset `resolve_presets` hands out is pinned to; `check` sets it, so each of its gates builds with that compiler.
    # The build commands pin theirs in `resolve_build_presets` instead, so this stays None there.
    toolset: str | None = None

    def __post_init__(self) -> None:
        # every consumer's dev.py builds one before running a command, so the guard is everyone's default (lib/core/memory_guard.py)
        memory_guard.install(self.root)
        # and none runs on a nearly full system or repository drive (lib/core/disk_guard.py)
        disk_guard.check(self.root)
        # Every binary a command starts finds the source tree's data here (nexus/source_root.hh), not in a path compiled in;
        # `dev.py test` names it again for each binary it runs.
        os.environ["SC_SOURCE_ROOT"] = str(self.root)
        # The configure pipeline and its fingerprint read them without a Policy in reach.
        dev.register_project_prerequisites(self.policy.prerequisites)

    def die(self, msg: str) -> None:
        print(console.red(f"ERROR: {msg}"), file=sys.stderr)
        sys.exit(1)

    def rel(self, p: Path) -> str:
        """Path relative to the repo root (posix style) for compact hints."""
        return dev.report.rel(p, self.root)

    def fail_build(self, results: list[dev.StepResult], presets: list[dev.Preset]) -> None:
        """Report a failed build phase and exit(1) (for the build/test commands)."""
        dev.report.print_build_failure(results, presets, self.root)
        sys.exit(1)

    def build_server(self, args: argparse.Namespace | None = None, *, gate: bool = False) -> build_server.Session | None:
        """The build server to build through, or None: `--no-server` / `--server` in `args`, then SC_BUILD_SERVER, then the Policy.

        A gate build (`check`, so `ship`) passes `gate=True` and no `args`: its `--server` / `--no-server` reach it as SC_BUILD_SERVER,
        which `check` sets, so the ship that runs `check` in a child process passes them on too.
        """
        del gate  # the gate builds through the server like any other command; the keyword stays for the projects that pass it
        return build_server.session(self.policy.build_server, flag=a.server_flag(args) if args is not None else None)

    def is_test_target(self, target: dev.Target) -> bool:
        """A nexus binary carrying tests, as the build's nexus-binaries.json records it."""
        return carries_tests(target)

    def is_example_target(self, target: dev.Target) -> bool:
        """A nexus binary carrying examples, as the build's nexus-binaries.json records it."""
        return carries_examples(target)

    def is_stub_target(self, target: dev.Target) -> bool:
        """A stand-in for an example this build cannot make; it carries no tests, whatever it is registered as."""
        return is_stub(target)

    def is_tool_target(self, target: dev.Target) -> bool:
        """A nexus binary that is also a program a user runs, whatever tests or examples it carries."""
        return is_tool(target)

    def default_preset_name(self) -> str:
        name = self.policy.default_build.get(platform.system())
        if name is None:
            self.die(f"No default preset for {platform.system()!r}. Use --preset.")
        return name

    def resolve_presets(self, specs: list[str] | None) -> list[dev.Preset]:
        """Resolve --preset specs, falling back to the platform default, each pinned to `self.toolset` when one is set."""
        try:
            presets = dev.resolve_presets(self.root, specs or [])
            if not presets:
                presets = dev.resolve_presets(self.root, [self.default_preset_name()])
            if self.toolset is not None:
                presets = dev.apply_overrides(presets, root=self.root, toolset=self.toolset)
            return presets
        except (dev.PresetError, dev.ToolsetError) as e:
            self.die(str(e))

    def resolve_build_presets(self, args: argparse.Namespace) -> list[dev.Preset]:
        """Resolve --preset and apply the --toolset / --build-suffix / --build-dir / --example-backend / --agility-preview overrides.

        Used by the configure/build/test commands; validates a pinned toolset eagerly so an
        unresolvable one fails fast with a clean message instead of mid-build.
        """
        presets = self.resolve_presets(args.preset)
        try:
            return dev.apply_overrides(
                presets, root=self.root,
                toolset=args.toolset, build_suffix=args.build_suffix, build_dir=args.build_dir,
                example_backend=getattr(args, "example_backend", None),
                agility_preview=getattr(args, "agility_preview", False),
            )
        except dev.ToolsetError as e:
            self.die(str(e))

    def warn_known_issues(self, presets: list[dev.Preset]) -> None:
        """Warn about each known external issue that affects running our code under `presets`, once per invocation."""
        dev.warn_known_issues(presets)

    def discover(self, preset: dev.Preset, emsdk_path: str | None = None) -> list[dev.Target]:
        """Discover targets for a preset, (re)configuring first when the tree is stale or unconfigured.

        Configuring up front, not only on NotConfiguredError, is what keeps the list current.
        An already-configured tree answers with a stale list after CMakeLists or the source listing change, so `build -t <new-target>` would miss anything added since.
        `ensure_configured` fingerprints the cmake inputs, so this is a no-op when nothing relevant changed.
        """
        result = dev.ensure_configured(preset, root=self.root, emsdk_path=emsdk_path)
        if result is not None and not result.ok:
            self.die(f"Configure failed for {preset.name!r}")
        try:
            return dev.discover_targets(preset.build_dir, preset.build_type)
        except dev.NotConfiguredError:
            # Fingerprint was current but the file-API reply is missing/corrupt; force a reconfigure.
            results = dev.configure([preset], root=self.root, force=True, emsdk_path=emsdk_path)
            if results and not results[0].ok:
                self.die(f"Configure failed for {preset.name!r}")
            return dev.discover_targets(preset.build_dir, preset.build_type)

    def resolve_target_names(
        self, preset: dev.Preset, specs: list[str] | None, emsdk_path: str | None = None
    ) -> list[str] | None:
        """Expand --target specs into concrete target names against a preset.

        Returns None when no specs were given (meaning 'build everything').
        """
        patterns: list[str] = []
        for spec in specs or []:
            patterns.extend(s.strip() for s in spec.split(",") if s.strip())
        if not patterns:
            return None

        available = self.discover(preset, emsdk_path)
        names = [t.name for t in available]
        selected: list[str] = []
        seen: set[str] = set()
        for pat in patterns:
            matches = [pat] if pat in names else [n for n in names if fnmatch.fnmatch(n, pat)]
            if not matches:
                self.die(f"No target matches {pat!r}. Available: {', '.join(sorted(names))}")
            for n in matches:
                if n not in seen:
                    seen.add(n)
                    selected.append(n)
        return selected
