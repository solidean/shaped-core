#include "../check/check-test-support.hh"

#include <clean-core/math/bit.hh>
#include <clean-core/string/from_string.hh>
#include <clean-core/string/to_string.hh>
#include <shaped-graphics-language/builtins/impl/soft_math.hh>
#include <shaped-graphics-language/check/impl/checker.hh>
#include <shaped-graphics-language/driver/compile_to_text.hh>

#if defined(_M_X64) || defined(__x86_64__)
#include <xmmintrin.h>
#endif

using namespace sgl_test;
using sgl::emit::native_route;
using sgl::emit::target;

// EVAL-153: a fold of float constants gives what a target may give at the operation's float guarantee, an operation
// IEEE 754 fixes folded alike at every level as one IEEE operation of its own type, and one it has no operation for
// rounded once to its type from SGL's soft maths; CHK-394 and F1 (LEGAL-58) fold before the routes part.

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

TEST("sgl folding - sqrt and cos of literals fold at every level, cos rounded once to a float from SGL's soft maths")
{
    // IEEE 754 fixes a square root, correctly rounded, and has no operation for a cosine, which a target computes only
    // as precisely as it states, so a value rounded once to its float is one any level allows (EVAL-153)
    for (auto const entry : {"ieee_roots", "precise_roots"})
    {
        for (auto const t : {target::hlsl_dx12, target::hlsl_vulkan})
        {
            auto const text = compiled(entry, t).text;
            CHECK(text.contains("] = 3.2360253;")).dump("entry", entry).dump("text", text);
            CHECK(!text.contains("cos")).dump("entry", entry).dump("text", text);
            CHECK(!text.contains("sqrt")).dump("entry", entry).dump("text", text);
        }
        auto const spirv = compiled(entry, target::hlsl_vulkan, native_route::require).spirv;
        CHECK(extended_calls(spirv, 14) == 0).dump("entry", entry); // Cos
        CHECK(extended_calls(spirv, 31) == 0).dump("entry", entry); // Sqrt
        CHECK(holds_constant(spirv, 0x404f1b0au)).dump("entry", entry);
    }
}

namespace
{
/// The exact decimal of a dyadic `x`, its mantissa and its exponent apart, `1.00048828125000` and `e+00`; `digits`
/// must be at least the significant digits `x` has.
struct decimal_text
{
    cc::string mantissa;
    cc::string exponent;
};

decimal_text exact_decimal(sgl::f64 x, int digits)
{
    char buffer[1024];
    auto const n = cc::to_chars(cc::span<char>(buffer, 1024), x, cc::float_notation::scientific, digits);
    auto const text = cc::string_view(buffer, n);
    auto const e = text.find('e');
    return {.mantissa = cc::string(text.subview({.offset = 0, .size = e})), .exponent = cc::string(text.subview(e))};
}

cc::string exactly(decimal_text const& d)
{
    return d.mantissa + d.exponent;
}

/// The decimal 10^-30 of its leading digit above, which no double tells from it.
cc::string above(decimal_text const& d)
{
    return d.mantissa + "000000000000000000000000000001" + d.exponent;
}

/// The same below.
cc::string below(decimal_text const& d)
{
    auto m = d.mantissa + "000000000000000000000000000000";
    for (auto i = m.size() - 1; i >= 0; --i)
    {
        if (m[i] == '.')
            continue;
        if (m[i] == '0')
        {
            m[i] = '9';
            continue;
        }
        m[i] = char(m[i] - 1);
        break;
    }
    return m + d.exponent;
}

/// `text` with no point, its exponent moved to match: `1.25e+01` as `125e-1`.
cc::string unpointed(cc::string_view text)
{
    auto const e = text.find('e');
    auto const point = text.find('.');
    auto exponent = sgl::i64(0);
    auto const written = text.subview(e + 1);
    // to_chars writes the exponent, which reads back
    [[maybe_unused]] auto const is_read
        = cc::from_string(written.starts_with('+') ? written.subview(1) : written, exponent);
    auto digits = cc::string();
    for (auto i = sgl::isize(0); i < e; ++i)
        if (text[i] != '.')
            digits += text[i];
    return cc::format("{}e{}", digits, exponent - (point >= 0 ? e - point - 1 : 0));
}

/// A text near the midpoint between `low` and the value after it, and the bits it must parse to.
struct midpoint_case
{
    cc::string text;
    sgl::u32 expected = 0;
};

/// `low` itself, the midpoint, which rounds to even, and texts just above and below it, with a point and without.
cc::vector<midpoint_case> midpoint_cases(sgl::u32 low, sgl::f64 low_value, sgl::f64 high_value, int digits)
{
    auto const m = exact_decimal((low_value + high_value) / 2, digits);
    auto const even = (low & 1u) == 0 ? low : low + 1;
    auto cases = cc::vector<midpoint_case>();
    cases.push_back({.text = exactly(exact_decimal(low_value, digits)), .expected = low});
    cases.push_back({.text = exactly(m), .expected = even});
    cases.push_back({.text = above(m), .expected = low + 1});
    cases.push_back({.text = below(m), .expected = low});
    cases.push_back({.text = unpointed(above(m)), .expected = low + 1});
    cases.push_back({.text = unpointed(below(m)), .expected = low});
    return cases;
}
} // namespace

