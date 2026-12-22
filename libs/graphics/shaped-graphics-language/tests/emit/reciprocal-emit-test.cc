#include "../check/check-test-support.hh"

#include <babel-data/shader/dxil_container.hh>
#include <babel-data/shader/llvm37.hh>
#include <babel-data/shader/llvm_bitstream.hh>
#include <shaped-graphics-language/driver/compile_to_text.hh>

using namespace sgl_test;
using sgl::check::feature;
using sgl::check::float_level;
using sgl::emit::native_route;
using sgl::emit::target;

// EMIT-305: SGL's own DXIL and SPIR-V write a float division by a constant as a product by its reciprocal, rounded once
// to the divisor's type: at `.fast` and `.specials` for every constant, at `.precise` and `.ieee` for a power of two,
// whose reciprocal is exact.
// A divisor that is a denormal, or whose reciprocal is no normal number, and a divisor that is not constant, keep the
// division on both routes alike.

namespace
{
constexpr cc::string_view k_levels[] = {"", "@float(.specials) ", "@float(.precise) ", "@float(.ieee) "};

/// `expression` as the one value an entry point at `level` stores, of `v`, a float4, `h`, a half4, `d`, a double and
/// `i`, an int, read from buffers; `over` is a division a call binds.
[[nodiscard]] cc::string program_of(cc::string_view type, cc::string_view expression, cc::string_view level)
{
    return cc::format("require shader_f16, shader_f64, float_specials, float_denormals\n"
                      "\n"
                      "binding work:\n"
                      "    floats: mut buffer[float4]\n"
                      "    halves: mut buffer[half4]\n"
                      "    doubles: mut buffer[double]\n"
                      "    ints: mut buffer[int]\n"
                      "    result: mut buffer[{0}]\n"
                      "\n"
                      "const five = 2.0 + 3.0\n"
                      "\n"
                      "fun over(x: float, by: float) => x / by\n"
                      "\n"
                      "{2}@compute(64) fun cs(@thread_id id: int3){{work}}:\n"
                      "    let v = work.floats[id.x]\n"
                      "    let h = work.halves[id.x]\n"
                      "    let d = work.doubles[id.x]\n"
                      "    let i = work.ints[id.x]\n"
                      "    work.result[id.x] = {1}\n",
                      type, expression, level);
}

struct routes
{
    /// The program both native routes write, as the DXIL route's and the SPIR-V route's own text states it.
    cc::string dxil_program;
    cc::string spirv_program;
    cc::vector<std::byte> dxil;
    cc::vector<u32> spirv;
};

[[nodiscard]] routes compiled(cc::string_view source)
{
    auto const features = sgl::check::feature_set(feature::shader_f16, feature::shader_f64) | feature::float_specials
                        | feature::float_denormals;
    auto const dxil = sgl::compile_to_text({.source = source,
                                            .entry_point = "cs",
                                            .target = target::hlsl_dx12,
                                            .device_features = features,
                                            .native = native_route::require});
    auto const spirv = sgl::compile_to_text({.source = source,
                                             .entry_point = "cs",
                                             .target = target::hlsl_vulkan,
                                             .device_features = features,
                                             .native = native_route::require});
    REQUIRE(dxil.has_value()).dump("error", dxil.has_error() ? dxil.error() : cc::string()).dump("source", source);
    REQUIRE(spirv.has_value()).dump("error", spirv.has_error() ? spirv.error() : cc::string()).dump("source", source);
    return {.dxil_program = dxil.value().text,
            .spirv_program = spirv.value().text,
            .dxil = dxil.value().dxil,
            .spirv = spirv.value().spirv};
}

/// How many float divisions and products `dxil`, a DXIL container SGL wrote, holds.
struct dxil_counts
{
    int divisions = 0;
    int products = 0;
};

[[nodiscard]] dxil_counts counted_dxil(cc::span<std::byte const> dxil)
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
    auto counts = dxil_counts();
    for (auto const& f : m.value().functions)
        if (f.body >= 0)
            for (auto const& i : m.value().bodies[f.body].instructions)
            {
                auto const kind = m.value().types[i.type].kind;
                auto const is_float = kind == babel::llvm37::type_kind::half || kind == babel::llvm37::type_kind::float_
                                   || kind == babel::llvm37::type_kind::double_;
                if (i.code != babel::llvm37::inst_code::binop || !is_float)
                    continue;
                counts.divisions += i.sub == 4 ? 1 : 0; // a float's division is LLVM's sdiv code
                counts.products += i.sub == 2 ? 1 : 0;
            }
    return counts;
}

