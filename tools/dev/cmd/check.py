"""`check` — the project's pre-commit registry: which gates exist, and in what order they run.

The generic `Check` type and the runner are tools/dev/lib/quality/checks.py; this file is the list, and the growth point for a new gate.
docs/guides/building-and-testing.md documents what each gate does, and the argument behind the ordering.
"""

from __future__ import annotations

import argparse
import contextlib
import os
import platform
import subprocess
import sys
from pathlib import Path

from tools import dev
from tools.dev import Watch, console
from tools.dev.lib.core import git_files
from tools.dev.lib.pipeline import build_server
from tools.dev.lib.pipeline.eligibility import nexus_filter, query_listing
from tools.dev.lib.quality import imports as dev_imports
from tools.dev.lib.toolchain import jsruntime as jsr

from .test import THOROUGH_TIMEOUT_FACTOR

from . import args as a
from . import issues
from .context import Context

NAME = "check"

# dev.py's own machinery and two tools beside it, which nothing else exercises, as one gate per group.
# Each script watches what it imports, transitively (lib/quality/imports.py), plus what it reads or loads some other way;
# the third element is that, and only that.
# The progress region needs it most: it exists only as escape sequences on a stream, so a frame that miscounts its own
# height has no other way of being caught.
# extern/'s manifest resolution is answered on every configure and reported by nothing, so a wrong answer surfaces as a
# link error on one runner.
# clean-simd's link-map check runs after every link of a dispatching binary, where a parser that silently stopped
# matching would look exactly like a clean link.
SELFTESTS: dict[str, tuple[str, list[tuple[str, list[str], tuple[str, ...]]]]] = {
    "dev-selftest-core": ("dev.py's process machinery: the job profile, the progress region, the guards, a quiet step, fail-fast, file holders, the checkout lock", [
        ("tools/dev/profile-self-test.py", [], ()),
        ("tools/dev/ui-self-test.py", [], ()),
        # The guard is installed in a child, whose script is a string: no import of it is visible here.
        ("tools/dev/memory-guard-self-test.py", [], ("tools/dev/lib/core/memory_guard.py",)),
        ("tools/dev/stall-report-self-test.py", [], ()),
        ("tools/dev/fail-fast-self-test.py", [], ()),
        ("tools/dev/file-holders-self-test.py", [], ()),
        # Its contenders are children whose script is a string, but it imports the lock itself too.
        ("tools/dev/checkout-lock-self-test.py", [], ()),
    ]),
    "dev-selftest-scope": ("what a change selects: the change scope, the gate registry, the source roots", [
        ("tools/dev/changes-self-test.py", [], ()),
        ("tools/dev/checks-self-test.py", [], ()),
        ("tools/dev/git-files-self-test.py", [], ()),
        ("tools/dev/roots-self-test.py", [], ()),
        ("tools/dev/imports-self-test.py", [], ()),
    ]),
    "dev-selftest-pipeline": ("the build and test pipeline: the build server and ship, a project's prerequisites, benchmarks, failure sites, target discovery", [
        ("tools/dev/build-server-self-test.py", [], ()),
        ("tools/dev/ship-self-test.py", [], ()),
        ("tools/dev/prereqs-self-test.py", [], ()),
        ("tools/dev/benchmarks-self-test.py", [], ()),
        ("tools/dev/symbolize-self-test.py", [], ()),
        ("tools/dev/targets-self-test.py", [], ()),
    ]),
    "dev-selftest-toolchain": ("the tools dev.py installs and finds: JS runtimes, Monado, the Android SDK, Visual Studio and its Windows SDK", [
        ("tools/dev/jsruntime-self-test.py", [], ("tools/dev/js/*.json",)),
        ("tools/dev/monado-self-test.py", [], ("tools/monado.version",)),
        ("tools/dev/android-sdk-self-test.py", [], ("tools/android-sdk.version",)),
        ("tools/dev/msvc-env-self-test.py", [], ()),
        ("tools/dev/toolset-self-test.py", [], ()),
    ]),
    "dev-selftest-submodules": ("submodule sync, tip and bump, against real repositories", [
        ("tools/dev/submodules-self-test.py", [], ()),
    ]),
    "extern-manifest-selftest": ("extern/'s dependency manifests: which upstream is available on which machine", [
        # It imports deps_manifest from extern/ by a path it adds itself, and reads every manifest there.
        ("extern/manifest-self-test.py", [], ("extern/**",)),
    ]),
    "simd-link-map-selftest": ("clean-simd's link-map check, which runs after every link of a dispatching binary", [
        ("libs/base/clean-simd/tools/check-link-map.py", ["--self-test"], ("libs/base/clean-simd/tools/**",)),
    ]),
}

# What one preset's whole test run is expected to stay inside.
#
# 120 s, which every preset currently clears — so a green run is green rather than green-with-a-warning.
# The suite is slower than it should be and that is tracked separately; this budget is the ceiling a run must not
# cross, not the target it should hit.
# Tighten it as the suite gets faster; raising it to silence a warning is how this stops meaning anything.
_SLOW_TEST_BUDGET_S = 120.0


def add_parser(sub: argparse._SubParsersAction) -> argparse.ArgumentParser:
    p = sub.add_parser(NAME, help="Run the pre-commit checks, in registry order (lint, format, crossrefs, test)")
    a.profile(p)
    p.add_argument("names", nargs="*", help="Specific check(s) to run (default: all)")
    p.add_argument("--fix", action="store_true",
                   help="Let fixable checks apply unambiguous fixes (e.g. clang-format -i)")
    a.change_scope(p, default_all=False)
    a.server(p)
    p.add_argument("--no-test", action="store_true",
                   help="Skip the slow tail, the test suite first of all; just the static checks")
    p.add_argument("--slow", action="store_true",
                   help="Only the slow tail that --no-test skips: the test suite, and a project's own slow gates the change touches. "
                        "What `ship` runs once the static checks are green.")
    p.add_argument("--skip", metavar="NAME", action="append", default=[],
                   help="Leave this gate out; repeatable")
    p.add_argument("--list", action="store_true", help="List registered checks and exit")
    p.add_argument("--memo", action="store_true",
                   help="Read the verdict memo even for gates named on the command line, which otherwise run afresh. "
                        "What `ship` asks of the gates it names, so a ship right after a green check reruns nothing.")
    p.add_argument("--all-presets", action="store_true",
                   help="Also build and test the debug, release, single-threaded and sanitizer presets, "
                        "each under --smoke. Off by default: every extra preset is a whole build, and CI runs them.")
    p.add_argument("--toolset", metavar="VERSION", default=None,
                   help="Build every gate's presets with this compiler, as `build --toolset` does: a bare version or a "
                        "compiler path, in a build directory of its own. For a machine whose default compiler cannot build.")
    return p


def _branch_base(ctx: Context) -> str | None:
    """The merge base with the integration branch (`Policy.default_branch`), or None when there is none.

    On the local integration branch only its `origin/` counterpart is a base: the unpushed commits plus the working tree, what a push sends.
    Comparing the local branch with itself would inspect nothing, so it is never a candidate there.
    """
    import subprocess

    branch = ctx.policy.default_branch
    try:
        head = subprocess.run(["git", "rev-parse", "--abbrev-ref", "HEAD"], cwd=str(ctx.root),
                              capture_output=True, text=True, timeout=30)
    except (OSError, subprocess.SubprocessError):
        return None
    on_branch = head.returncode == 0 and head.stdout.strip() == branch

    for base in (f"origin/{branch}",) if on_branch else (f"origin/{branch}", branch):
        try:
            out = subprocess.run(["git", "merge-base", base, "HEAD"], cwd=str(ctx.root),
                                 capture_output=True, text=True, timeout=30)
        except (OSError, subprocess.SubprocessError):
            return None
        if out.returncode == 0 and out.stdout.strip():
            return out.stdout.strip()
    return None


