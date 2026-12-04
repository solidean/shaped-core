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

// raytracing_pipeline.sgl's `path` against ray-query-test.cc's scene: the same cells, hit through a pipeline's tables.
//
// The scene: one BLAS of two triangles over the square [0, 4]², non-opaque, so the any hits are asked.
// Triangle 0 is the half below the diagonal x + y = 4, triangle 1 the half above it, and every any hit cuts it out.
// Instance 0 (id 10) stands at z = 0, instance 1 (id 20) is moved by (4, 0, 2).
// A surface hit traces a shadow ray by (4, 0, 2), which from instance 0 lands on instance 1 and from instance 1 on
// nothing: so instance 0 is in shadow and instance 1 is lit.

namespace
{
constexpr int grid = 8;

using path_t = shaders::raytracing_pipeline::path_t;

struct expected_cell
{
    bool is_hit = false;
    int instance_id = 0;
    int primitive = 0;
    bool is_lit = false;
    float t = 0;
    float u = 0;
    float v = 0;
};

expected_cell expected_at(int x, int y)
{
    auto const px = float(x) + 0.25f;
    auto const py = float(y) + 0.5f;
    if (py >= 4)
        return {};
    auto const instance = px < 4 ? 0 : 1;
    auto const lx = instance == 0 ? px : px - 4;
    auto const primitive = lx + py < 4 ? 0 : 1;
    if (primitive == 1)
        return {};
    return {.is_hit = true,
            .instance_id = instance == 0 ? 10 : 20,
            .primitive = 0,
            .is_lit = instance == 1,
            .t = instance == 0 ? 1.0f : 3.0f,
            .u = lx / 4,
            .v = py / 4};
}
} // namespace

namespace
{
/// Traces the scene through `symbol`'s pipeline, whose raygen traces what `primary` traces, and names the first cell
/// that is not what expected_at says; empty where every one is.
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
    auto const row = Pipeline::add_row(table_desc, Pipeline::hit_groups_t::textured);
    auto const table = ctx->uncached.create_raytracing_shader_table(table_desc);
    if (table == nullptr)
        co_return cc::string("the shader table did not build");

    float const vertices[] = {0, 0, 0, 4, 0, 0, 0, 4, 0, 4, 0, 0, 4, 4, 0, 0, 4, 0};
    auto const input = ctx->persistent.create_buffer_from_data(vertices, sg::buffer_usage::accel_structure_build_input);
    auto const usage = sg::buffer_usage::readwrite_buffer | sg::buffer_usage::copy_src;
    auto const hits
        = ctx->persistent.create_buffer_from_data(cc::vector<tg::vec4f>::create_defaulted(grid * grid), usage);
    auto const ids = ctx->persistent.create_buffer_from_data(cc::vector<tg::vec4i>::create_defaulted(grid * grid), usage);

    auto cmd = ctx->create_command_list();
    auto const triangles = sg::blas_triangles{.vertices = input.raw(), .vertex_count = 6, .is_opaque = false};
    // a record per ray type, which metal bakes into the BLAS
    auto const blas = cmd->raytracing.build_blas(cc::span<sg::blas_triangles const>(&triangles, 1),
                                                 sg::accel_build_flag::fast_trace, Pipeline::ray_count);
    auto const offset = table->offset_of(row);
    sg::tlas_instance const instances[] = {
        {.blas = blas, .instance_id = 10, .hit_group_offset = offset},
        {.blas = blas, .transform = {1, 0, 0, 4, 0, 1, 0, 0, 0, 0, 1, 2}, .instance_id = 20, .hit_group_offset = offset},
    };
    auto const tlas = cmd->raytracing.build_tlas(instances);

    auto const layout = ctx->cached.acquire_binding_group_layout<shaders::raytracing_pipeline::traced>();
    auto const group
        = ctx->transient.create_binding_group(*cmd, layout,
                                              shaders::raytracing_pipeline::traced{.world = tlas->as_view(),
                                                                                   .hits = hits.as_readwrite_buffer(),
                                                                                   .ids = ids.as_readwrite_buffer()});
    cmd->raytracing.bind_pipeline(*pipeline);
    cmd->raytracing.bind_group(0, *group);
    cmd->raytracing.dispatch_rays(*table, sg::raygen_index(0), grid, grid);
    auto const hits_back = cmd->download.data_from_buffer(hits);
    auto const ids_back = cmd->download.data_from_buffer(ids);
    ctx->submit_command_list(cc::move(cmd));

    auto const got_hits = co_await hits_back.data();
    auto const got_ids = co_await ids_back.data();
    if (got_hits.size() != grid * grid || got_ids.size() != grid * grid)
        co_return cc::string("the results came back short");
    for (auto y = 0; y < grid; ++y)
        for (auto x = 0; x < grid; ++x)
        {
            auto const want = expected_at(x, y);
            auto const at = y * grid + x;
            auto const& i = got_ids[at];
            auto const& h = got_hits[at];
            auto is_right = i[0] == (want.is_hit ? 1 : 0);
            if (is_right && want.is_hit)
                is_right = i[1] == want.instance_id && i[2] == want.primitive && i[3] == (want.is_lit ? 1 : 0)
                        && tg::abs(h[0] - want.t) < 1e-4f && tg::abs(h[1] - want.u) < 1e-4f
                        && tg::abs(h[2] - want.v) < 1e-4f;
            if (!is_right)
                co_return cc::format("cell ({}, {}): hit {}, instance {}, primitive {}, lit {}, t {}, u {}, v {}", x, y,
                                     i[0], i[1], i[2], i[3], h[0], h[1], h[2]);
        }
    co_return cc::string();
}
} // namespace

ASYNC_INVOCABLE_TEST("sg - an SGL ray-tracing pipeline traces two ray types, one from the other's closest hit",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!sg_test::shaders_reach(*ctx))
        SKIP("no compiler builds this binary's shaders into a format this context accepts");
    if (!ctx->supports(sg::feature::raytracing_pipeline))
        SKIP("this device has no ray-tracing pipelines");

    auto const desc = co_await shaders::raytracing_pipeline::path.description(*ctx);
    CHECK(desc.max_recursion_depth == 2u);
    CHECK((co_await first_wrong_cell(ctx, shaders::raytracing_pipeline::path)) == "");
}

// A ray dispatch declares the buffers of every group its code touches, group 0 included: here the TLAS's group.
// An inline upload between two traces into a buffer both write is ordered after the first and before the second, and
// that costs barriers; were group 0 untracked, the list would record none, and the upload could land last.
ASYNC_INVOCABLE_TEST("sg - an inline upload between two ray dispatches into a buffer of their first group is ordered "
                     "between them",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!sg_test::shaders_reach(*ctx))
        SKIP("no compiler builds this binary's shaders into a format this context accepts");
    if (!ctx->supports(sg::feature::raytracing_pipeline))
        SKIP("this device has no ray-tracing pipelines");

    auto const pipeline
        = co_await ctx->cached.acquire_raytracing_pipeline(co_await shaders::raytracing_pipeline::path.description(*ctx));
    REQUIRE(pipeline != nullptr);
    auto table_desc = path_t::table_description(pipeline);
    auto const row = path_t::add_row(table_desc, path_t::hit_groups_t::textured);
    auto const table = ctx->uncached.create_raytracing_shader_table(table_desc);
    REQUIRE(table != nullptr);

    float const vertices[] = {0, 0, 0, 4, 0, 0, 0, 4, 0, 4, 0, 0, 4, 4, 0, 0, 4, 0};
    auto const input = ctx->persistent.create_buffer_from_data(vertices, sg::buffer_usage::accel_structure_build_input);
    auto const usage = sg::buffer_usage::readwrite_buffer | sg::buffer_usage::copy_src | sg::buffer_usage::copy_dst;
    auto const hits
        = ctx->persistent.create_buffer_from_data(cc::vector<tg::vec4f>::create_defaulted(grid * grid), usage);
    auto const ids = ctx->persistent.create_buffer_from_data(cc::vector<tg::vec4i>::create_defaulted(grid * grid), usage);
    auto const garbage = cc::vector<tg::vec4f>::create_filled(grid * grid, tg::vec4f(-7));

    // The scene, and a first trace that settles every buffer, in a list of its own so its barriers are not counted.
    auto cmd = ctx->create_command_list();
    auto const triangles = sg::blas_triangles{.vertices = input.raw(), .vertex_count = 6, .is_opaque = false};
    auto const blas = cmd->raytracing.build_blas(cc::span<sg::blas_triangles const>(&triangles, 1),
                                                 sg::accel_build_flag::fast_trace, path_t::ray_count);
    auto const offset = table->offset_of(row);
    sg::tlas_instance const instances[] = {
        {.blas = blas, .instance_id = 10, .hit_group_offset = offset},
        {.blas = blas, .transform = {1, 0, 0, 4, 0, 1, 0, 0, 0, 0, 1, 2}, .instance_id = 20, .hit_group_offset = offset},
    };
    auto const tlas = cmd->raytracing.build_tlas(instances);
    auto const group = ctx->transient.create_binding_group(
        *cmd, ctx->cached.acquire_binding_group_layout<shaders::raytracing_pipeline::traced>(),
        shaders::raytracing_pipeline::traced{.world = tlas->as_view(),
                                             .hits = hits.as_readwrite_buffer(),
                                             .ids = ids.as_readwrite_buffer()});
    cmd->raytracing.bind_pipeline(*pipeline);
    cmd->raytracing.bind_group(0, *group);
    cmd->raytracing.dispatch_rays(*table, sg::raygen_index(0), grid, grid);
    ctx->submit_command_list(cc::move(cmd));

    cmd = ctx->create_command_list();
    auto const before = ctx->metrics.stats();
    cmd->raytracing.bind_pipeline(*pipeline);
    cmd->raytracing.bind_group(0, *group);
    cmd->raytracing.dispatch_rays(*table, sg::raygen_index(0), grid, grid);
    cmd->upload.data_to_buffer(hits, cc::span<tg::vec4f const>(garbage));
    cmd->raytracing.dispatch_rays(*table, sg::raygen_index(0), grid, grid);
    ctx->submit_command_list(cc::move(cmd));
    auto const d = ctx->metrics.stats() - before;

    auto readback = ctx->create_command_list();
    auto const hits_back = readback->download.data_from_buffer(hits);
    ctx->submit_command_list(cc::move(readback));
    auto const got = co_await hits_back.data();
    REQUIRE(got.size() == grid * grid);
    // the last trace rewrites every cell, so nothing of the upload survives
    for (auto at = 0; at < grid * grid; ++at)
        CHECK(got[at][0] != -7.0f).context(cc::format("cell {}", at));

    sg_test::require_counted(d, sg::stat::buffer_barriers);
    // the upload after the first trace's writes, and the second trace after the upload
    CHECK(d[sg::stat::buffer_barriers] >= 2);
}

