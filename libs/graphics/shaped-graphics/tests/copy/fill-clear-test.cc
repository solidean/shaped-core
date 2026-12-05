#include <clean-core/container/span.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/thread/async_coroutine.hh>
#include <nexus/async-test.hh>
#include <nexus/test.hh>
#include <shaped-graphics/all.hh>
#include <typed-geometry/scalar/half_float.hh>

using namespace cc::primitive_defines;

// cmd.copy.fill_buffer and cmd.copy.clear_texture_float / _uint over the public sg API, on every available backend.
// Each runs once on a resource the backend can clear natively and once on one that takes the upload fallback.

namespace
{
[[nodiscard]] u32 word_at(cc::span<byte const> bytes, isize at)
{
    return u32(bytes[at]) | u32(bytes[at + 1]) << 8 | u32(bytes[at + 2]) << 16 | u32(bytes[at + 3]) << 24;
}

sg::raw_texture_handle make_texture(sg::context_handle const& ctx,
                                    sg::pixel_format format,
                                    int size,
                                    int mips,
                                    bool image,
                                    cc::optional<int> layers = {})
{
    auto usage
        = sg::texture_usages(sg::texture_usage::texture) | sg::texture_usage::copy_src | sg::texture_usage::copy_dst;
    if (image)
        usage |= sg::texture_usage::image;
    return ctx->persistent.create_raw_texture({
        .format = format,
        .dimension = sg::texture_dimension::d2,
        .width = size,
        .height = size,
        .mip_levels = mips,
        .array_layers = layers,
        .usage = usage,
    });
}
} // namespace

ASYNC_INVOCABLE_TEST("sg - a fill writes its word over the range and leaves the bytes around it",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);

    // readwrite_buffer is what dx12 clears natively; zero is what webgpu clears natively; 0x7f7f7f7f is metal's.
    for (auto const readwrite : {false, true})
        for (auto const value : {0xdeadbeefu, 0u, 0x7f7f7f7fu})
        {
            auto usage = sg::buffer_usages(sg::buffer_usage::copy_src) | sg::buffer_usage::copy_dst;
            if (readwrite)
                usage |= sg::buffer_usage::readwrite_buffer;
            auto const buffer = ctx->persistent.create_raw_buffer(1024, usage);
            auto const before = cc::vector<byte>::create_filled(1024, byte(0xab));

            auto cmd = ctx->create_command_list();
            cmd->upload.bytes_to_buffer(buffer, cc::span<byte const>(before));
            cmd->copy.fill_buffer({.dst = buffer, .value = value, .offset_in_bytes = 64, .size_in_bytes = 512});
            auto const readback = cmd->download.bytes_from_buffer(buffer, 0, 1024);
            ctx->submit_command_list(cc::move(cmd));

            auto const got = co_await readback.bytes();
            REQUIRE(got.size() == 1024);
            auto wrong = 0;
            for (auto at = isize(0); at < 1024; at += 4)
            {
                auto const inside = at >= 64 && at < 64 + 512;
                wrong += word_at(got, at) != (inside ? value : 0xababababu) ? 1 : 0;
            }
            CHECK(wrong == 0);
        }
}

ASYNC_INVOCABLE_TEST("sg - a fill with no size runs to the buffer's end", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    auto const buffer = ctx->persistent.create_raw_buffer(256, sg::buffer_usage::copy_src | sg::buffer_usage::copy_dst);

    auto cmd = ctx->create_command_list();
    cmd->copy.fill_buffer({.dst = buffer, .value = 0u});
    cmd->copy.fill_buffer({.dst = buffer, .value = 0x01020304u, .offset_in_bytes = 128});
    auto const readback = cmd->download.bytes_from_buffer(buffer, 0, 256);
    ctx->submit_command_list(cc::move(cmd));

    auto const got = co_await readback.bytes();
    REQUIRE(got.size() == 256);
    auto wrong = 0;
    for (auto at = isize(0); at < 256; at += 4)
        wrong += word_at(got, at) != (at < 128 ? 0u : 0x01020304u) ? 1 : 0;
    CHECK(wrong == 0);
}

