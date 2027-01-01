#!/usr/bin/env -S uv run
# /// script
# requires-python = ">=3.14"
# dependencies = ["pyyaml>=6"]
# ///

"""In-repo issue tracking: one markdown file per issue, in any `docs/issues/` folder of a git repository.

The files are the tracker and this script is comfort on top: everything it does can be done by hand.
docs/guides/issue-tracking.md is the format and the workflow, and `--help` is the CLI.

It runs standalone, `uv run tools/issues/issues.py <command>` from anywhere inside a repository, or as `dev.py issues`.
It is one self-contained file on purpose, so a repository without shaped-core can run it from a URL.
"""

from __future__ import annotations

import argparse
import datetime as dt
import fnmatch
import hashlib
import json
import os
import re
import subprocess
import sys
import tempfile
import tomllib
from concurrent.futures import Future, ThreadPoolExecutor
from dataclasses import dataclass, field
from pathlib import Path
from urllib.parse import unquote

TYPES = ("bug", "feat", "perf", "debt", "chore", "question", "epic")
PRIORITIES = ("next", "normal", "someday")
RESOLUTIONS = ("fixed", "wontfix", "duplicate", "obsolete")
REF_KINDS = ("file", "test", "symbol", "issue")
CONFIG_FILE = ".issues.toml"
CONFIG_KEYS = {"name", "branch", "remote", "exclude", "submodules"}
# The dot sorts it first in a file browser, ahead of the open issues' group folders.
CLOSED_DIR = ".closed"

_SLUG = r"[a-z0-9]+(?:-[a-z0-9]+)*"
_ID = rf"(?:{'|'.join(TYPES)})-{_SLUG}"
ID_RE = re.compile(rf"^{_ID}$")
# A group folder of open issues, nested or not: `api`, `release/2026-2`.
GROUP_RE = re.compile(rf"^{_SLUG}(?:/{_SLUG})*$")
# An id, optionally qualified by the repository it lives in: `shaped-core:<id>`.
QID_RE = re.compile(rf"^(?:([A-Za-z0-9_.-]+):)?({_ID})$")
# How code points at an issue: an `issue: <id>` comment, or `TEMPORARY(<id>)` on a workaround.
MARKER_RE = re.compile(rf"(?:\bissue:[ \t]*|\bTEMPORARY\()(?:([A-Za-z0-9_.-]+):)?({_ID})\b")
_DATE_RE = re.compile(r"^\d{4}-\d{2}-\d{2}$")
_STAMP_RE = re.compile(r"^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}(?::\d{2})?Z$")
_LINES_RE = re.compile(r"^(.*?):(\d+)(?:-(\d+))?$")
_LINK_RE = re.compile(r"(\]\()([^)\s#]+)(#[^)\s]*)?(\))")

# Files larger than this are not scanned for markers.
_MAX_SCAN_BYTES = 1 << 20
# A claim retries this often when someone else pushes in between.
_PUSH_ATTEMPTS = 5

# What `_marked_in_index` remembers, in the git directory of a checkout, and how many files may differ from that before it searches anew.
_MARKED_FILE = "issue-markers.json"
_MARKER_WORDS = ("issue:", "TEMPORARY(")
_MOST_DIFFERING = 500


class IssueError(Exception):
    pass


# ---------------------------------------------------------------------------
# git
# ---------------------------------------------------------------------------

def _git(root: Path, *argv: str, check: bool = True, env: dict | None = None,
         stdin: bytes | None = None) -> subprocess.CompletedProcess:
    # Bytes in, so a blob is hashed exactly as given; text out, decoded here rather than by a platform-dependent pipe.
    proc = subprocess.run(["git", "-C", str(root), *argv], capture_output=True, env=env, input=stdin)
    proc.stdout = proc.stdout.decode("utf-8", errors="replace")
    proc.stderr = proc.stderr.decode("utf-8", errors="replace")
    if check and proc.returncode != 0:
        raise IssueError(f"git {' '.join(argv)} failed in {root}:\n{proc.stderr.strip()}")
    return proc


def _git_out(root: Path, *argv: str, **kw) -> str:
    return _git(root, *argv, **kw).stdout.strip()


def _toplevel(path: Path) -> Path:
    proc = _git(path, "rev-parse", "--show-toplevel", check=False)
    if proc.returncode != 0:
        raise IssueError(f"{path} is not inside a git repository")
    return Path(proc.stdout.strip()).resolve()


def _issue_files(repo: Repo) -> list[str]:
    """The tracked and the untracked-but-not-ignored issue files, repo-relative; a submodule's content is not listed."""
    with ThreadPoolExecutor() as pool:
        differing = pool.submit(repo.differing)
        tracked = _git(repo.root, "ls-files", "-z", "--cached", "--", ":(glob)**/docs/issues/**/*.md").stdout.split("\0")
    untracked, _, deleted = differing.result()
    names = {p for p in tracked if p}
    names |= {p for p in untracked if p.endswith(".md") and "/docs/issues/" in f"/{p}"}
    return sorted(names - set(deleted))


def _md_files_naming(root: Path, name: str) -> list[str]:
    """The markdown files that may have `name` in them: what the index has is searched there, and only what the disk has otherwise is left to read.

    Opening each of a large checkout's files takes seconds where nobody read them lately, as after a pull.
    """
    untracked, modified, deleted = _differing(root)
    found = _git(root, "grep", "--cached", "-lzF", "-e", name, "--", "*.md", check=False)
    if found.returncode > 1:
        raise IssueError(f"git grep failed in {root}:\n{found.stderr.strip()}")
    names = {p for p in found.stdout.split("\0") if p} | {p for p in (*untracked, *modified) if p.endswith(".md")}
    return sorted(names - set(deleted))


def _differing(root: Path) -> tuple[list[str], list[str], list[str]]:
    """What the disk has otherwise than the index: the files that are untracked and not ignored, the modified and the deleted.

    `ls-files --others`, `--modified` and `--deleted` look at a large checkout on one thread, 3 s each on Windows, and `status` says all in less than one.
    """
    out = _git(root, "--no-optional-locks", "status", "--porcelain", "-z", "--no-renames", "--untracked-files=all",
               "--ignore-submodules=all").stdout
    entries = [(entry[:2], entry[3:]) for entry in out.split("\0") if entry]
    return ([p for how, p in entries if how == "??"],
            [p for how, p in entries if how != "??" and how[1] not in " D"],
            [p for how, p in entries if how[1] == "D"])


def _is_tracked(root: Path, rel: str) -> bool:
    return _git(root, "ls-files", "--error-unmatch", "--", rel, check=False).returncode == 0


# ---------------------------------------------------------------------------
# Frontmatter: read with YAML, written by editing single lines so a hand-written file keeps its shape
# ---------------------------------------------------------------------------

def _frontmatter_end(lines: list[str]) -> int | None:
    """The index of the closing `---`, or None when the file has no frontmatter."""
    if not lines or lines[0].strip() != "---":
        return None
    for i in range(1, len(lines)):
        if lines[i].strip() == "---":
            return i
    return None


def _scalar(value: str) -> str:
    """A YAML scalar for `value`: plain where YAML reads it back unchanged, else double-quoted."""
    plain = re.fullmatch(r"[\w.()/@+-][\w .()/@+:-]*", value)
    if plain and ": " not in value and not value.endswith((":", " ")):
        return value
    return json.dumps(value, ensure_ascii=False)


def set_fields(text: str, updates: dict[str, str | list[str] | None]) -> str:
    """Set or (with None or an empty list) remove top-level frontmatter keys, touching no other line; a list is written `[a, b]`."""
    lines = text.split("\n")
    end = _frontmatter_end(lines)
    fm, rest = (lines[1:end], lines[end + 1:]) if end is not None else ([], lines)
    for key, value in updates.items():
        if isinstance(value, list):
            # A flow sequence also ends a plain item at `:`, which a block value would keep.
            items = [json.dumps(v, ensure_ascii=False) if ":" in v else _scalar(v) for v in value]
            value = f"[{', '.join(items)}]" if items else None
            new = [] if value is None else [f"{key}: {value}"]
        else:
            new = [] if value is None else [f"{key}: {_scalar(value)}"]
        start = next((i for i, line in enumerate(fm) if re.match(rf"{re.escape(key)}\s*:", line)), None)
        if start is None:
            fm += new
            continue
        stop = start + 1
        # A block value continues on indented lines and on `- ` items, which YAML allows at column 0.
        while stop < len(fm) and fm[stop].startswith((" ", "\t", "-")):
            stop += 1
        fm[start:stop] = new
    if not any(line.strip() for line in fm):
        while rest and not rest[0].strip():
            rest = rest[1:]
        return "\n".join(rest)
    return "\n".join(["---", *fm, "---", *rest])


