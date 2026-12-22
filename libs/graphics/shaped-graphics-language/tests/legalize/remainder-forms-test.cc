#include "flat-test-support.hh"

#include <babel-data/shader/dxil_container.hh>
#include <babel-data/shader/llvm37.hh>
#include <babel-data/shader/llvm_bitstream.hh>
#include <clean-core/math/bit.hh>
#include <clean-core/platform/file_path.hh>
#include <clean-core/streams/file_stream.hh>
#include <shaped-graphics-language/check/dump.hh>
#include <shaped-graphics-language/driver/compile_to_text.hh>
#include <shaped-graphics-language/ir/dxil/impl/llvm.hh>
#include <shaped-graphics-language/ir/ir.hh>

#include <cmath>
#include <cstdlib>
#include <limits>

using namespace sgl_test;
using namespace sgl::check;

// EVAL-83, LEGAL-75 and EMIT-309: a float `%` is the exact remainder, which every target and both native routes
// write as ordinary arithmetic in the form of the operation's float guarantee, and the interpreter computes exactly.
// These tests are written from the spec: the exact remainder is computed here independently, with `std::fmod`.

namespace
{
constexpr float_level k_levels[] = {float_level::fast, float_level::specials, float_level::precise, float_level::ieee};

constexpr auto k_infinity = std::numeric_limits<f32>::infinity();
constexpr auto k_nan = std::numeric_limits<f32>::quiet_NaN();

// ---------------------------------------------------------------------------------------------------------------------
// The exact remainder, the test's own

/// EVAL-83's remainder: `std::fmod` is exact, keeps `a`'s sign on a zero, and has EVAL-83's NaNs and `a` for an infinite `b`.
[[nodiscard]] f32 exact_remainder(f32 a, f32 b)
{
    return f32(std::fmod(f64(a), f64(b)));
}

/// Bit for bit, or both a NaN of any payload.
[[nodiscard]] bool same_bits(f32 x, f32 y)
{
    if (std::isnan(x) || std::isnan(y))
        return std::isnan(x) && std::isnan(y);
    return cc::bit_cast<u32>(x) == cc::bit_cast<u32>(y);
}

[[nodiscard]] f32 next_up(f32 x)
{
    return std::nextafter(x, k_infinity);
}
[[nodiscard]] f32 next_down(f32 x)
{
    return std::nextafter(x, -k_infinity);
}

/// The float a half's bits hold, exactly.
[[nodiscard]] f32 half_to_float(u16 h)
{
    auto const sign = (h & 0x8000u) != 0 ? -1.0 : 1.0;
    auto const exponent = int((h >> 10) & 0x1fu);
    auto const mantissa = f64(h & 0x3ffu);
    if (exponent == 0x1f)
        return mantissa == 0 ? f32(sign) * k_infinity : k_nan;
    if (exponent == 0)
        return f32(sign * std::ldexp(mantissa, -24));
    return f32(sign * std::ldexp(1024.0 + mantissa, exponent - 25));
}

/// 2^22: below it `.precise`'s corrected quotient is exact, a division of 2.5 ULP being one correction away (EMIT-309).
constexpr f64 k_exact_quotient = 4194304.0;

/// A deterministic generator, so a failure repeats.
struct xorshift
{
    u32 state = 0x9e3779b9u;
    u32 next()
    {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return state;
    }
    /// Uniform in [0, 1).
    f64 unit() { return f64(next() >> 8) / f64(1u << 24); }
};

// ---------------------------------------------------------------------------------------------------------------------
// Programs run through the interpreter

constexpr cc::string_view k_edges = "struct frag:\n"
                                    "    a: float\n"
                                    "    b: float\n"
                                    "\n"
                                    "@pixel struct target:\n"
                                    "    color: float4\n"
                                    "\n";

[[nodiscard]] cc::string_view attribute_of(float_level level)
{
    cc::string_view const attributes[] = {"", "@float(.specials) ", "@float(.precise) ", "@float(.ieee) "};
    return attributes[u8(level)];
}

/// A pixel entry point `ps` at `level` whose color is `float4(<lanes>)`, with `functions` declared ahead of it.
/// `lets`, lines of the body, stand ahead of its return.
/// `p.a` and `p.b` are the run's inputs, so nothing folds.
[[nodiscard]] cc::string pixel_source(cc::string_view lanes,
                                      float_level level,
                                      cc::string_view functions = "",
                                      cc::string_view lets = "")
{
    return cc::format("require shader_f16\n"
                      "\n"
                      "{}"
                      "{}"
                      "{}@pixel fun ps(p: frag) -> target:\n"
                      "{}"
                      "    return {{\n"
                      "        color = float4({})\n"
                      "    }}\n",
                      k_edges, functions, attribute_of(level), lets, lanes);
}

/// The body lines and lanes of a vector `%`, and of a scalar beside a vector on either side.
constexpr cc::string_view k_vector_lets = "    let v = float3(p.a, -p.a, p.a) % float3(p.b, p.b, -p.b)\n";
constexpr cc::string_view k_vector_lanes = "v.x, v.y, v.z, 1.0";
constexpr cc::string_view k_beside_lets = "    let v = float2(p.a, -p.a) % p.b\n"
                                          "    let w = p.a % float2(p.b, -p.b)\n";
constexpr cc::string_view k_beside_lanes = "v.x, v.y, w.x, w.y";
constexpr cc::string_view k_half_lets = "    let v = half2(half(p.a), -half(p.a)) % half(p.b)\n";
constexpr cc::string_view k_half_lanes = "float(half(p.a) % half(p.b)), float(v.x), float(v.y), 1.0";

/// The four lanes of a color.
struct lanes4
{
    f32 lane[4] = {};
    [[nodiscard]] f32 operator[](isize i) const { return lane[i]; }
    f32& operator[](isize i) { return lane[i]; }
};

/// A checked pixel program, its entry point as it is and legalized.
struct program
{
    checked_sources checked;
    flat_entry_point core;
    cc::string dump;

