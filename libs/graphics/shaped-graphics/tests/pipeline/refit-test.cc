#include "../shaders/shader_fixtures.hh"

#include <clean-core/container/vector.hh>
#include <clean-core/string/format.hh>
#include <clean-core/thread/async_coroutine.hh>
#include <nexus/async-test.hh>
#include <sg_test_sgl_shaders.hh>
#include <shaped-graphics/command_list/command_list.hh>
#include <shaped-graphics/command_list/raytracing.hh>
#include <shaped-graphics/compute/compute_pipeline.hh>
#include <shaped-graphics/context/context.hh>
#include <shaped-graphics/context/known_issues.hh>
#include <shaped-graphics/memory/memory_heap.hh>
#include <shaped-graphics/raytracing/acceleration_structure.hh>

using namespace cc::primitive_defines;

namespace shaders = sg::test::sgl_shaders;

// refit_blas and compact_blas against raytracing.sgl's inline traces, on every backend with ray queries.
//
// One list traces the scene, refits its BLAS from vertices lifted by 2, builds the TLAS again and traces once more.
// The first trace must see the BLAS as built and the second as refit, so the refit is ordered after the trace before it.
// A compacted copy must trace as its source, and its source as before.

namespace
{
constexpr int grid = 8;
constexpr auto updatable = sg::accel_build_flag::fast_trace | sg::accel_build_flag::allow_update;

/// What one trace of the grid reads back.
struct grid_readback
{
    sg::data_future<tg::vec4f> hits;
    sg::data_future<tg::vec4i> ids;
};

/// The buffers one trace of the grid writes.
struct grid_buffers
{
    sg::buffer<tg::vec4f> hits;
    sg::buffer<tg::vec4i> ids;
};

/// Records a trace of `tlas` over the grid into fresh buffers.
grid_buffers record_dispatch(sg::context_handle const& ctx,
                             sg::command_list& cmd,
                             sg::compute_pipeline const& pipeline,
                             sg::tlas_handle const& tlas)
{
    auto const usage = sg::buffer_usage::readwrite_buffer | sg::buffer_usage::copy_src;
    auto out = grid_buffers{
        .hits = ctx->persistent.create_buffer_from_data(cc::vector<tg::vec4f>::create_defaulted(grid * grid), usage),
        .ids = ctx->persistent.create_buffer_from_data(cc::vector<tg::vec4i>::create_defaulted(grid * grid), usage),
    };
    auto const layout = ctx->cached.acquire_binding_group_layout<shaders::raytracing::scene>();
    auto const group
        = ctx->transient.create_binding_group(cmd, layout,
                                              shaders::raytracing::scene{.world = tlas->as_view(),
                                                                         .hits = out.hits.as_readwrite_buffer(),
                                                                         .ids = out.ids.as_readwrite_buffer()});
    cmd.compute.bind_pipeline(pipeline);
    cmd.compute.bind_group(0, *group);
    cmd.compute.dispatch_threads(grid, grid);
    return out;
}

/// Records a trace of `tlas` over the grid, and the downloads of what it wrote.
grid_readback record_trace(sg::context_handle const& ctx,
                           sg::command_list& cmd,
                           sg::compute_pipeline const& pipeline,
                           sg::tlas_handle const& tlas)
{
    auto const out = record_dispatch(ctx, cmd, pipeline, tlas);
    return {.hits = cmd.download.data_from_buffer(out.hits), .ids = cmd.download.data_from_buffer(out.ids)};
}

/// Checks that every cell of the square's lower rows is hit at `t`, by instance 0 (id 10) below x = 4.
cc::shared_async<cc::unit> check_square_at(grid_readback back, float t)
{
    auto const got_hits = co_await back.hits.data();
    auto const got_ids = co_await back.ids.data();
    REQUIRE(got_hits.size() == grid * grid);
    REQUIRE(got_ids.size() == grid * grid);
    for (auto y = 0; y < grid / 2; ++y)
        for (auto x = 0; x < grid / 2; ++x)
        {
            auto const at = y * grid + x;
            auto const where = cc::format("cell ({}, {})", x, y);
            CHECK(got_ids[at][0] == 1).context(where);
            CHECK(got_ids[at][1] == 10).context(where);
            CHECK(tg::abs(got_hits[at][0] - t) < 1e-4f).context(where);
        }
    co_return;
}
} // namespace