TEST("sgl folding - a half literal rounds once from its decimal, at and beside every midpoint between two halves")
{
    // CHK-253: each midpoint is a double, which rounds to even, so a text just above or below it must be read itself;
    // the last midpoint, 65520, lies between the largest half and the infinity that rounding measures against
    namespace soft = sgl::builtins::impl;
    auto const value = [](sgl::u32 h) { return h >= 0x7c00u ? 65536.0 : sgl::f64(soft::float_of_half_bits(h)); };
    auto failures = 0;
    auto first = cc::string();
    for (auto h = 0u; h < 0x7c00u; ++h)
        for (auto const& c : midpoint_cases(h, value(h), value(h + 1), 40))
            if (auto const parsed = sgl::check::impl::parse_plain_half(c.text); parsed != c.expected)
            {
                if (failures++ == 0)
                    first = cc::format("{} is {}, not {}", c.text, parsed.has_value() ? i64(parsed.value()) : -1,
                                       c.expected);
            }
    CHECK(failures == 0).dump("first", first);
}

TEST("sgl folding - a float literal rounds once from its decimal, at and beside midpoints between two floats")
{
    // a sample of every binade, the subnormals and the edges: half the least subnormal, which rounds to 0, and the
    // midpoint past the largest float, which rounds to infinity
    auto const value
        = [](sgl::u32 bits) { return bits >= 0x7f800000u ? 0x1p128 : sgl::f64(cc::bit_cast<sgl::f32>(bits)); };
    auto lows = cc::vector<sgl::u32>{0u,          1u,          2u,          0x007fffffu, 0x00800000u,
                                     0x3f7fffffu, 0x3f800000u, 0x7f7ffffeu, 0x7f7fffffu};
    auto state = sgl::u64(0x9e3779b97f4a7c15ull);
    for (auto i = 0; i < 20000; ++i)
    {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        lows.push_back(sgl::u32(state % 0x7f800000u));
    }
    auto failures = 0;
    auto first = cc::string();
    for (auto const low : lows)
        for (auto const& c : midpoint_cases(low, value(low), value(low + 1), 140))
            if (auto const parsed = sgl::check::impl::parse_plain_single(c.text);
                !parsed.has_value() || cc::bit_cast<sgl::u32>(parsed.value()) != c.expected)
            {
                if (failures++ == 0)
                    first = cc::format("{} is {}, not {}", c.text,
                                       parsed.has_value() ? i64(cc::bit_cast<sgl::u32>(parsed.value())) : -1, c.expected);
            }
    CHECK(failures == 0).dump("first", first);
}