# The gates every project consuming the driver wants, in the order the standard registry runs them.
# A project's `Policy.checks` picks from them and adds its own; shaped-core's registry below is the worked case.
STANDARD_CHECKS = ("shaped-lint", "house-style", "format", "crossrefs", "issues", "abspaths", "test")

_CXX = ("**/*.cc", "**/*.hh")

# The files a consuming project copies from shaped-core and keeps identical, which the house-style gate holds it to.
HOUSE_STYLE_FILES = (".clang-format", ".editorconfig")


def _driver_watches(ctx: Context, *paths: str) -> tuple[str, ...]:
    """`paths` in shaped-core itself; in a consumer the submodule's gitlink, which a bump moves, since the files are inside it."""
    from tools.dev.lib.core.layout import DRIVER_ROOT

    root = ctx.root.resolve()
    if root == DRIVER_ROOT:
        return paths
    try:
        return (DRIVER_ROOT.relative_to(root).as_posix(),)
    except ValueError:
        return ()


def standard_checks(ctx: Context, *, memo: dev.CheckMemo | None = None, all_presets: bool = False) -> dict[str, dev.Check]:
    """The project-agnostic gates, by name: shaped-linter, clang-format, crossrefs, the issue tracker, abspaths and the test suite.

    They read the project's Layout and preset tables through `ctx`, so they are the same gates whichever project runs them.
    `memo` lets the test gate skip a binary that passed before on an identical artifact, and record each pass.
    """

    def clang_format_stamp() -> str:
        from tools.dev.lib.quality.format import clang_format_version, find_clang_format
        exe = find_clang_format()
        return f"{exe} {clang_format_version(exe)}" if exe else ""

    def check_format(*, fix: bool, scope: dev.ChangeScope | None, mirror: bool, verbose: bool) -> bool:
        # --fix rewrites in place; without it clang-format only reports.
        try:
            result = dev.run_format(
                ctx.root,
                check=not fix,
                scope=scope,
                allow_different_version=False,
                layout=ctx.policy.layout,
                mirror=mirror,
                verbose=verbose,
            )
        except dev.FormatSetupError as e:
            ctx.die(str(e))
        return dev.report.summarize_format(result, ctx.root)

    def check_shaped_lint(*, fix: bool, scope: dev.ChangeScope | None, mirror: bool, verbose: bool) -> bool:
        from .lint import run_shaped_linter
        return run_shaped_linter(
            ctx, preset_specs=None, scope=scope, fix=fix, mirror=mirror, verbose=verbose,
        )

    def check_crossrefs(*, fix: bool, scope: dev.ChangeScope | None, mirror: bool, verbose: bool) -> bool:
        # A moved file breaks links in other, untouched files, so this is always repo-wide: fix and scope are both ignored.
        return dev.report.summarize_crossrefs(dev.check_crossrefs(ctx.root, layout=ctx.policy.layout), ctx.root)

    def check_issues(*, fix: bool, scope: dev.ChangeScope | None, mirror: bool, verbose: bool) -> bool:
        # Not fixable and not scopable: a file deleted anywhere can break a ref in an untouched issue.
        return issues.gate(ctx, mirror=mirror, verbose=verbose)

    def check_abspaths(*, fix: bool, scope: dev.ChangeScope | None, mirror: bool, verbose: bool) -> bool:
        # The default preset's build, configured where it was not: its definitions, and the sources its generators wrote.
        # Not fixable, and repo-wide by nature, so fix and scope are ignored.
        from tools.dev.lib.quality import abspaths

        preset = ctx.resolve_presets([ctx.default_preset_name()])[0]
        ctx.discover(preset)
        return abspaths.gate(preset.build_dir, ctx.root, abspaths.SHAPED_CORE_EXCEPTIONS, dev.ui.write_line)

    def check_tests(*, fix: bool, scope: dev.ChangeScope | None, mirror: bool, verbose: bool) -> bool:
        # The variants come from dev.py's Policy tables, and a platform with no sibling for one of them simply contributes none.
        # Not fixable, so fix and scope are ignored.
        system = platform.system()
        specs = [ctx.default_preset_name()]
        # The siblings are opt-in: each is a whole build of its own after any change to clean-core, which made
        # them most of a gate run's time, and CI runs every one of them anyway.
        siblings = (
            ctx.policy.default_debug.get(system),
            ctx.policy.default_release.get(system),
            ctx.policy.default_singlethreaded.get(system),
            ctx.policy.default_sanitize.get(system),
            ctx.policy.default_sanitize_thread.get(system),
        ) if all_presets else ()
        for sibling in siblings:
            if sibling:
                specs.append(sibling)
        presets = ctx.resolve_presets(specs)

        # A change no test reads builds nothing: what the merge brought in was gated by whoever pushed it.
        touched = dev.touched_paths(ctx.root, scope) if scope is not None else None
        if touched is not None and not dev.read_by_tests(touched, build_inputs=_BUILD_INPUTS, prose=_PROSE):
            dev.ui.write_line("test: the change touches no file a test reads, so nothing is built or run")
            return True

        builds = ctx.policy.gate_builds
        left = presets[1:] if builds is not None and builds(ctx, presets[0]) else presets
        results = dev.build(left, None, root=ctx.root, auto_configure=True, mirror=mirror, verbose=verbose,
                            server=ctx.build_server(gate=True)) if left else []
        if not all(r.ok for r in results):
            dev.report.print_build_failure(results, presets, ctx.root)
            return False

        test_targets = [t for t in ctx.discover(presets[0]) if ctx.is_test_target(t)]
        if not test_targets:
            print(console.red("No test binaries found (expected '*-test' executables)"), file=sys.stderr)
            return False

        # A project may leave a test binary out of `all` (EXCLUDE_FROM_ALL); the gate still runs it, so it builds it by name.
        unbuilt = [t.name for t in test_targets if t.artifact is None or not Path(t.artifact).exists()]
        if unbuilt:
            results = dev.build(presets, unbuilt, root=ctx.root, auto_configure=False, mirror=mirror, verbose=verbose,
                                server=ctx.build_server(gate=True))
            if not all(r.ok for r in results):
                dev.report.print_build_failure(results, presets, ctx.root)
                return False

        # Everything is built above, so a compile break anywhere still fails here; the selection is what RUNS.
        candidates = [t.name for t in test_targets]
        names = _select_test_binaries(ctx, presets[0], scope, candidates)
        thorough = _thorough_triggers(ctx, presets[0], scope, candidates)
        if not names and not thorough:
            dev.ui.write_line("test: no test binary can be affected by this change")
            return True

        # Per preset, since the memo answers per artifact: a binary that passed before on identical bytes, and on identical
        # files it reads and programs it starts at run time, is skipped on that preset alone, and a pass or failure is recorded the same way.
        # A build server keeps the memo out: it knows what each binary read when it ran, which the memo can only approximate.
        from tools.dev.lib.project.targets import load_runtime_inputs

        test_memo = memo if ctx.build_server(gate=True) is None else None
        records: list[dict] = []
        for preset in presets:
            to_run = list(names)
            artifacts: dict[str, Path] = {}
            runtime_inputs = load_runtime_inputs(preset.build_dir)
            if test_memo is not None and names:
                artifacts = {t.name: t.artifact for t in ctx.discover(preset) if t.name in names and t.artifact}
                done = test_memo.tests_passed_before(preset.name, artifacts.items(), runtime_inputs)
                if done:
                    dev.ui.write_line(console.dim(
                        f"test: {preset.name}: {len(done)} of {len(names)} binaries passed before on identical artifacts"))
                to_run = [n for n in names if n not in done]
            if not to_run:
                continue
            # Only the default preset needs a heavy test's full ground; the others prove their flags on its
            # smallest case, which a test reads through nx::is_smoke().
            preset_records = dev.test(
                [preset], to_run, root=ctx.root,
                test_name=None, timeout=60.0, write_xml=True, mirror=mirror, verbose=verbose,
                # Half of each binary's own timeout, as `dev.py test` gives: nexus's 60 s default ignores a declared one.
                watchdog_fraction=0.5,
                extra_args=[] if preset == presets[0] else ["--smoke"], server=ctx.build_server(gate=True),
            )
            records += preset_records
            if test_memo is not None:
                test_memo.record_tests(
                    preset.name,
                    [(r["name"], artifacts[r["name"]]) for r in preset_records if r["returncode"] == 0 and r["name"] in artifacts],
                    [r["name"] for r in preset_records if r["returncode"] != 0],
                    runtime_inputs,
                )
        ok = dev.report.summarize_tests(records, presets, ctx.root, table=False) if names else True

        # The thorough tests the change declared itself about, at full strength and on the default preset alone.
        thorough_ok, thorough_records = _run_thorough(ctx, presets[0], thorough, mirror=mirror, verbose=verbose)
        ok = thorough_ok and ok
        records += thorough_records

        # After the verdict, and never part of it: this is a measurement of the run that just happened.
        # `check` is the longest command anyone here runs, and a single total cannot say which preset or which half.
        dev.report.summarize_check_timing(presets, results, records, slow_test_s=_SLOW_TEST_BUDGET_S)
        return ok

    def check_house_style(*, fix: bool, scope: dev.ChangeScope | None, mirror: bool, verbose: bool) -> bool:
        # In shaped-core the files are the driver's own, so there is nothing to compare; scope is ignored.
        # Compared as text, which reads CRLF as LF: a checkout's line endings are git's business, not the file's.
        from tools.dev.lib.core.layout import DRIVER_ROOT

        ok = True
        for name in HOUSE_STYLE_FILES:
            ours, theirs = ctx.root / name, DRIVER_ROOT / name
            want = theirs.read_text(encoding="utf-8")
            if ours.resolve() == theirs.resolve() or (ours.is_file() and ours.read_text(encoding="utf-8") == want):
                continue
            if fix:
                ours.write_text(want, encoding="utf-8", newline="\n")
                dev.ui.write_line(f"house-style: {name} is shaped-core's again")
                continue
            dev.ui.write_line(console.red(f"house-style: {name} differs from shaped-core's -- run `uv run dev.py check house-style --fix`"))
            ok = False
        return ok

    cxx = _CXX
    return {
        "house-style": dev.Check("house-style", "the project's copies of shaped-core's style files are shaped-core's "
                                                "(--fix copies them again)",
                                 True, check_house_style,
                                 watches=(*HOUSE_STYLE_FILES, *_driver_watches(ctx))),
        "shaped-lint": dev.Check("shaped-lint", "shaped-linter's own rules on what this branch changed in code and prose "
                                 "(--dirty-only, --commit or --all to rescope)",
                  True, check_shaped_lint,
                  watches=(*cxx, "**/*.md", "**/*.py", "**/.shaped-lint.yml",
                           *_driver_watches(ctx, "tools/shaped-linter/**"))),
        "format": dev.Check("format", "clang-format our C++ sources, last so it formats what the linters fixed "
                            "(--dirty-only, --commit or --all to rescope)",
                  True, check_format,
                  watches=(*cxx, "**/.clang-format"), stamp=clang_format_stamp),
        # A moved or deleted file breaks links in files the change never touched, so no glob can narrow this.
        "crossrefs": dev.Check("crossrefs", "validate doc<->code cross-references repo-wide", False, check_crossrefs, always=True),
        # An issue marker can sit in any source file, and a deleted file anywhere can break a ref in an untouched issue.
        "issues": dev.Check("issues", "every issue file and every issue marker in the code is valid (docs/guides/issue-tracking.md)",
                  False, check_issues, always=True),
        "abspaths": dev.Check("abspaths",
                  "no compile definition or generated source carries an absolute source or build path "
                  "(sc_target_source_paths + nx::source_path instead)",
                  False, check_abspaths,
                  watches=("**/CMakeLists.txt", "CMakePresets.json",
                           *_driver_watches(ctx, "**/*.cmake", "**/generate_*.py", "tools/dev/lib/quality/abspaths.py"))),
        "test": dev.Check("test",
                  "build + run the full suite on the default preset; with --all-presets also on the debug, release, "
                  "single-threaded and sanitizer ones, under --smoke",
                  False, check_tests, requires_green=True, always=True),
    }


