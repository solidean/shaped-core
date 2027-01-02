#!/usr/bin/env -S uv run
# /// script
# requires-python = ">=3.14"
# ///

"""Self-test for tools/dev/cmd/ship.py's reading of a failed push, and of a merge that conflicts in generated files.

Only a remote that moved is answered by merging and gating again; a refusal by the server is final, and ship must stop with git's own words.
Captured git output pins the classification, and live pushes against local bare repositories check it against the git on this machine.

    uv run tools/dev/ship-self-test.py [-v]
"""

from __future__ import annotations

import argparse
import os
import subprocess
import sys
import tempfile
import time
import traceback
import types
from pathlib import Path
from typing import Callable

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))

from tools.dev.cmd import Generated, ship  # noqa: E402
from tools.dev.lib.core import step_times  # noqa: E402
from tools.dev.lib.core.step_times import StepTimes  # noqa: E402

VERBOSE = "-v" in sys.argv

# Nothing here is the user's own: their settings may sign, or run hooks, and another program that holds the file for a moment fails a test.
os.environ["GIT_CONFIG_GLOBAL"] = "/dev/null"

# Captured from git 2.56 pushing to a remote that gained a commit the pusher has not fetched.
FETCH_FIRST = """\
To C:/tmp/remote.git
 ! [rejected]        main -> main (fetch first)
error: failed to push some refs to 'C:/tmp/remote.git'
hint: Updates were rejected because the remote contains work that you do not
hint: have locally. This is usually caused by another repository pushing to
hint: the same ref. If you want to integrate the remote changes, use
hint: 'git pull' before pushing again.
hint: See the 'Note about fast-forwards' in 'git push --help' for details.
"""

# The same after a fetch: the remote's commit is known, and the local branch does not contain it.
NON_FAST_FORWARD = """\
To C:/tmp/remote.git
 ! [rejected]        main -> main (non-fast-forward)
error: failed to push some refs to 'C:/tmp/remote.git'
hint: Updates were rejected because the tip of your current branch is behind
hint: its remote counterpart. If you want to integrate the remote changes,
hint: use 'git pull' before pushing again.
hint: See the 'Note about fast-forwards' in 'git push --help' for details.
"""

# GitHub refusing a push to a protected branch: "rejected" appears, and no merge helps.
HOOK_DECLINED = """\
remote: error: GH006: Protected branch update failed for refs/heads/main.
remote: error: Changes must be made through a pull request.
To github.com:example/repo.git
 ! [remote rejected]   main -> main (protected branch hook declined)
error: failed to push some refs to 'github.com:example/repo.git'
"""

# Captured from git 2.56 against a pre-receive hook that prints one line and exits 1; git pads a `remote:` line with spaces.
PRE_RECEIVE_DECLINED = """\
remote: pushes to main are closed        \n\
To C:/tmp/remote.git
 ! [remote rejected] main -> main (pre-receive hook declined)
error: failed to push some refs to 'C:/tmp/remote.git'
"""

AUTH_FAILED = """\
remote: Permission to example/repo.git denied to someone.
fatal: unable to access 'https://github.com/example/repo.git/': The requested URL returned error: 403
"""

UNREACHABLE = """\
ssh: connect to host github.com port 22: Connection timed out
fatal: Could not read from remote repository.

Please make sure you have the correct access rights
and the repository exists.
"""

# Two refs, one behind and one refused by the server: the refusal still makes the whole push final.
MIXED = """\
To C:/tmp/remote.git
 ! [rejected]        main -> main (fetch first)
 ! [remote rejected] release -> release (pre-receive hook declined)
error: failed to push some refs to 'C:/tmp/remote.git'
"""


def test_a_remote_that_moved_is_merged_and_gated_again() -> None:
    assert ship._is_rejected(FETCH_FIRST)
    assert ship._is_rejected(NON_FAST_FORWARD)


def test_a_refusal_by_the_server_is_final() -> None:
    for text in (HOOK_DECLINED, PRE_RECEIVE_DECLINED, AUTH_FAILED, UNREACHABLE, MIXED, ""):
        assert not ship._is_rejected(text), text


def test_a_stale_lease_is_no_moved_remote() -> None:
    assert not ship._is_rejected(" ! [rejected]        main -> main (stale info)\n")


