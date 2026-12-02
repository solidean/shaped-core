#include <clean-core/string/format.hh>
#include <shaped-graphics-language/builtins/register.hh>

using namespace sgl;
using namespace sgl::builtins;

namespace
{
using check::scalar;
using check::value_kind;
using check::wide_kind_of;
using leaves = cc::span<scalar const>;
using result = cc::vector<scalar>;

/// One numeric family: its SGL stem, which is MSL's too, and its scalar as HLSL and WGSL spell it.
struct numeric
{
    cc::string_view name;
    cc::string_view hlsl;
    cc::string_view wgsl_scalar;
    cc::string_view wgsl_vector_suffix;
    value_kind kind;
};

// WGSL has no 16-bit integer, so no text holds the spellings of short and ushort there (EMIT-109).
constexpr numeric k_numerics[] = {
    {.name = "float", .hlsl = "float", .wgsl_scalar = "f32", .wgsl_vector_suffix = "f", .kind = value_kind::scalar_float},
    {.name = "int", .hlsl = "int", .wgsl_scalar = "i32", .wgsl_vector_suffix = "i", .kind = value_kind::scalar_int},
    {.name = "uint", .hlsl = "uint", .wgsl_scalar = "u32", .wgsl_vector_suffix = "u", .kind = value_kind::scalar_uint},
    {.name = "half", .hlsl = "float16_t", .wgsl_scalar = "f16", .wgsl_vector_suffix = "h", .kind = value_kind::scalar_half},
    {.name = "short", .hlsl = "int16_t", .wgsl_scalar = "i16", .wgsl_vector_suffix = "", .kind = value_kind::scalar_short},
    {.name = "ushort", .hlsl = "uint16_t", .wgsl_scalar = "u16", .wgsl_vector_suffix = "", .kind = value_kind::scalar_ushort},
    {.name = "long", .hlsl = "int64_t", .wgsl_scalar = "i64", .wgsl_vector_suffix = "", .kind = value_kind::scalar_long},
    {.name = "ulong", .hlsl = "uint64_t", .wgsl_scalar = "u64", .wgsl_vector_suffix = "", .kind = value_kind::scalar_ulong},
    {.name = "double", .hlsl = "double", .wgsl_scalar = "f64", .wgsl_vector_suffix = "", .kind = value_kind::scalar_double},
};

/// The float, int or uint family of `k`, whatever its width.
value_kind family_of(value_kind k)
{
    switch (k)
    {
    case value_kind::scalar_long:
        return value_kind::scalar_int;
    case value_kind::scalar_ulong:
        return value_kind::scalar_uint;
    case value_kind::scalar_double:
        return value_kind::scalar_float;
    default:
        return wide_kind_of(k);
    }
}

/// CHK-197: the families of one width convert among themselves, and each family between its widths.
bool converts(numeric const& from, numeric const& to)
{
    if (from.name == to.name)
        return false;
    return check::scalar_bytes_of(from.kind) == check::scalar_bytes_of(to.kind)
        || family_of(from.kind) == family_of(to.kind);
}

/// A float to an integer truncates toward zero; out of range, and for a NaN, the value is unspecified (CHK-197).
/// This is the interpreter's choice of it: saturation at the integer's bounds, and 0 for a NaN.
/// The 2^31 and 2^32 bounds are exact floats, so a value at or past one saturates rather than overflows.
i32 saturated_int(f32 x)
{
    if (!(x == x))
        return 0;
    if (x >= 2147483648.0f)
        return 2147483647;
    if (x <= -2147483648.0f)
        return i32(0x80000000u);
    return i32(x);
}
u32 saturated_uint(f32 x)
{
    if (!(x > 0.0f))
        return 0;
    if (x >= 4294967296.0f)
        return 0xffffffffu;
    return u32(x);
}
/// The same at 16 bits, whose bounds are exact floats as well.
i32 saturated_short(f32 x)
{
    if (!(x == x))
        return 0;
    return x >= 32767.0f ? 32767 : x <= -32768.0f ? -32768 : i32(x);
}
u32 saturated_ushort(f32 x)
{
    if (!(x > 0.0f))
        return 0;
    return x >= 65535.0f ? 65535u : u32(x);
}

/// The same at 64 bits, whose bounds 2^63 and 2^64 are exact doubles too.
i64 saturated_long(f64 x)
{
    if (!(x == x))
        return 0;
    if (x >= 9223372036854775808.0)
        return i64((u64(1) << 63) - 1);
    if (x <= -9223372036854775808.0)
        return i64(u64(1) << 63);
    return i64(x);
}
u64 saturated_ulong(f64 x)
{
    if (!(x > 0.0))
        return 0;
    if (x >= 18446744073709551616.0)
        return ~u64(0);
    return u64(x);
}

/// A conversion that has a 64-bit side: a float of either width as the double it is exactly, an integer of either
/// width as its value, so the result rounds or wraps once.
scalar converted_wide(scalar from, value_kind to)
{
    auto const is_float = from.kind == value_kind::scalar_float || from.kind == value_kind::scalar_double;
    auto const real = from.kind == value_kind::scalar_double ? from.as_double() : f64(from.as_float());
    // an int sign-extends, and a uint zero-extends, as every target converts
    auto const bits = from.kind == value_kind::scalar_int ? u64(i64(from.as_int())) : from.wide_bits();
    auto const is_signed = from.kind == value_kind::scalar_int || from.kind == value_kind::scalar_long;
    switch (to)
    {
    case value_kind::scalar_double:
        return scalar::of_double(is_float ? real : is_signed ? f64(i64(bits)) : f64(bits));
    case value_kind::scalar_float:
        return scalar::of(is_float ? f32(real) : is_signed ? f32(i64(bits)) : f32(bits));
    case value_kind::scalar_long:
        return scalar::of_long(is_float ? saturated_long(real) : i64(bits));
    case value_kind::scalar_ulong:
        return scalar::of_ulong(is_float ? saturated_ulong(real) : bits);
    // between widths of one integer family the low 32 bits stay, as every target converts
    case value_kind::scalar_int:
        return {.kind = value_kind::scalar_int, .bits = u32(bits)};
    case value_kind::scalar_uint:
        return scalar::of_uint(u32(bits));
    // a double to a half rounds once, from the double, and a long or a ulong keeps its low 16 bits (CHK-197)
    case value_kind::scalar_half:
        return is_float ? scalar::of_half(real) : from;
    case value_kind::scalar_short:
    case value_kind::scalar_ushort:
        return is_float ? from : scalar{.kind = to, .bits = u32(bits) & 0xffffu};
    default:
        return from;
    }
}

scalar converted(scalar from, value_kind to)
{
    if (check::is_64_bit(from.kind) || check::is_64_bit(to))
        return converted_wide(from, to);
    switch (to)
    {
    case value_kind::scalar_float:
        if (from.kind == value_kind::scalar_int)
            return scalar::of(f32(from.as_int()));
        if (from.kind == value_kind::scalar_uint)
            return scalar::of(f32(from.as_uint()));
        return from;
    case value_kind::scalar_int:
        if (from.kind == value_kind::scalar_float)
            return scalar::of(saturated_int(from.as_float()));
        // Between int and uint the bits stay, as every target converts.
        return {.kind = value_kind::scalar_int, .bits = from.bits};
    case value_kind::scalar_uint:
        if (from.kind == value_kind::scalar_float)
            return scalar::of_uint(saturated_uint(from.as_float()));
        return scalar::of_uint(from.bits);
    // a 16-bit result: a float saturates at the 16-bit bounds, and an integer keeps its low 16 bits
    case value_kind::scalar_short:
    case value_kind::scalar_ushort:
    {
        auto const bits = from.kind != value_kind::scalar_float ? from.bits
                        : to == value_kind::scalar_short        ? u32(saturated_short(from.as_float()))
                                                                : saturated_ushort(from.as_float());
        return {.kind = to, .bits = bits & 0xffffu};
    }
    // a half is rounded from the float the interpreter narrows the result to
    case value_kind::scalar_half:
        return converted(from, value_kind::scalar_float);
    default:
        return from;
    }
}

template <value_kind To>
void convert(leaves in, result& out)
{
    for (auto const& leaf : in)
        out.push_back(converted(leaf, To));
}

evaluator converter_to(value_kind kind)
{
    switch (kind)
    {
    case value_kind::scalar_float:
        return convert<value_kind::scalar_float>;
    case value_kind::scalar_int:
        return convert<value_kind::scalar_int>;
    case value_kind::scalar_half:
        return convert<value_kind::scalar_half>;
    case value_kind::scalar_short:
        return convert<value_kind::scalar_short>;
    case value_kind::scalar_ushort:
        return convert<value_kind::scalar_ushort>;
    case value_kind::scalar_long:
        return convert<value_kind::scalar_long>;
    case value_kind::scalar_ulong:
        return convert<value_kind::scalar_ulong>;
    case value_kind::scalar_double:
        return convert<value_kind::scalar_double>;
    default:
        return convert<value_kind::scalar_uint>;
    }
}

void bool_to_bool32(leaves in, result& out)
{
    out.push_back(scalar::of_uint(in[0].as_bool() ? 1u : 0u));
}

void bool32_to_bool(leaves in, result& out)
{
    out.push_back(scalar::of(in[0].as_uint() != 0));
}

/// `1` where the bool is true and `0` where not, as each target selects.
written write_bool_to_bool32(call_context const& c)
{
    auto const x = builtins::wrapped(c.arguments[0], precedence::comparison);
    if (c.target == language::wgsl)
        return {.text = cc::format("select(0u, 1u, {})", c.arguments[0].text)};
    return {.text = cc::format("({} ? 1u : 0u)", x)};
}

/// Anything but 0 is true, as a GPU reads a bool from memory.
written write_bool32_to_bool(call_context const& c)
{
    return {.text = cc::format("{} != 0u", builtins::wrapped(c.arguments[0], precedence::additive)),
            .binds = precedence::comparison};
}

constexpr cc::string_view k_select[] = {"select"};

/// A bool's components as 1 and 0 of `Kind`, which every target's own conversion gives too.
template <value_kind Kind>
void bool_to_number(leaves in, result& out)
{
    for (auto const& leaf : in)
    {
        if constexpr (Kind == value_kind::scalar_float)
            out.push_back(scalar::of(leaf.as_bool() ? 1.0f : 0.0f));
        else if constexpr (Kind == value_kind::scalar_int)
            out.push_back(scalar::of(leaf.as_bool() ? 1 : 0));
        else
            out.push_back(scalar::of_uint(leaf.as_bool() ? 1u : 0u));
    }
}

cc::string type_name(numeric const& n, i32 width)
{
    return width == 1 ? cc::string(n.name) : cc::format("{}{}", n.name, width);
}

/// `x as T` as each target writes it: a conversion to `T`, `float3(x)` in HLSL and MSL and `vec3f(x)` in WGSL.
constexpr cc::string_view k_half_round_trip_names[] = {"f16tof32", "f32tof16"};

/// EMIT-282: a float converted to a half in HLSL for vulkan, through `f32tof16` where the device's driver would fold
/// the cast with a conversion back, which DXC writes as a pack and an unpack no such driver folds.
written write_float_to_half_on_vulkan(call_context const& c)
{
    auto const type = c.data == 1 ? cc::string("float16_t") : cc::format("float16_t{}", c.data);
    if (!c.keeps_narrowing_rounded)
        return {.text = cc::format("{}({})", type, c.arguments[0].text)};
    return {.text = cc::format("{}(f16tof32(f32tof16({})))", type, c.arguments[0].text)};
}

/// `from` is null for a conversion from a bool.
spelling conversion_to(numeric const& to, i32 width, numeric const* from)
{
    auto const hlsl = width == 1 ? cc::string(to.hlsl) : cc::format("{}{}", to.hlsl, width);
    auto const wgsl = width == 1                    ? cc::string(to.wgsl_scalar)
                    : to.wgsl_vector_suffix.empty() ? cc::format("vec{}<{}>", width, to.wgsl_scalar)
                                                    : cc::format("vec{}{}", width, to.wgsl_vector_suffix);
    auto s = spelling{.hlsl = hlsl, .wgsl = wgsl, .msl = type_name(to, width)};
    if (from != nullptr && from->kind == value_kind::scalar_float && to.kind == value_kind::scalar_half)
    {
        s.hlsl_vulkan = write_float_to_half_on_vulkan;
        s.data = u32(width);
        s.hlsl_names = k_half_round_trip_names;
    }
    return s;
}

bool is_integer_kind(value_kind k)
{
    return k == value_kind::scalar_int || k == value_kind::scalar_uint || k == value_kind::scalar_short
        || k == value_kind::scalar_ushort || k == value_kind::scalar_long || k == value_kind::scalar_ulong;
}

/// The range of the integer kind `To`, and what a constant converted to it out of that range is called.
template <value_kind To>
struct integer_range;
template <>
struct integer_range<value_kind::scalar_short>
{
    static constexpr i64 low = -32768;
    static constexpr u64 high = 32767;
    static constexpr cc::string_view message = "an integer converted to short outside the shorts";
};
template <>
struct integer_range<value_kind::scalar_ushort>
{
    static constexpr i64 low = 0;
    static constexpr u64 high = 65535;
    static constexpr cc::string_view message = "an integer converted to ushort outside the ushorts";
};
template <>
struct integer_range<value_kind::scalar_int>
{
    static constexpr i64 low = -2147483647 - 1;
    static constexpr u64 high = 2147483647;
    static constexpr cc::string_view message = "an integer converted to int outside the ints";
};
template <>
struct integer_range<value_kind::scalar_uint>
{
    static constexpr i64 low = 0;
    static constexpr u64 high = 4294967295u;
    static constexpr cc::string_view message = "an integer converted to uint outside the uints";
};
template <>
struct integer_range<value_kind::scalar_long>
{
    static constexpr i64 low = -9223372036854775807ll - 1;
    static constexpr u64 high = 9223372036854775807ull;
    static constexpr cc::string_view message = "an integer converted to long outside the longs";
};
template <>
struct integer_range<value_kind::scalar_ulong>
{
    static constexpr i64 low = 0;
    static constexpr u64 high = ~u64(0);
    static constexpr cc::string_view message = "an integer converted to ulong outside the ulongs";
};

/// CHK-312: a constant integer converted to an integer type that does not hold its value, whose low bits a conversion
/// at run time keeps (CHK-197); each leaf arrives widened, a short as an int and a ushort as a uint.
template <value_kind To>
cc::string_view changes_integer(cc::span<check::scalar const> in)
{
    using range = integer_range<To>;
    for (auto const& x : in)
    {
        auto const is_signed = x.kind == value_kind::scalar_int || x.kind == value_kind::scalar_long;
        if (is_signed)
        {
            auto const v = x.kind == value_kind::scalar_long ? x.as_long() : i64(x.as_int());
            if (v < range::low || (v >= 0 && u64(v) > range::high))
                return range::message;
            continue;
        }
        auto const u = x.kind == value_kind::scalar_ulong ? x.as_ulong() : u64(x.bits);
        if (u > range::high)
            return range::message;
    }
    return {};
}

/// WGSL folds a constant exactly, and no uint holds a negative int (CHK-312); every other integer conversion of a
/// constant is refused alike where its type does not hold the value, which no conversion reinterprets.
undefined_check unrepresentable_of(numeric const& from, numeric const& to)
{
    if (from.kind == value_kind::scalar_int && to.kind == value_kind::scalar_uint)
        return impl::negative_as_uint;
    if (!is_integer_kind(from.kind) || !is_integer_kind(to.kind))
        return nullptr;
    switch (to.kind)
    {
    case value_kind::scalar_short:
        return changes_integer<value_kind::scalar_short>;
    case value_kind::scalar_ushort:
        return changes_integer<value_kind::scalar_ushort>;
    case value_kind::scalar_int:
        return changes_integer<value_kind::scalar_int>;
    case value_kind::scalar_uint:
        return changes_integer<value_kind::scalar_uint>;
    case value_kind::scalar_long:
        return changes_integer<value_kind::scalar_long>;
    case value_kind::scalar_ulong:
        return changes_integer<value_kind::scalar_ulong>;
    default:
        return nullptr;
    }
}

/// `T(x)` of a `T` is `x`, as `x as T` is (CHK-196).
void same(leaves in, result& out)
{
    out.push_back_range(in);
}

written write_same(call_context const& c)
{
    return c.arguments[0];
}
} // namespace

