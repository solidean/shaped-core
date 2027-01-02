# Building and Testing

[dev.py](../../dev.py) is the unified build & test driver for shaped-core.
It wraps CMake + Ninja, discovers targets and tests, captures output, and emits machine-readable results.
This is the full reference.
The `/building-and-testing` skill ([SKILL.md](../../.claude/skills/building-and-testing/SKILL.md)) is the short version you drive during a session.

Run everything from the repo root via `uv` — it resolves the Python deps inline (PEP 723), so there is no venv to set up:

```bash
uv run dev.py <command> [options]
```

## Commands

| Command        | What it does                                                                 |
|----------------|------------------------------------------------------------------------------|
| `configure`    | Configure the CMake project for the selected preset(s).                       |
| `build`        | Build (auto-configures first if inputs changed). `-t/--target` to scope.      |
| `test`         | Build, then run test binaries (`*-test`). Optional name/binary filter.        |
| `test-web`     | Build the Emscripten browser pages and serve them (see [WebAssembly](#webassembly-emscripten)). |
| `run`          | Build one **non-test** executable and run it, forwarding the rest of the command line. |
| `example`      | List the repo's examples, or build and run exactly one ([examples.md](examples.md)).  |
| `format`       | clang-format our C++ sources in place (see [Formatting](#formatting)).        |
| `lint`         | The linting front door: `clang-tidy`, `shaped`, `prose-apply`, `prose-stats`. |
| `check`        | Run pre-commit checks (lint, format, crossrefs, test) and report one green/red verdict. |
| `coverage`     | LLVM source-based test coverage ([coverage.md](coverage.md)).                 |
| `pgo`          | Profile-guided optimization ([pgo.md](pgo.md)).                               |
| `assembly`     | Disassemble a symbol, or trace what one invocation actually ran ([disassembly.md](disassembly.md)). |
| `profiling`    | Report the machine's hardware performance counters ([profiling.md](profiling.md)). |
| `clean`        | Remove a preset's build directory (`--all` for every preset, `--dry-run`).    |
| `install`      | Install a developer tool of this repo: `install sgl-vscode` builds `sgl` and links the SGL extension into every VS Code-family editor; `install emsdk` installs the Emscripten SDK at the version `tools/emsdk.version` pins, into `~/tools/emsdk` unless `--emsdk-path` says otherwise. No argument lists them and where each stands; `--uninstall` removes only its own links. |
| `diagnose clangd FILE` | Show clangd's diagnostics for a source file (see below).              |
| `info`         | Inspect resolved compile/link flags and per-file compile commands (see below). |
| `doctor`       | Read-only toolchain sanity check: cmake, ninja, compiler (and every other one installed, MSVC toolsets included), presets, clangd, the LLVM tools coverage and PGO need, the networking environment, the graphics environment (Vulkan, windowing, DXC), and any [known external issue](../bugs-external/_index.md) this machine carries, as a `WARN`. |
| `list-presets` / `list-targets` / `list-toolsets` | What is available: build presets, a preset's CMake targets, the installed compiler toolsets. |

`build` and `test` **auto-configure** when CMake inputs or the source listing change (fingerprinted); pass `--no-configure` to skip.
`test` also builds first; pass `--no-build` to skip.
It builds `all`, then by name every binary it selected that has an artifact already, so a binary outside `all` never runs stale.
One outside `all` that was never built stays unbuilt and is reported so; `build -t <target>` builds it.

### Common invocations

```bash
uv run dev.py test                  # build + run the full suite
uv run dev.py test "<pattern>"      # run just tests whose name matches (or a whole *-test binary)
uv run dev.py test vector-test.cc   # a pattern matching no name is retried against the tests' source files
uv run dev.py test -t clean-core-test
uv run dev.py build                 # build everything
uv run dev.py build -t nexus        # build one target
uv run dev.py run shaped-linter --fix libs/base/clean-core/src/clean-core/vector.hh
uv run dev.py run instruction-tracer -- --help   # `--` when a program flag collides with one of ours
uv run dev.py example               # list every example
uv run dev.py example clean-core/vector   # build, resolve and run exactly one
uv run dev.py coverage run          # LLVM test coverage (see guides/coverage.md)
uv run dev.py pgo run               # profile-guided optimization (see guides/pgo.md)
uv run dev.py doctor
```

The positional argument to `test` is smart: naming a test binary runs that whole binary, and anything else is a **test-name substring filter**.
Before running, dev.py asks each `*-test` binary which tests the filter actually selects (via nexus' `--list-tests-json`) and runs **only the binaries that contain a match**.
The others are skipped without ever emitting a "did not select any tests" error.
If the filter matches **nothing in any binary**, the run fails loudly with a diagnostic: the closest test names ("did you mean …"), or, when a name matched but was excluded, the fix.
That fix is to name a disabled test exactly, or to pass the bucket flag for a `manual` / `pgo_benchmark` / `benchmark` / `example` test.
A full sweep (no filter) is unchanged: every binary runs, and an empty one is a failure.

### Selecting by file

A pattern that matches no test *name* anywhere in a binary is retried as a **glob over the tests' source files**.
So you can select the file you are editing, instead of recalling what the tests in it are called.

```bash
uv run dev.py test function_ref-test.cc                        # a bare filename
uv run dev.py test "libs/base/clean-core/tests/memory/*"       # a globbed path — quote it
uv run dev.py test libs/base/clean-core/tests/memory           # a directory means its subtree
uv run dev.py test C:\Projects\shaped-core\libs\base\nexus\tests\test-check-render-test.cc
```

Separators are interchangeable (`\` and `/`, and git-bash's `/c/…` is the same drive as `C:\…`), and matching folds case.
A pattern that is not anchored also matches as a path suffix, which is what makes a bare filename work against the absolute path the compiler recorded.
`*` stays inside one path segment and `**` crosses them, as everywhere else in the repo.

A file match is a *filter*, not an override: it selects exactly the tests an equivalent list of names would, so the bucket and disabled gates still hold — only an **exact test name** opens those.
So `dev.py test hash-benchmark.cc` reports that the file's benchmarks are in the `pgo_benchmark` and `benchmark` buckets.
`dev.py test hash-benchmark.cc --pgo-benchmarks` runs the first of those, and `dev.py benchmark` is how the others are reached.

`--match-files` and `--match-names` (forwarded straight to the runner) pin the reading when the fallback guesses wrong — `--match-files vector` never tries names.

Under bash a pattern like `tests/memory/*` is expanded by the shell into many arguments; those arrive as several filters, which are OR'd, so the selection comes out the same.
Quoting it keeps the glob for nexus to interpret, which is what you want for `**`.

## Chasing a flake: `--repeat N`

```bash
uv run dev.py test shaped-graphics-dx12-test --repeat 100
```

Runs the same selection up to N times and **stops at the first failing iteration**, naming it.
Build and target discovery happen once, so an iteration costs only the binaries — far cheaper than a shell loop around `dev.py`.

Stopping on failure keeps the evidence of that failure on disk.
Run logs and JUnit XML are written per target and **overwritten every run**, so a loop that keeps going destroys the evidence of the failure it just found.
Halting leaves that iteration's `run-logs/` and `*.results.xml` exactly as the failing run left them, which is what `test_diag` and `--mirror-test-output` then read.

A rate is a different question from a cause, and this answers the cause.
When you do want the rate, loop it in the shell and count — but expect to lose the logs of all but the last failure.

## What a nexus binary does on its own

**It does not run its tests unless the line selects them.**
`dev.py test` passes `--tests`, so nothing changes through dev.py.
A binary run with nothing selected runs its `default_entry` app or command, or prints an overview of what it holds — its commands, apps, examples and benchmarks by name, its tests by count.
A substring filter given without `--tests` is an error that names `--tests` as the fix.

dev.py tells nexus binaries apart by the `nexus-binaries.json` manifest configure writes beside the build, not by a `-test` or `-example` suffix.
**A new test target needs `sc_nexus_binary(<target> KINDS tests)` after its `add_executable`.**
dev.py refuses a `*-test` or `*-example` executable the manifest does not name, rather than silently never running it.
`dev.py run` refuses a binary that holds only tests or examples, and runs one registered as a `tool` even when it carries tests too.

## Reproducing an order: `--seed N`

Every nexus run shuffles its tests and each invocation's children, and prints the seed it drew as its first line: `nexus: run seed N (reproduce with --seed N)`.
The same line appears beside the failure summary, and the JUnit report carries it as a `seed` property.

```bash
uv run dev.py test shaped-graphics-vulkan-test --seed 12002409740908782128
```

**A failure that reproduces with its seed and not without it is an order dependency**, which is what the shuffle exists to surface.
One that reproduces at `-jN` but not at `--jobs 1` with the same seed is a concurrency one.
A test's own seed derives from the run seed and its name, so re-running a single test by name with `--seed` reproduces what it saw in the full run.
[parallel-execution](../../libs/base/nexus/docs/parallel-execution.md#the-run-seed) has the rules.

## Presets

Presets live in [CMakePresets.json](../../CMakePresets.json), one per platform × compiler × build type (MSVC / Clang / GCC across Windows / Linux / macOS / Android NDK / Emscripten).
The default is chosen by platform:

| Platform | Default preset                       | Assertions (`CC_ASSERT`) |
|----------|--------------------------------------|--------------------------|
| Windows  | `relwithdebinfo-clang`               | on                       |
| Linux    | `relwithdebinfo-linux-clang`         | on                       |
| macOS    | `macos-arm-llvm-relwithdebinfo`      | on                       |

Override with `--preset`.
**It is a per-subcommand flag — it goes *after* the subcommand** (`uv run dev.py test --preset release-clang`).
`--emsdk-path` (for WASM) is likewise per-subcommand.
Only `--verbose`, `--mirror-output`, `--mirror-test-output`, `--collect-logs`, and `--colored` / `--plain` are global, before the subcommand.
The `--profile*` flags of [Profiling a run](#profiling-a-run) are the one exception to the split: they are declared both globally and per-subcommand, so they bind on either side.
Presets accept comma-lists, repeated flags, and shell-style wildcards, and dev.py operates on all that match:

```bash
uv run dev.py build --preset debug-clang,release-clang
uv run dev.py test  --preset "x64-linux-*"
```

**When you touch assertion-gated code, build a `release-*` preset too.**
The default preset only exercises the assertions-on branch the table above names.

### Pinning toolset versions

A preset names a compiler *family* (clang / gcc / msvc); the concrete version is otherwise whatever the environment defaults to.
`--toolset` pins a specific one, and is a per-subcommand flag on `configure`, `build`, `test`, `run`, `doctor`, `check` and `profiling counters`.
On `check` it pins every gate's presets, so a machine whose default compiler cannot build can still pass the gate.
So the same dev.py can drive clang 21 / 22 / 23, or two Visual Studio toolsets, on one machine; a clang below 21 is refused ([requirements](../requirements.md#compilers)):

```bash
uv run dev.py test --preset relwithdebinfo-linux-clang --toolset 21    # clang++-21 / clang-21 on PATH
uv run dev.py test --preset relwithdebinfo-linux-gcc   --toolset 14    # g++-14 / gcc-14
uv run dev.py test --preset relwithdebinfo-msvc        --toolset 14.52 # MSVC toolset 14.52 via vcvars
uv run dev.py test --preset relwithdebinfo-linux-clang --toolset /opt/llvm-22/bin/clang++  # explicit path
uv run dev.py check --fix --toolset "C:/Program Files/LLVM/bin/clang-cl.exe"            # the gate, on that compiler
```

How the value resolves depends on the family.
clang and gcc swap `CMAKE_C/CXX_COMPILER`: a bare version finds `clang++-N` / `g++-N` on `PATH`, and a value with a slash is an explicit compiler path.
msvc selects the Visual Studio instance whose `VC/Tools/MSVC` has that toolset — **including prerelease and preview installs** — and pins it with `-vcvars_ver`.
A toolset that cannot be found is a **hard error**.
Where no versioned `clang++-N` / `g++-N` exists — `clang-cl` on Windows, Homebrew's unversioned `clang++` on macOS — a bare `--toolset N` does something else.
It **asserts** that the preset's own compiler is major version N.
That is a hard error on mismatch, so a base-image compiler bump is loud rather than silent.

`uv run dev.py list-toolsets` prints what is installed per family.
Each Visual Studio instance comes with its MSVC toolsets and the exact `--toolset` value for each, plus the clang and gcc drivers on `PATH`.

A pinned toolset must not share a CMake cache with the default one, so the build directory is **auto-redirected** to `build/<preset>-<toolset>`.
Two flags override where it lands:

- **`--build-suffix <tag>`** → `build/<preset>-<tag>`.
  The go-to for a toolset matrix: one folder per toolset, side by side, nothing clobbered.
- **`--build-dir <path>`** → an arbitrary directory, relative to the repo root or absolute, for a fully custom layout.
  Single preset only.

```bash
# clang version matrix — the auto-redirect already gives each its own tree
# (build/<preset>-21, -22, -23); no --build-suffix needed:
for v in 21 22 23; do
  uv run dev.py test --preset relwithdebinfo-linux-clang --toolset $v
done
```

Reach for `--build-suffix` only when you want a name the auto-redirect would not pick — two builds of the *same* toolset that differ some other way.

`--example-backend` redirects the same way, to `build/<preset>-<backend>`, since it too is a cache variable two builds must not share.
It sets `SC_EXAMPLE_BACKEND`, which picks the graphics backend the `*-example` binaries link — see [platforms.md](../platforms.md#example-backend-sc_example_backend).
The two compose: a pinned toolset and a chosen backend give `build/<preset>-<toolset>-<backend>`.

### WebAssembly (Emscripten)

The `emscripten-*` presets cross-compile to WASM.
Two features are optional and independent of each other, so there are four cells, each in `debug` / `relwithdebinfo` / `release`:

| Preset | Threads | WebGPU | What it is for |
|--------|---------|--------|----------------|
| `emscripten-<type>` | no | no | the lightweight build, and the only cell CI gates |
| `emscripten-threads-<type>` | yes | no | high-performance compute that needs no graphics |
| `emscripten-webgpu-<type>` | no | yes | graphics on a host that serves no special headers |
| `emscripten-threads-webgpu-<type>` | yes | yes | the full browser-graphics tier |

The two middle rows are deployment tiers rather than points on a performance gradient.
Threads mean `SharedArrayBuffer`, which means the page must be cross-origin isolated and therefore served with COOP/COEP headers; WebGPU on its own requires neither.
So a no-threads WebGPU build drops onto any static host, and a threaded one does not.

They need the [emsdk](https://github.com/emscripten-core/emsdk); point dev.py at it with `--emsdk-path`, `SC_EMSDK_PATH`, or an activated `EMSDK`.
dev.py applies the emsdk environment itself, so no permanent activation is required:

```bash
uv run dev.py test --preset emscripten-relwithdebinfo --emsdk-path /path/to/emsdk
```

The test binaries are `.wasm` plus a `.js` loader; dev.py runs them under emsdk's Node by default and parses the same JUnit report as native runs.

**A cross preset builds a native `sgl` first.**
A shader package's SGL entries are read by the SGL compiler while the build runs, and a wasm build's own `sgl` is wasm, which the build machine cannot run.
So dev.py builds `sgl` in the platform's default preset, deploys a copy to `build/host-tools/`, and hands the copy's path to the cross build as `SC_SGL_TOOL`.
It rebuilds and redeploys it before every cross build, so a compiler change reaches the generated code.
A copy, because the build server rebuilds a watched cross build in the background, outside every graph the native build knows of.
Run in place, the native build's own `sgl` would be held open by those runs, and on Windows its next link would fail.
A cross build configured before the copy existed reconfigures onto it at its next dev.py run.
The same applies to the Android and iOS presets.
A build driven by CMake alone sets `SC_SGL_TOOL` itself; see [ShaderPackage.cmake](../../libs/graphics/shaped-shader-library/cmake/ShaderPackage.cmake).
`uv run dev.py doctor` validates the toolchain, and the full setup and feature knobs are [requirements.md](../requirements.md#emscripten--wasm)'s.

#### Which runtime executes the artifact

A preset says what to compile; `--runtime` says what runs the result.

```bash
uv run dev.py test --preset emscripten-relwithdebinfo                          # node, the default
uv run dev.py test --preset emscripten-webgpu-relwithdebinfo --runtime deno
```

node and deno carry different WebGPU implementations: node's binding is Dawn, which Chrome ships, and deno's is wgpu, which Firefox ships.
Running a graphics build under both is therefore how both browser engines get covered from the CLI, with no browser involved.

node is the default because it is what CI runs and what the emsdk bundles, so a bare `dev.py test` means the same thing on every machine.
deno is opt-in rather than picked up when present.
A default that followed whatever happened to be installed would let two machines silently exercise two different WebGPU implementations, which is the divergence the pair exists to catch.

On a wasm preset the default node is emsdk's own pinned build rather than whatever sits on `PATH`, which is what keeps a run reproducible across machines that happen to have different system nodes.
A native preset has no emsdk environment and falls back to `PATH` as before.

`--node-path` and `--deno-path` name a specific install, and selecting one of them selects that runtime.
Without one, deno is the one `uv run dev.py install deno` put in `~/tools/deno`, then whatever is on `PATH`.
`SC_JS_RUNTIME`, `SC_NODE_PATH` and `SC_DENO_PATH` are the environment-variable equivalents.

`--v8-flag` hands a flag to the runtime's V8, repeatable, for a wasm proposal still behind one:

```bash
uv run dev.py test --preset emscripten-relwithdebinfo --runtime deno --v8-flag=--experimental-wasm-wide_arithmetic
```

node takes it as its own option and refuses one its V8 does not know; deno gets it inside `--v8-flags`.
The `=` is needed, since a value starting with `--` would otherwise read as the next option.
`SC_V8_FLAGS` is the fallback, whitespace-separated.

The same flags are on `run`, `example` and `benchmark`.

**Browser test runner.** Under Emscripten each `*-test` target also has a MODULARIZE wasm module (`*-test-web.js` + `.wasm`), outside `all`.
CMake generates HTML pages at the build root: one per library (`<library>-web.html`), plus an aggregate **`tests-web.html`**.
The aggregate loads every library's module and shows them grouped, with a grand total.
Each page runs its tests **one per animation frame**, rendering a live table of per-test timing, assertion counts, and pass/fail.
Open them with:

```bash
uv run dev.py test-web                 # combined page: all libraries
uv run dev.py test-web clean-core      # just one library
```

`test-web` builds the module(s) and serves the page with emsdk's **emrun**, a dev-only static server and browser launcher; Ctrl-C stops it.
It defaults to the `emscripten-relwithdebinfo` preset and takes the same `--emsdk-path` as the other commands.
The pages are plain static files, so hosting them means serving the build root over HTTP from any static server rather than `file://` — emrun is not needed in deployment.

The normal `dev.py build` leaves the modules out, since each compiles and links its tests a second time; `nexus-web-runners` builds them all.
They are not run by `dev.py test`: only `*-test`, not `*-test-web`, is a node test.
The implementation is nexus'.
[web_runner.cc](../../libs/base/nexus/src/nexus/web/web_runner.cc) exposes the `nx_web_*` C ABI and [NexusWebRunner.cmake](../../libs/base/nexus/cmake/NexusWebRunner.cmake) is the build glue.
The page itself is the shared renderer [nexus-web-driver.js](../../libs/base/nexus/web/nexus-web-driver.js).
Its template is [nexus-web-page.html.in](../../libs/base/nexus/web/nexus-web-page.html.in).

## One dev.py at a time

Two runs of dev.py in one checkout never overlap: they would configure, fetch and build into the same folders, and corrupt them.
- **A second run waits**, and names the command and the process it waits for.
  There is no time limit; end the run it names if that one hangs.
- `run`, `example` and `test-web` let the next run go once their program or server starts, so an open window holds nobody up.
  A benchmark keeps it, since a build beside it would spoil the measurement.
- `issues`, `list-presets` and `list-toolsets` touch no build and never wait.
- A run that dev.py starts itself, as `ship` does, passes through; another checkout, a worktree or a submodule, has a lock of its own.
- The lock is the OS's, on `.tmp/dev.lock`, so a killed run releases it; the file staying behind means nothing.

[checkout_lock.py](../../tools/dev/lib/core/checkout_lock.py) has the details, and [its self-test](../../tools/dev/checkout-lock-self-test.py) runs with `check`.

## The memory guard

Everything dev.py starts runs under a memory guard, so a runaway process or a pile of parallel links fails instead of swapping the machine to a halt.
- **No process past 30 GB**, committed, and **all of them together at most half of physical RAM**: a Windows Job Object dev.py puts itself into, which every child inherits.
  An allocation past either fails in the process that asked, which then fails as it would on any out-of-memory.
- **Below 5 GB of free RAM, dev.py ends itself and everything it started**, saying so, whoever took the memory: a run that would swap is worth less than one that stops.
- Override each in GB through the environment, 0 turning it off: `SC_DEV_MEMORY_PROCESS_GB`, `SC_DEV_MEMORY_TOTAL_GB`, `SC_DEV_MEMORY_FREE_GB`.
  CI sets the floor to 1 GB in every workflow: a runner has little RAM to spare, and nothing else on it to protect.
- **A checkout sets them for its machine in dev.toml's `[memory]` table**: `process_gb`, `total_gb`, `free_gb` and `wait_minutes`.
  The environment wins over it, and dev.py exports what it set, so the tools and test binaries it starts see the same limits.
- **`SC_DEV_MEMORY_WAIT=<minutes>` waits for memory instead of failing** when a run starts below the floor, for a machine another build is busy on.
  It starts once the floor is cleared by a margin, 1 GB or a tenth of the floor, and reports once a minute while it waits.
  Only the start waits: a run that drops below the floor once going still ends, since a half-done step cannot be paused safely.
- On Linux and macOS only the free-RAM floor applies: a per-process address-space limit would refuse the sanitizers' shadow reservations.
- A gate that fails on the guard is a setup to fix, or a wait for memory to free up, never a reason to raise the limits by default.

[memory_guard.py](../../tools/dev/lib/core/memory_guard.py) has the details, and [its self-test](../../tools/dev/memory-guard-self-test.py) runs with `check`.

## An output the linker cannot replace

On Windows a linker cannot replace an executable another process holds open, and it says only "permission denied".
- **dev.py names the holders** under the failed build, asked of Windows' Restart Manager when the failure is reported.
  Each holder's executable and command line, then every process that started it up to a root or one that has exited.
  A chain that ends in `ccs.exe serve` is the build server's own background build, and a command line names the build directory it is for.
- **"Nothing holds it now"** means the holder let go before the report: a process that ran briefly, which the next occurrence may catch.
- The VS Code extension runs `sgl lsp` from a copy of its own, so an editor never holds the build's `sgl`.

[file_holders.py](../../tools/dev/lib/core/file_holders.py) has the details, and [its self-test](../../tools/dev/file-holders-self-test.py) runs with `check`.

## A step that goes quiet

A hung build prints nothing past its `[build] all` banner, so after 5 minutes without output dev.py names what is still running under the step.
- Each process below it is listed with its age, its CPU time and its command line, and the report repeats every 5 minutes the step stays quiet.
- One that used no CPU since the last look is marked: it is waiting rather than working, and is most likely where the step is stuck.
- It only reports and never ends anything, since a long link is quiet and busy; a test binary is left to nexus's own watchdog.
- `SC_DEV_STALL_SECS` sets the quiet time in seconds, 0 turning it off.

[stall_report.py](../../tools/dev/lib/core/stall_report.py) has the details, and [its self-test](../../tools/dev/stall-report-self-test.py) runs with `check`.

## Once something is red, the command fails soon after

The first red step of a command, a build, a gate or a test binary, gives everything still running **10 seconds**, then dev.py fails.
- Within those seconds the rest goes on, so a command that is red for two reasons reports both.
- Past them every child dev.py runs is killed, saying why in its log, and no step starts; a check names the gates it skipped.
- A test is red as soon as its output says so, a judged `nexus: check failed` or the build server's verdict on a binary, not only once the binary has ended.
- A binary dev.py runs itself gets `--fail-grace 10`, so it stops starting tests by then and ends with its report.
  One the build server runs does not, since the server keys its results on the arguments.
- Of a request to the build server that ends so, the binaries it said are red count as failed and the rest as `did not finish`.
  Nothing is written beside a binary then: a red one's report stays to be read, and the server may still be storing what it finds there.
- The static gates of `check` and `ship` are exempt: each says all that it finds ([below](#concurrent-by-default-ordered-where-a-gate-writes)).
- `build --keep-going` turns it off, since it asks for every error the build has.
- `ship`'s proof and its run of red tests at the change's base are exempt: a red there may be the remote's, and telling which is their job.
  A dev.py that one of them starts runs with `DEV_FAIL_FAST=0` for the same reason.

[fail_fast.py](../../tools/dev/lib/core/fail_fast.py) has the details, and [its self-test](../../tools/dev/fail-fast-self-test.py) runs with `check`.

## Where a binary finds the source tree

A test, example or tool that reads files of the source tree gets their directory relative to the top-level source directory, never absolute.
dev.py sets `SC_SOURCE_ROOT` to the repository root for everything it starts, and `nx::source_root()` joins the two at run time.
A binary started by hand finds the root without it, through the `CMakeCache.txt` above its build directory, wherever that build directory is.
`SC_SOURCE_ROOT` set by hand wins over that, which is how one build reads another checkout's data on purpose.
[nexus/source_root.hh](../../libs/base/nexus/src/nexus/source_root.hh) is the lookup, and the `abspaths` gate keeps absolute paths out of the build.

## A build directory keeps its environment

On Windows a build directory is configured inside the MSVC developer environment or outside it, for life, and a configure that switches is refused with an error saying so.
CMake re-detects tools at every configure while the cache keeps what it found first, so a switch pairs the two.
That is how a bare `cmake <build>` from a plain shell once gave SDL3's `version.rc` a rule for llvm-rc that ran rc.exe, which deadlocked the build with no output.
dev.py enters the environment itself, so configuring through it is always right; a toolset or SDK update inside the environment only warns.
[ConfigureEnvironment.cmake](../../tools/cmake/ConfigureEnvironment.cmake) is the check, and it holds in a project consuming shaped-core too.
Such a project includes it before its own `project()`, which also keeps its `.rc` rule paired with the cached compiler; shaped-core's own include then finds it done.

## The build server

Every command that builds hands its build step, and `test` its test runs, to a local build server, which keeps state such as a compile cache and test results between runs.
**It is on wherever ccs is installed**, at `%LOCALAPPDATA%\ccs\bin\ccs.exe` or on PATH, for shaped-core and every project built on it; it is much faster than a plain build.
It is never required: where it is not installed, everything builds and tests the plain way, without a warning.

- **On or off**, the first that says either way: `--no-server`, `--server`, `SC_BUILD_SERVER=1` (or `0`), the checkout's `dev.toml`, then whether a client is installed.
  `--no-server` always wins.
- **Where the client is**: `SC_BUILD_SERVER_CLIENT` names its executable, over the location the project's `Policy.build_server` gives.
- **A checkout's `dev.toml`** (gitignored, at the repo root) sets the project's half in its `[build_server]` table:

  ```toml
  [build_server]
  enabled = false                     # turn this checkout off; true turns it on where no client is found, which warns
  client = "C:/path/to/client.exe"    # the client, over the project's default; SC_BUILD_SERVER_CLIENT wins over it
  # speculative_tests = true          # BuildServer.speculative_tests, below
  # ship_proof = true                 # BuildServer.ship_proof, below
  ```

  A project that builds on this one reads its own `dev.toml` the same way, through `dev.build_server_from_dev_toml`.
  Its `speculative_tests` and `ship_proof` keywords are the project's defaults, and a `true` or `false` in the table overrides either for one checkout.
- **Only the build step and the test runs move**: configure stays cmake's, and the server runs in the same developer environment dev.py builds in, which it passes to every command.
- **When it cannot serve**, dev.py prints one warning naming the cause and how to install it, then builds as without it.
  That covers a missing client, a server that cannot be started, another protocol version, a server restarting, and a server failing on its own.
- **A compile error through the server is a failed build** with the compiler's output, as with ninja, and never a rebuild without it.
- **Tests run through it too**: it serves a stored pass when nothing a test binary executes or reads changed, and runs the rest side by side.
  A pass whose own JUnit report names a failure, or a stored one without a report, is no evidence: that binary runs again, and without the server where it names one again.
  Each binary's line says whether it `ran` or was `cached`, and the table marks the cached ones.
  A failure reads as without the server: the output's tail, the run logs, resolved sites, and the kept failure folder test_diag reads.
  A failing test is a failure, never rerun without the server; `--repeat` has every binary run, whatever is stored.
- **Background test runs are the project's choice**: with `BuildServer.speculative_tests` set, dev.py asks the server (`test --speculate`)
  to rerun the binaries it tested once the server has rebuilt them on its own after an edit, with the same arguments and environment,
  so the next `test` finds their results stored; off unless the project or the checkout turns it on, and a request without it withdraws it.
- **Test runs writing what the server does not keep run without it**: `--sample`, `--rec`, `--profile`, `--no-xml-reports`, and cross-compiled presets.
- **`check` and `ship` build and test through it too**, under the same rule; `check --no-server` and `ship --no-server` keep the whole gate off it.
  The gate's two single-test steps, `shader-grammar` and `ccrec-reader`, always run the plain way, the latter because it writes a fixture the gate reads next.
- **`ship` can prove instead of gating, when asked**: with the server opted in and `ship --proof` or the project's `BuildServer.ship_proof`,
  the server's `proof` replaces the gate's build and test steps: a green build of exactly this tree, every test green at least once,
  the tests without such a result run, then the ones most likely affected within a short budget; old tests' failures it only reports.
  It judges the change being pushed: what its likely affected tests ran while it was made counts toward the budget,
  and a red blocks only when the change turned it red; a flaky one, or one red before it, is listed to be filed as an issue.
  Every other red runs again at the change's base, in a worktree at `build/proof-base/` with each submodule a worktree of the checkout's own:
  red there too, and red in that worktree at the commit pushed, it is listed to be filed; green there, it blocks.
  Fetched dependencies are linked in where the base pins the same version, so a run there needs nothing fetched.
  The static gates run as always, `--no-proof` runs the full gate, and so does any problem with the server; off by default.
  A proof runs no thorough test, so one that holds is followed by the test gate's thorough leg, the `rerun_on` tests below.

[build_server.py](../../tools/dev/lib/pipeline/build_server.py) has the client contract, and [its self-test](../../tools/dev/build-server-self-test.py) runs with `check`.

## Quiet by default, and how to diagnose

dev.py never streams child output into your scrollback.
What it does instead depends on where it is running, and the two modes read the same record.

At a **real terminal** it draws a live region at the bottom, one row per running step.
Each row carries a spinner, an elapsed clock, a progress bar where the step can report one, and the last few lines that step printed.
A step that succeeds collapses to its one summary line and its rows are erased.
A step that fails keeps that tail on screen as the evidence, above the usual diagnostic hint.
So a long run stays one screen tall, and you can see at a glance whether the steps before the current one were fine.

**Piped, redirected, or in CI** — which is every agent-driven run — the region never appears and the output is exactly the terse per-step trace it has always been.
`--no-progress` selects it explicitly.
The per-step capture below is common to both modes; the diagnostic hints and the `build_diag` / `test_diag` loop after it are written for this one.

For each step, in both modes, it:

- captures stdout/stderr to `build/<preset>/run-logs/run-log-<name>.{stdout,stderr}.txt`,
- writes a JSON sidecar in the build dir (`configure.json` / `build.json` / `test.json`),
- writes a per-binary JUnit `*.results.xml` next to each test binary,
- and, with `--profile`, adds that step to a run-wide job profile ([Profiling a run](#profiling-a-run)),

then prints a one-line trace per step plus a pass/fail summary.
On failure it prints the exact diagnostic selector to run.

### Crash reports

**A test binary that crashes or hangs leaves a folder under `build/<preset>/crashes/`**, which dev.py names on its `crash report kept:` line.
It holds the crash handler's report, a minidump on Windows, the run's `.ccrec` recording, the captured stdout and stderr, and the very binary and PDB that crashed.
The run logs above are overwritten by the next run and the binary by the next build, so this folder is what a flake that will not come back is read from.
dev.py sets `NX_CRASH_DIR` for every native test binary, and nexus hands it to `cc::set_crash_report_files`; a timeout's induced report lands there too.
A binary that fails without crashing leaves a `<binary>-<date>-<time>-failed` folder there too: its captured output and its JUnit report, which the next run would overwrite.
The binaries are hard links into `crashes/.binaries/`, one copy per build however many reports share it.
The newest 20 reports per preset are kept, within 2 GB ([crash_reports.py](../../tools/dev/lib/core/crash_reports.py)).
Open a minidump against the binary beside it, never the build directory's, which a rebuild has replaced: `lldb` inside the folder, then `target create <binary>.exe --core <report>.dmp`.
WinDbg takes the folder as both paths, `windbg -z <report>.dmp -i . -y .`.

### Failure sites

**The clang development presets build at `SC_SOURCE_SITES=OPAQUE`, so a failed check, assert or test names its site `<binary>+0x<offset>`**.
[platforms](../platforms.md#source-sites-sc_source_sites) has why and which presets.
After a failed run dev.py resolves every such site the logs name and prints it under `sites:`, here abridged:

```text
  sites:
  clean-core-test.exe+0x1a52d5 -> libs/base/clean-core/tests/span-test.cc:46 (_nx_test_fn_4)
      46 | CHECK(x + 1 == 5);
  clean-core-test.exe+0x12ebe -> libs/base/clean-core/src/clean-core/container/impl/allocating_container.hh:133 (cc::allocating_container<int,cc::vector<int> >::operator[])
      133 | CC_ASSERT(_data.obj_start <= p_obj && p_obj < _data.obj_end, "index out of bounds");
      inlined into _nx_test_fn_5 at libs/base/clean-core/tests/span-test.cc:55
  clean-core-test.exe+0x12de0 -> libs/base/clean-core/tests/span-test.cc:52 (_nx_test_fn_5)
      51 | TEST("span - a failing test")
      52 | {
```

The source line under each site is where an assert's condition is read: below `FULL` its message keeps no condition text.
A test's own site is its body's opening brace, with its `TEST` line printed above it.
The same lines are appended to the run's stderr log, so the kept failure folder and `test_diag` carry them.
One `llvm-symbolizer` runs per binary, the one beside the build's compiler, else on `PATH`, or the one `LLVM_SYMBOLIZER` names.
Without one dev.py prints the raw sites and that hint, and the run's result is the same either way ([sites.py](../../tools/dev/lib/pipeline/sites.py)).

So the loop is **dev.py, then diagnose with the `repo_tools` MCP tools**:

| After a... | Tool         | Typical call                                                       |
|------------|--------------|-------------------------------------------------------------------|
| build      | `build_diag` | `build_diag base_path="build/<preset>"`                           |
| test run   | `test_diag`  | `test_diag path="build/<preset>/**/*.results.xml" errors_only=true` |

These read the artifacts dev.py already emitted, which beats scrolling raw logs.
Mirroring is additive to capture, so the logs read the same either way; to watch something live as well, reach for the mirror flags under [Useful flags](#useful-flags).
**Don't pipe dev.py into `tail`/`head`/`grep`.**
The output is already terse, and `… 2>&1 | tail` reports the pipe's exit code (0) — masking a real failure as success.
Piping now also changes the mode, so it is doubly not the way to read a run: you lose the live region and gain nothing.

## Formatting

`uv run dev.py format` runs clang-format over our first-party `.cc`/`.hh` sources, with [.clang-format](../../.clang-format) as the authoritative style.
The scope is a whitelist — `libs/`, `tools/instruction-tracer/` and `tools/shaped-linter/` — so vendored code under `extern/` is never reformatted:

```bash
uv run dev.py format                         # format every libs/ source in place
uv run dev.py format --dirty-only            # only git-dirty/untracked files — the pre-commit move
uv run dev.py format --dirty-only --check-only   # verify without rewriting (exit 1 if any differ)
uv run dev.py format --commit <rev>          # only the sources that commit or range touched
```

`--check-only` rewrites nothing; it lists the non-conforming files and exits non-zero, so it works as a CI or pre-commit gate.
`--dirty-only` restricts the set to what is part of your next commit — modified, staged, or untracked — and the two pair up before committing.
`--commit` asks the same question of an already-committed change set instead — see [Re-checking a commit or a range](#re-checking-a-commit-or-a-range).

clang-format output is not stable across major versions, so the command pins to the major version declared by `.clang-format`'s `Requires: clang-format >= N` header.
When the clang-format it finds is missing or a different major, it fetches the pinned build into `tools/bin/` and uses that.
That is a ~1.5 MB download, once per machine, owned by [tools/bin/fetch-clang-format.py](../../tools/bin/fetch-clang-format.py).
The fetched binary is gitignored, and it outranks PATH precisely because its version is the one we chose.
It **errors** only when that fails too, and `--allow-different-version` downgrades the surviving mismatch to a warning; `SC_SKIP_CLANG_FORMAT_FETCH=1` opts out of the fetch entirely.
Like every other step, the clang-format run is captured under `build/run-logs/`.
Before pushing, prefer `uv run dev.py check --fix`, which runs this check and the others in one shot — see [Pre-commit checks](#pre-commit-checks).

## Pre-commit checks

`uv run dev.py check` runs the project's pre-commit gates and reports a single green/red verdict — the "everything green" gate.
**`uv run dev.py check --fix` must pass before every push.**
Commits before that may be partially broken — they are grouped by topic, not by what compiles.
It auto-applies every unambiguous fix it can (clang-tidy, shaped-linter, then clang-format over what they rewrote), runs the rest, and tells you what is left.

```bash
uv run dev.py check            # run every check -> one verdict
uv run dev.py check --fix      # apply fixable checks (clang-format -i), then report
uv run dev.py check --no-test  # static checks only — skip the build+test tail (docs-only re-check)
uv run dev.py check --slow     # that tail alone: the test suite and a project's own slow gates
uv run dev.py check --all      # widen lint, shaped-lint and format to the whole tree
uv run dev.py check --dirty-only     # narrow them to uncommitted work alone
uv run dev.py check --commit <rev>   # check a commit or range instead
uv run dev.py check --since <rev>    # everything changed since <rev>, working tree included
uv run dev.py check crossrefs  # run just one (or several) checks by name
uv run dev.py check --list     # list the registered checks
uv run dev.py ship             # pull, gate and push, every submodule with unpushed work and its bump included
```

### The default scope is the branch, not the working tree

`lint`, `shaped-lint` and `format` default to **everything this branch changed, including what is not committed yet**.
That is the merge base with `origin/main`, diffed against the working tree.
On `main` itself that is the unpushed commits plus the working tree — exactly what the next push sends.

This is not the obvious choice, and the obvious one is wrong.
A gate scoped to dirty files alone *empties as you work*: commit, and the working tree is clean, so the next `check` inspects nothing and reports green for a branch it never looked at.
That is precisely the run that matters — the one before pushing — and it was the one saying least.

The consequence to know is that `check` re-examines files you committed earlier on the branch, so a rule that changed since then surfaces now rather than never.
That is by design, and it is also why the first `check` on an old branch can report more than you expect.

`--dirty-only` is the tight edit loop's scope and is still what `dev.py lint` and `dev.py format` default to; `--all` is the whole tree; `--since <rev>` picks a different base.
**There is no working-tree fallback.**
With no merge base to find — `main` with no `origin/main`, say — `check` refuses and asks for one of those flags rather than quietly inspecting less.

### A gate runs when the change touches what it watches

Every gate declares what it is about: `watches`, a set of repo-relative globs, or `always`, for a gate whose inputs are the whole tree.
The registry refuses a gate with neither, and one with both.
"Always run" is the safe default and the slow one, so a gate states it rather than falls into it.
A gate runs when a path the scope touched matches one of its globs, deletions and the old name of a rename included.
`check --list` prints what each watches, and a run names every gate it skipped, so a wrong rule is visible rather than silent.
A glob that matches no tracked file is an error: the file it named has moved, and the gate would otherwise stop running without anyone noticing.

A Python self-test watches what it imports, read from its source and followed transitively ([imports.py](../../tools/dev/lib/quality/imports.py)), plus what it reads some other way.
dev.py's facade loads each `dev.X` on first use, so a self-test depends on the modules it reaches by name, not on all of dev.py.
dev.py's own self-tests are one gate per group, `dev-selftest-core`, `-scope`, `-pipeline`, `-toolchain` and `-submodules`, and within a gate each script runs only when its own set is touched.

`--all` runs everything, and so does naming a gate on the command line.
CI runs everything, which is where a missing rule is caught.

Registered checks (`check --list` shows what each watches); the fixers run in this order under `--fix`:

| Check        | What it does                                                                   | `--fix`? |
|--------------|--------------------------------------------------------------------------------|----------|
| `lint`       | clang-tidy whitelist gates on `.cc` sources. Scoped to the branch by default; `--dirty-only`, `--commit` or `--all` to rescope.  | yes (applies clang-tidy fixes) |
| `shaped-lint`| shaped-linter's own rules on `.cc`/`.hh`/`.md`/`.py`. Scoped to the branch by default; `--dirty-only`, `--commit` or `--all` to rescope. | yes (applies its suggested fixes) |
| `fixed-int-gen` | typed-geometry's generated `fixed_int` headers and golden tests are what `tools/gen-fixed-int.py` writes. | yes (regenerates them) |
| `format`     | clang-format our C++ sources. Scoped to the branch by default; `--dirty-only`, `--commit` or `--all` to rescope. | yes (rewrites in place) |
| `crossrefs`  | Validate doc↔code cross-references repo-wide (always full-repo).                 | no (report only) |
| `migration-guides` | Every one of our symbols a [migration guide](cheat-sheets.md#migration-guides) maps to still exists in its library's sources. | no (report only) |
| `abspaths`   | No compile definition or generated source of the default preset's build carries an absolute source or build path ([where a binary finds the source tree](#where-a-binary-finds-the-source-tree)). Known exceptions name their issue in [abspaths.py](../../tools/dev/lib/quality/abspaths.py). | no (report only) |
| `sgl-prelude`| SGL's committed `prelude/builtins.sgl` and slib's `impl/pipeline_fields.hh` are what `sgl` generates. Builds the `sgl` tool. | yes (rewrites the files) |
| `sgl-format`| Every tracked `.sgl` file is what `sgl format` writes; a block around a syntax error passes as written. Builds the `sgl` tool. | yes (formats the files) |
| `sgl-native-size` | SGL's own SPIR-V and DXIL of the repo's shaders stay within 2% of the committed baseline in operations ([native-parity](../../libs/graphics/shaped-graphics-language/docs/native-parity.md#how-to-measure)). Builds the `sgl` tool; DXIL is counted where DXC is fetched. | no (report only) |
| `test`       | Build + run the full suite on the debug, default, release, single-threaded **and** (Linux/macOS) sanitizer presets. | no (report only) |

### What it prints about its own cost

`check` is the longest command here, so it reports where the time went rather than only a total.

```raw
static gates: lint 57.0 s, shaped-lint 2.7 s, format 906 ms, crossrefs 1.5 s  (work 62.2 s)

timing, per preset:
  relwithdebinfo-clang  build    2.0 s   test   72.5 s  (18 binaries)
  debug-clang           build    3.0 s   test   95.1 s  (18 binaries)
  release-clang         build   164 ms   test   80.5 s  (18 binaries)
  singlethreaded-clang  build    1.9 s   test   77.5 s  (18 binaries)
  total 332.5 s across 4 preset(s)
```

One line for the static gates, whose total is work rather than wall clock since they ran together, and one per preset for the build-and-test tail split into its two halves.
Neither changes the verdict — they are a measurement of the run that just happened.

A preset whose tests exceed the budget in `tools/dev/cmd/check.py` is called out by name.
The budget is a ceiling a run must not cross rather than a target it should hit: tighten it as the suite gets faster, and never raise it to silence a warning.

### Concurrent by default, ordered where a gate writes

The static gates are independent, so the read-only ones run at the same time, in two batches.
The ones that build nothing go first, and then those that need a tool built.
**One of them failing stops no other**, and starts no grace period: all of them take seconds, and one run then names all that is wrong, where a run a finding costs a round for each.
It does stop the tests, and every other gate of the slow tail, before anything is built for those.
Under `--fix` the gates that write run after the read-only ones, serially and in registry order: a fixer's rewrite is what the later ones must see.
Without `--fix` nothing writes, so every static gate is read-only and they all run together.
A gate that must not overlap another declares an `exclusive` tag, `"gpu"` for anything that opens a device, and gates sharing a tag take turns.
Mirrored or verbose output would interleave into noise, so `--mirror-output` and `--verbose` runs stay serial.

**The fixer order is a correctness property, not a listing convention.**
A lint fix is a byte-range edit — dropping a `cc::` qualifier shortens a line and strands the continuation lines aligned under where it used to end.
A clang-tidy fix can also land in a header the commit had not otherwise touched, which `format` only sees as dirty once that write has happened.
Running `format` after both fixers is what makes `check --fix` one finished pass instead of a pass plus "now go run format".
Naming checks explicitly does not change it: `check format lint --fix` runs `lint` first, same as the full gate.

**A gate never builds for itself.**
A gate that needs a target declares it in `builds`, and the runner builds every selected gate's targets in one invocation once the build-free gates have passed.
Two ninja processes in one build directory fight over the cores and over ninja's own bookkeeping, so one balanced build stands ahead of the gates instead.
A failed build fails the gates that declared it and no other.

`lint` runs the clang-tidy gates via [tools/lint/clang-tidy.py](../../tools/lint/clang-tidy.py).
The gates are a strict, must-be-zero whitelist in [tools/lint/clang-tidy-gates.yml](../../tools/lint/clang-tidy-gates.yml).
That whitelist is deliberately distinct from the root `.clang-tidy` clangd reads, which stays the broader IDE incubator; a check graduates into the gate once the tree is clean under it.
Only `.cc` translation units are linted — a bare header has no compile-database entry, so its diagnostics surface through the `.cc` that includes it.
Dirty-only by default so gates adopt incrementally; `--all` widens to the whole tree, `--commit` retargets it at a commit, and `--fix` lets clang-tidy rewrite.
`shaped-lint` is the same shape over shaped-linter's own rules, which cover `.cc` / `.hh` / `.md` / `.py` — code *and* prose.
`dev.py lint` is the front door for both, plus `prose-apply` and `prose-stats`; the prose half is [prose.md](prose.md)'s.

`crossrefs` scans markdown links — `[text](path#L42)`, including line and heading anchors — and the references inside comments, then flags any that no longer resolve.
Comments count in every language we write prose in: `//` in `.cc`/`.hh`, `#` and docstrings in `.py`, `#` in `CMakeLists.txt` / `*.cmake`.
A comment reference is either a bare path ending in `.md` or a markdown link, whose target may have any extension.
Its scope is `libs/`, `docs/`, `tools/`, `.claude/` and the root meta files.
These rot silently, because a moved file breaks links in *other*, untouched files, so the scan is always full-repo and `--all` does not affect it.
It reports each offender as `file:line: reason`.

**`shader-grammar` runs a test binary even under `--no-test`.**
The binding pass exists twice — in C++ for the runtime rewriter, in Python for the package generator — and one shared corpus is what keeps the two agreeing.
Running only the Python half would let a divergence through to the suite, which is the thing this gate runs ahead of.
So it declares `shaped-shader-library-test` in `builds` and runs the corpus case, `--no-test` or not.
It also fails when that case runs zero times: it selects one test by name, and a runner given a name that matches nothing exits 0.

**`fixed-int-gen` is a generated-file gate that runs before `format`, and needs no build.**
typed-geometry commits the loop-free `fixed_int` specializations and a golden-vector test that its Python generator writes.
The step runs the generator with `--check`, or `--write` under `--fix`, and passes it the same clang-format `format` resolves.
The generator formats its own output with it, so a regenerated file is already what `format` would leave, and standing ahead of `format` is the ordinary place for a fixer.
[its docstring](../../libs/base/typed-geometry/tools/gen-fixed-int.py) has the rule that picks what is generated.

**`sgl-prelude` and `sgl-format` need the `sgl` tool, and they are the fixers that stand behind `format`.**
SGL's builtins live in a C++ registry, and `libs/graphics/shaped-graphics-language/prelude/builtins.sgl` is that registry written out and committed.
slib's `libs/graphics/shaped-shader-library/src/shaped-shader-library/impl/pipeline_fields.hh` is the prelude's mirror of sg's raster pipeline description, written out the same way.
The step declares `sgl` in `builds` and runs `sgl prelude --check` and `sgl pipeline-fields --check` on the two files; under `--fix` it runs `--write` instead.
Standing behind `format` breaks nothing: `builtins.sgl` is SGL, which no other gate reads, and the C++ file opens with `// clang-format off`, so the ordering argument above does not reach either.
`sgl-format` runs `sgl format --check` over every tracked `.sgl` file, and `sgl format` under `--fix`; what it writes is SGL too, and the prelude it may follow is already a fixpoint of it.
Where the tool cannot be built — `SC_BUILD_TOOLS` off, or an emscripten preset — the step says so and passes, and the library's own test still compares the two texts.
[adding-a-builtin.md](../../libs/graphics/shaped-graphics-language/docs/adding-a-builtin.md) is what the registry is.

`test` is the slow tail and runs **only after the static checks pass** — no point building a tree that already fails a cheap lint — and `--no-test` skips it.
A project's own gate declared `requires_green` is of the same tail: `check --slow` runs the tail alone, and `--skip <name>` leaves a gate out of any run.
`test` is an `always` gate: which binaries a change selects is its own question, answered inside it from the CMake graph.

**Which test binaries run comes from the CMake File API, not from paths anyone writes down.**
Every preset is built in full, so a compile break anywhere still fails; the selection is what *runs*.
A change that touches only prose, as below, builds nothing at all: what a merge brought in was gated by whoever pushed it.
A changed file belongs to the targets that list it as a source, or else to every target defined in the deepest directory whose CMakeLists contains it.
The directory fallback is what catches a shader file or a corpus no target lists.
The test binaries among those targets' transitive dependents are the ones that run, and the rest are named as skipped.
A clean-core edit runs everything, a shaped-viewer edit runs its own binary, and a moved file moves in the reply too, so nothing rots.

Two policies in [cmd/check.py](../../tools/dev/cmd/check.py) say what the graph cannot.
A **build input** (a `CMakeLists.txt`, a `.cmake`, the presets, the harness files that run the tests) feeds every target, so it runs every binary.
**Prose** (a `.md`, `docs/`, the rest of `dev.py`, the review and issue tools) is read by no test, so it runs none.
A changed file that is neither and that no target owns runs everything, and the run says which file made it; the rules narrow, they never guess.
`--all` runs everything.

**A thorough test runs when the change touches what it declared with `rerun_on`.**
`check` never runs a thorough test on the graph's say-so, since a clean-core edit would then run every thorough test in the repo.
A test opts in with `nx::config::rerun_on("<glob>")`, written by its author: a fuzzer names the one file implementing what it exercises, a viewer sweep names its surface tree.
Prose never triggers one, so a glob over a library's directory does not rerun on its readme.
dev.py reads the triggers from each binary's `--list-tests-json` listing, runs the matching tests by name with `--thorough` on the default preset alone, and fails if fewer ran than were selected.
A glob matching no tracked file is an error, so a moved file cannot silently disarm the rule.
A project whose own test gate replaces `check`'s runs that leg through `thorough_gate` (tools/dev/cmd/check.py), as `ship` does after a proof.
[test-runtime.md](../../libs/base/nexus/docs/test-runtime.md) has the declaration.
It builds and runs the suite on the platform default **relwithdebinfo**, `CC_ASSERT` on.
Each further variant is a whole build of its own, so they are opt-in: `--all-presets` adds them, each under `--smoke`, and CI runs them all:

- **debug** — `-O0` plus mimalloc's `MI_DEBUG` heap, `CC_ASSERT` on, and the runtime checks only the clang debug presets turn on
  (`SC_CHECK_GEOMETRY_SPECIAL_CASES`, `SC_SIMD_EXHAUSTIVE_TESTS` — see [platforms.md](../platforms.md#geometry-special-case-checks-sc_check_geometry_special_cases));
  `SC_CHECK_WIDE_ARITH` and `SC_ASYNC_AMBIENT_TRACE` are on in no preset, so neither `check` nor CI runs them ([platforms.md](../platforms.md#wide-arithmetic-checks-sc_check_wide_arith))
- the **release** sibling — `CC_ASSERT` off
- a **single-threaded** sibling — `SC_THREADS=OFF`, otherwise reachable only through a wasm build
- on **Linux and macOS**, a **sanitizer** preset — ASan + UBSan

So assertion modes, the debug allocator, the threading fallback and undefined behavior are all covered every commit.
Builds are warm at commit time — code you didn't compile, you didn't test — so the real cost is the test run, well under a second; expect a one-time cold build of the extra presets.
On failure it prints the `test_diag` selector, same as `dev.py test`.
Windows has no sanitizer leg — see [Sanitizers](#sanitizers) for why.

New gates plug into the check registry in [cmd/check.py](../../tools/dev/cmd/check.py) without changing the command surface.

### A gate that passed before on identical inputs is skipped

Selection asks whether a change could affect a gate; the memo asks whether the gate already passed on exactly these inputs.
A watched gate is keyed on the content id of every tracked file its globs match, a dirty file hashed from disk, plus a stamp naming its tool, so a clang-format upgrade is a new key.
A test binary is keyed per preset on the hash of its artifact, which already folds in every source it compiled from.
It is keyed on the files it reads at run time too, shader sources above all, which no artifact's bytes see:
`sc_target_source_paths` and `sc_add_shader_package` record their directories, and `nexus-binaries.json` lists them as `runtime_sources`.
And it is keyed on the executables its tests start, which `sc_nexus_binary(<target> KINDS tests STARTS <program>...)` names and builds before it.
A test that starts one it does not name is skipped though that program changed.
A build configured before those lists existed memoizes no test, and a run through the build server memoizes none either, since the server tracks what each binary read.
The platform and the GPU driver version are part of that key too, because a driver update is the change git never sees.
A gate or binary whose key matches one of its last 20 passes is skipped and named; a gate that fails forgets the pass on those inputs, and a binary all of its own.
**A watched submodule counts as its commit**, so that any change of it is a new key, unless the gate says by `Check.within` which files in it count.
An `always` gate and a thorough trigger are never memoized, and `--all` or a gate named on the command line bypasses the reads.
The cache is `build/check-memo.json`, and deleting it can never affect correctness: a miss is a run.
This is what makes a second `check` after a docs tweak, a flaky test or a no-op merge cost only what changed.

### `ship`: pull, gate, push, submodules included

`uv run dev.py ship` is the pull, gate, push chain as one command, and the one that should end a piece of work; `check` itself never pushes.
It knows its own verdict, so there is no wrapper exit code to misread and no push after a gate that was not read.

**A project where many sessions push may have it wait**: `Policy.ship_after_hours` is how old the oldest unpushed commit has to be before `ship` starts, 0 by default.
Each push has every other ship merge again, so that fewer and larger ones are late less often.
A commit counts from when it was first written, amended or not, and one that touches only `Policy.ship_at_once` does not wait, as text that no build reads.
`--now` goes past it.

1. It refuses uncommitted work, here and in every submodule.
   What gets pushed is commits, and this is also what keeps an edit out of a running gate.
   Then comes **the first look**, before anything is fetched, merged, closed or built: shaped-linter and clang-format over what the push sends, and the issue tracker.
   All three say what they find and any of them stops it there, in 5 s at most; it says how long that took, and past those it is a bug to file.
   What the linter and the formatter can fix is written then, and is to be committed.
2. It finds the submodules carrying unpushed commits on the branch `.gitmodules` names, and merges each one's `origin/<branch>` when it moved.
3. It merges this repository's `origin/<branch>` and syncs the other submodules; a conflict anywhere stops it with the merge in progress, as git would leave it.
4. A shipping submodule with a `dev.py` of its own runs its own `check --fix` first, since its rules require that gate and the parent's does not run it.
5. It commits the moved pointers as one commit of their own, with a file the project derives from a submodule (the `presets` gate's) refreshed in it.
   `--bump <path>` adds a submodule whose work is pushed already but whose pointer is not.
6. It runs the project's own `dev.py check --fix`, whatever registry the project wired, so the extra roots cover the submodules' prose and links.
7. It pushes the submodules first, so every pointer names a commit its remote has, then this repository.
   Before that push it checks every submodule pointer the new commits record, merges included, and refuses one no remote branch of its submodule holds:
   pushed, it would break every pull and clone that recurses into submodules, for everyone.
   A push refused as no fast-forward means `origin/<branch>` moved during the gate, so it merges again and reruns the static gates on top of what came in.
   Three such rounds, and it stops and says the branch is busy.
   Any other refusal — a protected branch, a declined server hook, a missing permission, an unreachable remote — stops at once with git's own output, since no merge answers it.
   The tests do not rerun: they passed on this change, and what came in was gated by whoever pushed it.

**A project whose every push is gated can set `Policy.ship_gates_merges` to False**: the change is gated once, with what step 3's merge brought in.
What the remote gains during the gate is merged and pushed without one.

**A gate that is red over such a first merge is run again over the change alone**, and ship says whose fault it is: this change's, or what came in, alone or with it.
The branch is as it was afterwards, with the merge in it.
`Policy.ship_tries_merge` is a function that such a merge has to pass before its push, a quick build, called only where something came in.

**A project with a faster way to build than a process for each file gives it to the test gate as `Policy.gate_builds`**:
it is called for the default preset, and builds all that the gate would, every test binary included.
Where it returns False the gate builds as ever, and says what is wrong.

**A project names the files it generates in `Policy.generated`**, each set with the command that writes it, as an overview made of measurements:
where a merge of this repository conflicts in those alone, ship runs the command on the merged tree and commits the merge.
A conflict in any other file stops it as before, and so does a command that fails or changes another file, with the merge left open.
The command runs between the merge and the push, so it has to be quick, and its output the same in every checkout with the same commits.

A gate that rewrites a file stops before any push with a request to commit it; nothing is committed on the tool's own initiative beyond the bump and the closes.
That question is asked right after the static gates and before the test tail, so a formatter's rewrite costs a minute rather than the whole run.
The gate is `check --fix --no-test`, then the dirty check, then `check --slow`: the test suite and every other slow gate the change touches.
`--dry-run` says what would be bumped and pushed.

**It ends with where its time went**, a line a step with the longest parts behind it, whether it pushed or stopped.
Parts run beside and within each other, so they do not add up to their step.
A project that does more within a step says so with `note` or `noted` of `tools/dev/lib/core/step_times.py`, in whichever process that is;
`always=True` is for what is rare and long, and has a line of its own.

`--closes <id>[,<id>] [--resolution fixed]`, repeatable, closes those issues in a commit of their own after the bump and ahead of the gate, so the push that resolves them is the one that closes them.
If the gate fails, nothing is pushed; [issue-tracking.md](issue-tracking.md#closed) has the rule.

### Re-checking a commit or a range

Dirty-only is exactly right *before* a commit and useless *after* one.
Once the work is committed the working tree is clean, so a re-check finds nothing to check and reports green without having looked at anything.
`--commit` is the answer: it takes the changed files, and the changed lines, from a commit instead of from the working tree.

```bash
uv run dev.py check --commit c24d3581        # everything that merge brought in
uv run dev.py check --commit main..HEAD      # a branch's worth of work
uv run dev.py lint shaped --commit HEAD      # one gate, same scope
```

**A single commit means its first-parent diff**, so pointing it at a merge gives you everything the merge brought in rather than only the conflict resolutions.
That is the case it was built for: a merge lands on `main` and you want the gates re-run over the whole merged-in change set.
A range is handed to git as given, so `A..B` and `A...B` both behave as they do everywhere else.

Two things to know before trusting a result:

- **A bad revision is a hard error, not an empty run.** A typo'd hash would otherwise scope every gate to zero files and report green, which is the one failure a re-check must never produce.
- **Line ranges come from the commit, but the linters read files from disk.**
  If the tree has moved on since, prose findings are filtered against stale line numbers, and the run warns, naming the drifted files.

`--all` and `--commit` are mutually exclusive, as are `--dirty-only` and `--commit` on `format` and `lint`; each names a different change set and only one can win.
`crossrefs` ignores the scope entirely and stays repo-wide, because a moved file breaks links in other, untouched files.

## clangd / IDE code intelligence

The presets set `CMAKE_EXPORT_COMPILE_COMMANDS`, so every configure emits a `compile_commands.json` into the per-preset build dir (`build/<preset>/`).
`configure` **publishes** the active preset's database to `build/compile_commands.json` after a successful run.
[.clangd](../../.clangd) points clangd's `CompilationDatabase` at the `build` **directory**, so it picks that file up.
Two things matter here and are easy to get wrong:

- `CompilationDatabase` is a **directory**, not a file path.
  Pointing it at `build/compile_commands.json` makes clangd silently fall back to bare flags — no includes, wrong language standard — and flag every line.
- The published file is what makes clangd work whether you configured through `dev.py` or the VSCode CMake Tools extension.
  With multiple presets, the last one configured wins that single published database.

If clangd reports errors in the editor that don't match reality, reproduce them from the CLI:

```bash
uv run dev.py diagnose clangd libs/base/nexus/src/nexus/run.cc
uv run dev.py diagnose clangd <file> --preset debug-clang   # force a specific preset's database
```

This runs `clangd --check` and prints every diagnostic as `file:line: severity: message [code]`, exiting 1 if any are errors.
By **default it uses clangd's own discovery** (`.clangd` plus upward search), which is exactly what the editor does — so a misconfigured `.clangd` shows up here rather than being masked.
It warns loudly when clangd falls back to generic flags.
Pass `--preset` to force that preset's per-preset database instead.
`clangd --check` also self-tests refactor tweaks and inflates its own "N errors" summary with those failures; `diagnose clangd` ignores that noise and reports only real code diagnostics.
`doctor` runs the same discovery-based check on a sample file, to confirm clangd is wired up end to end.

A common first move when the editor looks wrong: reload the clangd language server, since the published database or a just-edited `.clangd` can be stale relative to the running server.

## Inspecting build/link flags

When a build misbehaves, the first question is usually *what flags is CMake actually passing?*
`info` answers that read-only, straight from the configured preset — it auto-configures if needed, and no build is required.
There are two layers:

```bash
uv run dev.py info build-flags clean-core-test    # per-target compile settings
uv run dev.py info link-flags  clean-core-test    # per-target linker flags + link libraries
uv run dev.py info compile-command libs/base/clean-core/src/clean-core/common/assert.cc
```

- **`build-flags` / `link-flags`** read the CMake **File API**, the same source target discovery uses.
  `build-flags` prints defines, includes (`[sys]` marks system includes), the language standard, and the raw flag fragments.
  Crucially, flags can **differ per translation unit** — a vendored source might be built with `/W0`.
  CMake groups a target's sources by flag-set, so where they diverge `build-flags` prints one numbered *flag set* block per group, with the sources each covers.
  Averaging them into one line would be misleading.
  `link-flags` prints the linker flags and the resolved link libraries; a static library, which is archived rather than linked, says so.
- **`compile-command FILE`** prints the **exact** command from `compile_commands.json` — literally what the compiler is invoked with for that one file, the ground truth after the File API.
  By default it lists one argument per line for readability; `--raw` prints the verbatim single line.
  The file argument matches an absolute path, a repo-relative path, or a unique bare filename.

The target argument to `build-flags` / `link-flags` accepts comma-lists, repeated values, and shell-style wildcards (`"clean-core*"`), like `--target` elsewhere.
Use `--preset` to inspect a specific configuration.

## Profiling a run

`--profile FILE` records **where a dev.py invocation's wall-clock time went** and writes it out on exit, pass or fail.
It answers the question the per-step trace cannot.
A `build` line saying `7534 ms` does not say which translation units those 7.5 seconds went into, or how much of the run never reached the compiler at all.

```bash
uv run dev.py check --fix --profile .tmp/dev-profile/check.json --profile-type chrome-tracing
uv run dev.py build --profile .tmp/dev-profile/build.json
```

Unlike every other flag here, `--profile` / `--profile-type` / `--profile-lanes` bind **on either side of the subcommand**.
Profiling is cross-cutting, and demanding a position for it is friction with no upside.

Every profiled run prints its own summary, so the common question is answered without opening anything:

```
Profile written to .tmp/dev-profile/check.json (1918 job(s))
  leaf jobs       count        sum       span    par
  compile          1751   2560.5 s     85.5 s  30.0x
  test               52     33.9 s     33.9 s   1.0x
  link               63     11.2 s      4.4 s   2.5x
  env                 8      8.8 s      8.8 s   1.0x
  configure           3      3.2 s      3.2 s   1.0x
  all leaves       1900   2620.1 s    130.4 s  20.1x

  containers      count        sum       span   (time already counted above)
  invocation          1    135.4 s    135.4 s
  check-gate          5    135.4 s    135.4 s
  build               5     86.9 s     86.9 s
```

**Two tables, because only one of them adds up.**
A **leaf** is work; the rows are disjoint, so `all leaves` is a real total.
A **container** is a span that encloses other jobs: `invocation` is the whole run, `check-gate` is one gate, `build` is the step the compiles happened inside.
Its time is its children's, so adding it to the leaves would double-count.
Mixing them is what makes `invocation` look like the expensive part when it is only the outermost one.

Only dev.py's own spans can be containers, and that restriction is deliberate.
A six-second compile encloses a fast one that ran on another core, which is two cores rather than structure.
Reading it as structure would file most of a build's fan-out under `containers`, leaving the leaf table reporting a fraction of the real work.

**`sum` and `span` answer different questions, and `span` is the one to act on.**
`sum` adds every job up, so 1751 compiles read as 2560 s of work.
`span` counts overlap once, so the same 1751 read as the 85.5 s of wall clock they are actually responsible for.
`par` is the ratio — 1.0 is serial, and above that is how many ran at once on average.
A type with a large `sum` and a small `span` is already parallel and not the thing to fix; a type whose `span` approaches the run's is.

`env` is the worked example, and it is what the summary above was captured before.
8.8 s of a 135 s run at `1.0x`, all of it re-deriving the same MSVC environment, because configure and build each asked for it independently once per preset.
It is cached on `(toolset, arch)` now and shows up as a single capture, so a run like that one reads `env 1 2.6 s`.
Across runs it is cached too, one file per user under `%LOCALAPPDATA%/shaped-core/dev/`, so it costs milliseconds until the install or the environment it rests on changes;
`visual_studio.cached_developer_env` says what is checked.
[notes/build-times.md](../notes/build-times.md) carries that measurement and the others it came with — read it before optimizing anything here, since it says which scenario each cost belongs to.

### What becomes a job

A **job** is one thing with a wall-clock start and an end.
Six sources feed the profile, and none of them needs the build reconfigured:

| type | one job per | where it comes from |
|------|-------------|---------------------|
| `configure` / `build` / `test` / `lint` / `format` / `run` | captured subprocess | `run_step`, the single choke point every child goes through |
| `compile` / `link` | translation unit, and linked binary | the `<output>.diag.json` sidecars `diag-launcher` already writes next to every artifact |
| `clang-tidy` | linted `.cc` | the gate runner's own thread pool, reported back through a fragment file |
| `testcase` / `testcase-driver` | nexus test, dispatched children included | the `<binary>.timings.json` sidecar `dev.py test` asks each binary for with `--timings-json`, only under `--profile` |
| `check-gate` | pre-commit gate | the `check` registry |
| `env` / `git` / `discover` / `fingerprint` / `probe` / `prereq` / `crossrefs` | in-process phase | spans around the work that spends real time without spawning a step |

That last row is the reason to reach for this at all.
MSVC environment capture, `git status`, repo fingerprinting and the per-binary `--list-tests-json` probes are charged to nothing in the step trace.
On a multi-preset `check` they add up.

Compile and link jobs are harvested by diffing the sidecars against a mark taken before each build step, so an up-to-date build contributes none and only what actually rebuilt is timed.
Emscripten presets have no launcher and fall back to the tail of `.ninja_log`, whose edge times are relative to the ninja invocation and are anchored against the step's own end.
That is slightly less exact, and the only path for WASM.

### Two timelines, laid out differently

A trace has **two processes**, because the two halves of a run are shaped differently and squashing them together reads badly.

* **`dev.py`** — everything the driver timed on its own call stack, drawn as a proper nested flame chart with one row per depth.
  This nesting is exact rather than reconstructed: dev.py is single-threaded, so a span really does contain what ran inside it.
  The top row is the invocation, with the gates, steps and phases nested underneath.
* **`jobs`** — everything that fanned out under a step: compile edges, link steps, the per-file lint, the testcases.
  These have no thread to attribute them to and overlap arbitrarily, so their rows are **reconstructed**: jobs are sorted by start and greedily packed into the fewest lanes their overlap requires.

The two are always allocated independently, so a compile edge is never pushed down a row by the step that spawned it, and either block can be collapsed in the viewer to look at the other.

Every track is **strictly ordered** in the emitted trace.
A viewer nests two slices on one track the moment they overlap by a single microsecond, drawing the second as a sub-row of the first.
One rounding artefact therefore turns a clean lane into a staircase that reads as a broken layout.
Timestamps come from a monotonic counter anchored once to the wall clock, rather than from the system clock.
Windows quantizes the latter to ~15 ms, which is coarse enough to order two sequential steps wrongly.
On top of that the exporter trims any overlap that remains, since a merged profile mixes clocks it cannot control.
Only the rendered slice is adjusted, never a recorded job, so the summary's numbers stay exact.

`--profile-lanes global` (the default) packs the fan-out into one pool.
`--profile-lanes per-type` gives each fanned-out job type its own pool and its own track — worth it once one kind of work is what you are chasing.

A slow test run is the case it was made for:

```bash
uv run dev.py test --profile .tmp/dev-profile/test.json --profile-type chrome-tracing --profile-lanes per-type
```

Every test becomes a `testcase` slice under its binary's `test` step, so the question "which test is this binary waiting on" reads straight off the timeline.
A test that dispatched children through `nx::invoke_tests` is a `testcase-driver` instead, and each child is a `testcase` of its own.
The driver's slice encloses its children's, so it is filed as a container: the summary lists it under `containers` and the trace still draws both.
Overlap between fanned-out jobs never makes one a container, so this is the sidecar saying so — nexus writes `children` on such an entry.
Lanes are packed by overlap, not by thread; the thread a test ran on is in its args, and thread 1 is the main thread.
That one matters, because nexus runs `main_thread` and `exclusive()` tests one at a time and never beside the pool.
The `dev.py` process is unaffected either way, since depth is not a thing to allocate.

### Formats, and composing runs

`--profile-type jobs` (the default) writes the raw records: `name`, `type`, `start`, `end`, `extra`, plus `origin`, `leaf` and the allocated `lane` for convenience.
`--profile-type chrome-tracing` converts them to Chrome Trace Event Format, which <https://ui.perfetto.dev> loads directly and `analyze_trace` reads too.

Times are **absolute epoch seconds**, so profiles from separate invocations compose without renormalizing:

```bash
uv run dev.py profiling merge .tmp/dev-profile/*.json --out .tmp/dev-profile/all.json --type chrome-tracing
```

Lanes are re-allocated over the whole merged set, and a single input is therefore also the converter — record once as `jobs`, render it as a trace whenever.

The pure half of this — containment, lane allocation, the summary arithmetic and the trace export — has its own invariant test.
These are the parts that fail quietly: a lane that double-books two overlapping jobs makes parallel work read as serial, and a container misidentified drops real work out of the leaf table.

```bash
uv run tools/dev/profile-self-test.py
```

The change-set discovery behind `--dirty-only` and `--commit` has one for the same reason — a scope that resolves to nothing reports green without having looked at a line.

```bash
uv run tools/dev/changes-self-test.py
```

## Tests (nexus)

Test executables follow the convention `<lib>-test` and are built on **nexus**, which is Catch2 v3 CLI–compatible.
[nexus' catch2-runner-compat](../../libs/base/nexus/docs/catch2-runner-compat.md) is the reference for how they are discovered, filtered and bucketed.
dev.py discovers them via the CMake File API, runs each with the optional name filter, and synthesizes a JUnit result from the process.
So a binary that **crashes before printing anything** is still recorded as a failure, on its non-zero exit; `--mirror-test-output` shows whatever it printed before dying.

Never run a test binary directly — always go through `dev.py test`, so discovery, capture, and result recording stay consistent.

A run ends with one row per binary, longest first: its wall time, its test count, and what it cost the machine.
That cost is average CPU load, cores kept busy, and peak resident memory, as nexus measured them around its tests.
A binary with a long wall time and a low load is spending that time serialized, which is usually the thing to fix.
`serial` says how much of that is declared: the share of wall time spent in tests that ran alone, plus the largest exclusion group, which `group` names.
Alone means `exclusive()`, or any phase but the shared one, since phases run one after another.
A group is a tag, or `main_thread` for synchronous bodies sharing the run thread; groups run beside each other, so only the largest counts.
A low load under a low `serial` is waiting on something no test declared.
`check` prints its per-preset timing lines instead.

`uv run dev.py test --thorough` runs every test at full strength: a test reads it through `nx::is_thorough()` and raises what its default run narrows, such as a fuzz's seed count.
A test marked `thorough_only` runs only then, and the per-binary timeout grows tenfold to 600 s unless `--timeout` is given.
`uv run dev.py test --smoke` is the other direction: a heavy test narrows to its smallest case under `nx::is_smoke()`, and `check --all-presets` runs every preset but its default one so.
[nexus' test-runtime](../../libs/base/nexus/docs/test-runtime.md) is the concept.
`uv run dev.py test --known-issues` runs the tests a known driver bug would skip, so a pass says its [bugs-external](../bugs-external/_index.md) entry may retire.

`uv run dev.py test "<filter>" --sample` profiles what it runs.
Each binary samples its threads until the run ends and prints where the busy time went, by self and by total, keeping the recording as `<binary>.ccrec` beside it.
The table is symbolized at exit, seconds per few thousand distinct addresses, so pair it with a filter; [profiling](../../libs/base/clean-core/docs/profiling.md#sampling) has the rest.

`uv run dev.py test "<filter>" --rec` keeps the instrumented scopes alone, with no sampling: every scope, stat and log, as `<binary>.ccrec` beside the binary.
dev.py prints where each went and how large it is; the `analyzing-recordings` skill reads one.
Without `--rec`, every binary still keeps the run at a coarse resolution: `run-logs/<binary>.ccrec`, compressed, about a megabyte at most.
dev.py asks for it through `NX_LOG_REC_DIR`, so a run through the build server writes one too.
[nexus' recording doc](../../libs/base/nexus/docs/recording.md#the-whole-runs-recording-kept-with-the-logs) has what it keeps.
`--stop-after SECS` bounds a run by time: once a binary has run that long, every test it has not started is skipped, saying why, so a slow binary still yields a recording of known length.

## Examples (`example`)

Example executables follow the convention `<lib>-<name>-example` and are built on nexus like the tests, but in the `example` bucket: every build compiles them and no sweep ever runs one.
[examples.md](examples.md) is the concept — what an example is for, how to declare one, and where it lives.

```bash
uv run dev.py example                     # list every example, grouped by binary
uv run dev.py example clean-core/vector   # build, resolve and run exactly one
```

Each example runs in its own source directory, so a relative path in one resolves next to the example rather than next to wherever `dev.py` was invoked.

Resolution is a **name** lookup across binaries, not a target lookup: every `*-example` target is built, then probed with nexus' `--list-tests-json - --examples`.
An exact name wins; otherwise a case-insensitive substring must select exactly one, and anything else is an error naming the candidates.
`--target` narrows which binaries are probed, and the match never does.
Listings are cached under `build/<preset>/example-listings.json` and revalidated by mtime and size, so only a rebuilt binary is re-probed.

There is deliberately no `--all`: running the whole corpus would open every window it has.

## Running a non-test executable (`run`)

`dev.py run <target> [args…]` is the counterpart for everything that is *not* a test: shaped-linter, instruction-tracer, a sample.
It builds the target first, resolves its artifact for the preset, and runs it with the program's output mirrored live.
**Its exit code is propagated verbatim**, so a tool's non-zero "I found something" reaches the caller intact.

```bash
uv run dev.py run shaped-linter --fix path/to/file.cc
uv run dev.py run shaped-linter --preset release-clang path/to/file.cc   # any preset
uv run dev.py run instruction-tracer -- --help                          # `--` for a colliding flag
```

Reach for it instead of hand-writing `build/<preset>/tools/…/foo.exe`: that path hard-codes one preset and happily runs a stale binary when the build is behind.

Everything dev.py does not recognize is forwarded to the program, so `--fix` lands on the tool while `--preset` still binds to dev.py.
A program flag that collides with one of dev.py's own needs the `--` separator.
`--quiet` captures the output to the step log instead of mirroring it.
`--timeout SECS` bounds a program that might hang; it defaults to `0`, meaning no limit — unlike `test --timeout`, which defaults to 60.

**A run leaves what a test run leaves.**
A nexus program records itself into `build/<preset>/run-logs/<program>.ccrec`, and a crash writes its report, minidump and recording into the crash folder.
`NX_LOG_REC_DIR` and `NX_CRASH_DIR` set by the caller win.
A failed run prints its opaque sites resolved, as `test` does ([Failure sites](#failure-sites)).
It keeps its logs and its recording in `build/<preset>/crashes/<program>-<date>-<time>-failed`, since the next run overwrites them.

`run` **refuses `*-test` targets** and points at `dev.py test` — bypassing discovery and result recording is exactly what the rule above forbids.
It refuses `*-example` targets the same way, pointing at `dev.py example`, which resolves an example name across every example binary rather than making you find the one that holds it.

## External dependencies (`deps`)

`dev.py deps` reports what we pin under `extern/` and collects the licenses we ship.
[dependencies.md](dependencies.md) is the full guide, including the manifest schema and the bump workflow.

```bash
uv run dev.py deps list              # every dependency, its pin, and what upstream offers now
uv run dev.py deps list --offline    # manifests and installed pins only, no network
uv run dev.py deps licenses          # regenerate docs/licenses/
uv run dev.py deps licenses --check  # verify without writing; what `check` runs
```

Each dependency's pin lives in its own `extern/<dep>/dependency.yml`, which is what the vendor and fetch scripts read too.
`list` reaches the network by default and caches for a day, so it stays out of `check`; `licenses --check` reaches none, so it is a gate.

Worth knowing about `list`: its second block reports each fetched dependency as **current**, **stale** or **not fetched**.
A `.install/` at the wrong pin is otherwise invisible, and is the thing that makes a build quietly use a version nobody chose.

## Companion repositories (`companions`)

A companion is a repository of our own that most people never need, so it is neither a submodule nor a dependency: a corpus, a large data set.
`dev.py companions` clones one into a gitignored path inside this tree, where nothing records which commit it is at.
The `COMPANIONS` table in [dev.py](../../dev.py) declares them.

```bash
uv run dev.py companions list                   # every companion, its path, and where its clone stands
uv run dev.py companions init shader-rosetta    # clone it on its branch
uv run dev.py companions sync                   # fast-forward every cloned one to its branch head
```

- **The clone is an ordinary repository.** Commit and push in it with plain git; this repository's status never shows it.
- **`sync` moves it by a fast-forward only**, under the rules of `submodules sync --tip`: uncommitted changes, another branch or unpushed commits are reported and left alone.
- **Code that reads a companion must run without it**, saying how to clone it rather than failing, since most checkouts will not have one.
- `init --url <https-url>` clones over https where no SSH key is set up.

Its path sits under a directory named `extern/`, which keeps clang-format and shaped-linter out of it: the companion keeps its own rules.

## Sanitizers

Two families, and they cannot be combined: **`sanitize-*`** is AddressSanitizer + UndefinedBehaviorSanitizer, **`sanitize-thread-*`** is ThreadSanitizer.
Both are wired through one `SANITIZE` cache variable in the root [CMakeLists.txt](../../CMakeLists.txt).

```bash
uv run dev.py test --preset sanitize-linux-clang      # ASan + UBSan, Linux
uv run dev.py test --preset sanitize-macos-arm-llvm   # ASan + UBSan, macOS
uv run dev.py test --preset sanitize-clang            # ASan + UBSan, Windows (see caveat)
uv run dev.py test --preset sanitize-thread-linux-clang    # TSan, Linux
uv run dev.py test --preset sanitize-thread-macos-arm-llvm # TSan, macOS
```

On **Linux and macOS** the clang driver links the sanitizer runtime itself, and these presets are part of the `check` test gate.
On **Windows (clang-cl)** the build links the dynamic ASan runtime manually, with CMake driving `lld-link` directly and bypassing the driver.
dev.py then puts that runtime on `PATH` when launching the binaries.
But **clang-cl's ASan is broken with C++ exceptions**: any `throw`/`catch` faults during exception dispatch, a toolchain bug reproducible with a two-line program.
Since nexus catches test exceptions, the suite can never be green under ASan on Windows, so `sanitize-clang` is **excluded from the `check` gate** there.
It stays available for manually ASan-checking exception-free code paths.

Two things these presets change beyond turning the sanitizers on, both worth knowing before you read a report.

**The allocator is different.** They set `SC_MIMALLOC=OFF`, so `cc::default_memory_resource` is `cc::system_memory_resource`.
Every allocation then goes through the global `operator new`, which is what these tools actually intercept.
Without that, LeakSanitizer never scans mimalloc memory and reports anything owned only by a `cc::` container as a direct leak.
The cost is that allocation behaviour is not what the other presets do — in-place resize always declines — so a bug that only reproduces here may be the allocator rather than the code.
[platforms.md](../platforms.md#default-allocator-sc_mimalloc) owns the knob, and it is independent of `SANITIZE`: sanitizing a mimalloc build stays available for when mimalloc itself is the suspect.

**Vendored code is excluded.** [tools/cmake/sanitizer-ignorelist.txt.in](../../tools/cmake/sanitizer-ignorelist.txt.in) suppresses findings attributed to this repository's own `extern/`.
It is anchored to the repository root, so shaped-core stays instrumented when a consumer checks it out under its own `extern/`.
We cannot fix those without diverging from upstream, and a finding nobody will ever act on trains the reader to scroll past the next one.
Only attribution is suppressed: our own code stays fully instrumented, including the calls it makes into those libraries.
The flag is not wired for clang-cl, so the Windows sanitize preset still reports them.

### ThreadSanitizer (`sanitize-thread-*`)

`SANITIZE=thread`, and **RelWithDebInfo rather than Debug** — the one place this family's shape differs from the ASan one.
TSan already costs 5-15x, an unoptimized build compounds it, and optimized-with-symbols is what the tool is tuned for.
`CC_ASSERT` is therefore on here too.

**Part of the `check` gate on Linux only**, and nowhere else.
It is a separate full build of the repo at 5-15x test time, so one platform carrying it on every check is the trade.
That is enough to stop the preset rotting between manual runs, without paying for it three times.
The macOS preset works and is run by hand; there is no CI leg for either.

Four things to know before reading a report.

**TSan models no fence at all.**
`cc::atomic_thread_fence` is a no-op to the tool.
So a release fence paired with a relaxed store — correct by the memory model, and what the chase-lev deque used to do — reads as a missing edge and reports as a race.
Publication therefore carries its ordering on the store, not on a separate fence, wherever TSan has to be able to check it.

**Uninstrumented libraries report as races.**
Their atomics look like plain memory, so their internal handoffs surface as findings nobody can act on.
[tools/cmake/tsan-suppressions.txt](../../tools/cmake/tsan-suppressions.txt) is the runtime list, applied by dev.py on every test run, and each entry says which module and why.
It is the counterpart of `lsan-suppressions.txt` beside it; the compile-time `sanitizer-ignorelist.txt` cannot help here, because a prebuilt `.so` was never compiled by us.

**A stack walk is not the source's.**
TSan starts threads through a trampoline the walker cannot get past, and rewrites every access, so `cc::capture_stack` reports frames that are correct but not the ones the code suggests.
`CC_HAS_THREAD_SANITIZER` exists for exactly that, and for nothing else — it is not a way to skip a test that is merely slow under the tool.

**On macOS the TSan preset links the system libc++, not Homebrew's.**
The runtime intercepts only the system `libc++abi`, so a binary bound to Homebrew's never shows it `__cxa_guard_release`.
Every first use of a function-local static then reports as a race, though the guard serializes it.
So `macos-arm-llvm-sanitize-thread` clears the base preset's `-lc++abi` link flags, and builds against the newer headers but links what the OS ships.

## Useful flags

- `--mirror-output` / `--verbose` — global (before the subcommand); stream child output / be chatty.
- `--mirror-test-output` — global; stream only the test binaries live, staying quiet through configure and build.
  The usual choice when you want a binary's own output, such as a benchmark table, without the build wall.
- `--progress` / `--no-progress` — global; force or disable the live progress region.
  The default auto-detects: on when stdout and stderr are both a terminal, off when either is piped or redirected, when `TERM=dumb`, or when a CI environment variable is set.
  `SC_DEV_UI=0` / `1` overrides the detection, and an explicit flag overrides that.
  It is **independent of the color flags**: `--plain` and `NO_COLOR` say how to render, not whether to, so a monochrome region is still available.
  Mirroring wins per step — a mirrored step owns the screen and opens no row, while the steps around it still get theirs.
- `--colored` / `--plain` — global; force or disable colored output.
  The default auto-detects: colored when stdout and stderr are both a terminal, plain when either is piped, such as a run driven by an agent.
  In auto mode the `NO_COLOR` / `FORCE_COLOR` environment conventions are also honored.
- `--no-configure`, `--no-build` — skip the automatic steps.
- `--keep-going` / `-k` (on `build`) — ninja `-k 0`: keep going after a failure, so one run surfaces every independent error instead of stopping at the first.
- `--diag-archive FILE` (on `build`) — zip the build's diagnostic sidecars, **even when the build failed**.
  `build_diag` reads the archive directly, so this pairs with `--keep-going` to turn one red build into one artifact — which is what CI does.
- `--timeout SECS` (on `test`) — per-binary timeout, default 60, or 600 under `--thorough`; `0` disables.
  A binary whose cost the machine sets rather than the code declares a longer one, `sc_nexus_binary(... TIMEOUT <secs>)`, and the default rises to it.
  A `--timeout` given here holds for every binary instead.
  The dx12 GPU test binaries declare 180 s on Windows, since on a GPU-less host WARP compiles each of their shaders single-threaded.
  A binary that exceeds it is killed and reported as failed — but not before it is asked where it was.
  dev.py provokes clean-core's crash handler first and gives it two seconds to write, so the step's **stderr log** holds the running test, plus a stack for every thread in the process.
  In a hang the stack you want is under `other threads`; the faulting one is dev.py's doing and says nothing.
  The log spells that out, because the report announces a fatal fault that never really happened.
  A process wedged inside a driver call may never run that handler; the nexus watchdog is the in-process net for it.
- `--watchdog SECS` (on `test`) — after SECS with no test starting or finishing, the binary reports the hung run itself and exits with code 4.
  The report names the running tests and any test that is awaiting on no thread, then outstanding tracked work, every thread's stack and open scopes, and last where the recording was written.
  It defaults to half of each binary's own timeout, so the report lands before the timeout kills the binary; `0` turns it off, and a run under a debugger never arms it.
- **Every binary with a timeout also gets a `--deadline` a little short of it** (`deadline_of` in `lib/pipeline/test.py`), through the build server as well.
  A run still making progress when it reaches it reports as a hung one does, with its own headline, and exits with code 4, before the timeout kills it.
  That is what reports a binary the build server times out, which kills it without asking the crash handler first.
- `symbolize --obj FILE [input]` — resolve a wasm stack's module offsets to functions and lines, against the build's DWARF sidecar.
  The sidecar is opt-in: [SC_WASM_DEBUG_SIDECARS](../platforms.md#wasm-debug-sidecars-sc_wasm_debug_sidecars).
- `--merged-xml-report FILE` / `--no-xml-reports` (on `test`) — merge per-binary XML into one file, or skip XML entirely.
  Per-binary XML is on by default and is what `test_diag` reads, so you usually need neither.
- `--profile FILE`, with `--profile-type` and `--profile-lanes` — record where the run's wall clock went; see [Profiling a run](#profiling-a-run).
  The only flags that bind on either side of the subcommand.

## Related

- [.claude/skills/building-and-testing/SKILL.md](../../.claude/skills/building-and-testing/SKILL.md) — the skill this doc backs.
- [examples.md](examples.md) — the `example` command's concept half: what an example is for, and how to declare one.
- [prose.md](prose.md) — `dev.py lint`'s prose half: `prose-apply`, `prose-stats`, and reworking a surface.
- [profiling.md](profiling.md) — the *other* profiling: what the CPU spent running our C++, rather than what the build spent producing it.
- [docs/coding-guidelines.md](../coding-guidelines.md) — how to write the code you're building.