/// How many instructions of `opcode` `words`, a SPIR-V module, holds.
[[nodiscard]] int counted_spirv(cc::span<u32 const> words, u32 opcode)
{
    auto count = 0;
    for (auto at = isize(5); at < words.size() && (words[at] >> 16) > 0; at += isize(words[at] >> 16))
        count += (words[at] & 0xffffu) == opcode ? 1 : 0;
    return count;
}

constexpr u32 k_op_fdiv = 136;
constexpr u32 k_op_fmul = 133;
constexpr u32 k_op_vector_times_scalar = 142;

/// Whether `words` holds an `OpConstant` whose first word is `bits`: a float's or a half's, or a double's low word.
[[nodiscard]] bool holds_constant(cc::span<u32 const> words, u32 bits)
{
    for (auto at = isize(5); at < words.size() && (words[at] >> 16) > 0; at += isize(words[at] >> 16))
        if ((words[at] & 0xffffu) == 43 && (words[at] >> 16) >= 4 && words[at + 3] == bits) // OpConstant
            return true;
    return false;
}

/// One division of the tests: what the entry point stores, and the reciprocal bits each lane multiplies by where it
/// becomes a product, as the program's text spells them, none where the division stays at every level.
struct division
{
    cc::string_view type;
    cc::string_view expression;
    cc::string_view reciprocals[4] = {};
    /// The SPIR-V constant of each reciprocal, a double's by its low word; 0 for one not looked for.
    u32 spirv_bits[4] = {};
    /// Why the case is here.
    cc::string_view why;
    /// Every lane a power of two, whose reciprocal is exact, so it is a product at `.precise` and `.ieee` too.
    bool is_exact = false;
};

