#include "emit-test-support.hh"

#include <clean-core/string/format.hh>
#include <shaped-graphics-language/driver/compile_to_text.hh>

using namespace sgl_test;
using sgl::emit::target;

namespace
{
/// A pixel stage that writes each spelling of the vector vocabulary a target has its own way of writing.
constexpr cc::string_view k_vectors = "struct pixel_input:\n"
                                      "    @position position: hpos4\n"
                                      "    uv: float2\n"
                                      "\n"
                                      "@pixel struct target:\n"
                                      "    color: float4\n"
                                      "\n"
                                      "@pixel fun main_ps(p: pixel_input) -> target:\n"
                                      "    let v = p.uv\n"
                                      "    let w = fwidth(v)\n"
                                      "    let same = v == w\n"
                                      "    let apart = v != w\n"
                                      "    let each = equal(v, w)\n"
                                      "    let picked = select(v.x > 0.5, v, w)\n"
                                      "    let mixed = select(v > w, v, w)\n"
                                      "    let mid = float2(0.5)\n"
                                      "    let id = p.position.xy as int2\n"
                                      "    let masked = (id & 3) >> 1\n"
                                      "    let r = v % 0.5\n"
                                      "    let s = sign(id)\n"
                                      "    let tone = if v.x > 0.5 => sqrt(v.x) else v.y\n"
                                      "    let flag = if same or apart or any(each) => 1.0 else 0.0\n"
                                      "    return { color = float4(picked.x + mixed.y + mid.x + r.x + tone + flag, "
                                      "(masked.x + s.y) as float, 0.0, 1.0) }\n";

cc::string text_of(cc::string_view source, target t, isize entry = 0)
{
    auto const e = emit_source(source, entry, t);
    CHECK(sgl::emit::dump_errors(e) == "");
    return e.text;
}
} // namespace

TEST("sgl emit - a vector's == and != are the whole value on every target, and equal is per component")
{
    for (auto const t : {target::hlsl_dx12, target::hlsl_vulkan, target::wgsl, target::msl})
    {
        auto const text = text_of(k_vectors, t);
        CHECK(text.contains(" = all(v == w);\n")).dump("target", sgl::emit::to_string(t));
        // EMIT-186: HLSL's float `!=` is an ordered compare once DXC writes SPIR-V, so it is spelled through `==`
        auto const is_hlsl = t == target::hlsl_dx12 || t == target::hlsl_vulkan;
        CHECK(text.contains(is_hlsl ? " = any(!(v == w));\n" : " = any(v != w);\n"))
            .dump("target", sgl::emit::to_string(t))
            .dump("text", text);
        CHECK(text.contains(" = v == w;\n")).dump("target", sgl::emit::to_string(t));
        // EVAL-144: coarse, which HLSL's and WGSL's own `fwidth` leave to the implementation, and MSL's to the math mode
        auto const width = t == target::wgsl ? " = fwidthCoarse(v);\n" : " = sgl_fwidth_coarse(v);\n";
        CHECK(text.contains(width)).dump("target", sgl::emit::to_string(t));
        if (t == target::msl)
            CHECK(text.contains("    return quad_shuffle(x, 1) - quad_shuffle(x, 0);\n")).dump("text", text);
    }
}

TEST("sgl emit - select takes its condition first in HLSL, and last in WGSL and MSL")
{
    auto const hlsl = text_of(k_vectors, target::hlsl_dx12);
    CHECK(hlsl.contains("const float2 picked = select(v.x > 0.5, v, w);\n"));
    CHECK(hlsl.contains("const float2 mixed = select(v > w, v, w);\n"));
    auto const wgsl = text_of(k_vectors, target::wgsl);
    CHECK(wgsl.contains("let picked: vec2f = select(w, v, v.x > 0.5);\n"));
    CHECK(wgsl.contains("let mixed: vec2f = select(w, v, v > w);\n"));
    // MSL's select takes a bool beside scalars alone, so a bool beside vectors is spread
    auto const msl = text_of(k_vectors, target::msl);
    CHECK(msl.contains("const float2 picked = select(w, v, bool2(v.x > 0.5));\n"));
    CHECK(msl.contains("const float2 mixed = select(w, v, v > w);\n"));
}

