# Migrating from Catch2 and GoogleTest

What you would write with Catch2 v3 or GoogleTest, and what nexus has instead — one mapping per line, the familiar spelling on the left.
It exists for the search you were about to run: grep for the macro or flag you know, and the line it lands on names ours.
nexus is closest to Catch2: `CHECK`, `REQUIRE` and `SECTION` mean what they mean there, and the CLI is Catch2-compatible for IDEs.
An API that looks missing is usually here under another name, or deliberately absent with its replacement named.
The [cheat sheet](../cheat-sheet.md) is the full API; this file only maps.
Back to [docs](_index.md).

## Declaring a test

`#include <nexus/test.hh>` pulls in checks, sections and configs.
A test is one string name, matched by substring; there are no suites and no tags.

```cpp
TEST_CASE("x")                                -> TEST("x")
TEST_CASE("x", "[tag]")                       -> TEST("x")                              // no tags; put the topic in the name: "group - what it does"
TEST(Suite, Name)                             -> TEST("suite - name")                   // one string, no identifiers
TEST_F(Fixture, Name)                         -> TEST("fixture - name")                 // no fixture classes; see the fixtures section
TEST_P(Suite, Name)                           -> INVOCABLE_TEST("suite - name", (param const& p))   // see the parametrized section
METHOD_AS_TEST_CASE / REGISTER_TEST_CASE      -> TEST("x") { call_it(); }               // registration is static; no runtime registry
SCENARIO / GIVEN / WHEN / THEN                -> TEST("scenario")  SECTION("given ...")  SECTION("when ...")
a coroutine test body                         -> ASYNC_TEST("x")                        // #include <nexus/async-test.hh>; a failed co_await fails the test
main() { return RUN_ALL_TESTS(); }            -> int main(int c, char** v) { return nx::run(c, v); }   // #include <nexus/run.hh>
Catch::Session().run(argc, argv)              -> nx::run(argc, argv)
CATCH_CONFIG_MAIN / gtest_main                -> nx::run(argc, argv)                    // sc_nexus_binary targets get it in CMake
```

## Assertions

Soft checks record and continue; hard ones end the test.
An expression is decomposed only on failure, so write the comparison inside the macro.

```cpp
CHECK(a == b)                                 -> CHECK(a == b)                          // same; lhs and rhs printed on failure
REQUIRE(a == b)                               -> REQUIRE(a == b)                        // same; ends the test
EXPECT_TRUE(x);  CHECK(x)                     -> CHECK(x)
ASSERT_TRUE(x);  REQUIRE(x)                   -> REQUIRE(x)
EXPECT_FALSE(x);  CHECK_FALSE(x)              -> CHECK(!x)
ASSERT_FALSE(x);  REQUIRE_FALSE(x)            -> REQUIRE(!x)
EXPECT_EQ(a, b)                               -> CHECK(a == b)
ASSERT_EQ(a, b)                               -> REQUIRE(a == b)
EXPECT_NE(a, b)                               -> CHECK(a != b)
ASSERT_NE(a, b)                               -> REQUIRE(a != b)
EXPECT_LT / LE / GT / GE(a, b)                -> CHECK(a < b)  CHECK(a <= b)  CHECK(a > b)  CHECK(a >= b)
ASSERT_LT / LE / GT / GE(a, b)                -> REQUIRE(a < b)  and the rest
EXPECT_STREQ(a, b)                            -> CHECK(cc::string_view(a) == b)
EXPECT_STRCASEEQ(a, b)                        -> compare lowercased copies with CHECK(... == ...)
CHECKED_IF(x) / CHECKED_ELSE(x)               -> CHECK(x); if (x) { ... }
CHECK_NOFAIL(x)                               -> no equivalent; a check that may fail is not a check
ASSERT_TRUE(opt.has_value()); auto v = *opt;  -> auto v = REQUIRED_VALUE(opt);           // cc::optional or cc::result; returns by value
FAIL("msg")  /  FAIL() << "msg"               -> FAIL("msg")                            // hard fail
ADD_FAILURE() << "msg"                        -> CHECK(false).note("msg")               // soft fail
SUCCEED()  /  SUCCEED("msg")                  -> SUCCEED()  SUCCEED("msg")              // same
STATIC_REQUIRE(x)  /  static_assert           -> static_assert(x)                       // a compile-time fact needs no runtime check
```