def _parse_meta(text: str) -> tuple[dict, dict[str, int], list[str], int, str | None]:
    """The frontmatter as plain strings, lists and maps, each key's line, the body's lines, its first line number, and a parse error."""
    import yaml  # Only reading an issue needs it, so dev.py's other commands never import it.

    lines = text.split("\n")
    end = _frontmatter_end(lines)
    if end is None:
        if lines and lines[0].strip() == "---":
            return {}, {}, lines, 1, "the frontmatter's closing `---` is missing"
        return {}, {}, lines, 1, None
    key_lines = {m.group(1): i + 2 for i, line in enumerate(lines[1:end]) if (m := re.match(r"([\w-]+)\s*:", line))}
    try:
        # BaseLoader keeps every scalar a string: a date stays `2026-10-16`, and `no` stays `no`.
        # The one in C where PyYAML has it, ten times as fast.
        loader = getattr(yaml, "CBaseLoader", yaml.BaseLoader)
        meta = yaml.load("\n".join(lines[1:end]), Loader=loader) or {}
    except yaml.YAMLError as e:
        return {}, key_lines, lines[end + 1:], end + 2, f"the frontmatter is not valid YAML: {e}"
    if not isinstance(meta, dict):
        return {}, key_lines, lines[end + 1:], end + 2, "the frontmatter must be a mapping of keys"
    return meta, key_lines, lines[end + 1:], end + 2, None


# ---------------------------------------------------------------------------
# Repositories and their issues
# ---------------------------------------------------------------------------

@dataclass
class Config:
    name: str | None = None
    branch: str | None = None
    remote: str = "origin"
    exclude: list[str] = field(default_factory=list)
    submodules: list[str] = field(default_factory=list)


def _load_config(root: Path) -> Config:
    path = root / CONFIG_FILE
    if not path.is_file():
        return Config()
    try:
        data = tomllib.loads(path.read_text(encoding="utf-8"))
    except tomllib.TOMLDecodeError as e:
        raise IssueError(f"{path}: {e}")
    unknown = set(data) - CONFIG_KEYS
    if unknown:
        raise IssueError(f"{path}: unknown key(s) {', '.join(sorted(unknown))}; known are {', '.join(sorted(CONFIG_KEYS))}")
    return Config(**data)


@dataclass
class Repo:
    root: Path
    name: str
    # The prefix an id from this repository carries when shown from the top one; empty for the top one.
    qualifier: str
    config: Config
    gitmodules_branch: str | None = None
    _issues: list[Issue] | None = None
    # One look at the disk for a command that asks several questions and writes nothing between them.
    _shared_look: Future | None = None

    def differing(self) -> tuple[list[str], list[str], list[str]]:
        return self._shared_look.result() if self._shared_look is not None else _differing(self.root)

    @property
    def branch(self) -> str:
        """The integration branch a claim pushes to: the config's, the superproject's .gitmodules', origin's HEAD, or main."""
        if self.config.branch:
            return self.config.branch
        if self.gitmodules_branch:
            return self.gitmodules_branch
        head = _git(self.root, "symbolic-ref", "--short", f"refs/remotes/{self.config.remote}/HEAD", check=False)
        if head.returncode == 0 and "/" in head.stdout:
            return head.stdout.strip().split("/", 1)[1]
        return "main"

    def excluded(self, rel: str) -> bool:
        return any(rel == e.rstrip("/") or rel.startswith(e.rstrip("/") + "/") for e in self.config.exclude)

    def issues(self) -> list[Issue]:
        if self._issues is None:
            files = _issue_files(self)
            paths = [self.root / rel for rel in files if not self.excluded(rel)]
            # Opening a file is what takes the time on Windows, and goes on beside others.
            with ThreadPoolExecutor() as pool:
                texts = pool.map(lambda p: p.read_text(encoding="utf-8", errors="replace"), paths)
                self._issues = [_load_issue(self, p, text) for p, text in zip(paths, texts)]
        return self._issues


@dataclass
class Issue:
    repo: Repo
    path: Path
    id: str
    scope: str
    # The folder below docs/issues/ an open issue is filed in, "" for docs/issues/ itself and for every closed issue.
    group: str
    closed: bool
    text: str
    meta: dict
    key_lines: dict[str, int]
    title: str | None
    title_line: int
    errors: list[tuple[int, str]]

    @property
    def type(self) -> str:
        return self.id.split("-", 1)[0]

    @property
    def qid(self) -> str:
        return f"{self.repo.qualifier}:{self.id}" if self.repo.qualifier else self.id

    @property
    def rel(self) -> str:
        return self.path.relative_to(self.repo.root).as_posix()

    def get(self, key: str) -> str | None:
        value = self.meta.get(key)
        return value if isinstance(value, str) and value else None

    def get_list(self, key: str) -> list[str]:
        value = self.meta.get(key)
        if isinstance(value, str):
            return [value] if value else []
        return [v for v in value if isinstance(v, str)] if isinstance(value, list) else []

    def refs(self) -> list[tuple[str, str]]:
        value = self.meta.get("refs")
        if not isinstance(value, list):
            return []
        return [next(iter(r.items())) for r in value
                if isinstance(r, dict) and len(r) == 1 and isinstance(next(iter(r.values())), str)]


def _load_issue(repo: Repo, path: Path, text: str | None = None) -> Issue:
    """The issue at `path`, read from disk, or from `text` when given: what a commit is about to write there."""
    rel = path.relative_to(repo.root).as_posix()
    parts = rel.split("/")
    at = max(i for i in range(len(parts) - 1) if parts[i:i + 2] == ["docs", "issues"])
    scope, rest = "/".join(parts[:at]), parts[at + 2:]
    errors: list[tuple[int, str]] = []
    closed, group = False, "/".join(rest[:-1])
    if rest[0] == CLOSED_DIR:
        closed, group = True, ""
        if not (len(rest) == 4 and re.fullmatch(r"\d{4}", rest[1]) and re.fullmatch(r"0[1-9]|1[0-2]", rest[2])):
            errors.append((1, f"a closed issue lives in docs/issues/{CLOSED_DIR}/<yyyy>/<mm>/, mm two digits; not {'/'.join(rest[:-1])}/"))
    elif rest[0] == "closed" and len(rest) > 1:
        # The folder's name before it became a dot folder; read as closed, so the one finding is the rename.
        closed, group = True, ""
        errors.append((1, f"closed issues live in docs/issues/{CLOSED_DIR}/ now: `git mv` the closed/ folder to {CLOSED_DIR}/"))
    elif group and not GROUP_RE.match(group):
        errors.append((1, f"a group folder below docs/issues/ is lowercase kebab-case, and only {CLOSED_DIR}/ starts with a dot; not {group}/"))
    stem = path.stem
    if not ID_RE.match(stem):
        errors.append((1, f"the file name must be <type>-<slug>.md, type one of {', '.join(TYPES)}, slug lowercase kebab-case"))

    if text is None:
        text = path.read_text(encoding="utf-8", errors="replace")
    text = text.replace("\r\n", "\n")
    meta, key_lines, body, body_line, error = _parse_meta(text)
    if error:
        errors.append((1, error))
    title, title_line = None, body_line
    for i, line in enumerate(body):
        if line.strip():
            title_line = body_line + i
            if line.startswith("# "):
                title = line[2:].strip()
            break
    if title is None:
        errors.append((title_line, "the first line after the frontmatter must be the title, `# <title>`"))
    return Issue(repo, path, stem, scope, group, closed, text, meta, key_lines, title, title_line, errors)


