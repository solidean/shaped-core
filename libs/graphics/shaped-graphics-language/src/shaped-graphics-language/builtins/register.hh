#pragma once

#include <shaped-graphics-language/builtins/registry.hh>

/// Registration is explicit: one function calls the topics in a fixed order.
/// So the generated prelude is deterministic, and no linker can drop a translation unit nobody names.
/// Until SGL has generics, a family of overloads is a C++ loop here that formats one signature per type.

namespace sgl::builtins
{
/// Every topic below, in the order the generated file shows them; `r` is not finalized.
void register_builtins(registry& r);

/// `float`, `int`, `uint` and `bool` with their vectors, `mat4` and `mat3`; first, since every signature names them.
void register_types(registry& r);
/// Arithmetic, comparisons and the scalar functions of `float`, `int`, `uint` and `bool`.
void register_scalar_math(registry& r);
/// The componentwise families of the vectors, and what `pos3` and `vec3` mean together.
void register_vector_math(registry& r);
/// `mat4` times a matrix, a position, a direction and a plain four-vector, and its determinant; `mat3` of its columns, times a vector.
void register_transforms(registry& r);
/// `x as T` between `float`, `int` and `uint` of one width, as operator functions of `as`, and `T(x)` beside it.
void register_conversions(registry& r);
/// The texture and image methods, for every shape.
void register_textures(registry& r);
/// The loads and stores of raw memory, `bytes`, a 32-bit word at a time.
void register_bytes(registry& r);
/// `&`, `|`, `^`, `~`, `<<` and `>>` of `int`, `uint` and their vectors.
void register_bit_math(registry& r);
/// Arithmetic, comparisons, bits and `abs`, `min`, `max` and `clamp` of `long`, `ulong`, `double` and their vectors.
void register_64_bit_math(registry& r);
/// Transcendentals, rounding, derivatives, geometry, integer bit functions, packing and reinterpreting bits.
void register_math(registry& r);
/// The rounding, roots, geometry and tests of a double and its vectors, which the text writes as HLSL of its own.
void register_double_math(registry& r);
/// The barriers of a compute workgroup, its uniform load, the atomics and a geometry stage's streams.
void register_sync(registry& r);
/// The subgroup and quad operations.
void register_subgroups(registry& r);
/// The steps of an inline ray query, `ray_flags`, and the emulated trace's view of sg's acceleration pool.
void register_raytracing(registry& r);
/// What a compile writes for, which a `const if` branches on: `target_api`, `target_language` and `has` (CHK-426).
void register_target(registry& r);

/// PROTOTYPE (autodiff): each record's `derivative`, by its name or its operator; after `finalize`, which reads names.
void state_derivatives(registry& r);
/// Whether a call of `f` can carry a derivative: it gives a float, and takes one.
[[nodiscard]] bool carries_derivative(registry const& r, function_record const& f);
} // namespace sgl::builtins

