"""What files a checkout has, as git names them, without walking all of it each time.

`git ls-files --others` opens every folder on one thread, 3 s of a large checkout on Windows and more beside a build.
`git status` finds the same files in a quarter of that.
Within `held()` the walk is made once for each root, for a phase in which nobody writes.
"""

from __future__ import annotations

import contextlib
import subprocess
import threading
from collections.abc import Iterator
from fnmatch import fnmatchcase
from pathlib import Path

_lock = threading.Lock()
_root_locks: dict[Path, threading.Lock] = {}
_holders = 0
_held: dict[Path, tuple[str, ...]] = {}


def _git(root: Path, *argv: str) -> str:
    # Without the optional locks, so that a walk beside a commit takes no index from it.
    proc = subprocess.run(["git", "--no-optional-locks", "-C", str(root), *argv], capture_output=True, check=True)
    return proc.stdout.decode("utf-8", errors="replace")


def _walk(root: Path) -> tuple[str, ...]:
    out = _git(root, "status", "--porcelain", "-z", "--no-renames", "--untracked-files=all", "--ignore-submodules=all")
    found = [entry[3:] for entry in out.split("\0") if entry.startswith("?? ")]
    if not (root / ".git").exists():
        # It names them from the top of the checkout, whichever folder of it asks.
        prefix = _git(root, "rev-parse", "--show-prefix").strip()
        found = [name[len(prefix):] for name in found if name.startswith(prefix)]
    return tuple(sorted(found))


@contextlib.contextmanager
def held() -> Iterator[None]:
    """Nobody makes, moves or deletes a file for as long as this is open, so each root is walked once."""
    global _holders
    with _lock:
        _holders += 1
    try:
        yield
    finally:
        with _lock:
            _holders -= 1
            if _holders == 0:
                _held.clear()


def untracked(root: Path) -> list[str]:
    """The files that git does not have and no ignore rule covers, as posix paths from `root`; an untracked repository is one `name/`."""
    with _lock:
        is_held = _holders > 0
        one_at_a_time = _root_locks.setdefault(root, threading.Lock())
    if not is_held:
        return list(_walk(root))
    with one_at_a_time:
        found = _held.get(root)
        if found is None:
            found = _walk(root)
            with _lock:
                if _holders > 0:
                    _held[root] = found
    return list(found)


def _is_of(name: str, pathspec: str) -> bool:
    return name == pathspec or name.startswith(pathspec.rstrip("/") + "/") or fnmatchcase(name, pathspec)


def listed(root: Path, *pathspecs: str) -> list[str]:
    """Tracked and untracked-but-not-ignored files, a tracked one that was deleted included, as posix paths from `root`.

    `pathspecs` are git's plain ones: a file, a folder, or a pattern whose `*` goes across folders, as `*.md`.
    """
    tracked = _git(root, "ls-files", "-z", "--cached", "--", *pathspecs).split("\0")
    others = [name for name in untracked(root) if not pathspecs or any(_is_of(name, p) for p in pathspecs)]
    return sorted({name for name in (*tracked, *others) if name})