## Floating point and matchers

nexus has no matcher library and no `Approx`.
Write the predicate as a comparison, so its operands are printed on failure.

```cpp
CHECK(x == Approx(y))                         -> CHECK(abs(x - y) <= eps)               // no Approx; name the tolerance
CHECK(x == Approx(y).epsilon(e))              -> CHECK(abs(x - y) <= e * abs(y))        // relative tolerance, spelled out
CHECK_THAT(x, WithinAbs(y, e))                -> CHECK(abs(x - y) <= e)
CHECK_THAT(x, WithinRel(y, e))                -> CHECK(abs(x - y) <= e * abs(y))
CHECK_THAT(x, WithinULP(y, n))                -> no ULP matcher; compare the bit patterns' distance yourself
EXPECT_NEAR(a, b, eps)                        -> CHECK(abs(a - b) <= eps)
EXPECT_FLOAT_EQ(a, b) / EXPECT_DOUBLE_EQ      -> CHECK(abs(a - b) <= eps)               // no implicit 4-ULP rule
EXPECT_THAT(v, ElementsAre(1, 2, 3))          -> CHECK(v.values().equals(expected))     // any range on the right; .dump( both on failure
EXPECT_THAT(s, HasSubstr("x"))                -> CHECK(s.contains("x"))
CHECK_THAT(s, StartsWith("x") / EndsWith)     -> CHECK(s.starts_with("x"))  CHECK(s.ends_with("x"))
EXPECT_THAT(v, Contains(x))                   -> CHECK(v.contains(x))
EXPECT_THAT(x, AllOf(...) / AnyOf(...))       -> one CHECK per predicate, or && in one parenthesized bool
EXPECT_PRED1(pred, x)                         -> CHECK(pred(x)).dump("x", x)
a custom matcher class                        -> a bool function, called inside CHECK, with .dump( for its inputs
```

## Exceptions and assertions

nexus checks `CC_ASSERT` the way GoogleTest checks death: the assertion is caught, not the process.
An exception escaping the body fails the test, naming the exception.

```cpp
CHECK_THROWS(expr)  /  EXPECT_ANY_THROW(expr) -> CHECK_THROWS(expr)
REQUIRE_THROWS(expr)  /  ASSERT_ANY_THROW     -> REQUIRE_THROWS(expr)
CHECK_THROWS_AS(expr, E)  /  EXPECT_THROW     -> CHECK_THROWS_AS(expr, E)               // a subclass of E passes too
REQUIRE_THROWS_AS(expr, E)  /  ASSERT_THROW   -> REQUIRE_THROWS_AS(expr, E)
CHECK_THROWS_WITH(expr, "msg")                -> no equivalent; catch it yourself and CHECK the what()
CHECK_THROWS_MATCHES(expr, E, matcher)        -> no equivalent; catch it yourself and CHECK the fields
CHECK_NOTHROW(expr)  /  EXPECT_NO_THROW       -> expr;                                  // an escaped exception already fails the test
EXPECT_DEATH(expr, "regex")                   -> CHECK_ASSERTS(expr)                    // for a CC_ASSERT; passes vacuously where asserts are off
ASSERT_DEATH(expr, "regex")                   -> REQUIRE_ASSERTS(expr)
EXPECT_DEBUG_DEATH(expr, "regex")             -> CHECK_ASSERTS(expr)                    // already only meaningful with asserts on
EXPECT_EXIT(expr, ExitedWithCode(n), "")      -> no equivalent; a test never forks or exits
```

## Messages and diagnostics

A message hangs off the check it explains, rather than living in a scope.

```cpp
INFO("while parsing " << name)                -> CHECK(x).context("while parsing")      // per check; INFO is not supported yet
CAPTURE(a, b)                                 -> CHECK(x).dump("a", a).dump("b", b)
UNSCOPED_INFO("msg")                          -> CHECK(x).note("msg")
EXPECT_EQ(a, b) << "msg"                      -> CHECK(a == b).note("msg")
SCOPED_TRACE("msg")                           -> SECTION("msg")                         // a section names every failure inside it
WARN("msg")                                   -> CC_LOG_WARNING("msg")                  // but a passing test must declare it: nx::expect_warning
std::cout << in a test                        -> CC_LOG_INFO("...")                     // nexus installs the console logger
RecordProperty("key", value)                  -> CC_RECORD_STAT                         // lands in the run's recording
```