TEST("sgl folding - abs, a double's conversion to a half and a half's fma fold as IEEE gives them, on every route")
{
    // abs clears the sign bit, so abs(-0.0) is 0.0; a double rounds once to a half, and 1 + 2^-11 + 10^-15 is above the
    // midpoint; fma of halves rounds once, where a float on the way would land on the midpoint 1 + 2^-10 + 2^-11 and
    // round to even, up
    constexpr cc::string_view source = "require float_specials, float_denormals, shader_f16, shader_f64\n"
                                       "\n"
                                       "binding work:\n"
                                       "    values: mut buffer[float]\n"
                                       "    halves: mut buffer[half2]\n"
                                       "\n"
                                       "@float(.ieee) @compute(64) fun main(@thread_id id: int3){work}:\n"
                                       "    let d: double = 1.000488281250001\n"
                                       "    work.values[id.x] = abs(-0.0)\n"
                                       "    work.halves[id.x] = half2(d as half, fma(0.000488758087158203125 as half, "
                                       "0.9990234375 as half, 1.0009765625 as half))\n";
    auto const compiled_to = [&](target t, native_route native)
    {
        auto const e = sgl::compile_to_text(
            {.source = source, .source_name = "ieee.sgl", .entry_point = "main", .target = t, .native = native});
        REQUIRE(e.has_value()).dump("error", e.has_error() ? e.error() : cc::string());
        return e.value();
    };
    for (auto const t : {target::hlsl_dx12, target::hlsl_vulkan})
    {
        auto const text = compiled_to(t, native_route::text).text;
        CHECK(text.contains("] = 0.0;")).dump("text", text);
        CHECK(!text.contains("-0.0")).dump("text", text);
        CHECK(count_of(text, "float16_t(1.0009765625)") == 2).dump("text", text);
        CHECK(!text.contains("1.001953125")).dump("text", text);
    }
    auto const spirv = compiled_to(target::hlsl_vulkan, native_route::require).spirv;
    auto has_half = false;
    for (auto at = sgl::isize(5); at < spirv.size() && (spirv[at] >> 16) > 0; at += sgl::isize(spirv[at] >> 16))
        has_half = has_half || ((spirv[at] & 0xffffu) == 43 && spirv[at + 3] == 0x3c01u); // 1 + 2^-10 as a half
    CHECK(has_half);
    CHECK(!holds_constant(spirv, 0x80000000u));
}

TEST("sgl folding - min, max and sign of literals fold, but where the sign of a zero is the target's")
{
    // IEEE 754 fixes min, max and sign but for the zero of two zeros of different sign, and sign's zero of -0.0, which
    // SGL does not state and targets give differently (EVAL-153)
    constexpr cc::string_view source = "binding work:\n"
                                       "    values: mut buffer[float]\n"
                                       "\n"
                                       "@float(.ieee) @compute(64) fun main(@thread_id id: int3){work}:\n"
                                       "    work.values[8 * id.x] = min(1.5, 2.0)\n"
                                       "    work.values[8 * id.x + 1] = max(-3.0, -2.25)\n"
                                       "    work.values[8 * id.x + 2] = sign(-7.0)\n"
                                       "    work.values[8 * id.x + 3] = max(-0.0, -0.0)\n"
                                       "    work.values[8 * id.x + 4] = min(-0.0, 0.0)\n"
                                       "    work.values[8 * id.x + 5] = max(0.0, -0.0)\n"
                                       "    work.values[8 * id.x + 6] = sign(-0.0)\n"
                                       "    work.values[8 * id.x + 7] = sign(0.0)\n";
    auto const e = sgl::compile_to_text(
        {.source = source, .source_name = "zeros.sgl", .entry_point = "main", .target = target::hlsl_dx12});
    REQUIRE(e.has_value()).dump("error", e.has_error() ? e.error() : cc::string());
    auto const& text = e.value().text;
    CHECK(text.contains("] = 1.5;")).dump("text", text);
    CHECK(text.contains("] = -2.25;")).dump("text", text);
    CHECK(text.contains("] = -1.0;")).dump("text", text);
    CHECK(text.contains("] = -0.0;")).dump("text", text);
    CHECK(text.contains("min(-0.0, 0.0)")).dump("text", text);
    CHECK(text.contains("max(0.0, -0.0)")).dump("text", text);
    CHECK(count_of(text, "sign(") == 1).dump("text", text);
    CHECK(text.contains("] = 0.0;")).dump("text", text);
}