ASYNC_INVOCABLE_TEST("sg - a refit moves what a trace hits, and a trace recorded before it in the same list sees the "
                     "BLAS as built",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!sg_test::shaders_reach(*ctx))
        SKIP("no compiler builds this binary's shaders into a format this context accepts");
    if (!ctx->supports(sg::feature::ray_query))
        SKIP("this device has no ray queries");
    auto const pipeline = co_await shaders::raytracing::trace_cells_opaque.acquire_pipeline(*ctx);
    if (auto* const home = ctx->device_home())
        co_await cc::async_resume_on(*home);

    // the square of ray-query-test.cc, and the same square lifted to z = 2
    float const vertices[] = {0, 0, 0, 4, 0, 0, 0, 4, 0, 4, 0, 0, 4, 4, 0, 0, 4, 0};
    float const lifted[] = {0, 0, 2, 4, 0, 2, 0, 4, 2, 4, 0, 2, 4, 4, 2, 0, 4, 2};
    auto const input = ctx->persistent.create_buffer_from_data(vertices, sg::buffer_usage::accel_structure_build_input);
    auto const lifted_input
        = ctx->persistent.create_buffer_from_data(lifted, sg::buffer_usage::accel_structure_build_input);

    auto cmd = ctx->create_command_list();
    auto const built = sg::blas_triangles{.vertices = input.raw(), .vertex_count = 6};
    auto const blas = cmd->raytracing.build_blas(cc::span<sg::blas_triangles const>(&built, 1), updatable);
    REQUIRE(blas != nullptr);
    sg::tlas_instance const instances[] = {{.blas = blas, .instance_id = 10}};
    auto const before = record_trace(ctx, *cmd, *pipeline, cmd->raytracing.build_tlas(instances));

    auto const refit = sg::blas_triangles{.vertices = lifted_input.raw(), .vertex_count = 6};
    cmd->raytracing.refit_blas(*blas, cc::span<sg::blas_triangles const>(&refit, 1));
    auto const after = record_trace(ctx, *cmd, *pipeline, cmd->raytracing.build_tlas(instances));
    ctx->submit_command_list(cc::move(cmd));

    co_await check_square_at(before, 1.0f);
    co_await check_square_at(after, 3.0f);
}

