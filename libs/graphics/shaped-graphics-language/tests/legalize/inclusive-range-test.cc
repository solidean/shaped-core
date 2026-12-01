#include "flat-test-support.hh"

#include <shaped-graphics-language/check/dump.hh>
#include <shaped-graphics-language/driver/compile_to_text.hh>
#include <shaped-graphics-language/test/run_tests.hh>

using namespace sgl_test;
using namespace sgl::check;

// EVAL-101: a range `first ..= last` has its first not past its last, in every form a `for` runs over it: CHK-579
// refuses constant bounds that are, the interpreter reports a run that reaches one (EVAL-151), and the robustness
// profiles guard the rest (LEGAL-65), while a compile without one writes nothing for it.

namespace
{
constexpr cc::string_view k_edges = "struct frag:\n"
                                    "    a: float\n"
                                    "    b: float\n"
                                    "\n"
                                    "@pixel struct target:\n"
                                    "    color: float4\n"
                                    "\n";

/// The forms of a `for` over `first ..= last`, `@unroll(n)`'s loops over the range, a walk and a bounded loop among them.
enum class form
{
    plain,
    walk,
    bounded,
    unrolled,
    unrolled_walk,
    unrolled_bounded,
};

constexpr form k_forms[]
    = {form::plain, form::walk, form::bounded, form::unrolled, form::unrolled_walk, form::unrolled_bounded};

bool is_walk(form f)
{
    return f == form::walk || f == form::unrolled_walk;
}

/// `p.a` is 0.25 and `p.b` 0.75 (`test_inputs`), so `first` is 6 and `last` 2 where `reversed`, and 2 and 6 where not.
cc::string summing_ps(bool reversed, form f = form::plain)
{
    auto const head = f == form::walk          ? "    for k in (first ..= last).by(2):\n"
                    : f == form::bounded       ? "    @max_iterations(8)\n    for k in first ..= last:\n"
                    : f == form::unrolled      ? "    @unroll(2)\n    for k in first ..= last:\n"
                    : f == form::unrolled_walk ? "    @unroll(2)\n    for k in (first ..= last).by(2):\n"
                    : f == form::unrolled_bounded
                        ? "    @unroll(2)\n    @max_iterations(8)\n    for k in first ..= last:\n"
                        : "    for k in first ..= last:\n";
    return cc::format("@pixel fun ps(p: frag) -> target:\n"
                      "    let first = int(p.{} * 8.0)\n"
                      "    let last = int(p.{} * 8.0)\n"
                      "    let mut total = 0\n"
                      "{}"
                      "        total = total * 10 + k\n"
                      "    return {{\n"
                      "        color = float4(float(total), 0.0, 0.0, 1.0)\n"
                      "    }}\n",
                      reversed ? "b" : "a", reversed ? "a" : "b", head);
}

struct runs
{
    outcome structured;
    outcome guarded;
    flat_entry_point core;
    cc::string dump;
};

runs run_both(cc::string_view body, undefined_guard guard)
{
    auto const checked = check_sources(read_prelude(), cc::string(k_edges) + body);
    REQUIRE(reports_of(checked) == "");
    REQUIRE(checked.module.entry_points.size() == 1);
    auto const& m = checked.module;
    auto const& e = m.entry_points[0];
    auto result = runs{.structured = interpret(m, e, test_inputs(m))};
    result.core = legalize(m, e, {.guards_undefined = guard});
    CHECK(!find_core_violation(m, result.core).has_value());
    result.dump = dump_entry_point(m, result.core);
    result.guarded = interpret(m, result.core, test_inputs(m));
    return result;
}

/// Every test of `source` run, in order.
cc::vector<sgl::test::test_result> results_of(cc::string_view source)
{
    auto const checked = check_sources(read_prelude(), source);
    REQUIRE(reports_of(checked) == "");
    auto files = cc::vector<module_file>();
    for (auto i = isize(0); i < checked.files.size(); ++i)
        files.push_back({.file = *checked.files[i], .ast = *checked.asts[i]});
    auto results = cc::vector<sgl::test::test_result>();
    for (auto i = isize(0); i < checked.module.tests.size(); ++i)
        results.push_back(sgl::test::run_test(checked.module, files, i));
    return results;
}
} // namespace

