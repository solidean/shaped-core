#include "../check/check-test-support.hh"

#include <clean-core/math/bit.hh>
#include <nexus/tests/thorough.hh>
#include <shaped-graphics-language/builtins/impl/soft_math.hh>
#include <shaped-graphics-language/driver/compile_to_text.hh>
#include <shaped-graphics-language/ir/ir.hh>
#include <shaped-graphics-language/ir/simplify.hh>

using namespace sgl_test;
using sgl::check::feature;
using sgl::emit::native_route;
using sgl::emit::target;
using sgl::ir::integer_comparison;
using sgl::ir::integer_comparison_of;
using sgl::ir::op;

// EMIT-306: SGL's own DXIL and SPIR-V write a float comparison of an integer converted to a float with a constant as
// the integer's comparison with the constant's floor or ceiling, at every level, where the constant is finite, no
// denormal, and inside `2^p` of zero.

namespace
{
constexpr cc::string_view k_levels[] = {"", "@float(.specials) ", "@float(.precise) ", "@float(.ieee) "};

/// `condition` as what an entry point at `level` stores as an int, of `i`, an int, and `u`, a uint, read from buffers,
/// and of `s`, `us`, `l` and `ul`, a short, a ushort, a long and a ulong made of them, which convert to a half and a
/// double as an int and a uint do to a float.
[[nodiscard]] cc::string program_of(cc::string_view condition, cc::string_view level = "")
{
    return cc::format("require shader_f16, shader_f64, shader_int16, shader_int64\n"
                      "\n"
                      "binding work:\n"
                      "    ints: mut buffer[int]\n"
                      "    uints: mut buffer[uint]\n"
                      "    result: mut buffer[int]\n"
                      "\n"
                      "{1}@compute(64) fun cs(@thread_id id: int3){{work}}:\n"
                      "    let i = work.ints[id.x]\n"
                      "    let u = work.uints[id.x]\n"
                      "    let s = i as short\n"
                      "    let us = u as ushort\n"
                      "    let l = (i as long) * 1234567i64\n"
                      "    let ul = (u as ulong) * 1234567u64\n"
                      "    work.result[id.x] = ({0}) as int\n",
                      condition, level);
}

struct routes
{
    /// The program both native routes write, as the DXIL route's and the SPIR-V route's own text states it.
    cc::string dxil_program;
    cc::string spirv_program;
};

[[nodiscard]] routes compiled(cc::string_view source)
{
    auto const features = sgl::check::feature_set(feature::shader_f16, feature::shader_f64) | feature::shader_int16
                        | feature::shader_int64;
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
    return {.dxil_program = dxil.value().text, .spirv_program = spirv.value().text};
}

/// Whether both routes' programs compare with `code`, an operation's name such as "sle" or "fle".
[[nodiscard]] bool both_hold(routes const& r, cc::string_view code)
{
    auto const needle = cc::format("= {} ", code);
    return r.dxil_program.contains(needle) && r.spirv_program.contains(needle);
}

[[nodiscard]] bool either_holds(routes const& r, cc::string_view code)
{
    auto const needle = cc::format("= {} ", code);
    return r.dxil_program.contains(needle) || r.spirv_program.contains(needle);
}

/// Whether neither route keeps a float comparison or a conversion of an integer to a float.
[[nodiscard]] bool no_float_comparison(routes const& r)
{
    for (auto const code : {"feq", "fne", "flt", "fle", "fgt", "fge", "s_to_f", "u_to_f"})
        if (either_holds(r, code))
            return false;
    return true;
}

[[nodiscard]] u64 bits_of(f32 x)
{
    return cc::bit_cast<u32>(x);
}
[[nodiscard]] u64 bits_of(f64 x)
{
    return cc::bit_cast<u64>(x);
}

/// What `x code c` gives for two values of one type.
template <class T>
[[nodiscard]] bool compared(op code, T x, T c)
{
    switch (code)
    {
    case op::fle:
        return x <= c;
    case op::flt:
        return x < c;
    case op::fge:
        return x >= c;
    case op::fgt:
        return x > c;
    case op::feq:
        return x == c;
    default:
        return x != c;
    }
}

/// What the integer comparison `made` gives for `i`.
[[nodiscard]] bool integer_compared(integer_comparison const& made, i64 i, bool is_signed, u32 width)
{
    if (made.kind == integer_comparison::form::decided)
        return made.value;
    auto const bound = is_signed ? (width >= 64 ? i64(made.bound) : i64(made.bound << (64 - width)) >> (64 - width))
                                 : i64(made.bound);
    switch (made.code)
    {
    case op::sle:
    case op::ule:
        return i <= bound;
    case op::slt:
    case op::ult:
        return i < bound;
    case op::sge:
    case op::uge:
        return i >= bound;
    case op::sgt:
    case op::ugt:
        return i > bound;
    case op::ieq:
        return i == bound;
    default:
        return i != bound;
    }
}

constexpr op k_compares[] = {op::fle, op::flt, op::fge, op::fgt, op::feq, op::fne};
} // namespace

