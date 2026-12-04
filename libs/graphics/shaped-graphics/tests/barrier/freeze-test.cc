#include <clean-core/container/pinned_data.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/thread/async_coroutine.hh>
#include <nexus/async-test.hh>
#include <nexus/test.hh>
#include <shaped-graphics/all.hh>

using namespace cc::primitive_defines;

// A frozen resource is read untracked by every list recorded after its freeze is submitted.
// What these pin is that nothing the untracked reads skip was needed: the writes the freeze closes, an upload still in
// flight when it was declared, and the layout a texture was frozen in.
// See libs/graphics/shaped-graphics/docs/concepts/barriers.md.

namespace
{
constexpr int k_count = 4096;
constexpr int k_extent = 8;

cc::vector<u32> pattern(u32 seed)
{
    auto values = cc::vector<u32>::create_uninitialized(k_count);
    for (auto i = 0; i < k_count; ++i)
        values[i] = seed * 2654435761u + u32(i);
    return values;
}

sg::raw_buffer_handle make_buffer(sg::context_handle const& ctx)
{
    return ctx->persistent.create_raw_buffer(k_count * isize(sizeof(u32)),
                                             sg::buffer_usage::copy_src | sg::buffer_usage::copy_dst);
}
} // namespace

ASYNC_INVOCABLE_TEST("sg - a frozen buffer is frozen once its list is submitted, and reads what it was frozen with",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    auto const source = make_buffer(ctx);
    auto const expected = pattern(7);

    auto writer = ctx->create_command_list();
    writer->upload.data_to_buffer(source, expected);
    writer->freeze(source);
    CHECK(source->freezing().is_declared());
    CHECK(!source->is_frozen()); // not until the list is in the queue's order
    ctx->submit_command_list(cc::move(writer));
    CHECK(source->is_frozen());

    // Several lists, each copying the frozen buffer out, none tracking it.
    auto downloads = cc::vector<sg::data_future<u32>>();
    for (auto i = 0; i < 4; ++i)
    {
        auto const copy = make_buffer(ctx);
        auto reader = ctx->create_command_list();
        reader->copy.buffer_data_region<u32>({.src = source, .dst = copy, .count = k_count});
        downloads.push_back(reader->download.data_from_buffer<u32>(copy, 0, k_count));
        ctx->submit_command_list(cc::move(reader));
    }

    co_await ctx->idle_completion();
    for (auto const& download : downloads)
    {
        auto const values = download.try_get_data().value();
        REQUIRE(values.size() == isize(k_count));
        for (auto i = 0; i < k_count; ++i)
            CHECK(values[i] == expected[i]);
    }
}

ASYNC_INVOCABLE_TEST("sg - a buffer frozen behind an async upload is read after the upload lands",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);

    // The freezing list never touches the buffer otherwise, so only the freeze itself makes it wait on the upload,
    // and the lists after it, which track nothing, rely on that wait.
    auto sources = cc::vector<sg::raw_buffer_handle>();
    auto downloads = cc::vector<sg::data_future<u32>>();
    for (auto round = 0u; round < 8u; ++round)
    {
        auto const source = make_buffer(ctx);
        ctx->upload.data_to_buffer<u32>(source, cc::make_pinned_data(pattern(round)), 0);

        auto freezer = ctx->create_command_list();
        freezer->freeze(source);
        ctx->submit_command_list(cc::move(freezer));
        REQUIRE(source->is_frozen());

        auto const copy = make_buffer(ctx);
        auto reader = ctx->create_command_list();
        reader->copy.buffer_data_region<u32>({.src = source, .dst = copy, .count = k_count});
        downloads.push_back(reader->download.data_from_buffer<u32>(copy, 0, k_count));
        ctx->submit_command_list(cc::move(reader));
        sources.push_back(source);
    }

    co_await ctx->idle_completion();
    for (auto round = 0u; round < 8u; ++round)
    {
        auto const values = downloads[round].try_get_data().value();
        auto const expected = pattern(round);
        REQUIRE(values.size() == isize(k_count));
        for (auto i = 0; i < k_count; ++i)
            CHECK(values[i] == expected[i]);
    }
}

ASYNC_INVOCABLE_TEST("sg - dropping the list that froze a buffer undoes the freeze", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    auto const buffer = make_buffer(ctx);

    auto dropped = ctx->create_command_list();
    dropped->freeze(buffer);
    CHECK(buffer->freezing().is_declared());
    ctx->drop_command_list(cc::move(dropped));
    CHECK(!buffer->freezing().is_declared());

    // Writable again, and freezable again.
    auto writer = ctx->create_command_list();
    writer->upload.data_to_buffer(buffer, pattern(3));
    writer->freeze(buffer);
    ctx->submit_command_list(cc::move(writer));
    CHECK(buffer->is_frozen());
    co_await ctx->idle_completion();
}

ASYNC_INVOCABLE_TEST("sg - a frozen texture is read in the layout it was frozen in", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);

    // Rendered to, which leaves it in render_target, then frozen where a download reads it: copy_src itself, and general,
    // which serves every read.
    for (auto const layout : {sg::texture_layout::general, sg::texture_layout::copy_src})
    {
        auto target = ctx->persistent.create_texture_2d(
            {.format = sg::pixel_format::rgba8_unorm,
             .width = k_extent,
             .height = k_extent,
             .usage = sg::texture_usage::render_target | sg::texture_usage::copy_src});
        REQUIRE(target.raw() != nullptr);

        auto writer = ctx->create_command_list();
        {
            auto pass = writer->raster.render_to({.color_targets = {target.as_render_target_view().cleared(tg::vec4f(
                                                      64.0f / 255.0f, 128.0f / 255.0f, 192.0f / 255.0f, 1))}});
        }
        writer->freeze(target.raw(), layout);
        ctx->submit_command_list(cc::move(writer));
        REQUIRE(target.raw()->is_frozen());

        auto futures = cc::vector<sg::bytes_future>();
        for (auto i = 0; i < 3; ++i)
        {
            auto reader = ctx->create_command_list();
            futures.push_back(reader->download.bytes_from_texture(target.raw()));
            ctx->submit_command_list(cc::move(reader));
        }

        for (auto& future : futures)
        {
            auto const pixels = co_await future.bytes();
            REQUIRE(pixels.size() == isize(k_extent * k_extent * 4));
            auto const* const p = reinterpret_cast<u8 const*>(pixels.data());
            for (auto i = 0; i < k_extent * k_extent; ++i)
            {
                CHECK(p[i * 4 + 0] == 64);
                CHECK(p[i * 4 + 1] == 128);
                CHECK(p[i * 4 + 2] == 192);
                CHECK(p[i * 4 + 3] == 255);
            }
        }
    }
}
