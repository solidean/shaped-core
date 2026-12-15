#include "metal-test-common.hh"
#include "raytrace.metallib.h"
#include "sgl-fixture.hh"

#include <clean-core/record/log.hh>
#include <clean-core/string/format.hh>
#include <nexus/async-test.hh>
#include <nexus/test.hh>
#include <shaped-graphics/backends/metal/metal_acceleration_structure.hh>
#include <shaped-graphics/backends/metal/metal_raytracing_pipeline.hh>
#include <shaped-graphics/binding/compiled_shader.hh>
#include <shaped-graphics/raytracing/blas_table.hh>
#include <shaped-graphics/raytracing/raytracing_shader_table.hh>

// Acceleration-structure builds and the bind path that traces against one.
//
// The tier-1 suite covers the same surface portably and is the specification; these are the metal-specific facts on
// top — that a structure is a resource rather than a buffer here, and that a tlas reaches a shader as a resource id.
//
// The execution tests trace through pipelines of the SGL package in tests/shaders, built with the backend's own calls.
// Two stay on a HAND-WRITTEN metallib, which raytrace.metal explains: a recursive hit SGL refuses, and a procedural
// group carrying an any-hit SGL cannot spell.

namespace mtl = sg::backend::metal;
using namespace cc::primitive_defines;

namespace
{
/// One unit triangle, as the float3 positions a BLAS build takes.
constexpr float k_triangle[9] = {0, 0, 0, 1, 0, 0, 0, 1, 0};

/// One entry point out of the shared fixture library.
/// sg::compiled_shader is single-entry, so each shader takes the same bytes with a different entry point — which is
/// what makes the backend load one library per registered shader.
[[nodiscard]] sg::compiled_shader shader_from(cc::span<u8 const> library, sg::shader_stage stage, cc::string entry_point)
{
    auto shader = sg::compiled_shader{};
    shader.stage = stage;
    shader.format = sg::shader_format::metal_lib;
    shader.entry_point = cc::move(entry_point);
    auto blob = cc::pinned_data<byte>::create_uninitialized(library.size());
    cc::memcpy(blob.data(), library.data(), size_t(library.size()));
    shader.bytecode = cc::pinned_data<byte const>(cc::move(blob));
    shader.workgroup_size = sg::compute_dimensions{.x = 1, .y = 1, .z = 1};
    return shader;
}

[[nodiscard]] sg::compiled_shader fixture_shader(sg::shader_stage stage, cc::string entry_point)
{
    return shader_from(mtl::test::raytrace_metallib, stage, cc::move(entry_point));
}

/// The binding shape raytrace.metal declares, written by hand so the test states what it means.
[[nodiscard]] cc::vector<sg::binding> scene_bindings()
{
    auto bindings = cc::vector<sg::binding>();
    bindings.push_back(
        {.name = "scene", .space = 0, .index = 0, .count = 1, .type = sg::binding_type::acceleration_structure});
    bindings.push_back({.name = "out",
                        .space = 0,
                        .index = 1,
                        .count = 1,
                        .type = sg::binding_type::buffer,
                        .access = sg::access_mode::read_write});
    return bindings;
}

[[nodiscard]] sg::raw_buffer_handle make_vertex_buffer(sg::context_handle const& ctx)
{
    auto const buffer = ctx->persistent.create_raw_buffer(
        isize(sizeof(k_triangle)), sg::buffer_usage::accel_structure_build_input | sg::buffer_usage::copy_dst);
    auto cmd = ctx->create_command_list();
    cmd->upload.bytes_to_buffer(buffer, cc::as_bytes(cc::span<float const>(k_triangle)));
    ctx->submit_command_list(cc::move(cmd));
    return buffer;
}
} // namespace

TEST("sg metal - a triangle BLAS builds and reports its sizes")
{
    auto const ctx = mtl::test::make_context();
    if (ctx == nullptr)
        SKIP("no metal 4 device on this host");

    auto const vertices = make_vertex_buffer(ctx);

    auto cmd = ctx->create_command_list();
    REQUIRE(cmd->raytracing.is_supported());

    auto const geometry = sg::blas_triangles{.vertices = vertices, .vertex_count = 3};
    auto const blas = cmd->raytracing.build_blas(cc::span<sg::blas_triangles const>(&geometry, 1));
    REQUIRE(blas != nullptr);
    ctx->submit_command_list(cc::move(cmd));

    // Metal answers all three sizes from one query, refit scratch included — long before anything refits.
    CHECK(blas->size_in_bytes() > 0);
    CHECK(blas->build_scratch_size_in_bytes() > 0);
    CHECK(blas->geometry_count() == 1);
    CHECK(!blas->is_expired());

    // The metal-specific half: the structure is an MTLAccelerationStructure, not a buffer, and it is named by the
    // resource id an instance descriptor and an argument buffer both carry.
    auto const& mtl_blas = static_cast<mtl::metal_blas const&>(*blas);
    CHECK(mtl_blas.storage().accel() != nullptr);
    CHECK(mtl_blas.storage().resource_id()._impl != 0);
}

TEST("sg metal - a procedural BLAS builds from AABBs")
{
    auto const ctx = mtl::test::make_context();
    if (ctx == nullptr)
        SKIP("no metal 4 device on this host");

    constexpr float k_aabb[6] = {0, 0, 0, 1, 1, 1};
    auto const buffer = ctx->persistent.create_raw_buffer(
        isize(sizeof(k_aabb)), sg::buffer_usage::accel_structure_build_input | sg::buffer_usage::copy_dst);
    auto upload = ctx->create_command_list();
    upload->upload.bytes_to_buffer(buffer, cc::as_bytes(cc::span<float const>(k_aabb)));
    ctx->submit_command_list(cc::move(upload));

    auto cmd = ctx->create_command_list();
    auto const geometry = sg::blas_aabbs{.aabbs = buffer, .aabb_count = 1};
    auto const blas = cmd->raytracing.build_blas(cc::span<sg::blas_aabbs const>(&geometry, 1));
    REQUIRE(blas != nullptr);
    ctx->submit_command_list(cc::move(cmd));

    CHECK(blas->size_in_bytes() > 0);
    CHECK(!blas->is_expired());
}

