#include "../check/check-test-support.hh"

#include <shaped-graphics-language/driver/compile_to_text.hh>

using namespace sgl_test;
using sgl::emit::native_route;
using sgl::emit::target;

// EVAL-153: a fold of float constants gives what a target may give at the operation's float guarantee, an operation
// IEEE 754 fixes folded alike at every level as one IEEE operation of its own type, and one it leaves to an
// implementation run on the target at `.ieee`; CHK-394 and F1 (LEGAL-58) fold before the routes part.

namespace
{
constexpr cc::string_view k_folds = "require float_specials, float_denormals, shader_f16, shader_f64\n"
                                    "\n"
                                    "binding work:\n"
                                    "    values: mut buffer[float]\n"
                                    "binding narrow:\n"
                                    "    halves: mut buffer[half2]\n"
                                    "binding wide:\n"
                                    "    doubles: mut buffer[double]\n"
                                    "\n"
                                    "fun sum3(a: float, b: float, c: float) -> float:\n"
                                    "    return a + b + c\n"
                                    "\n"
                                    "fun sums(id: int3){work}:\n"
                                    "    work.values[id.x] = 16777216.0 + 1.0 + 1.0\n"
                                    "    work.values[id.x + 1] = sum3(16777216.0, 1.0, 1.0)\n"
                                    "\n"
                                    "@float(.ieee) @compute(64) fun ieee_sums(@thread_id id: int3){work}:\n"
                                    "    sums(id)\n"
                                    "\n"
                                    "@compute(64) fun fast_sums(@thread_id id: int3){work}:\n"
                                    "    sums(id)\n"
                                    "\n"
                                    "@float(.ieee) @compute(64) fun ieee_half(@thread_id id: int3){narrow}:\n"
                                    "    narrow.halves[id.x] = half2(2048.0 + 1.0 + 1.0, 1.0)\n"
                                    "\n"
                                    "@float(.ieee) @compute(64) fun ieee_conversion(@thread_id id: int3){narrow}:\n"
                                    "    narrow.halves[id.x] = half2(0.1 as half, 1.0)\n"
                                    "\n"
                                    "@float(.ieee) @compute(64) fun ieee_double(@thread_id id: int3){wide}:\n"
                                    "    wide.doubles[id.x] = 16777216.0 + 1.0 + 1.0\n"
                                    "\n"
                                    "fun tiny(id: int3){work}:\n"
                                    "    work.values[id.x] = 1.0e-38 * 1.0e-3\n"
                                    "\n"
                                    "@float(.ieee) @compute(64) fun ieee_tiny(@thread_id id: int3){work}:\n"
                                    "    tiny(id)\n"
                                    "\n"
                                    "@compute(64) fun fast_tiny(@thread_id id: int3){work}:\n"
                                    "    tiny(id)\n"
                                    "\n"
                                    "fun roots(id: int3){work}:\n"
                                    "    let degrees = 0.53\n"
                                    "    work.values[id.x] = cos(degrees * 0.017453292) + sqrt(5.0)\n"
                                    "\n"
                                    "@float(.ieee) @compute(64) fun ieee_roots(@thread_id id: int3){work}:\n"
                                    "    roots(id)\n"
                                    "\n"
                                    "@float(.precise) @compute(64) fun precise_roots(@thread_id id: int3){work}:\n"
                                    "    roots(id)\n"
                                    "\n"
                                    "@float(.ieee) @compute(64) fun ieee_traps(@thread_id id: int3){work, narrow}:\n"
                                    "    work.values[id.x] = 1.0000000596046447753906251\n"
                                    "    narrow.halves[id.x] = half2(1.00048828125000001, 1.00048828125)\n";

sgl::emitted_source compiled(cc::string_view entry, target t, native_route native = native_route::text)
{
    auto const e = sgl::compile_to_text(
        {.source = k_folds, .source_name = "folds.sgl", .entry_point = entry, .target = t, .native = native});
    REQUIRE(e.has_value())
        .dump("entry", entry)
        .dump("target", sgl::emit::to_string(t))
        .dump("error", e.has_error() ? e.error() : cc::string());
    return e.value();
}

/// How many times `needle` stands in `text`.
int count_of(cc::string_view text, cc::string_view needle)
{
    auto count = 0;
    for (auto at = text.find(needle); at >= 0; at = text.find(needle, at + 1))
        ++count;
    return count;
}

/// Whether SGL's SPIR-V of `entry` holds a 32-bit `OpConstant` of `bits`.
bool holds_constant(cc::span<u32 const> spirv, u32 bits)
{
    for (auto at = isize(5); at < spirv.size() && (spirv[at] >> 16) > 0; at += isize(spirv[at] >> 16))
        if ((spirv[at] & 0xffffu) == 43 && (spirv[at] >> 16) == 4 && spirv[at + 3] == bits) // OpConstant
            return true;
    return false;
}

/// How many `OpExtInst`s of GLSL.std.450's `instruction` SGL's SPIR-V holds.
int extended_calls(cc::span<u32 const> spirv, u32 instruction)
{
    auto count = 0;
    for (auto at = isize(5); at < spirv.size() && (spirv[at] >> 16) > 0; at += isize(spirv[at] >> 16))
        if ((spirv[at] & 0xffffu) == 12 && spirv[at + 4] == instruction) // OpExtInst
            ++count;
    return count;
}
} // namespace