def standard_registry(ctx: Context, standard: dict[str, dev.Check], *, memo: dev.CheckMemo | None = None,
                      all_presets: bool = False) -> list[dev.Check]:
    """The registry of a project that declares none of its own: every standard gate, in STANDARD_CHECKS order."""
    return [standard[name] for name in STANDARD_CHECKS]


def shaped_core_registry(ctx: Context, standard: dict[str, dev.Check], *, memo: dev.CheckMemo | None = None,
                         all_presets: bool = False) -> list[dev.Check]:
    """shaped-core's own registry: the standard gates, with clang-tidy, the tools' self-tests and the generated files around them."""

    def clang_tidy_stamp() -> str:
        import subprocess as sp
        exe = dev.resolve_tool("clang-tidy", "CLANG_TIDY", ctx.root / "build")
        if not exe:
            return ""
        try:
            return sp.run([str(exe), "--version"], capture_output=True, text=True, timeout=20).stdout.strip()
        except (OSError, sp.SubprocessError):
            return ""

    def check_lint(*, fix: bool, scope: dev.ChangeScope | None, mirror: bool, verbose: bool) -> bool:
        from .lint import run_clang_tidy
        return run_clang_tidy(
            ctx, preset_specs=None, scope=scope, fix=fix, mirror=mirror, verbose=verbose,
        )

    def check_deps_licenses(*, fix: bool, scope: dev.ChangeScope | None, mirror: bool, verbose: bool) -> bool:
        # A dependency's license is a property of the manifest set, not of the next commit's files, so this is repo-wide too.
        # `--check` writes nothing and reaches no network, which is what makes it cheap enough to sit here; fix and scope are ignored.
        from .deps import run_licenses

        return run_licenses(ctx, check=True, verbose=verbose)

    def check_migration_guides(*, fix: bool, scope: dev.ChangeScope | None, mirror: bool, verbose: bool) -> bool:
        # Not fixable: a missing symbol is renamed by hand, or the line becomes plain words.
        from tools.dev.lib.quality import migration_guides

        return migration_guides.gate(ctx.root, dev.ui.write_line)

    def check_review(*, fix: bool, scope: dev.ChangeScope | None, mirror: bool, verbose: bool) -> bool:
        # The review tool's own suite: coverage math, change identity and the entry grammar.
        # It builds throwaway git repositories and reaches no network, so it is cheap enough to sit here.
        # Not fixable and not scopable, so fix and scope are ignored.
        runner = ctx.root / "tools" / "review" / "review-self-test.py"
        result = dev.run_step(
            ["uv", "run", str(runner)],
            step_type="review", name="review-self-test",
            build_dir=ctx.root / "build", cwd=ctx.root, mirror=mirror, verbose=verbose,
        )
        return result.ok

    def check_project_template(*, fix: bool, scope: dev.ChangeScope | None, mirror: bool, verbose: bool) -> bool:
        result = dev.run_step(
            ["uv", "run", str(ctx.root / "tools" / "project-template" / "template-self-test.py")],
            step_type="check", name="project-template-selftest",
            build_dir=ctx.root / "build", cwd=ctx.root, mirror=mirror, verbose=verbose,
        )
        return result.ok

    def check_issues_selftest(*, fix: bool, scope: dev.ChangeScope | None, mirror: bool, verbose: bool) -> bool:
        # The tracker's own suite: claims against a real bare remote, check, known and close, in throwaway repositories.
        result = dev.run_step(
            ["uv", "run", str(ctx.root / "tools" / "issues" / "issues-self-test.py")],
            step_type="issues", name="issues-self-test",
            build_dir=ctx.root / "build", cwd=ctx.root, mirror=mirror, verbose=verbose,
        )
        return result.ok

    def selftest_gate(group: str):
        """The gate running one group of SELFTESTS, each script only when what it imports changed."""
        runners = SELFTESTS[group][1]

        def run_group(*, fix: bool, scope: dev.ChangeScope | None, mirror: bool, verbose: bool) -> bool:
            # Not fixable, so fix is ignored; a whole-tree run (`--all`), or a scope that cannot be read, runs every one.
            touched = None
            if scope is not None:
                try:
                    touched = dev.touched_paths(ctx.root, scope)
                except dev.ChangeScopeError:
                    touched = None
            selected = [(runner, args) for runner, args, extra in runners
                        if touched is None or any(dev.Watch.of(selftest_watches(runner, extra)).matches(p) for p in touched)]

            def run(entry: tuple[str, list[str]]) -> bool:
                runner, args = entry
                return dev.run_step(
                    ["uv", "run", str(ctx.root / runner), *args],
                    step_type="selftest", name=Path(runner).name.removesuffix(".py"),
                    build_dir=ctx.root / "build", cwd=ctx.root, mirror=mirror, verbose=verbose,
                    profile_origin="external",
                ).ok

            # Side by side: each works in a directory of its own, and one after another they cost the sum.
            # Mirrored output would interleave, so those runs stay serial.
            from concurrent.futures import ThreadPoolExecutor
            workers = 1 if (mirror or verbose) else max(1, min(len(selected), os.cpu_count() or 4))
            with ThreadPoolExecutor(max_workers=workers) as pool:
                return all(list(pool.map(run, selected)))

        return run_group

    def selftest_watches(runner: str, extra: tuple[str, ...]) -> tuple[str, ...]:
        """What one self-test watches: every repository file it imports, transitively, and what it reads otherwise."""
        return (*sorted(dev_imports.closure(ctx.root, runner)), *extra)

    def check_shader_grammar(*, fix: bool, scope: dev.ChangeScope | None, mirror: bool, verbose: bool) -> bool:
        # The binding pass exists twice -- in C++ for the runtime rewriter, in Python for the shader-package
        # generator -- and one shared corpus is what keeps the two agreeing.
        #
        # BOTH halves run here, since a gate that ran only one would let a divergence through and
        # leave it to the test suite, and the suite is the thing this gate runs ahead of.
        # The C++ half runs shaped-shader-library-test, which the gate declares in `builds` and the runner built ahead.
        # Not fixable and not scopable, so fix and scope are ignored.
        runner = ctx.root / "libs" / "graphics" / "shaped-shader-library" / "cmake" / "binding-grammar-self-test.py"
        result = dev.run_step(
            ["uv", "run", str(runner)],
            step_type="lint", name="binding-grammar-self-test",
            build_dir=ctx.root / "build", cwd=ctx.root, mirror=mirror, verbose=verbose,
        )
        if not result.ok:
            return False

        # The host code SGL groups generate, fed describe-shaped input directly, so every arm runs without a package.
        result = dev.run_step(
            ["uv", "run", str(runner.with_name("sgl-host-code-self-test.py"))],
            step_type="lint", name="sgl-host-code-self-test",
            build_dir=ctx.root / "build", cwd=ctx.root, mirror=mirror, verbose=verbose,
        )
        if not result.ok:
            return False

        presets = ctx.resolve_presets([ctx.default_preset_name()])
        records = dev.test(
            presets, ["shaped-shader-library-test"], root=ctx.root,
            test_name="the binding corpus parses as it says it does",
            timeout=60.0, write_xml=True, mirror=mirror, verbose=verbose,
        )

        # This gate names ONE test in one binary, and a runner told to filter on a name that matches nothing
        # exits 0 -- so the step passes having run nothing, and renaming that TEST turns the gate silently green.
        # Count the cases rather than trust the exit code.
        ran = sum(r["junit"]["tests"] for r in records if r.get("junit"))
        if ran == 0:
            dev.ui.write_line(console.red(
                "shader-grammar: the corpus test did not run -- this gate selects it by name, so zero cases "
                "means it was renamed or removed, not that it passed"))
            return False

        return dev.report.summarize_tests(records, presets, ctx.root)

    def check_ccrec_reader(*, fix: bool, scope: dev.ChangeScope | None, mirror: bool, verbose: bool) -> bool:
        # The `.ccrec` format exists twice -- the C++ writer and loader, and clean-core's Python reader -- and this
        # round trip is what keeps the two agreeing.
        # The C++ half records a fixture and writes what its loader reads back; the Python half must read the same.
        # clean-core-test is declared in `builds`, so the runner built it ahead.
        # Not fixable and not scopable, so fix and scope are ignored.
        import os
        import tempfile

        presets = ctx.resolve_presets([ctx.default_preset_name()])
        with tempfile.TemporaryDirectory(prefix="ccrec-reader-") as tmp:
            # Never through the build server: a stored pass would leave the fixture this gate reads next unwritten.
            records = dev.test(
                presets, ["clean-core-test"], root=ctx.root,
                test_name="the Python reader's fixture round-trips through the C++ loader",
                env={**os.environ, "CC_REC_READER_FIXTURE_DIR": tmp},
                timeout=60.0, write_xml=True, mirror=mirror, verbose=verbose,
            )

            # Selected by name, so zero cases means renamed or removed rather than passed, exactly as in shader-grammar.
            ran = sum(r["junit"]["tests"] for r in records if r.get("junit"))
            if ran == 0:
                dev.ui.write_line(console.red(
                    "ccrec-reader: the fixture test did not run -- this gate selects it by name, so zero cases "
                    "means it was renamed or removed, not that it passed"))
                return False
            if not dev.report.summarize_tests(records, presets, ctx.root):
                return False

            runner = ctx.root / "libs" / "base" / "clean-core" / "tools" / "ccrec-self-test.py"
            result = dev.run_step(
                ["uv", "run", str(runner), "--fixture-dir", tmp],
                step_type="lint", name="ccrec-self-test",
                build_dir=ctx.root / "build", cwd=ctx.root, mirror=mirror, verbose=verbose,
            )
            if not result.ok and not mirror:
                for log in (result.stdout_log, result.stderr_log):
                    text = log.read_text(encoding="utf-8", errors="replace").rstrip() if log.exists() else ""
                    if text:
                        dev.ui.write_line(text)
            return result.ok

    def check_sgl_prelude(*, fix: bool, scope: dev.ChangeScope | None, mirror: bool, verbose: bool) -> bool:
        # SGL's builtins live in a C++ registry, and prelude/builtins.sgl is that registry written out and committed.
        # slib's impl/pipeline_fields.hh is the prelude's mirror of sg's raster pipeline description, written out the same way.
        # The `sgl` tool compares each pair, so this gate declares it in `builds` and the runner built it ahead.
        # --fix rewrites the file instead.
        # That fixer stands behind `format` and breaks nothing by it: what it writes is SGL, which no other gate reads,
        # so the ordering argument about fixers and `format` does not reach it.
        # Repo-wide by nature, so scope is ignored.
        prelude = ctx.root / "libs" / "graphics" / "shaped-graphics-language" / "prelude" / "builtins.sgl"
        fields = (ctx.root / "libs" / "graphics" / "shaped-shader-library" / "src" / "shaped-shader-library" / "impl"
                  / "pipeline_fields.hh")
        generated = [("prelude", prelude, "the builtin registry"),
                     ("pipeline-fields", fields, "the prelude's mirror of sg's raster pipeline description")]
        presets = ctx.resolve_presets([ctx.default_preset_name()])
        preset = presets[0]

        # The tool is gated on SC_BUILD_TOOLS, and a wasm artifact is no program this gate can simply start.
        # The library's own test pins the same two texts, so a tree that skips here still catches drift in `test`.
        has_tool = any(t.name == "sgl" and t.kind == "EXECUTABLE" for t in ctx.discover(preset))
        if not has_tool or preset.is_emscripten:
            reason = "is an emscripten preset" if has_tool else "has no `sgl` target (SC_BUILD_TOOLS is off)"
            dev.ui.write_line(f"sgl-prelude: skipped -- preset {preset.name!r} {reason}; "
                              f"the shaped-graphics-language tests compare the same texts")
            return True

        artifact = next((t.artifact for t in ctx.discover(preset) if t.name == "sgl" and t.artifact), None)
        if artifact is None:
            dev.ui.write_line(console.red(f"sgl-prelude: target 'sgl' has no built artifact for preset {preset.name!r}"))
            return False

        ok = True
        for command, path, source in generated:
            result = dev.run_step(
                [str(artifact), command, "--write" if fix else "--check", str(path)],
                step_type="lint", name=f"sgl-{command}",
                build_dir=preset.build_dir, cwd=ctx.root, mirror=mirror, verbose=verbose,
            )
            rel = path.relative_to(ctx.root).as_posix()
            if result.ok:
                dev.ui.write_line(f"sgl-prelude: {rel} {'written from' if fix else 'is in sync with'} {source}")
                continue

            # The tool's own message says where the texts part; it was captured to the step log, so it is repeated here.
            for log in (result.stdout_log, result.stderr_log):
                text = log.read_text(encoding="utf-8", errors="replace").rstrip() if log.exists() else ""
                if text and not mirror:
                    dev.ui.write_line(text)
            dev.ui.write_line(console.red(f"sgl-prelude: run `uv run dev.py check sgl-prelude --fix` to regenerate {rel}"))
            ok = False
        return ok

    def check_sgl_format(*, fix: bool, scope: dev.ChangeScope | None, mirror: bool, verbose: bool) -> bool:
        # Every tracked .sgl file is what `sgl format` writes; --fix formats them in place.
        # The tool is the formatter itself, so the gate cannot disagree with Format Document in the editor.
        # Repo-wide, since a formatter change reaches files nobody touched; 250 files take well under a second.
        # A block around a syntax error is left as written by the tool, and passes: a corpus file may hold one on purpose.
        presets = ctx.resolve_presets([ctx.default_preset_name()])
        preset = presets[0]
        has_tool = any(t.name == "sgl" and t.kind == "EXECUTABLE" for t in ctx.discover(preset))
        if not has_tool or preset.is_emscripten:
            reason = "is an emscripten preset" if has_tool else "has no `sgl` target (SC_BUILD_TOOLS is off)"
            dev.ui.write_line(f"sgl-format: skipped -- preset {preset.name!r} {reason}")
            return True
        artifact = next((t.artifact for t in ctx.discover(preset) if t.name == "sgl" and t.artifact), None)
        if artifact is None:
            dev.ui.write_line(console.red(f"sgl-format: target 'sgl' has no built artifact for preset {preset.name!r}"))
            return False

        listed = subprocess.run(["git", "ls-files", "*.sgl"], cwd=ctx.root, capture_output=True, text=True, check=False)
        if listed.returncode != 0:
            dev.ui.write_line(console.red(f"sgl-format: git ls-files failed: {listed.stderr.strip()}"))
            return False
        files = [f for f in listed.stdout.splitlines() if f]

        # in batches, which keep each command line well inside Windows' limit
        ok = True
        batch = 80
        for start in range(0, len(files), batch):
            result = dev.run_step(
                [str(artifact), "format", *([] if fix else ["--check"]), *files[start:start + batch]],
                step_type="lint", name=f"sgl-format-{start // batch}",
                build_dir=preset.build_dir, cwd=ctx.root, mirror=mirror, verbose=verbose,
            )
            if result.ok:
                continue
            for log in (result.stdout_log, result.stderr_log):
                text = log.read_text(encoding="utf-8", errors="replace").rstrip() if log.exists() else ""
                if text and not mirror:
                    dev.ui.write_line(text)
            ok = False
        if ok:
            dev.ui.write_line(f"sgl-format: {len(files)} .sgl file(s) {'formatted' if fix else 'are formatted'}")
        else:
            dev.ui.write_line(console.red("sgl-format: run `uv run dev.py check sgl-format --fix` to format them"))
        return ok

    def check_sgl_native_size(*, fix: bool, scope: dev.ChangeScope | None, mirror: bool, verbose: bool) -> bool:
        # SGL's own SPIR-V and DXIL of the repo's real shaders, counted in operations against a committed baseline.
        # A change that grows an entry past it fails here, before a benchmark would notice; libs/graphics/shaped-graphics-language/docs/native-parity.md says why size is a lead.
        # Not fixable: `native-parity.py update` commits a new baseline, which is a decision rather than a repair.
        # Repo-wide by nature, so fix and scope are ignored.
        script = ctx.root / "libs" / "graphics" / "shaped-graphics-language" / "tools" / "native-parity.py"
        presets = ctx.resolve_presets([ctx.default_preset_name()])
        preset = presets[0]
        targets = ctx.discover(preset)
        artifact = next((t.artifact for t in targets if t.name == "sgl" and t.kind == "EXECUTABLE" and t.artifact), None)
        if artifact is None or preset.is_emscripten:
            dev.ui.write_line(f"sgl-native-size: skipped -- preset {preset.name!r} builds no `sgl` program to run")
            return True
        result = dev.run_step(
            [sys.executable, str(script), "check", "--sgl", str(artifact)],
            step_type="lint", name="sgl-native-size",
            build_dir=preset.build_dir, cwd=ctx.root, mirror=mirror, verbose=verbose,
        )
        if not result.ok and not mirror:
            for log in (result.stdout_log, result.stderr_log):
                text = log.read_text(encoding="utf-8", errors="replace").rstrip() if log.exists() else ""
                if text:
                    dev.ui.write_line(text)
        return result.ok

    def check_sgl_vscode_bundle(*, fix: bool, scope: dev.ChangeScope | None, mirror: bool, verbose: bool) -> bool:
        # The SGL VS Code extension commits its esbuild bundle, so users link the folder without an `npm install`.
        # This gate rebuilds the bundle from the pinned lockfile and compares bytes; --fix copies the fresh one over.
        # Its `watches` are the bundle's inputs, since `npm ci` is slow and nothing else feeds them.
        import os
        import shutil
        import tempfile
        from pathlib import Path

        extension = ctx.root / "libs" / "graphics" / "shaped-graphics-language" / "tools" / "vscode-extension"
        committed = extension / "dist" / "extension.js"

        # emsdk bundles a node and its npm, which is how a machine without a system node still runs this gate.
        # `npm.cmd` by name on Windows: the extensionless `npm` beside it is a shell script CreateProcess cannot start.
        env = dev.emsdk_env() or dict(os.environ)
        npm = shutil.which("npm.cmd" if os.name == "nt" else "npm", path=env.get("PATH") or env.get("Path"))
        if npm is None:
            dev.ui.write_line("sgl-vscode-bundle: skipped -- npm not found (install node, or emsdk)")
            return True

        result = dev.run_step(
            [npm, "ci", "--no-audit", "--no-fund"],
            step_type="lint", name="sgl-vscode-npm-ci",
            build_dir=ctx.root / "build", cwd=extension, env=env, mirror=mirror, verbose=verbose,
        )
        if not result.ok:
            return False

        with tempfile.TemporaryDirectory() as tmp:
            fresh = Path(tmp) / "extension.js"
            # The same flags as package.json's `bundle` script.
            result = dev.run_step(
                [npm, "exec", "--", "esbuild", "src/extension.js", "--bundle", "--platform=node", "--format=cjs",
                 "--external:vscode", "--minify", f"--outfile={fresh}"],
                step_type="lint", name="sgl-vscode-bundle",
                build_dir=ctx.root / "build", cwd=extension, env=env, mirror=mirror, verbose=verbose,
            )
            if not result.ok:
                return False

            rel = committed.relative_to(ctx.root).as_posix()
            if committed.is_file() and committed.read_bytes() == fresh.read_bytes():
                dev.ui.write_line(f"sgl-vscode-bundle: {rel} is in sync with its sources")
                return True
            if fix:
                committed.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(fresh, committed)
                dev.ui.write_line(f"sgl-vscode-bundle: rebuilt {rel}")
                return True
        dev.ui.write_line(console.red(f"sgl-vscode-bundle: {rel} is stale -- run `uv run dev.py check --fix` to rebuild it"))
        return False

    def committed_codegen(name: str, script: Path):
        # A library that commits what its generator writes: the generator compares (or, under --fix, rewrites) them
        # itself, and formats with the repo's clang-format, so it runs before `format` and what it writes is already
        # what `format` would leave.
        def run(*, fix: bool, scope: dev.ChangeScope | None, mirror: bool, verbose: bool) -> bool:
            from tools.dev.lib.quality.format import find_clang_format

            clang_format = find_clang_format()
            if clang_format is None:
                dev.ui.write_line(f"{name}: skipped -- clang-format not found")
                return True
            result = dev.run_step(
                [sys.executable, str(ctx.root / script), "--write" if fix else "--check", "--clang-format", clang_format],
                step_type="lint", name=name,
                build_dir=ctx.root / "build", cwd=ctx.root, mirror=mirror, verbose=verbose,
            )
            if not result.ok:
                dev.ui.write_line(console.red(f"{name}: the committed files differ from the generator's output "
                                              "-- run `uv run dev.py check --fix`"))
            return result.ok

        return run

    cxx = _CXX
    # THE ORDER IS FIXED among the fixers: under --fix they run in this order, after the read-only gates, so what
    # they rewrite is formatted in the same pass.
    # Every gate says what it is about: `watches` are the globs a change must touch for it to run, `always` is the
    # explicit opt-out of selection for a gate whose inputs are the whole tree.
    # docs/guides/building-and-testing.md has the argument.
    return [
        # The build files too: a flag change relints, cheaply, since the scope then holds no .cc of its own.
        dev.Check("lint", "clang-tidy gates on what this branch changed (--dirty-only, --commit or --all to rescope)",
                  True, check_lint,
                  watches=(*cxx, "tools/lint/**", "**/.clang-tidy", "**/CMakeLists.txt", "**/*.cmake", "CMakePresets.json"),
                  stamp=clang_tidy_stamp),
        standard["shaped-lint"],
        dev.Check("sgl-vscode-bundle",
                  "the SGL VS Code extension's committed dist/extension.js is what esbuild makes of its sources "
                  "(--fix rebuilds it)",
                  True, check_sgl_vscode_bundle,
                  watches=("libs/graphics/shaped-graphics-language/tools/vscode-extension/**",)),
        dev.Check("fixed-int-gen",
                  "typed-geometry's generated fixed_int headers and golden tests are what gen-fixed-int.py writes "
                  "(--fix regenerates them)",
                  True, committed_codegen("fixed-int-gen", Path("libs/base/typed-geometry/tools/gen-fixed-int.py")),
                  watches=("libs/base/typed-geometry/**",)),
        dev.Check("spirv-opcodes-gen",
                  "babel-data's SPIR-V opcode table is what gen-spirv-opcodes.py makes of the SPIR-V headers "
                  "(--fix regenerates it)",
                  True, committed_codegen("spirv-opcodes-gen", Path("libs/data/babel-data/tools/gen-spirv-opcodes.py")),
                  watches=("libs/data/babel-data/tools/**", "libs/data/babel-data/src/babel-data/shader/**",
                           "extern/spirv-reflect/include/**")),
        dev.Check("simd-gen",
                  "clean-simd's generated register and fixed layers are what gen-simd.py writes (--fix regenerates them)",
                  True, committed_codegen("simd-gen", Path("libs/base/clean-simd/tools/gen-simd.py")),
                  watches=("libs/base/clean-simd/**",)),
        standard["format"],
        standard["crossrefs"],
        # A renamed symbol breaks a guide the change never touched, so it watches every library's sources.
        dev.Check("migration-guides",
                  "every one of our symbols a libs/*/*/docs/migrate-from-*.md guide maps to still exists",
                  False, check_migration_guides,
                  watches=("libs/**", "tools/dev/lib/quality/migration_guides.py")),
        dev.Check("deps-licenses", "verify docs/licenses/ matches the extern/ manifests, and each license is on the allowlist",
                  False, check_deps_licenses,
                  watches=("extern/**", "docs/licenses/**", "tools/dev/**")),
        *(dev.Check(group, SELFTESTS[group][0], False, selftest_gate(group),
                    watches=tuple(sorted({w for runner, _, extra in SELFTESTS[group][1]
                                          for w in selftest_watches(runner, extra)})))
          for group in SELFTESTS),
        standard["issues"],
        dev.Check("issues-selftest", "run the issue tracker's own suite (claims against a real remote, check, known, close)",
                  False, check_issues_selftest,
                  watches=("tools/issues/**", "tools/dev/cmd/issues.py")),
        # A cold build of clean-core and nexus in a throwaway project, so it watches the template and the seams it stands on.
        dev.Check("project-template-selftest",
                  "a project laid out by tools/project-template/new-project.py builds, tests and passes `check --all`",
                  False, check_project_template,
                  watches=("tools/project-template/**", "tools/dev/cmd/check.py", "tools/dev/cmd/context.py",
                           "tools/dev/lib/project/presets.py", "CMakePresets.json")),
        dev.Check("review", "run the review tool's own suite (coverage math, change identity, the entry grammar)",
                  False, check_review,
                  watches=("tools/review/**", "review.py")),
        dev.Check("shader-grammar",
                  "run the shared binding corpus against both halves of the binding pass",
                  False, check_shader_grammar,
                  watches=("libs/graphics/shaped-shader-library/**",),
                  builds=("shaped-shader-library-test",)),
        dev.Check("ccrec-reader",
                  "clean-core's Python .ccrec reader reads a fresh C++ recording exactly as the C++ loader does",
                  False, check_ccrec_reader,
                  watches=("libs/base/clean-core/src/clean-core/record/**", "libs/base/clean-core/tools/ccrec*",
                           "libs/base/clean-core/tools/ccrec/**",
                           "libs/base/clean-core/tests/record/record-reader-fixture-test.cc"),
                  builds=("clean-core-test",)),
        dev.Check("sgl-prelude",
                  "SGL's prelude/builtins.sgl and slib's impl/pipeline_fields.hh are what `sgl` generates (--fix rewrites them)",
                  True, check_sgl_prelude,
                  watches=("libs/graphics/shaped-graphics-language/**", "libs/graphics/shaped-shader-library/**",
                           "libs/graphics/shaped-graphics/**"),
                  builds=("sgl",)),
        dev.Check("sgl-format",
                  "every tracked .sgl file is what `sgl format` writes (--fix formats them)",
                  True, check_sgl_format,
                  watches=("**/*.sgl", "libs/graphics/shaped-graphics-language/src/shaped-graphics-language/driver/format.*",
                           "libs/graphics/shaped-graphics-language/tools/sgl/format_command.cc"),
                  builds=("sgl",)),
        dev.Check("sgl-native-size",
                  "SGL's own SPIR-V and DXIL of the repo's shaders stay within 2% of native-size-baseline.json, in operations",
                  False, check_sgl_native_size,
                  watches=("libs/graphics/shaped-graphics-language/**", "libs/graphics/shaped-rendering/shaders/**",
                           "libs/graphics/shaped-viewer/shaders/**", "libs/graphics/shaped-viewer/tests/data/**"),
                  builds=("sgl",)),
        standard["abspaths"],
        standard["test"],
    ]