TEST("sgl emit - each float comparison of a converted int with a constant is the int's comparison (EMIT-306)")
{
    struct row
    {
        cc::string_view condition;
        cc::string_view code;
    };
    constexpr row rows[] = {
        {"float(i) <= 7.5", "sle"},
        {"float(i) < 7.5", "slt"},
        {"float(i) >= 7.5", "sge"},
        {"float(i) > 7.5", "sgt"},
        {"float(i) == 7.0", "ieq"},
        {"float(i) != 7.0", "ine"},
        // the constant on the left is the comparison mirrored
        {"7.5 > float(i)", "slt"},
        {"7.5 <= float(i)", "sge"},
        {"-7.5 < float(i)", "sgt"},
        // a uint's comparison is unsigned
        {"float(u) <= 7.5", "ule"},
        {"float(u) > 7.5", "ugt"},
        // a short and a ushort to a half, a long and a ulong to a double alike
        {"(s as half) <= 7.5", "sle"},
        {"(us as half) > 7.5", "ugt"},
        {"(l as double) < 7.5", "slt"},
        {"(ul as double) >= 7.5", "uge"},
        // the largest float under 2^p still takes it: 2^24 for a float, 2^11 for a half, 2^53 for a double
        {"float(i) <= 16777215.0", "sle"},
        {"float(i) > -16777215.0", "sgt"},
        {"(s as half) < 2047.0", "slt"},
        {"(l as double) <= 9007199254740991.0", "sle"},
    };
    for (auto const& r : rows)
        for (auto const level : k_levels)
        {
            auto const routes = compiled(program_of(r.condition, level));
            CHECK(both_hold(routes, r.code))
                .dump("condition", r.condition)
                .dump("level", level)
                .dump("program", routes.spirv_program);
            CHECK(no_float_comparison(routes))
                .dump("condition", r.condition)
                .dump("level", level)
                .dump("program", routes.spirv_program);
        }
}

TEST("sgl emit - a comparison EMIT-306 decides for every integer of the type is a constant")
{
    // no integer is 7.5, and an unsigned integer is never below a negative constant
    for (auto const condition : {"float(i) == 7.5", "float(i) != 7.5", "float(u) < -0.5", "float(u) >= -0.5",
                                 "(us as half) <= -1.0", "(ul as double) > -3e9"})
    {
        auto const routes = compiled(program_of(condition));
        CHECK(no_float_comparison(routes)).dump("condition", condition).dump("program", routes.spirv_program);
        for (auto const code : {"ieq", "ine", "slt", "sle", "sgt", "sge", "ult", "ule", "ugt", "uge"})
            CHECK(!either_holds(routes, code))
                .dump("condition", condition)
                .dump("code", code)
                .dump("program", routes.spirv_program);
    }
}

TEST("sgl emit - a constant at 2^p, or a denormal, keeps the float comparison (EMIT-306)")
{
    // 2^24 + 1 rounds to 2^24, so `float(i) <= 16777216.0` holds where `i <= 16777216` does not; a half's 2^11 likewise,
    // and a target that flushes reads a denormal as a zero
    for (auto const condition :
         {"float(i) <= 16777216.0", "float(i) >= -16777216.0", "float(u) < 16777216.0", "(s as half) <= 2048.0",
          "(l as double) <= 9007199254740992.0", "float(i) <= 1e-40", "float(i) < -1e-40"})
    {
        auto const routes = compiled(program_of(condition));
        CHECK((either_holds(routes, "s_to_f") || either_holds(routes, "u_to_f")))
            .dump("condition", condition)
            .dump("program", routes.spirv_program);
    }
}

