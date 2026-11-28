#pragma once

#include <shaped-graphics-language/fwd.hh>

// The transcendental functions the interpreter evaluates builtins with, written out rather than taken from a libm.
//
// A host's libm differs from another's in the last bit, and two runs of one tree must meet the same bits on every
// machine, since a test's verdict and the editor's marks are compared across them.
// So each is plain f64 arithmetic: a range reduction and a series, correct to a few ULP of f32, which is what a
// result is rounded to and what no GPU promises to match anyway.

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

/// Integral parts; NaN, an infinity and anything past 2^52 are returned as they are.
[[nodiscard]] f64 soft_floor(f64 x);
[[nodiscard]] f64 soft_trunc(f64 x);
/// Ties to even, as WGSL's `round` and HLSL's do.
[[nodiscard]] f64 soft_round(f64 x);

/// The largest exponent of `pow` that EMIT-294 writes as a chain of multiplications.
constexpr i32 k_max_multiplied_exponent = 256;
/// `y` as the `n` of EMIT-294's chain where it is an integer 0 to 256; -1 for every other value.
[[nodiscard]] i32 multiplied_exponent(f64 y);
/// `x` to the power `n`, 0 <= n <= 256, by EMIT-294's chain: from the top bit of `n` down, a square, then a product
/// with `x` where the bit is set, each rounded to f32, or to a half where `is_half`, as a target's multiplication is.
[[nodiscard]] f32 multiplied_power(f32 x, i32 n, bool is_half = false);

/// The half closest to `x`, ties to even, as its bits; what `pack_half2x16` stores and what a `half` holds.
/// TEMPORARY(debt-sgl-soft-math-half-conversion): clean-core has no half type yet, and SGL cannot reach `tg::f16`.
[[nodiscard]] u32 half_bits_of(f32 x);
/// The same from an f64, rounded once from the f64 the literal parses to, which an f32 in between would round twice.
[[nodiscard]] u32 half_bits_of(f64 x);
/// Exact, since every half is an f32.
[[nodiscard]] f32 float_of_half_bits(u32 h);
} // namespace sgl::builtins::impl
