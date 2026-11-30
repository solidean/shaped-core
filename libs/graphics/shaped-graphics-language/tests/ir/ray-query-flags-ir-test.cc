#include <babel-data/shader/dxil_container.hh>
#include <babel-data/shader/llvm37.hh>
#include <babel-data/shader/llvm_bitstream.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/string/format.hh>
#include <nexus/test.hh>
#include <shaped-graphics-language/driver/compile_to_text.hh>

using namespace cc::primitive_defines;

// EMIT-295: on dx12 a query's constant flags leave out skip_procedural, which its trace's flags state.
// A WORKAROUND for NVIDIA's D3D12 driver up to 32.0.16.1088
// (docs/bugs-external/nvidia-d3d12-ray-query-loop-value-lost): once a fixed driver is out, the constant flag returns
// and these tests change with it.

namespace
{
constexpr i64 k_cull_back_facing = 16;
constexpr i64 k_skip_triangles = 256;
constexpr i64 k_skip_procedural = 512;

/// A compute stage with one inline query over `world`, a structure of `geometry`, traced with `flags`.
cc::string query_source(cc::string_view geometry, cc::string_view flags)
{
    return cc::format("require ray_query\n"
                      "\n"
                      "binding scene:\n"
                      "    world: acceleration_structure[.{}]\n"
                      "    values: mut buffer[float]\n"
                      "\n"
                      "@compute(64) fun cs(@thread_id id: int3){{scene}}:\n"
                      "    let r = ray(origin = pos3(0.0, 0.0, 0.0), direction = vec3(0.0, 0.0, 1.0))\n"
                      "    let q = scene.world.query(r, flags = {})\n"
                      "    let mut count = 0.0\n"
                      "    for c in q.candidates:\n"
                      "        count += 1.0\n"
                      "    scene.values[id.x] = count\n",
                      geometry, flags);
}

/// The constant flags of each query SGL's DXIL allocates, and the flags each of its traces states, -1 where those are
/// no constant.
struct dxil_flags
{
    cc::vector<i64> allocated;
    cc::vector<i64> traced;
};

[[nodiscard]] dxil_flags flags_in(cc::span<byte const> dxil)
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
    auto const& module = m.value();
    auto result = dxil_flags();
    auto const integer = [&](babel::llvm37::body const& b, u32 id) -> i64
    {
        auto const v = module.value_of(b, id);
        auto x = i64(0);
        return v.kind == babel::llvm37::value_kind::constant && module.integer_of(v.index, x) ? x : -1;
    };
    for (auto const& f : module.functions)
    {
        if (f.body < 0)
            continue;
        auto const& b = module.bodies[f.body];
        for (auto const& i : b.instructions)
        {
            if (i.code != babel::llvm37::inst_code::call)
                continue;
            // a call's operands: the callee, the operation's number, then its arguments
            auto const name = module.callee_name(b, i);
            auto const operands = module.operands_of(b, i);
            if (name.starts_with("dx.op.allocateRayQuery"))
                result.allocated.push_back(integer(b, operands[2]));
            else if (name.starts_with("dx.op.rayQuery_TraceRayInline"))
                result.traced.push_back(integer(b, operands[4]));
        }
    }
    return result;
}

[[nodiscard]] dxil_flags native_flags(cc::string_view source,
                                      sgl::check::feature device = {},
                                      cc::span<sgl::check::feature_fill const> fills = {},
                                      cc::string_view entry_point = "cs")
{
    auto const e = sgl::compile_to_text({.source = source,
                                         .entry_point = entry_point,
                                         .target = sgl::emit::target::hlsl_dx12,
                                         .device_features = device,
                                         .fills = fills,
                                         .native = sgl::emit::native_route::require});
    REQUIRE(e.has_value()).dump("error", e.has_error() ? e.error() : cc::string());
    return flags_in(e.value().dxil);
}

[[nodiscard]] cc::string text_of(cc::string_view source, sgl::emit::target t)
{
    auto const e = sgl::compile_to_text({.source = source, .entry_point = "cs", .target = t});
    REQUIRE(e.has_value()).dump("error", e.has_error() ? e.error() : cc::string());
    return e.value().text;
}

[[nodiscard]] bool all_are(cc::span<i64 const> values, i64 expected)
{
    if (values.empty())
        return false;
    for (auto const v : values)
        if (v != expected)
            return false;
    return true;
}
} // namespace

TEST("sgl dxil - a query over triangles states skip_procedural in its trace's flags, not its constant ones (EMIT-295)")
{
    // SGL adds skip_procedural to every query over triangles itself (EMIT-276)
    auto const added = native_flags(query_source("triangles", "ray_flags.cull_back_facing"));
    CHECK(all_are(added.allocated, k_cull_back_facing)).dump("allocated", added.allocated.size());
    CHECK(all_are(added.traced, k_cull_back_facing | k_skip_procedural)).dump("traced", added.traced.size());

    // and the same of one the program states itself, over a structure that holds both kinds
    auto const stated = native_flags(query_source("mixed", "ray_flags.skip_procedural"));
    CHECK(all_are(stated.allocated, 0));
    CHECK(all_are(stated.traced, k_skip_procedural));

    // a trace that steps its query itself is such a query too
    auto const traced = native_flags("require ray_query\n"
                                     "\n"
                                     "binding scene:\n"
                                     "    world: acceleration_structure[.triangles]\n"
                                     "    values: mut buffer[float]\n"
                                     "\n"
                                     "@compute(64) fun cs(@thread_id id: int3){scene}:\n"
                                     "    let r = ray(origin = pos3(0.0, 0.0, 0.0), direction = vec3(0.0, 0.0, 1.0))\n"
                                     "    scene.values[id.x] = scene.world.trace(r, c => hit_decision.ignore).t\n");
    CHECK(all_are(traced.allocated, 0));
    CHECK(all_are(traced.traced, k_skip_procedural));
}

