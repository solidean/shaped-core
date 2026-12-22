#include <clean-core/container/vector.hh>
#include <clean-core/thread/async_coroutine.hh>
#include <nexus/async-test.hh>
#include <nexus/test.hh>
#include <shaped-graphics/all.hh>

using namespace cc::primitive_defines;

// Debug names and GPU markers change nothing the GPU does, so what a test can say is that they record cleanly:
// the work around them still lands, and no validation layer logs an error, which the log rule would fail the test on.

ASYNC_INVOCABLE_TEST("sg - debug names and nested markers record around work without disturbing it",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);

    auto const buffer = ctx->persistent.create_buffer<u32>(64, sg::buffer_usage::copy_src | sg::buffer_usage::copy_dst);
    buffer.set_debug_name("debug-marker-test buffer");
    auto const target
        = ctx->persistent.create_texture_2d({.format = sg::pixel_format::rgba8_unorm,
                                             .width = 8,
                                             .height = 8,
                                             .usage = sg::texture_usage::render_target | sg::texture_usage::copy_src});
    target.set_debug_name("debug-marker-test target");
    target.raw()->set_debug_name("renamed, which is allowed");

    auto cmd = ctx->create_command_list();
    {
        auto const outer = cmd->debug_marker("outer");
        cmd->insert_debug_marker("a point");
        {
            auto const inner = cmd->debug_marker("inner");
            cmd->copy.fill_buffer({.dst = buffer.raw(), .value = 0x11223344u});
        }
        {
            auto pass = cmd->raster.render_to(
                {.color_targets = {target.as_render_target_view().cleared(tg::vec4f(1, 0, 0, 1))}});
            auto const in_pass = cmd->debug_marker("inside the scope");
            cmd->insert_debug_marker("a point inside the scope");
        }
    }
    auto const words = cmd->download.bytes_from_buffer(buffer.raw(), 0, 64 * 4);
    auto const pixels = cmd->download.bytes_from_texture(target.raw());
    ctx->submit_command_list(cc::move(cmd));

    auto const got = co_await words.bytes();
    REQUIRE(got.size() == 64 * 4);
    auto wrong = 0;
    for (auto at = isize(0); at < got.size(); at += 4)
        wrong += (u32(got[at]) | u32(got[at + 1]) << 8 | u32(got[at + 2]) << 16 | u32(got[at + 3]) << 24) != 0x11223344u
                   ? 1
                   : 0;
    CHECK(wrong == 0);

    auto const texels = co_await pixels.bytes();
    REQUIRE(texels.size() == 8 * 8 * 4);
    CHECK(texels[0] == byte(255));
    CHECK(texels[1] == byte(0));
}
