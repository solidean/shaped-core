#include "flat-test-support.hh"

#include <babel-data/shader/dxil_container.hh>
#include <babel-data/shader/llvm37.hh>
#include <babel-data/shader/llvm_bitstream.hh>
#include <clean-core/math/bit.hh>
#include <shaped-graphics-language/check/dump.hh>
#include <shaped-graphics-language/driver/compile_to_text.hh>
#include <shaped-graphics-language/ir/dxil/impl/llvm.hh>
#include <shaped-graphics-language/ir/ir.hh>

using namespace sgl_test;
using namespace sgl::check;

// EMIT-300 and LEGAL-74: `pow` of a constant `-n`, `n + 0.5` or `-(n + 0.5)` is EMIT-294's chain with a square root
// and a division, in the form the float guarantee takes, on every target, both native routes and the interpreter.

namespace
{
/// One exponent of the tests and what EMIT-300 writes for it.
struct exponent
{
    cc::string_view spelled;
    /// No form: the target's own `pow` stays.
    bool is_kept = false;
    bool has_half = false;
    bool is_negative = false;
    i32 n = 0;
};

constexpr exponent k_exponents[] = {
    {.spelled = "0.5", .has_half = true},
    {.spelled = "-0.5", .has_half = true, .is_negative = true},
    {.spelled = "-1.0", .is_negative = true, .n = 1},
    {.spelled = "-2.0", .is_negative = true, .n = 2},
    {.spelled = "-256.0", .is_negative = true, .n = 256},
    {.spelled = "2.5", .has_half = true, .n = 2},
    {.spelled = "-2.5", .has_half = true, .is_negative = true, .n = 2},
    {.spelled = "256.5", .has_half = true, .n = 256},
    {.spelled = "257.0", .is_kept = true},
    {.spelled = "-257.0", .is_kept = true},
    {.spelled = "0.25", .is_kept = true},
};

constexpr float_level k_levels[] = {float_level::fast, float_level::specials, float_level::precise, float_level::ieee};

[[nodiscard]] bool takes_rsqrt(exponent const& x, float_level level)
{
    return !x.is_kept && x.has_half && x.is_negative && u8(level) < u8(float_level::precise);
}
[[nodiscard]] bool takes_sqrt(exponent const& x, float_level level)
{
    return !x.is_kept && x.has_half && !takes_rsqrt(x, level);
}
[[nodiscard]] bool divides(exponent const& x, float_level level)
{
    return !x.is_kept && x.is_negative && !(x.n == 0 && takes_rsqrt(x, level));
}

/// `pow` of a scalar float, a float vector and a half, each to the exponent `e`.
[[nodiscard]] cc::string program_of(cc::string_view e)
{
    return cc::format("require shader_f16\n"
                      "\n"
                      "binding work:\n"
                      "    values: mut buffer[float4]\n"
                      "\n"
                      "@compute(64) fun cs(@thread_id id: int3){{work}}:\n"
                      "    let v = work.values[id.x]\n"
                      "    let h = half(v.w)\n"
                      "    let a = pow(v.x, {0}) + float(pow(h, half({0})))\n"
                      "    work.values[id.x] = pow(v, float4({0})) + float4(a, 0.0, 0.0, 0.0)\n",
                      e);
}

/// `source` compiled for `t` at `level`; an error where the target does not keep the level.
[[nodiscard]] cc::result<sgl::emitted_source, cc::string> compiled(cc::string_view source,
                                                                   sgl::emit::target t,
                                                                   float_level level,
                                                                   sgl::emit::native_route route)
{
    return sgl::compile_to_text({.source = source,
                                 .entry_point = "cs",
                                 .target = t,
                                 .float_floor = level,
                                 .device_features = feature_set(feature::shader_f16),
                                 .native = route});
}

/// Whether `words`, a SPIR-V module, calls instruction `instruction` of an extended set, GLSL.std.450's.
[[nodiscard]] bool calls_extended(cc::span<u32 const> words, u32 instruction)
{
    for (auto at = isize(5); at < words.size() && (words[at] >> 16) > 0; at += isize(words[at] >> 16))
        if ((words[at] & 0xffffu) == 12 && at + 4 < words.size() && words[at + 4] == instruction) // OpExtInst
            return true;
    return false;
}

/// Whether `program`, the text of the native program, holds the maths operation `op`.
[[nodiscard]] bool holds(cc::string_view program, sgl::ir::math op)
{
    return program.contains(cc::format(" math.{} ", int(op)));
}

/// The flags of every float binop in `dxil`, the DXIL container SGL wrote.
[[nodiscard]] cc::vector<u32> binop_flags_of(cc::span<std::byte const> dxil)
{
    auto const c = babel::dxil::read(dxil);
    REQUIRE(c.has_value());
    auto const* const part = c.value().part_named("DXIL");
    REQUIRE(part != nullptr);
    auto const p = babel::dxil::program_of(*part);
    REQUIRE(p.has_value());
    auto const bc = babel::llvm::read_bitstream(p.value().bitcode);
    REQUIRE(bc.has_value());
    auto const m = babel::llvm37::read(bc.value());
    REQUIRE(m.has_value());
    auto flags = cc::vector<u32>();
    for (auto const& f : m.value().functions)
        if (f.body >= 0)
            for (auto const& i : m.value().bodies[f.body].instructions)
                if (i.code == babel::llvm37::inst_code::binop)
                    flags.push_back(i.flags);
    return flags;
}

constexpr cc::string_view k_edges = "struct frag:\n"
                                    "    a: float\n"
                                    "    b: float\n"
                                    "\n"
                                    "@pixel struct target:\n"
                                    "    color: float4\n"
                                    "\n";

struct runs
{
    outcome structured;
    outcome core;
    cc::string dump;
};

/// `color = float4(<call>, ...)` of a pixel entry point at `level`, as it is and legalized, run on `test_inputs`:
/// `p.a` is 0.25 and `p.b` 0.75.
[[nodiscard]] runs run_both(cc::string_view call, float_level level)
{
    cc::string_view const attributes[] = {"", "@float(.specials) ", "@float(.precise) ", "@float(.ieee) "};
    auto const body = cc::format("require shader_f16\n"
                                 "\n"
                                 "{}"
                                 "{}@pixel fun ps(p: frag) -> target:\n"
                                 "    return {{\n"
                                 "        color = float4({}, 0.0, 0.0, 1.0)\n"
                                 "    }}\n",
                                 k_edges, attributes[u8(level)], call);
    auto const checked = check_sources(read_prelude(), body);
    REQUIRE(reports_of(checked) == "").dump("call", call);
    REQUIRE(checked.module.entry_points.size() == 1);
    auto const& m = checked.module;
    auto const& e = m.entry_points[0];
    REQUIRE(e.float_guarantee == level);
    auto const core = legalize(m, e, {});
    CHECK(!find_core_violation(m, core).has_value());
    return {.structured = interpret(m, e, test_inputs(m)),
            .core = interpret(m, core, test_inputs(m)),
            .dump = dump_entry_point(m, core)};
}
} // namespace

