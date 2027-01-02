#!/usr/bin/env -S uv run
# /// script
# requires-python = ">=3.14"
# dependencies = []
# ///

"""The project template's suite: a project laid out by new-project.py configures, builds, tests and passes `check --all`.

The project lives in a throwaway directory, with this checkout linked in as its extern/shaped-core, so it tests the working tree rather than a commit.
A cold build of clean-core and nexus is most of its minutes, which is why it is a gate watching the template alone.
"""

from __future__ import annotations

import os
import shutil
import stat
import subprocess
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
SHAPED_CORE = HERE.parents[1]


def _link(link: Path, target: Path) -> None:
    """A directory link: a junction on Windows, which needs no privilege, a symlink elsewhere."""
    if sys.platform == "win32":
        import _winapi

        _winapi.CreateJunction(str(target), str(link))
    else:
        link.symlink_to(target, target_is_directory=True)


def _run(argv: list[str], cwd: Path) -> None:
    print(f"template-self-test: {' '.join(argv)}", flush=True)
    result = subprocess.run(argv, cwd=cwd)
    if result.returncode != 0:
        raise SystemExit(f"template-self-test: FAILED: `{' '.join(argv)}` exited {result.returncode} in {cwd}")


def _remove(base: Path, onexc) -> None:
    """Removes the tree once nobody holds a file of it: the build server lets a build's lock go a moment after the build is answered.

    What the test found is known by then, so a tree that stays held is said and left, and fails nothing.
    """
    deadline = time.monotonic() + 30
    while True:
        try:
            return shutil.rmtree(base, onexc=onexc)
        except PermissionError as e:
            if time.monotonic() > deadline:
                return print(f"template-self-test: {e.filename} is held by another process, so {base} is left for a person to remove")
            time.sleep(0.1)


def main() -> int:
    # A short root: Windows caps an object file's path, and CMake's try_compile nests deep below the build directory.
    base = Path(tempfile.mkdtemp(prefix="sc-tpl-"))
    link = base / "extern" / "shaped-core"
    try:
        link.parent.mkdir(parents=True)
        _link(link, SHAPED_CORE)
        git = ["git", "-c", "user.name=template-self-test", "-c", "user.email=template-self-test@invalid"]
        _run(["git", "init", "-q", "-b", "main"], base)
        # A repository made on GitHub starts with a README, which the layout keeps.
        readme = "# sample-app\n"
        (base / "README.md").write_text(readme, encoding="utf-8")
        _run(["uv", "run", str(link / "tools" / "project-template" / "new-project.py"),
              "--name", "sample-app", "--lib", "sample-core", "--namespace", "sample", "--skip-existing"], base)
        if (base / "README.md").read_text(encoding="utf-8") != readme:
            raise SystemExit("template-self-test: FAILED: --skip-existing rewrote the README it should have kept")
        # `check` scopes itself against a base, so the project needs a commit; the linked checkout stays out of it.
        (base / ".git" / "info" / "exclude").write_text("extern/\n", encoding="utf-8")
        _run([*git, "add", "-A"], base)
        _run([*git, "commit", "-q", "-m", "initial layout"], base)
        _run(["uv", "run", "dev.py", "check", "--all"], base)
        print("template-self-test: OK")
        return 0
    finally:
        # The link first, so removing the tree never reaches into the checkout it points at.
        if link.is_junction() or link.is_symlink():
            os.rmdir(link) if sys.platform == "win32" else link.unlink()
        # git writes its objects read-only, which Windows refuses to delete until the bit is cleared.
        def clear_readonly(func, path, _exc) -> None:
            os.chmod(path, stat.S_IWRITE)
            func(path)

        if link.exists():
            print(f"template-self-test: {link} is still linked to this checkout, so {base} is left for a person to remove")
        else:
            _remove(base, clear_readonly)


if __name__ == "__main__":
    sys.exit(main())