TEST("sgl emit - a text route writes the float comparison as the source has it (EMIT-306)")
{
    auto const text
        = sgl::compile_to_text({.source = program_of("float(i) <= 7.5"),
                                .entry_point = "cs",
                                .target = target::hlsl_dx12,
                                .device_features = sgl::check::feature_set(feature::shader_f16, feature::shader_f64)
                                                 | feature::shader_int16 | feature::shader_int64,
                                .native = native_route::text});
    REQUIRE(text.has_value()).dump("error", text.has_error() ? text.error() : cc::string());
    CHECK(text.value().text.contains("7.5")).dump("text", text.value().text);
}

TEST("sgl ir - EMIT-306 leaves a NaN, an infinity, a denormal and a constant at 2^p as they are")
{
    for (auto const code : k_compares)
    {
        for (auto const bits : {u64(0x7f800000u), u64(0xff800000u), u64(0x7fc00000u), u64(0x00000001u),
                                u64(0x80000001u), u64(0x007fffffu), bits_of(16777216.0f), bits_of(-16777216.0f)})
            CHECK(integer_comparison_of(code, true, 32, 32, bits).kind == integer_comparison::form::stays).dump("bits", bits);
        // a half's 2^11 and its denormals, a double's 2^53 and its infinity
        CHECK(integer_comparison_of(code, true, 16, 16, 0x6800u).kind == integer_comparison::form::stays);
        CHECK(integer_comparison_of(code, false, 16, 16, 0xe800u).kind == integer_comparison::form::stays);
        CHECK(integer_comparison_of(code, true, 16, 16, 0x0001u).kind == integer_comparison::form::stays);
        CHECK(integer_comparison_of(code, true, 16, 16, 0x7c00u).kind == integer_comparison::form::stays);
        CHECK(integer_comparison_of(code, true, 64, 64, bits_of(9007199254740992.0)).kind
              == integer_comparison::form::stays);
        CHECK(integer_comparison_of(code, true, 64, 64, u64(0x7ff0000000000000u)).kind == integer_comparison::form::stays);
        // the largest of each under 2^p takes it
        CHECK(integer_comparison_of(code, true, 16, 16, 0x67ffu).kind != integer_comparison::form::stays);
        CHECK(integer_comparison_of(code, true, 64, 64, bits_of(9007199254740991.0)).kind
              != integer_comparison::form::stays);
        // a zero of either sign takes it
        CHECK(integer_comparison_of(code, true, 32, 32, bits_of(-0.0f)).kind == integer_comparison::form::compares);
    }
}

namespace
{
/// The ints and uints are checked in 16 slices of 2^28, a test each, so a thorough run's 2^32 of each reports progress
/// to the watchdog as each slice finishes, and the slices run side by side.
constexpr i64 k_slices = 16;

/// Checks EMIT-306's integer comparison against the float one for the ints and the uints of `slice`, the integers
/// whose offset from the type's least lies in `[slice * 2^28, (slice + 1) * 2^28)`: every one in a thorough run, and
/// in a quick one every integer within 2^12 of zero and of 2^24 either side, where the rounding starts, a stride
/// through the rest, and the type's greatest.
void check_int_slice(i64 slice)
{
    // the constants either side of what changes: a whole one, halves, a fraction, a zero's two signs, and the largest
    // floats under 2^24, where the integers past them start to round
    constexpr f32 constants[] = {0.0f, -0.0f, 7.0f, 7.5f, -7.5f, 0.3f, -0.3f, 8388607.5f, 16777215.0f, -16777215.0f};
    struct pair
    {
        f32 constant = 0.0f;
        op code = op::fle;
        integer_comparison made;
        i64 wrong = 0;
        i64 first = 0;
    };
    for (auto const is_signed : {true, false})
    {
        auto pairs = cc::vector<pair>();
        for (auto const c : constants)
            for (auto const code : k_compares)
                if (auto const made = integer_comparison_of(code, is_signed, 32, 32, bits_of(c));
                    made.kind != integer_comparison::form::stays)
                    pairs.push_back({.constant = c, .code = code, .made = made});
        REQUIRE(pairs.size() == isize(sizeof(constants) / sizeof(constants[0])) * isize(sizeof(k_compares) / sizeof(op)));
        auto const type_least = is_signed ? i64(-2147483648) : i64(0);
        auto const least = type_least + slice * (i64(1) << 28);
        auto const greatest = least + (i64(1) << 28) - 1;
        auto const visit = [&](i64 i)
        {
            auto const converted = is_signed ? f32(i32(i)) : f32(u32(i));
            for (auto& p : pairs)
                if (compared(p.code, converted, p.constant) != integer_compared(p.made, i, is_signed, 32)
                    && p.wrong++ == 0)
                    p.first = i;
        };
        auto const range = [&](i64 from, i64 to, i64 step)
        {
            for (auto i = cc::max(from, least); i <= cc::min(to, greatest); i += step)
                visit(i);
        };
        if (nx::is_thorough())
            range(least, greatest, 1);
        else
        {
            for (auto const centre : {i64(0), i64(16777216), i64(-16777216)})
                range(centre - 4096, centre + 4096, 1);
            range(least, greatest, 4093);
            visit(greatest);
        }
        for (auto const& p : pairs)
            CHECK(p.wrong == 0)
                .dump("signed", is_signed)
                .dump("slice", slice)
                .dump("constant", f64(p.constant))
                .dump("code", int(p.code))
                .dump("first", p.first);
    }
}
} // namespace

