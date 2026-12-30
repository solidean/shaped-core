#include "register.hh"

#include <clean-core/common/assert.hh>
#include <clean-core/math/bit.hh>
#include <clean-core/string/format.hh>

using namespace sgl;
using namespace sgl::builtins;

namespace
{
constexpr cc::string_view k_signed_remainder_hlsl[] = {"sgl_srem"};

/// EVAL-83's `%` on HLSL for vulkan, which DXC writes as `OpSRem`: Vulkan leaves that undefined where an operand is
/// negative, and defines `OpSDiv`.
/// The helper's type is named, since DXC deduces a `const int` local and a literal as two types; a scalar beside a
/// vector converts to it.
written write_signed_remainder(call_context const& c)
{
    return {.text
            = cc::format("sgl_srem<{0}>({0}({1}), {0}({2}))", c.result_type, c.arguments[0].text, c.arguments[1].text)};
}

cc::string signed_remainder_helper(helper_context const& c)
{
    if (c.target != language::hlsl || !c.is_vulkan)
        return {};
    return "template <typename T>\n"
           "T sgl_srem(T a, T b)\n"
           "{\n"
           "    return a - (a / b) * b;\n"
           "}\n";
}

/// Whether the record is `%` of a signed integer type, scalar or vector.
bool is_signed_remainder(function_record const& f)
{
    auto const signature = cc::string_view(f.signature);
    if (!signature.contains("@operator(\"%\")"))
        return false;
    auto const arrow = signature.find("-> ");
    if (arrow < 0)
        return false;
    auto element = signature.subview(arrow + 3);
    while (!element.empty() && element.back() >= '0' && element.back() <= '9')
        element.remove_suffix(1);
    return element == "int" || element == "short" || element == "long";
}
} // namespace

void sgl::builtins::register_builtins(registry& r)
{
    register_types(r);
    register_scalar_math(r);
    register_vector_math(r);
    register_transforms(r);
    register_conversions(r);
    register_bit_math(r);
    register_64_bit_math(r);
    register_math(r);
    register_double_math(r);
    register_textures(r);
    register_bytes(r);
    register_sync(r);
    register_subgroups(r);
    register_raytracing(r);
    register_target(r);

    for (auto& f : r.functions)
        if (is_signed_remainder(f))
        {
            CC_ASSERT(f.write.helper == nullptr && f.write.hlsl_names.empty(), "a signed `%` has a helper of its own");
            f.write.hlsl_vulkan = write_signed_remainder;
            f.write.helper = signed_remainder_helper;
            f.write.hlsl_names = k_signed_remainder_hlsl;
        }
}

void impl::add_infix(registry& r,
                     cc::string_view op,
                     cc::string_view name,
                     cc::string_view lhs,
                     cc::string_view rhs,
                     cc::string_view result,
                     evaluator evaluate,
                     undefined_check undefined_when)
{
    add_operator(r, op, name, lhs, rhs, result, evaluate, infix(op), undefined_when);
}

namespace
{
constexpr cc::string_view k_any_name[] = {"any"};

written write_float_not_equal(call_context const& c)
{
    if (c.target != language::hlsl)
        return write_infix("!=", precedence::comparison, c.arguments[0], c.arguments[1]);
    auto const equal = write_infix("==", precedence::comparison, c.arguments[0], c.arguments[1]);
    return {.text = cc::format("!({})", equal.text), .binds = precedence::unary};
}

written write_float_vectors_differ(call_context const& c)
{
    return {.text = cc::format("any({})", write_float_not_equal(c).text)};
}
} // namespace

sgl::builtins::spelling impl::float_not_equal()
{
    return {.kind = spelling_kind::custom, .custom = write_float_not_equal};
}

sgl::builtins::spelling impl::float_vectors_differ()
{
    return {.kind = spelling_kind::custom,
            .custom = write_float_vectors_differ,
            .hlsl_names = k_any_name,
            .wgsl_names = k_any_name,
            .msl_names = k_any_name};
}