def _build_checks(ctx: Context, *, memo: dev.CheckMemo | None = None, all_presets: bool = False) -> list[dev.Check]:
    """The pre-commit registry: `Policy.checks` over the standard gates, or the standard registry when the project names none."""
    registry = ctx.policy.checks or standard_registry
    return registry(ctx, standard_checks(ctx, memo=memo, all_presets=all_presets), memo=memo, all_presets=all_presets)



# A change to one of these feeds every target, so it runs every test binary.
_BUILD_INPUTS = Watch.of([
    "**/CMakeLists.txt", "**/*.cmake", "CMakePresets.json", "tools/cmake/**",
    # The harness files that run the tests, as opposed to the rest of dev.py, which the dev-selftest-* gates cover.
    # This file is not among them: `project-template-selftest` has it gate a small project, tests and all, where every library was built anew for a line here.
    "tools/dev/lib/pipeline/test.py", "tools/dev/cmd/test.py",
])

# A change to one of these is read by no test, so it runs none.
# A file under a library that is not listed here still counts as that library, however it is named.
_PROSE = Watch.of([
    "**/*.md", "docs/**", ".claude/**", ".github/**",
    "dev.py", "review.py", "tools/dev/**", "tools/review/**", "tools/issues/**", "tools/lint/**",
    "**/.shaped-lint.yml", "**/.clang-format", "**/.clang-tidy", ".clangd", ".gitignore", ".gitattributes", ".editorconfig",
])