void sgl::builtins::register_conversions(registry& r)
{
    r.add_comment("// `x as T` between the numeric families of one width, and between the widths of one family,\n"
                  "// component for component; each target writes a conversion to `T`");
    for (auto width = 1; width <= 4; ++width)
        for (auto const& from : k_numerics)
            for (auto const& to : k_numerics)
            {
                if (!converts(from, to))
                    continue;
                auto const source = type_name(from, width);
                auto const target = type_name(to, width);
                r.add(function_record{
                    .signature = cc::format("@pure @operator(\"as\") fun convert_{}_to_{}(x: {}) -> {}", source, target,
                                            source, target),
                    .evaluate = converter_to(to.kind),
                    .unrepresentable_when_constant = unrepresentable_of(from, to),
                    .write = conversion_to(to, width, &from),
                });
            }

    r.add_comment("// `T(x)` is `x as T` for every conversion above, and `x` where it is a `T` already (CHK-396)");
    for (auto width = 1; width <= 4; ++width)
        for (auto const& to : k_numerics)
            for (auto const& from : k_numerics)
            {
                if (from.name != to.name && !converts(from, to))
                    continue;
                auto const target = type_name(to, width);
                auto const signature = cc::format("@pure fun {}(x: {}) -> {}", target, type_name(from, width), target);
                if (from.name == to.name)
                {
                    r.add(function_record{
                        .signature = signature,
                        .evaluate = same,
                        .write = {.kind = spelling_kind::custom, .custom = write_same},
                        .takes_literal_at_default = true,
                    });
                    continue;
                }
                r.add(function_record{
                    .signature = signature,
                    .evaluate = converter_to(to.kind),
                    .unrepresentable_when_constant = unrepresentable_of(from, to),
                    .write = conversion_to(to, width, &from),
                    .takes_literal_at_default = true,
                });
            }

    r.add_comment("// `b as T` of a bool and its vectors, to a float, an int or a uint: 1 where true and 0 where not");
    for (auto width = 1; width <= 4; ++width)
        for (auto const& to : k_numerics)
        {
            auto const evaluate = to.kind == value_kind::scalar_float ? bool_to_number<value_kind::scalar_float>
                                : to.kind == value_kind::scalar_int   ? bool_to_number<value_kind::scalar_int>
                                : to.kind == value_kind::scalar_uint  ? bool_to_number<value_kind::scalar_uint>
                                                                      : nullptr;
            if (evaluate == nullptr)
                continue;
            auto const source = width == 1 ? cc::string("bool") : cc::format("bool{}", width);
            auto const target = type_name(to, width);
            r.add(function_record{
                .signature = cc::format("@pure @operator(\"as\") fun convert_{}_to_{}(x: {}) -> {}", source, target,
                                        source, target),
                .evaluate = evaluate,
                .write = conversion_to(to, width, nullptr),
            });
        }

    r.add_comment("// A bool32 is a bool as GPU memory holds one, and `as` is how either becomes the other");
    r.add(function_record{
        .signature = "@pure @operator(\"as\") fun convert_bool_to_bool32(x: bool) -> bool32",
        .evaluate = bool_to_bool32,
        .write = {.kind = spelling_kind::custom, .custom = write_bool_to_bool32, .wgsl_names = k_select},
    });
    r.add(function_record{
        .signature = "@pure @operator(\"as\") fun convert_bool32_to_bool(x: bool32) -> bool",
        .evaluate = bool32_to_bool,
        .write = {.kind = spelling_kind::custom, .custom = write_bool32_to_bool},
    });

    r.add_comment("// an enum as the int of its case (CHK-150), which is what every target and the interpreter hold");
    r.add(function_record{
        .signature = "@internal @pure fun enum_as_int(x: int) -> int",
        .evaluate = same,
        .write = {.kind = spelling_kind::custom, .custom = write_same},
    });

    r.add_comment("// a direction or a position as the plain vector of its width, and back, each written as the value "
                  "itself (CHK-412)");
    struct width_pair
    {
        cc::string_view from;
        cc::string_view to;
    };
    for (auto const [from, to] : {width_pair{"vec3", "float3"},
                                  {"pos3", "float3"},
                                  {"hpos4", "float4"},
                                  {"float3", "vec3"},
                                  {"float3", "pos3"},
                                  {"float4", "hpos4"}})
        r.add(function_record{
            .signature = cc::format("@pure @operator(\"as\") fun convert_{}_to_{}(x: {}) -> {}", from, to, from, to),
            .evaluate = same,
            .write = {.kind = spelling_kind::custom, .custom = write_same},
        });
}