class Workspace:
    """The repository the command runs in, plus its checked-out submodules, each a repository of issues of its own."""

    def __init__(self, cwd: Path, *, with_submodules: bool = False, top_only: bool = False):
        self.cwd = cwd.resolve()
        root = _toplevel(self.cwd)
        config = _load_config(root)
        self.top = Repo(root, config.name or root.name, "", config)
        self.subs: list[Repo] = []
        listed = _git(root, "config", "-f", ".gitmodules", "--get-regexp", r"^submodule\..*\.path$", check=False)
        for line in listed.stdout.splitlines() if (root / ".gitmodules").is_file() else []:
            key, rel = line.split(" ", 1)
            sub = root / rel
            if not (sub / ".git").exists():
                continue
            name = key[len("submodule."):-len(".path")]
            branch = _git(root, "config", "-f", ".gitmodules", f"submodule.{name}.branch", check=False).stdout.strip()
            sub_config = _load_config(sub)
            sub_name = sub_config.name or Path(rel).name
            self.subs.append(Repo(sub.resolve(), sub_name, sub_name, sub_config, branch or None))
        configured = {Path(p).as_posix().rstrip("/") for p in config.submodules}
        if top_only:
            self.default = [self.top]
        else:
            self.default = [self.top] + [r for r in self.subs
                                         if with_submodules or r.root.relative_to(root).as_posix() in configured]

    @property
    def all(self) -> list[Repo]:
        return [self.top, *self.subs]

    def repo_named(self, name: str) -> Repo | None:
        return next((r for r in self.all if r.name == name), None)

    def repo_containing(self, path: Path) -> Repo:
        path = path.resolve()
        owners = [r for r in self.all if path == r.root or r.root in path.parents]
        if not owners:
            raise IssueError(f"{path} is outside {self.top.root}")
        return max(owners, key=lambda r: len(r.root.parts))

    def lookup(self, qid: str, origin: Repo) -> Issue | None:
        """The issue `qid` names, read from `origin` when unqualified."""
        m = QID_RE.match(qid)
        if not m:
            return None
        repo = self.repo_named(m.group(1)) if m.group(1) else origin
        if repo is None:
            return None
        return next((i for i in repo.issues() if i.id == m.group(2)), None)

    def resolve(self, query: str) -> Issue:
        """What a user typed: a path, a (qualified) id, or a fragment unique among the ids."""
        path = (self.cwd / query)
        if query.endswith(".md") and path.is_file():
            repo = self.repo_containing(path)
            found = [i for i in repo.issues() if i.path == path.resolve()]
            if found:
                return found[0]
            raise IssueError(f"{query} is not an issue file")
        m = QID_RE.match(query)
        if m and m.group(1):
            repo = self.repo_named(m.group(1))
            if repo is None:
                raise IssueError(f"no checked-out repository named {m.group(1)}")
            hits = [i for i in repo.issues() if i.id == m.group(2)]
        else:
            hits = [i for r in self.default for i in r.issues() if i.id == query]
            hits = hits or [i for r in self.all for i in r.issues() if i.id == query]
            hits = hits or [i for r in self.default for i in r.issues() if query in i.id]
        if len(hits) == 1:
            return hits[0]
        if not hits:
            raise IssueError(f"no issue matches {query!r}")
        raise IssueError(f"{query!r} is ambiguous: {', '.join(i.qid for i in hits)}")

    def show_path(self, path: Path) -> str:
        """`path` relative to where the command runs, so it is clickable from there."""
        return Path(os.path.relpath(path, self.cwd)).as_posix()


# ---------------------------------------------------------------------------
# new / list / show
# ---------------------------------------------------------------------------

def _today() -> str:
    return dt.date.today().isoformat()


def _now_stamp() -> str:
    return dt.datetime.now(dt.timezone.utc).strftime("%Y-%m-%dT%H:%MZ")


def _default_group(issues_dir: Path, issue_id: str) -> str:
    """Where an issue goes when nobody says: the group folder named after its type, if the folder has one."""
    kind = issue_id.split("-", 1)[0]
    return kind if (issues_dir / kind).is_dir() else ""


def _check_group(group: str) -> str:
    group = group.strip("/")
    if group in ("", "."):
        return ""
    if not GROUP_RE.match(group) or group.split("/")[0] == "closed":
        raise IssueError(f"{group!r} is no group: lowercase kebab-case folders below docs/issues/, and not closed/")
    return group


def cmd_new(ws: Workspace, args: argparse.Namespace) -> int:
    issue_id = args.name if args.slug is None else f"{args.name}-{args.slug}"
    if not ID_RE.match(issue_id):
        raise IssueError(f"{issue_id!r} is no issue id: <type>-<slug>, type one of {', '.join(TYPES)}, slug lowercase kebab-case")
    owner = (ws.cwd / (args.in_ or ".")).resolve()
    group = args.group
    # `--in` may name the issue folder itself, or a group folder in it.
    at = next((i for i in range(len(owner.parts) - 2, -1, -1) if owner.parts[i:i + 2] == ("docs", "issues")), None)
    if at is not None:
        if group is None and len(owner.parts) > at + 2:
            group = "/".join(owner.parts[at + 2:])
        owner = Path(*owner.parts[:at])
    if owner.name == "docs" and not args.force:
        raise IssueError(f"--in names the directory owning the issue, so {ws.show_path(owner)} would file it in "
                         f"{ws.show_path(owner / 'docs' / 'issues')}; pass the owner itself, or --force if a docs/ folder really owns it")
    repo = ws.repo_containing(owner)
    taken = [i for i in repo.issues() if i.id == issue_id]
    if taken:
        raise IssueError(f"{issue_id} exists already: {ws.show_path(taken[0].path)}")
    if args.priority and args.priority not in PRIORITIES:
        raise IssueError(f"priority is one of {', '.join(PRIORITIES)}")

    fm = [f"created: {_today()}"]
    if args.priority:
        fm.append(f"priority: {args.priority}")
    if args.tag:
        fm.append(f"tags: [{', '.join(_scalar(t) for t in args.tag)}]")
    if args.parent:
        fm.append(f"parent: {_scalar(args.parent)}")
    if args.ref:
        fm.append("refs:")
        for ref in args.ref:
            kind, sep, value = ref.partition(":")
            if not sep or kind not in REF_KINDS:
                raise IssueError(f"--ref is <kind>:<value>, kind one of {', '.join(REF_KINDS)}; not {ref!r}")
            fm.append(f"  - {kind}: {_scalar(value)}")
    title = args.title or issue_id.split("-", 1)[1].replace("-", " ").capitalize()
    body = args.body or "What is wrong or wanted, and what is already known."
    issues_dir = owner / "docs" / "issues"
    group = _check_group(group) if group is not None else _default_group(issues_dir, issue_id)
    path = issues_dir / group / f"{issue_id}.md"
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text("\n".join(["---", *fm, "---", "", f"# {title}", "", body, ""]), encoding="utf-8", newline="\n")
    print(ws.show_path(path))
    return 0


def _claim_label(issue: Issue) -> str:
    by = issue.get("claimed-by")
    return f"@{_claim_text(issue.meta)} {(issue.get('claimed-at') or '')[:10]}".rstrip() if by else ""


def _is_blocked(ws: Workspace, issue: Issue) -> bool:
    return any((b := ws.lookup(q, issue.repo)) is not None and not b.closed for q in issue.get_list("blocked-by"))


def _matches_list_filters(ws: Workspace, issue: Issue, args: argparse.Namespace, me: str | None) -> bool:
    if args.closed and not issue.closed or not (args.closed or args.all) and issue.closed:
        return False
    if args.type and issue.type not in args.type:
        return False
    if args.tag and not set(args.tag) <= set(issue.get_list("tags")):
        return False
    if args.priority and (issue.get("priority") or "normal") != args.priority:
        return False
    by = issue.get("claimed-by")
    if args.claimed and not by or args.unclaimed and by:
        return False
    if me is not None and not (by and me.lower() in by.lower() and issue.get("claimed-as") in (None, _session() or issue.get("claimed-as"))):
        return False
    if args.stale is not None:
        at = issue.get("claimed-at")
        if not (by and at and _STAMP_RE.match(at)):
            return False
        claimed = dt.datetime.strptime(at[:16], "%Y-%m-%dT%H:%M").replace(tzinfo=dt.timezone.utc)
        if dt.datetime.now(dt.timezone.utc) - claimed < dt.timedelta(days=args.stale):
            return False
    if args.in_:
        where = (ws.cwd / args.in_).resolve()
        owner = (issue.repo.root / issue.scope).resolve()
        if owner != where and where not in owner.parents:
            return False
    if args.grep and not re.search(args.grep, f"{issue.id}\n{issue.text}", re.I):
        return False
    return True


def cmd_list(ws: Workspace, args: argparse.Namespace) -> int:
    me = _git_out(ws.top.root, "config", "user.name") if args.mine else None
    repos = [ws.repo_named(args.repo)] if args.repo else ws.default
    if repos == [None]:
        raise IssueError(f"no checked-out repository named {args.repo}")
    rank = {"next": 0, "someday": 2}
    found = [i for r in repos for i in r.issues() if _matches_list_filters(ws, i, args, me)]
    found.sort(key=lambda i: (ws.all.index(i.repo), i.scope, rank.get(i.get("priority") or "", 1), TYPES.index(i.type)
                              if i.type in TYPES else 99, i.id))

    # An epic's children follow it, indented, when both are listed.
    listed = {id(i) for i in found}
    children: dict[int, list[Issue]] = {}
    roots = []
    for issue in found:
        parent = ws.lookup(issue.get("parent") or "", issue.repo)
        if parent is not None and id(parent) in listed and parent is not issue:
            children.setdefault(id(parent), []).append(issue)
        else:
            roots.append(issue)
    rows: list[tuple[str, Issue]] = []

    def visit(issue: Issue, depth: int) -> None:
        rows.append(("  " * depth + issue.qid, issue))
        for child in children.get(id(issue), []):
            visit(child, depth + 1)

    for issue in roots:
        visit(issue, 0)
    width_id = max((len(r[0]) for r in rows), default=0)
    width_scope = max((len(i.scope or "/") for _, i in rows), default=0)
    for label, issue in rows:
        flags = [f for f in (
            _claim_label(issue),
            "next" if issue.get("priority") == "next" else "",
            "blocked" if not issue.closed and _is_blocked(ws, issue) else "",
            f"closed {issue.get('closed') or ''} {issue.get('resolution') or ''}".strip() if issue.closed else "",
        ) if f]
        suffix = f"  [{'] ['.join(flags)}]" if flags else ""
        print(f"{label:<{width_id}}  {issue.scope or '/':<{width_scope}}  {issue.title or '(no title)'}{suffix}")
    print(f"{len(rows)} issue(s)", file=sys.stderr)
    return 0


