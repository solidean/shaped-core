#include "../shaders/shader_fixtures.hh"

#include <clean-core/container/vector.hh>
#include <clean-core/string/format.hh>
#include <clean-core/thread/async_coroutine.hh>
#include <nexus/async-test.hh>
#include <sg_test_sgl_shaders.hh>
#include <shaped-graphics/command_list/command_list.hh>
#include <shaped-graphics/command_list/raytracing.hh>
#include <shaped-graphics/context/context.hh>
#include <shaped-graphics/context/known_issues.hh>
#include <shaped-graphics/raytracing/acceleration_structure.hh>
#include <shaped-graphics/raytracing/raytracing_pipeline.hh>
#include <shaped-graphics/raytracing/raytracing_shader_table.hh>
#include <shaped-shader-library/raytracing_pipeline.hh>

using namespace cc::primitive_defines;

namespace shaders = sg::test::sgl_shaders;

// raytracing_query_loop.sgl: a raygen steps through a query's candidates, then traces a ray.
// NVIDIA's dx12 driver 610.88 reads the nearest t carried out of the loop as 0, whatever the loop's shape
// (docs/bugs-external/nvidia-d3d12-ray-query-loop-value-lost). SGL has no workaround for it: both tests skip there by
// the known issue, a WORKAROUND to remove once a fixed driver is out, when they must pass.
// The scene is one non-opaque quad over [0, 1]² at z = 1, which every cell's ray crosses once.

namespace
{
constexpr int grid = 8;

/// Runs `symbol`'s pipeline over the grid and names the first cell that is not (1, 1.0, 2.0); empty where none is.
template <class Pipeline>
cc::shared_async<cc::string> first_wrong_cell(sg::context_handle ctx, Pipeline const& symbol)
{
    // a helper is an unhomed async: it moves to where the device lives before its first bound call
    if (auto* const home = ctx->device_home())
        co_await cc::async_resume_on(*home);

    auto const pipeline = co_await ctx->cached.acquire_raytracing_pipeline(co_await symbol.description(*ctx));
    if (pipeline == nullptr)
        co_return cc::string("the pipeline did not build");
    auto table_desc = Pipeline::table_description(pipeline);
    auto const row = Pipeline::add_row(table_desc, Pipeline::hit_groups_t::surface);
    auto const table = ctx->uncached.create_raytracing_shader_table(table_desc);
    if (table == nullptr)
        co_return cc::string("the shader table did not build");

    float const vertices[] = {0, 0, 1, 1, 0, 1, 0, 1, 1, 1, 0, 1, 1, 1, 1, 0, 1, 1};
    auto const input = ctx->persistent.create_buffer_from_data(vertices, sg::buffer_usage::accel_structure_build_input);
    auto const cells
        = ctx->persistent.create_buffer_from_data(cc::vector<tg::vec4f>::create_defaulted(grid * grid),
                                                  sg::buffer_usage::readwrite_buffer | sg::buffer_usage::copy_src);

    auto cmd = ctx->create_command_list();
    auto const triangles = sg::blas_triangles{.vertices = input.raw(), .vertex_count = 6, .is_opaque = false};
    auto const blas = cmd->raytracing.build_blas(cc::span<sg::blas_triangles const>(&triangles, 1),
                                                 sg::accel_build_flag::fast_trace, Pipeline::ray_count);
    sg::tlas_instance const instances[] = {{.blas = blas, .instance_id = 1, .hit_group_offset = table->offset_of(row)}};
    auto const tlas = cmd->raytracing.build_tlas(instances);

    auto const layout = ctx->cached.acquire_binding_group_layout<shaders::raytracing_query_loop::looped>();
    auto const group = ctx->transient.create_binding_group(
        *cmd, layout,
        shaders::raytracing_query_loop::looped{.world = tlas->as_view(), .cells = cells.as_readwrite_buffer()});
    cmd->raytracing.bind_pipeline(*pipeline);
    cmd->raytracing.bind_group(0, *group);
    cmd->raytracing.dispatch_rays(*table, sg::raygen_index(0), grid, grid);
    auto const cells_back = cmd->download.data_from_buffer(cells);
    ctx->submit_command_list(cc::move(cmd));

    auto const got = co_await cells_back.data();
    if (got.size() != grid * grid)
        co_return cc::string("the results came back short");
    auto wrong = 0;
    auto first = cc::string();
    for (auto i = 0; i < grid * grid; ++i)
    {
        auto const& c = got[i];
        if (c[0] == 1 && tg::abs(c[1] - 1.0f) < 1e-4f && c[2] == 2)
            continue;
        if (wrong++ == 0)
            first = cc::format("cell ({}, {}): count {}, nearest t {}, traced {}", i % grid, i / grid, c[0], c[1], c[2]);
    }
    if (wrong == 0)
        co_return cc::string();
    co_return cc::format("{} of {} cells wrong, the first {}", wrong, grid * grid, first);
}
} // namespace

ASYNC_INVOCABLE_TEST("sg - an SGL raygen's candidate loop carries its values out to a trace after it",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!sg_test::shaders_reach(*ctx))
        SKIP("no compiler builds this binary's shaders into a format this context accepts");
    if (!ctx->supports(sg::feature::raytracing_pipeline))
        SKIP("this device has no ray-tracing pipelines");
    // WORKAROUND for an NVIDIA driver defect (docs/bugs-external/nvidia-d3d12-ray-query-loop-value-lost): remove the
    // skip once a fixed driver is out, and the test must pass then
    if (auto const* issue = sg::known_issue_affecting(*ctx, "nvidia-d3d12-ray-query-loop-value-lost"))
        nx::skip_known_issue(issue->id, issue->symptom);

    CHECK(co_await first_wrong_cell(ctx, shaders::raytracing_query_loop::nearest_path) == "");
}

ASYNC_INVOCABLE_TEST("sg - an SGL raygen's candidate loop that can break carries its values out to a trace after it",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!sg_test::shaders_reach(*ctx))
        SKIP("no compiler builds this binary's shaders into a format this context accepts");
    if (!ctx->supports(sg::feature::raytracing_pipeline))
        SKIP("this device has no ray-tracing pipelines");
    // WORKAROUND for an NVIDIA driver defect (docs/bugs-external/nvidia-d3d12-ray-query-loop-value-lost): remove the
    // skip once a fixed driver is out, and the test must pass then
    if (auto const* issue = sg::known_issue_affecting(*ctx, "nvidia-d3d12-ray-query-loop-value-lost"))
        nx::skip_known_issue(issue->id, issue->symptom);

    CHECK(co_await first_wrong_cell(ctx, shaders::raytracing_query_loop::capped_path) == "");
}
