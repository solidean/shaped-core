#include <clean-core/string/format.hh>
#include <nexus/test.hh>
#include <shaped-graphics-language/driver/compile_to_text.hh>
#include <shaped-shader-compiler-dxc/compiler.hh>

using namespace cc::primitive_defines;

// EMIT-296: an `if` with no `else` whose one effect is a `discard` is DXIL's `dx.op.discard(i32 82, i1 %c)` with no
// branch around it, on both of D3D12's routes, as DXC compiles HLSL's `clip`, where nothing costly may follow it.
// Where a sample, a buffer's read, an atomic or a loop may, it stays a branch around `dx.op.discard(i32 82, i1 true)`.
// SGL's own DXIL decides in `flatten_branches`; SGL's text for dx12 writes `clip(c ? -1.0 : 1.0);`, which DXC folds.
// Which pixels it keeps is sg's differential corpus, discard.sgl, on every route.

namespace
{
constexpr cc::string_view k_discards
    = "struct varyings:\n"
      "    @position position: hpos4\n"
      "    uv: float2\n"
      "\n"
      "binding pass:\n"
      "    cutoff: float\n"
      "    edge: float\n"
      "    fade: float\n"
      "    layers: int\n"
      "    lost: mut buffer[atomic[uint]]\n"
      "    weights: buffer[float]\n"
      "    albedo: texture_2d[float4]\n"
      "    normals: texture_2d[float4]\n"
      "    dither: texture_2d[float4]\n"
      "    sampler linear:\n"
      "        filter = .linear\n"
      "\n"
      "@pixel fun shadow_ps(p: varyings){pass}:\n"
      "    let c = pass.albedo.sample(p.uv, pass.linear)\n"
      "    if c.w < pass.cutoff => discard\n"
      "\n"
      "@pixel fun cutout_ps(p: varyings){pass} -> float4:\n"
      "    let c = pass.albedo.sample(p.uv, pass.linear)\n"
      "    if c.w < pass.cutoff => discard\n"
      "    return c\n"
      "\n"
      "@pixel fun compound_ps(p: varyings){pass} -> float4:\n"
      "    let c = pass.albedo.sample(p.uv, pass.linear)\n"
      "    let edge = pass.edge\n"
      "    if c.w < pass.cutoff or p.uv.x > edge => discard\n"
      "    return c\n"
      "\n"
      "@pixel fun shaded_ps(p: varyings){pass} -> float4:\n"
      "    let c = pass.albedo.sample(p.uv, pass.linear)\n"
      "    if c.w < pass.cutoff => discard\n"
      "    let lit = c.xyz * (0.25 + 0.75 * saturate(p.uv.y * pass.edge))\n"
      "    return float4(lit.x, lit.y, lit.z, ddx(p.uv.x))\n"
      "\n"
      "@pixel fun nested_ps(p: varyings){pass} -> float4:\n"
      "    let cutoff = pass.cutoff\n"
      "    let mut total = float4(0.0)\n"
      "    for i in 0 ..< 4:\n"
      "        let c = pass.albedo.sample(p.uv + float2((i as float) * 0.1, 0.0), pass.linear)\n"
      "        if p.uv.y > 0.5:\n"
      "            if c.w < cutoff => discard\n"
      "        total += c\n"
      "    return total\n"
      "\n"
      "@pixel fun looped_ps(p: varyings){pass} -> float4:\n"
      "    let c = pass.albedo.sample(p.uv, pass.linear)\n"
      "    if c.w < pass.cutoff => discard\n"
      "    let mut total = c\n"
      "    for i in 0 ..< pass.layers:\n"
      "        total = total * 0.5 + float4(p.uv.x)\n"
      "    return total\n"
      "\n"
      "@pixel fun derivative_ps(p: varyings){pass} -> float4:\n"
      "    let c = pass.albedo.sample(p.uv, pass.linear)\n"
      "    if c.w < pass.cutoff => discard\n"
      "    return float4(ddx(p.uv.x), ddy(p.uv.y), 0.0, 1.0) + pass.albedo.sample(p.uv * 2.0, pass.linear)\n"
      "\n"
      "@pixel fun weighted_ps(p: varyings){pass} -> float4:\n"
      "    let c = pass.albedo.sample(p.uv, pass.linear)\n"
      "    if c.w < pass.cutoff => discard\n"
      "    return c * pass.weights[(p.position.x as int) & 7]\n"
      "\n"
      "@pixel fun materials_ps(p: varyings){pass} -> float4:\n"
      "    let a = pass.albedo.sample(p.uv, pass.linear)\n"
      "    if a.w < pass.cutoff => discard\n"
      "    let n = pass.normals.sample(p.uv, pass.linear)\n"
      "    return a * n.z\n"
      "\n"
      "@pixel fun gbuffer_ps(p: varyings){pass} -> float4:\n"
      "    let a = pass.albedo.sample(p.uv, pass.linear)\n"
      "    let n = pass.normals.sample(p.uv, pass.linear)\n"
      "    if a.w < pass.cutoff => discard\n"
      "    let fading = pass.dither.sample(p.position.xy / 4.0, pass.linear, bias = -7.0).x\n"
      "    if fading < pass.fade => discard\n"
      "    let stipple = pass.dither.sample(p.position.xy / 4.0 + float2(0.5, 0.25), pass.linear, bias = -7.0).x\n"
      "    if stipple < pass.edge => discard\n"
      "    return float4(a.x * n.z, a.y * n.z, a.z, 1.0)\n"
      "\n"
      "@pixel fun else_ps(p: varyings){pass} -> float4:\n"
      "    let c = pass.albedo.sample(p.uv, pass.linear)\n"
      "    let mut o = c\n"
      "    if c.w < pass.cutoff:\n"
      "        discard\n"
      "    else:\n"
      "        o = c * 2.0\n"
      "    return o\n"
      "\n"
      "@pixel fun counted_ps(p: varyings){pass} -> float4:\n"
      "    let c = pass.albedo.sample(p.uv, pass.linear)\n"
      "    if c.w < pass.cutoff:\n"
      "        pass.lost[0].add(1u)\n"
      "        discard\n"
      "    return c\n";

/// Each entry point of `k_discards`, and how many of its discards both routes write with the condition and no branch,
/// and how many behind a branch.
struct discard_entry
{
    cc::string_view name;
    isize flat = 1;
    isize branched = 0;
};
constexpr discard_entry k_entries[] = {
    // the nature shadow pass's shape: nothing after the cut
    {"shadow_ps"},
    // the result, arithmetic, a constant, an `or` and a derivative are not costly
    {"cutout_ps"},
    {"compound_ps"},
    {"shaded_ps"},
    // a loop around the discard, or after it, is
    {"nested_ps", 0, 1},
    {"looped_ps", 0, 1},
    // and so are a sample and a buffer's read
    {"derivative_ps", 0, 1},
    {"weighted_ps", 0, 1},
    // an alpha cut, then the material's taps
    {"materials_ps", 0, 1},
    // the nature gbuffer stage's shape: its taps first, a dither tap after each of the first two cuts, then nothing
    {"gbuffer_ps", 1, 2},
    // an `else` with work of its own keeps its branch
    {"else_ps", 0, 1},
    // and so does an arm with an effect of its own beside the discard
    {"counted_ps", 0, 1},
};

[[nodiscard]] isize occurrences(cc::string_view text, cc::string_view part)
{
    auto count = isize(0);
    for (auto at = text.find(part); at >= 0; at = text.find(part, at + part.size()))
        ++count;
    return count;
}

/// The discards of a condition in `disassembly`.
[[nodiscard]] isize flat_discards(cc::string_view disassembly)
{
    return occurrences(disassembly, "call void @dx.op.discard(i32 82, i1 %");
}

/// The discards of `true` in `disassembly`, which a branch guards.
[[nodiscard]] isize branched_discards(cc::string_view disassembly)
{
    return occurrences(disassembly, "call void @dx.op.discard(i32 82, i1 true)");
}

/// The number of conditional branches of `disassembly`.
[[nodiscard]] isize branches(cc::string_view disassembly)
{
    return occurrences(disassembly, "  br i1 ");
}
} // namespace

