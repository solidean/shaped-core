#include "simplify.hh"

#include <clean-core/function/function_ref.hh>
#include <clean-core/math/bit.hh>
#include <shaped-graphics-language/builtins/impl/soft_math.hh>
#include <shaped-graphics-language/ir/ir.hh>

using namespace sgl;
using namespace sgl::ir;

// EMIT-306: a float comparison of an integer converted to a float with a constant, written as the integer's
// comparison by `simplify`.

// `c < float(i)` is `float(i) > c`, so a conversion on the right mirrors the comparison.
sgl::ir::integer_compare_match sgl::ir::integer_compare_of(program const& p,
                                                           instruction const& i,
                                                           value_ref a,
                                                           value_ref b,
                                                           cc::function_ref<value_ref(value_ref)> resolve)
{
    auto const converts = [&](value_ref v)
    {
        if (!is_operation(v))
            return false;
        auto const code = p.instructions[index_of(v)].code;
        return code == op::s_to_f || code == op::u_to_f;
    };
    auto code = i.code;
    auto converted = a;
    auto bound = b;
    if (!converts(converted))
    {
        converted = b;
        bound = a;
        code = code == op::flt ? op::fgt
             : code == op::fgt ? op::flt
             : code == op::fle ? op::fge
             : code == op::fge ? op::fle
                               : code;
        if (!converts(converted))
            return {};
    }
    auto const& conversion = p.instructions[index_of(converted)];
    auto const source = resolve(value_ref(p.operands_of(conversion)[0]));
    auto const& from = p.at(p.type_of(source));
    auto const& to = p.at(conversion.type);
    if (from.kind != type_kind::int_ || to.kind != type_kind::float_ || p.at(i.type).kind != type_kind::bool_)
        return {};
    // the bound: a scalar float constant as wide as the conversion's float
    if (!is_constant(bound))
        return {};
    auto const& c = p.constants[index_of(bound)];
    auto const& t = p.at(c.type);
    if (c.is_undefined || t.kind != type_kind::float_ || t.width != to.width)
        return {};
    auto const bits = c.is_null ? u64(0) : (u64(c.high) << 32) | c.low;
    return {.made = integer_comparison_of(code, conversion.code == op::s_to_f, from.width, to.width, bits),
            .source = source};
}

// A conversion is monotone in whichever rounding its target picks, and exact on every integer of magnitude `2^p` and
// below, `p` the float's significand bits, so where `|c| < 2^p` the floor and the integer past it convert to themselves
// and decide the comparison as the integers do.
// A bound past the type's integers decides the comparison outright.
// A NaN, an infinity, a denormal, which a target that flushes reads as a zero, and a constant at or past `2^p` stay.
sgl::ir::integer_comparison sgl::ir::integer_comparison_of(op code,
                                                           bool is_signed,
                                                           u32 integer_width,
                                                           u32 float_width,
                                                           u64 constant_bits)
{
    namespace soft = sgl::builtins::impl;
    auto const stays = integer_comparison();
    auto const fraction_bits = float_width == 16 ? 10u : float_width == 32 ? 23u : float_width == 64 ? 52u : 0u;
    if (fraction_bits == 0 || integer_width == 0 || integer_width > 64)
        return stays;
    auto const top = (u64(1) << (float_width - 1 - fraction_bits)) - 1;
    auto const exponent = (constant_bits >> fraction_bits) & top;
    if (exponent == top || (exponent == 0 && (constant_bits & ((u64(1) << fraction_bits) - 1)) != 0))
        return stays;
    auto const c = float_width == 16 ? f64(soft::float_of_half_bits(u32(constant_bits)))
                 : float_width == 32 ? f64(cc::bit_cast<f32>(u32(constant_bits)))
                                     : cc::bit_cast<f64>(constant_bits);
    auto const power = [](u32 n) { return n < 64 ? f64(u64(1) << n) : 2.0 * f64(u64(1) << 63); };
    // only a constant inside `2^p` keeps the floor and the integer past it exact
    if (!((c < 0 ? -c : c) < power(fraction_bits + 1)))
        return stays;
    // the type's least and greatest integer; a 64-bit one only gets here with `|c| < 2^53`, far inside it
    auto const least = is_signed ? -power(integer_width - 1) : 0.0;
    auto const greatest = is_signed ? power(integer_width - 1) - 1.0 : power(integer_width) - 1.0;
    auto const below = soft::soft_floor(c);
    auto const above = -soft::soft_floor(-c);
    auto const decided
        = [](bool value) { return integer_comparison{.kind = integer_comparison::form::decided, .value = value}; };
    auto made = op::unreachable;
    auto k = 0.0;
    switch (code)
    {
    case op::fle: // i <= floor(c)
        k = below;
        if (k >= greatest || k < least)
            return decided(k >= greatest);
        made = is_signed ? op::sle : op::ule;
        break;
    case op::flt: // i < ceil(c)
        k = above;
        if (k > greatest || k <= least)
            return decided(k > greatest);
        made = is_signed ? op::slt : op::ult;
        break;
    case op::fge: // i >= ceil(c)
        k = above;
        if (k <= least || k > greatest)
            return decided(k <= least);
        made = is_signed ? op::sge : op::uge;
        break;
    case op::fgt: // i > floor(c)
        k = below;
        if (k < least || k >= greatest)
            return decided(k < least);
        made = is_signed ? op::sgt : op::ugt;
        break;
    case op::feq:
    case op::fne:
        // no integer converts to a constant that is no integer, nor to one past the type's integers
        if (below != c || c < least || c > greatest)
            return decided(code == op::fne);
        k = c;
        made = code == op::feq ? op::ieq : op::ine;
        break;
    default:
        return stays;
    }
    auto const mask = integer_width >= 64 ? ~u64(0) : (u64(1) << integer_width) - 1;
    return {.kind = integer_comparison::form::compares, .code = made, .bound = u64(i64(k)) & mask};
}
