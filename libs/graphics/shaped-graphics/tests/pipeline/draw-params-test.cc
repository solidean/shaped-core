#include "../shaders/shader_fixtures.hh"
#include "pipeline_harness.hh"

#include <clean-core/container/vector.hh>
#include <clean-core/thread/async_coroutine.hh>
#include <nexus/async-test.hh>
#include <sg_test_sgl_shaders.hh>
#include <shaped-graphics/command_list/command_list.hh>
#include <shaped-graphics/context/context.hh>
#include <shaped-graphics/raster/raster_pipeline.hh>

using namespace cc::primitive_defines;

namespace shaders = sg::test::sgl_shaders;

// Each drawn point writes (vertex index, instance index) into its pixel; a pixel no point reached keeps -1.
// So a first vertex, a base vertex or a first instance a backend dropped reads as a wrong number, not only a missing pixel.

namespace
{
constexpr int columns = 16;
constexpr int rows = 4;

/// One point per column and one row per instance, at pixel centres.
struct point_grid
{
    sg::buffer<shaders::draws::indexed_point::per_vertex> vertices;
    sg::buffer<shaders::draws::indexed_point::per_instance> instances;

    explicit point_grid(sg::context& ctx, int columns = ::columns, int rows = ::rows)
    {
        auto v = cc::vector<shaders::draws::indexed_point::per_vertex>();
        for (auto c = 0; c < columns; ++c)
            v.push_back({.column = -1.0f + (2.0f * float(c) + 1.0f) / float(columns)});
        auto i = cc::vector<shaders::draws::indexed_point::per_instance>();
        for (auto r = 0; r < rows; ++r)
            i.push_back({.row = 1.0f - (2.0f * float(r) + 1.0f) / float(rows)});
        vertices = ctx.persistent.create_buffer_from_data(cc::move(v), sg::buffer_usage::vertex_buffer);
        instances = ctx.persistent.create_buffer_from_data(cc::move(i), sg::buffer_usage::vertex_buffer);
    }

    void bind(sg::rendering_scope& scope) const
    {
        scope.bind_vertex_buffers(
            shaders::draws::indexed_point::buffers{.per_vertex = vertices, .per_instance = instances}.views());
    }
};

sg_test::offscreen grid_target()
{
    return {.width = columns,
            .height = rows,
            .colors = {sg::pixel_format::rgba32_float},
            .target_set = shaders::draws::index_target::name,
            .clear_color = tg::vec4f(-1, -1, -1, -1)};
}

/// What pixel (c, r) holds: the indices a point drawn there wrote, or -1 for none.
tg::vec2f indices_at(sg_test::offscreen_pixels const& pixels, int c, int r)
{
    auto const v = pixels[0].rgba_float(c, r);
    return tg::vec2f(v[0], v[1]);
}
} // namespace

ASYNC_INVOCABLE_TEST("sg - a draw's first vertex, first instance and instance count reach @vertex_index and "
                     "@instance_index",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!sg_test::shaders_reach(*ctx))
        SKIP("no compiler builds this binary's shaders into a format this context accepts");

    auto const pipeline = co_await ctx->cached.acquire_raster_pipeline(shaders::draws::indexed_points);
    auto const grid = point_grid(*ctx);

    // Vertices 3 to 6 of instances 1 and 2, then vertex 12 alone of instance 3.
    auto const pixels = co_await sg_test::draw_offscreen(
        *ctx, grid_target(),
        [&](sg::rendering_scope& scope)
        {
            scope.bind_pipeline(*pipeline);
            grid.bind(scope);
            scope.draw({.vertex_range = {.offset = 3, .size = 4}, .instance_range = {.offset = 1, .size = 2}});
            scope.draw({.vertex_range = {.offset = 12, .size = 1}, .instance_range = {.offset = 3, .size = 1}});
        });

    for (auto r = 0; r < rows; ++r)
        for (auto c = 0; c < columns; ++c)
        {
            auto const first = c >= 3 && c < 7 && r >= 1 && r < 3;
            auto const second = c == 12 && r == 3;
            auto const expected = first || second ? tg::vec2f(float(c), float(r)) : tg::vec2f(-1, -1);
            CHECK(indices_at(pixels, c, r) == expected).context(cc::format("pixel ({}, {})", c, r));
        }
}