TEST("sgl emit - select of scalars takes a bool condition on every target, as MSL's own does")
{
    constexpr auto scalars = "binding work:\n"
                             "    counts: mut buffer[uint]\n"
                             "\n"
                             "@compute(64) fun main_cs(@thread_id id: int3){work}:\n"
                             "    let k = work.counts[id.x]\n"
                             "    let c = k > 3u\n"
                             "    let f = select(c, 1.0, 2.0)\n"
                             "    work.counts[id.x] = select(c, k, 7u) + (f as uint)\n";
    CHECK(text_of(scalars, target::hlsl_dx12).contains("work_counts[id.x] = select(c, k, 7u) + uint(f);\n"));
    CHECK(text_of(scalars, target::hlsl_vulkan).contains("const float f = select(c, 1.0, 2.0);\n"));
    CHECK(text_of(scalars, target::wgsl).contains("work_counts[id.x] = select(7u, k, c) + u32(f);\n"));
    CHECK(text_of(scalars, target::msl).contains("work_counts[id.x] = select(7u, k, c) + uint(f);\n"));
    CHECK(text_of(scalars, target::msl).contains("const float f = select(2.0, 1.0, c);\n"));
}

TEST("sgl emit - a one-value constructor and a scalar beside a vector are each target's own")
{
    auto const hlsl = text_of(k_vectors, target::hlsl_dx12);
    // HLSL's constructor wants every component, so one value is a cast
    CHECK(hlsl.contains("const float2 mid = (float2)0.5;\n"));
    CHECK(hlsl.contains("const int2 masked = (id & 3) >> 1;\n"));
    // LEGAL-75 writes a float `%` out a lane at a time before any target sees it, the scalar read in each lane, and
    // only the lane read is left
    CHECK(hlsl.contains("const float lane = a_1 - b * trunc(a_1 / b);\n"));
    CHECK(hlsl.contains("const int2 s = sign(id);\n"));
    auto const wgsl = text_of(k_vectors, target::wgsl);
    CHECK(wgsl.contains(" = vec2f(0.5);\n"));
    // WGSL takes no scalar beside a vector for a bit operator or a shift
    CHECK(wgsl.contains("let masked: vec2i = (id & vec2i(3)) >> vec2u(vec2i(1));\n"));
    CHECK(wgsl.contains("let lane: f32 = a_1 - b * trunc(a_1 / b);\n"));
    auto const msl = text_of(k_vectors, target::msl);
    CHECK(msl.contains(" = float2(0.5);\n"));
    // MSL has no `%` of floats, and LEGAL-75 leaves none; it has no sign of an integer either
    CHECK(msl.contains("const float lane = a_1 - b * trunc(a_1 / b);\n"));
    CHECK(msl.contains("const int2 s = clamp(id, int2(-1), int2(1));\n"));
}

TEST("sgl emit - an if that is a value is a local each branch assigns, and only the taken branch runs")
{
    auto const hlsl = text_of(k_vectors, target::hlsl_dx12);
    // the result is the let's own local, named after it (LEGAL-60)
    CHECK(hlsl.contains("    float tone;\n"
                        "    if (v.x > 0.5)\n"
                        "    {\n"
                        "        tone = sqrt(v.x);\n"
                        "    }\n"
                        "    else\n"
                        "    {\n"
                        "        tone = v.y;\n"
                        "    }\n"));
    CHECK(!hlsl.contains("if_result"));
    auto const wgsl = text_of(k_vectors, target::wgsl);
    CHECK(wgsl.contains("    var tone: f32;\n"
                        "    if v.x > 0.5 {\n"
                        "        tone = sqrt(v.x);\n"
                        "    } else {\n"
                        "        tone = v.y;\n"
                        "    }\n"));
}