ASYNC_INVOCABLE_TEST("sg - an SGL trace whose flags are combined at run time traces what constant flags would",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!sg_test::shaders_reach(*ctx))
        SKIP("no compiler builds this binary's shaders into a format this context accepts");
    if (!ctx->supports(sg::feature::raytracing_pipeline))
        SKIP("this device has no ray-tracing pipelines");

    // a `has` that answered wrong, or an `&` or `|` lowered wrong, forces the rays opaque or culls them, and the cutout
    // any hit then keeps or loses cells it should not
    CHECK((co_await first_wrong_cell(ctx, shaders::raytracing_pipeline::flagged_path)) == "");
}

// `reordered_path`'s raygen asks for its invocations to be regrouped before it traces, which changes which of them run
// together and nothing they compute: a real reordering on a device with the feature, and no instruction elsewhere.
ASYNC_INVOCABLE_TEST("sg - an SGL raygen that reorders its invocations traces what it would have traced",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!sg_test::shaders_reach(*ctx))
        SKIP("no compiler builds this binary's shaders into a format this context accepts");
    if (!ctx->supports(sg::feature::raytracing_pipeline))
        SKIP("this device has no ray-tracing pipelines");

    // the reordering is in the raygen exactly where the device has it, whose compile then asks it of the pipeline
    auto const desc = co_await shaders::raytracing_pipeline::reordered_path.description(*ctx);
    REQUIRE(desc.raygen_shaders.size() == 1);
    auto const required = desc.raygen_shaders[0].required_features.value_or(sg::feature_set());
    CHECK(required.has(sg::feature::shader_execution_reordering)
          == ctx->supports(sg::feature::shader_execution_reordering));
    CHECK((co_await first_wrong_cell(ctx, shaders::raytracing_pipeline::reordered_path)) == "");
}

// `hit_reordered_path` traces into a hit object, regroups by it and a hint, then runs its shaders: on a device with
// shader execution reordering, otherwise the plain trace, and the same cells either way.
ASYNC_INVOCABLE_TEST("sg - an SGL trace that reorders by its hit traces what it would have traced",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!sg_test::shaders_reach(*ctx))
        SKIP("no compiler builds this binary's shaders into a format this context accepts");
    if (!ctx->supports(sg::feature::raytracing_pipeline))
        SKIP("this device has no ray-tracing pipelines");

    auto const desc = co_await shaders::raytracing_pipeline::hit_reordered_path.description(*ctx);
    REQUIRE(desc.raygen_shaders.size() == 1);
    auto const required = desc.raygen_shaders[0].required_features.value_or(sg::feature_set());
    CHECK(required.has(sg::feature::shader_execution_reordering)
          == ctx->supports(sg::feature::shader_execution_reordering));
    CHECK((co_await first_wrong_cell(ctx, shaders::raytracing_pipeline::hit_reordered_path)) == "");
}

// `inspected_path` reads its hit object before invoking it, and marks a cell whose closest hit was handed anything else.
ASYNC_INVOCABLE_TEST("sg - an SGL hit object says what its closest hit is then handed", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!sg_test::shaders_reach(*ctx))
        SKIP("no compiler builds this binary's shaders into a format this context accepts");
    if (!ctx->supports(sg::feature::raytracing_pipeline))
        SKIP("this device has no ray-tracing pipelines");
    if (auto const* issue = sg::known_issue_affecting(*ctx, "intel-d3d12-hit-object-pipeline-removes-device"))
        nx::skip_known_issue(issue->id, issue->symptom);

    auto const desc = co_await shaders::raytracing_pipeline::inspected_path.description(*ctx);
    REQUIRE(desc.raygen_shaders.size() == 1);
    auto const required = desc.raygen_shaders[0].required_features.value_or(sg::feature_set());
    CHECK(required.has(sg::feature::shader_execution_reordering)
          == ctx->supports(sg::feature::shader_execution_reordering));
    CHECK((co_await first_wrong_cell(ctx, shaders::raytracing_pipeline::inspected_path)) == "");
}

ASYNC_INVOCABLE_TEST("sg - SGL atomics in a raygen, a closest hit and a miss count each stage's invocations exactly",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!sg_test::shaders_reach(*ctx))
        SKIP("no compiler builds this binary's shaders into a format this context accepts");
    if (!ctx->supports(sg::feature::raytracing_pipeline))
        SKIP("this device has no ray-tracing pipelines");

    using counted_t = shaders::raytracing_pipeline::counted_path_t;
    auto const pipeline = co_await ctx->cached.acquire_raytracing_pipeline(
        co_await shaders::raytracing_pipeline::counted_path.description(*ctx));
    REQUIRE(pipeline != nullptr);
    auto table_desc = counted_t::table_description(pipeline);
    auto const row = counted_t::add_row(table_desc, counted_t::hit_groups_t::counted);
    auto const table = ctx->uncached.create_raytracing_shader_table(table_desc);
    REQUIRE(table != nullptr);

    float const vertices[] = {0, 0, 0, 4, 0, 0, 0, 4, 0, 4, 0, 0, 4, 4, 0, 0, 4, 0};
    auto const input = ctx->persistent.create_buffer_from_data(vertices, sg::buffer_usage::accel_structure_build_input);
    auto const usage = sg::buffer_usage::readwrite_buffer | sg::buffer_usage::copy_src;
    auto const hits
        = ctx->persistent.create_buffer_from_data(cc::vector<tg::vec4f>::create_defaulted(grid * grid), usage);
    auto const ids = ctx->persistent.create_buffer_from_data(cc::vector<tg::vec4i>::create_defaulted(grid * grid), usage);
    auto const counts = ctx->persistent.create_buffer_from_data(cc::vector<u32>::create_defaulted(4 + grid), usage);

    auto cmd = ctx->create_command_list();
    auto const triangles = sg::blas_triangles{.vertices = input.raw(), .vertex_count = 6, .is_opaque = false};
    auto const blas = cmd->raytracing.build_blas(cc::span<sg::blas_triangles const>(&triangles, 1),
                                                 sg::accel_build_flag::fast_trace, counted_t::ray_count);
    auto const offset = table->offset_of(row);
    sg::tlas_instance const instances[] = {
        {.blas = blas, .instance_id = 10, .hit_group_offset = offset},
        {.blas = blas, .transform = {1, 0, 0, 4, 0, 1, 0, 0, 0, 0, 1, 2}, .instance_id = 20, .hit_group_offset = offset},
    };
    auto const tlas = cmd->raytracing.build_tlas(instances);
    auto const traced = ctx->transient.create_binding_group(
        *cmd, ctx->cached.acquire_binding_group_layout<shaders::raytracing_pipeline::traced>(),
        shaders::raytracing_pipeline::traced{.world = tlas->as_view(),
                                             .hits = hits.as_readwrite_buffer(),
                                             .ids = ids.as_readwrite_buffer()});
    auto const tallies = ctx->transient.create_binding_group(
        *cmd, ctx->cached.acquire_binding_group_layout<shaders::raytracing_pipeline::tallies>(),
        shaders::raytracing_pipeline::tallies{.counts = counts.as_readwrite_buffer()});
    cmd->raytracing.bind_pipeline(*pipeline);
    cmd->raytracing.bind_group(0, *traced);
    cmd->raytracing.bind_group(1, *tallies);
    cmd->raytracing.dispatch_rays(*table, sg::raygen_index(0), grid, grid);
    auto const back = cmd->download.data_from_buffer(counts);
    ctx->submit_command_list(cc::move(cmd));

    auto expected_hits = 0u;
    for (auto y = 0; y < grid; ++y)
        for (auto x = 0; x < grid; ++x)
            expected_hits += expected_at(x, y).is_hit ? 1u : 0u;
    auto const got = co_await back.data();
    REQUIRE(got.size() == 4 + grid);
    CHECK(got[0] == u32(grid * grid));
    CHECK(got[1] == expected_hits);
    CHECK(got[2] == u32(grid * grid) - expected_hits);
    // of the launches of one column, exactly one claimed its slot, with its row plus one
    CHECK(got[3] == u32(grid));
    for (auto x = 0; x < grid; ++x)
    {
        auto const row_plus_one = got[4 + x];
        CHECK((row_plus_one >= 1u && row_plus_one <= u32(grid))).context(cc::format("column {}", x));
    }
}