ASYNC_TEST("sg metal - a TLAS builds over an instance and keeps its BLAS alive")
{
    auto const ctx = mtl::test::make_context();
    if (ctx == nullptr)
        SKIP("no metal 4 device on this host");

    auto const vertices = make_vertex_buffer(ctx);

    auto cmd = ctx->create_command_list();
    auto const geometry = sg::blas_triangles{.vertices = vertices, .vertex_count = 3};
    auto const blas = cmd->raytracing.build_blas(cc::span<sg::blas_triangles const>(&geometry, 1));
    REQUIRE(blas != nullptr);

    auto const instance = sg::tlas_instance{.blas = blas, .instance_id = 7};
    auto const tlas = cmd->raytracing.build_tlas(cc::span<sg::tlas_instance const>(&instance, 1));
    REQUIRE(tlas != nullptr);
    ctx->submit_command_list(cc::move(cmd));
    co_await ctx->idle_completion();

    CHECK(tlas->size_in_bytes() > 0);
    CHECK(tlas->instance_count() == 1);
    CHECK(!tlas->is_expired());

    auto const& mtl_tlas = static_cast<mtl::metal_tlas const&>(*tlas);
    CHECK(mtl_tlas.storage().accel() != nullptr);
}

ASYNC_TEST("sg metal - a TLAS uploads each instance's hit-group offset for the kernel to read")
{
    auto const ctx = mtl::test::make_context();
    if (ctx == nullptr)
        SKIP("no metal 4 device on this host");

    auto const vertices = make_vertex_buffer(ctx);

    auto cmd = ctx->create_command_list();
    auto const geometry = sg::blas_triangles{.vertices = vertices, .vertex_count = 3};
    auto const blas = cmd->raytracing.build_blas(cc::span<sg::blas_triangles const>(&geometry, 1));
    REQUIRE(blas != nullptr);

    sg::tlas_instance const instances[3] = {
        {.blas = blas, .hit_group_offset = 0},
        {.blas = blas, .hit_group_offset = 2},
        {.blas = blas, .hit_group_offset = 4},
    };
    auto const tlas = cmd->raytracing.build_tlas(cc::span<sg::tlas_instance const>(instances));
    REQUIRE(tlas != nullptr);
    ctx->submit_command_list(cc::move(cmd));

    // The intersection result carries no record index, so this buffer is all a kernel has to find a closest hit.
    auto const& offsets = static_cast<mtl::metal_tlas const&>(*tlas).hit_group_offsets();
    REQUIRE(offsets != nullptr);
    REQUIRE(offsets->size_in_bytes() == 3 * isize(sizeof(u32)));

    auto read = ctx->create_command_list();
    auto future = read->download.bytes_from_buffer(offsets, 0, offsets->size_in_bytes());
    ctx->submit_command_list(cc::move(read));
    co_await ctx->idle_completion();

    auto const bytes = future.try_get_bytes();
    REQUIRE(bytes.has_value());
    auto const* const words = reinterpret_cast<u32 const*>(bytes.value().data());
    CHECK(words[0] == 0u);
    CHECK(words[1] == 2u);
    CHECK(words[2] == 4u);
}

ASYNC_TEST("sg metal - a TLAS gathers the hit-group offsets of the records a shader wrote after the host's")
{
    auto const ctx = mtl::test::make_context();
    if (ctx == nullptr)
        SKIP("no metal 4 device on this host");
    if (!ctx->supports(sg::feature::gpu_written_tlas))
        SKIP("this device builds no tlas from GPU-written instances");

    auto const vertices = make_vertex_buffer(ctx);
    auto cmd = ctx->create_command_list();
    auto const geometry = sg::blas_triangles{.vertices = vertices, .vertex_count = 3};
    auto const blas = cmd->raytracing.build_blas(cc::span<sg::blas_triangles const>(&geometry, 1));
    REQUIRE(blas != nullptr);
    ctx->submit_command_list(cc::move(cmd));
    sg::blas_handle const listed[] = {blas};
    auto const table = ctx->persistent.create_blas_table(listed);
    sg::blas_table_handle const tables[] = {table};

    // the records as a shader writes them, Metal's descriptor at sg's stride, one skipped before those built from
    constexpr auto record_count = 4;
    auto const stride = isize(sizeof(sg::gpu_tlas_instance));
    auto bytes = cc::vector<byte>::create_filled(record_count * stride, byte(0));
    for (auto i = 0; i < record_count; ++i)
    {
        auto d = MTL::IndirectAccelerationStructureInstanceDescriptor{};
        d.transformationMatrix.columns[0] = {1, 0, 0};
        d.mask = 0xff;
        d.intersectionFunctionTableOffset = u32(10 + 3 * i);
        d.accelerationStructureID = static_cast<mtl::metal_blas const&>(*blas).storage().resource_id();
        cc::memcpy(bytes.data() + i * stride, &d, sizeof(d));
    }
    auto const records = ctx->persistent.create_raw_buffer(record_count * stride, sg::buffer_usage::readwrite_buffer
                                                                                      | sg::buffer_usage::copy_dst
                                                                                      | sg::buffer_usage::copy_src);
    auto build = ctx->create_command_list();
    build->upload.bytes_to_buffer(records, bytes);
    sg::tlas_instance const host[] = {{.blas = blas, .hit_group_offset = 4}};
    auto const tlas = build->raytracing.build_tlas(
        host, sg::gpu_tlas_instances{.records = records, .offset_in_bytes = stride, .count = 3, .tables = tables});
    REQUIRE(tlas != nullptr);
    ctx->submit_command_list(cc::move(build));

    auto const& offsets = static_cast<mtl::metal_tlas const&>(*tlas).hit_group_offsets();
    REQUIRE(offsets != nullptr);
    REQUIRE(offsets->size_in_bytes() == 4 * isize(sizeof(u32)));
    auto read = ctx->create_command_list();
    auto future = read->download.bytes_from_buffer(offsets, 0, offsets->size_in_bytes());
    ctx->submit_command_list(cc::move(read));
    co_await ctx->idle_completion();

    auto const read_back = future.try_get_bytes();
    REQUIRE(read_back.has_value());
    auto const* const words = reinterpret_cast<u32 const*>(read_back.value().data());
    CHECK(words[0] == 4u);
    CHECK(words[1] == 13u);
    CHECK(words[2] == 16u);
    CHECK(words[3] == 19u);
}