TEST("sgl ir - EMIT-306's integer comparison agrees with the float one for ints and uints 0 (thorough: every one)")
{
    check_int_slice(0);
}
TEST("sgl ir - EMIT-306's integer comparison agrees with the float one for ints and uints 1 (thorough: every one)")
{
    check_int_slice(1);
}
TEST("sgl ir - EMIT-306's integer comparison agrees with the float one for ints and uints 2 (thorough: every one)")
{
    check_int_slice(2);
}
TEST("sgl ir - EMIT-306's integer comparison agrees with the float one for ints and uints 3 (thorough: every one)")
{
    check_int_slice(3);
}
TEST("sgl ir - EMIT-306's integer comparison agrees with the float one for ints and uints 4 (thorough: every one)")
{
    check_int_slice(4);
}
TEST("sgl ir - EMIT-306's integer comparison agrees with the float one for ints and uints 5 (thorough: every one)")
{
    check_int_slice(5);
}
TEST("sgl ir - EMIT-306's integer comparison agrees with the float one for ints and uints 6 (thorough: every one)")
{
    check_int_slice(6);
}
TEST("sgl ir - EMIT-306's integer comparison agrees with the float one for ints and uints 7 (thorough: every one)")
{
    check_int_slice(7);
}
TEST("sgl ir - EMIT-306's integer comparison agrees with the float one for ints and uints 8 (thorough: every one)")
{
    check_int_slice(8);
}
TEST("sgl ir - EMIT-306's integer comparison agrees with the float one for ints and uints 9 (thorough: every one)")
{
    check_int_slice(9);
}
TEST("sgl ir - EMIT-306's integer comparison agrees with the float one for ints and uints 10 (thorough: every one)")
{
    check_int_slice(10);
}
TEST("sgl ir - EMIT-306's integer comparison agrees with the float one for ints and uints 11 (thorough: every one)")
{
    check_int_slice(11);
}
TEST("sgl ir - EMIT-306's integer comparison agrees with the float one for ints and uints 12 (thorough: every one)")
{
    check_int_slice(12);
}
TEST("sgl ir - EMIT-306's integer comparison agrees with the float one for ints and uints 13 (thorough: every one)")
{
    check_int_slice(13);
}
TEST("sgl ir - EMIT-306's integer comparison agrees with the float one for ints and uints 14 (thorough: every one)")
{
    check_int_slice(14);
}
TEST("sgl ir - EMIT-306's integer comparison agrees with the float one for ints and uints 15 (thorough: every one)")
{
    check_int_slice(15);
}