def test_closes_takes_several_issues_repeated_or_comma_separated() -> None:
    parser = argparse.ArgumentParser()
    ship.add_parser(parser.add_subparsers())
    closes = parser.parse_args(["ship", "--closes", "a", "--closes", "b,c", "--closes", "a"]).closes
    assert ship.closed_ids(closes) == ["a", "b", "c"], closes
    assert ship.closed_ids(parser.parse_args(["ship"]).closes) == []


# ---------------------------------------------------------------------------
# Live pushes, through the same git invocation ship uses

def _git(cwd: Path, *argv: str) -> str:
    proc = subprocess.run(["git", "-C", str(cwd), *argv], capture_output=True, text=True, encoding="utf-8")
    assert proc.returncode == 0, f"git {' '.join(argv)}: {proc.stderr}"
    return proc.stdout


def _clone(base: Path, remote: Path, name: str) -> Path:
    _git(base, "clone", "-q", str(remote), name)
    repo = base / name
    _git(repo, "config", "user.name", "T")
    _git(repo, "config", "user.email", "t@example.com")
    _git(repo, "config", "core.autocrlf", "false")
    return repo


def _commit(repo: Path, name: str) -> None:
    (repo / name).write_text(name + "\n", encoding="utf-8")
    _git(repo, "add", name)
    _git(repo, "commit", "-q", "-m", name)


def _world(base: Path) -> tuple[Path, Path]:
    """A bare remote with one commit on main, and a clone of it."""
    remote = base / "remote.git"
    _git(base, "init", "-q", "--bare", "-b", "main", str(remote))
    seed = _clone(base, remote, "seed")
    _git(seed, "checkout", "-q", "-b", "main")
    _commit(seed, "c1")
    _git(seed, "push", "-q", "origin", "main")
    return remote, _clone(base, remote, "mine")


def test_live_a_moved_remote_is_answered_by_a_merge(base: Path) -> None:
    remote, mine = _world(base)
    other = _clone(base, remote, "other")
    _commit(other, "theirs")
    _git(other, "push", "-q", "origin", "main")
    _commit(mine, "mine")
    pushed = ship._git(mine, "push", "origin", "main")
    assert pushed.returncode != 0 and ship._is_rejected(pushed.stdout + pushed.stderr), pushed.stderr
    _git(mine, "fetch", "-q", "origin")
    pushed = ship._git(mine, "push", "origin", "main")
    assert pushed.returncode != 0 and ship._is_rejected(pushed.stdout + pushed.stderr), pushed.stderr


def test_live_a_declining_hook_is_final(base: Path) -> None:
    remote, mine = _world(base)
    hook = remote / "hooks" / "pre-receive"
    hook.write_text("#!/bin/sh\necho 'pushes to main are closed'\nexit 1\n", encoding="utf-8", newline="\n")
    hook.chmod(0o755)
    _commit(mine, "mine")
    pushed = ship._git(mine, "push", "origin", "main")
    text = pushed.stdout + pushed.stderr
    assert pushed.returncode != 0 and "pushes to main are closed" in text, text
    assert "[remote rejected]" in text and not ship._is_rejected(text), text


def _ship_while_main_moves(base: Path, gates_merges: bool, tries_merge: Callable[..., bool] | None = None) -> tuple[list[str], str]:
    """The gates `ship` ran while another push landed during the first, and the remote's commits after it."""
    remote, mine = _world(base)
    other = _clone(base, remote, "other")
    _commit(mine, "mine")
    gates: list[str] = []

    def fake_dev(ctx, *argv: str) -> int:
        if argv[0] == "check":
            gates.append(" ".join(argv))
            if len(gates) == 1:
                _commit(other, "theirs")
                _git(other, "push", "-q", "origin", "main")
        return 0

    def die(message: str) -> None:
        raise AssertionError(message)

    parser = argparse.ArgumentParser()
    ship.add_parser(parser.add_subparsers())
    ctx = types.SimpleNamespace(root=mine, die=die, policy=types.SimpleNamespace(
        ship_gates_merges=gates_merges, ship_tries_merge=tries_merge, build_server=None, ship_after_hours=0.0, ship_at_once=(), generated=()))
    real, ship._dev = ship._dev, fake_dev
    real_captured, ship._dev_captured = ship._dev_captured, lambda ctx, *argv: (0, "")
    try:
        ship.run(parser.parse_args(["ship"]), ctx)
    finally:
        ship._dev = real
        ship._dev_captured = real_captured
    return gates, _git(remote, "log", "--format=%s", "main")