ASYNC_INVOCABLE_TEST("sg - a refit of a procedural BLAS moves its boxes, and a ray through where they were misses",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!sg_test::shaders_reach(*ctx))
        SKIP("no compiler builds this binary's shaders into a format this context accepts");
    if (!ctx->supports(sg::feature::ray_query))
        SKIP("this device has no ray queries");
    if (auto const* issue = sg::known_issue_affecting(*ctx, "warp-procedural-refit-keeps-old-boxes"))
        nx::skip_known_issue(issue->id, issue->symptom);
    auto const pipeline = co_await shaders::raytracing::trace_spheres_all.acquire_pipeline(*ctx);
    if (auto* const home = ctx->device_home())
        co_await cc::async_resume_on(*home);

    // ray-query-test.cc's two boxes, each around a unit sphere, and the same boxes moved past the grid along x
    float const boxes[] = {0, 0, 0, 2, 2, 2, 2, 0, 0, 4, 2, 2};
    float const moved[] = {10, 0, 0, 12, 2, 2, 12, 0, 0, 14, 2, 2};
    auto const input = ctx->persistent.create_buffer_from_data(boxes, sg::buffer_usage::accel_structure_build_input);
    auto const moved_input
        = ctx->persistent.create_buffer_from_data(moved, sg::buffer_usage::accel_structure_build_input);

    auto const usage = sg::buffer_usage::readwrite_buffer | sg::buffer_usage::copy_src;
    auto const hits
        = ctx->persistent.create_buffer_from_data(cc::vector<tg::vec4f>::create_defaulted(grid * grid), usage);
    auto const ids = ctx->persistent.create_buffer_from_data(cc::vector<tg::vec4i>::create_defaulted(grid * grid), usage);

    auto cmd = ctx->create_command_list();
    auto const built = sg::blas_aabbs{.aabbs = input.raw(), .aabb_count = 2};
    auto const blas = cmd->raytracing.build_blas(cc::span<sg::blas_aabbs const>(&built, 1), updatable);
    REQUIRE(blas != nullptr);
    auto const refit = sg::blas_aabbs{.aabbs = moved_input.raw(), .aabb_count = 2};
    cmd->raytracing.refit_blas(*blas, cc::span<sg::blas_aabbs const>(&refit, 1));
    sg::tlas_instance const instances[] = {{.blas = blas, .instance_id = 30}};
    auto const tlas = cmd->raytracing.build_tlas(instances);

    auto const layout = ctx->cached.acquire_binding_group_layout<shaders::raytracing::sphere_scene>();
    auto const group
        = ctx->transient.create_binding_group(*cmd, layout,
                                              shaders::raytracing::sphere_scene{.world = tlas->as_view(),
                                                                                .hits = hits.as_readwrite_buffer(),
                                                                                .ids = ids.as_readwrite_buffer()});
    cmd->compute.bind_pipeline(*pipeline);
    cmd->compute.bind_group(0, *group);
    cmd->compute.dispatch_threads(grid, grid);
    auto const hits_back = cmd->download.data_from_buffer(hits);
    auto const ids_back = cmd->download.data_from_buffer(ids);
    ctx->submit_command_list(cc::move(cmd));

    // the shader's spheres stay where the boxes were built, so only a box still there could report one
    auto const got_ids = co_await ids_back.data();
    co_await hits_back.data();
    REQUIRE(got_ids.size() == grid * grid);
    for (auto at = 0; at < grid * grid; ++at)
        CHECK(got_ids[at][0] == 0).context(cc::format("cell ({}, {})", at % grid, at / grid));
}

ASYNC_INVOCABLE_TEST("sg - a refit asserts on a BLAS it cannot update, and a trace of a TLAS built before it asserts",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!ctx->supports(sg::feature::ray_query))
        SKIP("this device has no ray queries");
    if (!sg_test::shaders_reach(*ctx))
        SKIP("no compiler builds this binary's shaders into a format this context accepts");
    auto const pipeline = co_await shaders::raytracing::trace_cells_opaque.acquire_pipeline(*ctx);
    if (auto* const home = ctx->device_home())
        co_await cc::async_resume_on(*home);

    float const vertices[] = {0, 0, 0, 4, 0, 0, 0, 4, 0, 4, 0, 0, 4, 4, 0, 0, 4, 0};
    auto const input = ctx->persistent.create_buffer_from_data(vertices, sg::buffer_usage::accel_structure_build_input);
    auto const six = sg::blas_triangles{.vertices = input.raw(), .vertex_count = 6};
    auto const three = sg::blas_triangles{.vertices = input.raw(), .vertex_count = 3};
    float const box[] = {0, 0, 0, 1, 1, 1};
    auto const box_input = ctx->persistent.create_buffer_from_data(box, sg::buffer_usage::accel_structure_build_input);
    auto const one_box = sg::blas_aabbs{.aabbs = box_input.raw(), .aabb_count = 1};

    auto cmd = ctx->create_command_list();
    auto const frozen = cmd->raytracing.build_blas(cc::span<sg::blas_triangles const>(&six, 1));
    auto const blas = cmd->raytracing.build_blas(cc::span<sg::blas_triangles const>(&six, 1), updatable);

    // a BLAS built without allow_update, a geometry of another layout and one of another kind are refused
    CHECK_ASSERTS(cmd->raytracing.refit_blas(*frozen, cc::span<sg::blas_triangles const>(&six, 1)));
    CHECK_ASSERTS(cmd->raytracing.refit_blas(*blas, cc::span<sg::blas_triangles const>(&three, 1)));
    CHECK_ASSERTS(cmd->raytracing.refit_blas(*blas, cc::span<sg::blas_aabbs const>(&one_box, 1)));
    CHECK_ASSERTS(cmd->raytracing.refit_blas(*blas, cc::span<sg::blas_triangles const>()));

    // a TLAS built before the refit no longer describes the BLAS, so a trace of it is refused; one built after is not
    sg::tlas_instance const instances[] = {{.blas = blas, .instance_id = 10}};
    auto const stale = cmd->raytracing.build_tlas(instances);
    cmd->raytracing.refit_blas(*blas, cc::span<sg::blas_triangles const>(&six, 1));
    CHECK_ASSERTS(record_dispatch(ctx, *cmd, *pipeline, stale));
    auto const current = cmd->raytracing.build_tlas(instances);
    auto const traced = record_dispatch(ctx, *cmd, *pipeline, current);
    ctx->drop_command_list(cc::move(cmd));

    co_await ctx->idle_completion();
}