namespace
{
constexpr cc::string_view k_transcendentals
    = "require float_specials, float_denormals, shader_f16\n"
      "\n"
      "binding work:\n"
      "    values: mut buffer[float]\n"
      "binding narrow:\n"
      "    halves: mut buffer[half2]\n"
      "\n"
      "fun calls(id: int3){work, narrow}:\n"
      "    work.values[16 * id.x] = sin(0.5)\n"
      "    work.values[16 * id.x + 1] = cos(0.5)\n"
      "    work.values[16 * id.x + 2] = tan(0.5)\n"
      "    work.values[16 * id.x + 3] = exp(0.5)\n"
      "    work.values[16 * id.x + 4] = exp2(0.3)\n"
      "    work.values[16 * id.x + 5] = log(0.5)\n"
      "    work.values[16 * id.x + 6] = log2(0.5)\n"
      "    work.values[16 * id.x + 7] = sin(1.0e10)\n"
      "    work.values[16 * id.x + 8] = cos(1.0e10)\n"
      "    work.values[16 * id.x + 9] = exp2(24.0) + 1.0 + 1.0\n"
      "    narrow.halves[id.x] = half2(sin(0.2093505859375 as half), cos(0.0584716796875 as half))\n"
      "\n"
      "@float(.ieee) @compute(64) fun ieee_calls(@thread_id id: int3){work, narrow}:\n"
      "    calls(id)\n"
      "\n"
      "@float(.precise) @compute(64) fun precise_calls(@thread_id id: int3){work, narrow}:\n"
      "    calls(id)\n"
      "\n"
      "@compute(64) fun fast_calls(@thread_id id: int3){work, narrow}:\n"
      "    calls(id)\n";

/// A call of `k_transcendentals` and the float SGL folds it to, correctly rounded, as its text and as its bits.
struct folded_call
{
    cc::string_view call;
    cc::string_view text;
    u32 bits = 0;
};
constexpr folded_call k_folded_calls[] = {
    {.call = "sin(0.5)", .text = "] = 0.47942555;", .bits = 0x3ef57744u},
    {.call = "cos(0.5)", .text = "] = 0.87758255;", .bits = 0x3f60a940u},
    {.call = "tan(0.5)", .text = "] = 0.5463025;", .bits = 0x3f0bda7bu},
    {.call = "exp(0.5)", .text = "] = 1.6487212;", .bits = 0x3fd3094cu},
    {.call = "exp2(0.3)", .text = "] = 1.2311444;", .bits = 0x3f9d9624u},
    {.call = "log(0.5)", .text = "] = -0.6931472;", .bits = 0xbf317218u},
    {.call = "log2(0.5)", .text = "] = -1.0;", .bits = 0xbf800000u},
    // reduced exactly, by the bits of 2 / pi past the argument's units
    {.call = "sin(1.0e10)", .text = "] = -0.48750603;", .bits = 0xbef99a64u},
    {.call = "cos(1.0e10)", .text = "] = 0.87311965;", .bits = 0x3f5f84c5u},
};

sgl::emitted_source compiled_calls(cc::string_view source, cc::string_view entry, target t, native_route native)
{
    auto const e = sgl::compile_to_text(
        {.source = source, .source_name = "calls.sgl", .entry_point = entry, .target = t, .native = native});
    REQUIRE(e.has_value())
        .dump("entry", entry)
        .dump("target", sgl::emit::to_string(t))
        .dump("error", e.has_error() ? e.error() : cc::string());
    return e.value();
}

/// Whether SGL's SPIR-V holds an `OpConstant` whose one word is `bits`, a half's in its low 16.
bool holds_half_constant(cc::span<u32 const> spirv, u32 bits)
{
    for (auto at = isize(5); at < spirv.size() && (spirv[at] >> 16) > 0; at += isize(spirv[at] >> 16))
        if ((spirv[at] & 0xffffu) == 43 && (spirv[at] >> 16) == 4 && spirv[at + 3] == bits) // OpConstant
            return true;
    return false;
}
} // namespace

