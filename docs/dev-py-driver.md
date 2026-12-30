# The dev.py driver — design & philosophy

This is not a how-to.
For *using* the driver — building, testing, diagnosing — see [guides/building-and-testing.md](guides/building-and-testing.md).
This document explains why [dev.py](../dev.py) and [tools/dev/](../tools/dev/) are shaped the way they are, and how to extend the driver or adapt it in a downstream project.
It is closer to a design rationale than a tutorial: read it before you add a command, move a module, or copy the driver into another repo.

## What the driver is for

A C++ project with several presets, compilers and platforms accumulates a pile of "run CMake, then Ninja, then the test binaries, then parse the output" glue.
That glue tends to rot into a single shell script nobody wants to touch.
`dev.py` is the alternative: one entry point that auto-configures, builds, tests, and *captures everything it runs*, so failures are diagnosable after the fact.

Two design commitments follow from that, and everything else in this document is downstream of them.

- **Capture by default.** Child output goes to disk and the terminal gets a terse summary, so every step leaves a machine-readable record — JSON sidecars and JUnit XML — rather than scrollback.
  That record is the contract `build_diag` / `test_diag` read against, which is why the loop is always *run `dev.py`, then diagnose from the sidecars*, never *re-run with more flags and squint*.
  The flags that override it, and the exact artifact names, are the [guide](guides/building-and-testing.md)'s.
  The job profile is that commitment turned sideways.
  The sidecars each describe one step, while `--profile` records the run *across* steps — the only place a wall-clock question can be answered.
  The live progress region ([lib/core/ui.py](../tools/dev/lib/core/ui.py)) is the same commitment seen from the other end.
  It is a second, *ephemeral* view of the record a step is already writing, never a second source of truth — which is exactly why a step that passes erases its rows and leaves only its summary line.
  The permanent transcript stays the terse trace either way, and it exists only where it can be repainted: piped, redirected or in CI it never runs, so an agent's run and a CI log are unchanged.

  Two alternatives are closed, and are written here so nobody re-proposes them.

  **A progress library — `rich`, `tqdm` — is rejected**, and not on its merits: they solve the column-width, wide-character, cursor-restore and Windows-VT problems properly.
  `dev.py` declares no Python dependencies, so adopting one is a policy change rather than an import, and the region is not the thing worth spending that on.
  That is the same reasoning [lib/core/console.py](../tools/dev/lib/core/console.py) hand-rolls SGR under.

  **A single repainted status line, with `\r` and no tail, is the fallback if the region ever proves flaky** — not a rejected design.
  `\r` needs no up-count, so the invariant `ui.py` is built around and both of its failure modes stop existing.
  What it gives up is the tail of what a step is saying right now, which is the half that earns the feature, so it is a retreat rather than a simplification.
- **Collection-oriented.** Presets and targets are selected with comma-lists, repeated flags and wildcards, and configure, build and test operate on *lists* rather than one at a time.
  A toolset matrix is one invocation.
  Operating on lists is also what lets the driver decide *where* concurrency belongs.
  A multi-preset build configures every stale preset at once and then builds them one at a time, because a build already saturates the machine and a configure does not.
  [notes/build-times.md](notes/build-times.md) has the measurement, and is the place to look before adding concurrency anywhere else here.

One invariant is worth stating here rather than in the guide, because it is a design constraint rather than a flag: **UTF-8 end to end, and never hanging over it.**
dev.py forces its own stdout and stderr to UTF-8 at startup, because everything on both ends of it already is.
The tools set their console to CP_UTF8, child pipes are decoded as UTF-8, and the run logs are written as UTF-8.
Python's streams are the one link that is not: redirected on Windows they fall back to the locale encoding, and one unusual character in an echoed source line used to raise mid-mirror.
That mattered far more than the garbled character.
The pump thread died, nothing drained the child's pipe, and the child blocked on it forever.
So the pump also swallows and *reports* every per-line failure rather than dying of one — a hang is much harder to diagnose than a warning.

## The three layers

```
dev.py                 project policy + CLI wiring + dispatch     (edit to retarget)
  │  builds a Context(Policy(...)) and calls cmd.run(args, ctx)
  ▼
tools/dev/cmd/         one module per command (argparse + run)    (project commands)
  │  uses the facade for mechanism, the Context for policy/glue
  ▼
tools/dev/lib/         reusable, project-agnostic machinery       (rarely changes)
        (re-exported through the tools/dev facade)
```

**`tools/dev/lib/` — the machinery.**
Plain functions over plain data: no argument parsing, no command dispatch, no project-specific policy.
Everything is collection-oriented, returns values (`StepResult`, `Target`, records) rather than printing, and stays unopinionated about *which* presets a project uses.
It is grouped by responsibility, with a strict one-way dependency direction — a group only imports from groups below it:

| group        | what lives there                                                  | depends on            |
|--------------|-------------------------------------------------------------------|-----------------------|
| `core`       | models, console, ui, logs, process, archive, report, profile      | —                     |
| `project`    | presets, targets, compdb, flags (CMake File API)                  | core                  |
| `toolchain`  | toolset, llvm_tools, clangd, disasm, doctor                       | core, project         |
| `pipeline`   | cmake, configure, build, test, sites, fingerprint, eligibility, prereqs | core, project, toolchain |
| `quality`    | format, crossrefs, checks                                         | core                  |
| `perf`       | coverage, pgo, perf                                               | core, project, toolchain, pipeline |