// The same scene through `pictured_path`, whose raygen stores each cell into an image and whose miss marks another:
// the ray-tracing stages a ray runs once each store into storage images as a compute stage does.
ASYNC_INVOCABLE_TEST("sg - an SGL ray-tracing pipeline's raygen and miss store into images",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!sg_test::shaders_reach(*ctx))
        SKIP("no compiler builds this binary's shaders into a format this context accepts");
    if (!ctx->supports(sg::feature::raytracing_pipeline))
        SKIP("this device has no ray-tracing pipelines");

    using pictured_t = shaders::raytracing_pipeline::pictured_path_t;
    auto const desc = co_await shaders::raytracing_pipeline::pictured_path.description(*ctx);
    auto const pipeline = co_await ctx->cached.acquire_raytracing_pipeline(desc);
    REQUIRE(pipeline != nullptr);

    auto table_desc = pictured_t::table_description(pipeline);
    auto const row = pictured_t::add_row(table_desc, pictured_t::hit_groups_t::textured);
    auto const table = ctx->uncached.create_raytracing_shader_table(table_desc);
    REQUIRE(table != nullptr);

    float const vertices[] = {0, 0, 0, 4, 0, 0, 0, 4, 0, 4, 0, 0, 4, 4, 0, 0, 4, 0};
    auto const input = ctx->persistent.create_buffer_from_data(vertices, sg::buffer_usage::accel_structure_build_input);
    auto const usage = sg::buffer_usage::readwrite_buffer | sg::buffer_usage::copy_src;
    // the traced group is bound but this raygen never reads it, so no command list waits for an upload into these
    auto const hits = ctx->persistent.create_buffer<tg::vec4f>(grid * grid, usage);
    auto const ids = ctx->persistent.create_buffer<tg::vec4i>(grid * grid, usage);
    auto const image_usage = sg::texture_usage::image | sg::texture_usage::copy_src;
    auto const picture = ctx->persistent.create_texture_2d(
        {.format = sg::pixel_format::rgba32_float, .width = grid, .height = grid, .usage = image_usage});
    auto const marks = ctx->persistent.create_texture_2d(
        {.format = sg::pixel_format::rgba32_float, .width = 1, .height = 1, .usage = image_usage});

    auto cmd = ctx->create_command_list();
    auto const triangles = sg::blas_triangles{.vertices = input.raw(), .vertex_count = 6, .is_opaque = false};
    auto const blas = cmd->raytracing.build_blas(cc::span<sg::blas_triangles const>(&triangles, 1),
                                                 sg::accel_build_flag::fast_trace, pictured_t::ray_count);
    auto const offset = table->offset_of(row);
    sg::tlas_instance const instances[] = {
        {.blas = blas, .instance_id = 10, .hit_group_offset = offset},
        {.blas = blas, .transform = {1, 0, 0, 4, 0, 1, 0, 0, 0, 0, 1, 2}, .instance_id = 20, .hit_group_offset = offset},
    };
    auto const tlas = cmd->raytracing.build_tlas(instances);

    auto const traced = ctx->transient.create_binding_group(
        *cmd, ctx->cached.acquire_binding_group_layout<shaders::raytracing_pipeline::traced>(),
        shaders::raytracing_pipeline::traced{.world = tlas->as_view(),
                                             .hits = hits.as_readwrite_buffer(),
                                             .ids = ids.as_readwrite_buffer()});
    auto const pictured = ctx->transient.create_binding_group(
        *cmd, ctx->cached.acquire_binding_group_layout<shaders::raytracing_pipeline::pictured>(),
        shaders::raytracing_pipeline::pictured{.picture = picture.as_image_view<sg::pixel_format::rgba32_float>(),
                                               .marks = marks.as_image_view<sg::pixel_format::rgba32_float>()});
    cmd->raytracing.bind_pipeline(*pipeline);
    cmd->raytracing.bind_group(0, *traced);
    cmd->raytracing.bind_group(1, *pictured);
    cmd->raytracing.dispatch_rays(*table, sg::raygen_index(0), grid, grid);
    auto const picture_back = cmd->download.bytes_from_texture(picture.raw());
    auto const marks_back = cmd->download.bytes_from_texture(marks.raw());
    ctx->submit_command_list(cc::move(cmd));

    auto const texels = co_await picture_back.bytes();
    auto const mark = co_await marks_back.bytes();
    REQUIRE(texels.size() == grid * grid * 16);
    REQUIRE(mark.size() == 16);
    auto const channel = [](cc::span<byte const> bytes, isize texel, int c)
    {
        auto v = 0.0f;
        cc::memcpy(&v, bytes.data() + texel * 16 + c * 4, 4);
        return v;
    };
    for (auto y = 0; y < grid; ++y)
        for (auto x = 0; x < grid; ++x)
        {
            auto const want = expected_at(x, y);
            auto const at = y * grid + x;
            auto const where = cc::format("cell ({}, {})", x, y);
            CHECK(channel(texels, at, 3) == (want.is_hit ? 1.0f : 0.0f)).context(where);
            if (!want.is_hit)
                continue;
            CHECK(tg::abs(channel(texels, at, 0) - want.t) < 1e-4f).context(where);
            CHECK(tg::abs(channel(texels, at, 1) - want.u) < 1e-4f).context(where);
            CHECK(tg::abs(channel(texels, at, 2) - want.v) < 1e-4f).context(where);
        }
    // the grid's upper half misses everything, so the miss ran, and stored
    CHECK(channel(mark, 0, 0) == 1.0f);
}

// The same pipeline's procedural group: one instance, id 30, of a BLAS of two boxes, each holding the unit sphere at its
// centre, and the primary rays of the grid above.
// The intersection reports each sphere's normal, which the closest hit writes where a triangle's barycentrics stand.

ASYNC_INVOCABLE_TEST("sg - an SGL ray-tracing pipeline's procedural group reports through its intersection",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!sg_test::shaders_reach(*ctx))
        SKIP("no compiler builds this binary's shaders into a format this context accepts");
    if (!ctx->supports(sg::feature::raytracing_pipeline))
        SKIP("this device has no ray-tracing pipelines");

    auto const desc = co_await shaders::raytracing_pipeline::path.description(*ctx);
    CHECK(desc.max_attribute_size == 12);
    auto const pipeline = co_await ctx->cached.acquire_raytracing_pipeline(desc);
    REQUIRE(pipeline != nullptr);

    auto table_desc = path_t::table_description(pipeline);
    (void)path_t::add_row(table_desc, path_t::hit_groups_t::textured);
    auto const row = path_t::add_row(table_desc, path_t::hit_groups_t::spheres);
    auto const table = ctx->uncached.create_raytracing_shader_table(table_desc);
    REQUIRE(table != nullptr);

    float const boxes[] = {0, 0, 0, 2, 2, 2, 2, 0, 0, 4, 2, 2};
    auto const input = ctx->persistent.create_buffer_from_data(boxes, sg::buffer_usage::accel_structure_build_input);
    auto const usage = sg::buffer_usage::readwrite_buffer | sg::buffer_usage::copy_src;
    auto const hits
        = ctx->persistent.create_buffer_from_data(cc::vector<tg::vec4f>::create_defaulted(grid * grid), usage);
    auto const ids = ctx->persistent.create_buffer_from_data(cc::vector<tg::vec4i>::create_defaulted(grid * grid), usage);

    auto cmd = ctx->create_command_list();
    auto const aabbs = sg::blas_aabbs{.aabbs = input.raw(), .aabb_count = 2};
    auto const blas = cmd->raytracing.build_blas(cc::span<sg::blas_aabbs const>(&aabbs, 1),
                                                 sg::accel_build_flag::fast_trace, path_t::ray_count);
    sg::tlas_instance const instances[] = {{.blas = blas, .instance_id = 30, .hit_group_offset = table->offset_of(row)}};
    auto const tlas = cmd->raytracing.build_tlas(instances);

    auto const layout = ctx->cached.acquire_binding_group_layout<shaders::raytracing_pipeline::traced>();
    auto const group
        = ctx->transient.create_binding_group(*cmd, layout,
                                              shaders::raytracing_pipeline::traced{.world = tlas->as_view(),
                                                                                   .hits = hits.as_readwrite_buffer(),
                                                                                   .ids = ids.as_readwrite_buffer()});
    cmd->raytracing.bind_pipeline(*pipeline);
    cmd->raytracing.bind_group(0, *group);
    cmd->raytracing.dispatch_rays(*table, sg::raygen_index(0), grid, grid);
    auto const hits_back = cmd->download.data_from_buffer(hits);
    auto const ids_back = cmd->download.data_from_buffer(ids);
    ctx->submit_command_list(cc::move(cmd));

    auto const got_hits = co_await hits_back.data();
    auto const got_ids = co_await ids_back.data();
    REQUIRE(got_hits.size() == grid * grid);
    REQUIRE(got_ids.size() == grid * grid);
    for (auto y = 0; y < grid; ++y)
        for (auto x = 0; x < grid; ++x)
        {
            auto const px = float(x) + 0.25f;
            auto const py = float(y) + 0.5f;
            auto const primitive = px < 2 ? 0 : 1;
            auto const dx = px - float(2 * primitive + 1);
            auto const dy = py - 1;
            auto const is_hit = px < 4 && dx * dx + dy * dy < 1;
            auto const at = y * grid + x;
            auto const where = cc::format("cell ({}, {})", x, y);
            CHECK(got_ids[at][0] == (is_hit ? 1 : 0)).context(where);
            if (!is_hit)
                continue;
            CHECK(got_ids[at][1] == 30).context(where);
            CHECK(got_ids[at][2] == primitive).context(where);
            CHECK(tg::abs(got_hits[at][0] - (2 - tg::sqrt(1 - dx * dx - dy * dy))) < 1e-4f).context(where);
            CHECK(tg::abs(got_hits[at][1] - dx) < 1e-4f).context(where);
            CHECK(tg::abs(got_hits[at][2] - dy) < 1e-4f).context(where);
        }
}

// Both groups in one scene: the first test's non-opaque triangles below y = 4, and the boxes moved up by 4 above it.
// A traversal then meets an any hit and an intersection in one dispatch, which neither test above asks of a backend.