namespace
{
/// Whether `ctx`'s backend writes a compacted size, which every native one does.
[[nodiscard]] bool compacts(sg::context const& ctx)
{
    return ctx.backend() == sg::backend_kind::dx12 || ctx.backend() == sg::backend_kind::vulkan
        || ctx.backend() == sg::backend_kind::metal;
}

constexpr int triangles_aside = 1000;
constexpr int crowded_vertex_count = 6 + 3 * triangles_aside;

/// The refit test's square at height `z`, and a thousand small triangles far from every ray.
/// Two triangles alone compact to their build's size on NVIDIA, and then a refit of the copy says nothing about its size.
cc::vector<float> crowded_square(float z)
{
    auto out = cc::vector<float>();
    auto const add = [&](float x, float y)
    {
        out.push_back(x);
        out.push_back(y);
        out.push_back(z);
    };
    add(0, 0), add(4, 0), add(0, 4);
    add(4, 0), add(4, 4), add(0, 4);
    for (auto i = 0; i < triangles_aside; ++i)
    {
        auto const x = 100.0f + float(i % 32);
        auto const y = 100.0f + float(i / 32);
        add(x, y), add(x + 0.5f, y), add(x, y + 0.5f);
    }
    return out;
}

/// `vertex_count` vertices of triangles, built with `flags` in a list of its own, submitted, and its compacted size landed.
cc::shared_async<sg::blas_handle> built_square(sg::context_handle const& ctx,
                                               sg::buffer<float> const& input,
                                               sg::accel_build_flags flags,
                                               int vertex_count = 6)
{
    auto cmd = ctx->create_command_list();
    auto const geometry = sg::blas_triangles{.vertices = input.raw(), .vertex_count = vertex_count};
    auto blas = cmd->raytracing.build_blas(cc::span<sg::blas_triangles const>(&geometry, 1), flags);
    REQUIRE(blas != nullptr);
    ctx->submit_command_list(cc::move(cmd));
    co_await ctx->idle_completion();
    co_return blas;
}
} // namespace