ASYNC_TEST("sg metal - a binding group encodes a tlas as a resource id")
{
    auto const ctx = mtl::test::make_context();
    if (ctx == nullptr)
        SKIP("no metal 4 device on this host");

    auto const vertices = make_vertex_buffer(ctx);

    auto cmd = ctx->create_command_list();
    auto const geometry = sg::blas_triangles{.vertices = vertices, .vertex_count = 3};
    auto const blas = cmd->raytracing.build_blas(cc::span<sg::blas_triangles const>(&geometry, 1));
    auto const instance = sg::tlas_instance{.blas = blas};
    auto const tlas = cmd->raytracing.build_tlas(cc::span<sg::tlas_instance const>(&instance, 1));
    REQUIRE(tlas != nullptr);
    ctx->submit_command_list(cc::move(cmd));
    co_await ctx->idle_completion();

    auto const b = sg::binding{
        .name = "Scene",
        .space = 0,
        .index = 0,
        .count = 1,
        .type = sg::binding_type::acceleration_structure,
    };
    auto layout
        = ctx->create_metal_binding_group_layout(cc::span<sg::binding const>(&b, 1), {}, sg::lifetime_scope::persistent);
    REQUIRE(layout.has_value()).context(layout.has_error() ? layout.error().to_string() : cc::string());

    auto const view = sg::named_view{.name = "Scene", .view = tlas->as_view()};
    auto group = ctx->create_metal_binding_group(layout.value(), cc::span<sg::named_view const>(&view, 1), {},
                                                 sg::lifetime_scope::persistent);
    REQUIRE(group.has_value()).context(group.has_error() ? group.error().to_string() : cc::string());

    // The group holds the structure: an argument buffer is raw ids, so nothing else keeps the target alive.
    REQUIRE(group.value()->bound_tlases().size() == 1);
    CHECK(group.value()->bound_tlases()[0] == tlas);

    // The hit-offsets mirror is the argument buffer's tail, past the one slot and its length padded to an address, so
    // the group owns one buffer.
    CHECK(group.value()->argument_address() != 0);
    CHECK(group.value()->hit_offsets_address() == group.value()->argument_address() + 2 * sizeof(u64));
}

// ---------------------------------------------------------------------------------------------------------------
// Execution.
//
// The fixture dispatches two threads: thread 0 aims at the geometry and thread 1 aims past it, so every test below
// covers the hit path and the miss path at once and the two cannot be confused.
// A hit reports its distance, a miss reports -1, and a payload nothing wrote stays 0 — three distinguishable numbers,
// so "the wrong function ran" and "no function ran" are different failures.
namespace
{
constexpr float k_triangle_distance = 1.0f;
constexpr float k_procedural_distance = 3.0f; // what procedural_hit reports, which is not the AABB's own entry distance
constexpr float k_miss = -1.0f;
constexpr auto k_thread_count = isize(2);

/// The scene a trace runs against, plus the buffer the answers land in.
struct traceable_scene
{
    sg::tlas_handle tlas;
    sg::raw_buffer_handle out;
    sg::binding_group_layout_handle layout;
    sg::pipeline_layout_handle pipeline_layout;
};

[[nodiscard]] traceable_scene finish_scene(mtl::metal_context_handle const& ctx, sg::tlas_handle tlas)
{
    auto const out = ctx->persistent.create_raw_buffer(k_thread_count * isize(sizeof(float)),
                                                       sg::buffer_usage::readwrite_buffer | sg::buffer_usage::copy_src);

    auto const bindings = scene_bindings();
    auto layout = ctx->create_metal_binding_group_layout(bindings, {}, sg::lifetime_scope::persistent);
    REQUIRE(layout.has_value()).context(layout.has_error() ? layout.error().to_string() : cc::string());

    auto pipeline_layout_desc = sg::pipeline_layout_description{};
    pipeline_layout_desc.groups.push_back(layout.value());
    auto pipeline_layout = ctx->create_metal_pipeline_layout(pipeline_layout_desc, sg::lifetime_scope::persistent);
    REQUIRE(pipeline_layout.has_value());

    return {.tlas = cc::move(tlas), .out = out, .layout = layout.value(), .pipeline_layout = pipeline_layout.value()};
}

/// One instance of the unit triangle, its hit records from offset 0.
/// `is_opaque` is what decides whether an any-hit function is consulted at all — traversal skips it on opaque geometry.
[[nodiscard]] sg::tlas_handle make_triangle_tlas(mtl::metal_context_handle const& ctx, bool is_opaque)
{
    auto const vertices = make_vertex_buffer(ctx);

    auto cmd = ctx->create_command_list();
    auto const geometry = sg::blas_triangles{.vertices = vertices, .vertex_count = 3, .is_opaque = is_opaque};
    auto const blas = cmd->raytracing.build_blas(cc::span<sg::blas_triangles const>(&geometry, 1));
    auto const instance = sg::tlas_instance{.blas = blas};
    auto const tlas = cmd->raytracing.build_tlas(cc::span<sg::tlas_instance const>(&instance, 1));
    ctx->submit_command_list(cc::move(cmd));
    return tlas;
}

/// One instance of the unit box, whose contents only an intersection function can describe.
[[nodiscard]] sg::tlas_handle make_box_tlas(mtl::metal_context_handle const& ctx)
{
    constexpr float k_box[6] = {0, 0, 0, 1, 1, 1};
    auto const buffer = ctx->persistent.create_raw_buffer(
        isize(sizeof(k_box)), sg::buffer_usage::accel_structure_build_input | sg::buffer_usage::copy_dst);
    auto upload = ctx->create_command_list();
    upload->upload.bytes_to_buffer(buffer, cc::as_bytes(cc::span<float const>(k_box)));
    ctx->submit_command_list(cc::move(upload));

    auto cmd = ctx->create_command_list();
    auto const geometry = sg::blas_aabbs{.aabbs = buffer, .aabb_count = 1, .is_opaque = false};
    auto const blas = cmd->raytracing.build_blas(cc::span<sg::blas_aabbs const>(&geometry, 1));
    auto const instance = sg::tlas_instance{.blas = blas};
    auto const tlas = cmd->raytracing.build_tlas(cc::span<sg::tlas_instance const>(&instance, 1));
    ctx->submit_command_list(cc::move(cmd));
    return tlas;
}

/// A one-triangle scene, for the hand-written fixture.
[[nodiscard]] traceable_scene make_triangle_scene(mtl::metal_context_handle const& ctx, bool is_opaque)
{
    return finish_scene(ctx, make_triangle_tlas(ctx, is_opaque));
}

/// A one-AABB scene, for the hand-written fixture.
[[nodiscard]] traceable_scene make_procedural_scene(mtl::metal_context_handle const& ctx)
{
    return finish_scene(ctx, make_box_tlas(ctx));
}

[[nodiscard]] sg::binding_group_handle bind_scene(mtl::metal_context_handle const& ctx, traceable_scene const& scene)
{
    sg::named_view views[2] = {
        {.name = "scene", .view = scene.tlas->as_view()},
        {.name = "out",
         .view = scene.out->as_raw_readwrite({.offset = 0, .size = scene.out->size_in_bytes()}, isize(sizeof(float)))},
    };
    auto group = ctx->create_metal_binding_group(scene.layout, views, {}, sg::lifetime_scope::persistent);
    REQUIRE(group.has_value()).context(group.has_error() ? group.error().to_string() : cc::string());
    return group.value();
}

namespace tracing = mtl::test::shaders::tracing;

/// What each thread of one dispatch of `symbol` over `tlas` wrote, through the backend's pipeline and table calls.
/// `add_rows` puts the hit groups under test into the table, the first of them at offset 0, where every instance here
/// starts; `Group` is the binding the raygen reads, `tracing::scene` or `tracing::boxes`.
template <class Pipeline, class Group, class AddRows>
[[nodiscard]] cc::shared_async<cc::vector<float>> trace_sgl(mtl::metal_context_handle ctx,
                                                            sg::tlas_handle tlas,
                                                            Pipeline const& symbol,
                                                            AddRows add_rows)
{
    auto const desc = co_await mtl::test::sgl_pipeline(*ctx, symbol);
    auto pipeline = ctx->create_metal_raytracing_pipeline(desc, sg::lifetime_scope::persistent);
    REQUIRE(pipeline.has_value()).context(pipeline.has_error() ? pipeline.error().to_string() : cc::string());

    auto table_desc = Pipeline::table_description(pipeline.value());
    auto const first = add_rows(table_desc);
    auto table = ctx->create_metal_raytracing_shader_table(table_desc, sg::lifetime_scope::persistent);
    REQUIRE(table.has_value()).context(table.has_error() ? table.error().to_string() : cc::string());
    REQUIRE(table.value()->offset_of(first) == 0u);

    auto const results
        = ctx->persistent.create_buffer_from_data(cc::vector<float>::create_defaulted(k_thread_count),
                                                  sg::buffer_usage::readwrite_buffer | sg::buffer_usage::copy_src);
    auto const group = ctx->persistent.create_binding_group(
        ctx->cached.acquire_binding_group_layout<Group>(),
        Group{.world = tlas->as_view(), .results = results.as_readwrite_buffer()});

    auto cmd = ctx->create_command_list();
    cmd->raytracing.bind_pipeline(*pipeline.value());
    cmd->raytracing.bind_group(0, *group);
    cmd->raytracing.dispatch_rays(*table.value(), sg::raygen_index(0), int(k_thread_count), 1, 1);
    auto const back = cmd->download.data_from_buffer(results);
    ctx->submit_command_list(cc::move(cmd));

    auto const values_async = back.data();
    auto const& values = co_await values_async;
    co_return cc::vector<float>::create_copy_of(values);
}
} // namespace