ASYNC_INVOCABLE_TEST("sg - an SGL ray-tracing pipeline traces non-opaque triangles and procedural boxes in one scene",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!sg_test::shaders_reach(*ctx))
        SKIP("no compiler builds this binary's shaders into a format this context accepts");
    if (!ctx->supports(sg::feature::raytracing_pipeline))
        SKIP("this device has no ray-tracing pipelines");

    auto const desc = co_await shaders::raytracing_pipeline::path.description(*ctx);
    auto const pipeline = co_await ctx->cached.acquire_raytracing_pipeline(desc);
    REQUIRE(pipeline != nullptr);

    auto table_desc = path_t::table_description(pipeline);
    auto const textured = path_t::add_row(table_desc, path_t::hit_groups_t::textured);
    auto const spheres = path_t::add_row(table_desc, path_t::hit_groups_t::spheres);
    auto const table = ctx->uncached.create_raytracing_shader_table(table_desc);
    REQUIRE(table != nullptr);

    float const vertices[] = {0, 0, 0, 4, 0, 0, 0, 4, 0, 4, 0, 0, 4, 4, 0, 0, 4, 0};
    float const boxes[] = {0, 0, 0, 2, 2, 2, 2, 0, 0, 4, 2, 2};
    auto const triangle_input
        = ctx->persistent.create_buffer_from_data(vertices, sg::buffer_usage::accel_structure_build_input);
    auto const box_input = ctx->persistent.create_buffer_from_data(boxes, sg::buffer_usage::accel_structure_build_input);
    auto const usage = sg::buffer_usage::readwrite_buffer | sg::buffer_usage::copy_src;
    auto const hits
        = ctx->persistent.create_buffer_from_data(cc::vector<tg::vec4f>::create_defaulted(grid * grid), usage);
    auto const ids = ctx->persistent.create_buffer_from_data(cc::vector<tg::vec4i>::create_defaulted(grid * grid), usage);

    auto cmd = ctx->create_command_list();
    auto const triangles = sg::blas_triangles{.vertices = triangle_input.raw(), .vertex_count = 6, .is_opaque = false};
    auto const triangle_blas = cmd->raytracing.build_blas(cc::span<sg::blas_triangles const>(&triangles, 1),
                                                          sg::accel_build_flag::fast_trace, path_t::ray_count);
    auto const aabbs = sg::blas_aabbs{.aabbs = box_input.raw(), .aabb_count = 2};
    auto const box_blas = cmd->raytracing.build_blas(cc::span<sg::blas_aabbs const>(&aabbs, 1),
                                                     sg::accel_build_flag::fast_trace, path_t::ray_count);
    sg::tlas_instance const instances[] = {
        {.blas = triangle_blas, .instance_id = 10, .hit_group_offset = table->offset_of(textured)},
        {.blas = triangle_blas,
         .transform = {1, 0, 0, 4, 0, 1, 0, 0, 0, 0, 1, 2},
         .instance_id = 20,
         .hit_group_offset = table->offset_of(textured)},
        {.blas = box_blas,
         .transform = {1, 0, 0, 0, 0, 1, 0, 4, 0, 0, 1, 0},
         .instance_id = 30,
         .hit_group_offset = table->offset_of(spheres)},
    };
    auto const tlas = cmd->raytracing.build_tlas(instances);

    auto const layout = ctx->cached.acquire_binding_group_layout<shaders::raytracing_pipeline::traced>();
    auto const group
        = ctx->transient.create_binding_group(*cmd, layout,
                                              shaders::raytracing_pipeline::traced{.world = tlas->as_view(),
                                                                                   .hits = hits.as_readwrite_buffer(),
                                                                                   .ids = ids.as_readwrite_buffer()});
    cmd->raytracing.bind_pipeline(*pipeline);
    cmd->raytracing.bind_group(0, *group);
    cmd->raytracing.dispatch_rays(*table, sg::raygen_index(0), grid, grid);
    auto const hits_back = cmd->download.data_from_buffer(hits);
    auto const ids_back = cmd->download.data_from_buffer(ids);
    ctx->submit_command_list(cc::move(cmd));

    auto const got_hits = co_await hits_back.data();
    auto const got_ids = co_await ids_back.data();
    REQUIRE(got_hits.size() == grid * grid);
    REQUIRE(got_ids.size() == grid * grid);
    for (auto y = 0; y < grid; ++y)
        for (auto x = 0; x < grid; ++x)
        {
            auto const at = y * grid + x;
            auto const where = cc::format("cell ({}, {})", x, y);
            auto const px = float(x) + 0.25f;
            auto const py = float(y) + 0.5f;
            if (py < 4)
            {
                auto const want = expected_at(x, y);
                CHECK(got_ids[at][0] == (want.is_hit ? 1 : 0)).context(where);
                if (want.is_hit)
                    CHECK(got_ids[at][1] == want.instance_id).context(where);
                continue;
            }
            auto const primitive = px < 2 ? 0 : 1;
            auto const dx = px - float(2 * primitive + 1);
            auto const dy = py - 5;
            auto const is_hit = px < 4 && dx * dx + dy * dy < 1;
            CHECK(got_ids[at][0] == (is_hit ? 1 : 0)).context(where);
            if (is_hit)
                CHECK(got_ids[at][1] == 30).context(where);
        }
}

// `open_path` leaves every hit group to the host, which compiles one at run time from SGL it wrote: `textured`, again.
// It traces the triangle grid of the first test, so a cell sees what that test's cells see.

namespace
{
constexpr auto k_runtime_group = R"(require raytracing_pipeline

binding traced_open:
    world: acceleration_structure[.triangles]
    hits: mut buffer[float4]
    ids: mut buffer[int4]

struct radiance:
    t: float
    u: float
    v: float
    instance_id: int
    primitive: int
    is_hit: int
    is_lit: int

struct shadow:
    is_lit: bool

rays path_rays:
    surface: radiance
    occlusion: shadow

@closest_hit fun shade(h: triangle_hit, p: mut radiance){traced_open}:
    let mut s = shadow(false)
    let o = h.ray.origin + h.ray.direction * h.t
    let r = ray(origin = o, direction = vec3(4.0, 0.0, 2.0), t_min = 0.001, t_max = 2.0)
    trace(traced_open.world, r, path_rays.occlusion, mut s, flags = ray_flags.accept_first_hit_and_end_search | ray_flags.skip_closest_hit)
    p.t = h.t
    p.u = h.barycentrics.y
    p.v = h.barycentrics.z
    p.instance_id = h.instance_id
    p.primitive = h.primitive_index
    p.is_hit = 1
    if s.is_lit => p.is_lit = 1

@any_hit fun cutout(c: triangle_candidate, p: mut radiance) -> hit_decision:
    if c.primitive_index == 1 => return hit_decision.ignore
    return hit_decision.accept

@any_hit fun shadow_cutout(c: triangle_candidate, s: mut shadow) -> hit_decision:
    if c.primitive_index == 1 => return hit_decision.ignore
    return hit_decision.accept

hit_group material for path_rays:
    surface = (closest_hit = shade, any_hit = cutout)
    occlusion = (any_hit = shadow_cutout)
)";
} // namespace

ASYNC_INVOCABLE_TEST("sg - an SGL ray-tracing pipeline takes a hit group the host compiled at run time",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!sg_test::shaders_reach(*ctx))
        SKIP("no compiler builds this binary's shaders into a format this context accepts");
    if (!ctx->supports(sg::feature::raytracing_pipeline))
        SKIP("this device has no ray-tracing pipelines");

    using open_t = shaders::raytracing_open::open_path_t;
    auto const hit_shaders = co_await slib::compile_hit_group(
        ctx.get(), &sg_test::shader_fixtures(), &open_t::definition(), k_runtime_group, "material", "runtime.sgl");
    REQUIRE(hit_shaders.size() == open_t::ray_count);
    auto const desc = co_await shaders::raytracing_open::open_path.description(*ctx, {.hit_groups = hit_shaders});
    CHECK(desc.max_recursion_depth == 2u);
    auto const pipeline = co_await ctx->cached.acquire_raytracing_pipeline(desc);
    REQUIRE(pipeline != nullptr);

    auto table_desc = open_t::table_description(pipeline);
    auto const row = open_t::add_row(table_desc, open_t::first_host_hit_group);
    auto const table = ctx->uncached.create_raytracing_shader_table(table_desc);
    REQUIRE(table != nullptr);

    float const vertices[] = {0, 0, 0, 4, 0, 0, 0, 4, 0, 4, 0, 0, 4, 4, 0, 0, 4, 0};
    auto const input = ctx->persistent.create_buffer_from_data(vertices, sg::buffer_usage::accel_structure_build_input);
    auto const usage = sg::buffer_usage::readwrite_buffer | sg::buffer_usage::copy_src;
    auto const hits
        = ctx->persistent.create_buffer_from_data(cc::vector<tg::vec4f>::create_defaulted(grid * grid), usage);
    auto const ids = ctx->persistent.create_buffer_from_data(cc::vector<tg::vec4i>::create_defaulted(grid * grid), usage);

    auto cmd = ctx->create_command_list();
    auto const triangles = sg::blas_triangles{.vertices = input.raw(), .vertex_count = 6, .is_opaque = false};
    auto const blas = cmd->raytracing.build_blas(cc::span<sg::blas_triangles const>(&triangles, 1),
                                                 sg::accel_build_flag::fast_trace, open_t::ray_count);
    auto const offset = table->offset_of(row);
    sg::tlas_instance const instances[] = {
        {.blas = blas, .instance_id = 10, .hit_group_offset = offset},
        {.blas = blas, .transform = {1, 0, 0, 4, 0, 1, 0, 0, 0, 0, 1, 2}, .instance_id = 20, .hit_group_offset = offset},
    };
    auto const tlas = cmd->raytracing.build_tlas(instances);

    auto const layout = ctx->cached.acquire_binding_group_layout<shaders::raytracing_open::traced_open>();
    auto const group
        = ctx->transient.create_binding_group(*cmd, layout,
                                              shaders::raytracing_open::traced_open{.world = tlas->as_view(),
                                                                                    .hits = hits.as_readwrite_buffer(),
                                                                                    .ids = ids.as_readwrite_buffer()});
    cmd->raytracing.bind_pipeline(*pipeline);
    cmd->raytracing.bind_group(0, *group);
    cmd->raytracing.dispatch_rays(*table, sg::raygen_index(0), grid, grid);
    auto const ids_back = cmd->download.data_from_buffer(ids);
    ctx->submit_command_list(cc::move(cmd));

    auto const got_ids = co_await ids_back.data();
    REQUIRE(got_ids.size() == grid * grid);
    for (auto y = 0; y < grid; ++y)
        for (auto x = 0; x < grid; ++x)
        {
            auto const want = expected_at(x, y);
            auto const at = y * grid + x;
            auto const where = cc::format("cell ({}, {})", x, y);
            CHECK(got_ids[at][0] == (want.is_hit ? 1 : 0)).context(where);
            if (want.is_hit)
            {
                CHECK(got_ids[at][1] == want.instance_id).context(where);
                CHECK(got_ids[at][3] == (want.is_lit ? 1 : 0)).context(where);
            }
        }
}

