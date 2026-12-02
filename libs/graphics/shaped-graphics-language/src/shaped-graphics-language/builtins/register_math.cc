#include <clean-core/math/bit.hh>
#include <clean-core/string/format.hh>
#include <shaped-graphics-language/builtins/impl/soft_math.hh>
#include <shaped-graphics-language/builtins/register.hh>

using namespace sgl;
using namespace sgl::builtins;
using namespace sgl::builtins::impl;

namespace
{
using check::scalar;
using check::value_kind;
using leaves = cc::span<scalar const>;
using result = cc::vector<scalar>;

// ---- componentwise floats: each computed in f64 and rounded once to a float, or straight to a half -----------------

/// The f64 `x` rounded once to the result's type: a half through a float could round twice (EVAL-153).
template <bool IsHalf>
scalar rounded(f64 x)
{
    return IsHalf ? scalar::of_half(x) : scalar::of(f32(x));
}

template <f64 (*Fn)(f64), bool IsHalf = false>
void unary(leaves in, result& out)
{
    for (auto const& x : in)
        out.push_back(rounded<IsHalf>(Fn(f64(x.as_float()))));
}

/// A unary's evaluator for a float result and for a half one.
struct per_width
{
    evaluator of_float = nullptr;
    evaluator of_half = nullptr;
};
template <f64 (*Fn)(f64)>
constexpr per_width unary_per_width = {.of_float = unary<Fn>, .of_half = unary<Fn, true>};

/// Two arguments of one width, or a scalar last one: `pow(v, 2.0)` does not exist, so both are always one width here.
template <f64 (*Fn)(f64, f64), bool IsHalf = false>
void binary(leaves in, result& out)
{
    auto const width = in.size() / 2;
    for (auto i = isize(0); i < width; ++i)
        out.push_back(rounded<IsHalf>(Fn(f64(in[i].as_float()), f64(in[width + i].as_float()))));
}

f64 tan_of(f64 x)
{
    return soft_sin(x) / soft_cos(x);
}
f64 asin_of(f64 x)
{
    return soft_atan2(x, soft_sqrt(1.0 - x * x));
}
f64 acos_of(f64 x)
{
    return soft_atan2(soft_sqrt(1.0 - x * x), x);
}
/// sinh by its series below 1, where `exp(x) - exp(-x)` would cancel the digits a small result has.
f64 sinh_of(f64 x)
{
    if (x > -1.0 && x < 1.0)
    {
        auto const x2 = x * x;
        auto term = x;
        auto sum = x;
        for (auto n = 1; n < 12; ++n)
        {
            term *= x2 / f64((2 * n) * (2 * n + 1));
            sum += term;
        }
        return sum;
    }
    return 0.5 * (soft_exp(x) - soft_exp(-x));
}
f64 cosh_of(f64 x)
{
    return 0.5 * (soft_exp(x) + soft_exp(-x));
}
f64 tanh_of(f64 x)
{
    if (x > 20.0)
        return 1.0;
    if (x < -20.0)
        return -1.0;
    if (x > -1.0 && x < 1.0)
        return sinh_of(x) / cosh_of(x);
    auto const e = soft_exp(2.0 * x);
    return (e - 1.0) / (e + 1.0);
}
f64 exp2_of(f64 x)
{
    return soft_exp(x * 0.693147180559945309417232121458176568);
}
f64 log2_of(f64 x)
{
    return soft_log(x) / 0.693147180559945309417232121458176568;
}
f64 inverse_sqrt_of(f64 x)
{
    return 1.0 / soft_sqrt(x);
}
f64 ceil_of(f64 x)
{
    return -soft_floor(-x);
}
f64 fract_of(f64 x)
{
    return x - soft_floor(x);
}
f64 sign_of(f64 x)
{
    return x > 0.0 ? 1.0 : x < 0.0 ? -1.0 : 0.0;
}
// what every target computes for a constant exponent EMIT-294 or EMIT-300 writes out, and so for any such exponent
template <bool IsHalf>
f64 pow_of(f64 x, f64 y)
{
    if (auto const w = written_exponent_of(y); w.is_written())
        return f64(written_power(f32(x), w, IsHalf));
    if (x == 0.0)
        return 0.0;
    return soft_exp(y * soft_log(x));
}
/// HLSL's `x >= edge`, so a NaN on either side gives 0.
f64 step_of(f64 edge, f64 x)
{
    return x >= edge ? 1.0 : 0.0;
}

void smoothstep(leaves in, result& out)
{
    auto const width = in.size() / 3;
    for (auto i = isize(0); i < width; ++i)
    {
        auto const low = f64(in[i].as_float());
        auto const high = f64(in[width + i].as_float());
        auto t = (f64(in[2 * width + i].as_float()) - low) / (high - low);
        t = t < 0.0 ? 0.0 : t > 1.0 ? 1.0 : t;
        out.push_back(scalar::of(f32(t * t * (3.0 - 2.0 * t))));
    }
}

/// EVAL-146: `a * b + c` rounded once, to a float or straight to a half, never to a float on the way.
template <bool IsHalf>
void fma(leaves in, result& out)
{
    auto const width = in.size() / 3;
    for (auto i = isize(0); i < width; ++i)
    {
        auto const odd
            = fma_to_odd(f64(in[i].as_float()), f64(in[width + i].as_float()), f64(in[2 * width + i].as_float()));
        out.push_back(IsHalf ? scalar::of_half(odd) : scalar::of(f32(odd)));
    }
}

/// A single invocation has no neighbours to difference against, so the interpreter's derivative is 0.
void no_derivative(leaves in, result& out)
{
    for (auto i = isize(0); i < in.size(); ++i)
        out.push_back(scalar::of(0.0f));
}

// ---- where a target leaves a value indeterminate, the program has no behaviour (EVAL-87) ----------------------------

cc::string_view pow_undefined(leaves in)
{
    auto const width = in.size() / 2;
    for (auto i = isize(0); i < width; ++i)
    {
        auto const x = in[i].as_float();
        if (x < 0.0f || (x == 0.0f && in[width + i].as_float() <= 0.0f))
            return "pow of a negative base, or of zero to a power that is not positive";
    }
    return {};
}
cc::string_view inverse_trig_undefined(leaves in)
{
    for (auto const& x : in)
        if (x.as_float() < -1.0f || x.as_float() > 1.0f)
            return "asin or acos of a value outside -1 to 1";
    return {};
}
/// HLSL's lowering gives pi / 2 there and SPIR-V's leaves it undefined, so no value is one every target has.
cc::string_view atan2_undefined(leaves in)
{
    auto const width = in.size() / 2;
    for (auto i = isize(0); i < width; ++i)
        if (in[i].as_float() == 0.0f && in[width + i].as_float() == 0.0f)
            return "atan2 of y and x both zero";
    return {};
}
cc::string_view smoothstep_undefined(leaves in)
{
    auto const width = in.size() / 3;
    for (auto i = isize(0); i < width; ++i)
        if (!(in[i].as_float() < in[width + i].as_float()))
            return "smoothstep whose low edge is not below its high one";
    return {};
}


// ---- geometry ---------------------------------------------------------------------------------------------------

void cross(leaves in, result& out)
{
    auto const a = [&](int i) { return f64(in[i].as_float()); };
    auto const b = [&](int i) { return f64(in[3 + i].as_float()); };
    out.push_back(scalar::of(f32(a(1) * b(2) - a(2) * b(1))));
    out.push_back(scalar::of(f32(a(2) * b(0) - a(0) * b(2))));
    out.push_back(scalar::of(f32(a(0) * b(1) - a(1) * b(0))));
}
f64 dot_leaves(leaves a, leaves b)
{
    auto sum = 0.0;
    for (auto i = isize(0); i < a.size(); ++i)
        sum += f64(a[i].as_float()) * f64(b[i].as_float());
    return sum;
}
void distance(leaves in, result& out)
{
    auto const width = in.size() / 2;
    auto sum = 0.0;
    for (auto i = isize(0); i < width; ++i)
    {
        auto const d = f64(in[i].as_float()) - f64(in[width + i].as_float());
        sum += d * d;
    }
    out.push_back(scalar::of(f32(soft_sqrt(sum))));
}
/// `v - 2 dot(n, v) n`.
void reflect(leaves in, result& out)
{
    auto const v = in.subspan({.offset = 0, .size = 3});
    auto const n = in.subspan({.offset = 3, .size = 3});
    auto const k = 2.0 * dot_leaves(n, v);
    for (auto i = 0; i < 3; ++i)
        out.push_back(scalar::of(f32(f64(v[i].as_float()) - k * f64(n[i].as_float()))));
}
/// WGSL's and HLSL's formula: zero where the ray is reflected entirely.
void refract(leaves in, result& out)
{
    auto const v = in.subspan({.offset = 0, .size = 3});
    auto const n = in.subspan({.offset = 3, .size = 3});
    auto const eta = f64(in[6].as_float());
    auto const d = dot_leaves(n, v);
    auto const k = 1.0 - eta * eta * (1.0 - d * d);
    for (auto i = 0; i < 3; ++i)
        out.push_back(scalar::of(
            k < 0.0 ? 0.0f : f32(eta * f64(v[i].as_float()) - (eta * d + soft_sqrt(k)) * f64(n[i].as_float()))));
}

// ---- integer bits -------------------------------------------------------------------------------------------------

void count_bits(leaves in, result& out)
{
    for (auto const& x : in)
        out.push_back({.kind = x.kind, .bits = u32(cc::popcount(x.bits))});
}
/// The highest bit that differs from the sign of an int, or the highest set bit of a uint; all ones where there is none.
void first_bit_high(leaves in, result& out)
{
    for (auto const& x : in)
    {
        auto const v = x.kind == value_kind::scalar_int && x.as_int() < 0 ? ~x.bits : x.bits;
        out.push_back({.kind = x.kind, .bits = v == 0 ? ~0u : u32(31 - cc::count_leading_zeroes(v))});
    }
}
void first_bit_low(leaves in, result& out)
{
    for (auto const& x : in)
        out.push_back({.kind = x.kind, .bits = x.bits == 0 ? ~0u : u32(cc::count_trailing_zeroes(x.bits))});
}
void reverse_bits(leaves in, result& out)
{
    for (auto const& x : in)
    {
        auto r = 0u;
        for (auto i = 0; i < 32; ++i)
            r |= ((x.bits >> i) & 1u) << (31 - i);
        out.push_back({.kind = x.kind, .bits = r});
    }
}

// ---- packing ------------------------------------------------------------------------------------------------------

/// EVAL-88's byte of `scaled`, `floor(scaled + 0.5)` with the sum rounded to a float, as a target's unfused add rounds it,
/// which takes a tie up rather than to even.
/// A NaN has no byte any target agrees on, and is 0 here, which keeps it out of a C++ conversion that has none.
u32 byte_of(f32 scaled)
{
    if (!(scaled == scaled))
        return 0;
    return u32(i32(soft_floor(f64(scaled + 0.5f)))) & 0xffu;
}
/// Each lane clamped to `low` to 1 and scaled by `scale`, the product rounded to a float as a target's unfused multiply
/// rounds it, then made a byte.
u32 packed_bytes(leaves in, f32 low, f32 scale)
{
    auto packed = 0u;
    for (auto i = 0; i < 4; ++i)
    {
        auto const v = in[i].as_float();
        auto const unit = v < low ? low : v > 1.0f ? 1.0f : v;
        packed |= byte_of(unit * scale) << (8 * i);
    }
    return packed;
}
void pack_unorm4x8(leaves in, result& out)
{
    out.push_back(scalar::of_uint(packed_bytes(in, 0.0f, 255.0f)));
}
void unpack_unorm4x8(leaves in, result& out)
{
    for (auto i = 0; i < 4; ++i)
        out.push_back(scalar::of(f32((in[0].bits >> (8 * i)) & 0xffu) / 255.0f));
}
void pack_snorm4x8(leaves in, result& out)
{
    out.push_back(scalar::of_uint(packed_bytes(in, -1.0f, 127.0f)));
}
void unpack_snorm4x8(leaves in, result& out)
{
    for (auto i = 0; i < 4; ++i)
    {
        auto const b = f32(i32(in[0].bits << (24 - 8 * i)) >> 24) / 127.0f;
        out.push_back(scalar::of(b < -1.0f ? -1.0f : b));
    }
}
void pack_half2x16(leaves in, result& out)
{
    out.push_back(scalar::of_uint(half_bits_of(in[0].as_float()) | (half_bits_of(in[1].as_float()) << 16)));
}
void unpack_half2x16(leaves in, result& out)
{
    out.push_back(scalar::of(float_of_half_bits(in[0].bits & 0xffffu)));
    out.push_back(scalar::of(float_of_half_bits(in[0].bits >> 16)));
}

void reinterpret(leaves in, result& out, value_kind kind)
{
    for (auto const& x : in)
        out.push_back({.kind = kind, .bits = x.bits});
}
void reinterpret_as_uint(leaves in, result& out)
{
    reinterpret(in, out, value_kind::scalar_uint);
}
void reinterpret_as_int(leaves in, result& out)
{
    reinterpret(in, out, value_kind::scalar_int);
}
void reinterpret_as_float(leaves in, result& out)
{
    reinterpret(in, out, value_kind::scalar_float);
}
/// CHK-417: a half's 16 bits, as the low bits of a uint whose high bits are zero.
void reinterpret_half_as_uint(leaves in, result& out)
{
    out.push_back(scalar::of_uint(half_bits_of(in[0].as_float())));
}
/// CHK-417: the half the low 16 bits of a uint are; the high bits are ignored.
void reinterpret_uint_as_half(leaves in, result& out)
{
    out.push_back(scalar::of_half(f64(float_of_half_bits(in[0].bits & 0xffffu))));
}

// ---- how targets write what they spell differently ------------------------------------------------------------

cc::string type_name(cc::string_view stem, int width)
{
    return width == 1 ? cc::string(stem) : cc::format("{}{}", stem, width);
}

/// HLSL's `sign` of a float is an int, so it converts back to the type `data` names.
written write_sign(call_context const& c)
{
    if (c.target == language::hlsl)
        return {.text
                = cc::format("{}(sign({}))", c.builtins.at(builtin_type_id(i32(c.data))).hlsl, c.arguments[0].text)};
    return {.text = cc::format("sign({})", c.arguments[0].text)};
}

/// Whether each component of a float is a NaN (`IsNan`) or an infinity, read from its IEEE bits: past the sign, an
/// all-ones exponent with a nonzero mantissa is a NaN, and with a zero one an infinity.
template <bool IsNan>
void non_finite_each(leaves in, result& out)
{
    for (auto const& x : in)
    {
        auto const magnitude = x.bits & 0x7fffffffu;
        out.push_back(scalar::of(IsNan ? magnitude > 0x7f800000u : magnitude == 0x7f800000u));
    }
}

/// A test of the float's bits on every target, since none may be handed the value: Vulkan may assume no NaN or infinity
/// arises unless a module declares otherwise, which DXC's SPIR-V does not; WGSL may assume it outright; and Metal
/// compiles fast-math by default.
/// A half is tested as the float it widens to, which keeps a NaN and an infinity exactly, since WGSL bitcasts no lone
/// f16.
template <bool IsNan, int Width, bool IsHalf>
written write_non_finite(call_context const& c)
{
    auto const& argument = c.arguments[0].text;
    auto const floats = c.target == language::wgsl ? (Width == 1 ? cc::string("f32") : cc::format("vec{}<f32>", Width))
                                                   : type_name("float", Width);
    auto const x = IsHalf ? cc::format("{}({})", floats, argument) : cc::string(argument);
    auto const op = IsNan ? ">" : "==";
    switch (c.target)
    {
    case language::hlsl:
        // The masks stay scalars, which HLSL broadcasts against a vector: its vector constructors take one value per
        // element, so DXC refuses `uint3(0x7fffffffu)` where WGSL and MSL splat it.
        return {.text = cc::format("((asuint({0}) & 0x7fffffffu) {1} 0x7f800000u)", x, op)};
    case language::wgsl:
    {
        auto const uints = Width == 1 ? cc::string("u32") : cc::format("vec{}<u32>", Width);
        return {.text = cc::format("((bitcast<{0}>({1}) & {0}(0x7fffffffu)) {2} {0}(0x7f800000u))", uints, x, op)};
    }
    case language::msl:
    {
        auto const uints = type_name("uint", Width);
        return {.text = cc::format("((as_type<{0}>({1}) & {0}(0x7fffffffu)) {2} {0}(0x7f800000u))", uints, x, op)};
    }
    }
    return {};
}

/// HLSL's bit functions give a uint, and `reversebits` takes one, so an int converts at the call.
template <int Width, bool IsSigned>
written write_bit_function(call_context const& c, cc::string_view hlsl, cc::string_view wgsl, cc::string_view msl)
{
    auto const& x = c.arguments[0].text;
    switch (c.target)
    {
    case language::hlsl:
        if (!IsSigned)
            return {.text = cc::format("{}({})", hlsl, x)};
        if (hlsl == "reversebits")
            return {.text = cc::format("{}(reversebits({}({})))", type_name("int", Width), type_name("uint", Width), x)};
        return {.text = cc::format("{}({}({}))", type_name("int", Width), hlsl, x)};
    case language::wgsl:
        return {.text = cc::format("{}({})", wgsl, x)};
    case language::msl:
        return {.text = cc::format("{}({})", msl, x)};
    }
    return {};
}
template <int Width, bool IsSigned>
written write_count_bits(call_context const& c)
{
    return write_bit_function<Width, IsSigned>(c, "countbits", "countOneBits", "popcount");
}
template <int Width, bool IsSigned>
written write_first_bit_high(call_context const& c)
{
    return write_bit_function<Width, IsSigned>(c, "firstbithigh", "firstLeadingBit", "sgl_first_bit_high");
}
template <int Width, bool IsSigned>
written write_first_bit_low(call_context const& c)
{
    return write_bit_function<Width, IsSigned>(c, "firstbitlow", "firstTrailingBit", "sgl_first_bit_low");
}
template <int Width, bool IsSigned>
written write_reverse_bits(call_context const& c)
{
    return write_bit_function<Width, IsSigned>(c, "reversebits", "reverseBits", "reverse_bits");
}

/// MSL has `clz` and `ctz`, which count from the other end and give 32 for zero, so the first bit is a helper.
cc::string first_bit_high_helper(helper_context const& c)
{
    if (c.target != language::msl)
        return {};
    auto const& t = c.argument_types[0];
    return cc::format("{0} sgl_first_bit_high({0} x)\n"
                      "{{\n"
                      "    {0} v = select(x, ~x, x < {0}(0));\n"
                      "    return select({0}(31) - {0}(clz(v)), {0}(-1), v == {0}(0));\n"
                      "}}\n",
                      t);
}
cc::string first_bit_low_helper(helper_context const& c)
{
    if (c.target != language::msl)
        return {};
    return cc::format("{0} sgl_first_bit_low({0} x)\n"
                      "{{\n"
                      "    return select({0}(ctz(x)), {0}(-1), x == {0}(0));\n"
                      "}}\n",
                      c.argument_types[0]);
}

/// WGSL and MSL name the type a reinterpretation gives, which HLSL's `asuint` does not.
template <char Kind, int Width>
written write_reinterpret(call_context const& c)
{
    auto const& x = c.arguments[0].text;
    auto const wgsl_scalar = Kind == 'f' ? "f32" : Kind == 'u' ? "u32" : "i32";
    auto const stem = Kind == 'f' ? "float" : Kind == 'u' ? "uint" : "int";
    switch (c.target)
    {
    case language::hlsl:
        return {.text = cc::format("as{}({})", stem, x)};
    case language::wgsl:
        return {.text = Width == 1 ? cc::format("bitcast<{}>({})", wgsl_scalar, x)
                                   : cc::format("bitcast<vec{}{}>({})", Width, Kind, x)};
    case language::msl:
        return {.text = cc::format("as_type<{}>({})", type_name(stem, Width), x)};
    }
    return {};
}

/// CHK-417: the bits travel in a uint everywhere, since WGSL has no 16-bit integer (EMIT-109); WGSL reaches them as
/// half of a 32-bit `vec2<f16>`, whose first component is its low bits.
written write_half_as_uint(call_context const& c)
{
    auto const& x = c.arguments[0].text;
    switch (c.target)
    {
    case language::hlsl:
        return {.text = cc::format("uint(asuint16({}))", x)};
    case language::wgsl:
        return {.text = cc::format("bitcast<u32>(vec2<f16>({}, 0.0h))", x)};
    case language::msl:
        return {.text = cc::format("uint(as_type<ushort>({}))", x)};
    }
    return {};
}
written write_uint_as_half(call_context const& c)
{
    auto const& x = c.arguments[0].text;
    switch (c.target)
    {
    case language::hlsl:
        return {.text = cc::format("asfloat16(uint16_t({} & 0xffffu))", x)};
    case language::wgsl:
        return {.text = cc::format("bitcast<vec2<f16>>({}).x", x)};
    case language::msl:
        return {.text = cc::format("as_type<half>(ushort({}))", x)};
    }
    return {};
}

/// HLSL has no packing of four bytes before shader model 6.6's integer forms, so the text declares one per function.
cc::string hlsl_packing_helper(helper_context const& c, cc::string_view text)
{
    return c.target == language::hlsl ? cc::string(text) : cc::string();
}
cc::string pack_unorm_helper(helper_context const& c)
{
    return hlsl_packing_helper(c, "uint sgl_pack_unorm4x8(float4 v)\n"
                                  "{\n"
                                  "    uint4 b = uint4(floor(saturate(v) * 255.0 + 0.5));\n"
                                  "    return b.x | (b.y << 8) | (b.z << 16) | (b.w << 24);\n"
                                  "}\n");
}
cc::string unpack_unorm_helper(helper_context const& c)
{
    return hlsl_packing_helper(c, "float4 sgl_unpack_unorm4x8(uint u)\n"
                                  "{\n"
                                  "    return float4(u & 0xff, (u >> 8) & 0xff, (u >> 16) & 0xff, u >> 24) / 255.0;\n"
                                  "}\n");
}
cc::string pack_snorm_helper(helper_context const& c)
{
    return hlsl_packing_helper(c, "uint sgl_pack_snorm4x8(float4 v)\n"
                                  "{\n"
                                  "    uint4 b = uint4(int4(floor(clamp(v, -1.0, 1.0) * 127.0 + 0.5))) & 0xff;\n"
                                  "    return b.x | (b.y << 8) | (b.z << 16) | (b.w << 24);\n"
                                  "}\n");
}
cc::string unpack_snorm_helper(helper_context const& c)
{
    return hlsl_packing_helper(c, "float4 sgl_unpack_snorm4x8(uint u)\n"
                                  "{\n"
                                  "    int4 b = int4(uint4(u << 24, u << 16, u << 8, u)) >> 24;\n"
                                  "    return max(float4(b) / 127.0, -1.0);\n"
                                  "}\n");
}
cc::string pack_half_helper(helper_context const& c)
{
    return hlsl_packing_helper(c, "uint sgl_pack_half2x16(float2 v)\n"
                                  "{\n"
                                  "    return f32tof16(v.x) | (f32tof16(v.y) << 16);\n"
                                  "}\n");
}
cc::string unpack_half_helper(helper_context const& c)
{
    return hlsl_packing_helper(c, "float2 sgl_unpack_half2x16(uint u)\n"
                                  "{\n"
                                  "    return float2(f16tof32(u), f16tof32(u >> 16));\n"
                                  "}\n");
}
written write_pack_half(call_context const& c)
{
    auto const& x = c.arguments[0].text;
    switch (c.target)
    {
    case language::hlsl:
        return {.text = cc::format("sgl_pack_half2x16({})", x)};
    case language::wgsl:
        return {.text = cc::format("pack2x16float({})", x)};
    case language::msl:
        return {.text = cc::format("as_type<uint>(half2({}))", x)};
    }
    return {};
}
written write_unpack_half(call_context const& c)
{
    auto const& x = c.arguments[0].text;
    switch (c.target)
    {
    case language::hlsl:
        return {.text = cc::format("sgl_unpack_half2x16({})", x)};
    case language::wgsl:
        return {.text = cc::format("unpack2x16float({})", x)};
    case language::msl:
        return {.text = cc::format("float2(as_type<half2>({}))", x)};
    }
    return {};
}

/// The derivatives, each its target's own spelling but on metal, whose `dfdx` and `dfdy` are coarse or fine as Apple's backend picks.
/// MSL builds them from the quad's lanes instead: lane bit 0 is the column and bit 1 the row, every lane active, helpers too.
/// A fine one finds its lane as the count of lanes before it, which needs all four active, as any derivative does.
enum class derivative
{
    coarse_x,
    coarse_y,
    fine_x,
    fine_y,
    coarse_width,
};

template <derivative D>
written write_derivative(call_context const& c)
{
    auto const& x = c.arguments[0].text;
    struct names
    {
        cc::string_view hlsl, wgsl, msl;
    };
    constexpr auto n = D == derivative::coarse_x ? names{"ddx_coarse", "dpdxCoarse", "sgl_ddx_coarse"}
                     : D == derivative::coarse_y ? names{"ddy_coarse", "dpdyCoarse", "sgl_ddy_coarse"}
                     : D == derivative::fine_x   ? names{"ddx_fine", "dpdxFine", "sgl_ddx_fine"}
                     : D == derivative::fine_y   ? names{"ddy_fine", "dpdyFine", "sgl_ddy_fine"}
                                                 : names{"sgl_fwidth_coarse", "fwidthCoarse", "sgl_fwidth_coarse"};
    switch (c.target)
    {
    case language::hlsl:
        return {.text = cc::format("{}({})", n.hlsl, x)};
    case language::wgsl:
        return {.text = cc::format("{}({})", n.wgsl, x)};
    case language::msl:
        return {.text = cc::format("{}({})", n.msl, x)};
    }
    return {};
}

/// HLSL's own `fwidth` leaves coarse or fine to the implementation, and MSL has no derivative of a chosen kind at all.
template <derivative D>
cc::string derivative_helper(helper_context const& c)
{
    if (c.target == language::hlsl && D == derivative::coarse_width)
        return "template <typename T>\n"
               "T sgl_fwidth_coarse(T x)\n"
               "{\n"
               "    return abs(ddx_coarse(x)) + abs(ddy_coarse(x));\n"
               "}\n";
    if (c.target != language::msl)
        return {};
    // one text for every derivative, so the writer keeps it once
    return "template <typename T>\n"
           "T sgl_ddx_coarse(T x)\n"
           "{\n"
           "    return quad_shuffle(x, 1) - quad_shuffle(x, 0);\n"
           "}\n"
           "template <typename T>\n"
           "T sgl_ddy_coarse(T x)\n"
           "{\n"
           "    return quad_shuffle(x, 2) - quad_shuffle(x, 0);\n"
           "}\n"
           "template <typename T>\n"
           "T sgl_ddx_fine(T x)\n"
           "{\n"
           "    ushort row = ushort(quad_prefix_exclusive_sum(1u)) & 2;\n"
           "    return quad_shuffle(x, row | 1) - quad_shuffle(x, row);\n"
           "}\n"
           "template <typename T>\n"
           "T sgl_ddy_fine(T x)\n"
           "{\n"
           "    ushort column = ushort(quad_prefix_exclusive_sum(1u)) & 1;\n"
           "    return quad_shuffle(x, column | 2) - quad_shuffle(x, column);\n"
           "}\n"
           "template <typename T>\n"
           "T sgl_fwidth_coarse(T x)\n"
           "{\n"
           "    return abs(sgl_ddx_coarse(x)) + abs(sgl_ddy_coarse(x));\n"
           "}\n";
}

// ---- the names each custom spelling writes, which no name of the program may take in that target ---------------

constexpr cc::string_view k_sign[] = {"sign"};
constexpr cc::string_view k_derivative_hlsl[]
    = {"sgl_fwidth_coarse", "ddx_coarse", "ddy_coarse", "ddx_fine", "ddy_fine", "abs"};
constexpr cc::string_view k_derivative_wgsl[] = {"fwidthCoarse", "dpdxCoarse", "dpdyCoarse", "dpdxFine", "dpdyFine"};
constexpr cc::string_view k_derivative_msl[] = {"sgl_ddx_coarse",
                                                "sgl_ddy_coarse",
                                                "sgl_ddx_fine",
                                                "sgl_ddy_fine",
                                                "sgl_fwidth_coarse",
                                                "quad_shuffle",
                                                "quad_prefix_exclusive_sum",
                                                "abs"};
constexpr cc::string_view k_non_finite_hlsl[] = {"asuint"};
constexpr cc::string_view k_non_finite_wgsl[] = {"bitcast"};
constexpr cc::string_view k_non_finite_msl[] = {"as_type"};
constexpr cc::string_view k_count_bits_hlsl[] = {"countbits"};
constexpr cc::string_view k_count_bits_wgsl[] = {"countOneBits"};
constexpr cc::string_view k_count_bits_msl[] = {"popcount"};
constexpr cc::string_view k_first_bit_high_hlsl[] = {"firstbithigh"};
constexpr cc::string_view k_first_bit_high_wgsl[] = {"firstLeadingBit"};
constexpr cc::string_view k_first_bit_high_msl[] = {"sgl_first_bit_high", "clz", "select"};
constexpr cc::string_view k_first_bit_low_hlsl[] = {"firstbitlow"};
constexpr cc::string_view k_first_bit_low_wgsl[] = {"firstTrailingBit"};
constexpr cc::string_view k_first_bit_low_msl[] = {"sgl_first_bit_low", "ctz", "select"};
constexpr cc::string_view k_reverse_bits_hlsl[] = {"reversebits"};
constexpr cc::string_view k_reverse_bits_wgsl[] = {"reverseBits"};
constexpr cc::string_view k_reverse_bits_msl[] = {"reverse_bits"};
constexpr cc::string_view k_reinterpret_hlsl[] = {"asfloat", "asint", "asuint"};
constexpr cc::string_view k_reinterpret_wgsl[] = {"bitcast"};
constexpr cc::string_view k_half_bits_hlsl[] = {"asuint16", "asfloat16"};
constexpr cc::string_view k_as_type[] = {"as_type"};
constexpr cc::string_view k_pack_unorm_hlsl[] = {"floor", "saturate"};
constexpr cc::string_view k_pack_snorm_hlsl[] = {"floor", "clamp"};
constexpr cc::string_view k_unpack_snorm_hlsl[] = {"max"};
constexpr cc::string_view k_pack_half_hlsl[] = {"sgl_pack_half2x16", "f32tof16"};
constexpr cc::string_view k_pack_half_wgsl[] = {"pack2x16float"};
constexpr cc::string_view k_unpack_half_hlsl[] = {"sgl_unpack_half2x16", "f16tof32"};
constexpr cc::string_view k_unpack_half_wgsl[] = {"unpack2x16float"};


struct integer_type
{
    cc::string_view name;
    custom_writer count_bits;
    custom_writer first_bit_high;
    custom_writer first_bit_low;
    custom_writer reverse_bits;
};

template <int Width, bool IsSigned>
constexpr integer_type integer_of(cc::string_view name)
{
    return {.name = name,
            .count_bits = write_count_bits<Width, IsSigned>,
            .first_bit_high = write_first_bit_high<Width, IsSigned>,
            .first_bit_low = write_first_bit_low<Width, IsSigned>,
            .reverse_bits = write_reverse_bits<Width, IsSigned>};
}

struct reinterpreted
{
    cc::string_view from;
    cc::string_view to;
    evaluator evaluate;
    custom_writer write;
};

void add(registry& r,
         cc::string_view signature,
         evaluator evaluate,
         spelling write,
         undefined_check undefined_when = nullptr,
         bool uses_derivatives = false,
         cc::string_view doc = {})
{
    r.add(function_record{
        .signature = cc::string(signature),
        .doc = doc,
        .evaluate = evaluate,
        .undefined_when = undefined_when,
        .write = cc::move(write),
        .uses_derivatives = uses_derivatives,
    });
}
} // namespace