ASYNC_INVOCABLE_TEST("sg - an indexed draw adds its vertex offset to 16- and 32-bit indices, and @vertex_index "
                     "includes it",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!sg_test::shaders_reach(*ctx))
        SKIP("no compiler builds this binary's shaders into a format this context accepts");

    auto const pipeline = co_await ctx->cached.acquire_raster_pipeline(shaders::draws::indexed_points);
    auto const grid = point_grid(*ctx);

    // Row 0: 16-bit indices 0, 2, 4 from the second index pair on, offset by 5, reach columns 5, 7 and 9.
    // (A 16-bit draw starts at an even index, since sg refuses an odd one on every backend.)
    // Row 1: 32-bit indices 1, 3, 6 from an odd first index, offset by 2, reach columns 3, 5 and 8.
    // Index 15 is a decoy either draw reaches only by ignoring its first index.
    u16 const short_indices[] = {15, 15, 0, 2, 4};
    u32 const long_indices[] = {15, 1, 3, 6};
    auto const shorts = ctx->persistent.create_buffer_from_data(short_indices, sg::buffer_usage::index_buffer);
    auto const longs = ctx->persistent.create_buffer_from_data(long_indices, sg::buffer_usage::index_buffer);

    auto const pixels
        = co_await sg_test::draw_offscreen(*ctx, grid_target(),
                                           [&](sg::rendering_scope& scope)
                                           {
                                               scope.bind_pipeline(*pipeline);
                                               grid.bind(scope);
                                               scope.bind_index_buffer(shorts.as_index_buffer());
                                               scope.draw_indexed({.index_range = {.offset = 2, .size = 3},
                                                                   .instance_range = {.offset = 0, .size = 1},
                                                                   .vertex_offset = 5});
                                               scope.bind_index_buffer(longs.as_index_buffer());
                                               scope.draw_indexed({.index_range = {.offset = 1, .size = 3},
                                                                   .instance_range = {.offset = 1, .size = 1},
                                                                   .vertex_offset = 2});
                                           });

    for (auto r = 0; r < rows; ++r)
        for (auto c = 0; c < columns; ++c)
        {
            auto const drawn = (r == 0 && (c == 5 || c == 7 || c == 9)) || (r == 1 && (c == 3 || c == 5 || c == 8));
            auto const expected = drawn ? tg::vec2f(float(c), float(r)) : tg::vec2f(-1, -1);
            CHECK(indices_at(pixels, c, r) == expected).context(cc::format("pixel ({}, {})", c, r));
        }
}

ASYNC_INVOCABLE_TEST("sg - indirect indexed draws read every field from the GPU, and an instance count of 0 draws "
                     "nothing",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!sg_test::shaders_reach(*ctx))
        SKIP("no compiler builds this binary's shaders into a format this context accepts");
    if (!ctx->supports(sg::feature::indirect_first_instance))
        SKIP("this device has no indirect first instance");

    auto const pipeline = co_await ctx->cached.acquire_raster_pipeline(shaders::draws::indexed_points);
    auto const grid = point_grid(*ctx);

    u32 const indices[] = {15, 1, 3, 6};
    auto const index_buffer = ctx->persistent.create_buffer_from_data(indices, sg::buffer_usage::index_buffer);

    // Record 0: indices 1, 3, 6 offset by 2, as instance 1, reach columns 3, 5 and 8 of row 1.
    // Record 1: the same as instance 2, with no instances, which is how culling rejects a draw: row 2 stays empty there.
    // Record 2: index 15 offset by -10, as instances 2 and 3, reaches column 5 of rows 2 and 3.
    sg::draw_indexed_args const records[] = {
        {.index_count = 3, .instance_count = 1, .first_index = 1, .vertex_offset = 2, .first_instance = 1},
        {.index_count = 3, .instance_count = 0, .first_index = 1, .vertex_offset = 2, .first_instance = 2},
        {.index_count = 1, .instance_count = 2, .first_index = 0, .vertex_offset = -10, .first_instance = 2},
    };
    auto const args = ctx->persistent.create_buffer_from_data(records, sg::buffer_usage::indirect_command_buffer);

    auto const pixels = co_await sg_test::draw_offscreen(*ctx, grid_target(),
                                                         [&](sg::rendering_scope& scope)
                                                         {
                                                             scope.bind_pipeline(*pipeline);
                                                             grid.bind(scope);
                                                             scope.bind_index_buffer(index_buffer.as_index_buffer());
                                                             scope.draw_indexed_indirect(args, 0, 3);
                                                         });

    for (auto r = 0; r < rows; ++r)
        for (auto c = 0; c < columns; ++c)
        {
            auto const drawn = (r == 1 && (c == 3 || c == 5 || c == 8)) || (c == 5 && (r == 2 || r == 3));
            auto const expected = drawn ? tg::vec2f(float(c), float(r)) : tg::vec2f(-1, -1);
            CHECK(indices_at(pixels, c, r) == expected).context(cc::format("pixel ({}, {})", c, r));
        }
}