TEST("sgl folding - a transcendental of a literal folds at every level on every route, rounded once to its float")
{
    // EVAL-153: IEEE 754 has no operation for sin, cos, tan, exp, exp2, log or log2, so a target computes them only as
    // precisely as it states; F1 (LEGAL-58) folds them on the one tree every route is written from, through SGL's soft
    // maths in f64, within a float's last place, rounded once
    namespace soft = sgl::builtins::impl;
    // soft_math is f64 arithmetic alone, so these bits are every host's
    CHECK(cc::bit_cast<u32>(sgl::f32(soft::soft_sin(0.5))) == 0x3ef57744u);
    CHECK(cc::bit_cast<u32>(sgl::f32(soft::soft_sin(1.0e10))) == 0xbef99a64u);
    CHECK(cc::bit_cast<u32>(sgl::f32(soft::soft_cos(1.0e10))) == 0x3f5f84c5u);
    CHECK(cc::bit_cast<u32>(sgl::f32(soft::soft_sin(-1.0e10))) == 0x3ef99a64u);
    CHECK(cc::bit_cast<u32>(sgl::f32(soft::soft_cos(-1.0e10))) == 0x3f5f84c5u);

    cc::string_view const names[] = {"sin(", "cos(", "tan(", "exp(", "exp2(", "log(", "log2("};
    auto const check_text = [&](cc::string_view entry, target t)
    {
        auto const text = compiled_calls(k_transcendentals, entry, t, native_route::text).text;
        for (auto const& c : k_folded_calls)
            CHECK(text.contains(c.text)).dump("entry", entry).dump("call", c.call).dump("text", text);
        for (auto const name : names)
            CHECK(!text.contains(name)).dump("entry", entry).dump("name", name).dump("text", text);
        // after the call each sum is one IEEE operation of floats, rounded to even
        CHECK(text.contains("] = 16777216.0;")).dump("entry", entry).dump("text", text);
        CHECK(!text.contains("16777218")).dump("entry", entry).dump("text", text);
    };
    for (auto const entry : {"ieee_calls", "precise_calls", "fast_calls"})
        for (auto const t : {target::hlsl_dx12, target::hlsl_vulkan})
            check_text(entry, t);
    for (auto const t : {target::msl, target::wgsl})
        check_text("fast_calls", t);

    for (auto const entry : {"ieee_calls", "precise_calls", "fast_calls"})
    {
        auto const spirv = compiled_calls(k_transcendentals, entry, target::hlsl_vulkan, native_route::require).spirv;
        for (auto const& c : k_folded_calls)
            CHECK(holds_constant(spirv, c.bits)).dump("entry", entry).dump("call", c.call);
        CHECK(holds_constant(spirv, 0x4b800000u)).dump("entry", entry);
        // GLSL.std.450's Sin, Cos, Tan, Exp, Log, Exp2 and Log2
        for (auto const instruction : {13u, 14u, 15u, 27u, 28u, 29u, 30u})
            CHECK(extended_calls(spirv, instruction) == 0).dump("entry", entry).dump("instruction", instruction);
        // a half's result rounds once from the f64, where a float on the way would land on a half's midpoint
        CHECK(holds_half_constant(spirv, 0x32a7u)).dump("entry", entry);
        CHECK(holds_half_constant(spirv, 0x3bfdu)).dump("entry", entry);
        CHECK(!holds_half_constant(spirv, 0x32a6u)).dump("entry", entry);
        CHECK(!holds_half_constant(spirv, 0x3bfcu)).dump("entry", entry);
        CHECK(!compiled_calls(k_transcendentals, entry, target::hlsl_dx12, native_route::require).dxil.empty());
    }
    auto const text = compiled_calls(k_transcendentals, "ieee_calls", target::hlsl_dx12, native_route::text).text;
    CHECK(text.contains("float16_t(0.2078857421875)")).dump("text", text);
    CHECK(text.contains("float16_t(0.99853515625)")).dump("text", text);
}

TEST("sgl folding - a transcendental of a NaN, an infinity or -0.0, or one giving an infinity, runs on the target")
{
    // a fold makes and reads no NaN and no infinity (EVAL-153), and SGL's soft maths keeps no sign of a zero, which
    // sin(-0.0) gives a target as -0.0
    constexpr cc::string_view source = "require float_specials, float_denormals\n"
                                       "\n"
                                       "binding work:\n"
                                       "    values: mut buffer[float]\n"
                                       "\n"
                                       "@float(.ieee) @compute(64) fun main(@thread_id id: int3){work}:\n"
                                       "    work.values[8 * id.x] = sin(float.infinity)\n"
                                       "    work.values[8 * id.x + 1] = exp(float.nan)\n"
                                       "    work.values[8 * id.x + 2] = sin(-0.0)\n"
                                       "    work.values[8 * id.x + 3] = atan(-0.0)\n"
                                       "    work.values[8 * id.x + 4] = sin(0.0) + atan(0.0)\n";
    auto const text = compiled_calls(source, "main", target::hlsl_dx12, native_route::text).text;
    CHECK(count_of(text, "sin(") == 2).dump("text", text);
    CHECK(text.contains("exp(")).dump("text", text);
    CHECK(text.contains("sin(-0.0)")).dump("text", text);
    CHECK(text.contains("atan(-0.0)")).dump("text", text);
    // +0.0 has a sign every evaluation keeps
    CHECK(text.contains("] = 0.0;")).dump("text", text);
    CHECK(!text.contains("sin(0.0)")).dump("text", text);
}