def cmd_show(ws: Workspace, args: argparse.Namespace) -> int:
    issue = ws.resolve(args.id)
    print(f"{issue.qid}  {ws.show_path(issue.path)}")
    print()
    print(issue.text.rstrip("\n"))
    kids = [i for r in ws.all for i in r.issues() if ws.lookup(i.get("parent") or "", i.repo) is issue]
    if kids:
        done = sum(1 for k in kids if k.closed)
        print(f"\nchildren: {done} of {len(kids)} closed")
        for k in sorted(kids, key=lambda k: (k.closed, k.id)):
            print(f"  {'x' if k.closed else ' '} {k.qid}  {k.title or ''}")
    return 0


# ---------------------------------------------------------------------------
# known — which issues a file, a line, a test, a symbol or some text belongs to
# ---------------------------------------------------------------------------

def _marked_in_index(root: Path) -> set[str]:
    """Files of the index among which are all that have a marker; whoever asks reads them.

    Searching a checkout of 100 000 files takes 2 s and nearly all of them are as they were the last time.
    So the files of one commit that have a marker are remembered, and each that the index has otherwise than that commit joins them.
    """
    remembered = Path(_git_out(root, "rev-parse", "--absolute-git-dir")) / _MARKED_FILE
    try:
        known = json.loads(remembered.read_text(encoding="utf-8"))
        if known["words"] == list(_MARKER_WORDS):
            # It fails for a commit that is gone.
            since = _git(root, "diff", "--cached", "--name-only", "--no-renames", "--ignore-submodules=all", "-z", known["commit"], "--", check=False)
            names = {p for p in since.stdout.split("\0") if p}
            if since.returncode == 0 and len(names) <= _MOST_DIFFERING:
                return {*known["files"], *names}
    except (OSError, ValueError, KeyError, TypeError):
        pass

    def search(*of: str) -> set[str]:
        words = [a for w in _MARKER_WORDS for a in ("-e", w)]
        held = _git(root, "grep", "-l", "-z", "-I", "-F", *words, *of, check=False)
        if held.returncode > 1:
            raise IssueError(f"git grep failed in {root}:\n{held.stderr.strip()}")
        return {p for p in held.stdout.split("\0") if p}

    head = _git(root, "rev-parse", "--verify", "-q", "HEAD^{commit}", check=False).stdout.strip()
    if not head:
        return search("--cached")
    files = {p.removeprefix(f"{head}:") for p in search(head)}
    _remember(remembered, {"words": list(_MARKER_WORDS), "commit": head, "files": sorted(files)})
    since = _git(root, "diff", "--cached", "--name-only", "--no-renames", "--ignore-submodules=all", "-z", head, "--").stdout
    return files | {p for p in since.split("\0") if p}


def _remember(path: Path, what: dict) -> None:
    """Written whole or not at all, and a checkout that cannot be written to only searches again."""
    temporary = path.with_name(f"{path.name}.{os.getpid()}.tmp")
    try:
        temporary.write_text(json.dumps(what), encoding="utf-8")
        temporary.replace(path)
    except OSError:
        temporary.unlink(missing_ok=True)


def _markers(repo: Repo) -> list[tuple[str, int, str | None, str]]:
    """Every marker in the repository's files: (path, line, qualifier, id); issue files themselves are skipped."""
    # git finds the files that have one: the index's as they are there, and from the disk only what differs from it.
    # Opening each of a large checkout's files takes some 10 s on Windows, and minutes beside a build.
    with ThreadPoolExecutor() as pool:
        differing = pool.submit(repo.differing)
        marked = _marked_in_index(repo.root)
        untracked, modified, _ = differing.result()
        asked = [rel for rel in sorted({*marked, *untracked, *modified})
                 if not (repo.excluded(rel) or "docs/issues/" in f"/{rel}" or rel == CONFIG_FILE)]
        contents = list(pool.map(lambda rel: _scannable(repo.root / rel), asked))
    found = []
    for rel, data in zip(asked, contents):
        if b"\0" in data[:8192] or not any(w.encode() in data for w in _MARKER_WORDS):
            continue
        for n, line in enumerate(data.decode("utf-8", errors="replace").splitlines(), 1):
            for m in MARKER_RE.finditer(line):
                found.append((rel, n, m.group(1), m.group(2)))
    return found


def _scannable(path: Path) -> bytes:
    """What `path` has, and nothing for a file that is gone or too large to have been written by hand."""
    try:
        return path.read_bytes() if path.stat().st_size <= _MAX_SCAN_BYTES else b""
    except OSError:
        return b""


def _file_ref(value: str) -> tuple[str, int | None, int | None]:
    m = _LINES_RE.match(value)
    if m:
        first = int(m.group(2))
        return m.group(1), first, int(m.group(3)) if m.group(3) else first
    return value, None, None


def _names_test(ref: str, test: str) -> bool:
    """Whether a `test:` ref names `test`, as `known` matches one: a glob, or either containing the other."""
    v, t = ref.lower(), test.lower()
    return fnmatch.fnmatch(t, v) or t in v or v in t


def open_issues_naming_test(test: str, *, cwd: Path) -> list[str]:
    """The ids of the open issues whose `test:` ref names `test`, in the repository at `cwd` and the submodules it tracks.

    Stricter than `known`, since a caller acts on the answer unread: a ref, never a mention in the text, and the ref as a
    glob over the whole name or over an invoked test's own, never one name merely containing the other.
    """
    return open_issues_naming_tests([test], cwd=cwd)[test]


def open_issues_naming_tests(tests: list[str], *, cwd: Path) -> dict[str, list[str]]:
    """`open_issues_naming_test` for each of `tests`, reading the issues once: each read lists and parses every issue file.

    A binary that ends without a report reds every case it holds, so a caller asks this of a thousand tests at once.
    """
    ws = Workspace(cwd)
    globs = [(issue.qid, value.lower()) for repo in ws.default for issue in repo.issues() if not issue.closed
             for kind, value in issue.refs() if kind == "test"]
    out: dict[str, list[str]] = {}
    for test in tests:
        names = {test.lower(), test.rsplit(" / ", 1)[-1].lower()}
        qids: list[str] = []
        for qid, glob in globs:
            if qid not in qids and any(fnmatch.fnmatchcase(n, glob) for n in names):
                qids.append(qid)
        out[test] = qids
    return out


def cmd_known(ws: Workspace, args: argparse.Namespace) -> int:
    query = args.query
    hits: list[tuple[Issue, str]] = []
    m = _LINES_RE.match(query)
    target = ws.cwd / (m.group(1) if m else query)
    repos = list(ws.default)

    if target.exists():
        repo = ws.repo_containing(target)
        repos += [] if repo in repos else [repo]
        rel = target.resolve().relative_to(repo.root).as_posix()
        first = int(m.group(2)) if m else None
        last = int(m.group(3)) if m and m.group(3) else first
        for issue in repo.issues():
            for kind, value in issue.refs():
                if kind != "file":
                    continue
                ref_path, ref_first, ref_last = _file_ref(value)
                ref_path = ref_path.rstrip("/")
                if rel != ref_path and not rel.startswith(ref_path + "/"):
                    continue
                if first is not None and ref_first is not None and (ref_last < first or last < ref_first):
                    continue
                hits.append((issue, f"refs file: {value}"))
        # A marker counts for its whole file: it sits above the code it marks, rarely on the queried line.
        for marker_rel, line, qualifier, issue_id in _markers(repo):
            if marker_rel == rel:
                issue = ws.lookup(f"{qualifier}:{issue_id}" if qualifier else issue_id, repo)
                if issue is not None:
                    hits.append((issue, f"marked at {marker_rel}:{line}"))
    else:
        lowered = query.lower()
        for issue in (i for r in repos for i in r.issues()):
            for kind, value in issue.refs():
                v = value.lower()
                if kind == "test" and _names_test(value, query):
                    hits.append((issue, f"refs test: {value}"))
                elif kind == "symbol" and (v == lowered or v.endswith("::" + lowered) or lowered.endswith("::" + v)):
                    hits.append((issue, f"refs symbol: {value}"))
            if lowered in issue.id or lowered in issue.text.lower():
                hits.append((issue, "mentions it"))

    seen: dict[int, Issue] = {}
    reasons: dict[int, list[str]] = {}
    for issue, why in hits:
        if args.open and issue.closed:
            continue
        seen[id(issue)] = issue
        reasons.setdefault(id(issue), []).append(why)
    for key, issue in sorted(seen.items(), key=lambda kv: (kv[1].closed, kv[1].qid)):
        state = f"  [closed {issue.get('closed') or '?'} {issue.get('resolution') or '?'}]" if issue.closed else ""
        print(f"{issue.qid}  {issue.title or ''}{state}")
        print(f"    {ws.show_path(issue.path)}; {'; '.join(dict.fromkeys(reasons[key]))}")
    if not seen:
        print(f"no known issue matches {query!r}", file=sys.stderr)
    return 0 if seen else 1