ASYNC_INVOCABLE_TEST("sg - an indirect draw count read from a buffer runs that many records, at most the maximum, "
                     "and a count of 0 none",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!sg_test::shaders_reach(*ctx))
        SKIP("no compiler builds this binary's shaders into a format this context accepts");
    if (!ctx->supports(sg::feature::indirect_draw_count))
        SKIP("this device has no indirect draw count");
    if (!ctx->supports(sg::feature::indirect_first_instance))
        SKIP("this device has no indirect first instance");

    auto const pipeline = co_await ctx->cached.acquire_raster_pipeline(shaders::draws::indexed_points);
    auto const grid = point_grid(*ctx);

    u32 const indices[] = {15, 1, 3, 6};
    u16 const short_indices[] = {15, 15, 0, 2};
    auto const index_buffer = ctx->persistent.create_buffer_from_data(indices, sg::buffer_usage::index_buffer);
    auto const shorts = ctx->persistent.create_buffer_from_data(short_indices, sg::buffer_usage::index_buffer);

    // Records 0 to 3 draw one point each, in row r: at columns 1, 3, 6 and 8.
    // Record 4 draws index 15 offset by -11 as instances 1 and 2: column 4 of rows 1 and 2.
    // Record 5, over the 16-bit indices, draws indices 0 and 2 offset by 10: columns 10 and 12 of row 0.
    sg::draw_indexed_args const records[] = {
        {.index_count = 1, .instance_count = 1, .first_index = 1, .vertex_offset = 0, .first_instance = 0},
        {.index_count = 1, .instance_count = 1, .first_index = 2, .vertex_offset = 0, .first_instance = 1},
        {.index_count = 1, .instance_count = 1, .first_index = 3, .vertex_offset = 0, .first_instance = 2},
        {.index_count = 1, .instance_count = 1, .first_index = 3, .vertex_offset = 2, .first_instance = 3},
        {.index_count = 1, .instance_count = 2, .first_index = 0, .vertex_offset = -11, .first_instance = 1},
        {.index_count = 2, .instance_count = 1, .first_index = 2, .vertex_offset = 10, .first_instance = 0},
    };
    auto const args = ctx->persistent.create_buffer_from_data(records, sg::buffer_usage::indirect_command_buffer);
    // The first draw runs 1 of its 2 records; the second asks for 9 of its 2, which runs both.
    // The third asks for none of its 4, so record 1 is never drawn; the last two run their one record each.
    u32 const counts[] = {1, 9, 0, 1};
    auto const count = ctx->persistent.create_buffer_from_data(counts, sg::buffer_usage::indirect_command_buffer);

    auto const pixels = co_await sg_test::draw_offscreen(*ctx, grid_target(),
                                                         [&](sg::rendering_scope& scope)
                                                         {
                                                             scope.bind_pipeline(*pipeline);
                                                             grid.bind(scope);
                                                             scope.bind_index_buffer(index_buffer.as_index_buffer());
                                                             scope.draw_indexed_indirect_count(args, count, 2, 0, 0);
                                                             scope.draw_indexed_indirect_count(args, count, 2, 2, 1);
                                                             scope.draw_indexed_indirect_count(args, count, 4, 0, 2);
                                                             scope.draw_indexed_indirect_count(args, count, 1, 4, 3);
                                                             scope.bind_index_buffer(shorts.as_index_buffer());
                                                             scope.draw_indexed_indirect_count(args, count, 1, 5, 3);
                                                         });

    for (auto r = 0; r < rows; ++r)
        for (auto c = 0; c < columns; ++c)
        {
            auto const drawn = (r == 0 && (c == 1 || c == 10 || c == 12)) || (r == 2 && c == 6) || (r == 3 && c == 8)
                            || (c == 4 && (r == 1 || r == 2));
            auto const expected = drawn ? tg::vec2f(float(c), float(r)) : tg::vec2f(-1, -1);
            CHECK(indices_at(pixels, c, r) == expected).context(cc::format("pixel ({}, {})", c, r));
        }
}

