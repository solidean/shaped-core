#pragma once

#include <shaped-graphics-language/fwd.hh>

namespace sgl::ir
{
/// Folds what is known and drops the branches that decides, which an unrolled loop is full of.
///
/// `p` must be in SSA form.
/// It keeps every side effect and each operation's float guarantee.
/// `unstructured` also folds a known branch and drops what no walk reaches, which may drop a loop whose back edge is
/// folded away, so a merge block's construct no longer holds: that is for DXIL.
/// `structured` folds a selection's known branch alone, so SPIR-V's merge and continue targets still hold.
/// It drops what no walk reaches but a block a header that stays names, which is left a label and `unreachable`.
void simplify(program& p, control_flow flow);

/// `simplify` for DXIL, `unstructured`.
void simplify(program& p);

} // namespace sgl::ir

/// What EMIT-306 makes of a float comparison of an integer converted to a float with a constant: `stays` where it keeps
/// the float comparison, `compares` where it is the integer's comparison `code` with `bound`, the bits of an integer as
/// wide as the source, and `decided` where it is `value` for every integer of the source's type.
struct sgl::ir::integer_comparison
{
    enum class form : u8
    {
        stays,
        compares,
        decided,
    };
    form kind = form::stays;
    op code = {};
    u64 bound = 0;
    bool value = false;
};

namespace sgl::ir
{

/// EMIT-306 for `float(i) code c`: `code` a float comparison with the converted integer on its left, `i` an integer of
/// `integer_width` bits, signed where `is_signed`, converted to a float of `float_width` bits, and `c` the bits of a
/// constant of that float.
/// It holds for any widths, and SGL converts an integer to the float of its own width alone.
[[nodiscard]] integer_comparison integer_comparison_of(op code,
                                                       bool is_signed,
                                                       u32 integer_width,
                                                       u32 float_width,
                                                       u64 constant_bits);

} // namespace sgl::ir

/// What EMIT-306 makes of a float comparison: `made`, and `source`, the integer it compares where `made` does not stay.
struct sgl::ir::integer_compare_match
{
    integer_comparison made;
    value_ref source = {};
};

namespace sgl::ir
{

/// EMIT-306's match of the float comparison `i` of `a` and `b`, both resolved, in `p`, `resolve` resolving the
/// integer a conversion reads.
/// It matches where one side converts an integer to a float, the other is a scalar constant of that float, and the
/// comparison's a scalar's, and stays elsewhere.
[[nodiscard]] integer_compare_match integer_compare_of(program const& p,
                                                       instruction const& i,
                                                       value_ref a,
                                                       value_ref b,
                                                       cc::function_ref<value_ref(value_ref)> resolve);
} // namespace sgl::ir