## Fixtures, setup and teardown

There are no fixture classes.
Code above a `SECTION` runs again for every section path, so the body's prologue is the setup and destructors are the teardown.

```cpp
class Fixture : public ::testing::Test        -> a plain struct, constructed at the top of the TEST
TEST_F(Fixture, A) / TEST_F(Fixture, B)       -> TEST("fixture") { Fixture f; SECTION("a") {} SECTION("b") {} }
TEST_CASE_METHOD(Fixture, "x")                -> TEST("x") { Fixture f; ... }
SetUp()                                       -> the code above the SECTIONs               // replayed once per section path
TearDown()                                    -> a destructor, or code after the SECTIONs
SetUpTestSuite() / TearDownTestSuite()        -> one driver TEST that sets up once, then nx::invoke_tests("name", ctx)
::testing::Environment / AddGlobalTestEnvironment -> a driver TEST with nx::invoke_tests, or your own main around nx::run
a fixture shared by many test files           -> INVOCABLE_TEST("x", (ctx const& c)) in each file, one driver calling nx::invoke_tests
a listener (TestEventListener, Catch2 event)  -> no equivalent; read the JUnit XML or the run's recording
```

## Parametrized, generated and typed tests

One mechanism covers all three: an `INVOCABLE_TEST` takes arguments, and a driver calls it.
[invocable-tests](invocable-tests.md) is the full mechanism.

```cpp
TEST_P(Suite, Name) { GetParam(); }           -> INVOCABLE_TEST("suite - name", (param const& p)) { use(p); }
INSTANTIATE_TEST_SUITE_P(..., Values(a, b))   -> TEST("driver") { for (auto const& p : params) nx::invoke_tests("p", p); }
GENERATE(1, 2, 3)                             -> a driver TEST looping over nx::invoke_tests, or a loop of SECTION("i = {}", i)
GENERATE(take(n, random(lo, hi)))             -> auto rng = nx::test_random();          // seeded per test, reproducible with --seed
GENERATE_COPY / GENERATE_REF                  -> a driver TEST over nx::invoke_tests
TEST_CASE_TEMPLATE / TEMPLATE_TEST_CASE       -> not supported yet; a template helper called once per type
TYPED_TEST / TYPED_TEST_SUITE                 -> not supported yet; a template helper called once per type
TEMPLATE_PRODUCT_TEST_CASE                    -> not supported yet; a template helper called once per type
a property-based test (RapidCheck)            -> nx::fuzz::test::create(), then ->add_op and ->add_invariant
```

## Sections

```cpp
SECTION("name")                               -> SECTION("name")                        // same: the body replays once per leaf path
SECTION("i = " + std::to_string(i))           -> SECTION("i = {}", i)                   // cc::format arguments in the name
DYNAMIC_SECTION("i = " << i)                  -> SECTION("i = {}", i)
```

## Skipping, disabling and tags

```cpp
SKIP("reason")  /  GTEST_SKIP() << "reason"   -> SKIP("reason")                         // a pass, named by its reason in the summary
[.] hidden tag  /  DISABLED_ prefix           -> TEST("x", nx::config::disabled)        // runs only when named exactly
[!mayfail]  /  [!shouldfail]                  -> no equivalent; fix the test, or SKIP it with nx::skip_known_issue
[!nonportable] / a platform guard             -> SKIP("reason") behind the platform check
[!benchmark] / a manual-only test             -> TEST("x", nx::config::manual)          // never swept; run by exact name or --manual
[!throws]                                     -> no equivalent; nothing filters on whether a test throws
[tag] on a slow test                          -> if (!nx::is_thorough()) narrow;  or TEST("x", thorough_only)
[tag] on a test that needs a GPU alone        -> TEST("x", exclusive("gpu"))            // tags exist for scheduling only
[tag] on a test that must run alone           -> TEST("x", exclusive())
a fixed seed (Catch2 --rng-seed per test)     -> TEST("x", nx::config::seed(42))
```