TEST("sgl folding - SGL's own route folds a vector's builtin at .fast to the interpreter's bits, rounded once")
{
    // EMIT-301 folds what lowering leaves of constants through the functions the evaluators are: fma's exact value lies
    // 2^-60 above the midpoint 1 + 2^-11 + 2^-24, which an f64 sum on the way would land on and round down to even
    constexpr cc::string_view source = "binding work:\n"
                                       "    values: mut buffer[float2]\n"
                                       "\n"
                                       "fun fused() -> float2 => fma(float2(1.000244140625), float2(1.000244140625), "
                                       "float2(8.673617379884035e-19))\n"
                                       "\n"
                                       "@compute(64) fun main(@thread_id id: int3){work}:\n"
                                       "    work.values[id.x] = fused()\n";
    auto const spirv = compiled_calls(source, "main", target::hlsl_vulkan, native_route::require).spirv;
    CHECK(holds_constant(spirv, 0x3f80'1001u));
    CHECK(!holds_constant(spirv, 0x3f80'1000u));
    CHECK(extended_calls(spirv, 50) == 0); // Fma
}

TEST("sgl folding - of -0.0 only a call whose result's sign follows the zero runs on the target, the rest fold")
{
    // an odd function's sign follows its argument's, atan2's its y's and pow's its base's; cos, acos, cosh, exp and
    // exp2 of -0.0 are 1 or pi / 2 whatever the zero's sign, as is atan2 of an x of -0.0
    constexpr cc::string_view source = "require float_specials, float_denormals\n"
                                       "\n"
                                       "binding work:\n"
                                       "    values: mut buffer[float]\n"
                                       "\n"
                                       "@float(.ieee) @compute(64) fun main(@thread_id id: int3){work}:\n"
                                       "    work.values[16 * id.x] = cos(-0.0)\n"
                                       "    work.values[16 * id.x + 1] = acos(-0.0)\n"
                                       "    work.values[16 * id.x + 2] = cosh(-0.0)\n"
                                       "    work.values[16 * id.x + 3] = exp(-0.0)\n"
                                       "    work.values[16 * id.x + 4] = exp2(-0.0)\n"
                                       "    work.values[16 * id.x + 5] = atan2(1.0, -0.0)\n"
                                       "    work.values[16 * id.x + 6] = tan(-0.0)\n"
                                       "    work.values[16 * id.x + 7] = asin(-0.0)\n"
                                       "    work.values[16 * id.x + 8] = sinh(-0.0)\n"
                                       "    work.values[16 * id.x + 9] = tanh(-0.0)\n"
                                       "    work.values[16 * id.x + 10] = atan2(-0.0, 1.0)\n"
                                       "    work.values[16 * id.x + 11] = pow(-0.0, 0.3)\n";
    for (auto const t : {target::hlsl_dx12, target::hlsl_vulkan})
    {
        auto const text = compiled_calls(source, "main", t, native_route::text).text;
        for (auto const folded : {"cos(", "acos(", "cosh(", "exp(", "exp2(", "atan2(1.0"})
            CHECK(!text.contains(folded)).dump("call", folded).dump("text", text);
        CHECK(count_of(text, "] = 1.0;") == 4).dump("text", text);
        CHECK(count_of(text, "] = 1.5707964;") == 2).dump("text", text);
        for (auto const kept : {"tan(-0.0)", "asin(-0.0)", "sinh(-0.0)", "tanh(-0.0)", "atan2(-0.0, 1.0)", "pow(-0.0"})
            CHECK(text.contains(kept)).dump("call", kept).dump("text", text);
    }
}

#if defined(_M_X64) || defined(__x86_64__)
TEST("sgl folding - a host thread that flushes denormals folds them as .ieee keeps them, and gets its flags back")
{
    // EVAL-153: SGL folds in IEEE 754's default environment whatever the thread set; with flush to zero and denormals
    // are zero on, 1e-38 * 1e-3 would fold to 0
    auto const host = _mm_getcsr();
    auto const flushing = host | 0x8040u; // flush to zero, denormals are zero
    _mm_setcsr(flushing);
    auto const text = sgl::compile_to_text(
        {.source = k_folds, .source_name = "folds.sgl", .entry_point = "ieee_tiny", .target = target::hlsl_dx12});
    auto const spirv = sgl::compile_to_text({.source = k_folds,
                                             .source_name = "folds.sgl",
                                             .entry_point = "ieee_tiny",
                                             .target = target::hlsl_vulkan,
                                             .native = native_route::require});
    auto const after = _mm_getcsr();
    _mm_setcsr(host);
    CHECK(after == flushing);
    REQUIRE(text.has_value());
    REQUIRE(spirv.has_value());
    CHECK(text.value().text.contains("] = 1.0e-41;")).dump("text", text.value().text);
    CHECK(holds_constant(spirv.value().spirv, 0x1be0u));
}
#endif
