# nexus cheat sheet

Lightweight C++23 test framework, Catch2 v3 CLI–compatible so IDE test integration works out of the box.
Namespace `nx`, depends on clean-core (plus babel-data privately, for the JSON sidecars).

You almost never call `nx::` directly — you write `TEST` / `CHECK` / `SECTION` macros and run them through `dev.py`.
Headers are included by full path: `#include <nexus/...>`.
[readme.md](readme.md) is the library overview and [docs/_index.md](docs/_index.md) the documentation hub.
Coming from Catch2 or GoogleTest? [docs/migrate-from-catch2-and-googletest.md](docs/migrate-from-catch2-and-googletest.md) maps their macros onto nexus.
Format conventions for this sheet live in [docs/guides/cheat-sheets.md](../../../docs/guides/cheat-sheets.md).

---

**Recording domain:** `nexus`.
Every `CC_LOG_*` and `CC_RECORD_*` site in this library is attributed to it; see [logging](../../base/clean-core/docs/logging.md).

## Writing Tests

A test, its checks and sections, and what it may log.

### Writing a test

```cpp
#include <nexus/test.hh>                 // pulls in check, section, config

TEST("group - what it does")             // registered at static-init; name is matched by substring
{
    CHECK(1 + 2 == 3);
}

TEST("slow thing", nx::config::disabled) // trailing configs (variadic):
{ /* ... */ }                            //   nx::config::disabled  — skipped unless explicitly named
TEST("bench x", nx::config::manual)      //   nx::config::manual    — never swept automatically; run via an
{ /* prints, no CHECK */ }               //     exact name or `--manual` (may have zero CHECKs, like a benchmark)
TEST("rng", nx::config::seed(42)) { }    //   nx::config::seed(n)   — fixed RNG seed
// Multiple configs compose: TEST("x", nx::config::disabled, nx::config::seed(7)) { }

// Concurrency configs — see docs/parallel-execution.md. A run is a graph of cc::async nodes, capped by --jobs.
TEST("gpu thing", exclusive("gpu")) { }  //   exclusive(tag)  — never runs beside another holder of `tag`
TEST("mutates env", exclusive()) { }     //   exclusive()     — runs alone, after the rest of its phase
TEST("own scheduler", no_scheduler) { }  //   no_scheduler    — NO ambient scheduler at all: none bound, none
                                         //     installed. For a test standing up its own, and REQUIRED to nest
                                         //     nx::execute_tests. Touching an async without one asserts.
TEST("order matters", singlethreaded) { }//   singlethreaded  — ambient cc::singlethreaded_scheduler: every graph
                                         //     runs inline on the body's thread, in order
TEST("opens a window", main_thread) { }  //   main_thread     — body runs on the process MAIN thread (SDL wants that);
                                         //     a flag, not a mode, so it composes; runs BESIDE the shared phase (add
                                         //     exclusive() to run alone); own_pool asserts. On ASYNC_TEST: homed to
                                         //     main until the body hops away
TEST("pool shape", own_pool(2)) { }      //   own_pool(n)     — a private n-worker pool, shared per count
// Exclusion is LOCKS (cc::async_mutex per tag + a phase-wide shared lock): holders PARK, and run in arrival order
// under -jN — only -j1 keeps schedule order. Tags are taken in name order, so multi-tag tests cannot deadlock.

#include <nexus/async-test.hh>           // separate header: TEST pays nothing for the async templates
ASYNC_TEST("cache - resolves a miss")    // a TEST whose body is a coroutine; nexus awaits the body
{                                        //   a CHECK at any depth below it still lands on THIS test
    auto const e = co_await cache.acquire_async("shader.hlsl");   // a FAILED await short-circuits + fails the test
    CHECK(e.is_compiled());              //   SECTION works as in a TEST; a graph error fails the test by name
}                                        // must be a coroutine: nothing to await? end with `co_return;`
// Every TEST ask applies (main_thread, singlethreaded, own_pool, exclusive) except no_scheduler.
// Awaiting an UNTHREADED component (actor, bcache store, io_system)? Ask for main_thread: only the main loop drives it.
// A blocking get (cc::async_blocking_get and its siblings) in a library's tests is a `blocking-wait` lint finding:
//   await instead, or allow the file by name in that library's .shaped-lint.yml where the wait is the subject.
// SKIP / REQUIRE work as in a TEST, at any depth below the body.

// Buckets: every test is in one bucket — normal (default), manual, pgo_benchmark, benchmark, or example. A sweep selects
// one bucket; `disabled` is orthogonal and can apply to any. Exact-naming a test runs it regardless of bucket; a
// substring filter never leaves the swept bucket (`test "bench"` won't drag in manual tests — use --manual).
```

### Checks

```cpp
#include <nexus/tests/check.hh>          // (already included via <nexus/test.hh>)

// soft — failure is recorded, the test keeps running:
CHECK(expr);                             // bool expr OR a comparison (lhs/rhs auto-captured on failure)
CHECK(a == b);  CHECK(x < y);            // operators: ==  !=  <  <=  >  >=
CHECK_THROWS(expr);                      // passes if expr throws anything
CHECK_THROWS_AS(expr, ExceptionType);    // passes if expr throws that type (or a subclass)
CHECK_ASSERTS(expr);                     // passes if expr trips a CC_ASSERT
SUCCEED();  SUCCEED("msg");              // unconditional soft pass

// hard — failure aborts the current test:
REQUIRE(expr);
REQUIRE_THROWS(expr);  REQUIRE_THROWS_AS(expr, ExceptionType);  REQUIRE_ASSERTS(expr);
auto v = REQUIRED_VALUE(expr);           // REQUIRE a cc::result/cc::optional holds a value, then evaluate to it
                                         // returns BY VALUE (moves out of an rvalue), so move-only payloads work
FAIL();  FAIL("msg");                    // unconditional hard fail
SKIP();  SKIP("not implemented yet");    // skip the test (a pass, but named by reason in the summary and JUnit's <skipped>)
```

