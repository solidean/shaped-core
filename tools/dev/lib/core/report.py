"""Opinionated CLI presentation for a dev.py-style driver.

Project presentation policy rather than generic tooling: it knows the exact wording, the diag-tool hints, and the coloring dev.py wants.
The rest of tools/dev returns plain data — StepResult, run records, totals — and the functions here turn that into the lines a developer reads.
They print and return a bool (or nothing); the caller owns sys.exit.
"""

from __future__ import annotations

import sys
from pathlib import Path

from . import console, fail_fast, ui
from .models import Preset, StepResult
from .profile import ProfileSummary, TypeStat


def rel(p: Path, root: Path) -> str:
    """Path relative to the repo root (posix style) for compact hints."""
    try:
        return p.relative_to(root).as_posix()
    except ValueError:
        return str(p)


def fmt_dur(seconds: float) -> str:
    return f"{seconds * 1000:.0f} ms" if seconds < 1 else f"{seconds:.1f} s"


# ---------------------------------------------------------------------------
# Diagnosis hints
# ---------------------------------------------------------------------------

def build_diag_hint(presets: list[Preset], root: Path) -> str:
    if len(presets) == 1:
        return f'diagnose with: build_diag base_path="{rel(presets[0].build_dir, root)}"'
    return "diagnose with: build_diag"


def test_diag_hint(presets: list[Preset], root: Path) -> str:
    if len(presets) == 1:
        sel = f"{rel(presets[0].build_dir, root)}/**/*.results.xml"
    else:
        sel = "build/**/*.results.xml"
    return f'diagnose with: test_diag path="{sel}" errors_only=true'


# ---------------------------------------------------------------------------
# Build
# ---------------------------------------------------------------------------

def print_build_failure(results: list[StepResult], presets: list[Preset], root: Path) -> None:
    """Report a failed build phase with the right diagnosis hint.

    A configure failure leaves no per-translation-unit sidecars, so the build_diag hint would point at an empty scan.
    It gets the captured configure log instead, and only a genuine compile or link failure gets the build_diag hint.
    """
    cfg_fail = next((r for r in results if not r.ok and r.step_type == "configure"), None)
    if cfg_fail is not None:
        ui.write_line(console.red(f"\nconfigure failed - see {rel(cfg_fail.stderr_log, root)}"))
    else:
        _print_unwritable_outputs(results, presets, root)
        ui.write_line(console.red(f"\nbuild failed - {build_diag_hint(presets, root)}"))


def _print_unwritable_outputs(results: list[StepResult], presets: list[Preset], root: Path) -> None:
    """Who holds an output the linker could not replace, asked now, since whoever held it often lets go a moment later.

    No compile diagnostic exists for this failure, so build_diag shows nothing, and the holder is the whole answer.
    """
    from . import file_holders

    for r in results:
        if r.ok:
            continue
        text = ""
        for log in (r.stdout_log, r.stderr_log):
            try:
                text += log.read_text(encoding="utf-8", errors="replace") if log is not None else ""
            except OSError:
                pass
        build_dir = next((p.build_dir for p in presets if r.stdout_log is not None and _under(r.stdout_log, p.build_dir)),
                         presets[0].build_dir if presets else root)
        for output in file_holders.unwritable_outputs(text, build_dir):
            holders = file_holders.holders_of(output)
            if holders is None:
                ui.write_line(console.yellow(f"\n{rel(output, root)} could not be written, and this platform cannot say who holds it"))
            elif not holders:
                ui.write_line(console.yellow(
                    f"\n{rel(output, root)} could not be written, and nothing holds it now: whatever held it let go since"))
            else:
                ui.write_line(console.yellow(f"\n{rel(output, root)} could not be written: it is held open by"))
                for h in holders:
                    for line in file_holders.describe(h).splitlines():
                        ui.write_line(console.yellow(f"  {line}"))


def summarize_build(
    build_steps: list[StepResult], built_files: int, presets: list[Preset], *, targets: int | None
) -> None:
    """Print the success summary for a build phase (callers handle failures).

    `targets` is how many were asked for, since one step builds them all; None means the whole project.
    """
    total_s = sum(r.duration_s for r in build_steps)
    what = f"{targets} target(s)" if targets is not None else "all targets"
    ui.write_line(
        console.green(
            f"\nBuilt {built_files} file(s) for {what}, "
            f"{len(presets)} preset(s) in {fmt_dur(total_s)}."
        ))