def _thorough_triggers(ctx: Context, preset: dev.Preset, scope: dev.ChangeScope | None,
                       candidates: list[str]) -> dict[str, list[str]]:
    """Per binary, the tests whose `rerun_on` globs the change touched, from each binary's own listing.

    A glob matching no tracked file is an error: the file it named has moved, and the test would otherwise stop running without anyone noticing.
    A whole-tree scope selects none, since `--thorough` is the spelling for every thorough test.
    """
    if scope is None:
        return {}
    # Prose is read by no test, so a glob reaching a readme beside the code it names does not rerun on it.
    paths = dev.read_by_tests(dev.touched_paths(ctx.root, scope), build_inputs=_BUILD_INPUTS, prose=_PROSE)
    tracked = dev.tracked_files(ctx.root)
    targets = {t.name: t for t in ctx.discover(preset)}
    launcher = jsr.LazyLauncher(None, None)
    chosen: dict[str, list[str]] = {}
    dead: list[str] = []
    for name in candidates:
        listing = query_listing(preset, targets[name], test_name=None, extra_args=[], root=ctx.root, launcher=launcher)
        if listing is None:
            continue
        for test in listing.tests:
            globs = list(test.get("rerun_on") or [])
            if not globs:
                continue
            watch = Watch.of(globs)
            dead += [f"  {name}: {test['name']!r}: {g!r}" for g in watch.dead_patterns(tracked)] if tracked else []
            if watch.touched_by(paths):
                chosen.setdefault(name, []).append(str(test["name"]))
    if dead:
        ctx.die("check: these rerun_on globs match no tracked file, so the rule is stale:\n" + "\n".join(dead))
    return chosen