TEST("sgl ir - EMIT-306's integer comparison agrees with the float one for every short and the longs near 2^53")
{
    // every short to a half, rounded to nearest as SGL's soft maths does, against halves on either side of 2^11
    namespace soft = sgl::builtins::impl;
    for (auto const c : {0.0, 7.5, -7.5, 2047.0, -2047.0, 1000.25, 0.3})
    {
        auto const half_bits = soft::half_bits_of(c);
        auto const value = f64(soft::float_of_half_bits(half_bits));
        for (auto const code : k_compares)
        {
            auto const made = integer_comparison_of(code, true, 16, 16, half_bits);
            REQUIRE(made.kind != integer_comparison::form::stays).dump("constant", c);
            auto wrong = 0;
            for (auto i = -32768; i <= 32767; ++i)
            {
                auto const converted = f64(soft::float_of_half_bits(soft::half_bits_of(f64(i))));
                wrong += compared(code, converted, value) != integer_compared(made, i, true, 16) ? 1 : 0;
            }
            CHECK(wrong == 0).dump("constant", c).dump("code", int(code));
        }
    }
    // a long to a double: every long within 2^12 of zero and of 2^53 either side, where the conversion starts to round,
    // and the longs' extremes, against the largest doubles under 2^53 and constants near zero
    constexpr auto p53 = i64(1) << 53;
    for (auto const c : {7.5, -7.5, 0.3, 3e9, -3e9, 9007199254740991.0, -9007199254740991.0, 4503599627370495.5})
        for (auto const code : k_compares)
        {
            auto const made = integer_comparison_of(code, true, 64, 64, bits_of(c));
            REQUIRE(made.kind != integer_comparison::form::stays).dump("constant", c);
            auto wrong = i64(0);
            auto first = i64(0);
            auto const visit = [&](i64 i)
            {
                if (compared(code, f64(i), c) != integer_compared(made, i, true, 64) && wrong++ == 0)
                    first = i;
            };
            for (auto const centre : {i64(0), p53, -p53, p53 / 2, -p53 / 2})
                for (auto i = centre - 4096; i <= centre + 4096; ++i)
                    visit(i);
            for (auto const i : {i64(-9223372036854775807) - 1, i64(9223372036854775807), p53 * 2 + 1, -p53 * 2 - 1})
                visit(i);
            CHECK(wrong == 0).dump("constant", c).dump("code", int(code)).dump("first", first);
        }
}

namespace
{
/// What the integer comparison `made` gives for `i`, an unsigned integer of up to 64 bits.
[[nodiscard]] bool unsigned_compared(integer_comparison const& made, u64 i)
{
    if (made.kind == integer_comparison::form::decided)
        return made.value;
    auto const bound = made.bound;
    switch (made.code)
    {
    case op::ule:
        return i <= bound;
    case op::ult:
        return i < bound;
    case op::uge:
        return i >= bound;
    case op::ugt:
        return i > bound;
    case op::ieq:
        return i == bound;
    case op::ine:
        return i != bound;
    default:
        return false; // a signed comparison of an unsigned integer is wrong here
    }
}
} // namespace

TEST("sgl ir - EMIT-306 agrees for every short and ushort against a sweep of halves, rounded and at a float's "
     "precision (thorough: every one)")
{
    namespace soft = sgl::builtins::impl;
    auto constants = cc::vector<u32>();
    // every 37th half under 2^11 in a thorough run and every 296th in a quick one, of either sign, and the edges
    for (auto h = u32(0); h < 0x6800u; h += nx::is_thorough() ? 37u : 296u)
    {
        constants.push_back(h);
        constants.push_back(h | 0x8000u);
    }
    for (auto const h : {0x0000u, 0x8000u, 0x0400u, 0x8400u, 0x3800u, 0xb800u, 0x3c00u, 0xbc00u, 0x67ffu, 0xe7ffu,
                         0x6400u, 0xe400u, 0x63ffu, 0xe3ffu, 0x5fffu, 0xdfffu})
        constants.push_back(h);
    auto wrong = 0;
    auto first = cc::string();
    for (auto const is_signed : {true, false})
        for (auto const h : constants)
        {
            if ((h & 0x7c00u) == 0 && (h & 0x3ffu) != 0)
                continue; // a denormal stays, tested above
            auto const c = f64(soft::float_of_half_bits(h));
            for (auto const code : k_compares)
            {
                auto const made = integer_comparison_of(code, is_signed, 16, 16, h);
                if (made.kind == integer_comparison::form::stays)
                {
                    ++wrong;
                    first = cc::format("stays: {} {}", c, int(code));
                    continue;
                }
                for (auto n = 0; n < 65536; ++n)
                {
                    auto const i = is_signed ? i64(i16(u16(n))) : i64(n);
                    // a quick run takes every integer within 2^11 + 64 of zero, where the halves are exact and the
                    // bounds lie, either type's ends, and a stride through the rest; a thorough one every integer
                    auto const magnitude = i < 0 ? -i : i;
                    auto const kept
                        = magnitude <= 2112 || magnitude >= 32704 || n <= 64 || n >= 65536 - 64 || n % 61 == 0;
                    if (!kept && !nx::is_thorough())
                        continue;
                    auto const rounded = f64(soft::float_of_half_bits(soft::half_bits_of(f64(i))));
                    auto const wide = f64(f32(i)); // EVAL-96: the conversion kept at a float's precision
                    auto const expected = compared(code, rounded, c);
                    auto const got = is_signed ? integer_compared(made, i, true, 16) : unsigned_compared(made, u64(i));
                    if (expected != got || compared(code, wide, c) != got)
                        if (wrong++ == 0)
                            first = cc::format("signed {} c {} code {} i {}", is_signed, c, int(code), i);
                }
            }
        }
    CHECK(wrong == 0).dump("first", first);
}