# ---------------------------------------------------------------------------
# Profile
# ---------------------------------------------------------------------------

def _profile_row(s: TypeStat, *, with_par: bool) -> str:
    row = f"  {s.type:<16}{s.count:>7}{fmt_dur(s.total_s):>11}{fmt_dur(s.span_s):>11}"
    return f"{row}{s.parallelism:>6.1f}x" if with_par else row


def print_profile_summary(summary: ProfileSummary, path: str) -> None:
    """Print where the run's time went: the leaf work first, then the containers around it.

    The split is what makes the numbers addable.
    Leaf rows are disjoint, so `all leaves` is a real total; a container's time is its children's, and mixing the two makes `invocation` look like the expensive part when it is only the outermost one.

    Two time columns, because they answer different questions.
    `sum` adds every job up, so 32 compilers running for a second each read as 32 seconds of work.
    `span` counts overlap once, so the same 32 read as one — the wall clock that type is actually responsible for, and the column to read when deciding what to make faster.
    `par` is their ratio: 1.0 is serial, and higher is how many ran at once on average.
    """
    if not summary.count:
        return

    ui.write_line(console.dim(f"\nProfile written to {path} ({summary.count} job(s))"))

    total = summary.leaves[-1] if summary.leaves else None
    ui.write_line(console.dim(f"  {'leaf jobs':<16}{'count':>7}{'sum':>11}{'span':>11}{'par':>7}"))
    for s in summary.leaves:
        line = _profile_row(s, with_par=True)
        ui.write_line(line if s is total else console.dim(line))

    if summary.containers:
        ui.write_line(console.dim(f"\n  {'containers':<16}{'count':>7}{'sum':>11}{'span':>11}"
                          "   (time already counted above)"))
        for s in summary.containers:
            ui.write_line(console.dim(_profile_row(s, with_par=False)))


# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------

def _fmt_bytes(n: int | None) -> str:
    if n is None:
        return "-"
    return f"{n / (1 << 30):.2f} GiB" if n >= (1 << 30) else f"{n / (1 << 20):.0f} MiB"


def _print_test_table(records: list[dict]) -> None:
    """One row per binary run, longest first: its wall time, and what it cost the machine while it ran.

    The load is what nexus measured around its own tests, so a binary spending its time serialized reads as a low
    percentage — which is the question this table is for.
    Wall time is the step's, so it includes process startup the load does not cover.

    `serial` is the share of that wall time no --jobs could shorten: tests running alone, plus the largest exclusion group, which `group` names.
    A binary with a low load and a low serial share is waiting on something undeclared rather than on its own exclusions.
    """
    # One the failing command ended has no figures to show; the verdict counts it.
    records = [r for r in records if r["returncode"] != fail_fast.ABORTED_RC]
    if not records:
        return

    presets = {r.get("preset") for r in records}
    named = (lambda r: f"{r['name']} [{r.get('preset')}]") if len(presets) > 1 else (lambda r: r["name"])
    # A pass the build server served from its cache shows the stored run's figures, and no wall time of its own.
    label = lambda r: named(r) + (" (cached)" if (r.get("build_server") or {}).get("cached") else "")  # noqa: E731
    rows = sorted(records, key=lambda r: -r["duration_s"])
    width = max(len("binary"), *(len(label(r)) for r in rows))

    def cells(r: dict) -> tuple[str, str, str, str, str, str, str]:
        junit = r["junit"] or {}
        load = junit.get("cpu_load")
        cores = junit.get("cores_used")
        serial = junit.get("serial_s")
        group = junit.get("serial_group")
        return (fmt_dur(r["duration_s"]), str(junit.get("tests", "-")),
                f"{load * 100:.0f}%" if load is not None else "-",
                f"{cores:.1f}" if cores is not None else "-",
                _fmt_bytes(junit.get("peak_resident_bytes")),
                f"{serial / r['duration_s'] * 100:.0f}%" if serial is not None and r["duration_s"] > 0 else "-",
                f"{group} {fmt_dur(junit['serial_group_s'])}" if group else "")

    ui.write_line(console.dim(f"\n  {'binary':<{width}}  {'wall':>9}  {'tests':>6}  {'cpu':>5}  {'cores':>6}  {'peak ram':>9}"
                              f"  {'serial':>6}  group"))
    for r in rows:
        wall, tests, load, cores, ram, serial, group = cells(r)
        line = f"  {label(r):<{width}}  {wall:>9}  {tests:>6}  {load:>5}  {cores:>6}  {ram:>9}  {serial:>6}  {group}"
        ui.write_line(line if r["returncode"] == 0 else console.red(line))

    # The whole run's load is weighted by each binary's wall time, since binaries run one after another.
    measured = [r for r in records if r["junit"] and r["junit"].get("cpu_load") is not None]
    wall = sum(r["duration_s"] for r in measured)
    if wall > 0:
        load = sum(r["junit"]["cpu_load"] * r["duration_s"] for r in measured) / wall
        cores = sum(r["junit"]["cores_used"] * r["duration_s"] for r in measured) / wall
        peaks = [r["junit"]["peak_resident_bytes"] for r in records
                 if r["junit"] and r["junit"].get("peak_resident_bytes") is not None]
        # Binaries run one after another, so the run's serial share is every binary's serial time over the whole wall.
        serial_records = [r for r in records if r["junit"] and r["junit"].get("serial_s") is not None]
        serial_wall = sum(r["duration_s"] for r in serial_records)
        serial = (f"{sum(r['junit']['serial_s'] for r in serial_records) / serial_wall * 100:.0f}%"
                  if serial_wall > 0 else "-")
        ui.write_line(console.dim(
            f"  {'total':<{width}}  {fmt_dur(wall_s(records)):>9}  "
            f"{sum(r['junit']['tests'] for r in records if r['junit']):>6}  {load * 100:>4.0f}%  {cores:>6.1f}  "
            f"{_fmt_bytes(max(peaks) if peaks else None):>9}  {serial:>6}"))