    explicit program(cc::string_view source) : checked(check_sources(read_prelude(), source))
    {
        REQUIRE(reports_of(checked) == "").dump("source", source);
        REQUIRE(checked.module.entry_points.size() == 1);
        core = legalize(checked.module, entry());
        CHECK(!find_core_violation(checked.module, core).has_value()).dump("source", source);
        dump = dump_entry_point(checked.module, core);
    }

    [[nodiscard]] flat_entry_point const& entry() const { return checked.module.entry_points[0]; }

    /// The four lanes of the color `tree` returns where `p.a` is `a` and `p.b` is `b`.
    [[nodiscard]] lanes4 run(flat_entry_point const& tree, f32 a, f32 b) const
    {
        auto inputs = test_inputs(checked.module);
        inputs.parameter.leaves[0] = scalar::of(a);
        inputs.parameter.leaves[1] = scalar::of(b);
        auto const o = interpret(checked.module, tree, inputs);
        REQUIRE(o.status == run_status::ok).dump("a", a).dump("b", b).dump("tree", dump);
        auto lanes = lanes4{};
        for (auto i = 0; i < 4; ++i)
            lanes[i] = o.result.leaves[i].as_float();
        return lanes;
    }
    [[nodiscard]] lanes4 run_core(f32 a, f32 b) const { return run(core, a, b); }
    [[nodiscard]] lanes4 run_structured(f32 a, f32 b) const { return run(entry(), a, b); }
};

/// `p.a % p.b` alone, at `level`.
[[nodiscard]] cc::string scalar_source(float_level level)
{
    return pixel_source("p.a % p.b, 0.0, 0.0, 1.0", level);
}

/// Whether `dump`, a tree's, calls a float's or a half's `%`: an integer's, which `.ieee`'s long division takes, aside.
[[nodiscard]] bool holds_float_remainder(cc::string_view dump)
{
    constexpr cc::string_view call = "(call remainder";
    for (auto at = dump.find(call); at >= 0; at = dump.find(call, at + call.size()))
    {
        auto const rest = dump.subview({.start = at + call.size(), .end = dump.size()});
        if (!rest.starts_with("_uint") && !rest.starts_with("_int"))
            return true;
    }
    return false;
}

/// One pair and what is wanted of it.
struct pair
{
    f32 a;
    f32 b;
};

/// The pairs of floats whose quotient is below 2^22 and whose partial products stay normal, where `.precise` is exact:
/// a multiple of `b` and its neighbours, `n % n`, every sign, and pairs whose quotient a division rounds to an integer.
[[nodiscard]] cc::vector<pair> exact_quotient_pairs()
{
    auto pairs = cc::vector<pair>();
    f32 const divisors[] = {3.0f, 0.1f, 7.0f, 1.0e-3f, 1.5e5f, 0.7f, 3.0f * 9.5367431640625e-7f, 1.0e10f, 1.0f, 2.0f,
                            0.3f, 1.0e-20f, 6.02e23f, 1.1754944e-30f * 1.0e4f,
                            // large divisors, which EMIT-309 scales by 2^-64 past 2^64
                            1.0e36f, 9.0e34f, 3.0e38f, std::numeric_limits<f32>::max()};
    // those at 2^22 and above are dropped below, where `.precise` is not claimed exact
    f64 const quotients[]
        = {1, 2, 3, 7, 10, 100, 1000, 12345, 65537, 1048575, 2097153, 3000001, 4194000, 4194303, 4194305};
    for (auto const b : divisors)
    {
        pairs.push_back({b, b});
        for (auto const k : quotients)
        {
            auto const m = f32(f64(b) * k);
            for (auto const a : {next_down(m), m, next_up(m), next_down(next_down(m)), next_up(next_up(m))})
                if (std::abs(f64(a) / f64(b)) < k_exact_quotient)
                    pairs.push_back({a, b});
        }
        // below b, where the remainder is a itself
        pairs.push_back({next_down(b), b});
        pairs.push_back({b * 0.5f, b});
    }
    pairs.push_back({1.0f, 0.1f});
    pairs.push_back({7.0f, 7.0f});
    pairs.push_back({5.5f, 2.0f});
    pairs.push_back({0.0f, 3.0f});
    // random pairs: a divisor over forty decades, a quotient below 2^22
    auto random = xorshift();
    for (auto i = 0; i < 2000; ++i)
    {
        auto const b = f32(std::pow(10.0, -20.0 + 40.0 * random.unit()));
        auto const q = std::floor(std::ldexp(1.0, int(random.next() % 23u)) * random.unit());
        auto const a = f32(f64(b) * (q + random.unit()));
        if (std::abs(f64(a) / f64(b)) < k_exact_quotient)
            pairs.push_back({a, b});
    }
    // every sign of each
    auto const count = pairs.size();
    for (auto i = isize(0); i < count; ++i)
    {
        auto const p = pairs[i];
        pairs.push_back({-p.a, p.b});
        pairs.push_back({p.a, -p.b});
        pairs.push_back({-p.a, -p.b});
    }
    return pairs;
}

/// Pairs only an exact remainder for every pair gets right: huge quotients, denormals, a denormal `b` beside a large
/// `a`, and random bit patterns of finite floats.
[[nodiscard]] cc::vector<pair> any_quotient_pairs()
{
    auto const max = std::numeric_limits<f32>::max();
    auto const tiny = std::numeric_limits<f32>::denorm_min();
    auto const smallest_normal = std::numeric_limits<f32>::min();
    auto pairs = cc::vector<pair>{
        {1.0e38f, 3.0f},
        {max, 3.0f},
        {max, 1.0e-38f},
        {max, tiny},
        {max, next_up(1.0f)},
        {max, 0.1f},
        {1.0e38f, 0.1f},
        {3.0e30f, 7.0f},
        {16777216.0f, 3.0f},
        {16777218.0f, 3.0f},
        {33554436.0f, 3.0f},
        {1.0e10f, 3.0f},
        {next_down(max), max},
        {max, next_down(max)},
        {tiny, tiny},
        {tiny * 3.0f, tiny * 2.0f},
        {tiny * 1000.0f, tiny * 7.0f},
        {smallest_normal, tiny * 3.0f},
        {next_down(smallest_normal), tiny * 5.0f},
        {next_down(smallest_normal), next_down(next_down(smallest_normal))},
        {1.0f, tiny},
        {1.0f, tiny * 3.0f},
        {12345.678f, tiny * 77.0f},
        {1.0e30f, smallest_normal},
        {1.0e30f, next_down(smallest_normal)},
        {tiny, 1.0f},
        {tiny * 5.0f, max},
        {smallest_normal * 3.0f, smallest_normal},
        {1.0e-30f, 3.0e-38f},
        {1.0e-36f, 1.0e-40f},
    };
    auto random = xorshift{.state = 0x2545f491u};
    for (auto i = 0; i < 2000; ++i)
    {
        auto const a = cc::bit_cast<f32>(random.next());
        auto const b = cc::bit_cast<f32>(random.next());
        if (std::isfinite(a) && std::isfinite(b) && b != 0.0f)
            pairs.push_back({a, b});
    }
    auto const count = pairs.size();
    for (auto i = isize(0); i < count; ++i)
    {
        auto const p = pairs[i];
        pairs.push_back({-p.a, p.b});
        pairs.push_back({p.a, -p.b});
        pairs.push_back({-p.a, -p.b});
    }
    return pairs;
}

/// EVAL-83's special values: a zero `b`, an infinite `a`, a NaN, and an infinite `b` beside a finite `a`.
[[nodiscard]] cc::vector<pair> special_pairs()
{
    return {
        {3.0f, 0.0f},        {3.0f, -0.0f},       {0.0f, 0.0f},          {-0.0f, 0.0f},
        {k_infinity, 3.0f},  {-k_infinity, 3.0f}, {k_infinity, 0.0f},    {k_infinity, k_infinity},
        {k_nan, 3.0f},       {3.0f, k_nan},       {k_nan, k_nan},        {k_nan, k_infinity},
        {k_nan, 0.0f},       {3.0f, k_infinity},  {-3.0f, k_infinity},   {3.0f, -k_infinity},
        {-0.0f, k_infinity}, {0.0f, -k_infinity}, {1.0e38f, k_infinity}, {1.0e-45f, -k_infinity},
    };
}

/// Where a remainder is a zero, so its sign is `a`'s: `-7 % 7` is -0.0.
[[nodiscard]] cc::vector<pair> zero_pairs()
{
    return {{-7.0f, 7.0f},      {7.0f, -7.0f},   {-7.0f, -7.0f}, {7.0f, 7.0f},   {-6.0f, 3.0f},
            {6.0f, -3.0f},      {-0.0f, 3.0f},   {0.0f, -3.0f},  {-0.0f, -3.0f}, {-1.5f, 0.5f},
            {-1.0e10f, 1.0e5f}, {-0.75f, 0.25f}, {-12.0f, 4.0f}, {-4.0f, 2.0f}};
}

/// Where `a` itself is the remainder: only `b` is infinite.
[[nodiscard]] cc::vector<pair> infinite_divisor_pairs()
{
    return {{3.0f, k_infinity},  {-3.0f, k_infinity},   {3.0f, -k_infinity},      {-0.0f, k_infinity},
            {0.0f, -k_infinity}, {1.0e38f, k_infinity}, {-1.0e-45f, -k_infinity}, {0.1f, k_infinity}};
}

/// Pairs the textbook form may round across an integer, whose quotient is below 2^20: `.fast` is within one `|b|`.
[[nodiscard]] cc::vector<pair> moderate_pairs()
{
    auto pairs = cc::vector<pair>{{1.0f, 0.1f}, {5.5f, 2.0f}, {-7.5f, 2.0f}, {100.0f, 0.7f}, {1.0e6f, 0.3f}};
    auto random = xorshift{.state = 0x1234567u};
    for (auto i = 0; i < 1000; ++i)
    {
        auto const b = f32(std::pow(10.0, -10.0 + 20.0 * random.unit()));
        auto const a = f32(f64(b) * 1048575.0 * random.unit());
        pairs.push_back({(random.next() & 1u) != 0 ? -a : a, (random.next() & 1u) != 0 ? -b : b});
    }
    return pairs;
}

#define CHECK_REMAINDER(got, a, b, level, what)   \
    CHECK(same_bits(got, exact_remainder(a, b)))  \
        .dump("what", what)                       \
        .dump("level", u8(level))                 \
        .dump("a", a)                             \
        .dump("a bits", cc::bit_cast<u32>(a))     \
        .dump("b", b)                             \
        .dump("b bits", cc::bit_cast<u32>(b))     \
        .dump("got", got)                         \
        .dump("got bits", cc::bit_cast<u32>(got)) \
        .dump("exact", exact_remainder(a, b))     \
        .dump("exact bits", cc::bit_cast<u32>(exact_remainder(a, b)))

/// Whether `got` is within one `|b|` of the exact remainder, as `.fast` and `.specials` license (EVAL-83).
/// The formula's steps are each rounded: the product `b * q` and the difference by up to a unit of `a`'s last place.
[[nodiscard]] bool within_one_divisor(f32 got, f32 a, f32 b)
{
    auto const exact = f64(exact_remainder(a, b));
    auto const rounding = std::ldexp(std::abs(f64(a)), -22);
    return std::isfinite(got) && std::abs(f64(got) - exact) <= std::abs(f64(b)) + rounding;
}

// ---------------------------------------------------------------------------------------------------------------------
// Programs compiled for the targets

/// A float `%` of a scalar, a vector, a scalar beside a vector on either side, and a half, each reached once.
constexpr cc::string_view k_compute_source = "require shader_f16\n"
                                             "\n"
                                             "binding work:\n"
                                             "    values: mut buffer[float4]\n"
                                             "\n"
                                             "@compute(64) fun cs(@thread_id id: int3){work}:\n"
                                             "    let v = work.values[id.x]\n"
                                             "    let w = work.values[id.x + 1]\n"
                                             "    let s = v.x % w.x\n"
                                             "    let h = float(half(v.z) % half(w.z))\n"
                                             "    let m = float2(v.y, v.w) % w.y\n"
                                             "    let n = v.w % float2(w.z, w.x)\n"
                                             "    work.values[id.x] = v % w + float4(s, h, m.x + n.x, m.y + n.y)\n";

/// `source` compiled for `t` at `level`; an error where the target does not keep the level.
[[nodiscard]] cc::result<sgl::emitted_source, cc::string> compiled(cc::string_view source,
                                                                   sgl::emit::target t,
                                                                   float_level level,
                                                                   sgl::emit::native_route route)
{
    return sgl::compile_to_text({.source = source,
                                 .entry_point = "cs",
                                 .target = t,
                                 .float_floor = level,
                                 .device_features = feature_set(feature::shader_f16),
                                 .native = route});
}

/// Whether `program`, the text of the native program, holds the maths operation `op`.
[[nodiscard]] bool holds(cc::string_view program, sgl::ir::math op)
{
    return program.contains(cc::format(" math.{} ", int(op)));
}

/// Every instruction of `words`, a SPIR-V module, by its opcode and its words.
template <class F>
void for_each_instruction(cc::span<u32 const> words, F&& f)
{
    for (auto at = isize(5); at < words.size() && (words[at] >> 16) > 0; at += isize(words[at] >> 16))
        f(words[at] & 0xffffu, words.subspan({.offset = at, .size = isize(words[at] >> 16)}));
}

[[nodiscard]] bool has_opcode(cc::span<u32 const> words, u32 opcode)
{
    auto found = false;
    for_each_instruction(words, [&](u32 op, cc::span<u32 const>) { found |= op == opcode; });
    return found;
}

/// Whether `words` calls instruction `instruction` of an extended set, GLSL.std.450's.
[[nodiscard]] bool calls_extended(cc::span<u32 const> words, u32 instruction)
{
    auto found = false;
    for_each_instruction(words, [&](u32 op, cc::span<u32 const> i)
                         { found |= op == 12 && i.size() > 4 && i[4] == instruction; }); // OpExtInst
    return found;
}

/// Whether `words` holds a 32-bit float constant of `value`.
[[nodiscard]] bool has_float_constant(cc::span<u32 const> words, f32 value)
{
    auto found = false;
    for_each_instruction(words, [&](u32 op, cc::span<u32 const> i)
                         { found |= op == 43 && i.size() == 4 && i[3] == cc::bit_cast<u32>(value); }); // OpConstant
    return found;
}

/// 4097.0 as SGL's native program text writes a float constant: Dekker's split of `.precise` and `.ieee`.
constexpr cc::string_view k_split_bits = "0x45800800";

constexpr u32 k_op_frem = 140, k_op_select = 169, k_op_loop_merge = 246;
constexpr u32 k_glsl_trunc = 3, k_glsl_fma = 50;

/// One float binop of a DXIL program: LLVM's opcode, `frem` is 6, and its fast-math flags.
struct float_binop
{
    u32 opcode;
    u32 flags;
};
constexpr u32 k_llvm_frem = 6;

/// Every binop of `dxil`, the DXIL container SGL wrote, whose result is a float or a half, or a vector of either.
[[nodiscard]] cc::vector<float_binop> float_binops_of(cc::span<std::byte const> dxil)
{
    auto const c = babel::dxil::read(dxil);
    REQUIRE(c.has_value());
    auto const* const part = c.value().part_named("DXIL");
    REQUIRE(part != nullptr);
    auto const p = babel::dxil::program_of(*part);
    REQUIRE(p.has_value());
    auto const bc = babel::llvm::read_bitstream(p.value().bitcode);
    REQUIRE(bc.has_value());
    auto const m = babel::llvm37::read(bc.value());
    REQUIRE(m.has_value());
    auto const is_float = [&](u32 type)
    {
        auto const* t = &m.value().types[type];
        if (t->kind == babel::llvm37::type_kind::vector)
            t = &m.value().types[t->element];
        return t->kind == babel::llvm37::type_kind::half || t->kind == babel::llvm37::type_kind::float_
            || t->kind == babel::llvm37::type_kind::double_;
    };
    auto binops = cc::vector<float_binop>();
    for (auto const& f : m.value().functions)
        if (f.body >= 0)
            for (auto const& i : m.value().bodies[f.body].instructions)
                if (i.code == babel::llvm37::inst_code::binop && is_float(i.type))
                    binops.push_back({.opcode = i.sub, .flags = i.flags});
    return binops;
}

/// Whether every `%` of `text` is an integer's: `.ieee` divides the mantissas in integers (EMIT-309).
/// A line that holds one names a `uint` or shifts, as the long division does; a float's would do neither.
[[nodiscard]] bool remainders_are_integers(cc::string_view text)
{
    while (!text.empty())
    {
        auto const newline = text.find('\n');
        auto const end = newline < 0 ? text.size() : newline + 1;
        auto const line = text.subview({.start = 0, .end = end});
        if (line.contains("%") && !line.contains("uint") && !line.contains("<<") && !line.contains("u32"))
            return false;
        text = text.subview({.start = end, .end = text.size()});
    }
    return true;
}

/// Whether a text target's `text` selects: HLSL's `?:` or `select`, MSL's and WGSL's `select`.
[[nodiscard]] bool text_selects(cc::string_view text)
{
    return text.contains(" ? ") || text.contains("select(");
}

/// Whether a text target's `text` loops.
[[nodiscard]] bool text_loops(cc::string_view text)
{
    return text.contains("while (") || text.contains("for (") || text.contains("loop {") || text.contains("while(");
}
} // namespace