ASYNC_TEST("sg metal - an inline ray query hits and misses", exclusive("slib-shader-library"))
{
    auto const ctx = mtl::test::make_context();
    if (ctx == nullptr)
        SKIP("no metal 4 device on this host");

    auto const tlas = make_triangle_tlas(ctx, true);
    auto const shader = co_await mtl::test::sgl_shader(*ctx, tracing::trace_inline);
    auto const group_layout = ctx->cached.acquire_binding_group_layout<tracing::scene>();
    auto layout_desc = sg::pipeline_layout_description{};
    layout_desc.groups.push_back(group_layout);
    auto pipeline_layout = ctx->create_metal_pipeline_layout(layout_desc, sg::lifetime_scope::persistent);
    REQUIRE(pipeline_layout.has_value());
    auto pipeline = ctx->create_metal_compute_pipeline({.shader = shader, .layout = pipeline_layout.value()},
                                                       sg::lifetime_scope::persistent);
    REQUIRE(pipeline.has_value()).context(pipeline.has_error() ? pipeline.error().to_string() : cc::string());

    auto const results
        = ctx->persistent.create_buffer_from_data(cc::vector<float>::create_defaulted(k_thread_count),
                                                  sg::buffer_usage::readwrite_buffer | sg::buffer_usage::copy_src);
    auto const group = ctx->persistent.create_binding_group(
        group_layout, tracing::scene{.world = tlas->as_view(), .results = results.as_readwrite_buffer()});

    auto cmd = ctx->create_command_list();
    cmd->compute.bind_pipeline(*pipeline.value());
    cmd->compute.bind_group(0, *group);
    cmd->compute.dispatch_groups(int(k_thread_count), 1, 1);
    auto const back = cmd->download.data_from_buffer(results);
    ctx->submit_command_list(cc::move(cmd));
    auto const values_async = back.data();
    auto const& values = co_await values_async;
    REQUIRE(values.size() == k_thread_count);

    // A hit distance distinguishes "traversal found the triangle" from "traversal ran against an empty scene", which
    // is what a structure missing from the residency set would look like.
    CHECK(values[0] == k_triangle_distance).context(cc::format("hit thread read {}", values[0]));
    CHECK(values[1] == k_miss).context(cc::format("miss thread read {}", values[1]));
}

ASYNC_TEST("sg metal - dispatch_rays reaches the closest-hit and miss functions", exclusive("slib-shader-library"))
{
    auto const ctx = mtl::test::make_context();
    if (ctx == nullptr)
        SKIP("no metal 4 device on this host");

    using path = tracing::marked_path_t;
    auto const values = co_await trace_sgl<path, tracing::scene>(
        ctx, make_triangle_tlas(ctx, true), tracing::marked_path,
        [](auto& table) { return path::add_row(table, path::hit_groups_t::marked); });

    // Which of the two the kernel reached through its visible function tables, not merely that the dispatch ran:
    // a payload nothing wrote would still be 0.
    CHECK(values[0] == k_triangle_distance).context(cc::format("closest-hit thread read {}", values[0]));
    CHECK(values[1] == k_miss).context(cc::format("miss thread read {}", values[1]));
}

ASYNC_TEST("sg metal - an any-hit function rejects a hit during traversal", exclusive("slib-shader-library"))
{
    auto const ctx = mtl::test::make_context();
    if (ctx == nullptr)
        SKIP("no metal 4 device on this host");

    // Non-opaque, which is the whole precondition: traversal consults no any-hit function on opaque geometry.
    using path = tracing::marked_path_t;
    auto const values = co_await trace_sgl<path, tracing::scene>(
        ctx, make_triangle_tlas(ctx, false), tracing::marked_path,
        [](auto& table) { return path::add_row(table, path::hit_groups_t::rejected); });

    // The same geometry and the same ray that report a hit in the test above.
    // Reading a miss here is what proves the any-hit function ran, since nothing else could have changed the answer.
    CHECK(values[0] == k_miss).context(cc::format("rejected thread read {}, expected the any-hit to reject it", values[0]));
    CHECK(values[1] == k_miss).context(cc::format("miss thread read {}", values[1]));
}