ASYNC_INVOCABLE_TEST("sg - an indirect draw count runs thousands of records, every one up to the count and none past "
                     "it",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!sg_test::shaders_reach(*ctx))
        SKIP("no compiler builds this binary's shaders into a format this context accepts");
    if (!ctx->supports(sg::feature::indirect_draw_count))
        SKIP("this device has no indirect draw count");
    if (!ctx->supports(sg::feature::indirect_first_instance))
        SKIP("this device has no indirect first instance");

    // A record a pixel, so each one that ran, and each that did not, shows on its own.
    constexpr auto wide = 250;
    constexpr auto high = 160;
    auto const pipeline = co_await ctx->cached.acquire_raster_pipeline(shaders::draws::indexed_points);
    auto const grid = point_grid(*ctx, wide, high);
    auto const index_buffer
        = ctx->persistent.create_buffer_from_data(cc::vector<u32>{0u}, sg::buffer_usage::index_buffer);
    auto records = cc::vector<sg::draw_indexed_args>();
    for (auto r = 0; r < high; ++r)
        for (auto c = 0; c < wide; ++c)
            records.push_back(
                {.index_count = 1, .instance_count = 1, .first_index = 0, .vertex_offset = c, .first_instance = u32(r)});
    auto const args
        = ctx->persistent.create_buffer_from_data(cc::move(records), sg::buffer_usage::indirect_command_buffer);

    // Metal runs more than 16384 records in chunks, so the first draw's count ends inside its third chunk of three.
    // The second's is past its maximum, which runs all of it, and the third, over records the first left out, runs none.
    constexpr auto first_max = 36000;
    constexpr auto first_count = 34000;
    auto const count = ctx->persistent.create_buffer_from_data(cc::vector<u32>{u32(first_count), 99999u, 0u},
                                                               sg::buffer_usage::indirect_command_buffer);

    auto target = grid_target();
    target.width = wide;
    target.height = high;
    auto const pixels = co_await sg_test::draw_offscreen(
        *ctx, target,
        [&](sg::rendering_scope& scope)
        {
            scope.bind_pipeline(*pipeline);
            grid.bind(scope);
            scope.bind_index_buffer(index_buffer.as_index_buffer());
            scope.draw_indexed_indirect_count(args, count, first_max, 0, 0);
            scope.draw_indexed_indirect_count(args, count, wide * high - first_max, first_max, 1);
            scope.draw_indexed_indirect_count(args, count, wide * high, 0, 2);
        });

    auto wrong = 0;
    for (auto r = 0; r < high; ++r)
        for (auto c = 0; c < wide; ++c)
        {
            auto const record = r * wide + c;
            auto const drawn = record < first_count || record >= first_max;
            auto const expected = drawn ? tg::vec2f(float(c), float(r)) : tg::vec2f(-1, -1);
            wrong += indices_at(pixels, c, r) != expected ? 1 : 0;
        }
    CHECK(wrong == 0);
}