TEST("sgl inclusive range - a run that reaches a range whose first is past its last is a program error (EVAL-151)")
{
    auto const results = results_of("test:\n    let a = 4\n    let b = 1\n    let mut n = 0\n"
                                    "    for i in a ..= b:\n        n += 1\n    n == 0\n"
                                    "test:\n    let a = 4\n    let mut n = 0\n    for i in a ..= 4:\n        n += i\n"
                                    "    n == 4\n"
                                    "test:\n    let a = 4\n    let b = 1\n    let mut n = 0\n"
                                    "    for i in (a ..= b).reversed:\n        n += 1\n    n == 0\n"
                                    "test:\n    let a = 4\n    let b = 1\n    let mut n = 0\n    @max_iterations(3)\n"
                                    "    for i in a ..= b:\n        n += 1\n    n == 0\n");
    REQUIRE(results.size() == 4);
    for (auto const i : {0, 2, 3})
    {
        CHECK(results[i].status == sgl::test::test_status::program_error).dump("test", i);
        CHECK(results[i].detail.contains("4 ..= 1")).dump(results[i].detail);
    }
    // one value is a range, run once
    CHECK(results[1].is_passed()).dump(results[1].detail);
}

TEST("sgl inclusive range - a bounded loop walked back by bwd_diff still checks its range (EVAL-151)")
{
    // the range a bounded `..=` loop carries survives the derivative's restatements, forward and backward
    auto const results = results_of("fun stepped(x: float2, first: int, last: int) -> float:\n"
                                    "    let a = first\n"
                                    "    let b = last\n"
                                    "    let mut y = x.x\n"
                                    "    @max_iterations(8)\n"
                                    "    for i in a ..= b:\n"
                                    "        y = y * x.y + 0.1 * float(i)\n"
                                    "    return y\n"
                                    "fun stepped_past(x: float2) => stepped(x, 4, 1)\n"
                                    "test fwd_diff(stepped_past, float2(0.5, 0.7), float2(1.0, 0.0)) > 0.0\n"
                                    "test:\n"
                                    "    let mut g = float2(0.0)\n"
                                    "    bwd_diff(stepped_past, float2(0.5, 0.7), mut g, 1.0)\n"
                                    "    g.x > 0.0\n");
    REQUIRE(results.size() == 2);
    for (auto const i : {0, 1})
        CHECK(results[i].status == sgl::test::test_status::program_error).dump("test", i).dump(results[i].detail);
}

TEST("sgl inclusive range - constant bounds whose first is past the last are empty-inclusive-range (CHK-579)")
{
    // a literal and a `const`, and every form: a walk, a bounded loop, `@unroll` and `@unroll(n)` (CHK-578)
    for (auto const head :
         {"    for i in 5 ..= 3:\n", "    for i in low ..= high:\n", "    for i in (5 ..= 3).by(2):\n",
          "    for i in (low ..= 3).reversed:\n", "    @max_iterations(2)\n    for i in 5 ..= 3:\n",
          "    @unroll\n    for i in 5 ..= 3:\n", "    @unroll(2)\n    for i in 5 ..= 3:\n",
          "    @unroll(2)\n    for i in low ..= high:\n", "    @unroll(2)\n    for i in (5 ..= 3).reversed:\n",
          "    @unroll(2)\n    @max_iterations(4)\n    for i in 5 ..= 3:\n"})
    {
        auto const constant
            = check_sources(read_prelude(), cc::format("const low = 5\nconst high = 3\n@compute(64) fun cs(@thread_id "
                                                       "id: int3):\n{}        print i\n",
                                                       head));
        CHECK(reports_of(constant).contains("empty-inclusive-range")).dump(reports_of(constant));
    }

    // a literal argument stands for its parameter, so the call makes the bounds constant
    auto const argument = check_sources(read_prelude(), "fun run(first: int):\n"
                                                        "    for i in first ..= 3:\n"
                                                        "        print i\n"
                                                        "@compute(64) fun cs(@thread_id id: int3):\n"
                                                        "    run(5)\n");
    CHECK(reports_of(argument).contains("empty-inclusive-range")).dump(reports_of(argument));

    // one value, and the whole int range, are ranges
    auto const whole = check_sources(read_prelude(), "@compute(64) fun cs(@thread_id id: int3):\n"
                                                     "    for i in 3 ..= 3:\n"
                                                     "        print i\n"
                                                     "    for i in -2147483647 - 1 ..= 2147483647:\n"
                                                     "        if i == id.x => break\n");
    CHECK(reports_of(whole) == "");
}