TEST("sgl emit - pow of -n, n + 0.5 and -(n + 0.5) is a chain, a root and a division on every text target (EMIT-300)")
{
    for (auto const& x : k_exponents)
    {
        auto const source = program_of(x.spelled);
        for (auto const level : k_levels)
            for (auto const t : sgl::emit::all_targets())
            {
                auto const r = compiled(source, t, level, sgl::emit::native_route::text);
                if (r.has_error() && r.error().contains("float-guarantee-not-kept"))
                    continue; // WGSL keeps `.fast` alone, MSL up to `.precise`
                REQUIRE(r.has_value()).dump("exponent", x.spelled).dump("error", r.has_error() ? r.error() : "");
                auto const& text = r.value().text;
                auto const is_wgsl = t == sgl::emit::target::wgsl;
                auto const rsqrt = is_wgsl ? "inverseSqrt(" : "rsqrt(";
                // `rsqrt(` holds `sqrt(`, and WGSL's `inverseSqrt(` does not
                auto const has_sqrt
                    = is_wgsl ? text.contains("sqrt(") : text.contains(" sqrt(") || text.contains("(sqrt(");
                auto const where
                    = cc::format("pow(x, {}) at level {} on {}", x.spelled, u8(level), sgl::emit::to_string(t));
                CHECK(text.contains("pow(") == x.is_kept).dump("case", where).dump("text", text);
                CHECK(text.contains(rsqrt) == takes_rsqrt(x, level)).dump("case", where).dump("text", text);
                CHECK(has_sqrt == takes_sqrt(x, level)).dump("case", where).dump("text", text);
                if (divides(x, level))
                    CHECK(text.contains(" / ")).dump("case", where).dump("text", text);
            }
    }
}

