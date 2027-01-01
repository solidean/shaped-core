#!/usr/bin/env -S uv run
# /// script
# requires-python = ">=3.14"
# ///

"""Self-test for tools/dev/lib/core/git_files.py — it lists the files that `git ls-files --cached --others --exclude-standard` lists.

    uv run tools/dev/git-files-self-test.py [-v]
"""

from __future__ import annotations

import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))

from tools.dev.lib.core import git_files  # noqa: E402

VERBOSE = "-v" in sys.argv


def git(root: Path, *argv: str) -> str:
    return subprocess.run(["git", "-C", str(root), *argv], capture_output=True, check=True).stdout.decode("utf-8")


def write(root: Path, *names: str) -> None:
    for name in names:
        (root / name).parent.mkdir(parents=True, exist_ok=True)
        (root / name).write_text("x", encoding="utf-8")


def as_git_says(root: Path, *argv: str) -> list[str]:
    return sorted({n for n in git(root, "ls-files", "-z", *argv, "--exclude-standard").split("\0") if n})


def checkout(root: Path) -> None:
    git(root, "init", "-q")
    write(root, "a.md", "lib/b.cc", "lib/deep/c.md", "gone.cc", "was.cc", ".gitignore")
    (root / ".gitignore").write_text("build/\n*.log\n", encoding="utf-8")
    git(root, "add", "-A")
    git(root, "-c", "user.name=t", "-c", "user.email=t@t", "commit", "-qm", "x")
    write(root, "new.md", "lib/new one.cc", "lib/added.cc", "lib/deep/ü.md", "build/out.cc", "lib/x.log", "other/d.cc")
    git(root, "add", "lib/added.cc")
    git(root, "mv", "was.cc", "is.cc")
    (root / "gone.cc").unlink()
    write(root, "nested/e.cc")
    git(root / "nested", "init", "-q")


def test_it_lists_what_ls_files_lists(root: Path) -> None:
    checkout(root)
    for at in (root, root / "lib"):
        assert git_files.untracked(at) == as_git_says(at, "--others"), (at, git_files.untracked(at))
        assert git_files.listed(at) == as_git_says(at, "--cached", "--others"), at
    for specs in (("*.md",), ("lib",), ("lib/",), ("lib", "*.md"), ("a.md",), ("lib/deep", "new.md"), ("none",)):
        expected = sorted({n for n in git(root, "ls-files", "-z", "--cached", "--others", "--exclude-standard", "--", *specs).split("\0") if n})
        assert git_files.listed(root, *specs) == expected, (specs, git_files.listed(root, *specs), expected)


def test_a_held_look_is_one_look_and_the_next_is_new(root: Path) -> None:
    checkout(root)
    with git_files.held():
        before = git_files.untracked(root)
        write(root, "later.cc")
        assert git_files.untracked(root) == before
        # What is not committed is of the same look.
        (root / "a.md").write_text("y", encoding="utf-8")
        assert "a.md" not in git_files.uncommitted(root)
    assert "later.cc" in git_files.untracked(root)
    assert git_files.uncommitted(root) == ["a.md", "gone.cc", "is.cc", "lib/added.cc", "was.cc"], git_files.uncommitted(root)
    assert git_files.uncommitted(root / "lib") == ["added.cc"], git_files.uncommitted(root / "lib")


def test_a_held_look_is_made_anew_once_somebody_says_that_they_wrote(root: Path) -> None:
    checkout(root)
    with git_files.held():
        assert "later.cc" not in git_files.untracked(root)
        write(root, "later.cc")
        git_files.forget()
        assert "later.cc" in git_files.untracked(root)
        write(root, "latest.cc")
        assert "latest.cc" not in git_files.untracked(root), "and is held again"


def main() -> int:
    tests = [v for k, v in globals().items() if k.startswith("test_")]
    failures = 0
    for t in tests:
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as folder:
            try:
                t(Path(folder))
                if VERBOSE:
                    print(f"ok   {t.__name__}")
            except AssertionError as e:
                failures += 1
                print(f"FAIL {t.__name__}: {e}")
    print(f"git-files-self-test: {len(tests) - failures} of {len(tests)} passed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