ASYNC_INVOCABLE_TEST("sg - a culling pass compacts the records it keeps and counts them, and the draw reads both in "
                     "the "
                     "same command list",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!sg_test::shaders_reach(*ctx))
        SKIP("no compiler builds this binary's shaders into a format this context accepts");
    if (!ctx->supports(sg::feature::indirect_draw_count))
        SKIP("this device has no indirect draw count");
    if (!ctx->supports(sg::feature::indirect_first_instance))
        SKIP("this device has no indirect first instance");

    auto const draw_pipeline = co_await ctx->cached.acquire_raster_pipeline(shaders::draws::indexed_points);
    auto const cull_pipeline = co_await shaders::draws::keep_drawn.acquire_pipeline(*ctx);
    auto const layout = ctx->cached.acquire_binding_group_layout<shaders::draws::culling>();
    auto const grid = point_grid(*ctx);

    u32 const indices[] = {15, 1, 3, 6};
    auto const index_buffer = ctx->persistent.create_buffer_from_data(indices, sg::buffer_usage::index_buffer);

    // Candidate r would draw one point in row r, at columns 1, 3, 6 and 8; the culling keeps 0 and 2, which have an instance.
    using record = shaders::draws::indexed_args;
    record const candidates[] = {
        {.index_count = 1, .instance_count = 1, .first_index = 1, .vertex_offset = 0, .first_instance = 0},
        {.index_count = 1, .instance_count = 0, .first_index = 2, .vertex_offset = 0, .first_instance = 1},
        {.index_count = 1, .instance_count = 1, .first_index = 3, .vertex_offset = 0, .first_instance = 2},
        {.index_count = 1, .instance_count = 0, .first_index = 3, .vertex_offset = 2, .first_instance = 3},
    };
    // What `kept` holds before the culling: a record drawing column 15 of every row, which a draw reading past the count would show.
    auto const decoy
        = record{.index_count = 1, .instance_count = 4, .first_index = 0, .vertex_offset = 0, .first_instance = 0};
    auto const indirect = sg::buffer_usage::readwrite_buffer | sg::buffer_usage::indirect_command_buffer;
    auto const candidate_buffer = ctx->persistent.create_buffer_from_data(candidates, sg::buffer_usage::readonly_buffer);
    auto const kept = ctx->persistent.create_buffer_from_data(cc::vector<record>{decoy, decoy, decoy, decoy}, indirect);
    auto const count = ctx->persistent.create_buffer_from_data(cc::vector<u32>{0u}, indirect);

    auto const before = ctx->metrics.stats();
    auto const pixels = co_await sg_test::draw_offscreen_passes(
        *ctx, grid_target(),
        [&](sg::command_list& cmd, sg_test::offscreen_targets const& targets)
        {
            auto const group
                = ctx->transient.create_binding_group(cmd, layout,
                                                      shaders::draws::culling{
                                                          .candidates = candidate_buffer.as_readonly_buffer(),
                                                          .kept = kept.as_readwrite_buffer(),
                                                          .count = count.as_readwrite_buffer(),
                                                      });
            cmd.compute.bind_pipeline(*cull_pipeline);
            cmd.compute.bind_group(0, *group);
            cmd.compute.dispatch_groups(4);
            // The draw reads both as indirect arguments; prepared, their barrier goes out as the scope opens.
            cmd.raster.prepare_indirect_args(kept);
            cmd.raster.prepare_indirect_args(count);

            auto info = targets.cleared();
            info.target_set = shaders::draws::index_target::name;
            auto scope = cmd.raster.render_to(info);
            scope.bind_pipeline(*draw_pipeline);
            grid.bind(scope);
            scope.bind_index_buffer(index_buffer.as_index_buffer());
            scope.draw_indexed_indirect_count(kept.reinterpret_as<sg::draw_indexed_args>(), count, 4);
        });

    for (auto r = 0; r < rows; ++r)
        for (auto c = 0; c < columns; ++c)
        {
            auto const drawn = (r == 0 && c == 1) || (r == 2 && c == 6);
            auto const expected = drawn ? tg::vec2f(float(c), float(r)) : tg::vec2f(-1, -1);
            CHECK(indices_at(pixels, c, r) == expected).context(cc::format("pixel ({}, {})", c, r));
        }

    auto const d = ctx->metrics.stats() - before;
    sg_test::require_counted(d, sg::stat::render_pass_splits);
    CHECK(d[sg::stat::render_pass_splits] == 0);
}