def wall_s(records: list[dict]) -> float:
    """The wall time `records` took: a plain run's binaries one after another, a build server request's side by side.

    A served binary's own time is the time it ran, or for a cached pass the stored run's, so their sum is no wall time at all.
    """
    plain = sum(r["duration_s"] for r in records if "request" not in (r.get("build_server") or {}))
    requests = {r["build_server"]["request"]: r["build_server"]["request_s"] for r in records if "request" in (r.get("build_server") or {})}
    return plain + sum(requests.values())


def _took(records: list[dict]) -> str:
    """`in <wall>`, and the binaries' own summed time where they ran side by side and it differs."""
    wall, binaries = wall_s(records), sum(r["duration_s"] for r in records)
    side_by_side = f" ({fmt_dur(binaries)} of binary time, side by side)" if binaries > wall + 1.0 else ""
    return f"in {fmt_dur(wall)}{side_by_side}"


def summarize_tests(records: list[dict], presets: list[Preset], root: Path, *, table: bool = True) -> bool:
    """Print the pass/fail summary for a set of test runs; return True if all passed.

    `table` adds the per-binary wall time and resource table ahead of the verdict.
    """
    if table:
        _print_test_table(records)
    # Red, but none of their tests is known to be: the command ended before them.
    unfinished = sum(1 for r in records if r["returncode"] == fail_fast.ABORTED_RC)
    failed = sum(1 for r in records if r["returncode"] != 0) - unfinished
    tests = sum(r["junit"]["tests"] for r in records if r["junit"])
    checks = sum(r["junit"]["assertions"] for r in records if r["junit"])
    skipped = sum(r["junit"].get("skipped", 0) for r in records if r["junit"])
    stats = f"{tests} tests, {checks} checks"
    if failed or unfinished:
        cut = f", {unfinished} did not finish" if unfinished else ""
        ui.write_line(
            console.red(f"\n{failed} of {len(records)} test run(s) failed{cut} ({stats}) {_took(records)}"))
        ui.write_line(console.red(f"tests failed - {test_diag_hint(presets, root)}"))
        _print_skips(records, skipped)
        return False
    ui.write_line(
        console.green(f"\nAll {len(records)} test run(s) passed: {stats} {_took(records)}."))
    _print_skips(records, skipped)
    return True


# How many test names a skip reason lists before it counts the rest.
_SKIP_NAMES_SHOWN = 3