// ---------------------------------------------------------------------------------------------------------------------

TEST("sgl emit - every text target writes a float % as arithmetic, with no %, fmod or frem of its own (LEGAL-75)")
{
    for (auto const level : k_levels)
        for (auto const t : sgl::emit::all_targets())
        {
            auto const r = compiled(k_compute_source, t, level, sgl::emit::native_route::text);
            if (r.has_error() && r.error().contains("float-guarantee-not-kept"))
                continue; // WGSL keeps `.fast` alone, MSL up to `.precise`
            REQUIRE(r.has_value()).dump("error", r.has_error() ? r.error() : "");
            auto const& text = r.value().text;
            auto const where = cc::format("level {} on {}", u8(level), sgl::emit::to_string(t));
            // below `.ieee` no `%` at all, and there only the long division's of integers
            if (level == float_level::ieee)
                CHECK(remainders_are_integers(text)).dump("case", where).dump("text", text);
            else
                CHECK(!text.contains("%")).dump("case", where).dump("text", text);
            CHECK(!text.contains("fmod")).dump("case", where).dump("text", text);
            CHECK(!text.contains("frem")).dump("case", where).dump("text", text);
            // every form divides and truncates its quotient (EMIT-309)
            CHECK(text.contains("trunc(")).dump("case", where).dump("text", text);
        }
}