# ---------------------------------------------------------------------------
# claim / release — one commit, built on the remote branch and pushed alone
# ---------------------------------------------------------------------------

def _remote_path(repo: Repo, base: str, issue_id: str) -> str | None:
    names = _git_out(repo.root, "ls-tree", "-r", "--name-only", base).splitlines()
    hits = [n for n in names if n.endswith(f"/{issue_id}.md") and "docs/issues/" in f"/{n}"]
    return hits[0] if hits else None


def _in_head(repo: Repo, rev: str, rel: str) -> str | None:
    """The blob `rel` is at `rev`, or None when `rev` does not have it."""
    proc = _git(repo.root, "rev-parse", "-q", "--verify", f"{rev}:{rel}", check=False)
    return proc.stdout.strip() if proc.returncode == 0 else None


def _push_commit(repo: Repo, message: str, build) -> None:
    """Commit `build(base)`, a {path: text, or None to delete} map, on top of the remote integration branch, push only that commit, then merge it locally.

    A rejected push means someone pushed first: it refetches, so `build` judges against the state that won.
    Unpushed local commits stay local, and so do uncommitted changes to every path `build` does not name.
    """
    remote, branch = repo.config.remote, repo.branch
    tracking = f"refs/remotes/{remote}/{branch}"
    subject = message.split("\n", 1)[0]

    for _ in range(_PUSH_ATTEMPTS):
        _git(repo.root, "fetch", "-q", remote, f"+refs/heads/{branch}:{tracking}")
        base = _git_out(repo.root, "rev-parse", "--verify", f"{tracking}^{{commit}}")
        changes = build(base)
        with tempfile.TemporaryDirectory() as tmp:
            env = {**os.environ, "GIT_INDEX_FILE": str(Path(tmp) / "index")}
            _git(repo.root, "read-tree", base, env=env)
            for path, text in changes.items():
                if text is None:
                    _git(repo.root, "update-index", "--force-remove", "--", path, env=env)
                    continue
                # `--path` applies the path's filters, so a checkout with autocrlf commits what `git add` would.
                blob = _git_out(repo.root, "hash-object", "-w", "--stdin", f"--path={path}", stdin=text.encode("utf-8"))
                mode = (_git_out(repo.root, "ls-tree", base, "--", path).split() or ["100644"])[0]
                _git(repo.root, "update-index", "--add", "--cacheinfo", f"{mode},{blob},{path}", env=env)
            tree = _git(repo.root, "write-tree", env=env).stdout.strip()
        if tree == _git_out(repo.root, "rev-parse", f"{base}^{{tree}}"):
            raise IssueError(f"nothing to commit: {remote}/{branch} already has these files as they are here")
        commit = _git_out(repo.root, "commit-tree", tree, "-p", base, "-m", message)
        push = _git(repo.root, "push", "-q", remote, f"{commit}:refs/heads/{branch}", check=False)
        if push.returncode == 0:
            break
        if not re.search(r"rejected|fetch first|non-fast-forward|stale info", push.stderr):
            raise IssueError(f"pushing `{subject}` failed:\n{push.stderr.strip()}")
    else:
        raise IssueError(f"gave up after {_PUSH_ATTEMPTS} pushes were rejected; {remote}/{branch} is moving fast")
    _git(repo.root, "update-ref", tracking, commit)
    print(f"{subject}: pushed {commit[:10]} to {remote}/{branch}")

    # A path the commit carries that the checkout holds uncommitted goes back to HEAD first, so the merge may update it.
    held = []
    for path in changes:
        local = repo.root / path
        if _in_head(repo, "HEAD", path) is not None:
            if _git(repo.root, "diff", "--quiet", "HEAD", "--", path, check=False).returncode != 0:
                _git(repo.root, "checkout", "-q", "HEAD", "--", path)
                held.append(path)
        elif local.exists() or _is_tracked(repo.root, path):
            _git(repo.root, "rm", "-q", "--cached", "--ignore-unmatch", "--", path)
            local.unlink(missing_ok=True)
            held.append(path)
    if _git(repo.root, "merge-base", "--is-ancestor", "HEAD", commit, check=False).returncode == 0:
        _git(repo.root, "merge", "--ff-only", "-q", commit)
        return
    if _git(repo.root, "symbolic-ref", "-q", "HEAD", check=False).returncode == 0:
        merged = _git(repo.root, "merge", "--no-edit", "-q", "-m", f"Merge {subject}", commit, check=False)
        if merged.returncode == 0:
            print(f"merged it into the local branch, which has commits {remote}/{branch} does not")
            return
        _git(repo.root, "merge", "--abort", check=False)
    for path in held:
        if changes[path] is None:
            (repo.root / path).unlink(missing_ok=True)
        else:
            (repo.root / path).write_text(changes[path], encoding="utf-8", newline="\n")
    print(f"warning: the checkout was not updated; `git pull` brings `{subject}` in", file=sys.stderr)


def _publish(ws: Workspace, issue: Issue, verb: str, mutate) -> None:
    """Commit `mutate(text, base)` of the issue as `<verb> <id>`, pushed alone; `mutate` sees the remote's text and the commit it builds on."""
    repo, rel = issue.repo, issue.rel
    untracked = not _is_tracked(repo.root, rel)
    if not untracked and _git(repo.root, "diff", "--quiet", "HEAD", "--", rel, check=False).returncode != 0:
        raise IssueError(f"{ws.show_path(issue.path)} has uncommitted changes; commit or discard them before you {verb}")
    remote, branch = repo.config.remote, repo.branch

    def build(base: str) -> dict[str, str | None]:
        path = _remote_path(repo, base, issue.id)
        if path is None:
            if not untracked:
                raise IssueError(f"{issue.id} is committed here but not on {remote}/{branch}: push it first")
            return {rel: mutate(issue.text, base)}
        if untracked:
            raise IssueError(f"{remote}/{branch} already has an issue {issue.id}, at {path}")
        if f"/docs/issues/{CLOSED_DIR}/" in f"/{path}":
            raise IssueError(f"{issue.id} is closed on {remote}/{branch}")
        return {path: mutate(_git(repo.root, "show", f"{base}:{path}").stdout.replace("\r\n", "\n"), base)}

    _push_commit(repo, f"{verb} {issue.id}" + _agent_trailer(), build)


def _agent_trailer() -> str:
    """The Assisted-By trailer of a commit the tool writes in an agent's session, which Claude Code marks with CLAUDECODE; empty otherwise.
    The session does not say which model runs it, so the trailer names the agent alone."""
    return "\n\nAssisted-By: Claude Code" if os.environ.get("CLAUDECODE") else ""


def publish_files(repo: Repo, rels: list[str], message: str) -> None:
    """Commit the working-tree state of `rels`, deleted ones as deletions, and push that commit alone.

    Each path must be the same in HEAD and on the remote branch, so the commit carries exactly the local edits and overwrites nobody's.
    """
    remote, branch = repo.config.remote, repo.branch

    def build(base: str) -> dict[str, str | None]:
        changes: dict[str, str | None] = {}
        for rel in rels:
            if _in_head(repo, "HEAD", rel) != _in_head(repo, base, rel):
                raise IssueError(f"{rel} differs between HEAD and {remote}/{branch}; pull, or push the commits that changed it, first")
            path = repo.root / rel
            changes[rel] = path.read_bytes().decode("utf-8", errors="replace") if path.is_file() else None
        return changes

    _push_commit(repo, message, build)


