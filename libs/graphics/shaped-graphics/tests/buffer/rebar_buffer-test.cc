#include <clean-core/container/span.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/thread/async_coroutine.hh>
#include <nexus/async-test.hh>
#include <nexus/test.hh>
#include <shaped-graphics/all.hh>

using namespace cc::primitive_defines;

// The CPU never reads a rebar buffer, so what a test reads is the GPU's copy of it: a download.

namespace
{
[[nodiscard]] u32 word_at(cc::span<byte const> bytes, isize index)
{
    auto const at = index * 4;
    return u32(bytes[at]) | u32(bytes[at + 1]) << 8 | u32(bytes[at + 2]) << 16 | u32(bytes[at + 3]) << 24;
}
} // namespace

ASYNC_INVOCABLE_TEST("sg - a rebar buffer's writes are what the GPU reads", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!ctx->supports(sg::feature::rebar))
        SKIP("this device has no CPU-visible device memory");

    constexpr isize count = 1024;
    auto const buffer = ctx->persistent.create_rebar_buffer<u32>(
        count, sg::buffer_usage::copy_src | sg::buffer_usage::readonly_buffer);
    CHECK(buffer.element_count() == count);
    CHECK(buffer.as_buffer().usage().has(sg::buffer_usage::readonly_buffer));

    auto words = cc::vector<u32>();
    for (auto i = isize(0); i < count; ++i)
        words.push_back(u32(i) * 2654435761u);
    buffer.write(0, words);

    auto cmd = ctx->create_command_list();
    auto const first = cmd->download.bytes_from_buffer(buffer.raw(), 0, buffer.size_in_bytes());
    ctx->submit_command_list(cc::move(cmd));
    auto const got = co_await first.bytes();
    REQUIRE(got.size() == count * 4);
    auto wrong = 0;
    for (auto i = isize(0); i < count; ++i)
        wrong += word_at(got, i) != words[i] ? 1 : 0;
    CHECK(wrong == 0);

    // Once that read has retired, a write over part of the buffer is what the next submit reads, and the rest stays.
    auto patch = cc::vector<u32>();
    for (auto i = isize(0); i < 16; ++i)
    {
        patch.push_back(0xdeadbeefu ^ u32(i));
        words[100 + i] = patch.back();
    }
    buffer.write(100, patch);

    auto again = ctx->create_command_list();
    auto const second = again->download.bytes_from_buffer(buffer.raw(), 0, buffer.size_in_bytes());
    ctx->submit_command_list(cc::move(again));
    auto const patched = co_await second.bytes();
    REQUIRE(patched.size() == count * 4);
    wrong = 0;
    for (auto i = isize(0); i < count; ++i)
        wrong += word_at(patched, i) != words[i] ? 1 : 0;
    CHECK(wrong == 0);
}

INVOCABLE_TEST("sg - an empty rebar buffer maps nothing and takes an empty write", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!ctx->supports(sg::feature::rebar))
        SKIP("this device has no CPU-visible device memory");

    auto const buffer = ctx->persistent.create_rebar_buffer<u32>(0, sg::buffer_usage::readonly_buffer);
    CHECK(buffer.element_count() == 0);
    CHECK(buffer.size_in_bytes() == 0);
    buffer.write(0, cc::span<u32 const>());
}