constexpr division k_divisions[] = {
    {"float", "v.x / 5.0", {"0x3e4ccccd"}, {0x3e4ccccdu}, "a literal divisor"},
    {"float", "v.x / (2.0 + 3.0)", {"0x3e4ccccd"}, {0x3e4ccccdu}, "a divisor folded from literals"},
    {"float", "v.x / five", {"0x3e4ccccd"}, {0x3e4ccccdu}, "a const divisor"},
    {"float", "over(v.x, 5.0)", {"0x3e4ccccd"}, {0x3e4ccccdu}, "an inlined call's argument bound to a constant"},
    {"float", "v.x / 2.0e-38", {"0x7e167699"}, {0x7e167699u}, "a tiny normal divisor whose reciprocal is normal"},
    {"float4",
     "v / float4(3.0, 5.0, 7.0, 9.0)",
     {"0x3eaaaaab", "0x3e4ccccd", "0x3e124925", "0x3de38e39"},
     {0x3eaaaaabu, 0x3e4ccccdu, 0x3e124925u, 0x3de38e39u},
     "a vector of its own divisor per lane"},
    {"float4", "v / 6.0", {"0x3e2aaaab"}, {0x3e2aaaabu}, "a scalar divisor of a vector, one per lane"},
    {"half4", "h / half(3.0)", {"0x3555"}, {0x3555u}, "a half's reciprocal, rounded once to a half"},
    {"double", "d / 3.0", {"0x3fd5555555555555"}, {0x55555555u}, "a double's reciprocal"},
    {"float2",
     "v.xy / float2(4.0, 5.0)",
     {"0x3e800000", "0x3e4ccccd"},
     {0x3e800000u, 0x3e4ccccdu},
     "a vector of a power of two and a lane that is none, a division whole at .precise and .ieee"},
    // a power of two, a product at every level
    {"float", "v.x / 4.0", {"0x3e800000"}, {0x3e800000u}, "a power of two", true},
    {"float", "v.x / -0.5", {"0xc0000000"}, {0xc0000000u}, "a negative power of two below one", true},
    {"float", "v.x / 8.507059173e37", {"0x800000"}, {0x00800000u}, "2^126, whose reciprocal is the least normal", true},
    {"float4",
     "v / float4(2.0, 4.0, 0.5, 8.0)",
     {"0x3f000000", "0x3e800000", "0x40000000", "0x3e000000"},
     {0x3f000000u, 0x3e800000u, 0x40000000u, 0x3e000000u},
     "a vector of powers of two",
     true},
    {"half4", "h / half(8.0)", {"0x3000"}, {0x3000u}, "a half's power of two", true},
    {"double", "d / 0.25", {"0x4010000000000000"}, {}, "a double's power of two", true},
    // the division stays at every level
    {"float", "v.x / v.y", {}, {}, "a divisor that is not constant"},
    {"float", "v.x / 0.0", {}, {}, "a zero divisor"},
    {"float", "v.x / 3.0e38", {}, {}, "a reciprocal that is a denormal"},
    {"float", "v.x / 1.7014118346e38", {}, {}, "2^127, a power of two whose reciprocal is a denormal"},
    {"float", "v.x / 1.0e-39", {}, {}, "a denormal divisor"},
    {"float", "v.x / 5.877471754e-39", {}, {}, "2^-127, a denormal power of two, whose reciprocal would be normal"},
    {"float2", "v.xy / float2(5.0, 0.0)", {}, {}, "a vector of one zero lane, which stays a division whole"},
    {"float2", "v.xy / float2(5.0, 3.0e38)", {}, {}, "a vector of one lane whose reciprocal is a denormal"},
    {"half4", "h / half(20000.0)", {}, {}, "a half divisor past 2^14, whose reciprocal is a half's denormal"},
    {"double", "d / 1.0e308f64", {}, {}, "a double divisor whose reciprocal is a double's denormal"},
};

[[nodiscard]] bool is_product(division const& c)
{
    return !c.reciprocals[0].empty();
}

/// That `c` compiled at `level` is a product by its reciprocals on both routes, or a division on both.
void check_case(division const& c, cc::string_view level, bool takes_product)
{
    auto const r = compiled(program_of(c.type, c.expression, level));
    auto const where = cc::format("{} at {}", c.why, level);
    auto const dxil = counted_dxil(r.dxil);
    auto const spirv_divisions = counted_spirv(r.spirv, k_op_fdiv);
    if (!takes_product)
    {
        CHECK(dxil.divisions > 0).dump("case", where).dump("program", r.dxil_program);
        CHECK(spirv_divisions > 0).dump("case", where).dump("program", r.spirv_program);
        CHECK(r.spirv_program.contains(" fdiv ")).dump("case", where).dump("program", r.spirv_program);
        for (auto k = 0; k < 4 && !c.reciprocals[k].empty(); ++k)
            CHECK(!r.spirv_program.contains(c.reciprocals[k])).dump("case", where).dump("program", r.spirv_program);
        return;
    }
    CHECK(dxil.divisions == 0).dump("case", where).dump("program", r.dxil_program);
    CHECK(dxil.products > 0).dump("case", where).dump("program", r.dxil_program);
    CHECK(spirv_divisions == 0).dump("case", where).dump("program", r.spirv_program);
    CHECK(counted_spirv(r.spirv, k_op_fmul) + counted_spirv(r.spirv, k_op_vector_times_scalar) > 0)
        .dump("case", where)
        .dump("program", r.spirv_program);
    for (auto k = 0; k < 4 && !c.reciprocals[k].empty(); ++k)
    {
        CHECK(r.dxil_program.contains(c.reciprocals[k])).dump("case", where).dump("program", r.dxil_program);
        CHECK(r.spirv_program.contains(c.reciprocals[k])).dump("case", where).dump("program", r.spirv_program);
        if (c.spirv_bits[k] != 0)
            CHECK(holds_constant(r.spirv, c.spirv_bits[k])).dump("case", where).dump("lane", k);
    }
}
} // namespace

