#!/usr/bin/env -S uv run
# /// script
# requires-python = ">=3.14"
# ///

"""Self-test for tools/dev/lib/quality/checks.py — the order `run_checks` runs a gate selection in.

Every static gate must run whatever another says, so that one run names all that is wrong, and a red one must keep the tests from running.
Nothing else exercises it, and a regression only shows as a round more for each finding, never as a wrong verdict.

Kept out of `dev.py test`, which drives the C++ nexus suites; this is Python tooling testing Python tooling.

    uv run tools/dev/checks-self-test.py [-v]
"""

from __future__ import annotations

import subprocess
import sys
import tempfile
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))

from tools.dev.lib.core import git_files  # noqa: E402
from tools.dev.lib.quality.checks import Check, run_checks  # noqa: E402
from tools.dev.lib.quality.memo import CheckMemo  # noqa: E402

VERBOSE = "-v" in sys.argv


def gate(log: list[str], name: str, *, ok: bool = True, builds: tuple[str, ...] = (), fix: bool = False, slow: bool = False) -> Check:
    def run(**_: object) -> bool:
        log.append(name)
        return ok

    return Check(name=name, description=name, supports_fix=fix, run=run, always=True, builds=builds, requires_green=slow)


def selection(log: list[str], *, cheap_ok: bool) -> tuple[list[Check], callable]:
    checks = [
        gate(log, "cheap-a"),
        gate(log, "cheap-b", ok=cheap_ok),
        gate(log, "needs-build", builds=("target",)),
        gate(log, "fixer", fix=True),
    ]

    def build(targets: list[str]) -> bool:
        log.append("build:" + ",".join(targets))
        return True

    return checks, build


def run(checks: list[Check], build: callable, *, no_test: bool = True) -> bool:
    return run_checks(checks, fix=True, scope=None, mirror=False, verbose=False, no_test=no_test, build=build)


def test_a_failing_static_gate_stops_no_other_one_and_every_slow_one() -> None:
    log: list[str] = []
    checks, build = selection(log, cheap_ok=False)
    checks += [gate(log, "test", slow=True, builds=("program",))]
    assert not run(checks, build, no_test=False)
    assert sorted(log[:2]) == ["cheap-a", "cheap-b"], log
    assert log[2:] == ["build:target", "needs-build", "fixer"], log


def test_a_failing_static_gate_gives_the_others_all_their_time() -> None:
    from tools.dev.lib.core import fail_fast

    grace, fail_fast.GRACE_S = fail_fast.GRACE_S, 0.05
    log: list[str] = []

    def slow_one(**_: object) -> bool:
        time.sleep(0.3)
        log.append("aborted" if fail_fast.aborted() else "whole")
        return True

    def red_by_its_child(**_: object) -> bool:
        fail_fast.note_failure("child")
        return False

    try:
        checks = [Check(name=n, description=n, supports_fix=False, run=r, always=True)
                  for n, r in (("red", red_by_its_child), ("slow", slow_one))]
        assert not run_checks(checks, fix=False, scope=None, mirror=False, verbose=False, no_test=True)
        assert log == ["whole"], log
    finally:
        fail_fast.GRACE_S = grace


def test_a_green_run_builds_after_the_build_free_gates_and_fixes_last() -> None:
    log: list[str] = []
    checks, build = selection(log, cheap_ok=True)
    assert run(checks, build)
    assert sorted(log[:2]) == ["cheap-a", "cheap-b"], log
    assert log[2:] == ["build:target", "needs-build", "fixer"], log


def test_every_slow_gate_runs_after_the_static_ones_its_targets_built_first() -> None:
    log: list[str] = []
    checks, build = selection(log, cheap_ok=True)
    checks += [gate(log, "test", slow=True), gate(log, "own-slow", slow=True, builds=("program",))]
    assert run(checks, build, no_test=False)
    assert log[4:] == ["fixer", "build:program", "test", "own-slow"], log
    log.clear()
    assert run(checks, build)
    assert "own-slow" not in log and "build:program" not in log, log


def test_check_slow_selects_the_whole_slow_tail_and_skip_leaves_one_out() -> None:
    import argparse
    import types

    from tools.dev.cmd import check

    names: list[str] = []
    parser = argparse.ArgumentParser()
    check.add_parser(parser.add_subparsers())
    log: list[str] = []
    gates = [gate(log, "static"), gate(log, "test", slow=True), gate(log, "own-slow", slow=True)]

    def die(message: str) -> None:
        raise AssertionError(message)

    ctx = types.SimpleNamespace(root=Path("."), die=die, toolset=None, policy=types.SimpleNamespace(default_branch="main"))
    saved = (check._build_checks, check._memo, check._run_gates, check.dev.validate_checks)
    check._build_checks = lambda *a, **k: gates
    check._memo = lambda *a, **k: None
    check.dev.validate_checks = lambda *a, **k: None
    check._run_gates = lambda args, ctx, selected, scope, **k: names.extend(c.name for c in selected) or True
    try:
        for argv, expected in ((["--slow"], ["test", "own-slow"]), (["--slow", "--skip", "test"], ["own-slow"]), ([], ["static", "test", "own-slow"])):
            names.clear()
            try:
                check.run(parser.parse_args(["check", "--all", *argv]), ctx)
            except SystemExit as e:
                assert e.code == 0, e.code
            assert names == expected, (argv, names)
    finally:
        check._build_checks, check._memo, check._run_gates, check.dev.validate_checks = saved


def test_a_fixer_s_pass_is_kept_for_the_files_it_left() -> None:
    def git(*argv: str) -> None:
        subprocess.run(["git", "-C", str(root), *argv], check=True, capture_output=True)

    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as folder:
        root = Path(folder)
        git("init", "-q")
        (root / "a.md").write_text("as committed", encoding="utf-8")
        git("add", "-A")
        git("-c", "user.name=t", "-c", "user.email=t@t", "commit", "-qm", "x")
        (root / "a.md").write_text("edited", encoding="utf-8")
        runs: list[str] = []

        def fixer(**_: object) -> bool:
            runs.append((root / "a.md").read_text(encoding="utf-8"))
            (root / "a.md").write_text("fixed", encoding="utf-8")
            (root / "made.md").write_text("fixed", encoding="utf-8")
            return True

        def once() -> None:
            memo = CheckMemo(root, root / ".git" / "memo.json")
            with git_files.held():
                git_files.untracked(root)
                assert run_checks([Check(name="fixer", description="", supports_fix=True, run=fixer, watches=("*.md",))],
                                  fix=True, scope=None, mirror=False, verbose=False, no_test=True, memo=memo)

        once()
        assert runs == ["edited"], runs
        once()
        assert runs == ["edited"], "nothing was written since, so it has nothing to do"
        (root / "made.md").write_text("broken", encoding="utf-8")
        once()
        assert len(runs) == 2, "a file it made counts as it was then"


def main() -> int:
    tests = [v for k, v in globals().items() if k.startswith("test_")]
    failures = 0
    for t in tests:
        try:
            t()
            if VERBOSE:
                print(f"ok   {t.__name__}")
        except AssertionError as e:
            failures += 1
            print(f"FAIL {t.__name__}: {e}")
    print(f"checks-self-test: {len(tests) - failures} of {len(tests)} passed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