TEST("sgl emit - the text targets write EMIT-309's form of each level, recognizably (EMIT-309)")
{
    for (auto const level : k_levels)
        for (auto const t : sgl::emit::all_targets())
        {
            auto const r = compiled(k_compute_source, t, level, sgl::emit::native_route::text);
            if (r.has_error() && r.error().contains("float-guarantee-not-kept"))
                continue;
            REQUIRE(r.has_value()).dump("error", r.has_error() ? r.error() : "");
            auto const& text = r.value().text;
            auto const where = cc::format("level {} on {}", u8(level), sgl::emit::to_string(t));
            // `.fast` is the textbook form alone, `.specials` adds two selects, `.precise` splits at 4097 for Dekker's
            // product, and `.ieee` adds a long division
            if (level == float_level::fast)
                CHECK(!text_selects(text)).dump("case", where).dump("text", text);
            else
                CHECK(text_selects(text)).dump("case", where).dump("text", text);
            CHECK(text.contains("4097") == (u8(level) >= u8(float_level::precise))).dump("case", where).dump("text", text);
            CHECK(text_loops(text) == (level == float_level::ieee)).dump("case", where).dump("text", text);
            // `.ieee` corrects the quotient only below 2^22, `|b|`'s bits plus 0x0b000000, where a 2.5-ULP division
            // truncates at most one away; a correct division would pass 2^24's gate too, so the gate is pinned here
            CHECK(text.contains("b000000") == (level == float_level::ieee)).dump("case", where).dump("text", text);
        }
}