TEST("sgl emit - at .fast and .specials a float division by a constant is a product by its reciprocal on both native "
     "routes (EMIT-305)")
{
    for (auto level = 0; level < 2; ++level)
        for (auto const& c : k_divisions)
            check_case(c, k_levels[level], is_product(c));
}

TEST("sgl emit - at .precise and .ieee a division by a power of two is a product, and by any other constant a division "
     "(EMIT-305)")
{
    for (auto level = 2; level < 4; ++level)
        for (auto const& c : k_divisions)
            check_case(c, k_levels[level], c.is_exact);
}

TEST("sgl emit - an integer division by a constant stays a division at .fast (EMIT-305)")
{
    auto const r = compiled(program_of("int", "i / 5", k_levels[0]));
    CHECK(r.dxil_program.contains(" sdiv ")).dump("program", r.dxil_program);
    CHECK(r.spirv_program.contains(" sdiv ")).dump("program", r.spirv_program);
    CHECK(!r.spirv_program.contains(" fmul ")).dump("program", r.spirv_program);
    CHECK(counted_spirv(r.spirv, 135) == 1); // OpSDiv
}

TEST("sgl emit - a division by a constant folds with what it divides, before and after the reciprocal (EMIT-305)")
{
    // `.fast` reassociates, so `(v * 10) / 5` is `v * 2` (EMIT-301), and a constant divided by a constant folds whole
    auto const scaled = compiled(program_of("float", "(v.x * 10.0) / 5.0", k_levels[0]));
    CHECK(scaled.spirv_program.contains(" 0x40000000")).dump("program", scaled.spirv_program);
    CHECK(counted_spirv(scaled.spirv, k_op_fmul) == 1);
    CHECK(counted_dxil(scaled.dxil).products == 1).dump("program", scaled.dxil_program);
    // the reciprocal of the inner division and the outer product: `(v / 4) * 8` is `v * 2`, and `v / 5 / 2` is `v * 0.1`
    auto const twice = compiled(program_of("float", "(v.x / 4.0) * 8.0", k_levels[0]));
    CHECK(twice.spirv_program.contains(" 0x40000000")).dump("program", twice.spirv_program);
    CHECK(counted_spirv(twice.spirv, k_op_fmul) == 1).dump("program", twice.spirv_program);
    auto const chained = compiled(program_of("float", "v.x / 5.0 / 2.0", k_levels[0]));
    CHECK(counted_spirv(chained.spirv, k_op_fdiv) == 0).dump("program", chained.spirv_program);
    CHECK(counted_spirv(chained.spirv, k_op_fmul) == 1).dump("program", chained.spirv_program);
    CHECK(counted_dxil(chained.dxil).products == 1).dump("program", chained.dxil_program);
    // two constants fold at every level, as one IEEE division (EVAL-153), and never as a product
    for (auto const level : k_levels)
    {
        auto const folded = compiled(program_of("float", "v.x + 1.0 / 3.0", level));
        CHECK(folded.spirv_program.contains("0x3eaaaaab")).dump("level", level).dump("program", folded.spirv_program);
        CHECK(counted_spirv(folded.spirv, k_op_fdiv) == 0).dump("level", level);
        CHECK(counted_spirv(folded.spirv, k_op_fmul) == 0).dump("level", level);
    }
}