ASYNC_TEST("sg metal - an intersection function describes a procedural primitive", exclusive("slib-shader-library"))
{
    auto const ctx = mtl::test::make_context();
    if (ctx == nullptr)
        SKIP("no metal 4 device on this host");

    using path = tracing::boxed_path_t;
    auto const values
        = co_await trace_sgl<path, tracing::boxes>(ctx, make_box_tlas(ctx), tracing::boxed_path, [](auto& table)
                                                   { return path::add_row(table, path::hit_groups_t::boxed); });

    // The intersection reports 3, which is not the box's own entry distance — so the number proves the intersection
    // function produced it rather than traversal reporting the box itself.
    CHECK(values[0] == k_procedural_distance).context(cc::format("procedural thread read {}", values[0]));
    CHECK(values[1] == k_miss).context(cc::format("miss thread read {}", values[1]));
}

ASYNC_TEST("sg metal - a hit function recurses through its own table to the declared depth")
{
    auto const ctx = mtl::test::make_context();
    if (ctx == nullptr)
        SKIP("no metal 4 device on this host");

    auto const scene = make_triangle_scene(ctx, true);
    auto const group = bind_scene(ctx, scene);

    // Four levels, which is what the shader recurses to and what the pipeline declares.
    // Apple's contract is that maxCallStackDepth defaults to 1 and is raised when a compute pass uses recursive
    // functions; measured here, under-declaring it still ran correctly, which matches Apple's note that the framework
    // reserves a large stack anyway.
    // So this asserts the depth actually reached rather than that an under-declared stack fails — that would be a test
    // of the driver's generosity.
    constexpr auto k_depth = u32(4);

    auto desc = sg::raytracing_pipeline_description{.layout = scene.pipeline_layout};
    desc.max_recursion_depth = k_depth;
    auto const raygen = desc.add_raygen_shader(fixture_shader(sg::shader_stage::raygen, "raygen_recursive"));
    auto const miss = desc.add_miss_shader(fixture_shader(sg::shader_stage::miss, "miss_marker"));
    auto const hit = desc.add_hit_shader(
        sg::hit_shader{.closest_hit = fixture_shader(sg::shader_stage::closest_hit, "closest_hit_recursive")});

    auto pipeline = ctx->create_metal_raytracing_pipeline(desc, sg::lifetime_scope::persistent);
    REQUIRE(pipeline.has_value()).context(pipeline.has_error() ? pipeline.error().to_string() : cc::string());

    auto table_desc = sg::raytracing_shader_table_description{.pipeline = pipeline.value()};
    auto const raygen_slot = table_desc.add_raygen_shader(raygen);
    (void)table_desc.add_miss_shader(miss);
    (void)table_desc.add_hit_shader(hit);

    auto table = ctx->create_metal_raytracing_shader_table(table_desc, sg::lifetime_scope::persistent);
    REQUIRE(table.has_value()).context(table.has_error() ? table.error().to_string() : cc::string());

    auto cmd = ctx->create_command_list();
    cmd->raytracing.bind_pipeline(*pipeline.value());
    cmd->raytracing.bind_group(0, *group);
    cmd->raytracing.dispatch_rays(*table.value(), raygen_slot, int(k_thread_count), 1, 1);
    auto future = cmd->download.bytes_from_buffer(scene.out, 0, scene.out->size_in_bytes());
    ctx->submit_command_list(cc::move(cmd));
    co_await ctx->idle_completion();

    auto const bytes = future.try_get_bytes();
    REQUIRE(bytes.has_value());
    auto const* const values = reinterpret_cast<float const*>(bytes.value().data());

    // The payload counts one per level, so it IS the depth reached.
    CHECK(values[0] == float(k_depth)).context(cc::format("recursed to depth {}, expected {}", values[0], k_depth));
    CHECK(values[1] == k_miss).context(cc::format("miss thread read {}", values[1]));
}

ASYNC_TEST("sg metal - a shader table is built from two separate libraries", exclusive("slib-shader-library"))
{
    auto const ctx = mtl::test::make_context();
    if (ctx == nullptr)
        SKIP("no metal 4 device on this host");

    // The realistic shape: sg::compiled_shader is single-entry, and SGL compiles each shader of a pipeline on its own,
    // so the backend is handed one library per shader rather than one library with several entry points.
    // This pipeline's miss is a different function from the first's, which a backend that loaded the first library and
    // looked the rest up inside it would not find.
    using path = tracing::second_path_t;
    auto const values = co_await trace_sgl<path, tracing::scene>(
        ctx, make_triangle_tlas(ctx, true), tracing::second_path,
        [](auto& table) { return path::add_row(table, path::hit_groups_t::marked); });

    // The hit thread reaches the closest hit, and the miss thread reaches this pipeline's own miss, whose -2 is what
    // distinguishes it from the -1 the first pipeline's miss writes.
    CHECK(values[0] == k_triangle_distance).context(cc::format("closest-hit thread read {}", values[0]));
    CHECK(values[1] == -2.0f)
        .context(cc::format("miss thread read {}, expected -2 from this pipeline's miss (-1 would mean the other "
                            "pipeline's miss ran)",
                            values[1]));
}

TEST("sg metal - a procedural hit group with an any-hit is refused")
{
    auto const ctx = mtl::test::make_context();
    if (ctx == nullptr)
        SKIP("no metal 4 device on this host");

    // Metal runs ONE function during traversal, and a procedural group's is its intersection shader — there is
    // nowhere to put an any-hit beside it.
    // Dropping it silently is what this replaces: the trace then reports hits DXR would have rejected, and nothing
    // says why.
    auto const scene = make_procedural_scene(ctx);

    auto desc = sg::raytracing_pipeline_description{.layout = scene.pipeline_layout};
    auto const raygen = desc.add_raygen_shader(fixture_shader(sg::shader_stage::raygen, "raygen_procedural"));
    auto const miss = desc.add_miss_shader(fixture_shader(sg::shader_stage::miss, "miss_marker"));
    auto const hit
        = desc.add_hit_shader({.closest_hit = fixture_shader(sg::shader_stage::closest_hit, "closest_hit_marker"),
                               .any_hit = fixture_shader(sg::shader_stage::any_hit, "any_hit_reject"),
                               .intersection = fixture_shader(sg::shader_stage::intersection, "procedural_hit")});

    auto pipeline = ctx->create_metal_raytracing_pipeline(desc, sg::lifetime_scope::persistent);
    REQUIRE(pipeline.has_value()).context(pipeline.has_error() ? pipeline.error().to_string() : cc::string());

    auto table_desc = sg::raytracing_shader_table_description{.pipeline = pipeline.value()};
    (void)table_desc.add_raygen_shader(raygen);
    (void)table_desc.add_miss_shader(miss);
    (void)table_desc.add_hit_shader(hit);

    auto table = ctx->create_metal_raytracing_shader_table(table_desc, sg::lifetime_scope::persistent);
    CHECK(table.has_error()).context("a procedural group carrying an any-hit was accepted");
}