ASYNC_INVOCABLE_TEST("sg - an indirect draw count draws under what the scope bound: its inline constants, and a "
                     "pipeline whose layout binds a sampler",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!sg_test::shaders_reach(*ctx))
        SKIP("no compiler builds this binary's shaders into a format this context accepts");
    if (!ctx->supports(sg::feature::indirect_draw_count))
        SKIP("this device has no indirect draw count");
    if (!ctx->supports(sg::feature::indirect_first_instance))
        SKIP("this device has no indirect first instance");

    auto const tagged = co_await ctx->cached.acquire_raster_pipeline(shaders::draws::tagged_points);
    auto const swatched = co_await ctx->cached.acquire_raster_pipeline(shaders::draws::swatched_points);
    auto const layout = ctx->cached.acquire_binding_group_layout<shaders::draws::swatch>();
    auto const grid = point_grid(*ctx);

    u32 const indices[] = {15, 1, 3, 6};
    auto const index_buffer = ctx->persistent.create_buffer_from_data(indices, sg::buffer_usage::index_buffer);

    // Records 0 and 1 draw columns 1 and 3 of rows 0 and 1; records 2 and 3 columns 6 and 8 of rows 2 and 3.
    // Each draw runs the first of its two records, so columns 3 and 8 stay empty.
    sg::draw_indexed_args const records[] = {
        {.index_count = 1, .instance_count = 1, .first_index = 1, .vertex_offset = 0, .first_instance = 0},
        {.index_count = 1, .instance_count = 1, .first_index = 2, .vertex_offset = 0, .first_instance = 1},
        {.index_count = 1, .instance_count = 1, .first_index = 3, .vertex_offset = 0, .first_instance = 2},
        {.index_count = 1, .instance_count = 1, .first_index = 3, .vertex_offset = 2, .first_instance = 3},
    };
    auto const args = ctx->persistent.create_buffer_from_data(records, sg::buffer_usage::indirect_command_buffer);
    auto const count
        = ctx->persistent.create_buffer_from_data(cc::vector<u32>{1u}, sg::buffer_usage::indirect_command_buffer);

    // One texel, whose red the swatched points write as their third index.
    auto const texel = sg::texture_2d::from_raw(ctx->persistent.create_raw_texture({
        .format = sg::pixel_format::rgba8_unorm,
        .dimension = sg::texture_dimension::d2,
        .width = 1,
        .height = 1,
        .usage = sg::texture_usage::texture | sg::texture_usage::copy_dst,
    }));
    byte const red[] = {byte(255), byte(0), byte(0), byte(255)};

    auto const pixels = co_await sg_test::draw_offscreen_passes(
        *ctx, grid_target(),
        [&](sg::command_list& cmd, sg_test::offscreen_targets const& targets)
        {
            cmd.upload.bytes_to_texture(texel.raw(), cc::span<byte const>(red));
            auto const group = ctx->transient.create_binding_group(
                cmd, layout, shaders::draws::swatch{.texels = texel.as_texture_view()});
            cmd.raster.prepare_group(*swatched, 0, *group);

            auto info = targets.cleared();
            info.target_set = shaders::draws::index_target::name;
            auto scope = cmd.raster.render_to(info);
            grid.bind(scope);
            scope.bind_index_buffer(index_buffer.as_index_buffer());
            scope.bind_pipeline(*tagged);
            scope.set_inline_constants(shaders::draws::draw_tag{.tag = 7.0f});
            scope.draw_indexed_indirect_count(args, count, 2, 0);
            scope.bind_pipeline(*swatched);
            grid.bind(scope);
            scope.bind_index_buffer(index_buffer.as_index_buffer());
            scope.bind_group(0, *group);
            scope.draw_indexed_indirect_count(args, count, 2, 2);
        });

    for (auto r = 0; r < rows; ++r)
        for (auto c = 0; c < columns; ++c)
        {
            auto const v = pixels[0].rgba_float(c, r);
            auto const drawn = (r == 0 && c == 1) || (r == 2 && c == 6);
            auto const third = r == 0 ? 7.0f : 1.0f;
            auto const expected = drawn ? tg::vec3f(float(c), float(r), third) : tg::vec3f(-1, -1, -1);
            CHECK(tg::vec3f(v[0], v[1], v[2]) == expected).context(cc::format("pixel ({}, {})", c, r));
        }
}

