"""Cross-reference validator: verify links between docs and code still resolve.

This backs `dev.py check crossrefs`.
It scans tracked, and untracked-but-not-ignored, markdown and source files under `libs/`, `docs/`, `tools/` and `.claude/`, plus the repo-root meta files, and verifies that:

  - Markdown links in `.md` files resolve — `[text](docs/coding-guidelines.md)`.
    The path resolves relative to the `.md` file, except for a target starting with a repo-root segment (`docs/`, `libs/`, `tools/`, `.claude/`).
    Those are tried repo-root-relative first and fall back to file-relative, which is how the meta docs link and how a per-library sheet still reaches its own docs/.
    Line anchors (`#L42` / `#L42-L51`) are checked against the target's line count, and section anchors (`#some-heading`) against the target `.md`'s headings.
    An in-page anchor (`#foo` with no path) resolves against the same file.
  - References in comments resolve, in every language whose comments we write prose in: `//` in `.cc`/`.hh`, `#` and docstrings in `.py`, `#` in `CMakeLists.txt` / `*.cmake`.
    Two forms count — a bare path token ending in `.md`, and a markdown link `[text](target)` whatever the target's extension.
    A markdown link in a comment is only read as one when its target looks like a path, so a C++ comment writing `a[i](b)` is not mistaken for a reference.

The layout's extra roots that ask for `crossrefs` are scanned too, a submodule through its own git.
A file there resolves root-relative references against its extra root, whose top-level directories are its root segments.

These rot easily: rename or move a file and links in *other*, untouched files silently break.
The scan is therefore full-repo, so the breakage is caught wherever it lands.
`/* ... */` block comments are not scanned, since they are discouraged here.

`check_crossrefs(root, layout=...)` returns a CrossRefResult, and the printing is report.py's.
"""

from __future__ import annotations

import os
import re
import tokenize
import urllib.parse
from dataclasses import dataclass
from pathlib import Path

from ..core import git_files, profile
from ..core.layout import Layout
from . import roots as extra_roots

# Which top-level dirs are scanned, and which first segments mark a reference as repo-root-relative, are the project's Layout.
# A token starting with a root segment is resolved repo-root-relative first.
# Anything else is treated as relative to the referencing file, then to the repo root as a fallback — which is how a bare root file (CLAUDE.md, dev.py) resolves.
# Only the scan dirs are walked as link *sources*; a link *target* anywhere in the repo is still validated.

# Source kinds whose comments carry references.
# Everything here has a line comment marker we can find without a lexer; `.py` additionally has docstrings, which tokenize gives us.
_SOURCE_SUFFIXES = (".cc", ".hh", ".py", ".cmake")
_CMAKE_NAME = "CMakeLists.txt"

# Markdown inline link or image: [text](target) or ![text](target).
# The target is captured and its line recovered via offset; nested brackets in the text are rare enough in our docs that the non-greedy text match is fine.
MD_LINK_RE = re.compile(r"!?\[[^\]]*\]\(([^)]*)\)")

# A path-like token ending in .md, used to find doc references inside comments.
# The stem must end in a name character and carry no glob marker in front, so the `*.md` of a pathspec written up in a comment is not read as a path.
#
# The lookbehind also excludes the token characters themselves, so a rejected start cannot simply slide one character right.
# Without that a guarded token is refused at its first character and then matched from its second, and the report names a path nobody wrote.
# `[` is deliberately NOT guarded: whole `[text](target)` links are excluded by span in check_source_refs, which is the
# precise version of what guarding `[` was approximating, and a bracketed token that is not a link is a reference like any other.
DOC_TOKEN_RE = re.compile(r"(?<![\w.\-/*?])[\w.\-/]*[\w\-]\.md")

# Extensions a markdown link inside a *comment* may point at without naming a directory.
# A target with none of these and no `/` is not a path, which is what keeps a C++ comment's `a[i](b)` out of the scan.
_LINKABLE_SUFFIXES = (
    ".md", ".py", ".cc", ".hh", ".cmake", ".txt", ".json", ".yml", ".yaml", ".toml", ".sh", ".ps1", ".hlsl",
)

