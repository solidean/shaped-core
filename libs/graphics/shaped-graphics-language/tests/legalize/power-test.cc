#include "flat-test-support.hh"

#include <shaped-graphics-language/check/dump.hh>
#include <shaped-graphics-language/driver/compile_to_text.hh>

using namespace sgl_test;
using namespace sgl::check;

// EMIT-294 and LEGAL-74: `pow` of a constant integer exponent from 0 to 256 is a chain of multiplications on every
// target and both native routes, and its meaning, a guard's included, is what it was.

namespace
{
constexpr cc::string_view k_edges = "struct frag:\n"
                                    "    a: float\n"
                                    "    b: float\n"
                                    "\n"
                                    "@pixel struct target:\n"
                                    "    color: float4\n"
                                    "\n";

/// Every exponent the rule must lower, each spelled another way, scalar and vector.
constexpr cc::string_view k_lowered
    = "binding work:\n"
      "    values: mut buffer[float4]\n"
      "\n"
      "const three = 0.5 + 2.5\n"
      "\n"
      "fun raised(x: float, n: float) => pow(x, n)\n"
      "\n"
      "@compute(64) fun cs(@thread_id id: int3){work}:\n"
      "    let v = work.values[id.x]\n"
      "    let a = pow(v.x, 2.0) + pow(v.y, 3) + pow(v.z, 1 + 2) + pow(v.w, 0.5 + 2.5)\n"
      "    let b = pow(v.x, 0.0) + pow(v.y, 1.0) + pow(v.z, three) + raised(v.w, 3.0)\n"
      "    let c = pow(v.x, 128.0) + pow(v.y, 255.0) + pow(v.z, 256.0)\n"
      "    work.values[id.x] = pow(v, float4(3.0)) + float4(a, b, c, 0.0)\n";

[[nodiscard]] sgl::emitted_source compiled(cc::string_view source, sgl::emit::target t, sgl::emit::native_route route)
{
    auto const r = sgl::compile_to_text({.source = source, .entry_point = "cs", .target = t, .native = route});
    if (r.has_error())
        FAIL(r.error());
    return r.value();
}

/// Whether `words`, a SPIR-V module, calls an instruction of an extended set: GLSL.std.450's `Pow` among them.
[[nodiscard]] bool calls_extended(cc::span<u32 const> words, u32 instruction)
{
    for (auto at = isize(5); at < words.size() && (words[at] >> 16) > 0; at += isize(words[at] >> 16))
        if ((words[at] & 0xffffu) == 12 && at + 4 < words.size() && words[at + 4] == instruction) // OpExtInst
            return true;
    return false;
}

/// The one entry point of `body` behind `k_edges`, as it is and legalized with `guard`, run on `test_inputs`.
struct runs
{
    outcome structured;
    outcome core;
    cc::string dump;
};

runs run_both(cc::string_view body, undefined_guard guard = undefined_guard::none)
{
    auto const checked = check_sources(read_prelude(), cc::string(k_edges) + body);
    REQUIRE(reports_of(checked) == "");
    REQUIRE(checked.module.entry_points.size() == 1);
    auto const& m = checked.module;
    auto const& e = m.entry_points[0];
    auto const core = legalize(m, e, {.guards_undefined = guard});
    CHECK(!find_core_violation(m, core).has_value());
    return {.structured = interpret(m, e, test_inputs(m)),
            .core = interpret(m, core, test_inputs(m)),
            .dump = dump_entry_point(m, core)};
}
} // namespace

TEST("sgl emit - pow of a constant integer exponent from 0 to 256 is multiplications on every text target (EMIT-294)")
{
    for (auto const t : sgl::emit::all_targets())
    {
        auto const text = compiled(k_lowered, t, sgl::emit::native_route::text).text;
        CHECK(!text.contains("pow(")).dump("target", sgl::emit::to_string(t)).dump("text", text);
        CHECK(text.contains(" * ")).dump("target", sgl::emit::to_string(t)).dump("text", text);
    }
}

TEST("sgl emit - pow of a constant integer exponent is multiplications on SGL's own DXIL and SPIR-V too (EMIT-294)")
{
    // the native program both routes write from holds no maths operation at all, so no Exp(Log(x)) and no Pow
    auto const dxil = compiled(k_lowered, sgl::emit::target::hlsl_dx12, sgl::emit::native_route::require);
    CHECK(!dxil.dxil.empty());
    CHECK(!dxil.text.contains(" math.")).dump("program", dxil.text);
    CHECK(dxil.text.contains(" fmul ")).dump("program", dxil.text);
    auto const spirv = compiled(k_lowered, sgl::emit::target::hlsl_vulkan, sgl::emit::native_route::require);
    REQUIRE(!spirv.spirv.empty());
    CHECK(!spirv.text.contains(" math.")).dump("program", spirv.text);
    constexpr auto k_pow = 26u, k_exp2 = 29u, k_log2 = 30u; // GLSL.std.450
    CHECK(!calls_extended(spirv.spirv, k_pow));
    CHECK(!calls_extended(spirv.spirv, k_exp2));
    CHECK(!calls_extended(spirv.spirv, k_log2));
}