TEST("sgl emit - SGL's own DXIL and SPIR-V write EMIT-300's square root, rsqrt and division, and no pow (EMIT-300)")
{
    constexpr auto k_pow = 26u, k_exp2 = 29u, k_log2 = 30u, k_sqrt = 31u, k_inverse_sqrt = 32u; // GLSL.std.450
    for (auto const& x : k_exponents)
    {
        auto const source = program_of(x.spelled);
        for (auto const level : k_levels)
        {
            auto const dxil = compiled(source, sgl::emit::target::hlsl_dx12, level, sgl::emit::native_route::require);
            REQUIRE(dxil.has_value()).dump("exponent", x.spelled).dump("error", dxil.has_error() ? dxil.error() : "");
            CHECK(!dxil.value().dxil.empty());
            auto const& program = dxil.value().text;
            auto const where = cc::format("pow(x, {}) at level {}", x.spelled, u8(level));
            CHECK(holds(program, sgl::ir::math::pow) == x.is_kept).dump("case", where).dump("program", program);
            CHECK(holds(program, sgl::ir::math::inverse_sqrt) == takes_rsqrt(x, level))
                .dump("case", where)
                .dump("program", program);
            CHECK(holds(program, sgl::ir::math::sqrt) == takes_sqrt(x, level)).dump("case", where).dump("program", program);
            CHECK(program.contains(" fdiv") == divides(x, level)).dump("case", where).dump("program", program);

            auto const spirv = compiled(source, sgl::emit::target::hlsl_vulkan, level, sgl::emit::native_route::require);
            REQUIRE(spirv.has_value()).dump("exponent", x.spelled);
            auto const words = cc::span<u32 const>(spirv.value().spirv);
            REQUIRE(!words.empty());
            CHECK((calls_extended(words, k_pow) || calls_extended(words, k_exp2)) == x.is_kept)
                .dump("case", where)
                .dump("program", program);
            CHECK((!calls_extended(words, k_log2) || x.is_kept)).dump("case", where).dump("program", program);
            CHECK(calls_extended(words, k_inverse_sqrt) == takes_rsqrt(x, level)).dump("case", where).dump("program", program);
            CHECK(calls_extended(words, k_sqrt) == takes_sqrt(x, level)).dump("case", where).dump("program", program);
        }
    }
}

TEST("sgl dxil - the division of pow(x, -1.0) takes a reciprocal at .fast and .specials, and divides fully above "
     "(EMIT-300)")
{
    using sgl::ir::dxil::impl::fp_flags;
    auto const fast = u32(fp_flags::unsafe_algebra | fp_flags::no_nans | fp_flags::no_infs | fp_flags::no_signed_zeros
                          | fp_flags::allow_reciprocal);
    u32 const expected[] = {fast, u32(fp_flags::allow_reciprocal), 0, 0};
    constexpr auto source = "binding io:\n"
                            "    values: mut buffer[float]\n"
                            "\n"
                            "@compute(64) fun cs(@thread_id id: int3){io}:\n"
                            "    io.values[id.x] = pow(io.values[id.x], -1.0)\n";
    for (auto const level : k_levels)
    {
        auto const e = compiled(source, sgl::emit::target::hlsl_dx12, level, sgl::emit::native_route::require);
        REQUIRE(e.has_value()).dump("error", e.has_error() ? e.error() : cc::string());
        auto const flags = binop_flags_of(e.value().dxil);
        REQUIRE(flags.size() == 1).dump("level", u8(level)).dump("program", e.value().text); // the division alone
        CHECK(flags[0] == expected[u8(level)]).dump("level", u8(level));
    }
}