TEST("sgl folding - a float sum of literals folds as a float's IEEE operations, each step rounded, at every level")
{
    // 2^24 + 1 is no float: the first sum rounds to even, 2^24, and so does the second, where the exact sum, 2^24 + 2,
    // is one; the check pass's literal (CHK-394) and F1's call of literals (LEGAL-58) fold alike
    for (auto const entry : {"ieee_sums", "fast_sums"})
        for (auto const t : {target::hlsl_dx12, target::hlsl_vulkan})
        {
            auto const text = compiled(entry, t).text;
            CHECK(count_of(text, "] = 16777216.0;") == 2).dump("entry", entry).dump("text", text);
            CHECK(!text.contains("16777218")).dump("text", text);
            CHECK(!text.contains("sum3")).dump("text", text);
        }
    for (auto const t : {target::msl, target::wgsl})
    {
        auto const text = compiled("fast_sums", t).text;
        CHECK(count_of(text, "] = 16777216.0;") == 2).dump("text", text);
    }
    // SGL's own SPIR-V holds the same float, 2^24, and never 2^24 + 2
    for (auto const entry : {"ieee_sums", "fast_sums"})
    {
        auto const spirv = compiled(entry, target::hlsl_vulkan, native_route::require).spirv;
        CHECK(holds_constant(spirv, 0x4b800000u)).dump("entry", entry);
        CHECK(!holds_constant(spirv, 0x4b800001u)).dump("entry", entry);
        CHECK(!compiled(entry, target::hlsl_dx12, native_route::require).dxil.empty());
    }
}

TEST("sgl folding - a half's and a double's sum of literals fold as their own type's operations")
{
    // 2048 + 1 is no half, and 2^24 + 2 is a double
    auto const half_text = compiled("ieee_half", target::hlsl_dx12).text;
    CHECK(half_text.contains("2048.0")).dump("text", half_text);
    CHECK(!half_text.contains("2050")).dump("text", half_text);
    auto const half_spirv = compiled("ieee_half", target::hlsl_vulkan, native_route::require).spirv;
    auto has_half = false;
    for (auto at = isize(5); at < half_spirv.size() && (half_spirv[at] >> 16) > 0; at += isize(half_spirv[at] >> 16))
        has_half = has_half || ((half_spirv[at] & 0xffffu) == 43 && half_spirv[at + 3] == 0x6800u); // 2048 as a half
    CHECK(has_half);

    auto const double_text = compiled("ieee_double", target::hlsl_dx12).text;
    CHECK(double_text.contains("16777218.0")).dump("text", double_text);
}