TEST("sgl emit - an if value on a constant is the taken branch's expression, with no local")
{
    // CHK-356
    constexpr auto source = "const sharpen = true\n"
                            "\n"
                            "struct pixel_input:\n"
                            "    @position position: hpos4\n"
                            "    uv: float2\n"
                            "\n"
                            "@pixel struct target:\n"
                            "    color: float4\n"
                            "\n"
                            "@pixel fun main_ps(p: pixel_input) -> target:\n"
                            "    let v = p.uv\n"
                            "    let tone = if sharpen => sqrt(v.x) else v.y\n"
                            "    let soft = if not sharpen => sqrt(v.y) else v.x * 0.5\n"
                            "    return { color = float4(tone, soft, 0.0, 1.0) }\n";
    for (auto const t : {target::hlsl_dx12, target::wgsl})
    {
        auto const text = text_of(source, t);
        CHECK(!text.contains("if_result")).dump("text", text);
        CHECK(text.contains(t == target::wgsl ? "let tone: f32 = sqrt(v.x);\n" : "const float tone = sqrt(v.x);\n"))
            .dump("text", text);
        CHECK(text.contains(t == target::wgsl ? "let soft: f32 = v.x * 0.5;\n" : "const float soft = v.x * 0.5;\n"))
            .dump("text", text);
    }
}

namespace
{
/// A function of the program that takes a texture, a sampler and an image, and one whose arrow body is a store.
constexpr cc::string_view k_resources
    = "binding post:\n"
      "    source: texture_2d[float4]\n"
      "    level: mut image_2d[.r32_float]\n"
      "    sampler bilinear:\n"
      "        filter = .linear\n"
      "\n"
      "fun fetch(t: texture_2d[float4], s: sampler, uv: float2) => t.sample(uv, s, level = 0.0)\n"
      "\n"
      "fun bump(img: mut image_2d[.r32_float], xy: int2, v: float) => img.store(xy, img.load(xy) + v)\n"
      "\n"
      "@compute(8, 8) fun main(@thread_id id: int3){post}:\n"
      "    let c = fetch(post.source, post.bilinear, (id.xy as float2) / 8.0)\n"
      "    bump(post.level, id.xy, c.x)\n";
} // namespace

TEST("sgl emit - a resource parameter is the member it was handed, written where the parameter is named")
{
    auto const hlsl = text_of(k_resources, target::hlsl_dx12);
    CHECK(hlsl.contains("post_source.SampleLevel(post_bilinear, "));
    // `v` is read once, so the argument stands there (EMIT-180), and `xy` twice, so it is bound once
    CHECK(hlsl.contains("post_level[xy] = post_level[xy] + c.x;\n"));
    auto const wgsl = text_of(k_resources, target::wgsl);
    CHECK(wgsl.contains("textureSampleLevel(post_source, post_bilinear, "));
    CHECK(wgsl.contains("textureStore(post_level, xy, vec4f(textureLoad(post_level, xy).x + c.x, 0.0, 0.0, 0.0));\n"));
}

namespace
{
/// Each `claim()` is an atomic increment reached through an inlined call, so the order of any two is visible.
constexpr cc::string_view k_claims = "binding work:\n"
                                     "    counts: mut buffer[atomic[uint]]\n"
                                     "    result: mut buffer[uint]\n"
                                     "\n"
                                     "fun claim(){work} -> uint => work.counts[0].add(1)\n"
                                     "\n"
                                     "@compute(64) fun picked(@thread_id id: int3){work}:\n"
                                     "    work.result[id.x] = select(claim() > 3, claim(), claim())\n"
                                     "\n"
                                     "@compute(64) fun apart(@thread_id id: int3){work}:\n"
                                     "    work.result[id.x] = claim() - claim()\n";
} // namespace