TEST("sgl dxil - a query without skip_procedural keeps its constant flags where they were (EMIT-295)")
{
    auto const boxes = native_flags(query_source("procedural", "ray_flags.cull_back_facing"));
    // a query over boxes drops the facing culls, which the target forbids beside skip_triangles
    CHECK(all_are(boxes.allocated, k_skip_triangles));
    CHECK(all_are(boxes.traced, k_skip_triangles));

    auto const mixed = native_flags(query_source("mixed", "ray_flags.cull_back_facing"));
    CHECK(all_are(mixed.allocated, k_cull_back_facing));
    CHECK(all_are(mixed.traced, k_cull_back_facing));
}

TEST("sgl dxil - a query that sees opacity micromaps states skip_procedural in its trace's flags too (EMIT-295)")
{
    sgl::check::feature_fill const fills[]
        = {{.f = sgl::check::feature::opacity_micromap, .how = sgl::check::fill::native}};
    auto const seen = native_flags(query_source("triangles", "ray_flags.cull_back_facing"),
                                   sgl::check::feature::opacity_micromap, fills);
    CHECK(all_are(seen.allocated, k_cull_back_facing));
    CHECK(all_are(seen.traced, k_cull_back_facing | k_skip_procedural));
}

TEST("sgl emit - dx12's RayQuery template leaves skip_procedural to the trace, and vulkan's keeps it (EMIT-295)")
{
    auto const source = query_source("triangles", "ray_flags.cull_back_facing");
    auto const dx12 = text_of(source, sgl::emit::target::hlsl_dx12);
    CHECK(dx12.contains("RayQuery<RAY_FLAG_CULL_BACK_FACING_TRIANGLES> q;"));
    CHECK(!dx12.contains("RayQuery<RAY_FLAG_CULL_BACK_FACING_TRIANGLES | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES>"));
    // the template is ORed with the trace's flags, which state the skip as they always did: 16 | 512
    CHECK(dx12.contains("q.TraceRayInline(scene_world, (uint(528) & ~1024u)")).dump("text", dx12);

    auto const vulkan = text_of(source, sgl::emit::target::hlsl_vulkan);
    CHECK(vulkan.contains("RayQuery<RAY_FLAG_CULL_BACK_FACING_TRIANGLES | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;"));

    auto const boxes = text_of(query_source("procedural", "ray_flags.none"), sgl::emit::target::hlsl_dx12);
    CHECK(boxes.contains("RayQuery<RAY_FLAG_SKIP_TRIANGLES> q;"));
}

TEST("sgl dxil - each trace takes the skip of its own query alone (EMIT-295)")
{
    // a query over triangles and one over boxes in one entry point: only the first trace gains the skip
    auto const both = native_flags("require ray_query\n"
                                   "\n"
                                   "binding scene:\n"
                                   "    meshes: acceleration_structure[.triangles]\n"
                                   "    boxes: acceleration_structure[.procedural]\n"
                                   "    values: mut buffer[float]\n"
                                   "\n"
                                   "@compute(64) fun cs(@thread_id id: int3){scene}:\n"
                                   "    let r = ray(origin = pos3(0.0, 0.0, 0.0), direction = vec3(0.0, 0.0, 1.0))\n"
                                   "    let a = scene.meshes.query(r, flags = ray_flags.cull_back_facing)\n"
                                   "    let mut count = 0.0\n"
                                   "    for c in a.candidates:\n"
                                   "        count += 1.0\n"
                                   "    let b = scene.boxes.query(r, flags = ray_flags.none)\n"
                                   "    for c in b.candidates:\n"
                                   "        count += 2.0\n"
                                   "    scene.values[id.x] = count\n");
    REQUIRE(both.allocated.size() == 2);
    REQUIRE(both.traced.size() == 2);
    CHECK(both.allocated[0] == k_cull_back_facing);
    CHECK(both.traced[0] == (k_cull_back_facing | k_skip_procedural));
    CHECK(both.allocated[1] == k_skip_triangles);
    CHECK(both.traced[1] == k_skip_triangles);
}

TEST("sgl dxil - a raygen's query, a library export, states skip_procedural in its trace's flags (EMIT-295)")
{
    // the defect's own shape: a candidate loop over triangles, then a pipeline trace
    auto const raygen = native_flags("require raytracing_pipeline\n"
                                     "require ray_query\n"
                                     "\n"
                                     "binding scene:\n"
                                     "    world: acceleration_structure[.triangles]\n"
                                     "    cells: mut buffer[float4]\n"
                                     "\n"
                                     "struct marker:\n"
                                     "    value: float\n"
                                     "\n"
                                     "rays scene_rays:\n"
                                     "    probe: marker\n"
                                     "\n"
                                     "@raygen fun rg(@launch_id id: int3){scene}:\n"
                                     "    let r = ray(origin = pos3(0.0, 0.0, 0.0), direction = vec3(0.0, 0.0, 1.0))\n"
                                     "    let q = scene.world.query(r)\n"
                                     "    let mut nearest_t = 1.0e30\n"
                                     "    for c in q.candidates:\n"
                                     "        nearest_t = min(nearest_t, c.t)\n"
                                     "    let mut p = marker(0.0)\n"
                                     "    trace(scene.world, r, scene_rays.probe, mut p)\n"
                                     "    scene.cells[id.x] = float4(nearest_t, p.value, 0.0, 0.0)\n",
                                     {}, {}, "rg");
    CHECK(all_are(raygen.allocated, 0));
    CHECK(all_are(raygen.traced, k_skip_procedural));
}