TEST("sgl inclusive range - abort ends the invocation where the first is past the last, and a range runs alike")
{
    for (auto const f : k_forms)
    {
        auto const r = run_both(summing_ps(true, f), undefined_guard::abort);
        CHECK(r.structured.status == run_status::program_error).dump("form", int(f));
        CHECK(r.structured.detail.contains("6 ..= 2")).dump("detail", r.structured.detail);
        CHECK(r.guarded.status == run_status::discarded).dump("core", r.dump);
        CHECK(r.guarded.printed.empty());

        auto const fine = run_both(summing_ps(false, f), undefined_guard::abort);
        REQUIRE(fine.structured.status == run_status::ok);
        CHECK(fine.structured.result.leaves[0].as_float() == (is_walk(f) ? 246.0f : 23456.0f)).dump("form", int(f));
        CHECK(fine.guarded == fine.structured).dump("core", fine.dump);
    }
}

TEST("sgl inclusive range - report prints the range and its bounds as a failed assert, then ends the invocation")
{
    for (auto const f : k_forms)
    {
        auto const r = run_both(summing_ps(true, f), undefined_guard::report);
        CHECK(r.guarded.status == run_status::discarded).dump("core", r.dump);
        REQUIRE(r.core.messages.size() == 1);
        CHECK(r.core.messages[0].is_assert);
        REQUIRE(r.core.messages[0].pieces.size() == 3);
        CHECK(r.core.messages[0].pieces[1] == " ..= ");
        REQUIRE(r.guarded.printed.size() == 1);
        REQUIRE(r.guarded.printed[0].values.size() == 2);
        CHECK(r.guarded.printed[0].values[0].leaves[0].as_int() == 6);
        CHECK(r.guarded.printed[0].values[1].leaves[0].as_int() == 2);
    }
}

TEST("sgl inclusive range - define runs no iteration of a range whose first is past its last, in every form (LEGAL-68)")
{
    for (auto const f : k_forms)
    {
        auto const r = run_both(summing_ps(true, f), undefined_guard::define);
        REQUIRE(r.guarded.status == run_status::ok).dump("core", r.dump);
        CHECK(r.guarded.result.leaves[0].as_float() == 0.0f).dump("form", int(f));
        CHECK(r.guarded.printed.empty());
    }
}

TEST("sgl inclusive range - without a profile no form writes a trace of the check")
{
    for (auto const f : k_forms)
    {
        auto const r = run_both(summing_ps(true, f), undefined_guard::none);
        CHECK(r.core.messages.empty());
        CHECK(!r.dump.contains("less_int")).dump("core", r.dump);
        for (auto const& s : r.core.stmts)
        {
            if (auto const* const loop = s.node.try_as<flat_for>())
                CHECK(!is_valid(loop->range_first)).dump("core", r.dump);
            if (auto const* const block = s.node.try_as<flat_block>())
                CHECK(!is_valid(block->range_first)).dump("core", r.dump);
        }
    }
}