def test_live_a_project_that_trusts_merges_gates_its_change_once(base: Path) -> None:
    gates, log = _ship_while_main_moves(base, gates_merges=False)
    assert gates == ["check --fix --no-test", "check --slow"], gates
    assert "mine" in log.split("\n") and "theirs" in log.split("\n"), log


def test_live_a_merge_is_tried_before_it_is_pushed(base: Path) -> None:
    tried: list[str] = []

    def tries(ctx, before: str) -> bool:
        tried.append(_git(ctx.root, "log", "-1", "--format=%s", before).strip())
        return True

    _, log = _ship_while_main_moves(base, gates_merges=False, tries_merge=tries)
    assert tried == ["mine"], tried
    assert "mine" in log.split("\n") and "theirs" in log.split("\n"), log


def test_live_a_merge_that_does_not_build_is_not_pushed(base: Path) -> None:
    said = ""
    try:
        _ship_while_main_moves(base, gates_merges=False, tries_merge=lambda ctx, before: False)
    except AssertionError as e:
        said = str(e)
    assert "nothing was pushed" in said, said
    log = _git(base / "remote.git", "log", "--format=%s", "main")
    assert "mine" not in log.split("\n") and "theirs" in log.split("\n"), log


def _ship_over_a_merge(base: Path, is_red: Callable[[Path], bool], gates_merges: bool = False) -> tuple[list[str], str, str]:
    """What each slow gate saw where the remote had a commit before ship began, what ship said, and the branch afterwards."""
    remote, mine = _world(base)
    other = _clone(base, remote, "other")
    _commit(other, "theirs")
    _git(other, "push", "-q", "origin", "main")
    _commit(mine, "mine")
    saw: list[str] = []
    said: list[str] = []

    def fake_dev(ctx, *argv: str) -> int:
        if argv[:2] != ("check", "--slow"):
            return 0
        saw.append(" ".join(n for n in ("mine", "theirs") if (mine / n).exists()))
        return 1 if is_red(mine) else 0

    def die(message: str) -> None:
        raise AssertionError(message)

    parser = argparse.ArgumentParser()
    ship.add_parser(parser.add_subparsers())
    ctx = types.SimpleNamespace(root=mine, die=die, policy=types.SimpleNamespace(
        ship_gates_merges=gates_merges, ship_tries_merge=None, build_server=None, ship_after_hours=0.0, ship_at_once=(), generated=()))
    real, ship._dev = ship._dev, fake_dev
    real_captured, ship._dev_captured = ship._dev_captured, lambda ctx, *argv: (0, "")
    real_say, ship._say = ship._say, said.append
    try:
        ship.run(parser.parse_args(["ship"]), ctx)
    except AssertionError as e:
        said.append(str(e))
    finally:
        ship._dev, ship._dev_captured, ship._say = real, real_captured, real_say
    return saw, "\n".join(said), _git(mine, "branch", "--show-current").strip() + " " + " ".join(sorted(p.name for p in mine.iterdir() if p.is_file()))


def test_live_what_the_remote_had_is_gated_with_the_change(base: Path) -> None:
    saw, said, _ = _ship_over_a_merge(base, lambda repo: False)
    assert saw == ["mine theirs"] and "whose" not in said and "IT IS" not in said, (saw, said)
    assert "mine" in _git(base / "remote.git", "log", "--format=%s", "main").split("\n")


def test_live_a_red_gate_says_that_it_is_what_came_in(base: Path) -> None:
    saw, said, after = _ship_over_a_merge(base, lambda repo: (repo / "theirs").exists())
    assert saw == ["mine theirs", "mine"] and "IT IS WHAT CAME IN" in said and "nothing was pushed" in said, (saw, said)
    assert after == "main c1 mine theirs", after


def test_live_a_red_gate_says_that_it_is_the_change(base: Path) -> None:
    saw, said, after = _ship_over_a_merge(base, lambda repo: (repo / "mine").exists())
    assert saw == ["mine theirs", "mine"] and "IT IS THIS CHANGE" in said, (saw, said)
    assert after == "main c1 mine theirs", after


def _wait(repo: Path, hours: float = 1.0, *argv: str) -> str | None:
    ctx = types.SimpleNamespace(root=repo, policy=types.SimpleNamespace(ship_after_hours=hours, ship_at_once=("**/*.md",)))
    return ship._wait_of(ctx, "main")


def _commit_aged(repo: Path, name: str, minutes: int) -> None:
    (repo / name).parent.mkdir(exist_ok=True)
    _commit(repo, name)
    _git(repo, "commit", "-q", "--amend", "--no-edit", f"--date=@{int(time.time()) - minutes * 60}")