TEST("sgl emit - an effect inside an inlined call is bound in SGL's order where the target would reorder it")
{
    auto const wgsl = text_of(k_claims, target::wgsl);
    CHECK(wgsl.contains("    let cond: bool = atomicAdd(&work_counts[0], 1u) > 3u;\n"
                        "    let if_true: u32 = atomicAdd(&work_counts[0], 1u);\n"
                        "    let if_false: u32 = atomicAdd(&work_counts[0], 1u);\n"
                        "    work_result[id.x] = select(if_false, if_true, cond);\n"));
    auto const msl = text_of(k_claims, target::msl);
    CHECK(msl.contains(
        "    const bool cond = atomic_fetch_add_explicit(&work_counts[0], 1u, memory_order_relaxed) > 3u;\n"
        "    const uint if_true = atomic_fetch_add_explicit(&work_counts[0], 1u, memory_order_relaxed);\n"
        "    const uint if_false = atomic_fetch_add_explicit(&work_counts[0], 1u, memory_order_relaxed);\n"
        "    work_result[id.x] = select(if_false, if_true, cond);\n"));
    // MSL leaves the order of an operator's operands unspecified
    auto const apart = text_of(k_claims, target::msl, 1);
    CHECK(apart.contains("    const uint a = atomic_fetch_add_explicit(&work_counts[0], 1u, memory_order_relaxed);\n"
                         "    const uint b = atomic_fetch_add_explicit(&work_counts[0], 1u, memory_order_relaxed);\n"
                         "    work_result[id.x] = a - b;\n"));
}

TEST("sgl emit - a bare literal shifted in HLSL is written as the int it is, which DXC otherwise refuses")
{
    constexpr cc::string_view source
        = "struct pixel_input:\n"
          "    @position position: hpos4\n"
          "\n"
          "@pixel struct target:\n"
          "    color: float4\n"
          "\n"
          "@pixel fun main_ps(p: pixel_input) -> target:\n"
          "    let n = (p.position.x as int) & 7\n"
          "    let top = (1 << n) - 1\n"
          "    let mut bottom = -1 << n\n"
          "    @unroll\n"
          "    for lowest in -2147483647 - 1 ..< -2147483647:\n"
          "        bottom += lowest << n\n"
          "    let unsigned_top = 1u << (n as uint)\n"
          "    return { color = float4(top as float, unsigned_top as float, bottom as float, 1.0) }\n";
    auto const hlsl = text_of(source, target::hlsl_dx12);
    CHECK(hlsl.contains("int(1) << n")).dump("hlsl", hlsl);
    // a negative literal is as ambiguous to DXC, and so is the lowest int, which no literal spells alone
    CHECK(hlsl.contains("int(-1) << n")).dump("hlsl", hlsl);
    CHECK(hlsl.contains("int((-2147483647 - 1)) << n")).dump("hlsl", hlsl);
    // An unsigned literal says its type already.
    CHECK(hlsl.contains("1u << ")).dump("hlsl", hlsl);
    // The other targets type a literal by its context, and are left alone.
    CHECK(text_of(source, target::wgsl).contains("int(1)") == false);
}

TEST("sgl emit - mix of vectors takes a vector t on every target, which HLSL calls lerp")
{
    constexpr auto blended = "struct pixel_input:\n"
                             "    @position position: hpos4\n"
                             "    uv: float3\n"
                             "\n"
                             "@pixel struct target:\n"
                             "    color: float4\n"
                             "\n"
                             "@pixel fun main_ps(p: pixel_input) -> target:\n"
                             "    let m = mix(p.uv, float3(1.0), p.uv)\n"
                             "    return { color = float4(..m, 1.0) }\n";
    CHECK(text_of(blended, target::hlsl_dx12).contains("const float3 m = lerp(p.uv, (float3)1.0, p.uv);\n"));
    CHECK(text_of(blended, target::hlsl_vulkan).contains("const float3 m = lerp(p.uv, (float3)1.0, p.uv);\n"));
    CHECK(text_of(blended, target::wgsl).contains("let m: vec3f = mix(p.uv, vec3f(1.0), p.uv);\n"));
    CHECK(text_of(blended, target::msl).contains("const float3 m = mix(p.uv, float3(1.0), p.uv);\n"));
}