TEST("sgl legalize - EMIT-300's forms compute what the interpreter gives pow, at every level (LEGAL-74)")
{
    struct one_case
    {
        cc::string_view call;
        /// -1 where only the two runs are compared.
        f32 exact;
        /// Whether the structured run's pow is the form the level writes, bit for bit.
        bool is_same_form_at_fast = true;
    };
    one_case const cases[] = {
        {"pow(p.a, 0.5)", 0.5f},
        {"pow(p.a, -0.5)", 2.0f},
        {"pow(p.a * 8.0, -1.0)", 0.5f},
        {"pow(p.a * 8.0, -2.0)", 0.25f},
        {"pow(p.a * 8.0, -10.0)", 1.0f / 1024.0f},
        {"pow(p.a * 4.0, -256.0)", 1.0f},
        {"pow(p.a * 2.0, -126.0)", 85070591730234615865843651857942052864.0f},
        {"pow(p.a, 2.5)", 0.03125f},
        {"pow(p.a, -2.5)", 32.0f},
        {"pow(p.a * 4.0, 256.5)", 1.0f},
        {"pow(p.a * 4.0, -(256.0 + 0.5))", 1.0f},
        {"pow(p.b, -3.0)", -1.0f},
        {"pow(p.b, 1.5)", -1.0f},
        {"pow(p.b, 0.5)", -1.0f},
        {"pow(p.b, -0.5)", -1.0f, false},
        {"pow(p.b, -1.5)", -1.0f, false},
        {"float(pow(half(p.a), half(-2.5)))", 32.0f},
        {"float(pow(half(p.b), half(2.5)))", -1.0f},
        {"float(pow(half(p.b), half(-7.0)))", -1.0f},
        {"pow(float2(p.a, p.a * 64.0), float2(-0.5)).y", 0.25f},
        {"float(pow(half2(half(p.a), half(p.b)), half2(1.5)).x)", 0.125f},
    };
    for (auto const level : k_levels)
        for (auto const& c : cases)
        {
            auto const r = run_both(c.call, level);
            auto const where = cc::format("{} at level {}", c.call, u8(level));
            REQUIRE(r.structured.status == run_status::ok).dump("call", c.call);
            REQUIRE(r.core.status == run_status::ok).dump("call", c.call);
            CHECK(!r.dump.contains("(call pow")).dump("case", where).dump("core", r.dump);
            if (u8(level) >= u8(float_level::precise) || c.is_same_form_at_fast)
                CHECK(r.core == r.structured).dump("case", where).dump("core", r.dump);
            if (c.exact >= 0.0f)
                CHECK(r.core.result.leaves[0].as_float() == c.exact).dump("case", where).dump("core", r.dump);
        }
}