ASYNC_INVOCABLE_TEST("sg - a float clear writes one mip of an rgba8 texture and leaves the other",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);

    for (auto const image : {false, true})
    {
        auto const texture = make_texture(ctx, sg::pixel_format::rgba8_unorm, 16, 2, image);
        auto const zeros = cc::vector<byte>::create_filled(16 * 16 * 4, byte(0));

        auto cmd = ctx->create_command_list();
        cmd->upload.bytes_to_texture(texture, cc::span<byte const>(zeros));
        cmd->copy.clear_texture_float(
            {.texture = texture,
             .value = tg::vec4f(0.2f, 0.6f, 0.8f, 1.0f),
             .range = sg::subresource_range({.start = 1, .end = 2}, {.start = 0, .end = 1}, {.start = 0, .end = 1})});
        auto const mip0 = cmd->download.bytes_from_texture(texture, {.mip_level = 0});
        auto const mip1 = cmd->download.bytes_from_texture(texture, {.mip_level = 1});
        ctx->submit_command_list(cc::move(cmd));

        auto const got0 = co_await mip0.bytes();
        auto const got1 = co_await mip1.bytes();
        REQUIRE(got0.size() == 16 * 16 * 4);
        REQUIRE(got1.size() == 8 * 8 * 4);
        auto wrong0 = 0;
        for (auto const b : got0)
            wrong0 += b != byte(0) ? 1 : 0;
        auto wrong1 = 0;
        for (auto at = isize(0); at < got1.size(); at += 4)
            wrong1 += word_at(got1, at) != (51u | 153u << 8 | 204u << 16 | 255u << 24) ? 1 : 0;
        CHECK(wrong0 == 0);
        CHECK(wrong1 == 0);
    }
}

ASYNC_INVOCABLE_TEST("sg - a float clear of half and full floats keeps each channel's value",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);

    auto const value = tg::vec4f(1.5f, -2.0f, 0.25f, 3.0f);
    for (auto const image : {false, true})
    {
        auto const half = make_texture(ctx, sg::pixel_format::rgba16_float, 4, 1, image);
        auto const full = make_texture(ctx, sg::pixel_format::r32_float, 4, 1, image);

        auto cmd = ctx->create_command_list();
        cmd->copy.clear_texture_float({.texture = half, .value = value});
        cmd->copy.clear_texture_float({.texture = full, .value = value});
        auto const half_back = cmd->download.bytes_from_texture(half);
        auto const full_back = cmd->download.bytes_from_texture(full);
        ctx->submit_command_list(cc::move(cmd));

        auto const got_half = co_await half_back.bytes();
        auto const got_full = co_await full_back.bytes();
        REQUIRE(got_half.size() == 4 * 4 * 8);
        REQUIRE(got_full.size() == 4 * 4 * 4);
        auto wrong = 0;
        for (auto texel = isize(0); texel < 16; ++texel)
        {
            for (auto c = 0; c < 4; ++c)
            {
                auto const at = texel * 8 + c * 2;
                auto const bits = u16(u32(got_half[at]) | u32(got_half[at + 1]) << 8);
                wrong += bits != tg::f16(value[c]).bits() ? 1 : 0;
            }
            wrong += word_at(got_full, texel * 4) != cc::bit_cast<u32>(value[0]) ? 1 : 0;
        }
        CHECK(wrong == 0);
    }
}

ASYNC_INVOCABLE_TEST("sg - a uint clear writes one layer of an array and leaves the others",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);

    for (auto const image : {false, true})
    {
        auto const texture = make_texture(ctx, sg::pixel_format::rgba16_uint, 4, 1, image, 3);
        auto const zeros = cc::vector<byte>::create_filled(4 * 4 * 8, byte(0));

        auto cmd = ctx->create_command_list();
        for (auto layer = 0; layer < 3; ++layer)
            cmd->upload.bytes_to_texture(texture, cc::span<byte const>(zeros), {.array_layer = layer});
        cmd->copy.clear_texture_uint({.texture = texture,
                                      .value = tg::vec<4, u32>(1u, 2u, 65535u, 7u),
                                      .range = sg::subresource_index{.array_layer = 1}});
        cc::vector<sg::bytes_future> layers;
        for (auto layer = 0; layer < 3; ++layer)
            layers.push_back(cmd->download.bytes_from_texture(texture, {.array_layer = layer}));
        ctx->submit_command_list(cc::move(cmd));

        u16 const expected[4] = {1, 2, 65535, 7};
        for (auto layer = 0; layer < 3; ++layer)
        {
            auto const got = co_await layers[layer].bytes();
            REQUIRE(got.size() == 4 * 4 * 8);
            auto wrong = 0;
            for (auto at = isize(0); at < got.size(); at += 2)
            {
                auto const channel = u16(u32(got[at]) | u32(got[at + 1]) << 8);
                wrong += channel != (layer == 1 ? expected[(at / 2) % 4] : u16(0)) ? 1 : 0;
            }
            CHECK(wrong == 0);
        }
    }
}