def test_live_work_waits_until_its_oldest_commit_is_old_enough(base: Path) -> None:
    _, mine = _world(base)
    assert _wait(mine) is None, "nothing is unpushed"
    _commit_aged(mine, "a.cc", 20)
    said = _wait(mine)
    assert said is not None and "20 minutes old" in said and "--now" in said, said
    assert _wait(mine, hours=0.0) is None, "a project that does not want it"
    _commit_aged(mine, "b.cc", 61)
    assert _wait(mine) is None
    # Amended or not, it is as old as it was when it was first written.
    _git(mine, "commit", "-q", "--amend", "-m", "again")
    assert _wait(mine) is None
    _commit_aged(mine, "c.cc", 1)
    assert _wait(mine) is None, "the oldest counts"


def test_live_text_waits_for_nothing(base: Path) -> None:
    _, mine = _world(base)
    _commit_aged(mine, "a.md", 1)
    _commit_aged(mine, "docs/b.md", 1)
    assert _wait(mine) is None
    _commit_aged(mine, "a.cc", 1)
    assert _wait(mine) is not None


def test_live_what_others_pushed_is_no_work_of_ours(base: Path) -> None:
    remote, mine = _world(base)
    other = _clone(base, remote, "other")
    _commit_aged(other, "theirs.cc", 300)
    _git(other, "push", "-q", "origin", "main")
    _commit_aged(mine, "mine.cc", 5)
    _git(mine, "pull", "-q", "--no-rebase", "--no-edit")
    said = _wait(mine)
    assert said is not None and "5 minutes old" in said, said


def test_live_a_ship_that_has_to_wait_gates_nothing_and_now_goes_past_it(base: Path) -> None:
    remote, mine = _world(base)
    _commit_aged(mine, "mine.cc", 5)
    gates: list[str] = []

    def fake_dev(ctx, *argv: str) -> int:
        gates.append(argv[0])
        return 0

    def die(message: str) -> None:
        raise AssertionError(message)

    parser = argparse.ArgumentParser()
    ship.add_parser(parser.add_subparsers())
    ctx = types.SimpleNamespace(root=mine, die=die, policy=types.SimpleNamespace(
        ship_gates_merges=False, ship_tries_merge=None, build_server=None, ship_after_hours=1.0, ship_at_once=(), generated=()))
    real, ship._dev = ship._dev, fake_dev
    real_captured, ship._dev_captured = ship._dev_captured, lambda ctx, *argv: (gates.append(argv[0]), (0, ""))[1]
    said: list[str] = []
    real_ui, ship.dev.ui.write_line = ship.dev.ui.write_line, said.append
    code = None
    try:
        try:
            ship.run(parser.parse_args(["ship"]), ctx)
        except SystemExit as e:
            code = e.code
        # It is no error, and who chains a command behind it has to see that nothing was pushed.
        assert code == 1 and "NOT YET" in said[0] and "ERROR" not in said[0] and gates == [], (code, said, gates)
        ship.run(parser.parse_args(["ship", "--now"]), ctx)
    finally:
        ship._dev, ship._dev_captured, ship.dev.ui.write_line = real, real_captured, real_ui
    assert "check" in gates and "mine.cc" in _git(remote, "log", "--format=%s", "main").split("\n"), gates


def test_live_a_merge_is_gated_statically_by_default(base: Path) -> None:
    gates, log = _ship_while_main_moves(base, gates_merges=True)
    assert gates == ["check --fix --no-test", "check --slow", "check --fix --no-test"], gates
    assert "mine" in log.split("\n") and "theirs" in log.split("\n"), log


def _ship_with(base: Path, dev: Callable[..., int], closes: str = "") -> tuple[list[str], str, Path]:
    """Ships one commit where `dev(root, *argv)` answers each command of dev.py: the commands in their order, what ship died of, and the clone."""
    _, mine = _world(base)
    _commit(mine, "mine")
    asked: list[str] = []

    class Died(Exception):
        pass

    def die(message: str) -> None:
        raise Died(message)

    def answer(ctx, *argv: str) -> int:
        asked.append(" ".join(argv))
        return dev(ctx.root, *argv)

    parser = argparse.ArgumentParser()
    ship.add_parser(parser.add_subparsers())
    ctx = types.SimpleNamespace(root=mine, die=die, policy=types.SimpleNamespace(
        ship_gates_merges=False, ship_tries_merge=None, build_server=None, ship_after_hours=0.0, ship_at_once=(), generated=()))
    real, ship._dev = ship._dev, answer
    real_captured, ship._dev_captured = ship._dev_captured, lambda ctx, *argv: (answer(ctx, *argv), "1 finding in 1 file (1 fixable with --fix)")
    died = ""
    try:
        ship.run(parser.parse_args(["ship", *(["--closes", closes] if closes else [])]), ctx)
    except Died as e:
        died = str(e)
    finally:
        ship._dev = real
        ship._dev_captured = real_captured
    return asked, died, mine