void impl::add_operator(registry& r,
                        cc::string_view op,
                        cc::string_view name,
                        cc::string_view lhs,
                        cc::string_view rhs,
                        cc::string_view result,
                        evaluator evaluate,
                        spelling write,
                        undefined_check undefined_when)
{
    r.add(function_record{
        .signature = cc::format("@pure @operator(\"{}\") fun {}(a: {}, b: {}) -> {}", op, name, lhs, rhs, result),
        .evaluate = evaluate,
        .undefined_when = undefined_when,
        .write = cc::move(write),
    });
}

namespace
{
using check::scalar;
using check::value_kind;

constexpr u32 k_int_min_bits = 0x8000'0000u;
constexpr cc::string_view k_fmod[] = {"fmod"};

} // namespace

void impl::divide_integers(cc::span<scalar const> in, cc::vector<scalar>& out)
{
    auto const width = in.size() / 2;
    for (auto i = isize(0); i < width; ++i)
    {
        auto const a = in[i];
        auto const b = in[width + i];
        if (a.kind == value_kind::scalar_uint)
            out.push_back(scalar::of_uint(b.bits == 0 ? 0 : a.bits / b.bits));
        else
            out.push_back(
                scalar::of(b.bits == 0 || (a.bits == k_int_min_bits && b.as_int() == -1) ? 0 : a.as_int() / b.as_int()));
    }
}

void impl::remainder_integers(cc::span<scalar const> in, cc::vector<scalar>& out)
{
    auto const width = in.size() / 2;
    for (auto i = isize(0); i < width; ++i)
    {
        auto const a = in[i];
        auto const b = in[width + i];
        if (a.kind == value_kind::scalar_uint)
            out.push_back(scalar::of_uint(b.bits == 0 ? 0 : a.bits % b.bits));
        else
            out.push_back(
                scalar::of(b.bits == 0 || (a.bits == k_int_min_bits && b.as_int() == -1) ? 0 : a.as_int() % b.as_int()));
    }
}

cc::string_view impl::integer_division_undefined(cc::span<scalar const> in)
{
    auto const width = in.size() / 2;
    for (auto i = isize(0); i < width; ++i)
    {
        if (in[width + i].bits == 0)
            return "an integer divided by zero";
        if (in[i].kind == value_kind::scalar_int && in[i].bits == k_int_min_bits && in[width + i].as_int() == -1)
            return "the most negative int divided by -1";
    }
    return {};
}

cc::string_view impl::short_division_undefined(cc::span<scalar const> in)
{
    auto const width = in.size() / 2;
    for (auto i = isize(0); i < width; ++i)
    {
        if (in[width + i].bits == 0)
            return "an integer divided by zero";
        if (in[i].kind == value_kind::scalar_int && in[i].as_int() == -32768 && in[width + i].as_int() == -1)
            return "the most negative short divided by -1";
    }
    return {};
}