TEST("sgl emit - SGL's own DXIL and SPIR-V write a float % as arithmetic in EMIT-309's form of each level (LEGAL-75)")
{
    auto const split = 4097.0f;
    for (auto const level : k_levels)
    {
        auto const where = cc::format("level {}", u8(level));
        auto const strict = u8(level) >= u8(float_level::precise);

        auto const dxil
            = compiled(k_compute_source, sgl::emit::target::hlsl_dx12, level, sgl::emit::native_route::require);
        REQUIRE(dxil.has_value()).dump("error", dxil.has_error() ? dxil.error() : "");
        REQUIRE(!dxil.value().dxil.empty());
        auto const& program = dxil.value().text;
        CHECK(!program.contains("frem")).dump("case", where).dump("program", program);
        CHECK(holds(program, sgl::ir::math::trunc)).dump("case", where).dump("program", program);
        CHECK(program.contains(k_split_bits) == strict).dump("case", where).dump("program", program);
        CHECK(program.contains(" select ") == (level != float_level::fast)).dump("case", where).dump("program", program);
        auto const binops = float_binops_of(dxil.value().dxil);
        for (auto const& b : binops)
            CHECK(b.opcode != k_llvm_frem).dump("case", where).dump("program", program);
        if (strict)
        {
            // `.precise` and `.ieee` mark every operation exact and uncontracted (EMIT-281)
            CHECK(!holds(program, sgl::ir::math::fma)).dump("case", where).dump("program", program);
            for (auto const& b : binops)
                CHECK(b.flags == 0u).dump("case", where).dump("program", program);
        }

        auto const spirv
            = compiled(k_compute_source, sgl::emit::target::hlsl_vulkan, level, sgl::emit::native_route::require);
        REQUIRE(spirv.has_value()).dump("error", spirv.has_error() ? spirv.error() : "");
        auto const words = cc::span<u32 const>(spirv.value().spirv);
        REQUIRE(!words.empty());
        auto const& text = spirv.value().text;
        CHECK(!has_opcode(words, k_op_frem)).dump("case", where).dump("program", text);
        CHECK(calls_extended(words, k_glsl_trunc)).dump("case", where).dump("program", text);
        CHECK(has_opcode(words, k_op_select) == (level != float_level::fast)).dump("case", where).dump("program", text);
        CHECK(has_opcode(words, k_op_loop_merge) == (level == float_level::ieee)).dump("case", where).dump("program", text);
        CHECK(has_float_constant(words, split) == strict).dump("case", where).dump("program", text);
        if (strict)
            CHECK(!calls_extended(words, k_glsl_fma)).dump("case", where).dump("program", text);
    }
}

TEST("sgl legalize - the core tree holds no float % reached once, and the interpreter's own % stays (LEGAL-75)")
{
    struct one_case
    {
        cc::string_view lets;
        cc::string_view lanes;
    };
    one_case const cases[] = {
        {"", "p.a % p.b, 0.0, 0.0, 1.0"},
        {k_vector_lets, k_vector_lanes},
        {k_beside_lets, k_beside_lanes},
        {k_half_lets, k_half_lanes},
    };
    for (auto const level : k_levels)
        for (auto const& c : cases)
        {
            auto const p = program(pixel_source(c.lanes, level, "", c.lets));
            CHECK(holds_float_remainder(dump_entry_point(p.checked.module, p.entry()))).dump("lanes", c.lanes);
            CHECK(!holds_float_remainder(p.dump)).dump("lanes", c.lanes).dump("level", u8(level)).dump("core", p.dump);
        }
}

TEST("sgl interpret - the interpreter's own float % is the exact remainder at every level (EVAL-83)")
{
    auto pairs = exact_quotient_pairs();
    pairs.push_back_range(any_quotient_pairs());
    pairs.push_back_range(special_pairs());
    pairs.push_back_range(zero_pairs());
    for (auto const level : k_levels)
    {
        auto const p = program(scalar_source(level));
        for (auto const& x : pairs)
        {
            auto const got = p.run_structured(x.a, x.b)[0];
            CHECK_REMAINDER(got, x.a, x.b, level, "structured");
        }
    }
}

