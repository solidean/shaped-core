#include "../check/check-test-support.hh"

#include <babel-data/shader/dxil_container.hh>
#include <babel-data/shader/llvm37.hh>
#include <babel-data/shader/llvm_bitstream.hh>
#include <shaped-graphics-language/driver/compile_to_text.hh>

using namespace sgl_test;
using sgl::check::feature;
using sgl::check::float_level;
using sgl::emit::native_route;
using sgl::emit::target;

// CHK-435, EMIT-185: SGL's own DXIL and SPIR-V keep each float operation's guarantee, the strictest of the functions it
// stands in, the entry point and the floor; the HLSL texts raise the whole entry point, which their compilers take as
// one level.

namespace
{
/// A compute entry point at `level` over `k`, `a`, `b` and `c`, float4s read from buffers, storing `first` and `second`;
/// `helpers` are declared above it.
[[nodiscard]] cc::string program_of(cc::string_view helpers,
                                    cc::string_view level,
                                    cc::string_view first,
                                    cc::string_view second)
{
    return cc::format("binding work:\n"
                      "    floats: mut buffer[float4]\n"
                      "    first: mut buffer[float4]\n"
                      "    second: mut buffer[float4]\n"
                      "\n"
                      "{0}\n"
                      "{1}@compute(64) fun cs(@thread_id id: int3){{work}}:\n"
                      "    let k = work.floats[id.x]\n"
                      "    let a = work.floats[id.x + 1]\n"
                      "    let b = work.floats[id.x + 2]\n"
                      "    let c = work.floats[id.x + 3]\n"
                      "    work.first[id.x] = {2}\n"
                      "    work.second[id.x] = {3}\n",
                      helpers, level, first, second);
}

constexpr cc::string_view k_precise_helper = "@float(.precise)\n"
                                             "fun scaled(a: float4, b: float4, c: float4) => a * b.x + b * c.y + c\n";

struct routes
{
    cc::vector<std::byte> dxil;
    cc::vector<u32> spirv;
};

[[nodiscard]] routes compiled(cc::string_view source, float_level floor = float_level::fast)
{
    auto const features = sgl::check::feature_set(feature::float_specials) | feature::float_denormals;
    auto const dxil = sgl::compile_to_text({.source = source,
                                            .entry_point = "cs",
                                            .target = target::hlsl_dx12,
                                            .float_floor = floor,
                                            .device_features = features,
                                            .native = native_route::require});
    auto const spirv = sgl::compile_to_text({.source = source,
                                             .entry_point = "cs",
                                             .target = target::hlsl_vulkan,
                                             .float_floor = floor,
                                             .device_features = features,
                                             .native = native_route::require});
    REQUIRE(dxil.has_value()).dump("error", dxil.has_error() ? dxil.error() : cc::string()).dump("source", source);
    REQUIRE(spirv.has_value()).dump("error", spirv.has_error() ? spirv.error() : cc::string()).dump("source", source);
    return {.dxil = dxil.value().dxil, .spirv = spirv.value().spirv};
}

/// LLVM 3.7's fast-math flags, as the DXIL writer states them.
constexpr u32 k_unsafe_algebra = 1;
constexpr u32 k_allow_reciprocal = 16;

/// The float binary operations of `dxil`, a DXIL container SGL wrote, by their flags: none, `.specials`' reciprocal
/// alone, or `.fast`'s whole set.
struct dxil_counts
{
    int strict = 0;
    int reciprocal_only = 0;
    int fast = 0;
};

[[nodiscard]] dxil_counts counted_dxil(cc::span<std::byte const> dxil)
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
    auto counts = dxil_counts();
    for (auto const& f : m.value().functions)
        if (f.body >= 0)
            for (auto const& i : m.value().bodies[f.body].instructions)
            {
                auto const kind = m.value().types[i.type].kind;
                auto const is_float = kind == babel::llvm37::type_kind::half || kind == babel::llvm37::type_kind::float_
                                   || kind == babel::llvm37::type_kind::double_;
                if (i.code != babel::llvm37::inst_code::binop || !is_float)
                    continue;
                if (i.flags == 0)
                    ++counts.strict;
                else if (i.flags == k_allow_reciprocal)
                    ++counts.reciprocal_only;
                else if ((i.flags & k_unsafe_algebra) != 0)
                    ++counts.fast;
            }
    return counts;
}

/// The float arithmetic of `words`, a SPIR-V module, by whether it carries `NoContraction`.
struct spirv_counts
{
    int contracted = 0;
    int uncontracted = 0;
};