TEST("sgl emit - is_nan and is_inf are a test of the bits on every target")
{
    constexpr cc::string_view source
        = "struct pixel_input:\n"
          "    @position position: hpos4\n"
          "\n"
          "@pixel struct target:\n"
          "    color: float4\n"
          "\n"
          "@pixel fun main_ps(p: pixel_input) -> target:\n"
          "    let v = float3(p.position.x, p.position.y, p.position.z)\n"
          "    let nan = is_nan(p.position.x)\n"
          "    let inf = any(is_inf(v))\n"
          "    return { color = float4(select(nan, 1.0, 0.0), select(inf, 1.0, 0.0), 0.0, 1.0) }\n";
    // Vulkan may assume no NaN arises unless the module says otherwise, which DXC's SPIR-V does not, so dx12 and vulkan
    // share one text that never hands `isnan` the value.
    for (auto const t : {target::hlsl_dx12, target::hlsl_vulkan})
    {
        auto const hlsl = text_of(source, t);
        CHECK(hlsl.contains("((asuint(p.position.x) & 0x7fffffffu) > 0x7f800000u)")).dump("hlsl", hlsl);
        CHECK(hlsl.contains("((asuint(v) & 0x7fffffffu) == 0x7f800000u)")).dump("hlsl", hlsl);
        // HLSL's vector constructors take one value per element, so a one-value splat would not compile.
        CHECK(!hlsl.contains("uint3(0x")).dump("hlsl", hlsl);
        CHECK(!hlsl.contains("isnan(")).dump("hlsl", hlsl);
        CHECK(!hlsl.contains("isinf(")).dump("hlsl", hlsl);
    }

    // Both may assume no NaN arises, so neither is handed the value to test.
    auto const wgsl = text_of(source, target::wgsl);
    CHECK(wgsl.contains("bitcast<u32>(")).dump("wgsl", wgsl);
    CHECK(wgsl.contains("bitcast<vec3<u32>>(")).dump("wgsl", wgsl);
    CHECK(!wgsl.contains("isNan")).dump("wgsl", wgsl);
    auto const msl = text_of(source, target::msl);
    CHECK(msl.contains("as_type<uint>(")).dump("msl", msl);
    CHECK(msl.contains("as_type<uint3>(")).dump("msl", msl);
    CHECK(!msl.contains("isnan(")).dump("msl", msl);
}

TEST("sgl emit - a plain vector and a strong one convert both ways with as, and neither writes anything (CHK-412)")
{
    // the same program with and without the round trips, which must come out byte for byte alike
    auto const program = [](cc::string_view direction, cc::string_view place, cc::string_view clip)
    {
        return cc::format("binding work:\n"
                          "    values: mut buffer[float4]\n"
                          "\n"
                          "@compute(64) fun run(@thread_id id: int3){{work}}:\n"
                          "    let v = work.values[id.x]\n"
                          "    let d = {}\n"
                          "    let p = {}\n"
                          "    work.values[id.x] = float4(d.x + p.y, d.z, p.x, 1.0) + ({})\n",
                          direction, place, clip);
    };
    auto const converted = program("(v.xyz as vec3) as float3", "(v.yzw as pos3) as float3", "(v as hpos4) as float4");
    auto const plain = program("v.xyz", "v.yzw", "v");

    for (auto const t : {target::hlsl_dx12, target::hlsl_vulkan, target::wgsl, target::msl})
        CHECK(text_of(converted, t) == text_of(plain, t)).dump("target", sgl::emit::to_string(t));

    auto const native = [](cc::string_view source)
    {
        return sgl::compile_to_text({.source = source,
                                     .entry_point = "run",
                                     .target = target::hlsl_vulkan,
                                     .native = sgl::emit::native_route::require});
    };
    auto const a = native(converted);
    auto const b = native(plain);
    REQUIRE(a.has_value());
    REQUIRE(b.has_value());
    auto const& with = a.value().spirv;
    auto const& without = b.value().spirv;
    REQUIRE(with.size() == without.size());
    for (auto i = isize(0); i < with.size(); ++i)
        CHECK(with[i] == without[i]).context(cc::format("word {}", i));
}
