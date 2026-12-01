#include "flat-test-support.hh"

#include <shaped-graphics-language/check/dump.hh>
#include <shaped-graphics-language/driver/compile_to_text.hh>

using namespace sgl_test;
using namespace sgl::check;

// EVAL-84 and LEGAL-65: the most negative short and long divided by -1 have no value, as the most negative int's does;
// the interpreter reports each as a program-error, and each robustness profile guards it as it guards an int's:
// `abort` ends the invocation, `report` prints and ends, and `define` divides by 1 (LEGAL-68).

namespace
{
/// `p.a` is 0.25 and `p.b` 0.75 (`test_inputs`), so `int(p.a)` is 0 and each divisor below is -1 at run time.
constexpr cc::string_view k_edges = "require shader_int16\n"
                                    "require shader_int64\n"
                                    "\n"
                                    "struct frag:\n"
                                    "    a: float\n"
                                    "    b: float\n"
                                    "\n"
                                    "@pixel struct target:\n"
                                    "    color: float4\n"
                                    "\n";

/// Each lane of the result is 1 where the quotient or the remainder is what `define` gives, the dividend for `/` and 0
/// for `%`, and 0 elsewhere; a vector's divisor that fails in a lane is 1 in every lane, as an int vector's is, so
/// `(lowest, 6) / (-1, 3)` gives `(lowest, 6)`.
constexpr cc::string_view k_short
    = "@pixel fun ps(p: frag) -> target:\n"
      "    let zero = int(p.a)\n"
      "    let lowest = short(zero - 32768)\n"
      "    let minus_one = short(zero - 1)\n"
      "    let q = lowest / minus_one\n"
      "    let r = lowest % minus_one\n"
      "    let lanes = short2(lowest, short(zero + 6)) / short2(minus_one, short(zero + 3))\n"
      "    let w = if q == lowest => 1.0 else 0.0\n"
      "    let x = if r == 0i16 => 1.0 else 0.0\n"
      "    let y = if lanes.x == lowest => 1.0 else 0.0\n"
      "    let z = if lanes.y == 6i16 => 1.0 else 0.0\n"
      "    return { color = float4(w, x, y, z) }\n";

constexpr cc::string_view k_long = "@pixel fun ps(p: frag) -> target:\n"
                                   "    let zero = long(int(p.a))\n"
                                   "    let lowest = zero - 9223372036854775807i64 - 1i64\n"
                                   "    let minus_one = zero - 1i64\n"
                                   "    let q = lowest / minus_one\n"
                                   "    let r = lowest % minus_one\n"
                                   "    let lanes = long2(lowest, zero + 6i64) / long2(minus_one, zero + 3i64)\n"
                                   "    let w = if q == lowest => 1.0 else 0.0\n"
                                   "    let x = if r == 0i64 => 1.0 else 0.0\n"
                                   "    let y = if lanes.x == lowest => 1.0 else 0.0\n"
                                   "    let z = if lanes.y == 6i64 => 1.0 else 0.0\n"
                                   "    return { color = float4(w, x, y, z) }\n";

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

constexpr cc::string_view k_bodies[] = {k_short, k_long};
} // namespace

TEST("sgl guards - the interpreter reports the most negative short and long divided by -1, as an int's (EVAL-84)")
{
    for (auto const body : k_bodies)
    {
        auto const r = run_both(body, undefined_guard::none);
        CHECK(r.structured.status == run_status::program_error).dump("body", body);
        CHECK(r.structured.detail.contains("divided by -1")).dump("detail", r.structured.detail);
    }
    auto const shorts = run_both(k_short, undefined_guard::none);
    CHECK(shorts.structured.detail.contains("short")).dump("detail", shorts.structured.detail);
}

TEST("sgl guards - abort ends the invocation where a short or a long would divide its most negative value by -1 "
     "(LEGAL-65)")
{
    for (auto const body : k_bodies)
    {
        auto const r = run_both(body, undefined_guard::abort);
        CHECK(r.guarded.status == run_status::discarded).dump("core", r.dump);
        CHECK(r.guarded.printed.empty());
        CHECK(r.core.messages.empty());
    }
}

TEST("sgl guards - report prints a short's and a long's division as one of no value, then ends the invocation "
     "(LEGAL-65)")
{
    for (auto const body : k_bodies)
    {
        auto const r = run_both(body, undefined_guard::report);
        CHECK(r.guarded.status == run_status::discarded).dump("core", r.dump);
        REQUIRE(!r.core.messages.empty());
        CHECK(r.core.messages[0].is_assert);
        // a report writes 32-bit words alone, so the operands of a 16-bit or a 64-bit one are left out
        CHECK(r.core.messages[0].pieces[0] == "an integer `/` has no value");
        REQUIRE(r.guarded.printed.size() == 1);
    }
}

TEST("sgl guards - define divides the most negative short and long by 1, a vector's whole divisor as an int vector's "
     "(LEGAL-68)")
{
    for (auto const body : k_bodies)
    {
        auto const r = run_both(body, undefined_guard::define);
        REQUIRE(r.guarded.status == run_status::ok).dump("core", r.dump);
        for (auto lane = 0; lane < 4; ++lane)
            CHECK(r.guarded.result.leaves[lane].as_float() == 1.0f).dump("lane", lane).dump("core", r.dump);
        CHECK(r.guarded.printed.empty());
    }
}

TEST("sgl guards - a literal divisor of -1 under a short is guarded as under an int, and one of 2 is not (LEGAL-65)")
{
    for (auto const [divisor, is_guarded] :
         {cc::pair(cc::string_view("-1i16"), true), cc::pair(cc::string_view("2i16"), false)})
    {
        auto source = cc::string("require shader_int16\n"
                                 "\n"
                                 "binding work:\n"
                                 "    values: mut buffer[int]\n"
                                 "\n"
                                 "@compute(64) fun cs(@thread_id id: int3){work}:\n");
        source += cc::format("    work.values[id.x] = int(short(id.x) / {})\n", divisor);
        auto const checked = check_sources(read_prelude(), source);
        REQUIRE(reports_of(checked) == "");
        auto const core
            = legalize(checked.module, checked.module.entry_points[0], {.guards_undefined = undefined_guard::abort});
        CHECK(dump_entry_point(checked.module, core).contains("divisor") == is_guarded).dump("divisor", divisor);
    }
}

TEST("sgl guards - the HLSL targets write the guard of a short's and a long's division, which WGSL has neither of")
{
    for (auto const body : k_bodies)
    {
        auto const source = cc::string(k_edges) + body;
        for (auto const guard : {undefined_guard::abort, undefined_guard::report, undefined_guard::define})
            for (auto const t : {sgl::emit::target::hlsl_dx12, sgl::emit::target::hlsl_vulkan})
            {
                auto const e = sgl::compile_to_text({.source = source,
                                                     .entry_point = "ps",
                                                     .target = t,
                                                     .diagnostics = guard == undefined_guard::report,
                                                     .guards_undefined = guard});
                REQUIRE(e.has_value())
                    .dump("target", sgl::emit::to_string(t))
                    .dump("error", e.has_error() ? e.error() : cc::string());
                CHECK(e.value().text.contains("divisor")).dump("text", e.value().text);
            }
    }
}