TEST("sgl legalize - .precise's form is the exact remainder while |a / b| is below 2^22, the hard cases included "
     "(EMIT-309)")
{
    for (auto const level : {float_level::precise, float_level::ieee})
    {
        auto const p = program(scalar_source(level));
        for (auto const& x : exact_quotient_pairs())
        {
            auto const got = p.run_core(x.a, x.b)[0];
            CHECK_REMAINDER(got, x.a, x.b, level, "core, quotient below 2^22");
        }
        for (auto const& x : zero_pairs())
        {
            auto const got = p.run_core(x.a, x.b)[0];
            CHECK_REMAINDER(got, x.a, x.b, level, "core, a zero's sign");
        }
        // an infinite b beside a finite a gives a
        for (auto const& x : infinite_divisor_pairs())
        {
            auto const got = p.run_core(x.a, x.b)[0];
            CHECK_REMAINDER(got, x.a, x.b, level, "core, infinite b");
        }
    }
}

TEST("sgl legalize - .precise and .ieee scale operands past 2^64, so huge ones are exact, and give a where |a| is "
     "below |b| "
     "(EMIT-309)")
{
    struct one_case
    {
        f32 a;
        f32 b;
        f32 expected;
    };
    one_case const cases[] = {
        {3.0e38f, 1.0e38f, 0x1p103f},
        {1.0e36f, 1.0e35f, exact_remainder(1.0e36f, 1.0e35f)},
        {0x1.fffffep+127f, 0x1.77f628p+113f, 0x1.32e38p+112f},
        {1.0f, 1.0e35f, 1.0f},
        {-1.0f, 1.0e35f, -1.0f},
        {1.0e30f, 3.0e38f, 1.0e30f},
        {0x1.fffffep+127f, 0x1.fffffcp+127f, 0x1p+104f},
        {0x1.fffffep+127f, 0x1.fffffep+127f, 0.0f},
        {-0x1.fffffep+127f, 0x1.fffffep+127f, -0.0f},
    };
    for (auto const level : {float_level::precise, float_level::ieee})
    {
        auto const p = program(scalar_source(level));
        for (auto const& c : cases)
        {
            // the test's own reference agrees with the value written here
            CHECK(same_bits(exact_remainder(c.a, c.b), c.expected)).dump("a", c.a).dump("b", c.b);
            auto const got = p.run_core(c.a, c.b)[0];
            CHECK_REMAINDER(got, c.a, c.b, level, "core, huge operands");
        }
    }
}

TEST("sgl legalize - .ieee's form is the exact remainder of every pair: huge quotients, denormals and specials "
     "(EMIT-309)")
{
    auto const p = program(scalar_source(float_level::ieee));
    for (auto const& x : any_quotient_pairs())
    {
        auto const got = p.run_core(x.a, x.b)[0];
        CHECK_REMAINDER(got, x.a, x.b, float_level::ieee, "core, any quotient");
    }
    for (auto const& x : special_pairs())
    {
        auto const got = p.run_core(x.a, x.b)[0];
        CHECK_REMAINDER(got, x.a, x.b, float_level::ieee, "core, specials");
    }
}

TEST("sgl legalize - .specials keeps a zero's sign and an infinite b's a, and is within one |b| elsewhere (EMIT-309)")
{
    auto const p = program(scalar_source(float_level::specials));
    for (auto const& x : zero_pairs())
    {
        auto const got = p.run_core(x.a, x.b)[0];
        CHECK_REMAINDER(got, x.a, x.b, float_level::specials, "core, a zero's sign");
    }
    for (auto const& x : infinite_divisor_pairs())
    {
        auto const got = p.run_core(x.a, x.b)[0];
        CHECK_REMAINDER(got, x.a, x.b, float_level::specials, "core, infinite b");
    }
    // the formula's own steps give a NaN for a zero b, an infinite a and a NaN operand (EVAL-83)
    for (auto const& x : special_pairs())
        if (!std::isinf(x.b) || std::isnan(x.a) || std::isinf(x.a))
        {
            auto const got = p.run_core(x.a, x.b)[0];
            CHECK(std::isnan(got)).dump("a", x.a).dump("b", x.b).dump("got", got);
        }
    for (auto const& x : moderate_pairs())
    {
        auto const got = p.run_core(x.a, x.b)[0];
        CHECK(within_one_divisor(got, x.a, x.b))
            .dump("a", x.a)
            .dump("b", x.b)
            .dump("got", got)
            .dump("exact", exact_remainder(x.a, x.b));
    }
}

TEST("sgl legalize - .fast's textbook form is within one |b| of the exact remainder (EMIT-309)")
{
    auto const p = program(scalar_source(float_level::fast));
    auto pairs = moderate_pairs();
    pairs.push_back_range(zero_pairs());
    for (auto const& x : pairs)
    {
        auto const got = p.run_core(x.a, x.b)[0];
        CHECK(within_one_divisor(got, x.a, x.b))
            .dump("a", x.a)
            .dump("b", x.b)
            .dump("got", got)
            .dump("exact", exact_remainder(x.a, x.b));
    }
}