// raytracing_callables.sgl's `apply`: thread i calls callable `i % 3` of `ops`, the module's two and then the host's.
// The host's squares, compiled at run time from its own SGL.

namespace
{
constexpr auto k_squared = "require raytracing_pipeline\n"
                           "struct operand:\n    x: float\n"
                           "@callable fun squared(v: mut operand):\n    v.x = v.x * v.x\n";
} // namespace

ASYNC_INVOCABLE_TEST("sg - an SGL ray-tracing pipeline calls the module's callables and the host's by index",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!sg_test::shaders_reach(*ctx))
        SKIP("no compiler builds this binary's shaders into a format this context accepts");
    if (!ctx->supports(sg::feature::raytracing_pipeline))
        SKIP("this device has no ray-tracing pipelines");

    using apply_t = shaders::raytracing_callables::apply_t;
    CHECK(apply_t::first_host_callable == 2);
    auto const squared = co_await slib::compile_callable(ctx.get(), &sg_test::shader_fixtures(), &apply_t::definition(),
                                                         k_squared, "squared", "squared.sgl");
    auto host = slib::raytracing_host_parts();
    host.callables.push_back(squared);
    auto const desc = co_await shaders::raytracing_callables::apply.description(*ctx, host);
    auto const pipeline = co_await ctx->cached.acquire_raytracing_pipeline(desc);
    REQUIRE(pipeline != nullptr);
    auto const table = ctx->uncached.create_raytracing_shader_table(apply_t::table_description(pipeline, host));
    REQUIRE(table != nullptr);

    constexpr auto count = 9;
    auto const usage = sg::buffer_usage::readwrite_buffer | sg::buffer_usage::copy_src;
    auto const values = ctx->persistent.create_buffer_from_data(cc::vector<tg::vec4f>::create_defaulted(count), usage);
    auto cmd = ctx->create_command_list();
    auto const layout = ctx->cached.acquire_binding_group_layout<shaders::raytracing_callables::operands>();
    auto const group = ctx->transient.create_binding_group(
        *cmd, layout, shaders::raytracing_callables::operands{.values = values.as_readwrite_buffer()});
    cmd->raytracing.bind_pipeline(*pipeline);
    cmd->raytracing.bind_group(0, *group);
    cmd->raytracing.dispatch_rays(*table, sg::raygen_index(0), count);
    auto const back = cmd->download.data_from_buffer(values);
    ctx->submit_command_list(cc::move(cmd));

    auto const got = co_await back.data();
    REQUIRE(got.size() == count);
    for (auto i = 0; i < count; ++i)
    {
        auto const x = float(i + 1);
        auto const want = i % 3 == 0 ? 2 * x : i % 3 == 1 ? -x : x * x;
        CHECK(got[i][0] == want).context(cc::format("thread {}", i));
    }
}

// raytracing_callables_used.sgl's `stepping`: its raygen uses a module, so it is checked behind the library's whole chain,
// which holds `aside_callables`'s table too.
// Thread i calls callable `i % 2` of `steps`, which starts the callable section the host's table holds: a table of a
// module the raygen never reaches moves neither (CHK-562).

ASYNC_INVOCABLE_TEST("sg - an SGL raygen that uses a module calls its own callables where its table holds them",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!sg_test::shaders_reach(*ctx))
        SKIP("no compiler builds this binary's shaders into a format this context accepts");
    if (!ctx->supports(sg::feature::raytracing_pipeline))
        SKIP("this device has no ray-tracing pipelines");

    namespace used = shaders::raytracing_callables_used;
    auto const desc = co_await used::stepping.description(*ctx);
    auto const pipeline = co_await ctx->cached.acquire_raytracing_pipeline(desc);
    REQUIRE(pipeline != nullptr);
    auto const table_description = used::stepping_t::table_description(pipeline);
    CHECK(table_description.callable.size() == 2);
    auto const table = ctx->uncached.create_raytracing_shader_table(table_description);
    REQUIRE(table != nullptr);

    constexpr auto count = 8;
    auto const usage = sg::buffer_usage::readwrite_buffer | sg::buffer_usage::copy_src;
    auto const values = ctx->persistent.create_buffer_from_data(cc::vector<tg::vec4f>::create_defaulted(count), usage);
    auto cmd = ctx->create_command_list();
    auto const layout = ctx->cached.acquire_binding_group_layout<used::stepped>();
    auto const group
        = ctx->transient.create_binding_group(*cmd, layout, used::stepped{.values = values.as_readwrite_buffer()});
    cmd->raytracing.bind_pipeline(*pipeline);
    cmd->raytracing.bind_group(0, *group);
    cmd->raytracing.dispatch_rays(*table, sg::raygen_index(0), count);
    auto const back = cmd->download.data_from_buffer(values);
    ctx->submit_command_list(cc::move(cmd));

    auto const got = co_await back.data();
    REQUIRE(got.size() == count);
    for (auto i = 0; i < count; ++i)
    {
        auto const x = float(i + 1);
        auto const want = i % 2 == 0 ? 3 * x : x + 10;
        CHECK(got[i][0] == want).context(cc::format("thread {}", i));
    }
}

// What the host hands over is checked against the declaration before anything compiles, and every refusal is an async
// error of the awaited result, never a throw at the call.

namespace
{
/// The message `node` failed with, or empty where it did not fail.
template <class T>
cc::string error_of(cc::shared_async<T> const& node)
{
    return node->has_error() ? node->try_error()->underlying().to_string() : cc::string();
}

/// `k_runtime_group` with `from` replaced by `to`, once.
cc::string runtime_group_with(cc::string_view from, cc::string_view to)
{
    auto text = cc::string(k_runtime_group);
    auto const at = text.find(from);
    REQUIRE(at >= 0);
    text.replace({.offset = at, .size = from.size()}, to);
    return text;
}
} // namespace

ASYNC_INVOCABLE_TEST("sg - a host's hit group or callable the declaration cannot take is an async error",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    using open_t = shaders::raytracing_open::open_path_t;
    using apply_t = shaders::raytracing_callables::apply_t;
    auto const* const library = &sg_test::shader_fixtures();
    auto const group = [&](cc::string source, cc::string name)
    { return slib::compile_hit_group(ctx.get(), library, &open_t::definition(), cc::move(source), cc::move(name)); };

    // each is created without a throw, and settles to the error
    auto const missing = group(k_runtime_group, "velvet");
    auto const broken = group("hit_group material for path_rays:\n", "material");
    auto other_set = cc::string(k_runtime_group);
    (void)other_set.replace_all("path_rays", "other_rays");
    auto const renamed = group(other_set, "material");
    auto const swapped = group(runtime_group_with("    surface: radiance\n    occlusion: shadow\n",
                                                  "    occlusion: shadow\n    surface: radiance\n"),
                               "material");
    // the same names, and a payload one field wider than the pipeline's
    auto const widened
        = group(runtime_group_with("    is_lit: int\n", "    is_lit: int\n    extra: float\n"), "material");
    auto const not_open = slib::compile_hit_group(
        ctx.get(), library, &shaders::raytracing_pipeline::path_t::definition(), k_runtime_group, "material");
    auto const other_parameter
        = slib::compile_callable(ctx.get(), library, &apply_t::definition(),
                                 "require raytracing_pipeline\nstruct operand:\n    x: float\n    y: float\n"
                                 "@callable fun squared(v: mut operand):\n    v.x = v.x * v.x\n",
                                 "squared");
    auto const no_callable = slib::compile_callable(ctx.get(), library, &apply_t::definition(), k_squared, "cubed");
    auto const closed = slib::compile_callable(ctx.get(), library, &open_t::definition(), k_squared, "squared");

    for (auto const* node : {&missing, &broken, &renamed, &swapped, &widened, &not_open})
        co_await cc::async_settled(*node);
    for (auto const* node : {&other_parameter, &no_callable, &closed})
        co_await cc::async_settled(*node);

    CHECK(error_of(missing).contains("<generated> declares no hit_group velvet"));
    CHECK(error_of(broken).contains("<generated> does not compile"));
    CHECK(error_of(renamed).contains("is for the ray set other_rays"));
    CHECK(error_of(swapped).contains("whose ray types, payloads and payload layouts it must state alike"));
    CHECK(error_of(widened).contains("whose ray types, payloads and payload layouts it must state alike"));
    CHECK(error_of(not_open).contains("takes no hit group of the host's"));
    CHECK(error_of(other_parameter).contains("@callable squared of <generated> takes operand@"));
    CHECK(error_of(no_callable).contains("<generated> declares no @callable cubed"));
    CHECK(error_of(closed).contains("takes no callable of the host's"));
}