[[nodiscard]] spirv_counts counted_spirv(cc::span<u32 const> words)
{
    constexpr u32 k_op_decorate = 71;
    constexpr u32 k_no_contraction = 42;
    constexpr u32 k_float_ops[]
        = {129, 131, 133, 136, 142, 143, 144, 145, 146}; // FAdd, FSub, FMul, FDiv, *TimesScalar..
    auto marked = cc::vector<u32>();
    for (auto at = isize(5); at < words.size() && (words[at] >> 16) > 0; at += isize(words[at] >> 16))
        if ((words[at] & 0xffffu) == k_op_decorate && words[at + 2] == k_no_contraction)
            marked.push_back(words[at + 1]);
    auto counts = spirv_counts();
    for (auto at = isize(5); at < words.size() && (words[at] >> 16) > 0; at += isize(words[at] >> 16))
    {
        auto const code = words[at] & 0xffffu;
        auto is_float_op = false;
        for (auto const op : k_float_ops)
            is_float_op = is_float_op || code == op;
        if (!is_float_op)
            continue;
        auto const result = words[at + 2];
        auto is_marked = false;
        for (auto const m : marked)
            is_marked = is_marked || m == result;
        if (is_marked)
            ++counts.uncontracted;
        else
            ++counts.contracted;
    }
    return counts;
}
} // namespace

TEST("sgl emit - a precise function's operations stay precise, and the entry point's others stay fast, on SGL's DXIL "
     "and SPIR-V (CHK-435)")
{
    // `other` stands in no precise function: before, the call of `scaled` raised the whole entry point, and it lost its
    // contraction with everything else
    auto const both = compiled(program_of(k_precise_helper, "", "scaled(a, b, c)", "k * k.x + k.yzwx"));
    auto const precise_alone = compiled(program_of(k_precise_helper, "", "scaled(a, b, c)", "a"));
    auto const fast_alone = compiled(program_of("", "", "a", "k * k.x + k.yzwx"));

    auto const d_both = counted_dxil(both.dxil);
    auto const d_precise = counted_dxil(precise_alone.dxil);
    auto const d_fast = counted_dxil(fast_alone.dxil);
    CHECK(d_precise.strict > 0);
    CHECK(d_precise.fast == 0);
    CHECK(d_fast.strict == 0);
    CHECK(d_fast.fast > 0);
    CHECK(d_both.strict == d_precise.strict);
    CHECK(d_both.fast == d_fast.fast);

    auto const s_both = counted_spirv(both.spirv);
    auto const s_precise = counted_spirv(precise_alone.spirv);
    auto const s_fast = counted_spirv(fast_alone.spirv);
    CHECK(s_precise.uncontracted > 0);
    CHECK(s_precise.contracted == 0);
    CHECK(s_fast.uncontracted == 0);
    CHECK(s_fast.contracted > 0);
    CHECK(s_both.uncontracted == s_precise.uncontracted);
    CHECK(s_both.contracted == s_fast.contracted);
}

TEST("sgl emit - a function a precise one calls keeps the caller's precision, and its other callers keep theirs "
     "(CHK-435)")
{
    // `product` states nothing: inlined into `scaled` it stands in a precise function, inlined into the entry point alone
    // it is fast
    auto const helpers = "fun product(a: float4, b: float4) => a * b\n"
                         "@float(.precise)\n"
                         "fun scaled(a: float4, b: float4, c: float4) => product(a, b) + c\n";
    auto const through_precise = compiled(program_of(helpers, "", "scaled(a, b, c)", "a"));
    auto const d = counted_dxil(through_precise.dxil);
    auto const s = counted_spirv(through_precise.spirv);
    CHECK(d.strict >= 2);
    CHECK(d.fast == 0);
    CHECK(s.uncontracted >= 2);
    CHECK(s.contracted == 0);

    auto const alone = compiled(program_of(helpers, "", "scaled(a, b, c)", "product(k, k) + k"));
    auto const d_alone = counted_dxil(alone.dxil);
    auto const s_alone = counted_spirv(alone.spirv);
    CHECK(d_alone.strict == d.strict);
    CHECK(d_alone.fast >= 2);
    CHECK(s_alone.uncontracted == s.uncontracted);
    CHECK(s_alone.contracted >= 2);
}