def _print_skips(records: list[dict], skipped: int) -> None:
    """The skipped tests, grouped by reason across every binary, so a test that never ran cannot pass as one that did.

    A skip is a pass to every counter above, and "runs only under --thorough" alone can account for hundreds, which is
    why each reason is one line with a few names rather than a list.
    """
    if skipped == 0:
        return
    by_reason: dict[str, list[str]] = {}
    for r in records:
        for name, reason in (r["junit"] or {}).get("skip_reasons", []):
            by_reason.setdefault(reason or "skipped", []).append(f"{r['name']}: {name}")
    ui.write_line(console.yellow(f"{skipped} test(s) skipped:"))
    for reason, names in by_reason.items():
        shown = ", ".join(names[:_SKIP_NAMES_SHOWN])
        more = f", and {len(names) - _SKIP_NAMES_SHOWN} more" if len(names) > _SKIP_NAMES_SHOWN else ""
        ui.write_line(console.yellow(f"  {reason} ({len(names)}): {shown}{more}"))


def summarize_check_timing(
    presets: list[Preset],
    build_results: list[StepResult],
    test_records: list[dict],
    *,
    slow_test_s: float,
) -> None:
    """One line per preset: how long it spent building, and how long running tests.

    `check` is the longest thing anyone runs here, and until now it reported only a total — so "it takes forever" could
    not be turned into "which preset, and was it the build or the tests".
    This answers that: it is a measurement, not a gate, and it never changes the verdict.

    A preset whose tests exceed `slow_test_s` is called out, because a suite that slow is a bug report waiting to be
    written rather than a fact about the machine.
    """
    if not presets:
        return

    # Builds are attributed by where their logs landed; test records carry the preset name outright.
    def build_secs(preset: Preset) -> float:
        return sum(
            r.duration_s for r in build_results
            if r.stdout_log is not None and _under(r.stdout_log, preset.build_dir)
        )

    rows = []
    for preset in presets:
        tests = [r for r in test_records if r.get("preset") == preset.name]
        rows.append((preset.name, build_secs(preset), wall_s(tests), len(tests)))

    width = max(len(name) for name, _, _, _ in rows)
    ui.write_line(console.dim("\ntiming, per preset:"))
    for name, b, t, n in rows:
        line = f"  {name:<{width}}  build {fmt_dur(b):>8}   test {fmt_dur(t):>8}  ({n} binaries)"
        ui.write_line(console.yellow(line) if t > slow_test_s else console.dim(line))

    slow = [(name, t) for name, _, t, _ in rows if t > slow_test_s]
    if slow:
        worst = ", ".join(f"{name} at {fmt_dur(t)}" for name, t in slow)
        ui.write_line(
            console.yellow(
                f"  slow: {worst} — over the {fmt_dur(slow_test_s)} budget a test run is expected to stay inside"
            )
        )

    total = sum(b for _, b, _, _ in rows) + sum(t for _, _, t, _ in rows)
    ui.write_line(console.dim(f"  total {fmt_dur(total)} across {len(rows)} preset(s)"))


def _under(path: Path, directory: Path) -> bool:
    """Whether `path` sits inside `directory`, without raising on an unrelated drive."""
    try:
        return path.resolve().is_relative_to(directory.resolve())
    except (OSError, ValueError):
        return False


# ---------------------------------------------------------------------------
# Coverage
# ---------------------------------------------------------------------------

def summarize_coverage(results: list[dict], root: Path) -> bool:
    """Print the per-preset coverage tables; return True if every step succeeded."""
    ok = True
    for r in results:
        if not r["ok"]:
            ok = False
            failed = next((s for s in r["steps"] if not s.ok), None)
            where = f" - see {rel(failed.stderr_log, root)}" if failed else ""
            ui.write_line(console.red(f"\ncoverage [{r['preset']}] FAILED{where}"))
            continue

        t = r["totals"]
        def pct(metric: str) -> str:
            return f"{t.get(metric, {}).get('percent', 0.0):.1f}%"
        lines = t.get("lines", {})
        ui.write_line(
            console.green(
                f"\nCoverage [{r['preset']}]: lines {pct('lines')} "
                f"({lines.get('covered', 0)}/{lines.get('count', 0)}), "
                f"functions {pct('functions')}, regions {pct('regions')}"
            ))
        for lib, m in r["libraries"].items():
            lm = m.get("lines", {})
            ui.write_line(
                f"  {lib:<30} {lm.get('percent', 0.0):6.1f}%  "
                f"({lm.get('covered', 0)}/{lm.get('count', 0)} lines)")
        ui.write_line(console.dim(f"  JSON: {rel(r['llvm_cov_json'], root)}"))
        if r["html_dir"]:
            ui.write_line(console.dim(f"  HTML: {rel(Path(r['html_dir']) / 'index.html', root)}"))
    return ok