namespace
{
enum class arithmetic : u8
{
    sum,
    difference,
    product,
};

/// The exact value of `a op b` of two signed 64-bit integers, none where it is outside them.
cc::optional<i64> exact_long(arithmetic op, i64 a, i64 b)
{
    auto const ua = u64(a);
    auto const ub = u64(b);
    switch (op)
    {
    case arithmetic::sum:
    {
        auto const r = i64(ua + ub);
        if (((a ^ r) & (b ^ r)) < 0)
            return {};
        return r;
    }
    case arithmetic::difference:
    {
        auto const r = i64(ua - ub);
        if (((a ^ b) & (a ^ r)) < 0)
            return {};
        return r;
    }
    case arithmetic::product:
    {
        if (a == 0 || b == 0)
            return i64(0);
        auto constexpr min = i64(u64(1) << 63);
        if ((a == -1 && b == min) || (b == -1 && a == min))
            return {};
        auto const r = i64(ua * ub);
        if (r / b != a)
            return {};
        return r;
    }
    }
    return {};
}

/// True where some signed component of `a op b`, taken exactly, is outside its type: `[low, high]` for an int
/// component, an int's range or a widened short's, and the longs for a long one; a uint or a ulong component never is.
bool is_outside(cc::span<scalar const> in, arithmetic op, i64 low, i64 high)
{
    auto const width = in.size() / 2;
    for (auto i = isize(0); i < width; ++i)
    {
        if (in[i].kind == value_kind::scalar_long)
        {
            if (!exact_long(op, in[i].as_long(), in[width + i].as_long()).has_value())
                return true;
            continue;
        }
        if (in[i].kind != value_kind::scalar_int)
            continue;
        // two ints' sum, difference and product are exact in 64 bits
        auto const exact = exact_long(op, i64(in[i].as_int()), i64(in[width + i].as_int())).value();
        if (exact < low || exact > high)
            return true;
    }
    return false;
}

/// Whether `in` holds a long, to name the type a diagnostic speaks of.
bool has_long(cc::span<scalar const> in)
{
    for (auto const& x : in)
        if (x.kind == value_kind::scalar_long)
            return true;
    return false;
}

constexpr i64 k_int_low = -2147483648ll;
constexpr i64 k_int_high = 2147483647ll;
constexpr i64 k_short_low = -32768;
constexpr i64 k_short_high = 32767;
constexpr u64 k_long_min_bits = u64(1) << 63;
} // namespace

cc::string_view impl::sum_unrepresentable(cc::span<scalar const> in)
{
    if (!is_outside(in, arithmetic::sum, k_int_low, k_int_high))
        return {};
    return has_long(in) ? "a long sum outside the longs" : "an int sum outside the ints";
}

cc::string_view impl::difference_unrepresentable(cc::span<scalar const> in)
{
    if (!is_outside(in, arithmetic::difference, k_int_low, k_int_high))
        return {};
    return has_long(in) ? "a long difference outside the longs" : "an int difference outside the ints";
}

cc::string_view impl::product_unrepresentable(cc::span<scalar const> in)
{
    if (!is_outside(in, arithmetic::product, k_int_low, k_int_high))
        return {};
    return has_long(in) ? "a long product outside the longs" : "an int product outside the ints";
}

cc::string_view impl::negation_unrepresentable(cc::span<scalar const> in)
{
    for (auto const& x : in)
    {
        if (x.kind == value_kind::scalar_int && x.bits == k_int_min_bits)
            return "the most negative int negated";
        if (x.kind == value_kind::scalar_long && x.wide_bits() == k_long_min_bits)
            return "the most negative long negated";
    }
    return {};
}

cc::string_view impl::shift_left_unrepresentable(cc::span<scalar const> in)
{
    auto const width = in.size() / 2;
    for (auto i = isize(0); i < width; ++i)
    {
        auto const& x = in[i];
        if (x.kind == value_kind::scalar_long || x.kind == value_kind::scalar_ulong)
        {
            // a 64-bit operand's count is its low six bits (EVAL-104)
            auto const count = in[width + i].wide_bits() & 63u;
            if (x.kind == value_kind::scalar_long)
            {
                // the exact value, x times 2 to the count, is a long where shifting it back gives x
                auto const shifted = i64(x.wide_bits() << count);
                if (shifted >> count != x.as_long())
                    return "a long shifted left past its sign";
            }
            else if (count > 0 && x.wide_bits() >> (64u - count) != 0)
                return "a ulong shifted left past its top bit";
            continue;
        }
        auto const count = in[width + i].bits & 31u;
        if (x.kind == value_kind::scalar_int)
        {
            auto const exact = i64(x.as_int()) * (i64(1) << count);
            if (exact < k_int_low || exact > k_int_high)
                return "an int shifted left past its sign";
        }
        else if ((u64(x.bits) << count) >> 32 != 0)
            return "a uint shifted left past its top bit";
    }
    return {};
}