TEST("sg - a table asks for as many callables of the host's as the declaration takes")
{
    using apply_t = shaders::raytracing_callables::apply_t;
    using path_t = shaders::raytracing_pipeline::path_t;
    auto host = slib::raytracing_host_parts();
    host.callables.push_back({});
    // the host's callable takes a record after the module's two
    CHECK(apply_t::table_description({}, host).callable.size() == 3);
    CHECK(apply_t::table_description({}).callable.size() == 2);
    // `path` lists every callable, so a table with one of the host's is a caller's mistake
    CHECK_ASSERTS((void)path_t::table_description({}, host));
}

namespace
{
/// Whether `Pipeline::add_row` takes a `Group` as its hit group.
template <class Pipeline, class Group>
concept takes_row = requires(sg::raytracing_shader_table_description& t, Group g) { Pipeline::add_row(t, g); };
} // namespace

TEST("sg - a generated pipeline's hit group index is its own type")
{
    using path_t = shaders::raytracing_pipeline::path_t;
    using open_t = shaders::raytracing_open::open_path_t;
    static_assert(takes_row<path_t, path_t::hit_group>);
    // another pipeline's group, and a bare position, are no hit group of `path`
    static_assert(!takes_row<path_t, open_t::hit_group>);
    static_assert(!takes_row<path_t, int>);
    CHECK(path_t::hit_groups_t::spheres.index == 1);
    CHECK(open_t::first_host_hit_group.index == 0);
}

// sv's shape of a pipeline: every group the host's, a plain one, two cutouts and a procedural one last, so its intersection is linked after theirs.
// The scene is the mixed one above: the cutout triangles below y = 4, and the boxes moved up by 4 above it.

namespace
{
constexpr auto k_runtime_spheres = R"(
struct sphere_attributes:
    normal: vec3

@intersection fun sphere(b: procedural_box) -> report[sphere_attributes]:
    let centre = float3(2.0 * (b.primitive_index as float) + 1.0, 1.0, 1.0)
    let o = float3(b.object_ray.origin.x, b.object_ray.origin.y, b.object_ray.origin.z)
    let d = float3(b.object_ray.direction.x, b.object_ray.direction.y, b.object_ray.direction.z)
    let oc = o - centre
    let a = dot(d, d)
    let half_b = dot(oc, d)
    let disc = half_b * half_b - a * (dot(oc, oc) - 1.0)
    if disc < 0.0 => return report.none()
    let t = (-half_b - sqrt(disc)) / a
    let p = o + d * t - centre
    return report(t = t, attributes = sphere_attributes(vec3(p.x, p.y, p.z)))

@closest_hit fun shade_sphere(h: procedural_hit[sphere_attributes], p: mut radiance):
    p.t = h.t
    p.instance_id = h.instance_id
    p.primitive = h.primitive_index
    p.is_hit = 1

hit_group plain for path_rays:
    surface = (closest_hit = shade)

hit_group spheres for path_rays:
    geometry = .procedural
    intersection = sphere
    surface = (closest_hit = shade_sphere)
    occlusion = ()
)";
} // namespace

ASYNC_INVOCABLE_TEST("sg - an SGL ray-tracing pipeline traces host groups of both kinds in one scene",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!sg_test::shaders_reach(*ctx))
        SKIP("no compiler builds this binary's shaders into a format this context accepts");
    if (!ctx->supports(sg::feature::raytracing_pipeline))
        SKIP("this device has no ray-tracing pipelines");

    using open_t = shaders::raytracing_open::open_path_t;
    auto const source = cc::string(k_runtime_group) + k_runtime_spheres;
    auto all = cc::vector<sg::hit_shader>();
    for (auto const* const name : {"plain", "material", "material", "spheres"})
    {
        auto const shaders = co_await slib::compile_hit_group(ctx.get(), &sg_test::shader_fixtures(),
                                                              &open_t::definition(), source, name, "both-kinds.sgl");
        REQUIRE(shaders.size() == open_t::ray_count);
        for (auto const& h : shaders)
            all.push_back(h);
    }
    auto const desc = co_await shaders::raytracing_open::open_path.description(*ctx, {.hit_groups = all});
    auto const pipeline = co_await ctx->cached.acquire_raytracing_pipeline(desc);
    REQUIRE(pipeline != nullptr);

    auto table_desc = open_t::table_description(pipeline);
    auto const first = open_t::first_host_hit_group.index;
    (void)open_t::add_row(table_desc, {first});
    auto const cutout = open_t::add_row(table_desc, {first + 1});
    auto const cutout_again = open_t::add_row(table_desc, {first + 2});
    auto const spheres = open_t::add_row(table_desc, {first + 3});
    auto const table = ctx->uncached.create_raytracing_shader_table(table_desc);
    REQUIRE(table != nullptr);

    float const vertices[] = {0, 0, 0, 4, 0, 0, 0, 4, 0, 4, 0, 0, 4, 4, 0, 0, 4, 0};
    float const boxes[] = {0, 0, 0, 2, 2, 2, 2, 0, 0, 4, 2, 2};
    auto const triangle_input
        = ctx->persistent.create_buffer_from_data(vertices, sg::buffer_usage::accel_structure_build_input);
    auto const box_input = ctx->persistent.create_buffer_from_data(boxes, sg::buffer_usage::accel_structure_build_input);
    auto const usage = sg::buffer_usage::readwrite_buffer | sg::buffer_usage::copy_src;
    auto const hits
        = ctx->persistent.create_buffer_from_data(cc::vector<tg::vec4f>::create_defaulted(grid * grid), usage);
    auto const ids = ctx->persistent.create_buffer_from_data(cc::vector<tg::vec4i>::create_defaulted(grid * grid), usage);

    auto cmd = ctx->create_command_list();
    auto const triangles = sg::blas_triangles{.vertices = triangle_input.raw(), .vertex_count = 6, .is_opaque = false};
    auto const triangle_blas = cmd->raytracing.build_blas(cc::span<sg::blas_triangles const>(&triangles, 1),
                                                          sg::accel_build_flag::fast_trace, open_t::ray_count);
    auto const aabbs = sg::blas_aabbs{.aabbs = box_input.raw(), .aabb_count = 2};
    auto const box_blas = cmd->raytracing.build_blas(cc::span<sg::blas_aabbs const>(&aabbs, 1),
                                                     sg::accel_build_flag::fast_trace, open_t::ray_count);
    sg::tlas_instance const instances[] = {
        {.blas = triangle_blas, .instance_id = 10, .hit_group_offset = table->offset_of(cutout)},
        {.blas = triangle_blas,
         .transform = {1, 0, 0, 4, 0, 1, 0, 0, 0, 0, 1, 2},
         .instance_id = 20,
         .hit_group_offset = table->offset_of(cutout_again)},
        {.blas = box_blas,
         .transform = {1, 0, 0, 0, 0, 1, 0, 4, 0, 0, 1, 0},
         .instance_id = 30,
         .hit_group_offset = table->offset_of(spheres)},
    };
    auto const tlas = cmd->raytracing.build_tlas(instances);

    auto const layout = ctx->cached.acquire_binding_group_layout<shaders::raytracing_open::traced_open>();
    auto const group
        = ctx->transient.create_binding_group(*cmd, layout,
                                              shaders::raytracing_open::traced_open{.world = tlas->as_view(),
                                                                                    .hits = hits.as_readwrite_buffer(),
                                                                                    .ids = ids.as_readwrite_buffer()});
    cmd->raytracing.bind_pipeline(*pipeline);
    cmd->raytracing.bind_group(0, *group);
    cmd->raytracing.dispatch_rays(*table, sg::raygen_index(0), grid, grid);
    auto const ids_back = cmd->download.data_from_buffer(ids);
    ctx->submit_command_list(cc::move(cmd));

    auto const got_ids = co_await ids_back.data();
    REQUIRE(got_ids.size() == grid * grid);
    for (auto y = 0; y < grid; ++y)
        for (auto x = 0; x < grid; ++x)
        {
            auto const at = y * grid + x;
            auto const where = cc::format("cell ({}, {})", x, y);
            auto const px = float(x) + 0.25f;
            auto const py = float(y) + 0.5f;
            if (py < 4)
            {
                auto const want = expected_at(x, y);
                CHECK(got_ids[at][0] == (want.is_hit ? 1 : 0)).context(where);
                if (want.is_hit)
                {
                    CHECK(got_ids[at][1] == want.instance_id).context(where);
                    CHECK(got_ids[at][3] == (want.is_lit ? 1 : 0)).context(where);
                }
                continue;
            }
            auto const primitive = px < 2 ? 0 : 1;
            auto const dx = px - float(2 * primitive + 1);
            auto const dy = py - 5;
            auto const is_hit = px < 4 && dx * dx + dy * dy < 1;
            CHECK(got_ids[at][0] == (is_hit ? 1 : 0)).context(where);
            if (is_hit)
            {
                CHECK(got_ids[at][1] == 30).context(where);
                CHECK(got_ids[at][2] == primitive).context(where);
            }
        }
}