def test_live_a_red_first_look_stops_ship_before_all_else(base: Path) -> None:
    asked, died, mine = _ship_with(base, lambda root, *argv: int(argv[0] == "issues"), closes="bug-x")
    assert sorted(a.split()[0] for a in asked) == ["format", "issues", "lint"] and "issues check" in asked, asked
    assert "issues failed" in died and "to commit" not in died, died
    assert _git(mine, "log", "-1", "--format=%s").strip() == "mine"


def test_live_what_the_first_look_can_fix_is_fixed_and_left_to_commit(base: Path) -> None:
    def fixes(root: Path, *argv: str) -> int:
        if argv[0] == "lint" and "--fix" in argv:
            (root / "mine").write_text("fixed", encoding="utf-8")
        return int(argv[0] != "issues")

    asked, died, _ = _ship_with(base, fixes)
    assert "shaped-lint, format failed" in died and "to commit:\n   M mine" in died, died
    assert [a.split()[0] for a in asked[3:]] == ["lint", "format"] and "--fix" in asked[3] and "--check-only" not in asked[4], asked


def test_live_nothing_is_looked_at_where_only_a_submodule_has_work(base: Path) -> None:
    _, mine = _world(base)

    def unasked(ctx, *argv: str) -> tuple[int, str]:
        raise AssertionError(argv)

    real, ship._dev_captured = ship._dev_captured, unasked
    try:
        ship._first_look(types.SimpleNamespace(root=mine), "main")
    finally:
        ship._dev_captured = real


def test_live_closes_are_one_call_and_one_commit_of_what_they_changed(base: Path) -> None:
    def closes(root: Path, *argv: str) -> int:
        if argv[:2] == ("issues", "close"):
            # As the tracker leaves it: a file that git moved and that was written since, one that links to it, and a new one.
            _git(root, "mv", "c1", "closed c1")
            for name in ("closed c1", "mine", "\u00fcber"):
                (root / name).write_text("closed", encoding="utf-8")
        return 0

    asked, died, mine = _ship_with(base, closes, closes="bug-x,feat-y")
    assert not died, died
    assert [a for a in asked if a.startswith("issues close")] == ["issues close bug-x feat-y --resolution fixed"], asked
    said = _git(mine, "-c", "core.quotepath=off", "show", "--no-renames", "--name-only", "--format=%s", "HEAD").split("\n")
    assert said[0].startswith("issues: close bug-x, feat-y") and set(filter(None, said[1:])) == {"c1", "closed c1", "mine", "\u00fcber"}, said
    assert not _git(mine, "status", "--porcelain")


# Writes total.txt from the files under parts/, as an overview is written from measurements; `stray` writes another file too.
GENERATOR = """\
import pathlib, sys
if "fail" in sys.argv: sys.exit("no such measurement")
parts = sorted(p.read_text() for p in pathlib.Path("parts").iterdir())
assert not any("<<<<" in p.read_text() for p in pathlib.Path(".").glob("*.txt")), "markers"
pathlib.Path("total.txt").write_text("".join(parts), newline="\\n")
if "stray" in sys.argv: pathlib.Path("README").write_text("changed", newline="\\n")
"""