def _run_thorough(ctx: Context, preset: dev.Preset, thorough: dict[str, list[str]],
                  *, mirror: bool, verbose: bool) -> tuple[bool, list[dict]]:
    """Each binary's thorough tests named in `thorough`, under --thorough on `preset`: whether all ran and passed, and the records.

    Counted rather than trusted: a filter that matches nothing exits 0, and a renamed test would otherwise pass unrun.
    """
    ok = True
    records: list[dict] = []
    for binary, tests in thorough.items():
        dev.ui.write_line(console.dim(f"test: {binary} --thorough for {len(tests)} test(s) that rerun on this change"))
        thorough_records = dev.test(
            [preset], [binary], root=ctx.root, test_name=None,
            extra_args=["--thorough", *(nexus_filter(t) for t in tests)],
            timeout=60.0 * THOROUGH_TIMEOUT_FACTOR, write_xml=True, mirror=mirror, verbose=verbose,
            watchdog_fraction=0.5,
            server=ctx.build_server(gate=True),
        )
        ran = sum(r["junit"]["tests"] for r in thorough_records if r.get("junit"))
        if ran < len(tests):
            dev.ui.write_line(console.red(f"test: {binary} ran {ran} of the {len(tests)} thorough test(s) selected by name"))
            ok = False
        ok = dev.report.summarize_tests(thorough_records, [preset], ctx.root, table=False) and ok
        records += thorough_records
    return ok, records