TEST("slib - a discard an if alone guards is DXIL's discard of the condition with no branch where nothing costly "
     "follows it, on both dx12 routes (EMIT-296)")
{
    auto compiler = ssc::dxc::compiler::create();
    if (compiler.has_error())
        SKIP("no DXC");
    for (auto const& entry : k_entries)
    {
        auto const native = sgl::compile_to_text({.source = k_discards,
                                                  .entry_point = entry.name,
                                                  .target = sgl::emit::target::hlsl_dx12,
                                                  .native = sgl::emit::native_route::require});
        REQUIRE(native.has_value()).dump("entry", entry.name).dump("error", native.has_error() ? native.error() : "");
        REQUIRE(!native.value().dxil.empty());
        auto const refused = compiler.value().validate(native.value().dxil);
        CHECK(!refused.has_value()).dump("entry", entry.name).dump("validator", refused.value_or(cc::string()));
        auto const ours = compiler.value().disassemble(native.value().dxil);
        REQUIRE(ours.has_value());
        CHECK(flat_discards(ours.value()) == entry.flat).dump("entry", entry.name).dump("ours", ours.value());
        CHECK(branched_discards(ours.value()) == entry.branched).dump("entry", entry.name).dump("ours", ours.value());
        // a flat discard leaves no branch of its own
        if (entry.branched == 0)
            CHECK(branches(ours.value()) == 0).dump("entry", entry.name).dump("ours", ours.value());

        // SGL's text for dx12 says `clip` where its DXIL is flat, which DXC compiles to the same flat discard
        auto const text = sgl::compile_to_text({.source = k_discards,
                                                .entry_point = entry.name,
                                                .target = sgl::emit::target::hlsl_dx12,
                                                .native = sgl::emit::native_route::text});
        REQUIRE(text.has_value()).dump("entry", entry.name).dump("error", text.has_error() ? text.error() : "");
        CHECK(occurrences(text.value().text, "clip(") == entry.flat).dump("entry", entry.name).dump("text", text.value().text);
        CHECK(occurrences(text.value().text, "discard;") == entry.branched)
            .dump("entry", entry.name)
            .dump("text", text.value().text);
#ifdef CC_OS_WINDOWS // DXC compiles DXIL only on Windows, where its reflection is
        auto const built = compiler.value().compile({.source = text.value().text,
                                                     .entry_point = text.value().entry_point,
                                                     .stage = sg::shader_stage::fragment,
                                                     .model = ssc::dxc::shader_model::sm_6_6});
        REQUIRE(built.has_value())
            .dump("entry", entry.name)
            .dump("dxc", built.has_error() ? built.error().to_string() : cc::string());
        auto const theirs = compiler.value().disassemble(built.value().bytecode);
        REQUIRE(theirs.has_value());
        CHECK(flat_discards(theirs.value()) == entry.flat)
            .dump("entry", entry.name)
            .dump("text", text.value().text)
            .dump("theirs", theirs.value());
        CHECK(branched_discards(theirs.value()) == entry.branched)
            .dump("entry", entry.name)
            .dump("text", text.value().text)
            .dump("theirs", theirs.value());
#endif

        // vulkan's text keeps the `if`: DXC's SPIR-V keeps a branch either way
        auto const vulkan = sgl::compile_to_text({.source = k_discards,
                                                  .entry_point = entry.name,
                                                  .target = sgl::emit::target::hlsl_vulkan,
                                                  .native = sgl::emit::native_route::text});
        REQUIRE(vulkan.has_value()).dump("entry", entry.name);
        CHECK(!vulkan.value().text.contains("clip(")).dump("entry", entry.name).dump("text", vulkan.value().text);
        CHECK(vulkan.value().text.contains("discard;")).dump("entry", entry.name).dump("text", vulkan.value().text);
    }
}