cc::string_view impl::short_sum_unrepresentable(cc::span<scalar const> in)
{
    return is_outside(in, arithmetic::sum, k_short_low, k_short_high) ? "a short sum outside the shorts" : "";
}

cc::string_view impl::short_difference_unrepresentable(cc::span<scalar const> in)
{
    return is_outside(in, arithmetic::difference, k_short_low, k_short_high) ? "a short difference outside the shorts"
                                                                             : "";
}

cc::string_view impl::short_product_unrepresentable(cc::span<scalar const> in)
{
    return is_outside(in, arithmetic::product, k_short_low, k_short_high) ? "a short product outside the shorts" : "";
}

cc::string_view impl::short_negation_unrepresentable(cc::span<scalar const> in)
{
    for (auto const& x : in)
        if (x.kind == value_kind::scalar_int && x.as_int() == k_short_low)
            return "the most negative short negated";
    return {};
}

cc::string_view impl::negative_as_uint(cc::span<scalar const> in)
{
    for (auto const& x : in)
        if (x.kind == value_kind::scalar_int && x.as_int() < 0)
            return "a negative int converted to uint";
    return {};
}

f32 impl::exact_remainder(f32 a, f32 b)
{
    auto const ua = cc::bit_cast<u32>(a) & 0x7fff'ffffu;
    auto const ub = cc::bit_cast<u32>(b) & 0x7fff'ffffu;
    auto const sign = cc::bit_cast<u32>(a) & 0x8000'0000u;
    // a zero divisor, an infinite or NaN dividend, a NaN divisor: NaN; a finite one beside an infinite divisor: itself
    if (ub == 0 || ua >= 0x7f80'0000u || ub > 0x7f80'0000u)
        return cc::bit_cast<f32>(0x7fc0'0000u);
    if (ua < ub)
        return a;
    // each a whole mantissa times 2 to its exponent, a denormal's without the implicit bit at the least exponent
    auto ea = i32(ua >> 23);
    auto eb = i32(ub >> 23);
    auto ma = u64(ua & 0x7f'ffffu);
    auto const mb = u64(ub & 0x7f'ffffu) | (eb == 0 ? 0u : 0x80'0000u);
    if (ea == 0)
        ea = 1;
    else
        ma |= 0x80'0000u;
    if (eb == 0)
        eb = 1;
    // a long division by the mantissas, 32 bits of the exponents' difference at a time
    auto m = ma % mb;
    for (auto d = ea - eb; d > 0 && m != 0;)
    {
        auto const s = d < 32 ? d : 32;
        m = (m << s) % mb;
        d -= s;
    }
    // m times 2^(eb - 150), which holds exactly: below the normal range as a denormal, a multiple of b's least bit
    auto top = 0;
    while ((m >> (top + 1)) != 0)
        ++top;
    auto const e = eb - (23 - top);
    auto const bits = m == 0 ? u32(0)
                    : e >= 1 ? (u32(e) << 23) | (u32(m << (23 - top)) & 0x7f'ffffu)
                             : u32(m << (eb - 1));
    return cc::bit_cast<f32>(bits | sign);
}

void impl::remainder_floats(cc::span<scalar const> in, cc::vector<scalar>& out)
{
    auto const width = in.size() / 2;
    for (auto i = isize(0); i < width; ++i)
        out.push_back(scalar::of(exact_remainder(in[i].as_float(), in[width + i].as_float())));
}

spelling impl::float_remainder()
{
    return {.kind = spelling_kind::custom,
            .custom = [](call_context const& c) -> written
            {
                if (c.target == language::msl)
                    return {.text = cc::format("fmod({}, {})", c.arguments[0].text, c.arguments[1].text)};
                return write_infix("%", precedence::multiplicative, c.arguments[0], c.arguments[1]);
            },
            .msl_names = k_fmod};
}

void impl::add_negate(registry& r, cc::string_view name, cc::string_view type, evaluator evaluate)
{
    r.add(function_record{
        .signature = cc::format("@pure @operator(\"-\") fun {}(x: {}) -> {}", name, type, type),
        .evaluate = evaluate,
        .write = {.kind = spelling_kind::prefix, .text = "-", .binds = precedence::unary},
    });
}

void impl::add_function(registry& r,
                        cc::string_view name,
                        cc::span<cc::string_view const> parameters,
                        cc::string_view result,
                        evaluator evaluate,
                        spelling write,
                        cc::string_view doc,
                        undefined_check undefined_when)
{
    auto list = cc::string();
    for (auto i = isize(0); i + 1 < parameters.size(); i += 2)
        list.appendf("{}{}: {}", i == 0 ? "" : ", ", parameters[i], parameters[i + 1]);
    r.add(function_record{
        .signature = cc::format("@pure fun {}({}) -> {}", name, list, result),
        .doc = doc,
        .evaluate = evaluate,
        .undefined_when = undefined_when,
        .write = cc::move(write),
    });
}

cc::string_view impl::clamp_undefined(cc::span<scalar const> in)
{
    auto const width = in.size() / 3;
    for (auto i = isize(0); i < width; ++i)
    {
        auto const low = in[width + i];
        auto const high = in[2 * width + i];
        auto is_above = low.wide_bits() > high.wide_bits();
        if (low.kind == value_kind::scalar_float)
            is_above = low.as_float() > high.as_float();
        else if (low.kind == value_kind::scalar_int)
            is_above = low.as_int() > high.as_int();
        else if (low.kind == value_kind::scalar_double)
            is_above = low.as_double() > high.as_double();
        else if (low.kind == value_kind::scalar_long)
            is_above = low.as_long() > high.as_long();
        if (is_above)
            return "clamp whose low bound is above its high one";
    }
    return {};
}

void impl::spread_leaves(cc::span<scalar const> in, bool is_scalar_left, cc::vector<scalar>& out)
{
    auto const width = in.size() - 1;
    auto const s = is_scalar_left ? in[0] : in[width];
    auto const vector = in.subspan({.offset = is_scalar_left ? 1 : 0, .size = width});
    for (auto i = isize(0); i < width; ++i)
        out.push_back(is_scalar_left ? s : vector[i]);
    for (auto i = isize(0); i < width; ++i)
        out.push_back(is_scalar_left ? vector[i] : s);
}

builtin_type_id impl::registered_type(registry const& r, cc::string_view name)
{
    for (auto i = isize(0); i < r.types.size(); ++i)
    {
        auto const declaration = cc::string_view(r.types[i].declaration);
        for (auto const keyword : {cc::string_view("struct "), cc::string_view("enum ")})
        {
            auto const at = declaration.find(keyword);
            if (at < 0)
                continue;
            auto const rest = declaration.subview(at + keyword.size());
            auto end = isize(0);
            while (end < rest.size() && rest[end] != ':' && rest[end] != '\n' && rest[end] != '[')
                ++end;
            if (rest.subview({.offset = 0, .size = end}) == name)
                return builtin_type_id(i32(i));
        }
    }
    return builtin_type_id::none;
}

cc::vector<written> impl::spread_arguments(call_context const& c, isize at)
{
    auto result = cc::vector<written>();
    for (auto const& a : c.arguments)
        result.push_back(a);
    auto const type = c.builtins.at(builtin_type_id(i32(c.data))).spelled_in(c.target);
    result[at] = {.text = cc::format("{}({})", type, c.arguments[at].text)};
    return result;
}

cc::string impl::suffix_of(cc::string_view type)
{
    if (type == "float")
        return "";
    if (type == "float3")
        return "_color";
    return cc::format("_{}", type);
}