ASYNC_INVOCABLE_TEST("sg - vertex buffers bound from a first slot other than 0 feed the slots they name",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!sg_test::shaders_reach(*ctx))
        SKIP("no compiler builds this binary's shaders into a format this context accepts");

    auto const pipeline = co_await ctx->cached.acquire_raster_pipeline(shaders::draws::indexed_points);
    auto const grid = point_grid(*ctx);
    // A second instance buffer whose rows run bottom to top, bound alone at slot 1 between two draws.
    auto reversed = cc::vector<shaders::draws::indexed_point::per_instance>();
    for (auto r = rows - 1; r >= 0; --r)
        reversed.push_back({.row = 1.0f - (2.0f * float(r) + 1.0f) / float(rows)});
    auto const reversed_rows
        = ctx->persistent.create_buffer_from_data(cc::move(reversed), sg::buffer_usage::vertex_buffer);

    auto const pixels
        = co_await sg_test::draw_offscreen(*ctx, grid_target(),
                                           [&](sg::rendering_scope& scope)
                                           {
                                               scope.bind_pipeline(*pipeline);
                                               grid.bind(scope);
                                               // instance 0 in row 0
                                               scope.draw({.vertex_range = {.offset = 0, .size = 1}});
                                               scope.bind_vertex_buffers({reversed_rows.as_vertex_buffer()}, 1);
                                               // instance 0 now in the last row, and the vertices unchanged
                                               scope.draw({.vertex_range = {.offset = 1, .size = 1}});
                                           });

    CHECK(indices_at(pixels, 0, 0) == tg::vec2f(0, 0));
    CHECK(indices_at(pixels, 1, rows - 1) == tg::vec2f(1, 0));
    CHECK(indices_at(pixels, 1, 0) == tg::vec2f(-1, -1));
}

ASYNC_INVOCABLE_TEST("sg - inline constants set between two draws reach each its own", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!sg_test::shaders_reach(*ctx))
        SKIP("no compiler builds this binary's shaders into a format this context accepts");

    auto const pipeline = co_await ctx->cached.acquire_raster_pipeline(shaders::draws::tagged_points);
    auto const grid = point_grid(*ctx);

    // Column 2 drawn tagged 7, then column 5 tagged 9, in one scope.
    auto const pixels
        = co_await sg_test::draw_offscreen(*ctx, grid_target(),
                                           [&](sg::rendering_scope& scope)
                                           {
                                               scope.bind_pipeline(*pipeline);
                                               grid.bind(scope);
                                               scope.set_inline_constants(shaders::draws::draw_tag{.tag = 7.0f});
                                               scope.draw({.vertex_range = {.offset = 2, .size = 1}});
                                               scope.set_inline_constants(shaders::draws::draw_tag{.tag = 9.0f});
                                               scope.draw({.vertex_range = {.offset = 5, .size = 1}});
                                           });

    CHECK(pixels[0].rgba_float(2, 0) == tg::vec4f(2, 0, 7, 1));
    CHECK(pixels[0].rgba_float(5, 0) == tg::vec4f(5, 0, 9, 1));
}

ASYNC_INVOCABLE_TEST("sg - an inline constants block that ends short of its alignment reaches the shader whole",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!sg_test::shaders_reach(*ctx))
        SKIP("no compiler builds this binary's shaders into a format this context accepts");

    // Otherwise the block is the size WGSL rounds it to, and this test is the one above.
    static_assert(sizeof(shaders::draws::tinted_tag) % 16 != 0);

    auto const pipeline = co_await ctx->cached.acquire_raster_pipeline(shaders::draws::tinted_points);
    auto const grid = point_grid(*ctx);

    auto const pixels = co_await sg_test::draw_offscreen(
        *ctx, grid_target(),
        [&](sg::rendering_scope& scope)
        {
            scope.bind_pipeline(*pipeline);
            grid.bind(scope);
            scope.set_inline_constants(shaders::draws::tinted_tag{.tint = tg::vec4f(0, 0, 0, 4), .tag = 7.0f});
            scope.draw({.vertex_range = {.offset = 2, .size = 1}});
        });

    CHECK(pixels[0].rgba_float(2, 0) == tg::vec4f(2, 0, 7, 4));
}