# #L42 or #L42-L51 or #L42-51 line anchors.
LINE_ANCHOR_RE = re.compile(r"^L(\d+)(?:-L?(\d+))?$")

# ATX markdown heading, e.g. "## Some Heading".
HEADING_RE = re.compile(r"^(#{1,6})\s+(.*?)\s*#*\s*$")


@dataclass
class CrossRefResult:
    """Outcome of a cross-reference scan: the offending references, plus the counts that went into the verdict.

    `offenders` are preformatted `file:line: msg` lines, ready to print one per line.
    """

    offenders: list[str]
    md_links: int
    src_refs: int
    md_files: int
    src_files: int

    @property
    def ok(self) -> bool:
        return not self.offenders


@dataclass(frozen=True)
class LinkBase:
    """What a file's root-relative references resolve against: the project, or the extra root the file sits in."""

    root: Path
    # First path segments that mark a reference as possibly root-relative, each with its trailing slash.
    segments: tuple[str, ...]


def _extra_root_files(root: Path, layout: Layout) -> list[tuple[Path, LinkBase]]:
    """The link sources each extra root contributes, each with the base its references resolve against.

    An extra root's top-level directories are its root segments, so a submodule readme's link into `docs/` reaches the submodule's own docs.
    """
    out: list[tuple[Path, LinkBase]] = []
    for extra in layout.extra_roots_with("crossrefs"):
        rels = extra_roots.list_files(root, extra)
        base_dir = root / extra.path
        segments = tuple(sorted({f"{rel.split('/', 1)[0]}/" for rel in rels if "/" in rel}))
        base = LinkBase(base_dir, segments)
        for rel in rels:
            if rel.endswith(".md") or rel.endswith(_SOURCE_SUFFIXES) or rel.rsplit("/", 1)[-1] == _CMAKE_NAME:
                out.append((base_dir / rel, base))
    return out


def list_files(root: Path, layout: Layout) -> list[Path]:
    # Tracked plus untracked-but-not-ignored, so a freshly added doc is seen before it is committed.
    # Scoped to the dirs we own cross-references for, plus the repo-root meta files (CLAUDE.md, README.md, dev.py, CMakeLists.txt).
    # The file pathspecs match at any depth, so anything outside a scan dir is dropped again below and only its root-level matches survive.
    listed = git_files.listed(root, *layout.crossref_scan_dirs, "*.md", "*.py", "*.cmake", _CMAKE_NAME)
    scan_prefixes = tuple(f"{d}/" for d in layout.crossref_scan_dirs)
    excluded = tuple(f"{d}/" for d in layout.crossref_exclude)
    files: list[Path] = []
    seen: set[str] = set()
    for rel in listed:
        if rel in seen:
            continue
        if "/" in rel and not rel.startswith(scan_prefixes):
            continue
        if excluded and rel.startswith(excluded):
            continue
        seen.add(rel)
        files.append(root / rel)
    return files


def is_source(path: Path) -> bool:
    return path.suffix in _SOURCE_SUFFIXES or path.name == _CMAKE_NAME


def slugify_heading(text: str) -> str:
    # Approximate GitHub's anchor slugs: strip inline markdown emphasis and code markers, lowercase, drop punctuation other than word chars, space and hyphen, then spaces -> hyphens.
    # Good enough for our prose headings.
    text = text.replace("`", "")
    text = re.sub(r"[*_]+", "", text)
    text = text.lower()
    text = re.sub(r"[^\w\s-]", "", text)
    text = text.strip().replace(" ", "-")
    return text