### Checks off the test's own thread

```cpp
#include <nexus/tests/thread_scope.hh>

\ A check inside a cc::async frame is attributed automatically — the graph carries which test it belongs to.
CHECK(x);                                  \ on a pool worker: counted against the test that scheduled the node

\ A thread you start yourself carries nothing, so wrap its work:
auto t = cc::native_thread::start(nx::attributed_to_current_test([&] { CHECK(worker_saw_it); }));
auto captured = nx::capture_current_test(); \ for a thread already running: capture here, install there
nx::test_thread_scope const s(captured);    \ ... on that thread
```

- **An unattributable check FAILS THE RUN**, passing or not — it is printed where it happens and reported as `N check(s) ran outside any test context`.
  A check that proved nothing must not look like a pass.
- **Off the test's own thread, `REQUIRE`/`SKIP` abort only where a throw can land.**
  Inside an async frame it terminates that node (cc::async turns it into the node's error); on a bare thread it degrades to a recorded failure.
- **In a `TEST`, `SECTION` is the test thread's alone** — the body is replayed once per section path, which only that thread does.
  Opening one elsewhere is a recorded failure.
- **In an `ASYNC_TEST`, open sections from the body or from work it awaits one at a time** — each pass gets a fresh coroutine.
  Sections from concurrently running strands that close out of order fail the test by name.
- **Every check reported during a pass lands on that pass's section**, whichever thread or worker reported it.
- **Leaving async work running past the end of a section fails that section and ends the test**, by name: it would otherwise report into whatever runs next.

### Chaining diagnostics (on the check_handle)

```cpp
CHECK(result == expected)
    .context("during parse phase")       // context line shown on failure
    .note("expected the cached value")   // descriptive note
    .dump("result", result)              // labeled value dump (uses cc::to_debug_string)
    .dump(expected);                     // unlabeled dump
```

### Sections (nested test paths)

```cpp
#include <nexus/tests/section.hh>        // (already included via <nexus/test.hh>)

TEST("string ops")
{
    SECTION("upper")                     // body runs in its own path; nest freely
    {
        CHECK(to_upper("hi") == "HI");
        SECTION("idempotent") { /* ... */ }
    }
    SECTION("iter {}", i)                // cc::format-style args allowed in the name
    { /* ... */ }
}
```

### Recording — what did this test record?

```cpp
#include <nexus/rec.hh>
TEST("x", nx::config::recorded)      // OPT IN — bucketing is per test and paid per test
{
    auto rec = nx::test_recording(); // the running test's bucket, found via the ambient chain
    rec.sync();                      // -> recording, ONLY the new events; the sole blocking call here
    rec.all();                       // -> recording, everything synced so far — the full cc::rec query API
    rec.is_attached();               // false without nx::config::recorded, and under --no-recording
}
TEST("y", nx::config::exclusive(), nx::config::owns_recorder)  // this test drives cc::rec::initialize itself
```

- **`sync()` drains the recorder under a process-wide mutex** — a few per test is nothing, one per check in a loop is not.
- Every `nx::run` installs the console logger, so `CC_LOG_*` prints from tests and examples with zero source changes.
- Every `nx::run` caps its process at 30 GB (`SC_DEV_MEMORY_PROCESS_GB`, 0 for none), as dev.py caps what it starts; a tool with its own `main` calls `nx::install_memory_cap()`.
- A **failing** test's recording is written next to the JUnit XML at the end of the run; a passing one's is dropped.
- Opting in is what keeps it free: bucketing EVERY test costs the worst binary in this repo 31%, the handful that ask ~0%.
- `--record` buckets EVERY test and dumps each failing one — a debug flag, normally with a filter, retention unbounded.
- `--no-recording` turns the run's recorder off entirely (console logger and dumps included), and wins over `--record`.
- `--sample <file>` profiles the run: samples the recorder's threads, prints where the busy time went, keeps the `.ccrec` — `dev.py test --sample`.

[docs/recording.md](docs/recording.md) has the mechanism and the measurements.

### The log rule — a passing test logs no undeclared warning or error

```cpp
// in scope via <nexus/test.hh>; each call declares for the CURRENT section pass, and may follow the line it covers
nx::expect_warning("ring of * bytes did not fit");         // must appear at least once; absent fails the test
nx::expect_error("refusing connection", nx::exactly(1));   // exactly n; nx::log_expectation{.domain, .at_least, .at_most}
nx::allow_warnings("in-flight stream", "my-lib");          // may appear, any count; domain optional, matched exactly
nx::allow_errors("peer reset");
TEST("stress", nx::config::allow_logs(cc::rec::level::warning))  // the whole test waives that level and below
NX_ALLOW_LOGS(cc::rec::level::warning, "sg.dx12", "clear value");  // every test in the binary; "" domain for any
NX_ALLOW_LOGS(cc::rec::level::warning, "sg.dx12", patterns);        // ... or each of a cc::span<cc::string_view const>; in a .cc, never a header
```

- A pattern is a text glob matched **anywhere** in the message (`/` ordinary), so a pasted console line matches itself.
- `expect_*` / `allow_*` match their level **exactly**; `allow_logs` and `NX_ALLOW_LOGS` cover their level **and below**.
- A declaration inside a `SECTION` does not cover its sibling; one above the sections covers every pass.
- Judged once at the end of `execute_tests`, after one flush — the console **withholds** a test's warnings until then.
- A warning or error under **no test** fails the run; no per-test declaration reaches it, but `NX_ALLOW_LOGS` does, since it is scoped to the binary.
  The `nexus` domain never counts.
- `owns_recorder` tests and `--no-recording` runs are outside the rule.

[docs/log-rule.md](docs/log-rule.md) has the scope, the timing and the console behavior.

## Generated Cases

Tests over many inputs: parametrized, fuzzed, seeded.

### Invocable tests (parametrized / data-driven / generator)

```cpp
// An INVOCABLE_TEST takes arguments and is INERT (a sweep never runs it). params are a parenthesized macro
// arg; the body follows with NO trailing ';'. Trailing config items compose as with TEST.
INVOCABLE_TEST("mesh - decimate", (mesh_case const& c), nx::config::seed(3))
{ CHECK(decimate(c).is_manifold()); }

// A driver produces data and invokes it. nx::invoke_tests(name, args...) runs EVERY INVOCABLE_TEST whose
// decayed argument signature matches args..., each as an addressable child under section `name`. Leave the
// template arg to deduce by default.
TEST("sg backend - vulkan")
{
    auto ctx = sg::make_context(sg::backend::vulkan);   // expensive setup happens ONCE
    nx::invoke_tests("vulkan", ctx);                     // every sg test, reusing the one context
}
```

- **Addressable iteration, not sections**: the driver body runs once, and each match is driven to completion internally.
  Don't mix a top-level `invoke_tests` with sibling `SECTION`s — they would replay the driver.
- **Matching is coarse** — decayed signature, `T` == `T const&` — so every `INVOCABLE_TEST(int)` matches any `invoke_tests` of an `int`.
  Use a unique key type: `sg::context_handle`, a `case` struct, a tag.
- **Params must be by value or `const&`** — a mutable lvalue ref is a compile error, since args are shared inputs.
- **Address one instance**: `dev.py test "<driver>" -c <invoke-name> -c <test-name> [-c <section>...]`, one `-c` per path segment.
  `dev.py test` forwards everything after the name to the binary.
- **Run an instance by name**: an `NX_TEST_SETUP(nx::setup& s)` block defines *aliases*.
  `s.define_alias(name, {alias_fragment{driver, section_path}, ...})` binds a name to driver+scope, so `dev.py test "<test-name>"` runs it, one scoped run per fragment.
  `s.invocables_with<Args...>()` / `find_test(name)` help build them.
  Aliases never double-run: a full sweep ignores them, and a fragment whose driver is already name-selected is dropped.
- **A disabled invocable is parked**: its driver skips it unless it is named exactly, or disabled tests run too.
- **Orphan check**: in a full unfiltered normal run, an enabled `INVOCABLE_TEST` that no driver invoked fails the run.
  One an alias can reach is exempt, so a deliberately `disabled` driver parks its invocables (runnable by name) rather than orphaning them.
- Args are boxed by (decayed) value, so prefer cheap-to-copy / handle types.
- **Scheduling asks on a child are the driver's to hold**: a child runs in its driver's slot.
  So `exclusive(tag)`, `main_thread` or a scheduler mode on an `INVOCABLE_TEST` asserts at dispatch unless the scheduled test holds the same.
  `exclusive()` on the driver covers every tag.
- Type-parametrized (templated) tests are not implemented; [docs/invocable-tests.md](docs/invocable-tests.md) has the full mechanism and the planned shape.

```cpp
#include <nexus/async-test.hh>
ASYNC_INVOCABLE_TEST("sg stream - settles", (sg::context_handle const& h))   // coroutine body; same matching key
{ co_await h->stream.bytes_to_buffer(buf, data).completion(); CHECK(true); }

ASYNC_TEST("sg dx12 backend")                        // only an ASYNC body can await an invocation
{
    auto const r = co_await nx::async_invoke_tests_in_sequence("dx12", ctx);  // one child at a time, match order
    co_await nx::async_invoke_tests_in_parallel("dx12", {.max_concurrent = 4}, ctx);   // fan-out; serial under -j1
    co_await nx::async_invoke_tests_in_sequence("webgpu", {.inherit_home = true}, ctx); // children on the DRIVER's home
    // ^ nx::invocation_options {max_concurrent, inherit_home, after_each, finish_each}. inherit_home is OFF by default and for a thread-BOUND
    //   subject only (a webgpu device): it homes each child BODY where the driver is homed, and nothing else — the
    //   child's helper coroutines go to compute as any homed body's do. The driver must be homed — main_thread does it.
    //   A child's own main_thread still wins.
    //   after_each: a cc::unique_function<cc::shared_async<cc::unit>()> a SEQUENCE awaits after every child; ignored in parallel.
    //   For a subject the children share, e.g. a GPU context sweeping the epochs a test left in flight.
    //   after_each runs in the DRIVER's context, so what it logs or checks is the driver's.
    //   finish_each: the same type, awaited as each child's LAST step INSIDE the child (sequence and parallel, sync children
    //   block on it), after a failed or skipped body too: what it logs is billed to that child.
    //   For a subject that reports late, e.g. sg's ctx.diagnostics_settled(), so a shader's failed assert fails its own test.
}
```

- **The sync `nx::invoke_tests` asserts if its MATCHED set (before `-c`) holds an async invocable.**
- **An async invocation arranges a child's asks**: `main_thread` runs it on main; its `exclusive(tag)`s are taken from the phase.
  **Never both**: a tagged child under a chain already holding a tag is refused.
  `exclusive()` needs an `exclusive()` driver and is refused `in_parallel`; scheduler modes must match the driver's.
- Boxed arguments outlive every child, so `T const&` parameters are safe across a suspend.

### Fuzz testing (`nx::fuzz`)

API-sequence fuzzing: declare typed *operations*, seed *values* and *invariants*, and the engine composes random type-correct programs.
It finds a failure, shrinks it, and prints copy-pasteable regression code.
[docs/fuzz-testing.md](docs/fuzz-testing.md) is the full mechanism, including the shared-state trap.

```cpp
#include <nexus/fuzz/fuzz.hh>

TEST("add1 never reaches 7")                 // ordinary TEST: build setup once, drive it from SECTIONs
{
    auto test = nx::fuzz::test::create();
    test->add_value("3", 3);                 // seed value (copyable); produced on demand
    test->add_op("add1", [](int a){ return a + 1; });   // operation: any callable, args sourced from slots
    test->add_invariant("is-not-7", [](int i){ return i != 7; }); // checked after each int is produced/mutated

    SECTION("fuzz") { CHECK(test->execute_fuzz_test()); }          // generate + shrink + print a reproducer
    SECTION("regression") { /* paste the emitted SECTION body here */ }
}

// builder (chainable):   ->execute_at_least(n) / ->execute_at_most(n) / ->execute_once()
//                        ->when(pred)   // precondition: nullary, single-arg (per matching input), or exact-arity
// invariant flavors:     return bool (must be true)  OR  return void and CHECK(...) inside
// rng-driven ops:        add_op("gen", [](cc::random& r){ return r.uniform(0,10); });  // seeded + replayable

// eval (what emitted regression SECTIONs call; chain results to mutate/feed forward):
test->eval_op_to<int>("add1", 41);          // == 42  (also eval_op -> typed_value, eval_op_bool -> bool)
auto res = test->execute_fuzzer(seed);      // one deterministic run; res.failing_run on a finding
auto min = res.failing_run.value().minimize(rng);   // shrink; min.emit_regression("test", dialect)
```

Async ops — an op returning `cc::shared_async<T>` is awaited, one step at a time, and `T` is what reaches the slot:

```cpp
#include <nexus/async-test.hh>
#include <nexus/fuzz/async.hh>                // needed wherever an async op is registered

ASYNC_TEST("cache survives random sequences")
{
    auto test = nx::fuzz::test::create();
    test->add_op("mk", [] { return cache(); });                                          // sync, mixed freely
    test->add_op("load", [](cache& c) -> cc::shared_async<entry> { co_return co_await c.load("a"); });
    test->add_op("flush", [](cache& c) -> cc::shared_async<cc::unit> { co_await c.flush(); });   // async void
    test->set_inherit_home(true);             // run every op where this body is homed (a thread-bound device)

    SECTION("fuzz") { CHECK(co_await test->execute_fuzz_test_async()); }
    SECTION("regression") { auto e1 = co_await test->eval_op_async("load", c0); /* ... */ }
}
// execute_fuzz_test() on a test holding ANY async op is a setup error naming them; the awaited entry runs any mix
// an async op's CHECKs count for its step from any thread — AND so does anything else reporting for the test meanwhile
// the engine TAKES the value out of the op's node; keep a pending handle in a slot by wrapping it in your own struct
// async invariants work (-> cc::shared_async<bool>); async preconditions and seed values do not compile
```

### The run seed (`nx::test_seed`)

```cpp
auto rng = nx::test_random();            // cc::random seeded from this test's seed: run seed + test NAME
u64 s = nx::test_seed();                 // pinned by nx::config::seed(n); 0 outside a test
```

- **A real run shuffles** the schedule and every invocation's children, by a clock seed it PRINTS first;
  `--seed N` (or `dev.py test --seed N`) reproduces the order and every test seed at once.
- Name-derived, so a filtered re-run of one test gets the seed it had in the full run; a child derives from its driver.
- Fuzz tests draw their seeds from the test seed.
- A hand-built config does not shuffle.

## Running & Environment

How a run is selected, and what a test may ask of it.

### Running tests

```bash
# NEVER run the *-test binary directly — always go through the repo driver:
uv run dev.py test "group - what"        # auto-build + run matching test(s); substring match, comma-OR (`\,` is a literal comma)
uv run dev.py test vector-test.cc        # matching no name, the filter is retried as a glob over the tests' source files
uv run dev.py test "libs/base/**/tests/memory/*"   # …so a path or a directory selects everything declared under it
uv run dev.py test                       # build + run the whole suite
# Diagnose a failure with the repo_tools MCP `test_diag` (dev.py prints the exact selector).
```

```cpp
#include <nexus/run.hh>                  // test main is just: int main(int c, char** v){ return nx::run(c, v); }
// The runner's own CLI is declared with nx::args, so `<binary> --help` lists every flag below.
// Catch2-compatible (for IDEs/tooling, not daily use): --list-tests, --reporter xml,
// --junit-xml <file>, -c <section>. See docs/catch2-runner-compat.md.
// --test-args "<line>", or everything after a bare --, is a command line for the SELECTED TEST itself,
//   readable from its body through nx::test_args(). Replaces whatever nx::config::args declared.
// Bucket / perf CLI: --manual (sweep manual bucket), --pgo-benchmarks (sweep pgo-benchmark bucket),
// --benchmarks (sweep benchmark bucket), --examples (sweep example bucket).
// --pgo-json <file> (recorded-metric sidecar), --benchmark-json <file> (full results + every sample),
// --timings-json <file> (every test's wall-clock interval and thread; `dev.py test --profile` draws one slice per test),
//   --rec <file> (a .ccrec of the whole run), --benchmark-verbose, --benchmark-pin.
// --jobs N / -j N / -jN : cap on tests running at once; 0 means hardware concurrency, and IS THE DEFAULT.
//   -j1 runs them one at a time in schedule order, exclusive() after the rest of each phase, rather than on a pool of one — the reproducible-debugging
//   mode: a -jN failure that survives -j1 is a test bug, one that vanishes is a concurrency bug.
//   Ignored on wasm (a host event loop): that run is stepped and SERIAL, own_pool included.
//   See docs/parallel-execution.md.
// --match-files / --match-names : pin how the filters are read, instead of names-then-files. A file match is
//   still just a filter, so the disabled and bucket gates hold — only an exact test NAME opens those.
// --shard K/N (or `dev.py test --shard K/N`) : run only shard K of N, 0-based. A test's shard is a hash of its name,
//   the same on every run. A driver an alias names (a backend's context) runs in every shard and shards its children
//   instead, so the shards partition the leaves — what bisecting a flake across a suite takes.
// --list-tests-json <file|-> : print a JSON listing of every test (name, file:line, bucket, enabled, seed,
//   filter_matches, eligible) plus an "aliases" array, the resolved config (filters, filter_mode, selected_bucket,
//   allow_cross_bucket_naming, run_disabled_tests) and eligible_count / eligible_alias_count, under the rest of
//   the args, then exit 0. Used by `dev.py test` to pre-select binaries. "-" means stdout.
// --list-hw-counters : print the hardware counters this machine can read, then exit 0; `dev.py profiling counters`.
// On Windows every sc_nexus_binary runs in the UTF-8 code page (a manifest), so a test name outside ASCII matches.
```

### Command-line arguments (`nx::args`)

```cpp
#include <nexus/args/args.hh>

auto jobs = 4;                                   // the variable's initializer IS the default
auto files = cc::vector<cc::string>();

auto args = nx::args({.name = "mytool", .description = "does the thing", .version = "0.1"});
args.arg({"j", "jobs"}, jobs, {.desc = "how many at once"});   // names braced; 1 char = short
args.arg({"v", "verbose"}, verbose, "print more");             // the description-only overload
args.positional("FILES", files, {.desc = "inputs", .min_count = 1});

if (auto const r = args.parse(argc, argv); r.should_exit())    // --help is neither success nor failure
    return r.exit_code();                                      // 0 for help/version, 1 for a usage error
```

```cpp
// Binding:   T& (scalar, last wins) · cc::vector<T>& (accumulates) · .count(...) for -vvv · .action(...)
// Options:   .desc .help .metavar .group .env .default_text .required .negatable .hidden .deprecated
//            .make_default .validate .min_count .max_count .complete
// Builder:   .group(t) (mode setter) .section(t,x) .example(c,d) .document_env(n,d) .rest(v)
//            .allow_unknown(v[, takes_value]) .stop_at_first_positional() .enable_response_files()
//            .no_auto_print() .exact_long_names() .usage_exit_code(n) .full_help_on_error()
//            .validate_setup() — NOT const: checking a default_command means declaring it
// Commands:  .command({"build","b"}, desc, declare_fn)   // declared LAZILY, only when needed
//            .delegate(names, desc, fn)  .global()  .default_command(n)
//            args.selected_command() / .command_path() / .is_command("remote add")
//   default_command gets the tokens THIS level could not account for, and sees the root's options too;
//   a name claimed by both the root and the default command is a setup error.
// Validate:  nx::arg::in_range(lo,hi) at_least at_most one_of non_empty satisfies(desc,pred), composed with &&
//            args.mutually_exclusive({...}) .at_least_one_of({...}) .requires_all(n,{...}) .require(desc,pred)
// Struct:    static void T::declare_args(nx::args_builder&, T&)   -> nx::parse_args<T>(argc, argv)
//            or specialize nx::custom::args_trait<T> to adapt a type you cannot change (checked FIRST)
// Values:    specialize nx::custom::arg_value_trait<T>: parse(sv, T&, cc::string& err), type_name(), values()
// Rendering: args.help_text({.color=false, .width=100}) / .short_help_text() / .usage_line()
//            r.diagnostic_text()  — width and colour are parameters, never sniffed, so goldens are stable
```

```cpp
#include <nexus/args/ambient.hh>          // light: no parser comes with it
nx::test_args();                          // the running test's declared args; empty if it declared none
nx::process_args();                       // the process's own — no fallback between the two, ask by name
nx::program_name();                       // basename of argv[0], no directory, no .exe / .js
nx::has_arg("--trace") / nx::get_arg<int>("budget")   // DEBUG only, over PROCESS args: guesses, never fails
```

```cpp
// A test or example can be given its own command line, which is what makes an EXAMPLE self-demonstrating:
EXAMPLE("mytool/build", nx::config::args("--jobs 8 --verbose")) { /* nx::test_args() */ }
// Override per run: dev.py example mytool/build --test-args "--jobs 1"   (REPLACES the declared line)
// A test that declared nothing sees an empty nx::test_args(), never the process's.
```

```bash
mytool --completion bash    # also zsh, fish, powershell — generated from the same declaration
                            # completes option names, command names and a type's values(); .complete overrides
mytool @response.rsp        # after .enable_response_files(); @@x is a literal @x
```

Gotchas: `-j=8` is rejected for short options (`-j8` or `-j 8`); a bool takes a value only as `--flag=x`;
`--` with no `.rest(...)` declared is an error rather than a silent drop; there is no abbreviation, only did-you-mean.
`.env` is held to `.validate` like a typed value is, and a bound `in_range` the argument's type cannot hold asserts at declaration.
[docs/args.md](docs/args.md) is the full reference and carries the grammar as a spec.

### Thorough runs (`nx::is_thorough`)

```cpp
if (!nx::is_thorough())                  // false by default; true under --thorough / `dev.py test --thorough`
    fuzz->cap_seed_count(24);            // a default run NARROWS the full-strength test: fewer seeds, lower caps,
                                         //   smaller inputs — never fewer checks. fuzz->cap_max_executions(n) too
```

```cpp
if (nx::is_smoke())                      // true under --smoke, which `check` passes to every preset but its default:
    SKIP("covered by the default preset");//   a heavy test narrows to its smallest case, or skips what no preset's flags reach
```

```cpp
TEST("corpus soak", thorough_only) { }   // skipped (a passing SKIP) unless --thorough; for a test with no narrow
                                         //   version. Also honoured on an INVOCABLE_TEST, whatever its driver holds
```

```cpp
TEST("corpus soak", thorough_only,                  // `dev.py check` runs this test with --thorough whenever the change
     rerun_on("libs/x/src/x/cut.cc"))               //   touches the glob; opt-in per test, a glob matching nothing is an error
```

A flag, not a bucket: the test runs either way, and `manual` is not where a thorough test goes.

```cpp
nx::skip_known_issue(id, symptom);      // SKIP for the external bug docs/bugs-external/<id>, reason `known issue <id>: …`;
                                        //   under --known-issues / `dev.py test --known-issues` it returns and the test runs on
nx::runs_known_issues()                 // true under --known-issues; sg::known_issue_affecting decides whether a context has the bug
```
[docs/test-runtime.md](docs/test-runtime.md) has the rules.

### The source tree (`nx::source_root`)

```cmake
sc_target_source_paths(my-test PRIVATE MY_DATA_DIR tests/data)   # a string literal RELATIVE to the top-level source dir
```

```cpp
#include <nexus/source_root.hh>
nx::source_path(MY_DATA_DIR)             // cc::string, absolute: the directory joined onto the source root
nx::source_path(MY_DATA_DIR "/a.obj")    //   a literal suffix concatenates as usual
nx::source_root()                        // cc::string_view: SC_SOURCE_ROOT, else the CMakeCache.txt above the executable;
                                         //   neither ends the process naming both. Resolved once, thread-safe
```

- **Never an absolute path in a definition**: `check`'s `abspaths` gate refuses one ([coding guidelines](../../../docs/coding-guidelines.md#build-configurations)).
- `dev.py` sets `SC_SOURCE_ROOT` for every binary it runs; a binary started by hand finds its build's `CMakeCache.txt`, wherever that build directory is.
- For tests, examples and tools: a shipped library never asks, and links no nexus.

### File access (`cc::file_access`)

```cpp
#include <clean-core/platform/file_access.hh>
cc::file_access::note_read(path);        // DECLARE a file read past clean-core (std::filesystem, fopen, a library's own IO)
cc::file_access::note_write(path);       //   ...written, created or deleted
cc::file_access::note_list(directory);   //   ...a directory listed (clean-core has no iteration, so always declared)
```

- **Touch files through clean-core**: its streams record every path they open when a runner asks (`NX_EXTERNAL_RUNNER_REPORT`).
  Anything past them is not seen unless declared, and a runner caching on reads then misses the dependency ([docs/external-runner.md](docs/external-runner.md)).
- Free while nothing records: one relaxed atomic load.

## Performance

Benchmarks, tracked PGO metrics and hardware counters.

### Benchmarks (`BENCHMARK` + `nx::bench`)

Measures whether one implementation beats another, with statistics rather than a stopwatch.
Full guide: [docs/guides/benchmarking.md](../../../docs/guides/benchmarking.md).

```cpp
BENCHMARK("sort - cc::sort vs std::sort")  // a test in the `benchmark` bucket; always exclusive_global + main_thread,
{                                          //   swept only via `--benchmarks`, or run by exact name
                                           // BENCHMARK(name, manual) stays a benchmark, run only by its exact name: never in a sweep
    auto data = make_input();

    nx::bench::run("cc::sort", [&] { cc::sort(data); });   // first loop declared is the table's baseline
    nx::bench::run("std::sort", [&] { std::sort(...); });  // every later one is compared against it
}
```

```cpp
// The three body shapes — the harness picks by signature, no opt-in needed.
nx::bench::run("name", [] { work(); });                       // void()            — the harness owns the loop
nx::bench::run("name", [](nx::bench::iteration& it) { … });   // void(iteration&)  — items, pause/resume, quantities
nx::bench::run("name", [](isize count) { … });                // void(isize)       — the body owns the inner loop

// Inside a void(iteration&) body:
it.items(n);                                   // n elements this iteration -> the items/s column
it.pause(); setup(); it.resume();              // keep setup out of the measurement
it.record("bytes", cc::rec::unit_bytes, n);    // an extra column; the unit says how it aggregates
it.index(); it.is_warmup();                    // where in the run this iteration is

// Guards — without one, the optimizer deletes work nothing observes.
nx::bench::sink(value);                        // the write side: value is now observed
auto v = nx::bench::keep(expr);                // the read side: expr's input cannot be folded away
nx::bench::compiler_barrier();                 // zero instructions, orders the optimizer only
nx::bench::evict_data_caches();                // real milliseconds; a cold-cache measurement wants it

// Config — a designated-initializer literal at the call site, never filled field by field.
nx::bench::run("name", {.min_time_secs = 2.0, .target_relative_error = 0.05}, body);
nx::bench::run_config::standard();             // the defaults
nx::bench::run_config::single_shot();          // one iteration per sample, no batching, no calibration
// .batch = false           -> one sample IS one iteration, which is what makes p95/p99 meaningful
// .no_baseline = true      -> a sweep: no comparison column at all
// .is_baseline = true      -> this loop is the baseline instead of the first declared
```

```cpp
// A result, if you want the numbers rather than the table.
auto const r = nx::bench::run("name", body);
r.time.median; r.time.p95; r.time.ci95_low;    // seconds; p95/p99 only meaningful when .batch = false
r.items_per_second; r.converged;
r.find_warning(nx::bench::warning_kind::body_deleted);   // nullptr if it did not fire
```

```cpp
#include <nexus/async-test.hh>
#include <nexus/bench/run_async.hh>
ASYNC_BENCHMARK("sg stream - upload latency")       // benchmark bucket + main_thread, with a coroutine body
{
    auto ctx = co_await make_context();              // setup awaits instead of blocking
    auto const r = co_await nx::bench::run_async("4 MiB", [&] { return upload(ctx).completion(); });
}   // run_async: ONE awaited iteration per sample — no batching, no counter pass, no overhead estimate
```

Run them: `uv run dev.py benchmark "<match>"` (no arg lists them all).
Defaults to a **release** preset — the only `dev.py` subcommand that does, because `relwithdebinfo-*` compiles `CC_ASSERT` in.
`--json <file>` writes a sidecar carrying every sample; `--rec <file>` writes a `.ccrec` of the whole run.
`--log-rec <file>` (or `NX_LOG_REC_DIR`) writes it compacted and compressed, about a megabyte; `dev.py test` keeps one per binary in `run-logs/`.

### PGO benchmarks (PGO metrics)

A **tracking signal**, not a benchmarking framework: a few stable points per subject, consumed by `dev.py pgo`.
To compare two implementations, write a `BENCHMARK` instead — the section above.
The two live happily in one file: a `BENCHMARK` sweeping the space, and a `PGO_BENCHMARK` pinning two stable points out of it.

```cpp
#include <nexus/pgo.hh>

PGO_BENCHMARK("hash - throughput")     // a test in the pgo_benchmark bucket (implies no-CHECK is fine);
{                                        //   swept only via `--pgo-benchmarks`, or run by exact name
    double gbps = measure(...);
    nx::pgo::report("xxh3@8B", bytes_per_s, nx::bench::unit_bytes_per_second);  // the unit carries the orientation
    nx::pgo::report_elements_per_sec("keys", n_per_s);  // unit_items_per_second, higher is better
    nx::pgo::report_time_for("op", seconds);            // unit_seconds,          lower  is better
}
// Recorded metrics print as a table and, with `--pgo-json <file>`, write a sidecar consumed by `dev.py pgo`.
```

### Hardware counters (`nx::bench`)

```cpp
#include <nexus/bench/bench.hh>

auto const m = nx::bench::measure_hw_counters([&] { work(); });   // ONE invocation; loop inside the body yourself
if (auto const ins = m.value_of(nx::bench::hw_counter::instructions_retired); ins.has_value())
    cc::println("retired {} instructions", ins.value());          // nullopt = not requested, or unreadable this run

auto const p = nx::bench::measure_process_hw_counters("\"x.exe\" --tests", "C:/dir");  // a child run to its end,
p.value().exit_code;  p.value().counts.value_of(nx::bench::hw_counter::instructions_retired);  // all its threads counted
auto const s = nx::bench::hw_counter_session();  // many measurements in a row: Windows takes 0.5 s for each without it, 50 ms with it
nx::bench::available_hw_counters();      // what THIS machine can measure right now (the runtime source of truth)
nx::bench::print_hw_counters();          // the same, printed;  `uv run dev.py profiling counters` is the CLI
```

- **Best-effort, never fails as a whole** — elapsed time always comes back, and reference cycles wherever a cheap counter exists (x86).
- An unreadable counter is `nullopt`, so gate on `has_value()` rather than on a machine assumption.
- **`core_cycles` against `reference_cycles` is the clock the core really ran at**; the reference count tracks wall time.
- **`measure_process_hw_counters` counts another program's whole run**, every thread of it, on Windows only so far:
  its instructions are what a loaded machine leaves alike, where its wall time and even its cycles are not.
- **Only a few PMU counters fit at once**, and how many cannot be queried.
  `hw_measure_config::measure_all` re-runs the body over subsets, narrowing until they fit, so the budget never leaves a counter unmeasured — only unavailability does.
  The body must be deterministic for that.
- [docs/guides/profiling.md](../../../docs/guides/profiling.md) owns this surface: the counter list, the per-platform rules, and the Windows non-admin setup.
  It also has a worked cache-traversal example.

## Examples & Apps

Programs that live in a nexus binary beside its tests.

### Examples (`EXAMPLE`)

A runnable demonstration of an API **in practice**, in the `example` bucket, run one at a time by `dev.py example`.
Every build compiles them and no sweep runs one; [docs/guides/examples.md](../../../docs/guides/examples.md) is the concept and the CMake side.

```cpp
EXAMPLE("clean-core/vector")             // swept only via `--examples`, or run by its exact name
{                                        //   no CHECK required — a failing one still fails
    auto v = cc::vector<int>::create_filled(5, 1);
    cc::println("{} elements", v.size());
}
// The name is a slash path: it is the CLI argument and the gallery entry, so it is an identifier, not a sentence.
// `main_thread` and `exclusive()` are baked in, so the body runs on the thread nx::run was entered on, alone.
// The run still installs an ambient async scheduler; EXAMPLE("x", no_scheduler) is how one installs its own.

ASYNC_EXAMPLE("clean-net/download")      // nexus/async-test.hh: the same bucket and asks, with a coroutine body
{                                        //   homed to main; the main loop also sweeps thread pumps, so an unthreaded
    auto const r = co_await client->send(request);   // io_system completes while this awaits
}
```

### Apps and commands (`APP`, `COMMAND`)

A program living in a nexus binary beside its tests, so a tool needs no separate `-core` library to be testable.

```cpp
COMMAND("lint", default_entry)            // exits with what it returns; a failed CHECK turns a 0 into 1
{
    auto const findings = lint(nx::test_args());
    return findings.empty() ? 0 : 2;
}
APP("viewer") { run_viewer(nx::test_args()); }   // runs until closed; ASYNC_APP / ASYNC_COMMAND (co_return the status) too
// Both bake in main_thread and exclusive(), like EXAMPLE. Never swept by a test run.

TEST("lint - a clean file exits 0", main_thread, exclusive())   // run_command runs in THIS test's slot
{ CHECK(nx::run_command("lint", {"fixtures/clean.cc"}) == 0); }
```

**What a command line selects**, name first:

```bash
tool lint a.cc          # an app or command named first runs with the rest of the line
tool -j8 lint a.cc      # a --jobs before the name sizes its run's pool; after the name it is the command's own
tool --tests "lint -"   # --tests (or --examples, --benchmarks, --manual, --apps, --commands, --list-tests-json,
                        #   --list-hw-counters, --reporter) hands the line to nexus; an exact test name does too
tool a.cc --fix         # otherwise the default_entry takes the WHOLE line — nexus parses none of it
tool                    # no default: an overview of what the binary holds, exit 0
```

- **At most one `default_entry`, and only on an app or command** — checked on every run, `--tests` included.
- dev.py passes `--tests`; a substring filter without it is an error naming the fix.

## Gotchas

- **Never run the `*-test` binary directly** — `uv run dev.py test` configures, builds, discovers and records results.
- **`CHECK`/`REQUIRE` capture lhs/rhs only on failure**, so put the interesting expression *inside* the macro: `CHECK(a == b)`, not `bool ok = a == b; CHECK(ok)`.
- **`CHECK_ASSERTS` / `REQUIRE_ASSERTS` report success — and skip executing the expression — when assertions are compiled out** (`CC_ASSERT_ENABLED == 0`, the release presets).
  Run an assert-enabled preset (debug / relwithdebinfo) to actually exercise them.
- **The `_AS` exception checks match subclasses too**: a `std::runtime_error` satisfies `..._THROWS_AS(expr, std::exception)`.
- **`SKIP` inside a `SECTION` skips that section alone**: the sections after it still run, and the test is reported skipped only when nothing in it ran but skips.
- **Below `SC_SOURCE_SITES=FULL` (the clang development presets) a failure names its site `binary+0xoffset`**, and `dev.py test` resolves it to `file:line` and the source line.
  A test's own site is its body's entry there; its file is kept, so selecting by file works, but the listings' line is 0.
- **Data-driven / generators / matrices:** use `INVOCABLE_TEST` + `nx::invoke_tests` above, not Catch2 generators.
- **Not supported yet:** Catch2 `INFO`/`CAPTURE`, tags, and type-parametrized (templated) tests.
  Use `.context()` / `.note()` / `.dump()` for messages, and `BENCHMARK` + `nx::bench` for benchmarks.

[docs/catch2-runner-compat.md](docs/catch2-runner-compat.md) has the exact CLI subset and how IDE discovery works.
[docs/_index.md](docs/_index.md) indexes the rest, including the hardware counters and the perf-metric workflow.