TEST("slib - SGL's own SPIR-V keeps every discard behind its branch, as a demote, whatever follows it (EMIT-296)")
{
    for (auto const& entry : k_entries)
    {
        auto const native = sgl::compile_to_text({.source = k_discards,
                                                  .entry_point = entry.name,
                                                  .target = sgl::emit::target::hlsl_vulkan,
                                                  .native = sgl::emit::native_route::require});
        REQUIRE(native.has_value()).dump("entry", entry.name).dump("error", native.has_error() ? native.error() : "");
        auto const words = cc::span<u32 const>(native.value().spirv);
        REQUIRE(words.size() > 5);
        auto demotes = isize(0);
        auto conditionals = isize(0);
        for (auto at = isize(5); at < words.size(); at += isize(words[at] >> 16))
        {
            auto const opcode = words[at] & 0xffffu;
            demotes += opcode == 5380 ? 1 : 0;     // OpDemoteToHelperInvocation
            conditionals += opcode == 250 ? 1 : 0; // OpBranchConditional
        }
        CHECK(demotes == entry.flat + entry.branched).dump("entry", entry.name);
        CHECK(conditionals >= entry.flat + entry.branched).dump("entry", entry.name);
    }
}

TEST("slib - a discard in each copy @unroll(n) makes keeps its branch, since a loop holds it (EMIT-296, CHK-578)")
{
    // n + 1 copies of the body, each a discard an if alone guards, each in a loop
    constexpr cc::string_view k_unrolled
        = "struct varyings:\n"
          "    @position position: hpos4\n"
          "    uv: float2\n"
          "\n"
          "binding pass:\n"
          "    cutoff: float\n"
          "    layers: int\n"
          "    albedo: texture_2d[float4]\n"
          "    sampler linear:\n"
          "        filter = .linear\n"
          "\n"
          "@pixel fun layered_ps(p: varyings){pass} -> float4:\n"
          "    let mut total = float4(0.0)\n"
          "    @unroll(2)\n"
          "    for i in 0 ..< pass.layers:\n"
          "        let c = pass.albedo.sample(p.uv + float2((i as float) * 0.1, 0.0), pass.linear)\n"
          "        if c.w < pass.cutoff => discard\n"
          "        total += c\n"
          "    return total\n";
    auto compiler = ssc::dxc::compiler::create();
    if (compiler.has_error())
        SKIP("no DXC");
    auto const native = sgl::compile_to_text({.source = k_unrolled,
                                              .entry_point = "layered_ps",
                                              .target = sgl::emit::target::hlsl_dx12,
                                              .native = sgl::emit::native_route::require});
    REQUIRE(native.has_value()).dump("error", native.has_error() ? native.error() : "");
    REQUIRE(!native.value().dxil.empty());
    auto const refused = compiler.value().validate(native.value().dxil);
    CHECK(!refused.has_value()).dump("validator", refused.value_or(cc::string()));
    auto const ours = compiler.value().disassemble(native.value().dxil);
    REQUIRE(ours.has_value());
    CHECK(flat_discards(ours.value()) == 0).dump("ours", ours.value());
    CHECK(branched_discards(ours.value()) == 3).dump("ours", ours.value());

    auto const text = sgl::compile_to_text({.source = k_unrolled,
                                            .entry_point = "layered_ps",
                                            .target = sgl::emit::target::hlsl_dx12,
                                            .native = sgl::emit::native_route::text});
    REQUIRE(text.has_value()).dump("error", text.has_error() ? text.error() : "");
    CHECK(occurrences(text.value().text, "clip(") == 0).dump("text", text.value().text);
    CHECK(occurrences(text.value().text, "discard;") == 3).dump("text", text.value().text);
#ifdef CC_OS_WINDOWS
    auto const built = compiler.value().compile({.source = text.value().text,
                                                 .entry_point = text.value().entry_point,
                                                 .stage = sg::shader_stage::fragment,
                                                 .model = ssc::dxc::shader_model::sm_6_6});
    REQUIRE(built.has_value()).dump("dxc", built.has_error() ? built.error().to_string() : cc::string());
    auto const theirs = compiler.value().disassemble(built.value().bytecode);
    REQUIRE(theirs.has_value());
    CHECK(flat_discards(theirs.value()) == 0).dump("text", text.value().text).dump("theirs", theirs.value());
#endif
}