ASYNC_INVOCABLE_TEST("sg - BLASes built together report each its own compacted size", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!ctx->supports(sg::feature::ray_query) || !compacts(*ctx))
        SKIP("the backend compacts no structure");

    constexpr auto compacting = sg::accel_build_flag::fast_trace | sg::accel_build_flag::allow_compaction;
    auto const input
        = ctx->persistent.create_buffer_from_data(crowded_square(0.0f), sg::buffer_usage::accel_structure_build_input);
    // each of a size of its own, the last one with no size to report
    int const counts[] = {6, 600, crowded_vertex_count, 1500};
    auto geometries = cc::vector<sg::blas_triangles>();
    for (auto const n : counts)
        geometries.push_back({.vertices = input.raw(), .vertex_count = n});
    auto builds = cc::vector<sg::blas_build>();
    for (auto i = 0; i < 4; ++i)
        builds.push_back({.geometries = cc::span<sg::blas_triangles const>(&geometries[i], 1),
                          .flags = i < 3 ? sg::accel_build_flags(compacting) : sg::accel_build_flag::fast_trace});

    auto cmd = ctx->create_command_list();
    CHECK(cmd->raytracing.build_blases({}).empty());
    auto const together = cmd->raytracing.build_blases(builds);
    REQUIRE(together.size() == 4);
    CHECK(!together[0]->compacted_size_in_bytes().has_value());
    ctx->submit_command_list(cc::move(cmd));
    co_await ctx->idle_completion();

    for (auto i = 0; i < 3; ++i)
    {
        auto const alone = co_await built_square(ctx, input, compacting, counts[i]);
        REQUIRE(together[i]->compacted_size_in_bytes().has_value());
        // metal's builds differ by a few dozen bytes from run to run, and these structures by several times their size
        auto const size = together[i]->compacted_size_in_bytes().value();
        auto const expected = alone->compacted_size_in_bytes().value();
        CHECK(size * 10 > expected * 9).dump("structure", i);
        CHECK(size * 9 < expected * 10).dump("structure", i);
    }
    CHECK(!together[3]->compacted_size_in_bytes().has_value());
    ctx->advance_epoch();
}

ASYNC_INVOCABLE_TEST("sg - a compacted BLAS traces as its source in no more memory, and its source traces on",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!sg_test::shaders_reach(*ctx))
        SKIP("no compiler builds this binary's shaders into a format this context accepts");
    if (!ctx->supports(sg::feature::ray_query))
        SKIP("this device has no ray queries");
    if (!compacts(*ctx))
        SKIP("this backend compacts nothing");
    auto const pipeline = co_await shaders::raytracing::trace_cells_opaque.acquire_pipeline(*ctx);
    if (auto* const home = ctx->device_home())
        co_await cc::async_resume_on(*home);

    float const vertices[] = {0, 0, 0, 4, 0, 0, 0, 4, 0, 4, 0, 0, 4, 4, 0, 0, 4, 0};
    auto const input = ctx->persistent.create_buffer_from_data(vertices, sg::buffer_usage::accel_structure_build_input);
    auto const source
        = co_await built_square(ctx, input, sg::accel_build_flag::fast_trace | sg::accel_build_flag::allow_compaction);
    auto const size = source->compacted_size_in_bytes();
    REQUIRE(size.has_value());
    CHECK(size.value() > 0);
    CHECK(size.value() <= source->size_in_bytes());

    auto cmd = ctx->create_command_list();
    auto const copy = cmd->raytracing.compact_blas(*source);
    REQUIRE(copy != nullptr);
    CHECK(copy->size_in_bytes() == size.value());
    CHECK(copy->geometry_count() == source->geometry_count());
    sg::tlas_instance const compacted[] = {{.blas = copy, .instance_id = 10}};
    sg::tlas_instance const original[] = {{.blas = source, .instance_id = 10}};
    auto const from_copy = record_trace(ctx, *cmd, *pipeline, cmd->raytracing.build_tlas(compacted));
    auto const from_source = record_trace(ctx, *cmd, *pipeline, cmd->raytracing.build_tlas(original));
    ctx->submit_command_list(cc::move(cmd));

    co_await check_square_at(from_copy, 1.0f);
    co_await check_square_at(from_source, 1.0f);
    // a copy is compacted already
    co_await ctx->idle_completion();
    CHECK(!copy->compacted_size_in_bytes().has_value());
}

