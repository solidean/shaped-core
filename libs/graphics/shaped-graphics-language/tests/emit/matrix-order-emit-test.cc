#include "emit-test-support.hh"

using namespace sgl_test;
using sgl::emit::target;

// EMIT-43: HLSL states the order of every matrix it declares, so `-Zpr`, `-Zpc` and `#pragma pack_matrix` change
// nothing: a `mat2`, `mat3` and `mat4` are `column_major`, and an `affine3` is `row_major float3x4`.

namespace
{
/// Every declaration kind that holds a matrix: a constant block's member, a natural buffer element's, a packed one's,
/// workgroup memory, and locals.
constexpr cc::string_view k_matrices = "struct natural_t:\n"
                                       "    a: mat4\n"
                                       "    b: affine3\n"
                                       "    c: mat2\n"
                                       "    d: mat3\n"
                                       "\n"
                                       "struct packed_t:\n"
                                       "    a: mat4\n"
                                       "    b: affine3\n"
                                       "    c: mat2\n"
                                       "\n"
                                       "binding pass:\n"
                                       "    view: mat4\n"
                                       "    model: affine3\n"
                                       "    turn: mat3\n"
                                       "    naturals: buffer[natural_t]\n"
                                       "    @padding(.none) packeds: buffer[packed_t]\n"
                                       "    out_values: mut buffer[float4]\n"
                                       "\n"
                                       "@workgroup binding shared:\n"
                                       "    m: affine3\n"
                                       "    v: mat4\n"
                                       "\n"
                                       "@compute(64) fun run(@thread_id id: int3, @local_thread_index li: int){pass, shared}:\n"
                                       "    let n = pass.naturals[id.x]\n"
                                       "    let k = pass.packeds[id.x]\n"
                                       "    if li == 0:\n"
                                       "        shared.m = k.b\n"
                                       "        shared.v = k.a\n"
                                       "    workgroup_barrier()\n"
                                       "    let model = pass.model\n"
                                       "    let mut moved = k.b\n"
                                       "    if li == 1:\n"
                                       "        moved = model\n"
                                       "    let view = pass.view\n"
                                       "    let p = pos3(1.0, 2.0, 3.0)\n"
                                       "    let h = hpos4(1.0, 2.0, 3.0, 1.0)\n"
                                       "    let x = (n.a * h).x + (n.b * p).y + (n.c * float2(1.0, 2.0)).x + "
                                       "(n.d * float3(1.0, 2.0, 3.0)).z\n"
                                       "    let y = (k.a * h).y + (k.b * p).z + (k.c * float2(3.0, 4.0)).y\n"
                                       "    let z = (view * h).w + (moved * p).x + (pass.turn * float3(1.0, 0.0, 0.0)).y\n"
                                       "    let w = (shared.m * p).y + (shared.v * h).z\n"
                                       "    pass.out_values[id.x] = float4(x, y, z, w)\n";
} // namespace

TEST("sgl emit - HLSL states the order of every matrix it declares, packed, in workgroup memory and local too")
{
    for (auto const t : {target::hlsl_dx12, target::hlsl_vulkan})
    {
        auto const e = emit_source(k_matrices, 0, t);
        auto const name = sgl::emit::to_string(t);
        CHECK(sgl::emit::dump_errors(e) == "").dump("target", name);
        auto const& text = e.text;
        // offsets only on vulkan (EMIT-40), so each member is found by its tail
        for (auto const member : {"column_major float4x4 a;\n", "row_major float3x4 b;\n", "column_major float2x2 c;\n",
                                  "column_major float4x3 d;\n", "column_major float4x4 view;\n",
                                  "row_major float3x4 model;\n", "column_major float4x3 turn;\n"})
            CHECK(text.contains(member)).dump("target", name).dump("member", member).dump("text", text);
        CHECK(text.contains("groupshared row_major float3x4 shared_m;\n")).dump("target", name).dump("text", text);
        CHECK(text.contains("groupshared column_major float4x4 shared_v;\n")).dump("target", name).dump("text", text);
        CHECK(text.contains("const row_major float3x4 model = pass_.model;\n")).dump("target", name).dump("text", text);
        CHECK(text.contains("row_major float3x4 moved = ")).dump("target", name).dump("text", text);
        CHECK(text.contains("const column_major float4x4 view = pass_.view;\n")).dump("target", name).dump("text", text);
        // no matrix declared bare: every `floatNxM ` that starts a declaration follows its order
        for (auto const bare : {"    float4x4 ", "    float3x4 ", "    float2x2 ", "    float4x3 ", "    float3x3 ",
                                "const float4x4 ", "const float3x4 ", "const float2x2 ", "groupshared float"})
            CHECK(!text.contains(bare)).dump("target", name).dump("bare", bare).dump("text", text);
        // a packed affine3 is the 48 bytes of three rows, as a natural one is (EMIT-259)
        auto const packed = text.find("struct packed_t");
        REQUIRE(packed >= 0);
        CHECK(cc::string_view(text).subview({.start = packed, .end = text.size()}).contains("row_major float3x4 b;\n"))
            .dump("target", name)
            .dump("text", text);
    }
}