ASYNC_INVOCABLE_TEST("sg - an SGL ray-tracing pipeline's closest hit and any hit see their instance's transforms",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!sg_test::shaders_reach(*ctx))
        SKIP("no compiler builds this binary's shaders into a format this context accepts");
    if (!ctx->supports(sg::feature::raytracing_pipeline))
        SKIP("this device has no ray-tracing pipelines");

    using placed_t = shaders::raytracing_transforms::placed_path_t;
    auto const pipeline = co_await ctx->cached.acquire_raytracing_pipeline(
        co_await shaders::raytracing_transforms::placed_path.description(*ctx));
    REQUIRE(pipeline != nullptr);
    auto table_desc = placed_t::table_description(pipeline);
    auto const row = placed_t::add_row(table_desc, placed_t::hit_groups_t::placed);
    auto const table = ctx->uncached.create_raytracing_shader_table(table_desc);
    REQUIRE(table != nullptr);

    float const vertices[] = {0, 0, 0, 4, 0, 0, 0, 4, 0, 4, 0, 0, 4, 4, 0, 0, 4, 0};
    auto const input = ctx->persistent.create_buffer_from_data(vertices, sg::buffer_usage::accel_structure_build_input);
    auto const seen
        = ctx->persistent.create_buffer_from_data(cc::vector<tg::vec4f>::create_defaulted(grid * grid * 3),
                                                  sg::buffer_usage::readwrite_buffer | sg::buffer_usage::copy_src);

    auto cmd = ctx->create_command_list();
    auto const triangles = sg::blas_triangles{.vertices = input.raw(), .vertex_count = 6, .is_opaque = false};
    auto const blas = cmd->raytracing.build_blas(cc::span<sg::blas_triangles const>(&triangles, 1),
                                                 sg::accel_build_flag::fast_trace, placed_t::ray_count);
    auto const offset = table->offset_of(row);
    sg::tlas_instance const instances[] = {
        {.blas = blas, .instance_id = 10, .hit_group_offset = offset},
        {.blas = blas, .transform = {1, 0, 0, 4, 0, 1, 0, 0, 0, 0, 1, 2}, .instance_id = 20, .hit_group_offset = offset},
    };
    auto const tlas = cmd->raytracing.build_tlas(instances);

    auto const layout = ctx->cached.acquire_binding_group_layout<shaders::raytracing_transforms::placements>();
    auto const group = ctx->transient.create_binding_group(
        *cmd, layout,
        shaders::raytracing_transforms::placements{.world = tlas->as_view(), .seen = seen.as_readwrite_buffer()});
    cmd->raytracing.bind_pipeline(*pipeline);
    cmd->raytracing.bind_group(0, *group);
    cmd->raytracing.dispatch_rays(*table, sg::raygen_index(0), grid, grid);
    auto const seen_back = cmd->download.data_from_buffer(seen);
    ctx->submit_command_list(cc::move(cmd));

    auto const got = co_await seen_back.data();
    REQUIRE(got.size() == grid * grid * 3);
    auto const near = [](tg::vec4f a, tg::vec4f b)
    { return tg::abs(a[0] - b[0]) < 1e-4f && tg::abs(a[1] - b[1]) < 1e-4f && tg::abs(a[2] - b[2]) < 1e-4f; };
    for (auto y = 0; y < grid; ++y)
        for (auto x = 0; x < grid; ++x)
        {
            auto const at = (y * grid + x) * 3;
            auto const where = cc::format("cell ({}, {})", x, y);
            auto const px = float(x) + 0.25f;
            auto const py = float(y) + 0.5f;
            CHECK(got[at][3] == (py < 4 ? 1.0f : 0.0f)).context(where);
            if (py >= 4)
                continue;
            // instance 1 stands at (4, 0, 2), so its origin is there and the hit is 4 back along x in its object space
            auto const origin = px < 4 ? tg::vec4f(0, 0, 0, 0) : tg::vec4f(4, 0, 2, 0);
            CHECK(near(got[at], origin)).context(where).dump("got", got[at]);
            CHECK(near(got[at + 1], tg::vec4f(px - origin[0], py, 0, 0))).context(where).dump("got", got[at + 1]);
            CHECK(near(got[at + 2], origin)).context(where).dump("got", got[at + 2]);
        }
}

ASYNC_INVOCABLE_TEST("sg - an SGL any hit's accept_and_end_search stops the traversal at that candidate",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!sg_test::shaders_reach(*ctx))
        SKIP("no compiler builds this binary's shaders into a format this context accepts");
    if (!ctx->supports(sg::feature::raytracing_pipeline))
        SKIP("this device has no ray-tracing pipelines");

    using layered_t = shaders::raytracing_end_search::layered_path_t;
    auto const pipeline = co_await ctx->cached.acquire_raytracing_pipeline(
        co_await shaders::raytracing_end_search::layered_path.description(*ctx));
    REQUIRE(pipeline != nullptr);
    auto table_desc = layered_t::table_description(pipeline);
    auto const triangle_row = layered_t::add_row(table_desc, layered_t::hit_groups_t::layered_triangles);
    auto const slab_row = layered_t::add_row(table_desc, layered_t::hit_groups_t::layered_slabs);
    auto const table = ctx->uncached.create_raytracing_shader_table(table_desc);
    REQUIRE(table != nullptr);

    // eight non-opaque layers on each ray, stored far to near, so a search that goes on meets more than one
    constexpr auto layer_count = 8;
    auto vertices = cc::vector<float>();
    auto boxes = cc::vector<float>();
    for (auto k = 0; k < layer_count; ++k)
    {
        auto const z = float(layer_count - 1 - k);
        for (auto const v : {0.f, 0.f, z, 4.f, 0.f, z, 0.f, 4.f, z})
            vertices.push_back(v);
        auto const near = 14.f - 2.f * float(k);
        for (auto const v : {4.f, 0.f, near, 8.f, 2.f, near + 1})
            boxes.push_back(v);
    }
    auto const triangle_input
        = ctx->persistent.create_buffer_from_data(cc::move(vertices), sg::buffer_usage::accel_structure_build_input);
    auto const box_input
        = ctx->persistent.create_buffer_from_data(cc::move(boxes), sg::buffer_usage::accel_structure_build_input);
    auto const seen = ctx->persistent.create_buffer_from_data(
        cc::vector<tg::vec4i>::create_defaulted(2), sg::buffer_usage::readwrite_buffer | sg::buffer_usage::copy_src);

    auto cmd = ctx->create_command_list();
    auto const triangles
        = sg::blas_triangles{.vertices = triangle_input.raw(), .vertex_count = 3 * layer_count, .is_opaque = false};
    auto const triangle_blas = cmd->raytracing.build_blas(cc::span<sg::blas_triangles const>(&triangles, 1),
                                                          sg::accel_build_flag::fast_trace, layered_t::ray_count);
    auto const aabbs = sg::blas_aabbs{.aabbs = box_input.raw(), .aabb_count = layer_count, .is_opaque = false};
    auto const box_blas = cmd->raytracing.build_blas(cc::span<sg::blas_aabbs const>(&aabbs, 1),
                                                     sg::accel_build_flag::fast_trace, layered_t::ray_count);
    sg::tlas_instance const instances[] = {
        {.blas = triangle_blas, .instance_id = 1, .hit_group_offset = table->offset_of(triangle_row)},
        {.blas = box_blas, .instance_id = 2, .hit_group_offset = table->offset_of(slab_row)},
    };
    auto const tlas = cmd->raytracing.build_tlas(instances);

    auto const layout = ctx->cached.acquire_binding_group_layout<shaders::raytracing_end_search::layered>();
    auto const group = ctx->transient.create_binding_group(
        *cmd, layout,
        shaders::raytracing_end_search::layered{.world = tlas->as_view(), .seen = seen.as_readwrite_buffer()});
    cmd->raytracing.bind_pipeline(*pipeline);
    cmd->raytracing.bind_group(0, *group);
    cmd->raytracing.dispatch_rays(*table, sg::raygen_index(0), 2, 1);
    auto const seen_back = cmd->download.data_from_buffer(seen);
    ctx->submit_command_list(cc::move(cmd));

    auto const got = co_await seen_back.data();
    REQUIRE(got.size() == 2);
    // one any hit, and the closest hit of what it accepted
    CHECK(got[0][0] == 1).context("triangles");
    CHECK(got[0][1] == 1).context("triangles");
    CHECK(got[1][0] == 1).context("boxes");
    CHECK(got[1][1] == 2).context("boxes");
}

// `three_scenes_path` traces three TLASes in one dispatch, two bound in one group and the third in another, and each
// one's instance names a hit group of its own: so each trace has to find its record through its own TLAS's instances.
// Metal is where that is not free, since it finds a record from an offsets buffer sg binds beside the TLAS.
ASYNC_INVOCABLE_TEST("sg - an SGL ray-tracing pipeline finds each traced TLAS's records through that TLAS's instances",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!sg_test::shaders_reach(*ctx))
        SKIP("no compiler builds this binary's shaders into a format this context accepts");
    if (!ctx->supports(sg::feature::raytracing_pipeline))
        SKIP("this device has no ray-tracing pipelines");

    using scenes_t = shaders::raytracing_scenes::three_scenes_path_t;
    auto const pipeline = co_await ctx->cached.acquire_raytracing_pipeline(
        co_await shaders::raytracing_scenes::three_scenes_path.description(*ctx));
    REQUIRE(pipeline != nullptr);
    auto table_desc = scenes_t::table_description(pipeline);
    auto const one = scenes_t::add_row(table_desc, scenes_t::hit_groups_t::marked_one);
    auto const two = scenes_t::add_row(table_desc, scenes_t::hit_groups_t::marked_two);
    auto const three = scenes_t::add_row(table_desc, scenes_t::hit_groups_t::marked_three);
    auto const table = ctx->uncached.create_raytracing_shader_table(table_desc);
    REQUIRE(table != nullptr);

    float const vertices[] = {0, 0, 0, 4, 0, 0, 0, 4, 0, 4, 0, 0, 4, 4, 0, 0, 4, 0};
    auto const input = ctx->persistent.create_buffer_from_data(vertices, sg::buffer_usage::accel_structure_build_input);
    auto const marks = ctx->persistent.create_buffer_from_data(
        cc::vector<tg::vec4i>::create_defaulted(1), sg::buffer_usage::readwrite_buffer | sg::buffer_usage::copy_src);

    auto cmd = ctx->create_command_list();
    auto const triangles = sg::blas_triangles{.vertices = input.raw(), .vertex_count = 6};
    auto const blas = cmd->raytracing.build_blas(cc::span<sg::blas_triangles const>(&triangles, 1),
                                                 sg::accel_build_flag::fast_trace, scenes_t::ray_count);
    auto const tlas_of = [&](sg::hit_row const& row)
    {
        sg::tlas_instance const instance[] = {{.blas = blas, .hit_group_offset = table->offset_of(row)}};
        return cmd->raytracing.build_tlas(instance);
    };
    auto const first = tlas_of(one);
    auto const second = tlas_of(two);
    auto const third = tlas_of(three);

    auto const near_group = ctx->transient.create_binding_group(
        *cmd, ctx->cached.acquire_binding_group_layout<shaders::raytracing_scenes::near_scenes>(),
        shaders::raytracing_scenes::near_scenes{.first = first->as_view(),
                                                .second = second->as_view(),
                                                .marks = marks.as_readwrite_buffer()});
    auto const far_group = ctx->transient.create_binding_group(
        *cmd, ctx->cached.acquire_binding_group_layout<shaders::raytracing_scenes::far_scenes>(),
        shaders::raytracing_scenes::far_scenes{.third = third->as_view()});
    cmd->raytracing.bind_pipeline(*pipeline);
    cmd->raytracing.bind_group(0, *near_group);
    cmd->raytracing.bind_group(1, *far_group);
    cmd->raytracing.dispatch_rays(*table, sg::raygen_index(0), 1, 1);
    auto const back = cmd->download.data_from_buffer(marks);
    ctx->submit_command_list(cc::move(cmd));

    auto const got = co_await back.data();
    REQUIRE(got.size() == 1);
    CHECK(got[0][0] == 1);
    CHECK(got[0][1] == 2);
    CHECK(got[0][2] == 3);
}

