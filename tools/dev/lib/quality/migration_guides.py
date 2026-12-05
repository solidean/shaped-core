"""Migration-guide gate: every one of our symbols a migration guide names still exists.

This backs `dev.py check`'s `migration-guides` gate.
A guide is `libs/<category>/<lib>/docs/migrate-from-<source>.md`: fenced blocks whose lines read `<familiar spelling> -> <ours> // note`.
The right side of `->`, up to its `//` note, is checked; the familiar side and the prose are not.
Three shapes on that side are looked up as identifiers in the library's own sources, its backends' and clean-core's:

  - every segment after the first of a qualified name, `cc::custom::formatter` checking `custom` and `formatter`;
  - a member call or member template, `.remove_at(` or `.reinterpret_as<`;
  - a macro, an upper-case word with an underscore, `CC_RETURN_IF_ERROR`.

A plain free call like `normalize(x)` is not checked, so a builtin of a shading language is only as right as its author made it.
The lookup is by name, not by declaration: it catches a renamed or removed symbol, not one used with the wrong type.
A guide naming a symbol that is gone sends its reader wrong more confidently than no guide, which is why this is a gate.

`check_migration_guides(root)` returns the findings, each `(guide, line, symbol)`; an empty list passes.
"""

from __future__ import annotations

import re
from pathlib import Path

GUIDE_GLOB = "libs/*/*/docs/migrate-from-*.md"

# Where a library's identifiers live; prelude/ is SGL's builtin declarations, backends/*/src sg's per-API factories.
_SOURCE_DIRS = ("src", "prelude", "backends/*/src")
_SOURCE_SUFFIXES = {".hh", ".cc", ".inl", ".sgl"}
_CLEAN_CORE = Path("libs/base/clean-core")

_FENCE_RE = re.compile(r"^\s*```")
_IDENT_RE = re.compile(r"[A-Za-z_]\w*")
_QUALIFIED_RE = re.compile(r"\b[A-Za-z_]\w*(?:::[A-Za-z_]\w*)+")
_MEMBER_RE = re.compile(r"\.([A-Za-z_]\w*)\s*[(<]")
_MACRO_RE = re.compile(r"\b[A-Z][A-Z0-9]*_[A-Z0-9_]+\b")


def _identifiers(lib_root: Path, cache: dict[Path, set[str]]) -> set[str]:
    if lib_root not in cache:
        names: set[str] = set()
        for sub in _SOURCE_DIRS:
            for base in lib_root.glob(sub):
                for f in base.rglob("*"):
                    if f.suffix in _SOURCE_SUFFIXES and f.is_file():
                        names.update(_IDENT_RE.findall(f.read_text(encoding="utf-8", errors="replace")))
        cache[lib_root] = names
    return cache[lib_root]


def _our_side(line: str) -> str | None:
    """The text right of `->` with its `//` note dropped, or None for a line that maps nothing."""
    _, arrow, right = line.partition("->")
    if not arrow:
        return None
    return right.split("//", 1)[0]


def symbols_on_our_side(text: str) -> set[str]:
    """The names the gate looks up in one right side."""
    found: set[str] = set()
    for q in _QUALIFIED_RE.findall(text):
        found.update(q.split("::")[1:])
    found.update(_MEMBER_RE.findall(text))
    found.update(_MACRO_RE.findall(text))
    return found


def check_migration_guides(root: Path) -> list[tuple[Path, int, str]]:
    cache: dict[Path, set[str]] = {}
    findings: list[tuple[Path, int, str]] = []
    for guide in sorted(root.glob(GUIDE_GLOB)):
        lib_root = guide.parent.parent
        known = _identifiers(lib_root, cache) | _identifiers(root / _CLEAN_CORE, cache)
        in_fence = False
        for number, line in enumerate(guide.read_text(encoding="utf-8").splitlines(), start=1):
            if _FENCE_RE.match(line):
                in_fence = not in_fence
                continue
            if not in_fence:
                continue
            right = _our_side(line)
            if right is None:
                continue
            for name in sorted(symbols_on_our_side(right) - known):
                findings.append((guide, number, name))
    return findings


def gate(root: Path, write_line) -> bool:
    findings = check_migration_guides(root)
    guides = len(list(root.glob(GUIDE_GLOB)))
    for guide, number, name in findings:
        write_line(f"{guide.relative_to(root).as_posix()}:{number}: `{name}` is not in the library's sources")
    if findings:
        write_line(f"migration-guides: {len(findings)} symbol(s) on our side of a mapping do not exist; "
                   "rename them, or write the line as plain words when there is no equivalent")
        return False
    write_line(f"migration-guides: every symbol named in {guides} guide(s) exists")
    return True