namespace
{
constexpr cc::string_view k_shapes
    = "require subgroups\n"
      "\n"
      "struct varyings:\n"
      "    @position position: hpos4\n"
      "    uv: float2\n"
      "\n"
      "binding pass:\n"
      "    cutoff: float\n"
      "    layers: int\n"
      "    planes: float4[4]\n"
      "    weights: buffer[float]\n"
      "    raw: bytes\n"
      "    albedo: texture_2d[float4]\n"
      "    normals: texture_2d[float4]\n"
      "    sampler linear:\n"
      "        filter = .linear\n"
      "\n"
      "fun cut(a: float, t: float):\n"
      "    if a < t => discard\n"
      "\n"
      "fun cut_or_keep(a: float, t: float) -> float:\n"
      "    if a > 0.9:\n"
      "        return a\n"
      "    if a < t => discard\n"
      "    return a * 0.5\n"
      "\n"
      "@pixel fun switch_after_ps(p: varyings){pass} -> float4:\n"
      "    let c = pass.albedo.sample(p.uv, pass.linear)\n"
      "    let mut o = c\n"
      "    case (p.position.x as int) & 3:\n"
      "        0 =>:\n"
      "            if c.w < pass.cutoff => discard\n"
      "        1 =>:\n"
      "            o = c * 2.0\n"
      "        _ =>:\n"
      "            o = c * 0.5\n"
      "    return o\n"
      "\n"
      "@pixel fun switch_sample_ps(p: varyings){pass} -> float4:\n"
      "    let c = pass.albedo.sample(p.uv, pass.linear)\n"
      "    let mut o = c\n"
      "    case (p.position.x as int) & 3:\n"
      "        0 =>:\n"
      "            if c.w < pass.cutoff => discard\n"
      "        1 =>:\n"
      "            o = c * 2.0\n"
      "        _ =>:\n"
      "            o = pass.normals.sample(p.uv, pass.linear, level = 0.0)\n"
      "    return o\n"
      "\n"
      "@pixel fun switch_then_sample_ps(p: varyings){pass} -> float4:\n"
      "    let c = pass.albedo.sample(p.uv, pass.linear)\n"
      "    let mut o = c\n"
      "    case (p.position.x as int) & 3:\n"
      "        0 =>:\n"
      "            if c.w < pass.cutoff => discard\n"
      "        _ =>:\n"
      "            o = c * 0.5\n"
      "    return o * pass.normals.sample(p.uv, pass.linear)\n"
      "\n"
      "@pixel fun returned_ps(p: varyings){pass} -> float4:\n"
      "    let c = pass.albedo.sample(p.uv, pass.linear)\n"
      "    if p.uv.y > 0.5:\n"
      "        if c.w < pass.cutoff => discard\n"
      "        return c\n"
      "    return c * pass.normals.sample(p.uv, pass.linear, level = 0.0)\n"
      "\n"
      "@pixel fun helper_ps(p: varyings){pass} -> float4:\n"
      "    let c = pass.albedo.sample(p.uv, pass.linear)\n"
      "    cut(c.w, pass.cutoff)\n"
      "    return c\n"
      "\n"
      "@pixel fun helper_sample_ps(p: varyings){pass} -> float4:\n"
      "    let c = pass.albedo.sample(p.uv, pass.linear)\n"
      "    cut(c.w, pass.cutoff)\n"
      "    return c * pass.normals.sample(p.uv, pass.linear)\n"
      "\n"
      "@pixel fun helper_returns_ps(p: varyings){pass} -> float4:\n"
      "    let c = pass.albedo.sample(p.uv, pass.linear)\n"
      "    return c * cut_or_keep(c.w, pass.cutoff)\n"
      "\n"
      "@pixel fun loop_before_ps(p: varyings){pass} -> float4:\n"
      "    let mut total = float4(0.0)\n"
      "    for i in 0 ..< pass.layers:\n"
      "        total += pass.albedo.sample(p.uv + float2((i as float) * 0.1, 0.0), pass.linear)\n"
      "    if total.w < pass.cutoff => discard\n"
      "    return total\n"
      "\n"
      "@pixel fun continue_before_ps(p: varyings){pass} -> float4:\n"
      "    let mut total = float4(0.0)\n"
      "    for i in 0 ..< pass.layers:\n"
      "        if i == 1 => continue\n"
      "        total += pass.albedo.sample(p.uv + float2((i as float) * 0.1, 0.0), pass.linear)\n"
      "    if total.w < pass.cutoff => discard\n"
      "    return total\n"
      "\n"
      "@pixel fun nested_loops_after_ps(p: varyings){pass} -> float4:\n"
      "    let c = pass.albedo.sample(p.uv, pass.linear)\n"
      "    if c.w < pass.cutoff => discard\n"
      "    let mut total = c\n"
      "    for i in 0 ..< pass.layers:\n"
      "        for j in 0 ..< pass.layers:\n"
      "            total = total * 0.5 + float4(p.uv.x)\n"
      "    return total\n"
      "\n"
      "@pixel fun broken_loop_ps(p: varyings){pass} -> float4:\n"
      "    let c = pass.albedo.sample(p.uv, pass.linear)\n"
      "    loop:\n"
      "        if c.w < pass.cutoff => discard\n"
      "        break\n"
      "    return c\n"
      "\n"
      "@pixel fun one_trip_ps(p: varyings){pass} -> float4:\n"
      "    let c = pass.albedo.sample(p.uv, pass.linear)\n"
      "    if c.w < pass.cutoff => discard\n"
      "    let mut total = c\n"
      "    for i in 0 ..< 1:\n"
      "        total = total * 0.5 + float4(p.uv.x)\n"
      "    return total\n"
      "\n"
      "@pixel fun unused_sample_ps(p: varyings){pass} -> float4:\n"
      "    let c = pass.albedo.sample(p.uv, pass.linear)\n"
      "    if c.w < pass.cutoff => discard\n"
      "    let unused = pass.normals.sample(p.uv, pass.linear)\n"
      "    return c\n"
      "\n"
      "@pixel fun read_before_ps(p: varyings){pass} -> float4:\n"
      "    let c = pass.albedo.sample(p.uv, pass.linear)\n"
      "    let w = pass.weights[(p.position.x as int) & 7]\n"
      "    let n = pass.normals.sample(p.uv, pass.linear)\n"
      "    if c.w < pass.cutoff => discard\n"
      "    return c * w + n\n"
      "\n"
      "@pixel fun bytes_after_ps(p: varyings){pass} -> float4:\n"
      "    let c = pass.albedo.sample(p.uv, pass.linear)\n"
      "    if c.w < pass.cutoff => discard\n"
      "    return c * reinterpret_as_float(pass.raw.load(((p.position.x as uint) & 7u) * 4u))\n"
      "\n"
      "@pixel fun fetch_after_ps(p: varyings){pass} -> float4:\n"
      "    let c = pass.albedo.sample(p.uv, pass.linear)\n"
      "    if c.w < pass.cutoff => discard\n"
      "    return c * pass.normals.load(int2(p.position.xy), 0)\n"
      "\n"
      "@pixel fun size_after_ps(p: varyings){pass} -> float4:\n"
      "    let c = pass.albedo.sample(p.uv, pass.linear)\n"
      "    if c.w < pass.cutoff => discard\n"
      "    return c * (pass.normals.size(0).x as float)\n"
      "\n"
      "@pixel fun indexed_constant_ps(p: varyings){pass} -> float4:\n"
      "    let c = pass.albedo.sample(p.uv, pass.linear)\n"
      "    if c.w < pass.cutoff => discard\n"
      "    return c * pass.planes[(p.position.x as int) & 3]\n"
      "\n"
      "@pixel fun subgroup_after_ps(p: varyings){pass} -> float4:\n"
      "    let c = pass.albedo.sample(p.uv, pass.linear)\n"
      "    if c.w < pass.cutoff => discard\n"
      "    return c * subgroup_add(c.x)\n"
      "\n"
      "@pixel fun else_arm_ps(p: varyings){pass} -> float4:\n"
      "    let c = pass.albedo.sample(p.uv, pass.linear)\n"
      "    let mut o = c\n"
      "    if p.uv.y > 0.5:\n"
      "        o = c * 2.0\n"
      "    else:\n"
      "        if c.w < pass.cutoff => discard\n"
      "    return o\n"
      "\n"
      "@pixel fun two_cuts_ps(p: varyings){pass} -> float4:\n"
      "    let c = pass.albedo.sample(p.uv, pass.linear)\n"
      "    if c.w < pass.cutoff => discard\n"
      "    if c.x > 0.9 => discard\n"
      "    return c\n"
      "\n"
      "@pixel fun stored_index_ps(p: varyings){pass} -> float4:\n"
      "    let c = pass.albedo.sample(p.uv, pass.linear)\n"
      "    if c.w < pass.cutoff => discard\n"
      "    @indexed(.memory) let mut values = [c.x, c.y, c.z, c.w]\n"
      "    values[(pass.weights[0] as int) & 3] = 1.0\n"
      "    return float4(values[0], values[1], values[2], values[3])\n"
      "\n"
      "@pixel fun while_once_ps(p: varyings){pass} -> float4:\n"
      "    let c = pass.albedo.sample(p.uv, pass.linear)\n"
      "    while c.y > 0.5:\n"
      "        if c.w < pass.cutoff => discard\n"
      "        break\n"
      "    return c\n"
      "\n"
      "@pixel fun for_once_ps(p: varyings){pass} -> float4:\n"
      "    let c = pass.albedo.sample(p.uv, pass.linear)\n"
      "    for i in 0 ..< pass.layers:\n"
      "        if c.w < (i as float) * pass.cutoff => discard\n"
      "        break\n"
      "    return c\n"
      "\n"
      "@pixel fun loop_returns_ps(p: varyings){pass} -> float4:\n"
      "    let c = pass.albedo.sample(p.uv, pass.linear)\n"
      "    while c.y > 0.5:\n"
      "        if c.w < pass.cutoff => discard\n"
      "        return c * 2.0\n"
      "    return c * pass.normals.sample(p.uv, pass.linear, level = 0.0)\n"
      "\n"
      "@pixel fun loop_continued_ps(p: varyings){pass} -> float4:\n"
      "    let c = pass.albedo.sample(p.uv, pass.linear)\n"
      "    let mut i = 0\n"
      "    loop:\n"
      "        i += 1\n"
      "        if c.w < pass.cutoff => discard\n"
      "        if i < pass.layers => continue\n"
      "        break\n"
      "    return c\n"
      "\n"
      "@pixel fun after_lost_ps(p: varyings){pass} -> float4:\n"
      "    let c = pass.albedo.sample(p.uv, pass.linear)\n"
      "    if c.w < pass.cutoff => discard\n"
      "    if c.x > 0.5:\n"
      "        discard\n"
      "        return c * pass.normals.sample(p.uv, pass.linear, level = 0.0)\n"
      "    return c\n";

constexpr discard_entry k_shape_entries[] = {
    // a `case`: what follows the `case` decides, not an arm the discard is not in
    {"switch_after_ps"},
    {"switch_sample_ps"},
    {"switch_then_sample_ps", 0, 1},
    // what only a path past a `return` reaches is not after the discard
    {"returned_ps"},
    // a helper's discard, inlined, by what follows the call
    {"helper_ps"},
    {"helper_sample_ps", 0, 1},
    {"helper_returns_ps"},
    // a loop before the discard, a `continue` in it too, is not after it; loops after it are
    {"loop_before_ps"},
    {"continue_before_ps"},
    {"nested_loops_after_ps", 0, 1},
    // a loop after it whose count is one is still a loop
    {"one_trip_ps", 0, 1},
    // a sample whose value goes unused
    {"unused_sample_ps"},
    // reads ahead of the discard, whose values are used after it
    {"read_before_ps"},
    // a load of bytes and a texel's fetch are costly; a texture's size and a constant array's element are not
    {"bytes_after_ps", 0, 1},
    {"fetch_after_ps", 0, 1},
    {"size_after_ps"},
    {"indexed_constant_ps"},
    // nor is a subgroup operation
    {"subgroup_after_ps"},
    // a discard alone in an `else`
    {"else_arm_ps"},
    {"two_cuts_ps", 2, 0},
    // a buffer's read in the index of a store
    {"stored_index_ps", 0, 1},
    // a loop around it whose body ends in a `break` runs once, and is no loop; one a `continue` repeats is
    {"broken_loop_ps"},
    {"while_once_ps"},
    {"for_once_ps"},
    {"loop_returns_ps"},
    {"loop_continued_ps", 0, 1},
    // what follows a discard on its own path
    {"after_lost_ps", 0, 2},
};
} // namespace