/// What the topic files share.
namespace sgl::builtins::impl
{
/// Every builtin type a value of passes through `select` whole, and through `workgroup_uniform_load` (CHK-365, CHK-374).
inline constexpr cc::string_view k_selectable[]
    = {"float", "float2", "float3", "float4", "int",    "int2",   "int3",    "int4",    "uint",    "uint2",  "uint3",
       "uint4", "bool",   "bool2",  "bool3",  "bool4",  "vec3",   "pos3",    "hpos4",   "half",    "half2",  "half3",
       "half4", "short",  "short2", "short3", "short4", "ushort", "ushort2", "ushort3", "ushort4", "long",   "long2",
       "long3", "long4",  "ulong",  "ulong2", "ulong3", "ulong4", "double",  "double2", "double3", "double4"};

/// `@pure @operator("op") fun name(a: lhs, b: rhs) -> result`, written `a op b` by every target.
void add_infix(registry& r,
               cc::string_view op,
               cc::string_view name,
               cc::string_view lhs,
               cc::string_view rhs,
               cc::string_view result,
               evaluator evaluate,
               undefined_check undefined_when = nullptr);

/// `@pure @operator("op") fun name(a: lhs, b: rhs) -> result`, with a spelling of its own.
void add_operator(registry& r,
                  cc::string_view op,
                  cc::string_view name,
                  cc::string_view lhs,
                  cc::string_view rhs,
                  cc::string_view result,
                  evaluator evaluate,
                  spelling write,
                  undefined_check undefined_when = nullptr);

/// `!=` of float or half lanes, true where either is a NaN (EMIT-186): HLSL writes it `!(a == b)`, since DXC lowers its
/// own float `!=` to SPIR-V as an ordered compare, false for a NaN; every other target writes `a != b`.
[[nodiscard]] spelling float_not_equal();
/// The whole-vector `!=` of float or half lanes, `any` over each lane's `float_not_equal`.
[[nodiscard]] spelling float_vectors_differ();

/// `/` and `%` of `int`, `uint` and their vectors, componentwise, each reading its kind off its leaves.
/// Both truncate toward zero, as every target does: `-7 / 2 == -3` and `-7 % 3 == -1`.
void divide_integers(cc::span<check::scalar const> in, cc::vector<check::scalar>& out);
void remainder_integers(cc::span<check::scalar const> in, cc::vector<check::scalar>& out);
/// A zero divisor, and the one quotient that overflows `int`: the values no target agrees on.
[[nodiscard]] cc::string_view integer_division_undefined(cc::span<check::scalar const> in);
/// The same of a short, whose operands arrive widened to ints (`scalar::widened`): the most negative short by -1.
[[nodiscard]] cc::string_view short_division_undefined(cc::span<check::scalar const> in);

/// What CHK-312 refuses where every operand is constant, componentwise: what WGSL refuses of an int and a uint, and the
/// same of a long and a ulong, whose signed overflow has no value (EVAL-150).
/// A constant int or long is folded exactly, so a value outside its type is an error there; a uint and a ulong wrap.
[[nodiscard]] cc::string_view sum_unrepresentable(cc::span<check::scalar const> in);
[[nodiscard]] cc::string_view difference_unrepresentable(cc::span<check::scalar const> in);
[[nodiscard]] cc::string_view product_unrepresentable(cc::span<check::scalar const> in);
/// The most negative int or long, negated or made absolute.
[[nodiscard]] cc::string_view negation_unrepresentable(cc::span<check::scalar const> in);
/// An int or a long shifted left past its sign, or a uint or a ulong past its top bit.
[[nodiscard]] cc::string_view shift_left_unrepresentable(cc::span<check::scalar const> in);
/// CHK-312 of a short, whose constants arrive widened to ints (`scalar::widened`): a value outside the shorts.
[[nodiscard]] cc::string_view short_sum_unrepresentable(cc::span<check::scalar const> in);
[[nodiscard]] cc::string_view short_difference_unrepresentable(cc::span<check::scalar const> in);
[[nodiscard]] cc::string_view short_product_unrepresentable(cc::span<check::scalar const> in);
/// The most negative short, negated or made absolute.
[[nodiscard]] cc::string_view short_negation_unrepresentable(cc::span<check::scalar const> in);
/// A negative int converted to uint.
[[nodiscard]] cc::string_view negative_as_uint(cc::span<check::scalar const> in);

/// EVAL-83's float `%`: the remainder `a - b * trunc(a / b)` takes in exact arithmetic, always a float, signed as `a`.
/// It is a NaN where `b` is zero or `a` is infinite, and `a` itself where only `b` is.
[[nodiscard]] f32 exact_remainder(f32 a, f32 b);
/// `a % b` of floats, componentwise: `exact_remainder`, which LEGAL-75 writes out at each float guarantee.
void remainder_floats(cc::span<check::scalar const> in, cc::vector<check::scalar>& out);
/// `a % b` in HLSL and WGSL, `fmod(a, b)` in MSL, which has no `%` of floats: what a `%` LEGAL-75 leaves is written as.
[[nodiscard]] spelling float_remainder();

/// `@pure @operator("-") fun name(x: type) -> type`, written `-x` by every target.
void add_negate(registry& r, cc::string_view name, cc::string_view type, evaluator evaluate);

/// `@pure fun name(p0: t0, p1: t1, …) -> result`, written as a call of `write.text` or of `name`.
/// `parameters` alternates names and types: `{"a", "float3", "b", "float3"}`.
void add_function(registry& r,
                  cc::string_view name,
                  cc::span<cc::string_view const> parameters,
                  cc::string_view result,
                  evaluator evaluate,
                  spelling write = {},
                  cc::string_view doc = {},
                  undefined_check undefined_when = nullptr);

/// `clamp(x, low, high)` whose `low` is above its `high`, componentwise and of any kind: MSL leaves it undefined, and
/// WGSL refuses it where both are constant.
[[nodiscard]] cc::string_view clamp_undefined(cc::span<check::scalar const> in);

/// The suffix an operator function of `type` carries in its name: none for `float`, `_int`, `_color` for `float3`.
/// An operator function is found through its operator alone, so the name is documentation and shows in a dump.
[[nodiscard]] cc::string suffix_of(cc::string_view type);

/// The leaves of a vector and a scalar, either side, as two vectors of the vector's width: what a componentwise
/// evaluator of two vectors reads (CHK-358).
void spread_leaves(cc::span<check::scalar const> in, bool is_scalar_left, cc::vector<check::scalar>& out);

/// `Evaluate`, an evaluator of two vectors, over a vector and a scalar.
template <evaluator Evaluate, bool IsScalarLeft>
void spread_evaluate(cc::span<check::scalar const> in, cc::vector<check::scalar>& out)
{
    auto both = cc::vector<check::scalar>();
    spread_leaves(in, IsScalarLeft, both);
    Evaluate(both, out);
}

/// `Check`, a check of two vectors, over a vector and a scalar.
template <undefined_check Check, bool IsScalarLeft>
cc::string_view spread_check(cc::span<check::scalar const> in)
{
    auto both = cc::vector<check::scalar>();
    spread_leaves(in, IsScalarLeft, both);
    return Check(both);
}

/// The type registered under `name`, read off its declaration, since a record learns its name only in `finalize`.
[[nodiscard]] builtin_type_id registered_type(registry const& r, cc::string_view name);

/// The arguments of `c` with the scalar at `at` written as a vector of the type `c.data` names, `vec3i(s)`.
/// It is for a target that takes no vector beside a scalar for the operator at hand, as WGSL's `&` and its shifts.
[[nodiscard]] cc::vector<written> spread_arguments(call_context const& c, isize at);
/// EMIT-281: what a text writes of a dot or matrix product and of a smoothstep where the entry point's guarantee is
/// `.precise` or stricter: a call of a helper that spells out each scalar operation in the fixed order, since HLSL's
/// `mul` and `dot` reach DXIL as fused or driver-ordered operations and SPIR-V's and Metal's smoothstep as the driver's.
/// Each writes the target's own call where the entry point is looser, and each helper writes nothing there.
[[nodiscard]] written write_ordered_product(written const& lhs, written const& rhs);
[[nodiscard]] cc::string ordered_product_helper(helper_context const& c);
[[nodiscard]] written write_ordered_dot(call_context const& c);
[[nodiscard]] cc::string ordered_dot_helper(helper_context const& c);
[[nodiscard]] written write_ordered_smoothstep(call_context const& c);
[[nodiscard]] cc::string ordered_smoothstep_helper(helper_context const& c);
/// The geometry and blend whose targets' forms hide a dot or a sum: written in the fixed order at `.precise` as the
/// smoothstep is, as `sgl_ordered_<name>` helpers, and as the target's own call elsewhere.
enum class ordered_call : u32
{
    length,
    distance,
    normalize,
    reflect,
    refract,
    mix,
    cross,
};
[[nodiscard]] spelling ordered_spelling(ordered_call which);
/// The names those writers and helpers write in HLSL and MSL, which a program's names must not hide.
[[nodiscard]] cc::span<cc::string_view const> ordered_product_names(language l);
[[nodiscard]] cc::span<cc::string_view const> ordered_dot_names(language l);
[[nodiscard]] cc::span<cc::string_view const> ordered_smoothstep_names(language l);
} // namespace sgl::builtins::impl