TEST("sgl inclusive range - before a barrier the guard sets the flag and skips the loop")
{
    // a uniform range, since the barrier behind it waits for every thread
    constexpr auto source = "@inline binding bounds:\n"
                            "    first: int\n"
                            "    last: int\n"
                            "\n"
                            "binding work:\n"
                            "    values: mut buffer[int]\n"
                            "\n"
                            "@compute(64) fun cs(@thread_id id: int3){bounds, work}:\n"
                            "    let mut total = 0\n"
                            "    for k in bounds.first ..= bounds.last:\n"
                            "        total += k\n"
                            "    workgroup_barrier()\n"
                            "    work.values[id.x] = total\n";
    auto const checked = check_sources(read_prelude(), source);
    REQUIRE(reports_of(checked) == "");
    auto const core
        = legalize(checked.module, checked.module.entry_points[0], {.guards_undefined = undefined_guard::abort});
    CHECK(!find_core_violation(checked.module, core).has_value());
    auto const dump = dump_entry_point(checked.module, core);
    CHECK(dump.contains("aborted")).dump("core", dump);
    CHECK(dump.contains(" ..= ")).dump("core", dump);
}

TEST("sgl inclusive range - a deferring guard skips the loop, so a range whose first is past its last runs none")
{
    // a derivative after the loop defers the guard to it (LEGAL-67): the guard sets the flag, and the loop it skips
    // would otherwise run 2^32 - 4 iterations from 6 up to 2
    for (auto const f : k_forms)
    {
        auto source = summing_ps(true, f);
        auto const at = source.find("    return {");
        REQUIRE(at >= 0);
        source = cc::format("{}    total += int(ddx(p.a) * 0.0)\n{}", source.subview({.offset = 0, .size = at}),
                            source.subview({.offset = at, .size = source.size() - at}));
        auto const r = run_both(source, undefined_guard::abort);
        CHECK(r.dump.contains("aborted")).dump("core", r.dump);
        CHECK(r.guarded.status == run_status::discarded)
            .dump("form", int(f))
            .dump("detail", r.guarded.detail)
            .dump("core", r.dump);
    }
}

TEST("sgl inclusive range - a guard evaluates each bound once, the first before the last")
{
    constexpr auto source = "fun bound(v: int) -> int:\n"
                            "    print v\n"
                            "    return v\n"
                            "\n"
                            "@pixel fun ps(p: frag) -> target:\n"
                            "    let mut total = 0\n"
                            "    for k in bound(int(p.{} * 8.0)) ..= bound(int(p.{} * 8.0)):\n"
                            "        total += k\n"
                            "    return {{\n"
                            "        color = float4(float(total), 0.0, 0.0, 1.0)\n"
                            "    }}\n";
    for (auto const guard : {undefined_guard::abort, undefined_guard::report, undefined_guard::define})
    {
        auto const fine = run_both(cc::format(source, "a", "b"), guard);
        REQUIRE(fine.structured.status == run_status::ok);
        CHECK(fine.guarded == fine.structured).dump("core", fine.dump);
        REQUIRE(fine.guarded.trace.size() == 2);
        CHECK(fine.guarded.trace[0].leaves[0].as_int() == 2);
        CHECK(fine.guarded.trace[1].leaves[0].as_int() == 6);

        auto const past = run_both(cc::format(source, "b", "a"), guard);
        REQUIRE(past.guarded.trace.size() >= 2).dump("core", past.dump);
        CHECK(past.guarded.trace[0].leaves[0].as_int() == 6);
        CHECK(past.guarded.trace[1].leaves[0].as_int() == 2);
        if (guard == undefined_guard::define)
            CHECK(past.guarded.trace.size() == 2).dump("core", past.dump);
    }
}

TEST("sgl inclusive range - every target writes a do-while whose test reads the value before its step")
{
    constexpr auto source = "binding work:\n"
                            "    values: mut buffer[int]\n"
                            "\n"
                            "@compute(64) fun cs(@thread_id id: int3){work}:\n"
                            "    let mut total = 0\n"
                            "    for k in -id.x ..= id.x:\n"
                            "        if k == 2 => continue\n"
                            "        total += k\n"
                            "    work.values[id.x] = total\n";
    for (auto const target : sgl::emit::all_targets())
    {
        auto const text = sgl::compile_to_text({.source = source, .entry_point = "cs", .target = target});
        REQUIRE(text.has_value()).dump("error", text.has_error() ? text.error() : cc::string());
        auto const& t = text.value().text;
        // no test ahead of the first iteration, and none in the body
        CHECK(!t.contains("<=")).dump("text", t);
        if (t.contains("loop {"))
            CHECK(t.contains("break if k - 1 == id.x;")).dump("text", t);
        else
            CHECK(t.contains("} while (k != id.x && (++k, true));")).dump("text", t);
    }
}