TEST("sgl emit - a vector of constants divided by a vector of constants is never a product by the reciprocal, half and "
     "double too (EMIT-305)")
{
    // an inlined call binds both vectors, so no fold on the tree takes them; only a float's lanes fold in the IR, and a
    // half's or a double's stay the one division they are: 5 / 3 is half 0x3eab, where 5 times 1/3's half is 0x3eaa
    for (auto const level : k_levels)
    {
        auto const source = cc::format("require shader_f16, shader_f64\n"
                                       "\n"
                                       "binding work:\n"
                                       "    halves: mut buffer[half2]\n"
                                       "    doubles: mut buffer[double2]\n"
                                       "\n"
                                       "fun hover(x: half2, by: half2) => x / by\n"
                                       "fun dover(x: double2, by: double2) => x / by\n"
                                       "\n"
                                       "{}@compute(64) fun cs(@thread_id id: int3){{work}}:\n"
                                       "    work.halves[id.x] = hover(half2(half(5.0), half(3.0)), half2(half(3.0), "
                                       "half(5.0)))\n"
                                       "    work.doubles[id.x] = dover(double2(5.0, 3.0), double2(3.0, 5.0))\n",
                                       level);
        auto const r = compiled(source);
        CHECK(counted_spirv(r.spirv, k_op_fmul) == 0).dump("level", level).dump("program", r.spirv_program);
        CHECK(counted_dxil(r.dxil).products == 0).dump("level", level).dump("program", r.dxil_program);
        CHECK(!r.spirv_program.contains("0x3555")).dump("level", level).dump("program", r.spirv_program);
        CHECK(!r.spirv_program.contains("0x3fd5555555555555")).dump("level", level).dump("program", r.spirv_program);
    }
}

TEST("sgl emit - a division by a value that is not constant stays a division with .fast's flags, arcp among them "
     "(EMIT-305)")
{
    // DXIL's `fast` is LLVM 3.7's unsafe algebra, which takes a reciprocal; LLVM states `arcp` beside it all the same
    auto const r = compiled(program_of("float", "v.x / v.y", k_levels[0]));
    auto const c = babel::dxil::read(r.dxil);
    REQUIRE(c.has_value());
    auto const p = babel::dxil::program_of(*c.value().part_named("DXIL"));
    REQUIRE(p.has_value());
    auto const bc = babel::llvm::read_bitstream(p.value().bitcode);
    REQUIRE(bc.has_value());
    auto const m = babel::llvm37::read(bc.value());
    REQUIRE(m.has_value());
    auto divisions = 0;
    for (auto const& f : m.value().functions)
        if (f.body >= 0)
            for (auto const& i : m.value().bodies[f.body].instructions)
                if (i.code == babel::llvm37::inst_code::binop && i.sub == 4)
                {
                    ++divisions;
                    CHECK((i.flags & 1u) != 0);  // unsafe algebra
                    CHECK((i.flags & 16u) != 0); // allow reciprocal
                }
    CHECK(divisions == 1);
    CHECK(counted_spirv(r.spirv, k_op_fdiv) == 1);
}

TEST("sgl emit - at .specials a division by a value that is not constant stays a division marked arcp alone (EMIT-305)")
{
    auto const r = compiled(program_of("float", "v.x / v.y", k_levels[1]));
    auto const c = babel::dxil::read(r.dxil);
    REQUIRE(c.has_value());
    auto const p = babel::dxil::program_of(*c.value().part_named("DXIL"));
    REQUIRE(p.has_value());
    auto const bc = babel::llvm::read_bitstream(p.value().bitcode);
    REQUIRE(bc.has_value());
    auto const m = babel::llvm37::read(bc.value());
    REQUIRE(m.has_value());
    auto divisions = 0;
    for (auto const& f : m.value().functions)
        if (f.body >= 0)
            for (auto const& i : m.value().bodies[f.body].instructions)
                if (i.code == babel::llvm37::inst_code::binop && i.sub == 4)
                {
                    ++divisions;
                    CHECK(i.flags == 16u); // allow reciprocal alone
                }
    CHECK(divisions == 1);
    CHECK(counted_spirv(r.spirv, k_op_fdiv) == 1);
}