def _who(ws: Workspace, repo: Repo) -> str:
    """Who claims and releases: the git identity, never a label; an agent's commits already say an agent did the work."""
    name = _git(repo.root, "config", "user.name", check=False).stdout.strip()
    if not name:
        raise IssueError("no git user.name here; set it with `git config user.name <name>`")
    return name


# What sessions are called: a name is what its session's id picks from these, so a word that is added, dropped or moved renames them all.
_NAME_COLORS = (
    "amber apricot azure beige black blue brass bronze brown cerulean cobalt copper coral cream crimson cyan "
    "ebony emerald fuchsia gold gray green hazel indigo ivory jade khaki lavender lemon lilac lime magenta "
    "mahogany maroon mauve mint mustard navy ochre olive orange peach pearl pink plum purple red rose "
    "ruby russet rust saffron salmon sapphire scarlet sepia silver tan teal topaz turquoise umber violet white").split()
_NAME_ADJECTIVES = (
    "agile alert ample avid bold brave brisk bright calm careful cheery clever cosmic cozy crisp curious "
    "daring deft eager early earnest easy fair fearless fleet fond frank gentle glad grand happy hardy "
    "honest humble jolly keen kind lively loyal lucky mellow merry mighty modest neat nimble noble patient "
    "placid plucky polite proud quick quiet ready serene sharp sleek snug steady sturdy sunny swift witty").split()
_NAME_CREATURES = (
    "albatross alpaca antelope badger beaver bison bobcat camel caribou cheetah cougar crane cricket dolphin dragonfly eagle "
    "egret falcon ferret finch fox gazelle gecko gibbon goose hare hawk hedgehog heron ibex iguana jackal "
    "jaguar kestrel kingfisher koala lemur leopard lizard llama lynx magpie marmot marten meerkat mole moose narwhal "
    "newt ocelot octopus orca osprey otter owl panda pelican penguin puffin raven seal stork tapir wombat").split()


def session_name(session_id: str) -> str:
    """What a session is called everywhere, as `teal-quiet-heron`: made of its id alone, so nothing has to be kept."""
    bits = int.from_bytes(hashlib.sha256(session_id.encode("utf-8")).digest()[:8], "big")
    words = []
    for names in (_NAME_COLORS, _NAME_ADJECTIVES, _NAME_CREATURES):
        bits, at = divmod(bits, len(names))
        words.append(names[at])
    return "-".join(words)


def _session() -> str | None:
    """The name of the agent session this runs in; None for a person."""
    session_id = os.environ.get("CLAUDE_CODE_SESSION_ID", "").strip()
    return session_name(session_id) if session_id else None


def _claim_text(meta: dict) -> str:
    session = meta.get("claimed-as")
    return f"{meta.get('claimed-by')} as {session}" if session else f"{meta.get('claimed-by')}"


def _is_own(meta: dict, who: str, session: str | None) -> bool:
    """Whether a claim is ours: a person's are those of all their sessions, and a session's are its own and those that name no session."""
    held_by = meta.get("claimed-as")
    return claimant(meta["claimed-by"]) == who and (session is None or held_by is None or held_by == session)


def cmd_whoami(ws: Workspace, args: argparse.Namespace) -> int:
    who, session = _who(ws, ws.top), _session()
    print(f"{who} as {session}" if session else who)
    return 0


def claimant(claimed_by: str) -> str:
    """The identity a claim belongs to: a claim made under the retired label `Claude (for <name>)` is `<name>`'s."""
    legacy = re.fullmatch(r"Claude \(for (.+)\)", claimed_by.strip())
    return legacy[1] if legacy else claimed_by.strip()


def cmd_claim(ws: Workspace, args: argparse.Namespace) -> int:
    issue = ws.resolve(args.id)
    if issue.closed:
        raise IssueError(f"{issue.qid} is closed")
    who, session = _who(ws, issue.repo), _session()
    me = f"{who} as {session}" if session else who
    if args.renew and args.force:
        raise IssueError("--renew refreshes one's own claim and --force takes over another's; pass one of them")

    def mutate(text: str, base: str) -> str:
        meta = _parse_meta(text)[0]
        by = meta.get("claimed-by")
        if args.renew:
            if not by:
                raise IssueError(f"{issue.qid} is not claimed; claim it without --renew")
            if not _is_own(meta, who, session):
                raise IssueError(f"{issue.qid} is claimed by {_claim_text(meta)}, not {me}; --renew refreshes only one's own claim")
        elif by and not args.force:
            raise IssueError(f"{issue.qid} is claimed by {_claim_text(meta)} since {meta.get('claimed-at') or '?'}; --force takes it over")
        claimed = set_fields(text, {"claimed-by": who, "claimed-as": session, "claimed-at": _now_stamp()})
        # A claim skips the pre-push gate, so it runs the issues gate on what it pushes, against the commit it pushes onto:
        # an issue or file that exists only in this checkout would fail every other checkout's gate.
        problems = _check_issue(ws, _load_issue(issue.repo, issue.path, claimed), at=base)
        if problems:
            listed = "\n".join(f"  {ws.show_path(issue.path)}:{n}: {msg}" for n, msg in problems)
            raise IssueError(f"{issue.qid} would not pass `issues check`, and a claim pushes without the gate:\n{listed}")
        return claimed

    _publish(ws, issue, "renew" if args.renew else "claim", mutate)
    return 0


def cmd_release(ws: Workspace, args: argparse.Namespace) -> int:
    issue = ws.resolve(args.id)
    who, session = _who(ws, issue.repo), _session()
    me = f"{who} as {session}" if session else who

    def mutate(text: str, base: str) -> str:
        meta = _parse_meta(text)[0]
        if not meta.get("claimed-by"):
            raise IssueError(f"{issue.qid} is not claimed")
        if not args.force and not _is_own(meta, who, session):
            raise IssueError(f"{issue.qid} is claimed by {_claim_text(meta)}, not {me}; --force releases someone else's claim, and only when asked")
        return set_fields(text, {"claimed-by": None, "claimed-as": None, "claimed-at": None})

    _publish(ws, issue, "release", mutate)
    return 0


# ---------------------------------------------------------------------------
# close / reopen — a move, committed with the change that resolves it
# ---------------------------------------------------------------------------

def _rewrite_links(text: str, rewrite) -> str:
    """Apply `rewrite(target) -> new target | None` to every relative markdown link."""
    def sub(m: re.Match) -> str:
        target = m.group(2)
        if re.match(r"^[a-z][a-z0-9+.-]*:", target) or target.startswith("/"):
            return m.group(0)
        new = rewrite(unquote(target))
        if new is None:
            return m.group(0)
        return f"{m.group(1)}{new.replace(' ', '%20') if '%20' in target else new}{m.group(3) or ''}{m.group(4)}"
    return _LINK_RE.sub(sub, text)


def _move(ws: Workspace, issue: Issue, new_path: Path, updates: dict[str, str | None]) -> None:
    """Move an issue file, its own relative links rebased, and point every markdown link in its repository at the new place."""
    repo, old_path = issue.repo, issue.path
    old_dir, new_dir = old_path.parent, new_path.parent

    def rebase(target: str) -> str | None:
        rebased = Path(os.path.relpath((old_dir / target).resolve(), new_dir)).as_posix()
        # A link to a folder keeps its slash, which a link checker reads as a folder rather than a missing file.
        return rebased + "/" if target.endswith("/") and not rebased.endswith("/") else rebased

    text = _rewrite_links(set_fields(issue.text, updates), rebase)
    new_dir.mkdir(parents=True, exist_ok=True)
    if _is_tracked(repo.root, issue.rel):
        _git(repo.root, "mv", issue.rel, new_path.relative_to(repo.root).as_posix())
    else:
        old_path.replace(new_path)
    new_path.write_text(text, encoding="utf-8", newline="\n")

    for rel in _md_files_naming(repo.root, old_path.name):
        path = repo.root / rel
        if path == new_path or repo.excluded(rel):
            continue
        source = path.read_text(encoding="utf-8", errors="replace")

        def retarget(target: str, here: Path = path.parent) -> str | None:
            if (here / target).resolve() != old_path:
                return None
            return Path(os.path.relpath(new_path, here)).as_posix()

        updated = _rewrite_links(source, retarget)
        if updated != source:
            path.write_bytes(updated.encode("utf-8"))
            print(f"  relinked {ws.show_path(path)}")