This is the same layering rule the C++ libraries follow: no upward or cyclic dependencies.
If two groups both want something, it belongs in a lower group.
The lone exception is a deliberate **function-local** import: `core/process.py` reaches into `toolchain` for MSVC env setup.
It fires only for a bare-version `--toolset`, since a path-valued one takes the compiler-override path instead.
Keeping it off the module-load path preserves the import-time layering.

**`tools/dev/cmd/` — the commands.** One module per command (`build.py`, `test.py`,
`coverage.py`, …), each exposing exactly three things:

```python
NAME = "build"
def add_parser(sub): ...      # register this command's subparser (and any nested subcommands)
def run(args, ctx): ...       # do the work, using the facade + ctx
```

A command owns its full CLI surface, so its flags live next to its logic and copying or adapting a command means touching one file.
  Commands with subcommands — `coverage`, `pgo`, `info`, `diagnose`, `lint`, `assembly`, `profiling`, `deps` — build their nested subparsers inside their own `add_parser`,
  and branch inside their own `run`.
Shared argparse fragments — `--preset`, the build-dir overrides, `--emsdk-path`, the profiling flags — live in [cmd/args.py](../tools/dev/cmd/args.py) so they are defined once.
The profiling fragment is the one that also has a global twin in `dev.py`, and its `SUPPRESS` defaults are what keep the two from overwriting each other.

**`dev.py` — policy and wiring.** What is left is small and readable.
The module docstring names the two things only this file answers and points at the rest; `dev.py --help` is the user-facing CLI surface.
The **preset tables** are project policy, naming which presets each command reaches for per platform.
The **`COMMANDS` registry** is the map of the CLI: one import and one list entry per command.
Then a `main()` builds the top-level parser, loops over `COMMANDS` to register subparsers, parses, configures color and the optional log archive, then constructs one `Context` and dispatches.
To see the whole CLI shape and the project's policy, you read one short file.

## The facade

[tools/dev/__init__.py](../tools/dev/__init__.py) re-exports the whole `lib/` surface as
a flat namespace: `dev.build`, `dev.report`, `dev.console`, `dev.Preset`,
`dev.discover_targets`, … Callers (commands, and downstream code) import `from tools import
dev` and reach everything through `dev.X`, without caring which group a helper lives in.

This decouples *organization* from *interface*: `lib/` can be regrouped, with a module moving from one group to another, and only the facade's import block changes — no call site moves.
The facade deliberately does **not** import `cmd`, which would be a cycle, since `cmd` imports the facade.

## Policy vs mechanism

The line the whole design defends: **`lib/` knows mechanism, `dev.py` owns policy.**

`lib/` knows *how* to resolve presets, run a build, parse JUnit.
It does not know which preset is this project's platform default, or that the pre-commit test gate also runs a sanitizer preset.
That knowledge is policy, and it lives in `dev.py`'s preset tables.
`dev.py` bundles those tables into a `Policy` and wraps it in a [Context](../tools/dev/cmd/context.py).
The `Context` also carries the repo root and the cross-command glue: preset and target resolution, the `*-test` and `*-example` conventions, the error-exit helper.
Every command receives the `Context`, so commands never import `dev.py` and `dev.py` never imports a command's internals.
The dependency only flows one way.

**The project's shape is policy too.**
`Policy.layout` is a [Layout](../tools/dev/lib/core/layout.py): the directories clang-format owns, what shaped-linter and the crossref check walk, where libraries live for coverage.
Every lib/ function that walks the tree takes it as a required argument, so a project reusing the driver cannot silently inherit ours.

`Layout.extra_roots` names directories some checks own beyond those roots — typically a submodule whose docs the project writes — and defaults to none.
Each is an `ExtraRoot`: a path, whether it is a submodule, which of `crossrefs`, `prose` and `code` apply, and gitignore-style `include` / `exclude` globs relative to it.

```python
extra_roots=(dev.ExtraRoot("extern/api", submodule=True, checks=("crossrefs", "prose"), exclude=("src/**", "test/**")),)
```

- **A submodule is read through its own git**, since the superproject sees only its gitlink.
  A full run lists its tracked and unignored files.
  A scoped lint run takes the submodule's working tree for `--dirty-only`, and the range between the recorded gitlinks for `--commit`.
  For `--since` it takes the submodule's unpushed work, measured from its upstream, else from the branch `.gitmodules` records.
- **Crossrefs resolve against the extra root.** Its top-level directories are its root segments, so its readme's `docs/x.md` reaches its own docs.
- **`prose` is the sentences, `code` is the style.**
  `prose` takes markdown and the comments and docstrings of C, C++, Python, Rust and Lean, all under shaped-linter's `--prose-only`,
  so code that follows someone else's style — a generated binding — is held to the prose rules alone.
  `code` takes C++ and Python with every rule, the prose rules over their comments included, and wins where a root asks for both.
  An extra root bypasses the `extern/` exclusion, while junk directories below it are still pruned.