ASYNC_INVOCABLE_TEST("sg - a compacted BLAS built to be refit is refit as its source is", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!sg_test::shaders_reach(*ctx))
        SKIP("no compiler builds this binary's shaders into a format this context accepts");
    if (!ctx->supports(sg::feature::ray_query))
        SKIP("this device has no ray queries");
    if (!compacts(*ctx))
        SKIP("this backend compacts nothing");
    auto const pipeline = co_await shaders::raytracing::trace_cells_opaque.acquire_pipeline(*ctx);
    if (auto* const home = ctx->device_home())
        co_await cc::async_resume_on(*home);

    auto const input
        = ctx->persistent.create_buffer_from_data(crowded_square(0.0f), sg::buffer_usage::accel_structure_build_input);
    auto const lifted_input
        = ctx->persistent.create_buffer_from_data(crowded_square(2.0f), sg::buffer_usage::accel_structure_build_input);
    auto const source
        = co_await built_square(ctx, input, updatable | sg::accel_build_flag::allow_compaction, crowded_vertex_count);
    REQUIRE(source->compacted_size_in_bytes().has_value());

    auto cmd = ctx->create_command_list();
    auto const copy = cmd->raytracing.compact_blas(*source);
    REQUIRE(copy != nullptr);
    CHECK(copy->allows_update());
    auto const refit = sg::blas_triangles{.vertices = lifted_input.raw(), .vertex_count = crowded_vertex_count};
    cmd->raytracing.refit_blas(*copy, cc::span<sg::blas_triangles const>(&refit, 1));
    sg::tlas_instance const instances[] = {{.blas = copy, .instance_id = 10}};
    auto const after = record_trace(ctx, *cmd, *pipeline, cmd->raytracing.build_tlas(instances));
    ctx->submit_command_list(cc::move(cmd));
    co_await check_square_at(after, 3.0f);
}

ASYNC_INVOCABLE_TEST("sg - a BLAS compacts into storage the caller placed in a heap", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!sg_test::shaders_reach(*ctx))
        SKIP("no compiler builds this binary's shaders into a format this context accepts");
    if (!ctx->supports(sg::feature::ray_query))
        SKIP("this device has no ray queries");
    if (!compacts(*ctx))
        SKIP("this backend compacts nothing");
    auto const pipeline = co_await shaders::raytracing::trace_cells_opaque.acquire_pipeline(*ctx);
    if (auto* const home = ctx->device_home())
        co_await cc::async_resume_on(*home);

    auto const input
        = ctx->persistent.create_buffer_from_data(crowded_square(0.0f), sg::buffer_usage::accel_structure_build_input);
    auto const source = co_await built_square(
        ctx, input, sg::accel_build_flag::fast_trace | sg::accel_build_flag::allow_compaction, crowded_vertex_count);
    auto const size = source->compacted_size_in_bytes();
    REQUIRE(size.has_value());
    // past the heap's start, so the offset counts
    auto const usage = sg::buffer_usage::accel_structure_storage;
    auto const heap = ctx->persistent.create_memory_heap(isize(4) << 20, sg::memory_heap_contents::buffers);
    auto const needs = heap->memory_requirements_for_buffer(size.value(), usage);
    auto const storage = heap->acquire_allocation_for_buffer(size.value(), usage, needs.alignment_in_bytes);

    auto cmd = ctx->create_command_list();
    auto const copy = cmd->raytracing.compact_blas(*source, storage);
    REQUIRE(copy != nullptr);
    sg::tlas_instance const instances[] = {{.blas = copy, .instance_id = 10}};
    auto const traced = record_trace(ctx, *cmd, *pipeline, cmd->raytracing.build_tlas(instances));
    ctx->submit_command_list(cc::move(cmd));
    co_await check_square_at(traced, 1.0f);
}

ASYNC_INVOCABLE_TEST("sg - a BLAS built without allow_compaction reports no compacted size",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!ctx->supports(sg::feature::ray_query))
        SKIP("this device has no ray queries");
    if (auto* const home = ctx->device_home())
        co_await cc::async_resume_on(*home);

    float const vertices[] = {0, 0, 0, 4, 0, 0, 0, 4, 0, 4, 0, 0, 4, 4, 0, 0, 4, 0};
    auto const input = ctx->persistent.create_buffer_from_data(vertices, sg::buffer_usage::accel_structure_build_input);
    auto const blas = co_await built_square(ctx, input, sg::accel_build_flag::fast_trace);
    CHECK(!blas->compacted_size_in_bytes().has_value());
}