TEST("sgl ir - EMIT-306 agrees for ulongs at 2^53, 2^63 and the type's greatest, and for longs at their least")
{
    constexpr auto p53 = u64(1) << 53;
    constexpr double constants[] = {7.5,
                                    -7.5,
                                    -0.5,
                                    -0.0,
                                    0.0,
                                    0.3,
                                    -1.0,
                                    9007199254740991.0,
                                    -9007199254740991.0,
                                    4503599627370495.5,
                                    -4503599627370495.5,
                                    2.2250738585072014e-308,
                                    -2.2250738585072014e-308};
    auto centres = cc::vector<u64>{0, p53, p53 / 2, u64(1) << 63, ~u64(0), ~u64(0) - p53};
    auto wrong = 0;
    auto first = cc::string();
    for (auto const c : constants)
        for (auto const code : k_compares)
        {
            auto const u = integer_comparison_of(code, false, 64, 64, bits_of(c));
            auto const s = integer_comparison_of(code, true, 64, 64, bits_of(c));
            CHECK(u.kind != integer_comparison::form::stays).dump("c", c);
            CHECK(s.kind != integer_comparison::form::stays).dump("c", c);
            for (auto const centre : centres)
                for (auto d = u64(0); d <= 8192; ++d)
                {
                    auto const i = centre - 4096 + d;
                    if (compared(code, f64(i), c) != unsigned_compared(u, i) && wrong++ == 0)
                        first = cc::format("ulong c {} code {} i {}", c, int(code), i);
                    if (compared(code, f64(i64(i)), c) != integer_compared(s, i64(i), true, 64) && wrong++ == 0)
                        first = cc::format("long c {} code {} i {}", c, int(code), i64(i));
                }
        }
    CHECK(wrong == 0).dump("first", first);
}

TEST("sgl ir - EMIT-306 agrees for ints and uints near 2^23, 2^24 and the types' extremes with negative fractions")
{
    constexpr f32 constants[]
        = {-8388607.5f, 8388607.5f,   -0.5f,       0.5f,         -1.0f,       1.0f,        2e-38f,
           -2e-38f,     -4194303.75f, 4194303.75f, -16777215.0f, 16777215.0f, -8388608.0f, 8388608.0f};
    constexpr i64 centres[]
        = {0, 1 << 23, -(1 << 23), 1 << 24, -(1 << 24), i64(-2147483648), 2147483647, i64(4294967295), i64(2147483648)};
    auto wrong = 0;
    auto first = cc::string();
    for (auto const c : constants)
        for (auto const code : k_compares)
        {
            auto const u = integer_comparison_of(code, false, 32, 32, bits_of(c));
            auto const s = integer_comparison_of(code, true, 32, 32, bits_of(c));
            CHECK(u.kind != integer_comparison::form::stays).dump("c", f64(c));
            CHECK(s.kind != integer_comparison::form::stays).dump("c", f64(c));
            for (auto const centre : centres)
                for (auto i = centre - 4096; i <= centre + 4096; ++i)
                {
                    if (i >= 0 && i <= i64(4294967295) && compared(code, f32(u32(i)), c) != unsigned_compared(u, u64(i))
                        && wrong++ == 0)
                        first = cc::format("uint c {} code {} i {}", f64(c), int(code), i);
                    if (i >= i64(-2147483648) && i <= 2147483647
                        && compared(code, f32(i32(i)), c) != integer_compared(s, i, true, 32) && wrong++ == 0)
                        first = cc::format("int c {} code {} i {}", f64(c), int(code), i);
                }
        }
    CHECK(wrong == 0).dump("first", first);
}