def heading_slugs(path: Path) -> set[str]:
    # All heading anchors for a .md file, with GitHub-style -1/-2 disambiguation for duplicate slugs.
    # Headings inside fenced code blocks are ignored.
    slugs: set[str] = set()
    counts: dict[str, int] = {}
    in_fence = False
    for line in read_lines(path):
        stripped = line.strip()
        if stripped.startswith("```") or stripped.startswith("~~~"):
            in_fence = not in_fence
            continue
        if in_fence:
            continue
        m = HEADING_RE.match(line)
        if not m:
            continue
        base = slugify_heading(m.group(2))
        n = counts.get(base, 0)
        slug = base if n == 0 else f"{base}-{n}"
        counts[base] = n + 1
        slugs.add(slug)
    return slugs


_lines_cache: dict[Path, list[str]] = {}


def read_lines(path: Path) -> list[str]:
    cached = _lines_cache.get(path)
    if cached is not None:
        return cached
    try:
        lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
    except OSError:
        lines = []
    _lines_cache[path] = lines
    return lines


def check_anchor(target: Path, fragment: str) -> str | None:
    # Returns an error description if the fragment does not resolve, else None.
    m = LINE_ANCHOR_RE.match(fragment)
    if m:
        line_count = len(read_lines(target))
        start = int(m.group(1))
        end = int(m.group(2)) if m.group(2) else start
        if start < 1 or start > end or end > line_count:
            return f"line anchor out of range (#{fragment}, file has {line_count} lines)"
        return None

    # Section-heading anchor: only meaningful for markdown targets.
    if target.suffix != ".md":
        return f"anchor on non-markdown target (#{fragment})"
    if slugify_heading(fragment) in heading_slugs(target) or fragment in heading_slugs(target):
        return None
    return f"missing heading anchor (#{fragment})"


def is_external(target: str) -> bool:
    return "://" in target or target.startswith(("mailto:", "tel:"))


def check_md_links(md_path: Path, root: Path, base: LinkBase, offenders: list[str]) -> int:
    checked = 0
    rel_md = md_path.relative_to(root).as_posix()
    in_fence = False
    for lineno, line in enumerate(read_lines(md_path), start=1):
        stripped = line.strip()
        if stripped.startswith("```") or stripped.startswith("~~~"):
            in_fence = not in_fence
            continue
        if in_fence:
            continue
        # Drop inline code spans so C++ snippets like `[](auto& x)` are not
        # mistaken for markdown links.
        line = re.sub(r"`+[^`]*`+", "", line)
        for m in MD_LINK_RE.finditer(line):
            raw = m.group(1).strip()
            if not raw or is_external(raw):
                continue
            # Drop an optional link title: [x](path "title").
            target = raw.split(" ", 1)[0].split("\t", 1)[0]
            if not target:
                continue
            path_part, _, fragment = target.partition("#")
            path_part = urllib.parse.unquote(path_part)

            checked += 1
            loc = f"{rel_md}:{lineno}"

            if not path_part:
                # In-page anchor: resolve against this very file.
                if fragment:
                    err = check_anchor(md_path, fragment)
                    if err:
                        offenders.append(f"{loc}: {err}: {raw}")
                continue

            # A repo-root-segment target (docs/..., libs/..., .claude/..., ...) may be repo-root-relative — the style CLAUDE.md, README.md and the skills use.
            # It may equally be relative to the linking file, which is how a per-library cheat sheet references its own docs/ subdir.
            # So try repo-root first, then fall back to file-relative; a non-segment target is always file-relative.
            # A trailing slash means a directory is expected.
            wants_dir = path_part.endswith("/")
            candidates: list[Path] = []
            if path_part.startswith(base.segments):
                candidates.append(Path(os.path.normpath(base.root / path_part)))
            candidates.append(Path(os.path.normpath(md_path.parent / path_part)))
            resolved = next(
                (c for c in candidates if (c.is_dir() if wants_dir else c.is_file())), None
            )
            if resolved is None:
                detail = " (directory not found)" if wants_dir else ""
                offenders.append(f"{loc}: broken link{detail}: {raw}")
                continue
            if fragment:
                err = check_anchor(resolved, fragment)
                if err:
                    offenders.append(f"{loc}: {err}: {raw}")
    return checked