// `asserted_path` over the same scene: every ray-tracing stage writes into sg's debug window, metal's through the
// context its raygen hands each stage it calls (EMIT-183).
ASYNC_INVOCABLE_TEST("sg - an SGL ray-tracing pipeline's raygen, closest hit and miss each report a failed assert",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!sg_test::shaders_reach(*ctx))
        SKIP("no compiler builds this binary's shaders into a format this context accepts");
    if (!ctx->supports(sg::feature::raytracing_pipeline))
        SKIP("this device has no ray-tracing pipelines");
    nx::expect_error("assert failed: the first launch", nx::exactly(1));
    nx::expect_error("assert failed: the first closest hit", nx::exactly(1));
    nx::expect_error("assert failed: the first miss", nx::exactly(1));

    using asserted_t = shaders::raytracing_pipeline::asserted_path_t;
    auto const pipeline = co_await ctx->cached.acquire_raytracing_pipeline(
        co_await shaders::raytracing_pipeline::asserted_path.description(*ctx));
    REQUIRE(pipeline != nullptr);
    auto table_desc = asserted_t::table_description(pipeline);
    auto const row = asserted_t::add_row(table_desc, asserted_t::hit_groups_t::asserted);
    auto const table = ctx->uncached.create_raytracing_shader_table(table_desc);
    REQUIRE(table != nullptr);

    float const vertices[] = {0, 0, 0, 4, 0, 0, 0, 4, 0, 4, 0, 0, 4, 4, 0, 0, 4, 0};
    auto const input = ctx->persistent.create_buffer_from_data(vertices, sg::buffer_usage::accel_structure_build_input);
    auto const usage = sg::buffer_usage::readwrite_buffer | sg::buffer_usage::copy_src;
    auto const hits
        = ctx->persistent.create_buffer_from_data(cc::vector<tg::vec4f>::create_defaulted(grid * grid), usage);
    auto const ids = ctx->persistent.create_buffer_from_data(cc::vector<tg::vec4i>::create_defaulted(grid * grid), usage);
    auto const counts = ctx->persistent.create_buffer_from_data(cc::vector<u32>::create_defaulted(4 + grid), usage);

    auto cmd = ctx->create_command_list();
    auto const triangles = sg::blas_triangles{.vertices = input.raw(), .vertex_count = 6, .is_opaque = false};
    auto const blas = cmd->raytracing.build_blas(cc::span<sg::blas_triangles const>(&triangles, 1),
                                                 sg::accel_build_flag::fast_trace, asserted_t::ray_count);
    auto const offset = table->offset_of(row);
    sg::tlas_instance const instances[] = {
        {.blas = blas, .instance_id = 10, .hit_group_offset = offset},
        {.blas = blas, .transform = {1, 0, 0, 4, 0, 1, 0, 0, 0, 0, 1, 2}, .instance_id = 20, .hit_group_offset = offset},
    };
    auto const tlas = cmd->raytracing.build_tlas(instances);
    auto const traced = ctx->transient.create_binding_group(
        *cmd, ctx->cached.acquire_binding_group_layout<shaders::raytracing_pipeline::traced>(),
        shaders::raytracing_pipeline::traced{.world = tlas->as_view(),
                                             .hits = hits.as_readwrite_buffer(),
                                             .ids = ids.as_readwrite_buffer()});
    auto const tallies = ctx->transient.create_binding_group(
        *cmd, ctx->cached.acquire_binding_group_layout<shaders::raytracing_pipeline::tallies>(),
        shaders::raytracing_pipeline::tallies{.counts = counts.as_readwrite_buffer()});
    cmd->raytracing.bind_pipeline(*pipeline);
    cmd->raytracing.bind_group(0, *traced);
    cmd->raytracing.bind_group(1, *tallies);
    cmd->raytracing.dispatch_rays(*table, sg::raygen_index(0), grid, grid);
    auto const back = cmd->download.data_from_buffer(counts);
    ctx->submit_command_list(cc::move(cmd));
    ctx->advance_epoch();

    // the first launch ends before it traces, and every other one traces
    auto const got = co_await back.data();
    REQUIRE(got.size() == 4 + grid);
    CHECK(got[0] == u32(grid * grid));
    CHECK(got[1] + got[2] == u32(grid * grid) - 1u);
    CHECK(got[1] >= 1u);
    CHECK(got[2] >= 1u);

    // the window is read back once its epoch retires, and its reset lands before the test ends
    co_await ctx->idle_completion();
    ctx->process_completed_epochs();
    co_await ctx->idle_completion();
}

// raytracing_subgroups.sgl: a raygen, a closest hit and a miss each sum their invocations by subgroup and add the sum
// once per subgroup, which counts each stage's invocations exactly however the device groups them (CHK-376, CHK-568).
ASYNC_INVOCABLE_TEST("sg - SGL subgroup operations in a raygen, a closest hit and a miss sum each stage's invocations",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!sg_test::shaders_reach(*ctx))
        SKIP("no compiler builds this binary's shaders into a format this context accepts");
    if (!ctx->supports(sg::feature::raytracing_pipeline))
        SKIP("this device has no ray-tracing pipelines");
    if (!ctx->supports(sg::feature::subgroups))
        SKIP("this device has no subgroup operations");

    using grouped_t = shaders::raytracing_subgroups::grouped_path_t;
    auto const pipeline = co_await ctx->cached.acquire_raytracing_pipeline(
        co_await shaders::raytracing_subgroups::grouped_path.description(*ctx));
    REQUIRE(pipeline != nullptr);
    auto table_desc = grouped_t::table_description(pipeline);
    auto const row = grouped_t::add_row(table_desc, grouped_t::hit_groups_t::grouped_hits);
    auto const table = ctx->uncached.create_raytracing_shader_table(table_desc);
    REQUIRE(table != nullptr);

    float const vertices[] = {0, 0, 0, 4, 0, 0, 0, 4, 0, 4, 0, 0, 4, 4, 0, 0, 4, 0};
    auto const input = ctx->persistent.create_buffer_from_data(vertices, sg::buffer_usage::accel_structure_build_input);
    auto const counts = ctx->persistent.create_buffer_from_data(
        cc::vector<u32>::create_defaulted(5), sg::buffer_usage::readwrite_buffer | sg::buffer_usage::copy_src);

    auto cmd = ctx->create_command_list();
    auto const triangles = sg::blas_triangles{.vertices = input.raw(), .vertex_count = 6, .is_opaque = true};
    auto const blas = cmd->raytracing.build_blas(cc::span<sg::blas_triangles const>(&triangles, 1),
                                                 sg::accel_build_flag::fast_trace, grouped_t::ray_count);
    auto const offset = table->offset_of(row);
    sg::tlas_instance const instances[] = {
        {.blas = blas, .instance_id = 10, .hit_group_offset = offset},
        {.blas = blas, .transform = {1, 0, 0, 4, 0, 1, 0, 0, 0, 0, 1, 2}, .instance_id = 20, .hit_group_offset = offset},
    };
    auto const tlas = cmd->raytracing.build_tlas(instances);
    auto const group = ctx->transient.create_binding_group(
        *cmd, ctx->cached.acquire_binding_group_layout<shaders::raytracing_subgroups::grouped>(),
        shaders::raytracing_subgroups::grouped{.world = tlas->as_view(), .counts = counts.as_readwrite_buffer()});
    cmd->raytracing.bind_pipeline(*pipeline);
    cmd->raytracing.bind_group(0, *group);
    cmd->raytracing.dispatch_rays(*table, sg::raygen_index(0), grid, grid);
    auto const back = cmd->download.data_from_buffer(counts);
    ctx->submit_command_list(cc::move(cmd));

    auto const got = co_await back.data();
    REQUIRE(got.size() == 5);
    CHECK(got[0] == u32(grid * grid));
    // one elected invocation per subgroup, of as many subgroups as the device made of the launch
    CHECK((got[1] >= 1u && got[1] <= u32(grid * grid))).dump("subgroups", got[1]);
    CHECK(got[2] == u32(grid - 1));
    // every ray either hit or missed, and the opaque scene hits some of them and misses some
    CHECK(got[3] + got[4] == u32(grid * grid)).dump("hits", got[3]).dump("misses", got[4]);
    CHECK(got[3] > 0u);
    CHECK(got[4] > 0u);
}