# ---------------------------------------------------------------------------
# PGO / perf metrics
# ---------------------------------------------------------------------------

def summarize_perf(metrics: list[dict]) -> None:
    """Print a baseline -> PGO delta table (per metric, oriented % change).

    ASCII-only: this output is redisplayed through Windows consoles (cp1252), where arrow and dot glyphs turn to mojibake.
    The signed % and the green/red coloring carry the direction instead.
    """
    if not metrics:
        ui.write_line(console.yellow("  no comparable metrics (did the PGO benchmarks record any?)"))
        return

    name_w = max((len(f"{m['test']} | {m['name']}") for m in metrics), default=10)
    for m in metrics:
        label = f"{m['test']} | {m['name']}"
        delta = m["delta_pct"]
        color = console.green if delta > 0 else (console.red if delta < 0 else console.dim)
        line = (
            f"  {label:<{name_w}}  {m['baseline']:>10.2f} -> {m['pgo']:>10.2f} {m['unit']:<8} "
            f"{delta:+.1f}%"
        )
        ui.write_line(color(line))


def summarize_pgo(result: dict, root: Path) -> bool:
    """Print the PGO outcome (and, when present, the measure delta table). True if ok."""
    if not result.get("ok"):
        stage = result.get("stage", "?")
        ui.write_line(console.red(f"\nPGO FAILED at stage: {stage}"))
        return False

    train = result.get("train")
    if train:
        ui.write_line(
            console.green(f"\nPGO profile built from {train['profraw_count']} profraw file(s): "
                          f"{rel(Path(train['profile']), root)}"))

    measure = result.get("measure")
    if measure is not None:
        ui.write_line(
            console.bold(f"\nPGO speedup [{measure['baseline_preset']} -> {measure['pgo_preset']}]:"))
        summarize_perf(measure["metrics"])
    return True


# ---------------------------------------------------------------------------
# Formatting
# ---------------------------------------------------------------------------

def summarize_format(result, root: Path) -> bool:
    """Print the summary for a `format.run_format` result; return True on success.

    Offenders (check mode) go to stdout (pipeable); the verdict to stderr.
    """
    if result.nothing:
        what = result.scope.phrase("C++ sources") if result.scope else "C++ sources"
        ui.write_line(console.dim(f"No {what} to format."))
        return True

    if result.check:
        if result.ok:
            ui.write_line(console.green(f"\n{result.files} file(s) already formatted."))
            return True
        with ui.suspend():
            for f in result.offenders:
                print(rel(f, root))
            sys.stdout.flush()
        hint = result.scope.rerun_flag() if result.scope else ""
        ui.write_line(
            console.red(
                f"\n{len(result.offenders)} of {result.files} file(s) need formatting "
                f"- run: uv run dev.py format{hint}"
            ))
        return False

    if not result.ok:
        where = rel(result.stderr_log, root) if result.stderr_log else "the format log"
        ui.write_line(console.red(f"\nformat failed - see {where}"))
        return False
    ui.write_line(
        console.green(f"\nFormatted {result.files} file(s) in {fmt_dur(result.duration_s)}."))
    return True


# ---------------------------------------------------------------------------
# Cross-references
# ---------------------------------------------------------------------------

def summarize_crossrefs(result, root: Path) -> bool:
    """Print the cross-reference check result; return True if all valid.

    Offenders go to stdout (data, pipeable); the verdict to stderr.
    """
    files = result.md_files + result.src_files
    if not result.ok:
        with ui.suspend():
            for offender in result.offenders:
                print(offender)
            sys.stdout.flush()
        ui.write_line(
            console.red(f"\n{len(result.offenders)} stale or broken cross-reference(s) across {files} file(s)"))
        return False
    total = result.md_links + result.src_refs
    ui.write_line(
        console.green(
            f"\nOK: {total} cross-references valid across {files} files "
            f"({result.md_links} md links, {result.src_refs} source refs)"
        ))
    return True