TEST("sgl emit - EMIT-306 mirrors each comparison, folds through a widening, and leaves a resized float and a vector")
{
    struct row
    {
        cc::string_view condition;
        cc::string_view code;
    };
    constexpr row folded[] = {
        {"7.5 >= float(i)", "sle"},
        {"7.5 < float(i)", "sgt"},
        {"7.0 == float(i)", "ieq"},
        {"7.0 != float(i)", "ine"},
        {"-7.5 >= (s as half)", "sle"},
        {"-7.5 < (us as half)", ""}, // decided: every ushort is past -7.5
        {"(l as double) == -9007199254740991.0", "ieq"},
        // a short widened to an int, then converted: the int's comparison
        {"float(s as int) <= 7.5", "sle"},
    };
    for (auto const& r : folded)
    {
        auto const routes = compiled(program_of(r.condition));
        if (!r.code.empty())
            CHECK(both_hold(routes, r.code)).dump("condition", r.condition).dump("program", routes.spirv_program);
        CHECK(no_float_comparison(routes)).dump("condition", r.condition).dump("program", routes.spirv_program);
    }
    // a half converted on to a float keeps the float comparison: the fold matches the conversion itself alone
    {
        auto const routes = compiled(program_of("((s as half) as float) <= 7.5"));
        CHECK(both_hold(routes, "fle")).dump("program", routes.spirv_program);
    }
    // a vector's comparison stays a float one
    {
        auto const routes = compiled(program_of("all(float2(float(i), float(i + 1)) <= float2(7.5, 8.5))"));
        CHECK(both_hold(routes, "fle")).dump("program", routes.spirv_program);
    }
}

TEST("sgl emit - EMIT-306's bound is the floor or the ceiling in the written program")
{
    auto const routes = compiled(program_of("(float(i) <= -7.5) == ((s as half) > -7.5)"));
    // `float(i) <= -7.5` is `i <= -8`, and `half(s) > -7.5` is `s > -8`, a short's bits
    for (auto const text : {"= sle %4 0xfffffff8", "= sgt %5 0xfff8"})
        CHECK((routes.dxil_program.contains(text) && routes.spirv_program.contains(text)))
            .dump("text", text)
            .dump("program", routes.spirv_program);
}

TEST("sgl emit - EMIT-306's negative bound of a short is a sign-extended literal in SPIR-V, as Vulkan validates it")
{
    // `h >= -7.5` is `s >= -7`, a fold's bits masked to 16; SPIR-V's literal of a signed 16-bit integer fills its word
    auto const features = sgl::check::feature_set(feature::shader_f16, feature::shader_f64) | feature::shader_int16
                        | feature::shader_int64;
    auto const spirv = sgl::compile_to_text({.source = program_of("(s as half) >= -7.5"),
                                             .entry_point = "cs",
                                             .target = target::hlsl_vulkan,
                                             .device_features = features,
                                             .native = native_route::require});
    REQUIRE(spirv.has_value()).dump("error", spirv.has_error() ? spirv.error() : cc::string());
    auto const& words = spirv.value().spirv;
    REQUIRE(words.size() > 5);
    auto sign_extended = 0;
    auto masked = 0;
    // an OpConstant of one literal word: its word count 4 and opcode 43, then the type, the id and the literal
    for (auto at = isize(5); at < words.size();)
    {
        auto const count = isize(words[at] >> 16);
        if (count == 0)
            break;
        if (words[at] == ((4u << 16) | 43u) && at + 3 < words.size())
        {
            sign_extended += words[at + 3] == 0xfffffff9u ? 1 : 0;
            masked += words[at + 3] == 0x0000fff9u ? 1 : 0;
        }
        at += count;
    }
    CHECK(sign_extended == 1);
    CHECK(masked == 0);
}