## Benchmarks

```cpp
BENCHMARK("name") { return f(); }             -> BENCHMARK("group") { nx::bench::run("name", [&] { f(); }); }
BENCHMARK_ADVANCED("name")(Chronometer meter) -> nx::bench::run("name", [](nx::bench::iteration& it) { ... })
meter.measure([] { ... })                     -> nx::bench::run("name", [] { ... })
benchmark::DoNotOptimize(x)                   -> nx::bench::sink(x)                     // the write side; nx::bench::keep for the read side
benchmark::ClobberMemory()                    -> nx::bench::compiler_barrier()
state.PauseTiming() / ResumeTiming()          -> it.pause()  it.resume()                // it is the nx::bench::iteration&
state.SetItemsProcessed(n)                    -> it.items(n)
--benchmark-samples / --benchmark-confidence  -> nx::bench::run("name", {.min_time_secs = 2.0, .target_relative_error = 0.05}, body)
```

## Running and filtering

**Never run a `*-test` binary directly**: `uv run dev.py test` builds, picks the binaries holding a match, and passes what the binary needs.
Arguments it does not recognize are forwarded to the binary; [catch2-runner-compat](catch2-runner-compat.md) is the binary's CLI.

```cpp
./my-test  /  ctest                           -> uv run dev.py test                     // build and run the whole suite
./my-test "name"                              -> uv run dev.py test "name"              // substring match
--gtest_filter=Suite.*                        -> uv run dev.py test "suite - "          // a name prefix is a substring
--gtest_filter=A.*:B.*                        -> uv run dev.py test "a - ,b - "         // comma-OR
--gtest_filter=-Suite.*  /  ~[tag]            -> no exclusion filter; name tests so a positive pattern selects
./my-test "[tag]"  /  "[a][b]"                -> uv run dev.py test "group - "          // no tags; the name prefix is the group
run the tests of one file                     -> uv run dev.py test vector-test.cc      // a pattern matching no name is a file glob
./my-test -c "section"                        -> uv run dev.py test "name" -c "section" // one -c per path segment
--gtest_also_run_disabled_tests  /  "[.]"     -> uv run dev.py test "exact name"        // an exact name runs a disabled test
--gtest_list_tests  /  --list-tests           -> nx::run answers --list-tests and --list-tests-json; dev.py asks it for you
--gtest_repeat=N  /  repeat until failure     -> uv run dev.py test "name" --repeat N   // stops at the first failure, logs kept
--gtest_shuffle / --order rand                -> every run shuffles, printing its seed
--gtest_random_seed=N  /  --rng-seed N        -> uv run dev.py test --seed N
--gtest_total_shards / --shard-count N        -> uv run dev.py test --shard K/N         // 0-based K
--gtest_output=xml:file  /  --reporter junit  -> written by default; --merged-xml-report FILE merges them
--gtest_break_on_failure  /  --break          -> no equivalent; run under a debugger, --jobs 1
-j / parallel ctest                           -> uv run dev.py test --jobs N            // tests run in parallel by default
--abort  /  -x  /  --gtest_fail_fast          -> no equivalent; a failure ends its test, and the run reports all
reading a failure                             -> the repo_tools test_diag, with the selector dev.py printed
```

## Deliberately absent

- **Tags**: a test's name is its group, and scheduling needs (a GPU, running alone) are `exclusive` configs.
- **Fixture classes**: setup above `SECTION`s is replayed per path, and expensive shared setup is a driver over `nx::invoke_tests`.
- **Matchers and `Approx`**: a plain comparison inside `CHECK` prints both operands, and `.dump` adds anything else.
- **`INFO` / `CAPTURE` scopes**: diagnostics chain onto the check they explain, through `.context`, `.note` and `.dump`.
- **Generators**: `INVOCABLE_TEST` plus a driver gives every case an addressable name, which a generator's index does not.
- **Death tests**: `CHECK_ASSERTS` catches a `CC_ASSERT` in-process, and nothing forks.
- **Typed tests**: not yet implemented; a template helper called once per type is the interim spelling.
- **Exclusion filters**: selection is positive only, by name substring, file glob or exact name.
- **Running the binary yourself**: `uv run dev.py test` is the only supported runner, and the binary alone runs its default entry instead.