TEST("sgl emit - an entry point's own @float covers every function it inlines, and the floor every operation "
     "(CHK-435)")
{
    auto const helpers = "fun product(a: float4, b: float4) => a * b + b\n";
    auto const stated = compiled(program_of(helpers, "@float(.precise) ", "product(a, b)", "k * k.x + k.yzwx"));
    CHECK(counted_dxil(stated.dxil).fast == 0);
    CHECK(counted_spirv(stated.spirv).contracted == 0);

    auto const floored
        = compiled(program_of(k_precise_helper, "", "scaled(a, b, c)", "k * k.x + k.yzwx"), float_level::precise);
    CHECK(counted_dxil(floored.dxil).fast == 0);
    CHECK(counted_dxil(floored.dxil).reciprocal_only == 0);
    CHECK(counted_spirv(floored.spirv).contracted == 0);

    // a floor below the function's level raises the operations outside it, and leaves the function's own
    auto const specials
        = compiled(program_of(k_precise_helper, "", "scaled(a, b, c)", "k * k.x + k.yzwx"), float_level::specials);
    auto const d = counted_dxil(specials.dxil);
    CHECK(d.fast == 0);
    CHECK(d.reciprocal_only > 0);
    CHECK(d.strict == counted_dxil(compiled(program_of(k_precise_helper, "", "scaled(a, b, c)", "a")).dxil).strict);
}

TEST("sgl emit - the HLSL texts still raise the whole entry point to its strictest function's @float (EMIT-185)")
{
    auto const source = program_of(k_precise_helper, "", "scaled(a, b, c)", "k * k.x + k.yzwx");
    for (auto const t : {target::hlsl_dx12, target::hlsl_vulkan})
    {
        auto const text = sgl::compile_to_text({.source = source,
                                                .entry_point = "cs",
                                                .target = t,
                                                .device_features = sgl::check::feature_set(feature::float_specials),
                                                .native = native_route::text});
        REQUIRE(text.has_value()).dump("error", text.has_error() ? text.error() : cc::string());
        CHECK(text.value().float_guarantee == float_level::precise);
        CHECK(text.value().float_raised_by == "scaled");
    }
}

// ---- what levels differing within one entry point must not mix -----------------------------------------------------

namespace
{
/// The DXIL module of a container SGL wrote.
[[nodiscard]] babel::llvm37::module module_of(cc::span<std::byte const> dxil)
{
    auto const c = babel::dxil::read(dxil);
    REQUIRE(c.has_value());
    auto const* const part = c.value().part_named("DXIL");
    REQUIRE(part != nullptr);
    auto const p = babel::dxil::program_of(*part);
    REQUIRE(p.has_value());
    auto const bc = babel::llvm::read_bitstream(p.value().bitcode);
    REQUIRE(bc.has_value());
    auto m = babel::llvm37::read(bc.value());
    REQUIRE(m.has_value());
    return cc::move(m.value());
}
} // namespace

TEST("sgl emit - a .specials sum is not reassociated with a .fast one, which would hand its operand to a fast "
     "addition (CHK-435, chain_sums)")
{
    // `x + t` is the .specials function's own addition, `t = a + b` the entry point's: chain_sums must not reorder the
    // two into `(x + a) + b`, which makes `x`, that the .specials scope keeps an infinity or a NaN of, the operand of an
    // addition that may assume neither
    constexpr auto source = "binding work:\n"
                            "    floats: mut buffer[float]\n"
                            "    res: mut buffer[float]\n"
                            "\n"
                            "@float(.specials)\n"
                            "fun keep(x: float, y: float) -> float => x + y\n"
                            "\n"
                            "@compute(64) fun cs(@thread_id id: int3){work}:\n"
                            "    let x = work.floats[id.x]\n"
                            "    let a = work.floats[id.x + 1]\n"
                            "    let b = work.floats[id.x + 2]\n"
                            "    let t = a + b\n"
                            "    work.res[id.x] = keep(x, t)\n";
    auto const dxil = sgl::compile_to_text(
        {.source = source, .entry_point = "cs", .target = target::hlsl_dx12, .native = native_route::require});
    REQUIRE(dxil.has_value()).dump("error", dxil.has_error() ? dxil.error() : cc::string());
    auto const m = module_of(dxil.value().dxil);
    for (auto const& f : m.functions)
    {
        if (f.body < 0)
            continue;
        auto const& b = m.bodies[f.body];
        // the value of each buffer load, in the order the source reads them: x, a, b
        auto loads = cc::vector<u32>();
        auto x_value = 0xffffffffu;
        for (auto const& i : b.instructions)
        {
            if (i.code == babel::llvm37::inst_code::call && m.callee_name(b, i).contains("BufferLoad"))
                loads.push_back(i.result);
            if (i.code == babel::llvm37::inst_code::extract_value && !loads.empty()
                && m.operands_of(b, i)[0] == loads[0] && x_value == 0xffffffffu)
                x_value = i.result;
        }
        REQUIRE(x_value != 0xffffffffu);
        for (auto const& i : b.instructions)
        {
            if (i.code != babel::llvm37::inst_code::binop || (i.flags & k_unsafe_algebra) == 0)
                continue;
            for (auto const o : m.operands_of(b, i))
                CHECK(o != x_value).dump("note", "a .fast addition reads the .specials function's operand x");
        }
    }
}