- **`.shaped-lint.yml` resolves as anywhere else**: every config from the file up to the filesystem root, so the project's root config governs a submodule unless the submodule carries its own.

`Policy.default_branch` is the branch `check` scopes itself against.

`Policy.companions` is the opt-in repositories `dev.py companions` clones into gitignored paths, and defaults to none.
Each is a `Companion`: a name, a clone url, a path, and the branch it follows; `init` refuses a path the project does not ignore.

`Policy.prerequisites` is the project's own dependencies to install before configuring, and defaults to none.
Each is a `Prerequisite`: an `ensure` run beside shaped-core's fetches in [prereqs.py](../tools/dev/lib/pipeline/prereqs.py), and a `fingerprint` the configure fingerprint mixes in.
`Context` registers them with the pipeline once per invocation, since the configure pipeline and its fingerprint take a root and no Policy.

The driver's *own* files are the other kind of path, and they are not policy: the pinned clang-format and its fetcher, the emsdk pin, the vendored TLS stack doctor reports on.
They belong to shaped-core whichever project runs the driver, so lib/ finds them relative to itself (`DRIVER_ROOT`), never relative to the project root.

## Extending the driver

**Add a command.** Create `tools/dev/cmd/<name>.py` with `NAME`, `add_parser(sub)` and `run(args, ctx)`, then import it and add it to the `COMMANDS` list in [dev.py](../dev.py).
Use the facade (`dev.X`) for mechanism and the `ctx` for policy and glue.
[cmd/run.py](../tools/dev/cmd/run.py) is the smallest complete example: resolve a preset, build a target, run its artifact.

A command that forwards trailing arguments to a child process must also be listed in `dev.py`'s `parse_known_args` allowance; `test`, `run` and `example` are the three.
Everywhere else an unrecognized argument stays a hard error, so a typo fails loudly instead of being silently passed along.

**A command whose logic needs a third-party package keeps that package out of `dev.py`.**
`dev.py` declares `dependencies = []` and is worth keeping that way, since it is the entry point every other path goes through.
So the logic lives in a standalone script with its own PEP 723 block, and the `cmd/` module is thin wiring that shells out to it through `dev.run_step`.
[cmd/lint.py](../tools/dev/cmd/lint.py) over [tools/lint/clang-tidy.py](../tools/lint/clang-tidy.py) is the original.
[cmd/deps.py](../tools/dev/cmd/deps.py) over [tools/deps/deps.py](../tools/deps/deps.py) follows it.
Both scripts stay runnable on their own, which is what keeps the seam honest rather than a private calling convention.

**Add a pre-commit check.** Checks are a registry in [cmd/check.py](../tools/dev/cmd/check.py): a list of `dev.Check(name, description, supports_fix, run, requires_green=…)`.
Add one, and the generic runner in `lib/quality/checks.py` sequences the static checks first and the slow `requires_green` tail — the test suite, and any slow gate a project adds — only if they pass.
The tail's `builds` are built as it begins.
A check's `run` prints its own summary and returns a bool.

**Add machinery.** A new reusable helper goes in the matching `lib/<group>/`, respecting the dependency direction, and is then exported from the facade.
If it would force a group to import from a group above it, it belongs lower.

## Adapting it downstream

The split exists so another project can reuse the hard part.
A project that has shaped-core as a submodule imports the driver from it rather than copying it, and writes only what is its own:
a `dev.py` with its preset tables, its `Layout`, its command list and its `check` registry.
Every command is reused unchanged: the registry is `Policy.checks`, a function over the standard gates, so even `check` is shaped-core's.
[guides/consuming-shaped-core.md](guides/consuming-shaped-core.md) is the mechanism, the CMake side included.
[guides/starting-a-project.md](guides/starting-a-project.md) is the walkthrough for a fresh repository, over `tools/project-template/`.

The driver is importable only as the package `tools.dev`, so the consuming `dev.py` puts shaped-core's root on `sys.path` and takes its own root off it.
Otherwise the project's own `tools/` becomes a second portion of the `tools` namespace package.

## Design principles, in one place

- **Fail fast: frontload whatever can fail cheaply** — a command orders its steps so the quick ones that can stop it run before the slow ones.
  A static gate, a dirty-tree question or a refused precondition goes ahead of a build and of the test tail, so its verdict costs seconds rather than a full run.
  `ship` is the worked case: it asks whether the gate rewrote a file before it runs the tests, not after.

- **Capture by default, diagnose from sidecars** — terse terminal, full record on disk.
  The live region repaints over that terse trace on a terminal and is absent everywhere else, so it changes what a human watches and never what a tool reads.
- **Plain functions over plain data** — `lib/` returns values; printing and exit codes live
  in the command layer.
- **No hidden global state** — policy is passed in via `Context`, not read from module
  globals; color config is the one explicit process-wide setup.
- **One-way dependencies** — inside `lib/`, and between the three layers.
- **Composition over managers** — small modules with one responsibility, wired together,
  rather than a few large classes that know everything.
