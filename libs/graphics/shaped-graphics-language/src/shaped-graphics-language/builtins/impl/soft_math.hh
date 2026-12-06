#pragma once

#include <shaped-graphics-language/fwd.hh>

// The transcendental functions the interpreter evaluates builtins with, and F1 folds them with, written out rather
// than taken from a libm.
//
// A host's libm differs from another's in the last bit, and two runs of one tree must meet the same bits on every
// machine, since a test's verdict, the editor's marks and a folded constant are compared across them.
// So each is plain f64 arithmetic, compiled without contraction: a range reduction and a series.
// Of a float's or a half's argument, sin, cos, tan, exp, log, atan and what register_math builds of them measured within
// 2^-44 of the exact value, relative, against 200-bit references over every half and floats of every binade.
// So one rounding to a float or a half lands within 0.5 + 2^-20 of its last place, correctly rounded wherever measured.

namespace sgl::builtins::impl
{
[[nodiscard]] f64 soft_sqrt(f64 x);
/// The f64 nearest the root, as IEEE 754's sqrt; what a double's `sqrt` is, which soft_sqrt is not to the last bit.
[[nodiscard]] f64 correctly_rounded_sqrt(f64 x);
/// `a * b + c` rounded once, to nearest, ties to even, whatever the sizes of the product and the sum.
[[nodiscard]] f64 soft_fma(f64 a, f64 b, f64 c);
/// `a * b + c` rounded to odd, where `a * b` is exact in an f64, as a float or a half product is.
/// Narrowing the result to a float or a half then rounds once: f64 keeps more than twice their bits plus two.
[[nodiscard]] f64 fma_to_odd(f64 a, f64 b, f64 c);
[[nodiscard]] f64 soft_exp(f64 x);
/// -inf at 0, and NaN below it.
[[nodiscard]] f64 soft_log(f64 x);
[[nodiscard]] f64 soft_sin(f64 x);
[[nodiscard]] f64 soft_cos(f64 x);
[[nodiscard]] f64 soft_atan(f64 x);
/// The angle of (x, y) in -pi..pi, and 0 at the origin.
[[nodiscard]] f64 soft_atan2(f64 y, f64 x);
/// `exp(x * ln 2)`, `log(x) / ln 2` and `1 / sqrt(x)`: what the interpreter's `exp2`, `log2` and `inverse_sqrt` are,
/// and SGL's own routes fold them with, so a run and a fold meet the same bits.
[[nodiscard]] f64 soft_exp2(f64 x);
[[nodiscard]] f64 soft_log2(f64 x);
[[nodiscard]] f64 soft_inverse_sqrt(f64 x);
/// `pow` as every target computes it: EMIT-294's or EMIT-300's written form where `y` is one, each step rounded to a
/// float, or to a half where `is_half`; `exp(y * log(x))` elsewhere, and 0 at an `x` of 0.
[[nodiscard]] f64 soft_pow(f64 x, f64 y, bool is_half);

/// Integral parts; NaN, an infinity and anything past 2^52 are returned as they are.
[[nodiscard]] f64 soft_floor(f64 x);
[[nodiscard]] f64 soft_trunc(f64 x);
/// Ties to even, as WGSL's `round` and HLSL's do.
[[nodiscard]] f64 soft_round(f64 x);

/// The largest exponent of `pow` that EMIT-294 writes as a chain of multiplications.
constexpr i32 k_max_multiplied_exponent = 256;
/// `x` to the power `n`, 0 <= n <= 256, by EMIT-294's chain: from the top bit of `n` down, a square, then a product
/// with `x` where the bit is set, each rounded to f32, or to a half where `is_half`, as a target's multiplication is.
[[nodiscard]] f32 multiplied_power(f32 x, i32 n, bool is_half = false);

/// An exponent of `pow` that EMIT-294 or EMIT-300 writes without a target's `pow`: `n`, `-n`, `n + 0.5` or `-(n + 0.5)`,
/// `n` an integer 0 to 256; `n` is -1 for every other exponent, and `-0` is the `n` of 0.
struct written_exponent
{
    i32 n = -1;
    /// `n + 0.5`, whose half is a square root.
    bool has_half = false;
    /// The reciprocal of the power of `-y`.
    bool is_negative = false;

    [[nodiscard]] bool is_written() const { return n >= 0; }
};
[[nodiscard]] written_exponent written_exponent_of(f64 y);
/// `x` to the power `w`, as EMIT-300 writes it at `.ieee`: the chain of `n`, times `sqrt(x)` where `w` has a half (or
/// the root alone at `n` of 0), plus 0; where `w` is negative, 1 divided by the chain times `sqrt(x)`, with no `+ 0`.
/// `sqrt` is the interpreter's, and each operation is rounded to f32, or to a half where `is_half`, as the tree a
/// target computes is.
[[nodiscard]] f32 written_power(f32 x, written_exponent w, bool is_half = false);

/// The half closest to `x`, ties to even, as its bits; what `pack_half2x16` stores and what a `half` holds.
/// TEMPORARY(debt-sgl-soft-math-half-conversion): clean-core has no half type yet, and SGL cannot reach `tg::f16`.
[[nodiscard]] u32 half_bits_of(f32 x);
/// The same from an f64, rounded once from the f64 the literal parses to, which an f32 in between would round twice.
[[nodiscard]] u32 half_bits_of(f64 x);
/// Exact, since every half is an f32.
[[nodiscard]] f32 float_of_half_bits(u32 h);
} // namespace sgl::builtins::impl