TEST("sgl inclusive range - the whole int range runs from its first value, with no test ahead of it")
{
    // the interpreter runs its first values, over constant bounds and bounds computed at run time, under `@unroll(n)`
    // and walked back too: none is taken for empty, as `first ..< last + 1` would be
    auto const results = results_of("fun first_five(low: int, high: int) -> int:\n"
                                    "    let mut seen = 0\n"
                                    "    for i in low ..= high:\n"
                                    "        seen = seen * 10 + (i - low + 1)\n"
                                    "        if seen > 10000 => break\n"
                                    "    return seen\n"
                                    "fun first_five_unrolled(low: int, high: int) -> int:\n"
                                    "    let mut seen = 0\n"
                                    "    @unroll(3)\n"
                                    "    for i in low ..= high:\n"
                                    "        seen = seen * 10 + (i - low + 1)\n"
                                    "        if seen > 10000 => break\n"
                                    "    return seen\n"
                                    "fun last_five(low: int, high: int) -> int:\n"
                                    "    let mut seen = 0\n"
                                    "    @unroll(2)\n"
                                    "    for i in (low ..= high).reversed:\n"
                                    "        seen = seen * 10 + (high - i + 1)\n"
                                    "        if seen > 10000 => break\n"
                                    "    return seen\n"
                                    "test first_five(-2147483647 - 1, 2147483647) == 12345\n"
                                    "test first_five_unrolled(-2147483647 - 1, 2147483647) == 12345\n"
                                    "test last_five(-2147483647 - 1, 2147483647) == 12345\n"
                                    "test:\n"
                                    "    let low = -2147483647 - 1\n"
                                    "    let high = 2147483647\n"
                                    "    first_five(low, high) == 12345 and first_five_unrolled(low, high) == 12345\n"
                                    "    last_five(low, high) == 12345\n");
    REQUIRE(results.size() == 4);
    for (auto const& r : results)
        CHECK(r.is_passed()).dump(r.detail);

    // and no target tests it: the do-while's one test is on its back edge, against the largest int
    constexpr auto source = "binding work:\n"
                            "    values: mut buffer[int]\n"
                            "\n"
                            "@compute(64) fun cs(@thread_id id: int3){work}:\n"
                            "    let mut total = 0\n"
                            "    for k in -2147483647 - 1 ..= 2147483647:\n"
                            "        total += 1\n"
                            "        if k == id.x => break\n"
                            "    work.values[id.x] = total\n";
    for (auto const target : sgl::emit::all_targets())
    {
        auto const text = sgl::compile_to_text({.source = source, .entry_point = "cs", .target = target});
        REQUIRE(text.has_value()).dump("error", text.has_error() ? text.error() : cc::string());
        auto const& t = text.value().text;
        CHECK(!t.contains("<=")).dump("text", t);
        CHECK(t.contains("2147483647")).dump("text", t);
        if (!t.contains("loop {"))
            CHECK(t.contains(" && (++k, true));")).dump("text", t);
    }
}

TEST("sgl inclusive range - a normal build writes no test of @unroll(n)'s range, which the profiles add ahead of it")
{
    // `abort` guards the block of both loops; without a profile no comparison of the bounds is written
    for (auto const f : {form::unrolled, form::unrolled_walk, form::unrolled_bounded})
    {
        auto const none = run_both(summing_ps(true, f), undefined_guard::none);
        CHECK(!none.dump.contains("less_int")).dump("core", none.dump);
        CHECK(!none.dump.contains("less_equal_int")).dump("core", none.dump);
        auto const guarded = run_both(summing_ps(true, f), undefined_guard::abort);
        CHECK(guarded.dump.contains("less_int")).dump("core", guarded.dump);
    }
}
