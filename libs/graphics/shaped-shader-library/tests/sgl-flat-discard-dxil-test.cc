#include <clean-core/string/format.hh>
#include <nexus/test.hh>
#include <shaped-graphics-language/driver/compile_to_text.hh>
#include <shaped-shader-compiler-dxc/compiler.hh>

using namespace cc::primitive_defines;

// EMIT-296: an `if` with no `else` whose one effect is a `discard` is DXIL's `dx.op.discard(i32 82, i1 %c)` with no
// branch around it, on both of D3D12's routes, as DXC compiles HLSL's `clip`.
// SGL's own DXIL folds it in `flatten_branches`; SGL's text for dx12 writes `clip(c ? -1.0 : 1.0);`, which DXC folds.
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
      "    lost: mut buffer[atomic[uint]]\n"
      "    albedo: texture_2d[float4]\n"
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
      "@pixel fun derivative_ps(p: varyings){pass} -> float4:\n"
      "    let c = pass.albedo.sample(p.uv, pass.linear)\n"
      "    if c.w < pass.cutoff => discard\n"
      "    return float4(ddx(p.uv.x), ddy(p.uv.y), 0.0, 1.0) + pass.albedo.sample(p.uv * 2.0, pass.linear)\n"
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

/// Each entry point of `k_discards`, and whether both routes write its discard with the condition, with no branch.
struct discard_entry
{
    cc::string_view name;
    bool is_flat = true;
};
constexpr discard_entry k_entries[] = {
    {"shadow_ps"},
    {"cutout_ps"},
    // an `or`, and a discard in an `if` in a loop, which folds into the outer `if`'s condition too
    {"compound_ps"},
    {"nested_ps"},
    {"derivative_ps"},
    // an `else` with work of its own keeps its branch
    {"else_ps", false},
    // and so does an arm with an effect of its own beside the discard
    {"counted_ps", false},
};

[[nodiscard]] isize occurrences(cc::string_view text, cc::string_view part)
{
    auto count = isize(0);
    for (auto at = text.find(part); at >= 0; at = text.find(part, at + part.size()))
        ++count;
    return count;
}

/// Whether `disassembly` discards, every time of a condition: a discard of `true` is what a branch guards.
[[nodiscard]] bool discards_flat(cc::string_view disassembly)
{
    return occurrences(disassembly, "call void @dx.op.discard(i32 82, i1 %") > 0
        && occurrences(disassembly, "call void @dx.op.discard(i32 82, i1 true)") == 0;
}

/// The number of conditional branches of `disassembly`.
[[nodiscard]] isize branches(cc::string_view disassembly)
{
    return occurrences(disassembly, "  br i1 ");
}
} // namespace

TEST("slib - a discard an if alone guards is DXIL's discard of the condition with no branch, on both dx12 routes "
     "(EMIT-296)")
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
        CHECK(discards_flat(ours.value()) == entry.is_flat).dump("entry", entry.name).dump("ours", ours.value());
        // the loop's own test is the one branch a flat discard leaves
        if (entry.is_flat)
            CHECK(branches(ours.value()) == (entry.name == "nested_ps" ? 1 : 0))
                .dump("entry", entry.name)
                .dump("ours", ours.value());

        // SGL's text for dx12 says `clip`, which DXC compiles to the same flat discard
        auto const text = sgl::compile_to_text({.source = k_discards,
                                                .entry_point = entry.name,
                                                .target = sgl::emit::target::hlsl_dx12,
                                                .native = sgl::emit::native_route::text});
        REQUIRE(text.has_value()).dump("entry", entry.name).dump("error", text.has_error() ? text.error() : "");
        CHECK(text.value().text.contains("clip(") == entry.is_flat).dump("entry", entry.name).dump("text", text.value().text);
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
        CHECK(discards_flat(theirs.value()) == entry.is_flat)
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

TEST("slib - SGL's own SPIR-V keeps a discard behind its branch, as a demote (EMIT-296)")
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
        CHECK(demotes == 1).dump("entry", entry.name);
        CHECK(conditionals >= 1).dump("entry", entry.name);
    }
}

TEST("slib - a discard in each copy @unroll(n) makes is flat on both dx12 routes (EMIT-296, CHK-578)")
{
    // n + 1 copies of the body, each a discard an if alone guards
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
    CHECK(discards_flat(ours.value())).dump("ours", ours.value());
    CHECK(occurrences(ours.value(), "call void @dx.op.discard(i32 82, i1 %") == 3).dump("ours", ours.value());
    // the two loops' own tests are the branches left, none around a discard: the copies' trips, tested ahead of the
    // first trip and on each back edge, then the values left
    CHECK(branches(ours.value()) == 3).dump("ours", ours.value());

    auto const text = sgl::compile_to_text({.source = k_unrolled,
                                            .entry_point = "layered_ps",
                                            .target = sgl::emit::target::hlsl_dx12,
                                            .native = sgl::emit::native_route::text});
    REQUIRE(text.has_value()).dump("error", text.has_error() ? text.error() : "");
    CHECK(occurrences(text.value().text, "clip(") == 3).dump("text", text.value().text);
#ifdef CC_OS_WINDOWS
    auto const built = compiler.value().compile({.source = text.value().text,
                                                 .entry_point = text.value().entry_point,
                                                 .stage = sg::shader_stage::fragment,
                                                 .model = ssc::dxc::shader_model::sm_6_6});
    REQUIRE(built.has_value()).dump("dxc", built.has_error() ? built.error().to_string() : cc::string());
    auto const theirs = compiler.value().disassemble(built.value().bytecode);
    REQUIRE(theirs.has_value());
    CHECK(discards_flat(theirs.value())).dump("text", text.value().text).dump("theirs", theirs.value());
#endif
}