ASYNC_TEST("sg metal - each geometry of a BLAS selects its own hit group", exclusive("slib-shader-library"))
{
    auto const ctx = mtl::test::make_context();
    if (ctx == nullptr)
        SKIP("no metal 4 device on this host");

    // DXR's GeometryContributionToHitGroupIndex, which Metal spells as the geometry descriptor's own
    // `intersectionFunctionTableOffset`.
    // Without it every geometry of a BLAS selects the instance's one entry, so the second geometry below runs the
    // first's any-hit — which rejects, and turns a hit into a miss.
    //
    // Geometry 0 is a triangle the probe ray misses entirely; geometry 1 is the fixture triangle it hits.
    constexpr float k_two_triangles[18] = {
        10, 10, 0, 11, 10, 0, 10, 11, 0, // geometry 0, out of the ray's path
        0,  0,  0, 1,  0,  0, 0,  1,  0, // geometry 1, the fixture triangle at distance 1
    };

    auto const vertices = ctx->persistent.create_raw_buffer(
        isize(sizeof(k_two_triangles)), sg::buffer_usage::accel_structure_build_input | sg::buffer_usage::copy_dst);
    auto upload = ctx->create_command_list();
    upload->upload.bytes_to_buffer(vertices, cc::as_bytes(cc::span<float const>(k_two_triangles)));
    ctx->submit_command_list(cc::move(upload));

    // Non-opaque, because traversal consults an any-hit only on non-opaque geometry.
    sg::blas_triangles const geometries[2] = {
        {.vertices = vertices, .vertex_count = 3, .is_opaque = false},
        {.vertices = vertices, .vertex_count = 3, .vertex_offset_in_bytes = 9 * isize(sizeof(float)), .is_opaque = false},
    };

    auto cmd = ctx->create_command_list();
    auto const blas = cmd->raytracing.build_blas(cc::span<sg::blas_triangles const>(geometries));
    auto const instance = sg::tlas_instance{.blas = blas};
    auto const tlas = cmd->raytracing.build_tlas(cc::span<sg::tlas_instance const>(&instance, 1));
    ctx->submit_command_list(cc::move(cmd));

    // Geometry 0's record rejects every hit; geometry 1's, the next one, has no any-hit at all, so traversal accepts.
    using path = tracing::marked_path_t;
    auto const values = co_await trace_sgl<path, tracing::scene>(
        ctx, tlas, tracing::marked_path,
        [](auto& table)
        {
            auto const first = path::add_row(table, path::hit_groups_t::rejected);
            (void)path::add_row(table, path::hit_groups_t::marked);
            return first;
        });

    CHECK(values[0] == k_triangle_distance)
        .context(cc::format("thread 0 read {}; geometry 1 ran geometry 0's rejecting any-hit", values[0]));
    CHECK(values[1] == k_miss).context(cc::format("miss thread read {}", values[1]));
}

// ---------------------------------------------------------------------------------------------------------------
// Ray types.
//
// A table with ray_count 2 gets one intersection function table per ray type, and table r's slot s holds hit record
// s + r, which is how DXR's per-trace ray contribution becomes a choice of table here.
// The kernel is MSL source the driver compiles at pipeline build, so this needs no metallib from a host toolchain.
namespace
{
constexpr char const* k_ray_type_msl = R"(
#include <metal_raytracing>
#include <metal_stdlib>
using namespace metal;
using namespace raytracing;

struct scene_bindings
{
    instance_acceleration_structure scene [[id(0)]];
    device float* out [[id(1)]];
};

/// Ray type 0's intersection table keeps id 0, and ray type 1's follows the callable table at id 4.
struct ray_type_tables
{
    intersection_function_table<instancing, triangle_data, world_space_data> hit_type0 [[id(0)]];
    visible_function_table<void(thread float&)> miss [[id(1)]];
    visible_function_table<void(thread float&, float)> closest_hit [[id(2)]];
    visible_function_table<void(thread float&)> callable [[id(3)]];
    intersection_function_table<instancing, triangle_data, world_space_data> hit_type1 [[id(4)]];
};

[[visible]] void miss_marker(thread float& payload) { payload = -1.0f; }
[[visible]] void closest_hit_marker(thread float& payload, float distance) { payload = distance; }

[[intersection(triangle, instancing, triangle_data, world_space_data)]]
bool any_hit_reject(float distance [[distance]])
{
    return false;
}

/// Both threads aim at the fixture triangle; thread 0 traces ray type 0 and thread 1 ray type 1.
kernel void raygen_ray_types(device scene_bindings& b [[buffer(0)]],
                             device ray_type_tables& t [[buffer(3)]],
                             uint tid [[thread_position_in_grid]])
{
    ray r;
    r.origin = float3(0.25f, 0.25f, -1.0f);
    r.direction = float3(0.0f, 0.0f, 1.0f);
    r.min_distance = 0.0f;
    r.max_distance = 100.0f;

    intersector<instancing, triangle_data, world_space_data> isect;
    auto const hit = tid == 0 ? isect.intersect(r, b.scene, 0xFF, t.hit_type0)
                              : isect.intersect(r, b.scene, 0xFF, t.hit_type1);

    float payload = 0.0f;
    if (hit.type == intersection_type::none)
        t.miss[0](payload);
    else
        t.closest_hit[0](payload, hit.distance);

    b.out[tid] = payload;
}
)";

[[nodiscard]] sg::compiled_shader ray_type_shader(sg::shader_stage stage, cc::string entry_point)
{
    auto const source = cc::string_view(k_ray_type_msl);
    auto shader = sg::compiled_shader{};
    shader.stage = stage;
    shader.format = sg::shader_format::msl;
    shader.entry_point = cc::move(entry_point);
    auto blob = cc::pinned_data<byte>::create_uninitialized(source.size());
    cc::memcpy(blob.data(), source.data(), size_t(source.size()));
    shader.bytecode = cc::pinned_data<byte const>(cc::move(blob));
    shader.workgroup_size = sg::compute_dimensions{.x = 1, .y = 1, .z = 1};
    return shader;
}
} // namespace