TEST("sgl legalize - pow(-0, n + 0.5) is +0 at .ieee for odd and even n, and sqrt(-0) below it (EMIT-300)")
{
    // `-(p.a - p.a)` is -0
    for (auto const level : k_levels)
    {
        auto const root = run_both("pow(-(p.a - p.a), 0.5)", level);
        REQUIRE(root.core.status == run_status::ok);
        auto const bits = cc::bit_cast<u32>(root.core.result.leaves[0].as_float());
        if (level == float_level::ieee)
        {
            CHECK(bits == 0u).dump("core", root.dump);
            CHECK(root.core == root.structured).dump("core", root.dump);
        }
        else
            CHECK(bits == 0x80000000u).dump("level", u8(level)).dump("core", root.dump); // sqrt(-0), as a target gives it
    }
    // the chain of an odd n is -0 and of an even one +0, the root -0: the 0 added after the product makes both +0
    for (auto const call : {"pow(-(p.a - p.a), 1.5)", "pow(-(p.a - p.a), 2.5)", "pow(-(p.a - p.a), 255.5)",
                            "pow(-(p.a - p.a), 256.5)", "float(pow(-half(p.a - p.a), half(1.5)))"})
    {
        auto const r = run_both(call, float_level::ieee);
        REQUIRE(r.core.status == run_status::ok);
        CHECK(cc::bit_cast<u32>(r.core.result.leaves[0].as_float()) == 0u).dump("call", call).dump("core", r.dump);
        CHECK(r.core == r.structured).dump("call", call).dump("core", r.dump);
    }
}

TEST("sgl legalize - an exponent EMIT-300 does not write, or a vector of two forms, keeps its pow (LEGAL-74)")
{
    cc::string_view const kept[] = {
        "pow(p.b, 0.25)",
        "pow(p.b, 0.75)",
        "pow(p.b, 257.0)",
        "pow(p.b, -257.0)",
        "pow(p.b, 257.5)",
        "pow(p.b, -0.25)",
        "pow(float2(p.a, p.b), float2(0.5, -0.5)).x",
        "pow(float2(p.a, p.b), float2(2.0, 2.5)).x",
    };
    for (auto const level : k_levels)
        for (auto const call : kept)
        {
            auto const r = run_both(call, level);
            CHECK(r.dump.contains("(call pow")).dump("call", call).dump("core", r.dump);
            CHECK(r.core == r.structured).dump("call", call);
        }
}

TEST("sgl legalize - EMIT-300's forms follow the entry point's float guarantee in the core tree (LEGAL-74)")
{
    for (auto const level : k_levels)
    {
        auto const strict = u8(level) >= u8(float_level::precise);
        auto const inverse = run_both("pow(p.b, -2.5)", level);
        CHECK(inverse.dump.contains("inverse_sqrt") == !strict).dump("level", u8(level)).dump("core", inverse.dump);
        CHECK(inverse.dump.contains("(call sqrt") == strict).dump("level", u8(level)).dump("core", inverse.dump);
        auto const root = run_both("pow(p.b, 0.5)", level);
        CHECK(root.dump.contains("(call sqrt")).dump("core", root.dump);
        CHECK(root.dump.contains("(call add (call sqrt") == (level == float_level::ieee))
            .dump("level", u8(level))
            .dump("core", root.dump);
    }
}

TEST("sgl emit - .ieee's 0 added to the root of pow(x, 0.5) stands in every route's output, and nowhere below "
     "(EMIT-300)")
{
    auto const count = [](cc::string_view text, cc::string_view word)
    {
        auto n = 0;
        for (auto at = text.find(word); at >= 0; at = text.find(word, at + word.size()))
            ++n;
        return n;
    };
    auto const source = program_of("0.5");
    // the scalar, the half and the vector each add one 0
    for (auto const route : {sgl::emit::native_route::text, sgl::emit::native_route::require})
        for (auto const t : {sgl::emit::target::hlsl_dx12, sgl::emit::target::hlsl_vulkan})
        {
            auto const precise = compiled(source, t, float_level::precise, route);
            auto const ieee = compiled(source, t, float_level::ieee, route);
            REQUIRE(precise.has_value());
            REQUIRE(ieee.has_value());
            auto const word = route == sgl::emit::native_route::text ? cc::string_view(" + ") : cc::string_view(" fadd ");
            CHECK(count(ieee.value().text, word) == count(precise.value().text, word) + 3)
                .dump("target", sgl::emit::to_string(t))
                .dump("precise", precise.value().text)
                .dump("ieee", ieee.value().text);
        }
}