def thorough_gate(ctx: Context, scope: dev.ChangeScope | None, *, mirror: bool = False, verbose: bool = False) -> bool:
    """The thorough tests whose `rerun_on` globs `scope`'s change touched, at full strength on the default preset: whether they pass.

    The test gate runs these itself; this is for what replaces that gate's test run, as `ship`'s proof does, or a project's own test gate.
    The test binaries must be built already.
    A whole-tree scope selects none, as in the test gate.
    """
    preset = ctx.resolve_presets([ctx.default_preset_name()])[0]
    candidates = [t.name for t in ctx.discover(preset) if ctx.is_test_target(t)]
    thorough = _thorough_triggers(ctx, preset, scope, candidates)
    if not thorough:
        dev.ui.write_line(console.dim("test: no thorough test reruns on this change"))
        return True
    return _run_thorough(ctx, preset, thorough, mirror=mirror, verbose=verbose)[0]


def branch_scope(ctx: Context) -> dev.ChangeScope | None:
    """What a push of this branch sends: everything since its merge base with the integration branch, working tree included.

    None, the whole tree, when there is no base.
    """
    base = _branch_base(ctx)
    return dev.ChangeScope(since=base) if base is not None else None


def _select_test_binaries(ctx: Context, preset: dev.Preset, scope: dev.ChangeScope | None, candidates: list[str]) -> list[str]:
    """The test binaries the scope's change can affect, from the preset's target graph; all of them for a whole-tree scope.

    Reports what it skipped and, when it runs everything, which file made it.
    """
    if scope is None:
        return candidates
    paths = dev.touched_paths(ctx.root, scope)
    graph = dev.TargetGraph.load(preset.build_dir, preset.build_type, root=ctx.root)
    selection = dev.select_test_binaries_for_change(graph, paths, candidates, build_inputs=_BUILD_INPUTS, prose=_PROSE)
    if selection.everything:
        shown = "; ".join(selection.reasons[:3]) + (" ..." if len(selection.reasons) > 3 else "")
        dev.ui.write_line(console.dim(f"test: every binary runs: {shown}"))
    else:
        dev.ui.write_line(console.dim(
            f"test: {len(paths)} changed path(s) select {len(selection.binaries)} of {len(candidates)} test binaries"))
        for name in selection.skipped:
            dev.ui.write_line(console.dim(f"--- skipped {name} (the change cannot reach it) ---"))
    return selection.binaries