TEST("sgl folding - a conversion of a constant is the half it rounds to, on every route, at .ieee")
{
    // a conversion is one IEEE operation, which F1 folds before the routes part (LEGAL-58): no route converts at run
    // time, and SGL's SPIR-V holds the half 0x2e66, the one nearest the float 0.1
    auto const spirv = compiled("ieee_conversion", target::hlsl_vulkan, native_route::require).spirv;
    auto converts = 0;
    auto has_half = false;
    for (auto at = isize(5); at < spirv.size() && (spirv[at] >> 16) > 0; at += isize(spirv[at] >> 16))
    {
        converts += (spirv[at] & 0xffffu) == 115 ? 1 : 0; // OpFConvert
        has_half = has_half || ((spirv[at] & 0xffffu) == 43 && spirv[at + 3] == 0x2e66u);
    }
    CHECK(converts == 0);
    CHECK(has_half);
    auto const text = compiled("ieee_conversion", target::hlsl_dx12).text;
    CHECK(text.contains("0.0999755859375")).dump("text", text);
}

TEST("sgl folding - a literal rounds once from its decimal, never through a double, to a float and to a half")
{
    // 1 + 2^-24 is the midpoint between 1 and the float after it, and the text lies just above it: a double holds the
    // midpoint itself, which would round to even, down to 1
    auto const text = compiled("ieee_traps", target::hlsl_dx12).text;
    CHECK(text.contains("] = 1.0000001;")).dump("text", text);
    // the same of a half: 1 + 2^-11 above the midpoint rounds up to 1 + 2^-10, and the midpoint itself to even, 1
    CHECK(text.contains("1.0009765625")).dump("text", text);
    CHECK(text.contains("float16_t(1.0)")).dump("text", text);
    auto const spirv = compiled("ieee_traps", target::hlsl_vulkan, native_route::require).spirv;
    CHECK(holds_constant(spirv, 0x3f800001u));
}

TEST("sgl folding - a product that lands below the normal floats keeps its denormal, at .ieee and at .fast alike")
{
    // 1e-38 times 1e-3 is a denormal float, which the fold keeps; a target at a level that flushes may flush it
    for (auto const entry : {"ieee_tiny", "fast_tiny"})
    {
        auto const text = compiled(entry, target::hlsl_dx12).text;
        CHECK(text.contains("] = 1.0e-41;")).dump("entry", entry).dump("text", text);
        auto const spirv = compiled(entry, target::hlsl_vulkan, native_route::require).spirv;
        CHECK(holds_constant(spirv, 0x1be0u)).dump("entry", entry);
    }
}

TEST("sgl folding - sqrt of a literal folds at every level, and cos of one runs on the target at .ieee and .precise")
{
    // IEEE 754 fixes a square root, correctly rounded, and leaves a cosine to an implementation; the cosine's argument,
    // a product, folds as any product does
    for (auto const entry : {"ieee_roots", "precise_roots"})
    {
        for (auto const t : {target::hlsl_dx12, target::hlsl_vulkan})
        {
            auto const text = compiled(entry, t).text;
            CHECK(text.contains("cos(0.009250244)")).dump("entry", entry).dump("text", text);
            CHECK(text.contains("2.236068")).dump("entry", entry).dump("text", text);
            CHECK(!text.contains("sqrt")).dump("entry", entry).dump("text", text);
        }
        auto const spirv = compiled(entry, target::hlsl_vulkan, native_route::require).spirv;
        CHECK(extended_calls(spirv, 14) == 1).dump("entry", entry); // Cos
        CHECK(extended_calls(spirv, 31) == 0).dump("entry", entry); // Sqrt
        CHECK(holds_constant(spirv, 0x400f1bbdu)).dump("entry", entry);
    }
}