def resolve_doc_token(token: str, src_path: Path, base: LinkBase, *, wants_dir: bool = False) -> Path | None:
    # Returns the resolved existing path, or None if it does not resolve.
    # A docs/... token may be repo-root-relative or, in a per-library source file, relative to that file's own docs/ subdir.
    # So try repo-root for a segment token, then next to the referencing file, then the repo root.
    dirs = [base.root] if token.startswith(base.segments) else []
    dirs += [src_path.parent, base.root]
    for d in dirs:
        candidate = Path(os.path.normpath(d / token))
        if candidate.is_dir() if wants_dir else candidate.is_file():
            return candidate
    return None


def line_comments(path: Path, marker: str) -> list[tuple[int, str]]:
    # Every line's text past the first `marker`, paired with its 1-based line number.
    # A marker inside a string literal is read as a comment too; over-scanning only ever adds a reference to check.
    out: list[tuple[int, str]] = []
    for lineno, line in enumerate(read_lines(path), start=1):
        idx = line.find(marker)
        if idx >= 0:
            out.append((lineno, line[idx + len(marker) :]))
    return out


def cpp_comments(path: Path) -> list[tuple[int, str]]:
    # Like line_comments("//"), except a marker inside a double-quoted literal is not a comment.
    # A test that feeds the linter its own sample source (`extract("int x; // c", …)`) would otherwise report that sample's paths as this file's.
    # Only `"` is tracked: a `'` is as often a digit separator as a char literal, and a raw string spanning lines is rare enough to leave to the fail-safe direction.
    out: list[tuple[int, str]] = []
    for lineno, line in enumerate(read_lines(path), start=1):
        first = line.find("//")
        if first < 0:
            continue
        if '"' not in line[:first]:
            out.append((lineno, line[first + 2 :]))
            continue
        in_string = False
        i = 0
        while i < len(line) - 1:
            c = line[i]
            if c == "\\" and in_string:
                i += 2
                continue
            if c == '"':
                in_string = not in_string
            elif c == "/" and line[i + 1] == "/" and not in_string:
                out.append((lineno, line[i + 2 :]))
                break
            i += 1
    return out


def python_comments(path: Path) -> list[tuple[int, str]]:
    """The `#` comments and the docstrings of a Python file, one entry per physical line.

    Tokenizing rather than splitting on `#` is what keeps a pathspec *value* like `"*.md"` out of the scan while the comment describing it stays in.
    A file that will not tokenize falls back to the plain `#` split, since a soft degrade beats a crashed gate.
    """
    try:
        with path.open("rb") as f:
            tokens = list(tokenize.tokenize(f.readline))
    except (tokenize.TokenError, SyntaxError, IndentationError, OSError, UnicodeDecodeError):
        return line_comments(path, "#")

    out: list[tuple[int, str]] = []
    # A string is a docstring when it opens a logical line; ENCODING seeds that for a module docstring on line 1.
    prev_type = tokenize.ENCODING
    for tok in tokens:
        if tok.type == tokenize.COMMENT:
            out.append((tok.start[0], tok.string[1:]))
        elif tok.type == tokenize.STRING and prev_type in (
            tokenize.ENCODING, tokenize.NEWLINE, tokenize.INDENT, tokenize.DEDENT,
        ):
            for offset, text in enumerate(tok.string.splitlines()):
                out.append((tok.start[0] + offset, text))
        if tok.type not in (tokenize.NL, tokenize.COMMENT):
            prev_type = tok.type
    return out


def may_have_reference(line: str) -> bool:
    # Quick, and true of each line that has one in a comment: what it costs to find the comments is spent on few files.
    return ".md" in line or ("](" in line and MD_LINK_RE.search(line) is not None)


def source_comments(src_path: Path) -> list[tuple[int, str]]:
    if not any(map(may_have_reference, read_lines(src_path))):
        return []
    if src_path.suffix == ".py":
        return python_comments(src_path)
    if src_path.suffix == ".cmake" or src_path.name == _CMAKE_NAME:
        return line_comments(src_path, "#")
    return cpp_comments(src_path)