def _ship_over_generated(base: Path, *flags: str, also: bool = False) -> tuple[Path, Path, str]:
    """Ships while the remote has gained a commit that conflicts in the generated total.txt, and in hand.txt with `also`:
    this clone, the remote, and what ship died of."""
    remote, mine = _world(base)

    def put(repo: Path, part: str) -> None:
        (repo / "parts").mkdir(exist_ok=True)
        (repo / "parts" / part).write_text(f"{part}\n", encoding="utf-8", newline="\n")
        subprocess.run([sys.executable, "generate.py"], cwd=repo, check=True)
        if also:
            (repo / "hand.txt").write_text(f"by hand, {part}\n", encoding="utf-8", newline="\n")
        _git(repo, "add", "-A")
        _git(repo, "commit", "-q", "-m", part)

    (mine / "generate.py").write_text(GENERATOR, encoding="utf-8", newline="\n")
    (mine / "README").write_text("as it was", encoding="utf-8", newline="\n")
    put(mine, "first")
    _git(mine, "push", "-q", "origin", "main")
    other = _clone(base, remote, "other")
    put(other, "theirs")
    _git(other, "push", "-q", "origin", "main")
    put(mine, "mine")

    class Died(Exception):
        pass

    def die(message: str) -> None:
        raise Died(message)

    generated = Generated(paths=("total.txt",), command=(sys.executable, "generate.py", *flags))
    parser = argparse.ArgumentParser()
    ship.add_parser(parser.add_subparsers())
    ctx = types.SimpleNamespace(root=mine, die=die, policy=types.SimpleNamespace(
        ship_gates_merges=False, ship_tries_merge=None, build_server=None, ship_after_hours=0.0, ship_at_once=(), generated=(generated,)))
    real, ship._dev = ship._dev, lambda ctx, *argv: 0
    real_captured, ship._dev_captured = ship._dev_captured, lambda ctx, *argv: (0, "")
    died = ""
    try:
        ship.run(parser.parse_args(["ship"]), ctx)
    except Died as e:
        died = str(e)
    finally:
        ship._dev = real
        ship._dev_captured = real_captured
    return mine, remote, died


def test_live_a_conflict_in_generated_files_alone_is_written_again(base: Path) -> None:
    mine, remote, died = _ship_over_generated(base)
    assert not died, died
    assert _git(remote, "show", "main:total.txt") == "first\nmine\ntheirs\n", _git(remote, "show", "main:total.txt")
    assert len(_git(remote, "log", "-1", "--format=%P", "main").split()) == 2, "the merge is a merge commit"
    assert not _git(mine, "status", "--porcelain")


def test_live_a_conflict_beside_generated_files_stops_ship(base: Path) -> None:
    mine, remote, died = _ship_over_generated(base, also=True)
    assert "resolve it" in died and "hand.txt" in died, died
    assert "<<<<" in (mine / "hand.txt").read_text(encoding="utf-8") and "<<<<" in (mine / "total.txt").read_text(encoding="utf-8")
    assert "mine" not in _git(remote, "log", "--format=%s", "main").split("\n")


def test_live_a_generator_that_fails_leaves_the_merge_open(base: Path) -> None:
    mine, remote, died = _ship_over_generated(base, "fail")
    assert "no such measurement" in died and "left open" in died, died
    assert (mine / ".git" / "MERGE_HEAD").exists()
    assert "mine" not in _git(remote, "log", "--format=%s", "main").split("\n")


def test_live_a_generator_that_writes_another_file_stops_ship(base: Path) -> None:
    _, remote, died = _ship_over_generated(base, "stray")
    assert "README" in died, died
    assert "mine" not in _git(remote, "log", "--format=%s", "main").split("\n")


# ---------------------------------------------------------------------------

def test_times_of_other_processes_are_in_the_step_they_ran_in() -> None:
    times = StepTimes()
    times.begin("first")
    times.begin("second")
    subprocess.run([sys.executable, "-c", "from tools.dev.lib.core import step_times as t; t.note('long', 2); t.note('short', 0.1); t.note('rare', 0.2, always=True)"],
                   cwd=Path(__file__).resolve().parents[2], check=True)
    times.begin("first")
    lines = times.end()
    assert len(lines) == 4 and "first (2 times)" in lines[1] and "long 2.0" in lines[2] and "short" not in "".join(lines), lines
    assert lines[3].strip() == "rare: 0.2 s", lines
    step_times.note("nobody listens", 1)


def main() -> int:
    tests = [v for k, v in globals().items() if k.startswith("test_")]
    failures = 0
    for t in tests:
        try:
            if t.__name__.startswith("test_live_"):
                with tempfile.TemporaryDirectory(prefix="ship-self-test-") as tmp:
                    t(Path(tmp).resolve())
            else:
                t()
            if VERBOSE:
                print(f"ok   {t.__name__}")
        except Exception as e:  # noqa: BLE001 — a self-test reports every failure rather than stopping at the first
            failures += 1
            print(f"FAIL {t.__name__}: {type(e).__name__}: {e}" + (f"\n{traceback.format_exc()}" if VERBOSE else ""))
    print(f"ship-self-test: {len(tests) - failures} of {len(tests)} passed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