def cmd_close(ws: Workspace, args: argparse.Namespace) -> int:
    date = args.date or _today()
    if not _DATE_RE.match(date):
        raise IssueError("--date is yyyy-mm-dd")
    # All are found before one is moved, so that a wrong id closes none.
    issues = list({i.qid: i for i in map(ws.resolve, args.id)}.values())
    for issue in issues:
        if issue.closed:
            raise IssueError(f"{issue.qid} is closed already")
    year, month = date[:4], date[5:7]
    for issue in issues:
        # One closed before may have linked to this one, and was moved and relinked since this was read.
        issue.text = issue.path.read_text(encoding="utf-8", errors="replace")
        new_path = issue.repo.root / issue.scope / "docs" / "issues" / CLOSED_DIR / year / month / f"{issue.id}.md"
        # The claim ends with the work: a closed issue still carrying one is the leftover the guide tells people to clear.
        _move(ws, issue, new_path, {"closed": date, "resolution": args.resolution, "claimed-by": None, "claimed-as": None, "claimed-at": None})
        print(f"closed {issue.qid} as {args.resolution}: {ws.show_path(new_path)}")
    print("commit it together with the change that resolves it", file=sys.stderr)
    return 0


def cmd_reopen(ws: Workspace, args: argparse.Namespace) -> int:
    issue = ws.resolve(args.id)
    if not issue.closed:
        raise IssueError(f"{issue.qid} is open")
    issues_dir = issue.repo.root / issue.scope / "docs" / "issues"
    new_path = issues_dir / _default_group(issues_dir, issue.id) / f"{issue.id}.md"
    _move(ws, issue, new_path, {"closed": None, "resolution": None})
    print(f"reopened {issue.qid}: {ws.show_path(new_path)}")
    return 0


def cmd_move(ws: Workspace, args: argparse.Namespace) -> int:
    issue = ws.resolve(args.id)
    if issue.closed:
        raise IssueError(f"{issue.qid} is closed; a closed issue is filed by its month")
    group = _check_group(args.group)
    new_path = issue.repo.root / issue.scope / "docs" / "issues" / group / f"{issue.id}.md"
    if new_path == issue.path:
        raise IssueError(f"{issue.qid} is in {group or 'docs/issues'}/ already")
    _move(ws, issue, new_path, {})
    print(f"moved {issue.qid}: {ws.show_path(new_path)}")
    return 0


# ---------------------------------------------------------------------------
# check
# ---------------------------------------------------------------------------

class _Resolver:
    """Where a check looks up the issues and files an issue names: the checkout, or the commit `at` of the issue's repository.
    Ids qualified with another repository resolve in its checkout either way."""

    def __init__(self, ws: Workspace, repo: Repo, at: str | None):
        self.ws, self.repo, self.at = ws, repo, at
        self._names: set[str] | None = None

    def issue_type(self, qid: str) -> str | None:
        """The type of the issue `qid` names, or None when there is none."""
        m = QID_RE.match(qid)
        if self.at is not None and m and (not m.group(1) or self.ws.repo_named(m.group(1)) is self.repo):
            if self._names is None:
                self._names = {Path(n).stem for n in _git_out(self.repo.root, "ls-tree", "-r", "--name-only", self.at).splitlines()
                               if "docs/issues/" in f"/{n}" and n.endswith(".md")}
            return m.group(2).split("-", 1)[0] if m.group(2) in self._names else None
        found = self.ws.lookup(qid, self.repo)
        return found.type if found else None

    def _in_submodule(self, rel: str) -> tuple[Path, str, str] | None:
        """Where `rel` lies when it crosses a submodule at `self.at`: its checkout, the commit recorded there, and `rel` inside it.
        The parent's tree holds only that commit, so a path into a submodule is no path of the parent's at all."""
        parts = rel.split("/")
        for i in range(1, len(parts)):
            prefix = "/".join(parts[:i])
            entry = _git(self.repo.root, "ls-tree", self.at, "--", prefix, check=False).stdout.split()
            if len(entry) < 3:
                return None
            if entry[1] == "commit":
                return self.repo.root / prefix, entry[2], "/".join(parts[i:])
            if entry[1] != "tree":
                return None
        return None

    def file_lines(self, rel: str) -> int | None:
        """The line count of the file `rel`, -1 for a directory or an ignored path, None when it does not exist."""
        if self.at is not None:
            root, at, inner = self.repo.root, self.at, rel
            kind = _git(root, "cat-file", "-t", f"{at}:{inner}", check=False)
            if kind.returncode != 0 and (crossed := self._in_submodule(rel)) is not None:
                root, at, inner = crossed
                kind = _git(root, "cat-file", "-t", f"{at}:{inner}", check=False)
            if kind.returncode == 0:
                if kind.stdout.strip() != "blob":
                    return -1
                return len(_git(root, "show", f"{at}:{inner}").stdout.splitlines())
        else:
            target = self.repo.root / rel
            if target.is_dir():
                return -1
            if target.is_file():
                return len(target.read_text(encoding="utf-8", errors="replace").splitlines())
        # A path git ignores is fetched or generated, so it may be absent on this machine and present on the next.
        return -1 if _git(self.repo.root, "check-ignore", "-q", rel, check=False).returncode == 0 else None


def _check_issue(ws: Workspace, issue: Issue, at: str | None = None) -> list[tuple[int, str]]:
    """The problems of `issue`; with `at`, the issues and files it names are looked up in that commit of its repository."""
    problems = list(issue.errors)
    resolve = _Resolver(ws, issue.repo, at)
    meta, line = issue.meta, lambda key: issue.key_lines.get(key, 1)

    for key, pattern, shape in (("created", _DATE_RE, "yyyy-mm-dd"), ("closed", _DATE_RE, "yyyy-mm-dd"),
                                ("claimed-at", _STAMP_RE, "yyyy-mm-ddThh:mmZ, in UTC")):
        if key in meta and not (isinstance(meta[key], str) and pattern.match(meta[key])):
            problems.append((line(key), f"{key} is {shape}"))
    for key, allowed in (("priority", PRIORITIES), ("resolution", RESOLUTIONS)):
        if key in meta and meta[key] not in allowed:
            problems.append((line(key), f"{key} is one of {', '.join(allowed)}"))
    for key in ("claimed-by", "claimed-as", "parent"):
        if key in meta and not isinstance(meta[key], str):
            problems.append((line(key), f"{key} is a single value"))
    for key in ("tags", "blocked-by"):
        value = meta.get(key)
        if value is not None and not (isinstance(value, str) or isinstance(value, list)
                                      and all(isinstance(v, str) for v in value)):
            problems.append((line(key), f"{key} is a list of values"))
    if ("claimed-by" in meta) != ("claimed-at" in meta):
        problems.append((line("claimed-by" if "claimed-by" in meta else "claimed-at"), "claimed-by and claimed-at go together"))
    if "claimed-as" in meta and "claimed-by" not in meta:
        problems.append((line("claimed-as"), "claimed-as names the session of a claim, which claimed-by makes"))

    if issue.closed:
        for key in ("closed", "resolution"):
            if key not in meta:
                problems.append((1, f"a closed issue records `{key}:`"))
        date = issue.get("closed") or ""
        folder = issue.path.parent.parent.name + "-" + issue.path.parent.name
        if _DATE_RE.match(date) and date[:7] != folder:
            problems.append((line("closed"), f"closed {date} belongs in {CLOSED_DIR}/{date[:4]}/{date[5:7]}/"))
    else:
        for key in ("closed", "resolution"):
            if key in meta:
                problems.append((line(key), f"an open issue has no `{key}:`; closing moves it to docs/issues/{CLOSED_DIR}/<yyyy>/<mm>/"))

    parent_id = issue.get("parent")
    if parent_id:
        parent_type = resolve.issue_type(parent_id)
        if parent_type is None:
            problems.append((line("parent"), f"parent {parent_id} does not exist"))
        elif parent_type != "epic":
            problems.append((line("parent"), f"parent {parent_id} is not an epic"))
        if issue.type == "epic":
            problems.append((line("parent"), "an epic has no parent"))
    for qid in issue.get_list("blocked-by"):
        if resolve.issue_type(qid) is None:
            problems.append((line("blocked-by"), f"blocked-by {qid} does not exist"))

    refs = meta.get("refs")
    if refs is not None and not isinstance(refs, list):
        problems.append((line("refs"), "refs is a list of `- <kind>: <value>` items"))
    for ref in refs if isinstance(refs, list) else []:
        if not (isinstance(ref, dict) and len(ref) == 1 and next(iter(ref)) in REF_KINDS
                and isinstance(next(iter(ref.values())), str)):
            problems.append((line("refs"), f"a ref is `- <kind>: <value>`, kind one of {', '.join(REF_KINDS)}; not {ref!r}"))
            continue
        kind, value = next(iter(ref.items()))
        if kind == "issue" and resolve.issue_type(value) is None:
            problems.append((line("refs"), f"refs issue {value}, which does not exist"))
        # A closed issue's files may have moved on since, which is history rather than a problem.
        if kind == "file" and not issue.closed:
            rel, first, last = _file_ref(value)
            lines = resolve.file_lines(rel)
            if lines is None:
                problems.append((line("refs"), f"refs file {rel}, which does not exist"))
            elif first is not None:
                count = max(lines, 0)
                if not 1 <= first <= last <= count:
                    problems.append((line("refs"), f"refs {value}, but {rel} has {count} lines"))
    return problems