TEST("sgl legalize - vectors and a scalar beside a vector take the form lane by lane (LEGAL-75)")
{
    auto pairs = exact_quotient_pairs();
    for (auto const level : {float_level::precise, float_level::ieee})
    {
        auto const vector = program(pixel_source(k_vector_lanes, level, "", k_vector_lets));
        auto const beside = program(pixel_source(k_beside_lanes, level, "", k_beside_lets));
        for (auto i = isize(0); i < pairs.size(); i += 7)
        {
            auto const x = pairs[i];
            auto const v = vector.run_core(x.a, x.b);
            CHECK_REMAINDER(v[0], x.a, x.b, level, "vector lane 0");
            CHECK_REMAINDER(v[1], -x.a, x.b, level, "vector lane 1");
            CHECK_REMAINDER(v[2], x.a, -x.b, level, "vector lane 2");
            auto const s = beside.run_core(x.a, x.b);
            CHECK_REMAINDER(s[0], x.a, x.b, level, "vector % scalar lane 0");
            CHECK_REMAINDER(s[1], -x.a, x.b, level, "vector % scalar lane 1");
            CHECK_REMAINDER(s[2], x.a, x.b, level, "scalar % vector lane 0");
            CHECK_REMAINDER(s[3], x.a, -x.b, level, "scalar % vector lane 1");
        }
    }
    for (auto const level : {float_level::fast, float_level::specials})
    {
        auto const beside = program(pixel_source(k_beside_lanes, level, "", k_beside_lets));
        for (auto const& x : moderate_pairs())
        {
            auto const s = beside.run_core(x.a, x.b);
            CHECK(within_one_divisor(s[0], x.a, x.b)).dump("a", x.a).dump("b", x.b).dump("level", u8(level));
            CHECK(within_one_divisor(s[1], -x.a, x.b)).dump("a", x.a).dump("b", x.b).dump("level", u8(level));
            CHECK(within_one_divisor(s[2], x.a, x.b)).dump("a", x.a).dump("b", x.b).dump("level", u8(level));
            CHECK(within_one_divisor(s[3], x.a, -x.b)).dump("a", x.a).dump("b", x.b).dump("level", u8(level));
        }
    }
}

TEST("sgl legalize - a half's % is computed as a float and rounded once, so it is exact at .precise and .ieee "
     "(LEGAL-75)")
{
    // halves of every exponent, subnormals included, and their remainders, which a half holds
    auto halves = cc::vector<f32>();
    for (auto bits = u32(1); bits < 0x7c00u; bits += 37)
        halves.push_back(half_to_float(u16(bits)));
    for (auto const level : {float_level::precise, float_level::ieee})
    {
        auto const p = program(pixel_source(k_half_lanes, level, "", k_half_lets));
        auto random = xorshift{.state = 0xabcdefu};
        for (auto i = 0; i < 3000; ++i)
        {
            auto const a = halves[isize(random.next() % u32(halves.size()))] * ((random.next() & 1u) != 0 ? -1.0f : 1.0f);
            auto const b = halves[isize(random.next() % u32(halves.size()))] * ((random.next() & 1u) != 0 ? -1.0f : 1.0f);
            // `.precise` is exact while the quotient is below 2^22
            if (level == float_level::precise && std::abs(f64(a) / f64(b)) >= k_exact_quotient)
                continue;
            auto const lanes = p.run_core(a, b);
            CHECK_REMAINDER(lanes[0], a, b, level, "half");
            CHECK_REMAINDER(lanes[1], a, b, level, "half2 % half lane 0");
            CHECK_REMAINDER(lanes[2], -a, b, level, "half2 % half lane 1");
        }
        // -7 % 7 of halves is -0
        auto const zero = p.run_core(-7.0f, 7.0f);
        CHECK(cc::bit_cast<u32>(zero[0]) == 0x80000000u).dump("level", u8(level)).dump("core", p.dump);
    }
}

TEST("sgl legalize - the form follows the operation's own float scope, not the entry point's alone (LEGAL-75)")
{
    // 1.0 % 0.1: the quotient 9.9999998... rounds to 10, so the textbook form is a whole b away and the others exact
    auto const a = 1.0f, b = 0.1f;
    auto const exact = exact_remainder(a, b);

    // a function at .precise inside an entry point at .fast: its `%` is exact, the entry point's own is not
    auto const precise_inside = program(pixel_source("own(p.a, p.b), p.a % p.b, 0.0, 1.0", float_level::fast,
                                                     "@float(.precise) fun own(x: float, y: float) -> float:\n"
                                                     "    return x % y\n"
                                                     "\n"));
    auto const r = precise_inside.run_core(a, b);
    CHECK(same_bits(r[0], exact)).dump("got", r[0]).dump("exact", exact).dump("core", precise_inside.dump);
    CHECK(!same_bits(r[1], exact)).dump("got", r[1]).dump("exact", exact).dump("core", precise_inside.dump);
    CHECK(within_one_divisor(r[1], a, b)).dump("got", r[1]);
    CHECK(precise_inside.dump.contains("4097")).dump("core", precise_inside.dump);

    // a function that states no level inside an entry point at .precise: both are exact
    auto const fast_inside = program(pixel_source("own(p.a, p.b), p.a % p.b, 0.0, 1.0", float_level::precise,
                                                  "fun own(x: float, y: float) -> float:\n"
                                                  "    return x % y\n"
                                                  "\n"));
    auto const s = fast_inside.run_core(a, b);
    CHECK(same_bits(s[0], exact)).dump("got", s[0]).dump("core", fast_inside.dump);
    CHECK(same_bits(s[1], exact)).dump("got", s[1]).dump("core", fast_inside.dump);

    // a function at .ieee inside an entry point at .fast: its `%` alone takes the long division
    auto const ieee_inside = program(pixel_source("own(p.a, p.b), p.a % p.b, 0.0, 1.0", float_level::fast,
                                                  "@float(.ieee) fun own(x: float, y: float) -> float:\n"
                                                  "    return x % y\n"
                                                  "\n"));
    auto const t = ieee_inside.run_core(1.0e38f, 3.0f);
    CHECK(same_bits(t[0], exact_remainder(1.0e38f, 3.0f))).dump("got", t[0]).dump("core", ieee_inside.dump);
    // the entry point at .fast alone writes no loop and no split
    auto const fast_only = program(scalar_source(float_level::fast));
    CHECK(!fast_only.dump.contains("4097")).dump("core", fast_only.dump);
    CHECK(!fast_only.dump.contains("(loop")).dump("core", fast_only.dump);
    CHECK((ieee_inside.dump.contains("(loop") || ieee_inside.dump.contains("(while"))).dump("core", ieee_inside.dump);
}