TEST("sgl legalize - a lowered pow computes the bits the interpreter gives pow, and powers of two exactly (LEGAL-74)")
{
    // `p.a` is 0.25 and `p.b` 0.75, so `p.a * 8.0` is 2.0
    struct one_case
    {
        cc::string_view call;
        f32 exact;
    };
    one_case const cases[] = {
        {"pow(p.a * 8.0, 10.0)", 1024.0f},
        {"pow(p.a * 8.0, 0.0)", 1.0f},
        {"pow(p.b, 1.0)", 0.75f},
        {"pow(p.b, 2.0)", 0.5625f},
        {"pow(p.a * 8.0, 0.5 + 2.5)", 8.0f},
        {"pow(p.a * 8.0, 127.0)", 170141183460469231731687303715884105728.0f},
        {"pow(p.a * 4.0, 256.0)", 1.0f},
        {"pow(p.b, 128.0)", -1.0f},
        {"pow(p.b, 255.0)", -1.0f},
        {"pow(p.b + 0.5, 256.0)", -1.0f},
    };
    for (auto const& c : cases)
    {
        auto const r = run_both(cc::format("@pixel fun ps(p: frag) -> target:\n"
                                           "    return {{\n"
                                           "        color = float4({}, 0.0, 0.0, 1.0)\n"
                                           "    }}\n",
                                           c.call));
        REQUIRE(r.structured.status == run_status::ok).dump("call", c.call);
        CHECK(!r.dump.contains("(call pow")).dump("call", c.call).dump("core", r.dump);
        CHECK(r.core == r.structured).dump("call", c.call).dump("core", r.dump);
        if (c.exact >= 0.0f)
            CHECK(r.core.result.leaves[0].as_float() == c.exact).dump("call", c.call);
    }
}

TEST("sgl legalize - a lowered pow of a vector is the chain of the vectors, each lane its own product (LEGAL-74)")
{
    auto const r = run_both("@pixel fun ps(p: frag) -> target:\n"
                            "    let v = float3(p.a * 8.0, p.b, p.a + p.b)\n"
                            "    return {\n"
                            "        color = float4(..pow(v, float3(3.0)), 1.0)\n"
                            "    }\n");
    REQUIRE(r.structured.status == run_status::ok);
    CHECK(!r.dump.contains("(call pow")).dump("core", r.dump);
    CHECK(r.core == r.structured).dump("core", r.dump);
    CHECK(r.core.result.leaves[0].as_float() == 8.0f);
    CHECK(r.core.result.leaves[2].as_float() == 1.0f);
}

TEST("sgl legalize - a base that is no local is bound once ahead of its chain (LEGAL-74)")
{
    // the buffer's element 1 is 1.5, read once whatever the chain's length, and the store after it still runs
    auto const r = run_both("binding store:\n"
                            "    data: mut buffer[float]\n"
                            "    counts: mut buffer[int]\n"
                            "\n"
                            "@pixel fun ps(p: frag){store} -> target:\n"
                            "    let x = pow(store.data[int(p.a * 4.0)], 5.0)\n"
                            "    store.data[0] = x\n"
                            "    return {\n"
                            "        color = float4(x, 0.0, 0.0, 1.0)\n"
                            "    }\n");
    REQUIRE(r.structured.status == run_status::ok);
    CHECK(!r.dump.contains("(call pow")).dump("core", r.dump);
    CHECK(r.core == r.structured).dump("core", r.dump);
    CHECK(r.core.result.leaves[0].as_float() == 1.5f * 1.5f * 1.5f * 1.5f * 1.5f);
}

TEST("sgl guards - report still flags pow of a negative base ahead of its chain, and define runs it on a base of 1")
{
    // `p.a - 1.0` is -0.75: no value by EVAL-87, whatever chain the exponent of 3 lowers to
    constexpr cc::string_view program = "@pixel fun ps(p: frag) -> target:\n"
                                        "    return {\n"
                                        "        color = float4(pow(p.a - 1.0, 3.0), 0.0, 0.0, 1.0)\n"
                                        "    }\n";
    auto const reported = run_both(program, undefined_guard::report);
    CHECK(reported.structured.status == run_status::program_error);
    CHECK(reported.core.status == run_status::discarded).dump("core", reported.dump);
    CHECK(!reported.dump.contains("(call pow")).dump("core", reported.dump);
    REQUIRE(reported.core.printed.size() == 1);
    CHECK(reported.core.printed[0].values[0].leaves[0].as_float() == -0.75f);
    CHECK(reported.core.printed[0].values[1].leaves[0].as_float() == 3.0f);

    auto const defined = run_both(program, undefined_guard::define);
    REQUIRE(defined.core.status == run_status::ok).dump("core", defined.dump);
    CHECK(!defined.dump.contains("(call pow")).dump("core", defined.dump);
    CHECK(defined.core.result.leaves[0].as_float() == 1.0f);

    // a base that has a value runs alike guarded and not
    auto const good = run_both("@pixel fun ps(p: frag) -> target:\n"
                               "    return {\n"
                               "        color = float4(pow(p.b, 3.0), 0.0, 0.0, 1.0)\n"
                               "    }\n",
                               undefined_guard::abort);
    CHECK(good.core == good.structured).dump("core", good.dump);
}
