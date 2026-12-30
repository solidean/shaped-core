#!/usr/bin/env -S uv run
# /// script
# requires-python = ">=3.14"
# ///

"""Self-test for tools/dev/lib/core/checkout_lock.py — two runs of dev.py in one checkout never overlap.

Real processes contend for the lock of a throwaway root, each saying on stdout once it holds it.

    uv run tools/dev/checkout-lock-self-test.py [-v]
"""

from __future__ import annotations

import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from tools.dev.lib.core import checkout_lock  # noqa: E402

VERBOSE = "-v" in sys.argv
failures: list[str] = []

# Takes the lock, says so, and holds it until its stdin closes.
CHILD = """
import sys
sys.path.insert(0, sys.argv[1])
from pathlib import Path
from tools.dev.lib.core import checkout_lock
checkout_lock.acquire(Path(sys.argv[2]), "child")
print("holds it", flush=True)
sys.stdin.read()
"""


def check(condition: bool, what: str) -> None:
    if not condition:
        failures.append(what)
    if VERBOSE or not condition:
        print(f"{'ok  ' if condition else 'FAIL'} {what}")


def start(root: Path, env: dict[str, str]) -> subprocess.Popen[str]:
    return subprocess.Popen([sys.executable, "-c", CHILD, str(ROOT), str(root)], env=env, text=True,
                            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)


# `check` runs this under a dev.py that holds the lock of the checkout itself.
os.environ.pop(checkout_lock.HELD_ENV, None)
outside = dict(os.environ)

with tempfile.TemporaryDirectory() as tmp, tempfile.TemporaryDirectory() as other_tmp:
    root = Path(tmp)
    checkout_lock.acquire(root, "test --all")

    nested = start(root, dict(os.environ))
    check(nested.stdout.readline() == "holds it\n", "a run the holder starts passes through")
    nested.communicate()

    elsewhere = start(Path(other_tmp), dict(os.environ))
    check(elsewhere.stdout.readline() == "holds it\n", "another checkout has a lock of its own")
    check(checkout_lock.lock_path(Path(other_tmp)).is_file(), "and a run started there takes it")
    elsewhere.communicate()

    second = start(root, outside)
    line = second.stdout.readline()
    check("waiting for `dev.py test --all`" in line and f"pid {os.getpid()}" in line, f"a second run names the holder: {line!r}")
    checkout_lock.release()
    check(checkout_lock.HELD_ENV not in os.environ, "a program started after the release does not pass for a nested run")
    check("waited" in second.stdout.readline(), "it says how long it waited")
    check(second.stdout.readline() == "holds it\n", "and goes on once the holder releases")

    third = start(root, outside)
    check("waiting for `dev.py child`" in third.stdout.readline(), "a third run waits for the second")
    second.kill()
    second.communicate()
    check("waited" in third.stdout.readline() and third.stdout.readline() == "holds it\n", "a killed holder leaves nothing behind")
    third.communicate()

print("checkout-lock self-test:", "FAIL" if failures else "ok")
sys.exit(1 if failures else 0)