ASYNC_TEST("sg metal - each ray type traces through its own intersection table")
{
    auto const ctx = mtl::test::make_context();
    if (ctx == nullptr)
        SKIP("no metal 4 device on this host");

    // Geometry 0 is out of the ray's path; geometry 1 is the fixture triangle.
    // Non-opaque, because traversal consults an any-hit only on non-opaque geometry.
    constexpr float k_two_triangles[18] = {
        10, 10, 0, 11, 10, 0, 10, 11, 0, // geometry 0
        0,  0,  0, 1,  0,  0, 0,  1,  0, // geometry 1
    };
    auto const vertices = ctx->persistent.create_raw_buffer(
        isize(sizeof(k_two_triangles)), sg::buffer_usage::accel_structure_build_input | sg::buffer_usage::copy_dst);
    auto upload = ctx->create_command_list();
    upload->upload.bytes_to_buffer(vertices, cc::as_bytes(cc::span<float const>(k_two_triangles)));
    ctx->submit_command_list(cc::move(upload));

    // Handles and rows first, since the rows decide the instance's offset; the pipeline follows the scene's layout.
    auto desc = sg::raytracing_pipeline_description{};
    auto const raygen = desc.add_raygen_shader(ray_type_shader(sg::shader_stage::raygen, "raygen_ray_types"));
    auto const miss = desc.add_miss_shader(ray_type_shader(sg::shader_stage::miss, "miss_marker"));
    auto const accept
        = desc.add_hit_shader({.closest_hit = ray_type_shader(sg::shader_stage::closest_hit, "closest_hit_marker")});
    auto const reject
        = desc.add_hit_shader({.closest_hit = ray_type_shader(sg::shader_stage::closest_hit, "closest_hit_marker"),
                               .any_hit = ray_type_shader(sg::shader_stage::any_hit, "any_hit_reject")});

    // Records: 0 and 1 reject, 2 and 3 reject, 4 accepts, 5 rejects.
    // The instance takes row 1's offset, 2, so geometry 1 reads slot 2 + 1 * 2 = 4 in every table:
    // record 4 through ray type 0's table, and record 5 through ray type 1's.
    auto table_desc = sg::raytracing_shader_table_description{.ray_count = 2};
    auto const raygen_slot = table_desc.add_raygen_shader(raygen);
    (void)table_desc.add_miss_shader(miss);
    sg::hit_shader_handle const rejects[2] = {reject, reject};
    sg::hit_shader_handle const accepts_type0[2] = {accept, reject};
    (void)table_desc.add_hit_row(rejects);
    auto const instance_row = table_desc.add_hit_row(rejects);
    (void)table_desc.add_hit_row(accepts_type0);

    sg::blas_triangles const geometries[2] = {
        {.vertices = vertices, .vertex_count = 3, .is_opaque = false},
        {.vertices = vertices, .vertex_count = 3, .vertex_offset_in_bytes = 9 * isize(sizeof(float)), .is_opaque = false},
    };
    auto cmd = ctx->create_command_list();
    auto const blas = cmd->raytracing.build_blas(cc::span<sg::blas_triangles const>(geometries),
                                                 sg::accel_build_flag::fast_trace, 2);
    auto const instance = sg::tlas_instance{.blas = blas, .hit_group_offset = u32(instance_row)};
    auto const tlas = cmd->raytracing.build_tlas(cc::span<sg::tlas_instance const>(&instance, 1));
    ctx->submit_command_list(cc::move(cmd));

    auto const scene = finish_scene(ctx, tlas);
    auto const group = bind_scene(ctx, scene);

    desc.layout = scene.pipeline_layout;
    auto pipeline = ctx->create_metal_raytracing_pipeline(desc, sg::lifetime_scope::persistent);
    REQUIRE(pipeline.has_value()).context(pipeline.has_error() ? pipeline.error().to_string() : cc::string());

    table_desc.pipeline = pipeline.value();
    auto table = ctx->create_metal_raytracing_shader_table(table_desc, sg::lifetime_scope::persistent);
    REQUIRE(table.has_value()).context(table.has_error() ? table.error().to_string() : cc::string());
    CHECK(table.value()->offset_of(instance_row) == 2u);

    auto trace = ctx->create_command_list();
    trace->raytracing.bind_pipeline(*pipeline.value());
    trace->raytracing.bind_group(0, *group);
    trace->raytracing.dispatch_rays(*table.value(), raygen_slot, int(k_thread_count), 1, 1);
    auto future = trace->download.bytes_from_buffer(scene.out, 0, scene.out->size_in_bytes());
    ctx->submit_command_list(cc::move(trace));
    co_await ctx->idle_completion();

    auto const bytes = future.try_get_bytes();
    REQUIRE(bytes.has_value());
    auto const* const values = reinterpret_cast<float const*>(bytes.value().data());

    // A hit on thread 1 would mean both ray types used one table; a miss on thread 0 would mean the BLAS ignored its stride.
    CHECK(values[0] == k_triangle_distance)
        .context(cc::format("ray type 0 read {}, expected record 4 to accept the hit", values[0]));
    CHECK(values[1] == k_miss).context(cc::format("ray type 1 read {}, expected record 5 to reject the hit", values[1]));
}