TEST("sgl emit - a float compared with itself in .fast code warns, where a .specials function elsewhere in the "
     "entry point leaves it at .fast on SGL's DXIL (CHK-436)")
{
    // the comparison stands in no .specials function: SGL's DXIL writes it `fcmp fast une`, which a driver may fold
    constexpr auto source = "binding work:\n"
                            "    floats: mut buffer[float]\n"
                            "    res: mut buffer[float]\n"
                            "\n"
                            "@float(.specials)\n"
                            "fun keep(x: float, y: float) -> float => x + y\n"
                            "\n"
                            "@compute(64) fun cs(@thread_id id: int3){work}:\n"
                            "    let x = work.floats[id.x] * work.floats[id.x + 3]\n"
                            "    let a = work.floats[id.x + 1]\n"
                            "    work.res[id.x] = if x != x => 1.0 else keep(a, a)\n";
    auto const dxil = sgl::compile_to_text(
        {.source = source, .entry_point = "cs", .target = target::hlsl_dx12, .native = native_route::require});
    REQUIRE(dxil.has_value()).dump("error", dxil.has_error() ? dxil.error() : cc::string());
    auto warned = false;
    for (auto const& w : dxil.value().warnings)
        warned = warned || w.contains("nan-test-at-fast");
    CHECK(warned);
}

TEST("sgl emit - what legalization and lowering expand inside a .precise function stays precise in a .fast "
     "entry point (CHK-435)")
{
    // pow forms, normalize, mix, smoothstep, distance, length, dot, cross, fract, saturate, step, refract, a loop's
    // accumulator, a branch's values, divisions by constants and an int's conversion, all in the one precise function;
    // the entry point itself computes no float
    constexpr auto helpers
        = "@float(.precise)\n"
          "fun heavy(a: float4, b: float4, c: float4, n: int) -> float4:\n"
          "    let unit = normalize(a.xyz)\n"
          "    let p3 = pow(b, float4(3.0))\n"
          "    let ph = pow(b.x, 2.5)\n"
          "    let pn = pow(b.y, -2.0)\n"
          "    let l = mix(a, b, c.x)\n"
          "    let s = smoothstep(a, b, c)\n"
          "    let d = distance(a.xyz, b.xyz) + length(c.xyz) + dot(a, b)\n"
          "    let x = cross(a.xyz, b.xyz)\n"
          "    let f = fract(c) + saturate(a) + step(b, c)\n"
          "    let r = refract(unit as vec3, normalize(b.xyz) as vec3, 0.7) as float3\n"
          "    let mut acc = a\n"
          "    for i in 0 ..< n:\n"
          "        acc = acc * b + c\n"
          "    let q = if c.w > 0.5 => a / 3.0 + b / 4.0 else a * float(n) + b\n"
          "    let w = float4(x.x, x.y, x.z, ph) + float4(r.x, r.y, r.z, pn) + float4(unit.x, unit.y, unit.z, d)\n"
          "    return p3 + l + s + f + acc + q + w + inverse_sqrt(abs(a) + 1.0)\n";
    auto const source = cc::format("binding work:\n"
                                   "    floats: mut buffer[float4]\n"
                                   "    first: mut buffer[float4]\n"
                                   "\n"
                                   "{0}\n"
                                   "@compute(64) fun cs(@thread_id id: int3){{work}}:\n"
                                   "    let a = work.floats[id.x]\n"
                                   "    let b = work.floats[id.x + 1]\n"
                                   "    let c = work.floats[id.x + 2]\n"
                                   "    work.first[id.x] = heavy(a, b, c, id.y)\n",
                                   helpers);
    auto const both = compiled(source);
    auto const d = counted_dxil(both.dxil);
    CHECK(d.strict > 100);
    CHECK(d.fast == 0);
    CHECK(d.reciprocal_only == 0);
    auto const s = counted_spirv(both.spirv);
    CHECK(s.uncontracted > 50);
    CHECK(s.contracted == 0);
}