def looks_like_path(target: str) -> bool:
    # What separates a reference from a comment that merely happens to spell `](`, such as C++'s `a[i](b)`.
    return "/" in target or target.endswith(_LINKABLE_SUFFIXES)


def check_source_refs(src_path: Path, root: Path, base: LinkBase, offenders: list[str]) -> int:
    checked = 0
    rel_src = src_path.relative_to(root).as_posix()
    for lineno, comment in source_comments(src_path):
        loc = f"{rel_src}:{lineno}"
        # Byte ranges the link form already accounted for, so a `[text](…)` link is not counted a second time as a bare token.
        # This spans the WHOLE link, text included: only the target is a reference, and the text is free to be a label that
        # merely looks like a path — `[docs/coding-guidelines.md](docs/coding-guidelines.md)` is one link, not two references.
        # Consuming the target alone would leave that label to the bare-token pass, which resolves it relative to the
        # source file rather than to the link, and reports a break that is not one.
        consumed: list[tuple[int, int]] = []

        for m in MD_LINK_RE.finditer(comment):
            raw = m.group(1).strip()
            if not raw:
                continue
            if is_external(raw):
                consumed.append((m.start(), m.end()))
                continue
            target = raw.split(" ", 1)[0].split("\t", 1)[0]
            path_part, _, fragment = target.partition("#")
            path_part = urllib.parse.unquote(path_part)
            if not path_part or not looks_like_path(path_part):
                # Not a reference at all — a C++ comment's `a[i](b)`.
                # Leave the span to the bare-token pass, which
                # still has to see any real doc path written inside those brackets.
                continue

            consumed.append((m.start(), m.end()))
            checked += 1
            wants_dir = path_part.endswith("/")
            resolved = resolve_doc_token(path_part, src_path, base, wants_dir=wants_dir)
            if resolved is None:
                detail = " (directory not found)" if wants_dir else ""
                offenders.append(f"{loc}: broken link{detail}: {raw}")
                continue
            if fragment:
                err = check_anchor(resolved, fragment)
                if err:
                    offenders.append(f"{loc}: {err}: {raw}")

        for m in DOC_TOKEN_RE.finditer(comment):
            if any(begin <= m.start() < end for begin, end in consumed):
                continue
            token = m.group(0)
            checked += 1
            if resolve_doc_token(token, src_path, base) is None:
                offenders.append(f"{loc}: broken doc ref: {token}")
    return checked


def check_crossrefs(root: Path, *, layout: Layout) -> CrossRefResult:
    """Scan the repo's docs and sources and validate every cross-reference.

    Markdown links, their line and heading anchors, and the references inside C++, Python and CMake comments are all resolved against the on-disk tree.
    A link *target* anywhere in the repo counts, even in a subtree not scanned as a source.
    The lines cache is cleared on entry, so repeated calls in one process see current file contents.
    """
    _lines_cache.clear()

    project = LinkBase(root, layout.crossref_root_segments)
    md_files: dict[Path, LinkBase] = {}
    src_files: dict[Path, LinkBase] = {}
    with profile.span("git ls-files", type="git"):
        listed = [(path, project) for path in list_files(root, layout)]
    # Extra roots last, so a file both lists resolves against the extra root it was opted in from.
    listed += _extra_root_files(root, layout)
    for path, base in listed:
        if path.suffix == ".md":
            md_files[path] = base
        elif is_source(path):
            src_files[path] = base

    offenders: list[str] = []
    md_refs = 0
    src_refs = 0
    with profile.span("markdown links", type="crossrefs"):
        for md in sorted(md_files):
            md_refs += check_md_links(md, root, md_files[md], offenders)
    with profile.span("source references", type="crossrefs"):
        for src in sorted(src_files):
            src_refs += check_source_refs(src, root, src_files[src], offenders)

    return CrossRefResult(
        offenders=offenders,
        md_links=md_refs,
        src_refs=src_refs,
        md_files=len(md_files),
        src_files=len(src_files),
    )