namespace
{
/// Records a trace through a shader table too short for its BLAS's geometries, and hands the list to `finish`.
/// A BLAS of `geometry_count` geometries is built with the default stride, under a table of two ray types and one row.
/// Only the last geometry is in the rays' path, so on metal geometry `geometry_count - 1` reaches record
/// `geometry_count - 1 + ray type` of a table holding 2, and submitting the list calls past the table's end.
/// Every resource the trace names lives until `finish` returns.
void record_short_table_trace(mtl::metal_context_handle const& ctx,
                              int geometry_count,
                              cc::function_ref<void(std::unique_ptr<sg::command_list>)> finish)
{
    CC_ASSERT(geometry_count >= 2, "a single geometry reaches the same records whatever its stride");
    constexpr float k_out_of_path[9] = {10, 10, 0, 11, 10, 0, 10, 11, 0};
    auto triangles = cc::vector<float>();
    for (auto g = 0; g < geometry_count - 1; ++g)
        triangles.push_back_range(cc::span<float const>(k_out_of_path));
    triangles.push_back_range(cc::span<float const>(k_triangle));
    auto const vertices
        = ctx->persistent.create_raw_buffer(triangles.size() * isize(sizeof(float)),
                                            sg::buffer_usage::accel_structure_build_input | sg::buffer_usage::copy_dst);
    auto upload = ctx->create_command_list();
    upload->upload.bytes_to_buffer(vertices, cc::as_bytes(cc::span<float const>(triangles)));
    ctx->submit_command_list(cc::move(upload));

    auto desc = sg::raytracing_pipeline_description{};
    auto const raygen = desc.add_raygen_shader(ray_type_shader(sg::shader_stage::raygen, "raygen_ray_types"));
    auto const miss = desc.add_miss_shader(ray_type_shader(sg::shader_stage::miss, "miss_marker"));
    auto const accept
        = desc.add_hit_shader({.closest_hit = ray_type_shader(sg::shader_stage::closest_hit, "closest_hit_marker")});

    auto table_desc = sg::raytracing_shader_table_description{.ray_count = 2};
    auto const raygen_slot = table_desc.add_raygen_shader(raygen);
    (void)table_desc.add_miss_shader(miss);
    sg::hit_shader_handle const row[2] = {accept, accept};
    auto const instance_row = table_desc.add_hit_row(row);

    auto geometries = cc::vector<sg::blas_triangles>();
    for (auto g = 0; g < geometry_count; ++g)
        geometries.push_back(
            {.vertices = vertices, .vertex_count = 3, .vertex_offset_in_bytes = g * 9 * isize(sizeof(float))});
    auto cmd = ctx->create_command_list();
    auto const blas = cmd->raytracing.build_blas(cc::span<sg::blas_triangles const>(geometries));
    auto const instance = sg::tlas_instance{.blas = blas, .hit_group_offset = u32(instance_row)};
    auto const tlas = cmd->raytracing.build_tlas(cc::span<sg::tlas_instance const>(&instance, 1));
    ctx->submit_command_list(cc::move(cmd));

    // Through the context's scope rather than `bind_scene`, since the scope is what records the tlas for the check.
    auto const scene = finish_scene(ctx, tlas);
    sg::named_view const views[2] = {
        {.name = "scene", .view = scene.tlas->as_view()},
        {.name = "out",
         .view = scene.out->as_raw_readwrite({.offset = 0, .size = scene.out->size_in_bytes()}, isize(sizeof(float)))},
    };
    auto const group = ctx->persistent.create_binding_group(scene.layout, views);

    desc.layout = scene.pipeline_layout;
    auto pipeline = ctx->create_metal_raytracing_pipeline(desc, sg::lifetime_scope::persistent);
    REQUIRE(pipeline.has_value()).context(pipeline.has_error() ? pipeline.error().to_string() : cc::string());
    table_desc.pipeline = pipeline.value();
    auto table = ctx->create_metal_raytracing_shader_table(table_desc, sg::lifetime_scope::persistent);
    REQUIRE(table.has_value()).context(table.has_error() ? table.error().to_string() : cc::string());

    auto trace = ctx->create_command_list();
    trace->raytracing.bind_pipeline(*pipeline.value());
    trace->raytracing.bind_group(0, *group);
    trace->raytracing.dispatch_rays(*table.value(), raygen_slot, int(k_thread_count), 1, 1);
    finish(cc::move(trace));
}
} // namespace

// The bug the hit-record check exists for, as an application first wrote it.
// It is caught at record time and the dispatch is skipped, so submitting the list loses nothing.
// Without the checks, as in a release build, the submit would reach past the table, so it is not made there.
ASYNC_TEST("sg metal - a shader table too short for a BLAS's geometries is logged by default")
{
    auto const ctx = mtl::test::make_context();
    if (ctx == nullptr)
        SKIP("no metal 4 device on this host");

    // A fresh context, so this is the default rather than a switch the test turned on.
    // A wrong record is undefined behavior, not a portability matter, so the checks follow CC_ASSERT.
    CHECK(ctx->hit_record_checks() == (CC_ASSERT_ENABLED != 0));
    CHECK(!ctx->portability_checks());

#if CC_ASSERT_ENABLED
    nx::expect_error("built with hit_record_stride 1, and the shader table traces 2 ray types", nx::exactly(1));
    nx::expect_error("skipped a dispatch whose hit records reach past the shader table's end", nx::exactly(1));
    record_short_table_trace(
        ctx, 2, [&](std::unique_ptr<sg::command_list> trace) { ctx->submit_command_list(cc::move(trace)); });
    co_await ctx->idle_completion();
    CHECK(!ctx->is_device_lost());
#endif
    co_return;
}

// A probe rather than a test, run by name and alone: it means to fault the GPU, after which the system refuses this
// process the GPU.
// On an Apple M4 it has not faulted, at 2 geometries or at 4096, and then logs that no loss happened.
// What it answers is whether a fault on one queue stops the process's other queues.
// A loss leaks every in-flight epoch's command allocators rather than reset them, since it is not known whether a fault
// stops every queue, and this probe is what would answer that.
// A second queue is held back by a wait the CPU releases once the loss is in, and it then signals an event; the log
// says whether that signal ever arrived, and so whether the system stopped that queue too.
ASYNC_TEST("sg metal - a real fault stops every queue of the process", nx::config::disabled)
{
    auto const ctx = mtl::test::make_context();
    if (ctx == nullptr)
        SKIP("no metal 4 device on this host");
    ctx->set_hit_record_checks(false); // so nothing logs the record this probe faults on

    auto* const gate = ctx->device()->newSharedEvent();
    auto* const other_done = ctx->device()->newSharedEvent();
    auto* const same_done = ctx->device()->newSharedEvent();
    REQUIRE(gate != nullptr);
    REQUIRE(other_done != nullptr);
    REQUIRE(same_done != nullptr);

    auto* const queue_descriptor = MTL4::CommandQueueDescriptor::alloc()->init();
    NS::Error* error = nullptr;
    auto* const other = ctx->device()->newMTL4CommandQueue(queue_descriptor, &error);
    queue_descriptor->release();
    REQUIRE(other != nullptr);
    other->wait(gate, 1);
    other->signalEvent(other_done, 1);

    // Far past the table's end, since a record just past it can land in padding and fault nothing.
    record_short_table_trace(
        ctx, 4096, [&](std::unique_ptr<sg::command_list> trace) { ctx->submit_command_list(cc::move(trace)); });
    ctx->queue()->signalEvent(same_done, 1);

    // A wait on a condition with a deadline, since a probe that hangs answers nothing.
    for (auto i = 0; i < 100 && !ctx->is_device_lost(); ++i)
        (void)gate->waitUntilSignaledValue(2, 100);
    CC_LOG_INFO("device lost after the fault: {}", ctx->is_device_lost());

    gate->setSignaledValue(1);
    CC_LOG_INFO("the faulting queue signalled after the fault: {}", same_done->waitUntilSignaledValue(1, 5000));
    CC_LOG_INFO("another queue of this process signalled after the fault: {}",
                other_done->waitUntilSignaledValue(1, 5000));
    for (auto const& e : ctx->take_pending_errors())
        CC_LOG_INFO("deferred error: {}", e.message);

    co_await ctx->idle_completion();
    other->release();
    same_done->release();
    other_done->release();
    gate->release();
}