ASYNC_INVOCABLE_TEST("sg - a matrix and an array cross from the vertex to the pixel stage, piece by piece",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!sg_test::shaders_reach(*ctx))
        SKIP("no compiler builds this binary's shaders into a format this context accepts");

    auto const pipeline = co_await ctx->cached.acquire_raster_pipeline(shaders::draws::linked_points);
    auto const grid = point_grid(*ctx);
    auto const pixels = co_await sg_test::draw_offscreen(
        *ctx, grid_target(),
        [&](sg::rendering_scope& scope)
        {
            scope.bind_pipeline(*pipeline);
            grid.bind(scope);
            scope.draw({.vertex_range = {.offset = 0, .size = columns}, .instance_range = {.offset = 0, .size = rows}});
        });

    for (auto r = 0; r < rows; ++r)
        for (auto c = 0; c < columns; ++c)
        {
            // the vertex stage adds 10 to the weight its vertex index picks, at a runtime index
            float weights[] = {float(c), float(r), 0.5f};
            weights[c % 3] += 10.0f;
            auto const expected = tg::vec4f(float(2 * c + 1), 2.0f + weights[1], weights[c % 3], float(c - r));
            CHECK(pixels[0].rgba_float(c, r) == expected).context(cc::format("pixel ({}, {})", c, r));
        }
}

ASYNC_INVOCABLE_TEST("sg - a vertex buffer feeds an array per vertex and a matrix per instance, an attribute per piece",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!sg_test::shaders_reach(*ctx))
        SKIP("no compiler builds this binary's shaders into a format this context accepts");

    using framed = shaders::draws::framed_point;
    auto const pipeline = co_await ctx->cached.acquire_raster_pipeline(shaders::draws::framed_points);

    // tags (c + 1, 10, c / 2) per column, and per row r a frame whose first column (1, r, 0) is no row of it
    auto v = cc::vector<framed::per_vertex>();
    for (auto c = 0; c < columns; ++c)
        v.push_back({.column = -1.0f + (2.0f * float(c) + 1.0f) / float(columns),
                     .tags = {float(c + 1), 10.0f, 0.5f * float(c)}});
    auto i = cc::vector<framed::per_instance>();
    for (auto r = 0; r < rows; ++r)
        i.push_back(
            {.row = 1.0f - (2.0f * float(r) + 1.0f) / float(rows),
             .frame = tg::mat3f::make_from_cols(tg::vec3f(1, float(r), 0), tg::vec3f(0, 1, 0), tg::vec3f(0, 0, 2))});
    auto const vertices = ctx->persistent.create_buffer_from_data(cc::move(v), sg::buffer_usage::vertex_buffer);
    auto const instances = ctx->persistent.create_buffer_from_data(cc::move(i), sg::buffer_usage::vertex_buffer);

    auto const pixels = co_await sg_test::draw_offscreen(
        *ctx, grid_target(),
        [&](sg::rendering_scope& scope)
        {
            scope.bind_pipeline(*pipeline);
            scope.bind_vertex_buffers(framed::buffers{.per_vertex = vertices, .per_instance = instances}.views());
            scope.draw({.vertex_range = {.offset = 0, .size = columns}, .instance_range = {.offset = 0, .size = rows}});
        });

    for (auto r = 0; r < rows; ++r)
        for (auto c = 0; c < columns; ++c)
        {
            auto const a = float(c + 1);
            auto const expected = tg::vec4f(a, a * float(r) + 10.0f, float(c), 0.5f * float(c));
            CHECK(pixels[0].rgba_float(c, r) == expected).context(cc::format("pixel ({}, {})", c, r));
        }
}