def cmd_check(ws: Workspace, args: argparse.Namespace) -> int:
    problems: list[tuple[str, int, str]] = []
    count = 0
    # Nearly all of a check is git going through the checkout, once for each question: side by side they take as long as the slowest.
    pool = ThreadPoolExecutor()
    for repo in ws.default:
        repo._shared_look = pool.submit(_differing, repo.root)
    markers = [pool.submit(_markers, repo) for repo in ws.default]
    listed = [pool.submit(repo.issues) for repo in ws.default]
    pool.shutdown()
    for done in listed:
        done.result()
    for repo in ws.default:
        repo._shared_look.result()
        repo._shared_look = None
    for repo, found in zip(ws.default, markers):
        issues = repo.issues()
        count += len(issues)
        by_id: dict[str, list[Issue]] = {}
        for issue in issues:
            by_id.setdefault(issue.id, []).append(issue)
            problems += [(ws.show_path(issue.path), n, msg) for n, msg in _check_issue(ws, issue)]
        for issue_id, same in by_id.items():
            if len(same) > 1:
                problems += [(ws.show_path(i.path), 1, f"id {issue_id} is used {len(same)} times in {repo.name}; ids are never reused")
                             for i in same]
        for rel, n, qualifier, issue_id in found.result():
            qid = f"{qualifier}:{issue_id}" if qualifier else issue_id
            if qualifier and ws.repo_named(qualifier) is None:
                continue
            target = ws.lookup(qid, repo)
            if target is None:
                problems.append((ws.show_path(repo.root / rel), n, f"marker names {qid}, which does not exist"))
            elif target.closed:
                problems.append((ws.show_path(repo.root / rel), n,
                                 f"marker names {qid}, which is closed: remove the marker, or reopen the issue"))
    for path, n, msg in problems:
        print(f"{path}:{n}: {msg}")
    print(f"issues check: {count} issue(s) in {', '.join(r.name for r in ws.default)}, {len(problems)} problem(s)",
          file=sys.stderr)
    return 1 if problems else 0


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------

def add_arguments(p: argparse.ArgumentParser) -> None:
    """The `issues` CLI on `p`; dev.py calls this on its own subparser, so no dest here may collide with dev.py's."""
    p.add_argument("--with-submodules", action="store_true",
                   help=f"also every checked-out submodule, not only those {CONFIG_FILE} lists")
    p.add_argument("--top-only", action="store_true", help="only the repository itself, none of its submodules")
    sub = p.add_subparsers(dest="issues_cmd", metavar="<command>")

    q = sub.add_parser("new", help="create an issue file (commits nothing)")
    q.add_argument("name", help=f"the type ({', '.join(TYPES)}), or the whole id <type>-<slug>")
    q.add_argument("slug", nargs="?", help="the slug, when the first argument is only the type")
    q.add_argument("--in", dest="in_", metavar="DIR", help="the directory owning the issue: DIR/docs/issues/ (default: here)")
    q.add_argument("--group", metavar="FOLDER",
                   help="the folder below docs/issues/ to file it in, '.' for none (default: the one named after its type, if any)")
    q.add_argument("--force", action="store_true", help="file it even when DIR is itself a docs/ folder")
    q.add_argument("-t", "--title")
    q.add_argument("--body", help="the description under the title")
    q.add_argument("--priority", choices=PRIORITIES)
    q.add_argument("--tag", action="append", help="repeatable")
    q.add_argument("--parent", help="the epic it belongs to")
    q.add_argument("--ref", action="append", metavar="KIND:VALUE",
                   help="repeatable: file:<path>[:<line>[-<line>]], test:<glob>, symbol:<name>, issue:<id>")

    q = sub.add_parser("list", help="list issues (default: open ones)")
    q.add_argument("--type", action="append", choices=TYPES, help="repeatable")
    q.add_argument("--tag", action="append", help="repeatable; all must be present")
    q.add_argument("--priority", choices=PRIORITIES)
    q.add_argument("--in", dest="in_", metavar="DIR", help="only issues owned by DIR or below it")
    q.add_argument("--repo", help="only this repository, by name")
    q.add_argument("--claimed", action="store_true")
    q.add_argument("--unclaimed", action="store_true")
    q.add_argument("--mine", action="store_true", help="claimed by a name containing your git user.name, and in an agent's session by no other session")
    q.add_argument("--stale", type=float, metavar="DAYS", help="claimed longer ago than DAYS")
    q.add_argument("--closed", action="store_true", help="only closed ones")
    q.add_argument("--all", action="store_true", help="open and closed")
    q.add_argument("-g", "--grep", metavar="REGEX", help="in the id, frontmatter and text")

    q = sub.add_parser("show", help="print an issue (an epic also lists its children)")
    q.add_argument("id", help="an id, repo:id, a unique part of an id, or the file")

    q = sub.add_parser("known", help="the issues a file, file:line, test, symbol or text belongs to (exit 1 if none)")
    q.add_argument("query")
    q.add_argument("--open", action="store_true", help="leave closed issues out")

    for verb, text in (("claim", "claim an issue: pushes one commit to the integration branch, nothing else"),
                       ("release", "release a claim, pushed the same way")):
        q = sub.add_parser(verb, help=text)
        q.add_argument("id")
        q.add_argument("--force", action="store_true", help="take over or release a claim another identity or session holds")
        if verb == "claim":
            q.add_argument("--renew", action="store_true", help="refresh one's own claim's claimed-at, so --stale no longer lists it")

    sub.add_parser("whoami", help="the name a claim is made under: the git identity, and an agent session's own name")

    q = sub.add_parser("close", help=f"move an issue to docs/issues/{CLOSED_DIR}/<yyyy>/<mm>/ (commits nothing)")
    q.add_argument("id", nargs="+")
    q.add_argument("--resolution", choices=RESOLUTIONS, default="fixed")
    q.add_argument("--date", help="yyyy-mm-dd (default: today)")

    q = sub.add_parser("reopen", help="move a closed issue back, into its type's group folder if there is one (commits nothing)")
    q.add_argument("id")

    q = sub.add_parser("move", help="move an open issue to another group folder, relinking what points at it (commits nothing)")
    q.add_argument("id")
    q.add_argument("group", help="the folder below docs/issues/, '.' for docs/issues/ itself")

    sub.add_parser("check", help="validate every issue, and every marker in the code")

    q = sub.add_parser("serve", help="a local web UI to browse and triage; edits files, commits only on request")
    q.add_argument("--port", type=int, default=7381, help="default: 7381, or a free one when it is taken")
    q.add_argument("--no-open", action="store_true", help="do not open a browser")


def cmd_serve(ws: Workspace, args: argparse.Namespace) -> int:
    path = Path(__file__).with_name("issues_serve.py")
    if not path.is_file():
        raise IssueError("serve needs tools/issues/ checked out, issues_serve.py and web/ next to issues.py; it does not run from a URL")
    import importlib.util

    spec = importlib.util.spec_from_file_location("issues_serve", path)
    module = importlib.util.module_from_spec(spec)
    sys.modules["issues_serve"] = module
    spec.loader.exec_module(module)
    return module.serve(sys.modules[__name__], ws, args)


COMMANDS = {"new": cmd_new, "list": cmd_list, "show": cmd_show, "known": cmd_known, "claim": cmd_claim,
            "release": cmd_release, "whoami": cmd_whoami, "close": cmd_close, "reopen": cmd_reopen, "move": cmd_move, "check": cmd_check,
            "serve": cmd_serve}


def _parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(prog="issues", description="In-repo issue tracking; docs/guides/issue-tracking.md is the format.")
    add_arguments(p)
    return p


def run(args: argparse.Namespace, cwd: Path | None = None) -> int:
    if args.issues_cmd is None:
        args = _parser().parse_args(["--with-submodules"] * args.with_submodules + ["--top-only"] * args.top_only + ["list"])
    try:
        ws = Workspace(cwd or Path.cwd(), with_submodules=args.with_submodules, top_only=args.top_only)
        return COMMANDS[args.issues_cmd](ws, args)
    except IssueError as e:
        print(f"issues: {e}", file=sys.stderr)
        return 2


def main(argv: list[str] | None = None) -> int:
    for stream in (sys.stdout, sys.stderr):
        try:
            stream.reconfigure(encoding="utf-8", errors="replace")
        except (AttributeError, ValueError, OSError):
            pass
    return run(_parser().parse_args(argv))


if __name__ == "__main__":
    sys.exit(main())
