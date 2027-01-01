"""Where a command of several steps spent its time, those of the dev.py processes that it starts included.

    times = StepTimes()
    times.begin("slow gates")     # ends the step before it
    ...
    for line in times.end():      # a line a step, the longest parts of each behind it

Whoever works within a step says what took how long with `note`, in whichever process: nobody listens where no command asked.
Parts may run beside or within each other, so they do not add up to their step.
"""

from __future__ import annotations

import json
import os
import tempfile
import time
from contextlib import contextmanager
from collections.abc import Iterator
from pathlib import Path

#: Names the file that the processes of one command add their parts to, a line each.
VARIABLE = "SC_DEV_STEP_TIMES"
#: What of a step is worth a place in its line.
LEAST_S = 1.0
MOST_PARTS = 4


def note(name: str, seconds: float, *, always: bool = False) -> None:
    """`always` has it be a line of its own, however short it was: what somebody is to know of."""
    if not (to := os.environ.get(VARIABLE)):
        return
    try:
        with open(to, "a", encoding="utf-8") as file:
            file.write(json.dumps([name, seconds, always]) + "\n")
    except OSError:
        pass  # the command is over, or its file is held; a time that is not said fails nothing


@contextmanager
def noted(name: str, *, always: bool = False) -> Iterator[None]:
    """Notes how long it took, also where it is left by an exception."""
    started = time.monotonic()
    try:
        yield
    finally:
        note(name, time.monotonic() - started, always=always)


class StepTimes:
    def __init__(self) -> None:
        handle, name = tempfile.mkstemp(prefix="dev-step-times-")
        os.close(handle)
        self._file = Path(name)
        self._before = os.environ.get(VARIABLE)
        os.environ[VARIABLE] = name
        self._read = 0
        self._started = self._since = time.monotonic()
        self._step: str | None = None
        self._steps: dict[str, tuple[int, float]] = {}
        self._parts: dict[str, dict[str, tuple[float, bool]]] = {}

    def begin(self, step: str) -> None:
        """One of a name that was there already is counted with it."""
        self._close()
        self._step = step

    def _close(self) -> None:
        now = time.monotonic()
        lines = self._file.read_text(encoding="utf-8").splitlines()
        if self._step is not None:
            count, seconds = self._steps.get(self._step, (0, 0.0))
            self._steps[self._step] = (count + 1, seconds + now - self._since)
            parts = self._parts.setdefault(self._step, {})
            for line in lines[self._read:]:
                name, took, always = json.loads(line)
                parts[name] = (parts.get(name, (0.0, False))[0] + took, always)
        self._read = len(lines)
        self._since = now

    def end(self) -> list[str]:
        self._close()
        if self._before is None:
            os.environ.pop(VARIABLE, None)
        else:
            os.environ[VARIABLE] = self._before
        self._file.unlink(missing_ok=True)
        lines = [f"{time.monotonic() - self._started:.1f} s in all"]
        for step, (count, seconds) in self._steps.items():
            parts = self._parts[step]
            longest = sorted(((n, s) for n, (s, always) in parts.items() if not always and s >= LEAST_S), key=lambda p: -p[1])[:MOST_PARTS]
            of = f"   {', '.join(f'{n} {s:.1f}' for n, s in longest)}" if longest else ""
            lines.append(f"  {step + (f' ({count} times)' if count > 1 else ''):<24}{seconds:>7.1f} s{of}")
            lines += [f"    {n}: {s:.1f} s" for n, (s, always) in parts.items() if always]
        return lines