TEST("slib - SGL's DXIL and its text for dx12 decide alike which discards are flat, for each shape of control flow "
     "(EMIT-296)")
{
    auto compiler = ssc::dxc::compiler::create();
    if (compiler.has_error())
        SKIP("no DXC");
    for (auto const& entry : k_shape_entries)
    {
        auto const native = sgl::compile_to_text({.source = k_shapes,
                                                  .entry_point = entry.name,
                                                  .target = sgl::emit::target::hlsl_dx12,
                                                  .native = sgl::emit::native_route::require});
        REQUIRE(native.has_value()).dump("entry", entry.name).dump("error", native.has_error() ? native.error() : "");
        auto const refused = compiler.value().validate(native.value().dxil);
        CHECK(!refused.has_value()).dump("entry", entry.name).dump("validator", refused.value_or(cc::string()));
        auto const ours = compiler.value().disassemble(native.value().dxil);
        REQUIRE(ours.has_value());
        auto const text = sgl::compile_to_text({.source = k_shapes,
                                                .entry_point = entry.name,
                                                .target = sgl::emit::target::hlsl_dx12,
                                                .native = sgl::emit::native_route::text});
        REQUIRE(text.has_value()).dump("entry", entry.name).dump("error", text.has_error() ? text.error() : "");
        auto const clips = occurrences(text.value().text, "clip(");
        auto const kept = occurrences(text.value().text, "discard;");
        // the two routes agree
        CHECK(flat_discards(ours.value()) == clips)
            .dump("entry", entry.name)
            .dump("ours", ours.value())
            .dump("text", text.value().text);
        CHECK(branched_discards(ours.value()) == kept)
            .dump("entry", entry.name)
            .dump("ours", ours.value())
            .dump("text", text.value().text);
        // and keep the rule
        CHECK(clips == entry.flat).dump("entry", entry.name).dump("text", text.value().text);
        CHECK(kept == entry.branched).dump("entry", entry.name).dump("text", text.value().text);
#ifdef CC_OS_WINDOWS
        auto const built = compiler.value().compile({.source = text.value().text,
                                                     .entry_point = text.value().entry_point,
                                                     .stage = sg::shader_stage::fragment,
                                                     .model = ssc::dxc::shader_model::sm_6_6});
        REQUIRE(built.has_value())
            .dump("entry", entry.name)
            .dump("dxc", built.has_error() ? built.error().to_string() : cc::string());
#endif
    }
}
