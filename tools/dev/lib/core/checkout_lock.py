"""One dev.py at a time per checkout: overlapping runs configure, fetch and build into the same folders and corrupt them.

The lock is an OS file lock on `.tmp/dev.lock`, so a run that crashes or is killed releases it.
A second run waits, naming the one it waits for; one that dev.py starts itself, as `ship` does, passes through.
A command that touches no build says so with `TAKES_CHECKOUT_LOCK = False` in its module,
and one that ends in a program of the user's calls `release` before starting it.
"""

from __future__ import annotations

import json
import os
import sys
import time
from pathlib import Path
from typing import IO

# Names the lock file a parent dev.py holds, so that a run it starts does not wait for its own parent.
# It holds a path rather than a flag: a run started in another checkout, a submodule's or a worktree's, takes that one's lock.
HELD_ENV = "SC_DEV_LOCK_HELD"

# The locked byte lies far past the holder's description, since Windows refuses reads of a locked range.
_LOCK_OFFSET = 1 << 20
_POLL_SECONDS = 0.2

# The open file while this process itself holds the lock.
_held: IO[bytes] | None = None


def lock_path(root: Path) -> Path:
    return root.resolve() / ".tmp" / "dev.lock"


def _try_lock(file: IO[bytes]) -> bool:
    try:
        if sys.platform == "win32":
            import msvcrt

            file.seek(_LOCK_OFFSET)
            msvcrt.locking(file.fileno(), msvcrt.LK_NBLCK, 1)
        else:
            import fcntl

            fcntl.flock(file, fcntl.LOCK_EX | fcntl.LOCK_NB)
        return True
    except OSError:
        return False


def _holder(path: Path) -> str:
    """Who holds the lock, for a message; it may be gone by the time this returns."""
    try:
        info = json.loads(path.read_bytes())
        return f"`dev.py {info['command']}` (pid {info['pid']}, since {info['since']})"
    except (OSError, ValueError, KeyError, TypeError):
        return "another dev.py"


def acquire(root: Path, command: str) -> None:
    """Waits until no other dev.py runs in `root`, saying once on stderr whom it waits for; `command` is what others are told."""
    global _held
    path = lock_path(root)
    if os.environ.get(HELD_ENV) == str(path):
        return
    path.parent.mkdir(parents=True, exist_ok=True)
    file = open(path, "a+b")
    since = time.monotonic()
    told = False
    while not _try_lock(file):
        if not told:
            print(f"dev.py: waiting for {_holder(path)} to finish in this checkout", file=sys.stderr, flush=True)
            told = True
        time.sleep(_POLL_SECONDS)
    if told:
        print(f"dev.py: waited {time.monotonic() - since:.0f} s, starting", file=sys.stderr, flush=True)
    file.truncate(0)
    file.write(json.dumps({"command": command, "pid": os.getpid(), "since": time.strftime("%H:%M:%S")}).encode())
    file.flush()
    _held = file
    os.environ[HELD_ENV] = str(path)


def release() -> None:
    """Lets the next dev.py go; does nothing where this process does not hold the lock itself.

    Call it before copying `os.environ` for a program, which would otherwise pass for a run this one started.
    """
    global _held
    if _held is None:
        return
    del os.environ[HELD_ENV]
    if sys.platform == "win32":
        import msvcrt

        _held.seek(_LOCK_OFFSET)
        msvcrt.locking(_held.fileno(), msvcrt.LK_UNLCK, 1)
    _held.close()
    _held = None