TEST("sgl emit - the native routes keep each % at its own scope's level, and the host's floor raises it (LEGAL-75)")
{
    constexpr auto mixed = "binding work:\n"
                           "    values: mut buffer[float2]\n"
                           "\n"
                           "@float(.ieee) fun own(x: float, y: float) -> float:\n"
                           "    return x % y\n"
                           "\n"
                           "@compute(64) fun cs(@thread_id id: int3){work}:\n"
                           "    let v = work.values[id.x]\n"
                           "    work.values[id.x] = float2(own(v.x, v.y), v.y % v.x)\n";
    constexpr auto plain = "binding work:\n"
                           "    values: mut buffer[float2]\n"
                           "\n"
                           "@compute(64) fun cs(@thread_id id: int3){work}:\n"
                           "    let v = work.values[id.x]\n"
                           "    work.values[id.x] = float2(v.x % v.y, 0.0)\n";
    // the function's `%` loops, wherever it is inlined
    auto const spirv
        = compiled(mixed, sgl::emit::target::hlsl_vulkan, float_level::fast, sgl::emit::native_route::require);
    REQUIRE(spirv.has_value()).dump("error", spirv.has_error() ? spirv.error() : "");
    CHECK(has_opcode(spirv.value().spirv, k_op_loop_merge)).dump("program", spirv.value().text);
    // a `.fast` entry point alone writes the textbook form, and the floor raises it to each level's form
    for (auto const level : k_levels)
    {
        auto const raised = compiled(plain, sgl::emit::target::hlsl_vulkan, level, sgl::emit::native_route::require);
        REQUIRE(raised.has_value()).dump("error", raised.has_error() ? raised.error() : "");
        auto const words = cc::span<u32 const>(raised.value().spirv);
        auto const where = cc::format("floor {}", u8(level));
        CHECK(has_opcode(words, k_op_select) == (level != float_level::fast)).dump("case", where);
        CHECK(has_float_constant(words, 4097.0f) == (u8(level) >= u8(float_level::precise))).dump("case", where);
        CHECK(has_opcode(words, k_op_loop_merge) == (level == float_level::ieee)).dump("case", where);
        auto const dxil = compiled(plain, sgl::emit::target::hlsl_dx12, level, sgl::emit::native_route::require);
        REQUIRE(dxil.has_value());
        CHECK(dxil.value().text.contains(k_split_bits) == (u8(level) >= u8(float_level::precise)))
            .dump("case", where)
            .dump("program", dxil.value().text);
    }
}

TEST("sgl legalize - the host's floor, applied to the entry point, raises a .fast % to the floor's exact form "
     "(LEGAL-75)")
{
    auto const p = program(scalar_source(float_level::fast));
    for (auto const floor : {float_level::precise, float_level::ieee})
    {
        // as compile_to_text applies a request's floor (CHK-435): the entry point and every operation raised
        auto raised = p.entry();
        raised.float_guarantee = floor;
        raised.float_base = floor;
        auto const core = legalize(p.checked.module, raised);
        CHECK(!find_core_violation(p.checked.module, core).has_value());
        for (auto const& x : exact_quotient_pairs())
        {
            auto const got = p.run(core, x.a, x.b)[0];
            CHECK_REMAINDER(got, x.a, x.b, floor, "raised by the floor");
        }
    }
}

TEST("sgl legalize - a float % the tree reaches twice is left as it is (LEGAL-75)")
{
    auto const checked = flat_test_module();
    auto const& m = checked.module;
    for (auto const shared : {false, true})
    {
        auto b = float_function(m);
        auto const p = b.local(local_id(0));
        auto const r = b.call("remainder", {b.member(p, "b"), b.literal(0.5)});
        // `r + r` reaches one expression twice; `r + (p.a % 0.5)` reaches each once
        auto const other = shared ? r : b.call("remainder", {b.member(b.local(local_id(0)), "a"), b.literal(0.5)});
        b.set_body({b.leave(b.e.root, b.call("add", {r, other}))});
        auto const core = legalize(m, b.e);
        CHECK(!find_core_violation(m, core).has_value());
        auto const text = dump_entry_point(m, core);
        CHECK(holds_float_remainder(text) == shared).dump("shared", shared).dump("core", text);
        auto const expected = interpret(m, b.e, test_inputs(m));
        REQUIRE(expected.status == run_status::ok);
        CHECK(interpret(m, core, test_inputs(m)) == expected).dump("core", text);
        // 0.75 % 0.5 is 0.25, and 0.25 % 0.5 is 0.25
        CHECK(expected.result.leaves[0].as_float() == 0.5f);
    }
}

namespace
{
[[nodiscard]] bool has_spirv_val()
{
#if defined(CC_OS_EMSCRIPTEN) || defined(CC_OS_IOS) || defined(CC_OS_TVOS)
    return false;
#elif defined(CC_OS_WINDOWS)
    return std::system("spirv-val --version > NUL 2>&1") == 0;
#else
    return std::system("spirv-val --version > /dev/null 2>&1") == 0;
#endif
}

/// Whether spirv-val takes `words` for the Vulkan 1.3 SGL writes for; only where `has_spirv_val`.
[[nodiscard]] bool spirv_val_takes(cc::span<u32 const> words)
{
#if defined(CC_OS_EMSCRIPTEN) || defined(CC_OS_IOS) || defined(CC_OS_TVOS)
    (void)words;
    return true;
#else
    auto const path = cc::temp_file_path("sgl-remainder-forms", ".spv");
    {
        auto adapter = cc::file_write_stream_adapter::create(path);
        REQUIRE(adapter.has_value());
        auto stream = adapter.value().stream();
        REQUIRE(stream.write(words.as_bytes()).has_value());
        REQUIRE(stream.flush().has_value());
    }
    auto command = cc::format("spirv-val --target-env vulkan1.3 --scalar-block-layout \"{}\"", path);
    auto const takes = std::system(command.c_str_materialize()) == 0;
    (void)cc::remove_file(path);
    return takes;
#endif
}
} // namespace

TEST("sgl spirv - spirv-val takes SGL's SPIR-V of every form of EMIT-309 at every level (EMIT-309)")
{
    if (!has_spirv_val())
        SKIP("no spirv-val on the path");
    for (auto const level : k_levels)
    {
        auto const spirv
            = compiled(k_compute_source, sgl::emit::target::hlsl_vulkan, level, sgl::emit::native_route::require);
        REQUIRE(spirv.has_value()).dump("error", spirv.has_error() ? spirv.error() : "");
        CHECK(spirv_val_takes(spirv.value().spirv)).dump("level", u8(level));
    }
}