def _memo(ctx: Context, *, read: bool) -> dev.CheckMemo:
    return dev.CheckMemo(ctx.root, ctx.root / "build" / "check-memo.json", read=read)


def _run_gates(args: argparse.Namespace, ctx: Context, selected: list[dev.Check], scope: dev.ChangeScope | None,
               *, named: bool = False, memo: dev.CheckMemo | None = None) -> bool:
    """Select from `selected` by what `scope` touched, unless `named`, then run them and return the verdict."""
    ctx.warn_known_issues(ctx.resolve_presets(None))
    # Once, before the gates: several configure the default preset concurrently, and two configures of one stale build directory race.
    # On a current tree this is a fingerprint comparison.
    ctx.discover(ctx.resolve_presets(None)[0])
    skipped: list[dev.Check] = []
    if not named:
        try:
            chosen, paths = dev.select_checks(selected, root=ctx.root, scope=scope)
        except dev.ChangeScopeError as e:
            ctx.die(str(e))
        skipped = [c for c in selected if c not in chosen]
        selected = chosen
        if paths is not None:
            dev.ui.write_line(console.dim(
                f"check: {len(paths)} changed path(s) select {len(selected)} of {len(selected) + len(skipped)} gates"))

    return dev.run_checks(
        selected, fix=args.fix, scope=scope,
        mirror=args.mirror_output, verbose=args.verbose, no_test=args.no_test,
        build=_build_for_gates(ctx, mirror=args.mirror_output, verbose=args.verbose),
        skipped=skipped, memo=memo,
    )


def _build_for_gates(ctx: Context, *, mirror: bool, verbose: bool):
    """The one build the runner makes ahead of the gates, on the default preset.

    A target the preset does not configure (SC_BUILD_TOOLS off, say) is left out rather than failing the build; the gate that wanted it reports its own skip.
    """

    def build(targets: list[str]) -> bool:
        presets = ctx.resolve_presets([ctx.default_preset_name()])
        known = {t.name for t in ctx.discover(presets[0])}
        wanted = [t for t in targets if t in known]
        if not wanted:
            return True
        results = dev.build(presets, wanted, root=ctx.root, auto_configure=True, mirror=mirror, verbose=verbose,
                            server=ctx.build_server(gate=True))
        if not all(r.ok for r in results):
            dev.report.print_build_failure(results, presets, ctx.root)
            return False
        return True

    return build


def run(args: argparse.Namespace, ctx: Context) -> None:
    # Every gate build and test run asks the environment, so that is where the flags go (Context.build_server).
    build_server.export(a.server_flag(args))
    # Every gate resolves its presets through the context, so a pinned toolset set here reaches each of them.
    ctx.toolset = args.toolset
    # A deliberate full run (--all) and a gate named on the command line bypass the memo's reads, unless --memo asks; both still record.
    memo = _memo(ctx, read=args.memo or not (args.all or bool(args.names)))
    try:
        checks = _build_checks(ctx, memo=memo, all_presets=args.all_presets)
        dev.validate_checks(checks, root=ctx.root)
    except dev.CheckRegistryError as e:
        ctx.die(str(e))
    if args.list:
        dev.list_checks(checks)
        sys.exit(0)

    by_name = {c.name: c for c in checks}
    if args.names:
        for name in args.names:
            if name not in by_name:
                ctx.die(f"unknown check {name!r}. Available: {', '.join(by_name)}")
        # Registry order, not the order the names were typed.
        # The sequence is a correctness property, so `check format lint --fix` must not silently undo it.
        wanted = set(args.names)
        selected = [c for c in checks if c.name in wanted]
    else:
        selected = list(checks)
    for name in args.skip:
        if name not in by_name:
            ctx.die(f"unknown check {name!r}. Available: {', '.join(by_name)}")
    selected = [c for c in selected if c.name not in args.skip and (c.requires_green or not args.slow)]

    # Default: everything changed against the default branch's merge base, working tree included.
    # There is no working-tree fallback: a gate scoped to dirty files empties as you commit, so the run right before
    # pushing would inspect nothing and report green.
    # Without a base the default has no meaning, and an explicit scope flag is required instead.
    explicit = args.since is not None or args.commit is not None or args.all or args.dirty_only
    base = None if explicit else _branch_base(ctx)
    if not explicit and base is None:
        ctx.die(f"check found no merge base with origin/{ctx.policy.default_branch} (or {ctx.policy.default_branch}, "
                "off it) to scope its gates to; "
                "fetch origin, or pass --since <rev>, --commit <rev>, --dirty-only or --all")
    scope = a.scope_from_args(args, default_since=base)
    if scope is not None and scope.revision is not None:
        # Fail on a bad revision here, rather than once a gate is already running.
        try:
            dev.resolve_range(ctx.root, scope.revision)
        except dev.ChangeScopeError as e:
            ctx.die(str(e))
    if scope is not None and scope.since is not None:
        # Same, for the branch-base kind: changed_files raises on an unresolvable base, and a gate is a bad place to
        # discover that.
        try:
            dev.require_revision(ctx.root, scope.since)
        except dev.ChangeScopeError as e:
            ctx.die(str(e))

    # A gate named on the command line runs whatever the change touched; the registry walk is what selection narrows.
    # Without `--fix` no gate writes what git would list, so the choice of gates and each gate share one look at what is not committed.
    with contextlib.nullcontext() if args.fix else git_files.held():
        ok = _run_gates(args, ctx, selected, scope, named=bool(args.names), memo=memo)
    sys.exit(0 if ok else 1)
