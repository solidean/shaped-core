#include "../shaders/shader_fixtures.hh"

#include <clean-core/container/vector.hh>
#include <clean-core/thread/async_coroutine.hh>
#include <nexus/async-test.hh>
#include <nexus/test.hh>
#include <sg_test_sgl_shaders.hh>
#include <shaped-graphics/backends/vulkan/vulkan_context.hh>
#include <shaped-graphics/command_list/command_list.hh>
#include <shaped-graphics/command_list/raytracing.hh>
#include <shaped-graphics/context/context.hh>
#include <shaped-graphics/raytracing/acceleration_structure.hh>

using namespace cc::primitive_defines;

namespace shaders = sg::test::sgl_shaders;

// A dropped list's command buffer goes back to its pool ended.
// Intel's driver breaks the next recording in a pool reset while recording once what that referenced is destroyed:
// docs/bugs-external/intel-vulkan-reset-while-recording-corrupts-next-recording.
// Each step below is what puts the trace's list into the pool of the dropped one: free pools are reused last in, first out.

ASYNC_TEST("sg vulkan - the list that reuses a dropped list's pool traces the BLAS it builds")
{
    auto made = sg::create_vulkan_context({.enable_validation_layers = true, .enable_sync_validation = true});
    if (made.has_error())
        SKIP("no vulkan device");
    auto const ctx = made.value();
    if (!sg_test::shaders_reach(*ctx))
        SKIP("no compiler builds this binary's shaders into a format this context accepts");
    if (!ctx->supports(sg::feature::ray_query))
        SKIP("this device has no ray queries");
    auto const pipeline = co_await shaders::raytracing::trace_cells_opaque.acquire_pipeline(*ctx);

    // a pool still in flight, so the dropped list below takes a fresh one
    {
        auto cmd = ctx->create_command_list();
        ctx->submit_command_list(cc::move(cmd));
        co_await ctx->idle_completion();
    }

    // a BLAS build that never runs, whose structure and storage are destroyed once its epoch retires
    {
        float const one[] = {0, 0, 0, 1, 0, 0, 0, 1, 0};
        auto const vertices = ctx->persistent.create_buffer_from_data(one, sg::buffer_usage::accel_structure_build_input);
        auto const triangle = sg::blas_triangles{.vertices = vertices.raw(), .vertex_count = 3};
        auto cmd = ctx->create_command_list();
        (void)cmd->raytracing.build_blas(cc::span<sg::blas_triangles const>(&triangle, 1));
        ctx->drop_command_list(cc::move(cmd));
        co_await ctx->idle_completion();
    }

    // the first pool retires, and lands on top of the dropped one
    ctx->advance_epoch();
    co_await ctx->idle_completion();

    constexpr auto grid = 8;
    float const square[] = {0, 0, 0, 4, 0, 0, 0, 4, 0, 4, 0, 0, 4, 4, 0, 0, 4, 0};
    auto const input = ctx->persistent.create_buffer_from_data(square, sg::buffer_usage::accel_structure_build_input);
    auto const usage = sg::buffer_usage::readwrite_buffer | sg::buffer_usage::copy_src;
    auto const hits
        = ctx->persistent.create_buffer_from_data(cc::vector<tg::vec4f>::create_defaulted(grid * grid), usage);
    auto const ids = ctx->persistent.create_buffer_from_data(cc::vector<tg::vec4i>::create_defaulted(grid * grid), usage);
    co_await ctx->idle_completion();

    auto other = ctx->create_command_list(); // takes the retired pool
    auto cmd = ctx->create_command_list();   // takes the dropped list's
    auto const triangles = sg::blas_triangles{.vertices = input.raw(), .vertex_count = 6};
    auto const blas = cmd->raytracing.build_blas(cc::span<sg::blas_triangles const>(&triangles, 1));
    sg::tlas_instance const instances[] = {
        {.blas = blas, .instance_id = 10},
        {.blas = blas, .transform = {1, 0, 0, 4, 0, 1, 0, 0, 0, 0, 1, 2}, .instance_id = 20},
    };
    auto const tlas = cmd->raytracing.build_tlas(instances);
    auto const group = ctx->transient.create_binding_group(
        *cmd, ctx->cached.acquire_binding_group_layout<shaders::raytracing::scene>(),
        shaders::raytracing::scene{.world = tlas->as_view(),
                                   .hits = hits.as_readwrite_buffer(),
                                   .ids = ids.as_readwrite_buffer()});
    cmd->compute.bind_pipeline(*pipeline);
    cmd->compute.bind_group(0, *group);
    cmd->compute.dispatch_threads(grid, grid);
    auto const back = cmd->download.data_from_buffer(ids);
    ctx->submit_command_list(cc::move(other));
    ctx->submit_command_list(cc::move(cmd));
    ctx->advance_epoch();

    // the lower half of the grid falls on the two instances, the upper half on nothing
    auto const got = co_await back.data();
    REQUIRE(got.size() == grid * grid);
    auto hit = 0;
    for (auto const& i : got)
        hit += i[0] == 1 ? 1 : 0;
    CHECK(hit == grid * grid / 2);
    co_await ctx->idle_completion();
    CHECK(!ctx->is_device_lost());
}