void sgl::builtins::register_math(registry& r)
{
    cc::string_view const floats[] = {"float", "float2", "float3", "float4", "half", "half2", "half3", "half4"};

    struct unary_function
    {
        cc::string_view name;
        per_width evaluate;
        spelling write = {};
        undefined_check undefined_when = nullptr;
    };
    unary_function const unaries[] = {
        {.name = "sin", .evaluate = unary_per_width<soft_sin>},
        {.name = "cos", .evaluate = unary_per_width<soft_cos>},
        {.name = "tan", .evaluate = unary_per_width<tan_of>},
        {.name = "asin", .evaluate = unary_per_width<asin_of>, .undefined_when = inverse_trig_undefined},
        {.name = "acos", .evaluate = unary_per_width<acos_of>, .undefined_when = inverse_trig_undefined},
        {.name = "atan", .evaluate = unary_per_width<soft_atan>},
        {.name = "sinh", .evaluate = unary_per_width<sinh_of>},
        {.name = "cosh", .evaluate = unary_per_width<cosh_of>},
        {.name = "tanh", .evaluate = unary_per_width<tanh_of>},
        {.name = "exp", .evaluate = unary_per_width<soft_exp>},
        {.name = "exp2", .evaluate = unary_per_width<exp2_of>},
        {.name = "log", .evaluate = unary_per_width<soft_log>},
        {.name = "log2", .evaluate = unary_per_width<log2_of>},
        // correctly rounded to a double, from which a float's and a half's root rounds correctly once more
        {.name = "sqrt", .evaluate = unary_per_width<correctly_rounded_sqrt>},
        {.name = "inverse_sqrt",
         .evaluate = unary_per_width<inverse_sqrt_of>,
         .write = {.hlsl = "rsqrt", .wgsl = "inverseSqrt", .msl = "rsqrt"}},
        {.name = "floor", .evaluate = unary_per_width<soft_floor>},
        {.name = "ceil", .evaluate = unary_per_width<ceil_of>},
        {.name = "trunc", .evaluate = unary_per_width<soft_trunc>},
        {.name = "round", .evaluate = unary_per_width<soft_round>, .write = {.msl = "rint"}},
        {.name = "fract", .evaluate = unary_per_width<fract_of>, .write = {.hlsl = "frac"}},
    };

    r.add_comment("// the maths of float, half and their plain vectors, componentwise; `round` is ties to even\n"
                  "// everywhere, and a value a target leaves indeterminate - pow of a negative base, asin of 2 - has "
                  "no behaviour");
    for (auto const t : floats)
    {
        auto const is_half = t.starts_with("half");
        for (auto const& f : unaries)
            add(r, cc::format("@pure fun {}(x: {}) -> {}", f.name, t, t),
                is_half ? f.evaluate.of_half : f.evaluate.of_float, f.write, f.undefined_when);
        add(r, cc::format("@pure fun sign(x: {}) -> {}", t, t), is_half ? unary<sign_of, true> : unary<sign_of>,
            {.kind = spelling_kind::custom,
             .custom = write_sign,
             .data = u32(index_of(impl::registered_type(r, t))),
             .hlsl_names = k_sign,
             .wgsl_names = k_sign,
             .msl_names = k_sign},
            nullptr, false, "/// -1, 0 or 1, by the sign of each component.");
        add(r, cc::format("@pure fun atan2(y: {0}, x: {0}) -> {0}", t),
            is_half ? binary<soft_atan2, true> : binary<soft_atan2>, {}, atan2_undefined, false,
            "/// The angle of (x, y), in -pi to pi; `y` comes first, as in every target.");
        add(r, cc::format("@pure fun pow(x: {0}, y: {0}) -> {0}", t),
            is_half ? binary<pow_of<true>, true> : binary<pow_of<false>>, {}, pow_undefined);
        add(r, cc::format("@pure fun step(edge: {0}, x: {0}) -> {0}", t),
            is_half ? binary<step_of, true> : binary<step_of>, {}, nullptr, false,
            "/// 0 where `x` is below `edge`, and 1 from it on.");
        add(r, cc::format("@pure fun smoothstep(low: {0}, high: {0}, x: {0}) -> {0}", t), smoothstep,
            {.kind = spelling_kind::custom,
             .custom = impl::write_ordered_smoothstep,
             .helper = impl::ordered_smoothstep_helper,
             .hlsl_names = impl::ordered_smoothstep_names(language::hlsl),
             .wgsl_names = impl::ordered_smoothstep_names(language::wgsl),
             .msl_names = impl::ordered_smoothstep_names(language::msl)},
            smoothstep_undefined, false, "/// 0 up to `low`, 1 from `high` on, and a smooth Hermite curve between.");
        // EMIT-254: HLSL's `fma` takes a double alone, and `mad` is its float's, which DXIL leaves free to fuse
        add(r, cc::format("@pure fun fma(a: {0}, b: {0}, c: {0}) -> {0}", t),
            t.starts_with("half") ? evaluator(fma<true>) : evaluator(fma<false>), {.hlsl = "mad"}, nullptr, false,
            "/// `a * b + c`, rounded once on the interpreter; a GPU may round the product first (EVAL-146).");
    }

    r.add_comment("// whether a float or a half is a NaN or an infinity, per component; read from its bits on every\n"
                  "// target, a half's as the float it widens to, so no target's assumption that neither arises can\n"
                  "// fold the test away");
    struct non_finite_writers
    {
        cc::string_view type;
        cc::string_view bools;
        custom_writer nan;
        custom_writer inf;
    };
    non_finite_writers const non_finite[] = {
        {"float", "bool", write_non_finite<true, 1, false>, write_non_finite<false, 1, false>},
        {"float2", "bool2", write_non_finite<true, 2, false>, write_non_finite<false, 2, false>},
        {"float3", "bool3", write_non_finite<true, 3, false>, write_non_finite<false, 3, false>},
        {"float4", "bool4", write_non_finite<true, 4, false>, write_non_finite<false, 4, false>},
        {"half", "bool", write_non_finite<true, 1, true>, write_non_finite<false, 1, true>},
        {"half2", "bool2", write_non_finite<true, 2, true>, write_non_finite<false, 2, true>},
        {"half3", "bool3", write_non_finite<true, 3, true>, write_non_finite<false, 3, true>},
        {"half4", "bool4", write_non_finite<true, 4, true>, write_non_finite<false, 4, true>},
    };
    for (auto const& f : non_finite)
    {
        add(r, cc::format("@pure fun is_nan(x: {}) -> {}", f.type, f.bools), non_finite_each<true>,
            {.kind = spelling_kind::custom,
             .custom = f.nan,
             .hlsl_names = k_non_finite_hlsl,
             .wgsl_names = k_non_finite_wgsl,
             .msl_names = k_non_finite_msl},
            nullptr, false, "/// Whether each component is a NaN.");
        add(r, cc::format("@pure fun is_inf(x: {}) -> {}", f.type, f.bools), non_finite_each<false>,
            {.kind = spelling_kind::custom,
             .custom = f.inf,
             .hlsl_names = k_non_finite_hlsl,
             .wgsl_names = k_non_finite_wgsl,
             .msl_names = k_non_finite_msl},
            nullptr, false, "/// Whether each component is an infinity, of either sign.");
    }

    r.add_comment("// derivatives across the 2x2 quad of pixels, which only a pixel stage has;\n"
                  "// `ddx`, `ddy` and `fwidth` are coarse, one value for the whole quad, on every target (EVAL-144);\n"
                  "// a run of one invocation has no neighbours, and reads 0; WGSL takes the derivative of no half");
    for (auto const t : floats)
    {
        if (t.starts_with("half"))
            continue;
        auto const spelled = [](auto write, auto helper)
        {
            return spelling{.kind = spelling_kind::custom,
                            .custom = write,
                            .helper = helper,
                            .hlsl_names = k_derivative_hlsl,
                            .wgsl_names = k_derivative_wgsl,
                            .msl_names = k_derivative_msl};
        };
        auto const coarse_x = spelled(write_derivative<derivative::coarse_x>, derivative_helper<derivative::coarse_x>);
        auto const coarse_y = spelled(write_derivative<derivative::coarse_y>, derivative_helper<derivative::coarse_y>);
        add(r, cc::format("@pure @stages(.pixel) fun ddx(x: {0}) -> {0}", t), no_derivative, coarse_x, nullptr, true,
            "/// How much `x` changes from the quad's left column to its right, the same in all four pixels.");
        add(r, cc::format("@pure @stages(.pixel) fun ddy(x: {0}) -> {0}", t), no_derivative, coarse_y, nullptr, true,
            "/// How much `x` changes from the quad's top row to its bottom, the same in all four pixels.");
        add(r, cc::format("@pure @stages(.pixel) fun ddx_coarse(x: {0}) -> {0}", t), no_derivative, coarse_x, nullptr,
            true, "/// `ddx(x)`, spelled out.");
        add(r, cc::format("@pure @stages(.pixel) fun ddy_coarse(x: {0}) -> {0}", t), no_derivative, coarse_y, nullptr,
            true, "/// `ddy(x)`, spelled out.");
        add(r, cc::format("@pure @stages(.pixel) fun ddx_fine(x: {0}) -> {0}", t), no_derivative,
            spelled(write_derivative<derivative::fine_x>, derivative_helper<derivative::fine_x>), nullptr, true,
            "/// How much `x` changes along this pixel's own row of the quad.");
        add(r, cc::format("@pure @stages(.pixel) fun ddy_fine(x: {0}) -> {0}", t), no_derivative,
            spelled(write_derivative<derivative::fine_y>, derivative_helper<derivative::fine_y>), nullptr, true,
            "/// How much `x` changes down this pixel's own column of the quad.");
        add(r, cc::format("@pure @stages(.pixel) fun fwidth(x: {0}) -> {0}", t), no_derivative,
            spelled(write_derivative<derivative::coarse_width>, derivative_helper<derivative::coarse_width>), nullptr,
            true, "/// `abs(ddx(x)) + abs(ddy(x))`: how much `x` changes from one pixel to the next.");
    }

    r.add_comment("// geometry");
    auto const cross_spelling = impl::ordered_spelling(impl::ordered_call::cross);
    add(r, "@pure fun cross(a: vec3, b: vec3) -> vec3", cross, cross_spelling);
    add(r, "@pure fun cross(a: float3, b: float3) -> float3", cross, cross_spelling);
    add(r, "@pure fun cross(a: half3, b: half3) -> half3", cross, cross_spelling);
    auto const distance_spelling = impl::ordered_spelling(impl::ordered_call::distance);
    add(r, "@pure fun distance(a: pos3, b: pos3) -> float", distance, distance_spelling);
    for (auto const t : {cc::string_view("float2"), cc::string_view("float3"), cc::string_view("float4")})
        add(r, cc::format("@pure fun distance(a: {0}, b: {0}) -> float", t), distance, distance_spelling);
    for (auto const t : {cc::string_view("half2"), cc::string_view("half3"), cc::string_view("half4")})
        add(r, cc::format("@pure fun distance(a: {0}, b: {0}) -> half", t), distance, distance_spelling);
    add(r, "@pure fun reflect(v: vec3, n: vec3) -> vec3", reflect, impl::ordered_spelling(impl::ordered_call::reflect),
        nullptr, false, "/// `v` mirrored at the plane whose unit normal is `n`.");
    add(r, "@pure fun refract(v: vec3, n: vec3, eta: float) -> vec3", refract,
        impl::ordered_spelling(impl::ordered_call::refract), nullptr, false,
        "/// `v` bent through a surface of unit normal `n` by the ratio of indices `eta`; zero where it reflects "
        "entirely.");

    integer_type const integers[] = {
        integer_of<1, true>("int"),    integer_of<2, true>("int2"),   integer_of<3, true>("int3"),
        integer_of<4, true>("int4"),   integer_of<1, false>("uint"),  integer_of<2, false>("uint2"),
        integer_of<3, false>("uint3"), integer_of<4, false>("uint4"),
    };
    r.add_comment("// integer bits, componentwise; `first_bit_*` gives all ones - -1 for an int - where there is no "
                  "bit");
    for (auto const& t : integers)
    {
        add(r, cc::format("@pure fun count_bits(x: {0}) -> {0}", t.name), count_bits,
            {.kind = spelling_kind::custom,
             .custom = t.count_bits,
             .hlsl_names = k_count_bits_hlsl,
             .wgsl_names = k_count_bits_wgsl,
             .msl_names = k_count_bits_msl});
        add(r, cc::format("@pure fun first_bit_high(x: {0}) -> {0}", t.name), first_bit_high,
            {.kind = spelling_kind::custom,
             .custom = t.first_bit_high,
             .helper = first_bit_high_helper,
             .hlsl_names = k_first_bit_high_hlsl,
             .wgsl_names = k_first_bit_high_wgsl,
             .msl_names = k_first_bit_high_msl},
            nullptr, false, "/// The highest set bit of a uint; of an int, the highest bit that differs from its sign.");
        add(r, cc::format("@pure fun first_bit_low(x: {0}) -> {0}", t.name), first_bit_low,
            {.kind = spelling_kind::custom,
             .custom = t.first_bit_low,
             .helper = first_bit_low_helper,
             .hlsl_names = k_first_bit_low_hlsl,
             .wgsl_names = k_first_bit_low_wgsl,
             .msl_names = k_first_bit_low_msl});
        add(r, cc::format("@pure fun reverse_bits(x: {0}) -> {0}", t.name), reverse_bits,
            {.kind = spelling_kind::custom,
             .custom = t.reverse_bits,
             .hlsl_names = k_reverse_bits_hlsl,
             .wgsl_names = k_reverse_bits_wgsl,
             .msl_names = k_reverse_bits_msl});
    }

    r.add_comment("// the bits of a float, read and written; `x.bits` and `float.from_bits(u)` in core.sgl are how a\n"
                  "// program spells them, and `as` stays a numeric conversion");
    reinterpreted const reinterpretations[] = {
        {"float", "uint", reinterpret_as_uint, write_reinterpret<'u', 1>},
        {"float2", "uint2", reinterpret_as_uint, write_reinterpret<'u', 2>},
        {"float3", "uint3", reinterpret_as_uint, write_reinterpret<'u', 3>},
        {"float4", "uint4", reinterpret_as_uint, write_reinterpret<'u', 4>},
        {"uint", "float", reinterpret_as_float, write_reinterpret<'f', 1>},
        {"uint2", "float2", reinterpret_as_float, write_reinterpret<'f', 2>},
        {"uint3", "float3", reinterpret_as_float, write_reinterpret<'f', 3>},
        {"uint4", "float4", reinterpret_as_float, write_reinterpret<'f', 4>},
        {"uint", "int", reinterpret_as_int, write_reinterpret<'i', 1>},
        {"uint2", "int2", reinterpret_as_int, write_reinterpret<'i', 2>},
        {"uint3", "int3", reinterpret_as_int, write_reinterpret<'i', 3>},
        {"uint4", "int4", reinterpret_as_int, write_reinterpret<'i', 4>},
    };
    for (auto const& x : reinterpretations)
        add(r,
            cc::format("@pure fun reinterpret_as_{}(x: {}) -> {}",
                       x.to.starts_with("float")  ? "float"
                       : x.to.starts_with("uint") ? "uint"
                                                  : "int",
                       x.from, x.to),
            x.evaluate,
            {.kind = spelling_kind::custom,
             .custom = x.write,
             .hlsl_names = k_reinterpret_hlsl,
             .wgsl_names = k_reinterpret_wgsl,
             .msl_names = k_as_type});
    r.add_comment("// a half's bits travel as the low 16 bits of a uint, on every target (CHK-417)");
    add(r, "@pure fun reinterpret_as_uint(x: half) -> uint", reinterpret_half_as_uint,
        {.kind = spelling_kind::custom,
         .custom = write_half_as_uint,
         .hlsl_names = k_half_bits_hlsl,
         .wgsl_names = k_reinterpret_wgsl,
         .msl_names = k_as_type});
    add(r, "@pure fun reinterpret_as_half(x: uint) -> half", reinterpret_uint_as_half,
        {.kind = spelling_kind::custom,
         .custom = write_uint_as_half,
         .hlsl_names = k_half_bits_hlsl,
         .wgsl_names = k_reinterpret_wgsl,
         .msl_names = k_as_type});

    r.add_comment("// packing into a uint and back: bytes rounded half up, as floor(x + 0.5), and halves as `x as "
                  "half` "
                  "rounds them (EVAL-96)");
    add(r, "@pure fun pack_unorm4x8(v: float4) -> uint", pack_unorm4x8,
        {.hlsl = "sgl_pack_unorm4x8",
         .wgsl = "pack4x8unorm",
         .msl = "pack_float_to_unorm4x8",
         .helper = pack_unorm_helper,
         .hlsl_names = k_pack_unorm_hlsl});
    add(r, "@pure fun unpack_unorm4x8(u: uint) -> float4", unpack_unorm4x8,
        {.hlsl = "sgl_unpack_unorm4x8",
         .wgsl = "unpack4x8unorm",
         .msl = "unpack_unorm4x8_to_float",
         .helper = unpack_unorm_helper});
    add(r, "@pure fun pack_snorm4x8(v: float4) -> uint", pack_snorm4x8,
        {.hlsl = "sgl_pack_snorm4x8",
         .wgsl = "pack4x8snorm",
         .msl = "pack_float_to_snorm4x8",
         .helper = pack_snorm_helper,
         .hlsl_names = k_pack_snorm_hlsl});
    add(r, "@pure fun unpack_snorm4x8(u: uint) -> float4", unpack_snorm4x8,
        {.hlsl = "sgl_unpack_snorm4x8",
         .wgsl = "unpack4x8snorm",
         .msl = "unpack_snorm4x8_to_float",
         .helper = unpack_snorm_helper,
         .hlsl_names = k_unpack_snorm_hlsl});
    add(r, "@pure fun pack_half2x16(v: float2) -> uint", pack_half2x16,
        {.kind = spelling_kind::custom,
         .custom = write_pack_half,
         .helper = pack_half_helper,
         .hlsl_names = k_pack_half_hlsl,
         .wgsl_names = k_pack_half_wgsl,
         .msl_names = k_as_type});
    add(r, "@pure fun unpack_half2x16(u: uint) -> float2", unpack_half2x16,
        {.kind = spelling_kind::custom,
         .custom = write_unpack_half,
         .helper = unpack_half_helper,
         .hlsl_names = k_unpack_half_hlsl,
         .wgsl_names = k_unpack_half_wgsl,
         .msl_names = k_as_type});
}
