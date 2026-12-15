#include <clean-core/common/utility.hh> // CC_DEFER
#include <clean-core/container/span.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/fwd.hh> // cc::byte
#include <clean-core/thread/async_coroutine.hh>
#include <nexus/async-test.hh>
#include <nexus/test.hh>
#include <shaped-graphics/command_list/command_list.hh>
#include <shaped-graphics/context/context.hh>
#include <shaped-graphics/resource/buffer.hh>
#include <shaped-graphics/resource/raw_buffer.hh>
#include <shaped-graphics/types.hh>

using namespace cc::primitive_defines;

// Backend-agnostic inline buffer transfer: upload / download over the public sg API, run against every
// available backend (see tests/context/context-test.cc for the invocable/alias mechanism). These pin the
// CPU↔GPU contract sg promises; per-backend mechanics (ring reclaim, actor cancellation) live with the
// backend (e.g. backends/dx12/tests/dx12-transfer-test.cc).

namespace
{
// Fills a byte pattern; value(i) keeps producer/checker in sync.
auto pattern = [](int i) { return byte(i & 0xFF); };

sg::raw_buffer_handle make_transfer_buffer(sg::context_handle const& ctx, isize size)
{
    auto buf = ctx->persistent.create_raw_buffer(size, sg::buffer_usage::copy_src | sg::buffer_usage::copy_dst);
    CC_ASSERT(buf != nullptr, "transfer test buffer allocation failed");
    return buf;
}
} // namespace

ASYNC_INVOCABLE_TEST("sg - upload then download the same buffer in one list", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    auto const buf = make_transfer_buffer(ctx, 256);

    byte src[256];
    for (int i = 0; i < 256; ++i)
        src[i] = pattern(i);

    // Single command list: the backend must order the download read after the upload write.
    auto cmd = ctx->create_command_list();
    REQUIRE(cmd != nullptr);
    cmd->upload.bytes_to_buffer(buf, cc::span<byte const>(src, 256));
    auto future = cmd->download.bytes_from_buffer(buf, 0, 256);
    ctx->submit_command_list(cc::move(cmd));

    auto const bytes = co_await future.bytes();
    REQUIRE(bytes.size() == 256);
    bool matches = true;
    for (int i = 0; i < 256; ++i)
        if (bytes[i] != pattern(i))
            matches = false;
    CHECK(matches);
}

ASYNC_INVOCABLE_TEST("sg - upload and download across separate lists", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    auto const buf = make_transfer_buffer(ctx, 256);

    byte src[256];
    for (int i = 0; i < 256; ++i)
        src[i] = pattern(i);

    auto up = ctx->create_command_list();
    REQUIRE(up != nullptr);
    up->upload.bytes_to_buffer(buf, cc::span<byte const>(src, 256));
    ctx->submit_command_list(cc::move(up));

    auto down = ctx->create_command_list();
    REQUIRE(down != nullptr);
    auto future = down->download.bytes_from_buffer(buf, 0, 256);
    ctx->submit_command_list(cc::move(down));

    auto const bytes = co_await future.bytes();
    CHECK(bytes.size() == 256);
    CHECK(bytes[100] == pattern(100));
}

ASYNC_INVOCABLE_TEST("sg - typed upload/download round-trips", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    auto const buf = make_transfer_buffer(ctx, isize(4) * sizeof(int));

    int const in[4] = {5, 6, 7, 8};
    auto cmd = ctx->create_command_list();
    REQUIRE(cmd != nullptr);
    cmd->upload.data_to_buffer(buf, cc::span<int const>(in, 4));
    auto future = cmd->download.data_from_buffer<int>(buf, 0, 4);
    ctx->submit_command_list(cc::move(cmd));

    auto const data = co_await future.data();
    REQUIRE(data.size() == 4);
    CHECK(data[0] == 5);
    CHECK(data[3] == 8);
}

// The buffer<T> overloads of upload/download: `T` comes from the buffer alone, so nothing is spelled out twice and the span / pod / offset all agree on it.
// Pins that a cc::vector, a C array and a braced list all convert to the span parameter.
// That deduction is non-obvious — `T` is deduced only from the buffer, via type_identity_t — and would silently regress into "no matching overload".
ASYNC_INVOCABLE_TEST("sg - typed buffer<T> upload/download need no raw()", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    auto const buf = ctx->persistent.create_buffer<int>(4, sg::buffer_usage::copy_src | sg::buffer_usage::copy_dst);

    auto const in = cc::vector<int>{5, 6, 7, 8};
    auto cmd = ctx->create_command_list();
    REQUIRE(cmd != nullptr);
    cmd->upload.data_to_buffer(buf, in);               // cc::vector -> span<int const>
    cmd->upload.pod_to_buffer(buf, 42, 1);             // single element, offset counted in ints
    auto future = cmd->download.data_from_buffer(buf); // whole buffer; T deduced, no <int>
    ctx->submit_command_list(cc::move(cmd));

    auto const data = co_await future.data();
    REQUIRE(data.size() == 4);
    CHECK(data[0] == 5);
    CHECK(data[1] == 42); // pod_to_buffer overwrote element 1
    CHECK(data[3] == 8);

    // The other span sources, and the ranged download overload.
    int const raw_array[2] = {100, 200};
    auto cmd2 = ctx->create_command_list();
    REQUIRE(cmd2 != nullptr);
    cmd2->upload.data_to_buffer(buf, raw_array, 2); // C array
    cmd2->upload.data_to_buffer(buf, {11, 22});     // braced list
    auto future2 = cmd2->download.data_from_buffer(buf, 1, 3);
    ctx->submit_command_list(cc::move(cmd2));

    auto const data2 = co_await future2.data();
    REQUIRE(data2.size() == 3);
    CHECK(data2[0] == 22);  // element 1 <- braced list
    CHECK(data2[1] == 100); // element 2 <- C array
    CHECK(data2[2] == 200);
}

ASYNC_INVOCABLE_TEST("sg - upload at an offset, download a partial range", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    auto const buf = make_transfer_buffer(ctx, 256);

    // Upload only the middle 128 bytes; download exactly that window back.
    byte mid[128];
    for (int i = 0; i < 128; ++i)
        mid[i] = pattern(0x40 + i);

    auto up = ctx->create_command_list();
    REQUIRE(up != nullptr);
    up->upload.bytes_to_buffer(buf, cc::span<byte const>(mid, 128), 64);
    ctx->submit_command_list(cc::move(up));

    auto down = ctx->create_command_list();
    REQUIRE(down != nullptr);
    auto future = down->download.bytes_from_buffer(buf, 64, 128);
    ctx->submit_command_list(cc::move(down));

    auto const bytes = co_await future.bytes();
    REQUIRE(bytes.size() == 128);
    bool matches = true;
    for (int i = 0; i < 128; ++i)
        if (bytes[i] != pattern(0x40 + i))
            matches = false;
    CHECK(matches);
}

ASYNC_INVOCABLE_TEST("sg - multiple uploads in one list, last writer wins", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    auto const buf = make_transfer_buffer(ctx, 16);

    byte first[16];
    byte second[16];
    for (int i = 0; i < 16; ++i)
    {
        first[i] = byte(0xAA);
        second[i] = byte(0xBB);
    }

    auto cmd = ctx->create_command_list();
    REQUIRE(cmd != nullptr);
    cmd->upload.bytes_to_buffer(buf, cc::span<byte const>(first, 16));
    cmd->upload.bytes_to_buffer(buf, cc::span<byte const>(second, 16)); // overwrites
    auto future = cmd->download.bytes_from_buffer(buf, 0, 16);
    ctx->submit_command_list(cc::move(cmd));

    auto const bytes = co_await future.bytes();
    bool all_second = true;
    for (int i = 0; i < 16; ++i)
        if (bytes[i] != byte(0xBB))
            all_second = false;
    CHECK(all_second);
}

INVOCABLE_TEST("sg - empty transfers are no-ops", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    auto const buf = make_transfer_buffer(ctx, 16);

    auto cmd = ctx->create_command_list();
    REQUIRE(cmd != nullptr);
    cmd->upload.bytes_to_buffer(buf, cc::span<byte const>()); // no-op
    auto future = cmd->download.bytes_from_buffer(buf, 0, 0);
    CHECK(future.is_valid());
    CHECK(future.is_ready()); // zero-size read is immediately ready

    auto const bytes = future.try_get_bytes();
    REQUIRE(bytes.has_value());
    CHECK(bytes.value().empty());
    ctx->submit_command_list(cc::move(cmd));
}

// A submitted readback is deliverable without advancing the epoch.
// Awaiting the bytes is the completion guarantee, and once they are back is_ready() must agree.
ASYNC_INVOCABLE_TEST("sg - an awaited readback is delivered without an epoch advance", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    auto const buf = make_transfer_buffer(ctx, 256);

    byte src[256];
    for (int i = 0; i < 256; ++i)
        src[i] = pattern(i);

    auto up = ctx->create_command_list();
    REQUIRE(up != nullptr);
    up->upload.bytes_to_buffer(buf, cc::span<byte const>(src, 256));
    ctx->submit_command_list(cc::move(up));

    auto down = ctx->create_command_list();
    REQUIRE(down != nullptr);
    auto future = down->download.bytes_from_buffer(buf, 0, 256);
    ctx->submit_command_list(cc::move(down));

    // No advance_epoch: the future is awaitable as soon as its list is submitted.
    auto const bytes = co_await future.bytes();
    REQUIRE(bytes.size() == 256);
    CHECK(future.is_ready()); // the await delivered -> the non-blocking poll now agrees
    bool matches = true;
    for (int i = 0; i < 256; ++i)
        if (bytes[i] != pattern(i))
            matches = false;
    CHECK(matches);
}

INVOCABLE_TEST("sg - wait_for on an invalid future yields nullopt", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    CHECK(!sg::bytes_future{}.try_get_bytes().has_value());
    CHECK(!sg::data_future<int>{}.try_get_data().has_value());
}

ASYNC_INVOCABLE_TEST("sg - readback survives an epoch advance", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    auto const buf = make_transfer_buffer(ctx, isize(8) * sizeof(int));

    int const in[8] = {10, 20, 30, 40, 50, 60, 70, 80};
    auto cmd = ctx->create_command_list();
    REQUIRE(cmd != nullptr);
    cmd->upload.data_to_buffer(buf, cc::span<int const>(in, 8));
    auto future = cmd->download.data_from_buffer<int>(buf, 0, 8);
    ctx->submit_command_list(cc::move(cmd));

    ctx->advance_epoch();
    co_await ctx->idle_completion(); // close the epoch and fully drain before reading back

    auto const data = co_await future.data();
    REQUIRE(data.size() == 8);
    CHECK(data[0] == 10);
    CHECK(data[7] == 80);
}

// The inline rings fall back instead of asserting, in both directions.
//
// Two conditions reach the fallback and only one of them is a budget error: a single transfer larger than the whole
// ring is unreachable by any budget, which is why an assert was the wrong answer even in principle.
// CC_ASSERT compiles out in release, so the old behaviour was "silently proceed" there and "die" here — the two
// worst answers to the same question.
ASYNC_INVOCABLE_TEST("sg - an inline upload larger than the ring is staged anyway", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);

    // A small ring, applied at the next advance.
    // vulkan implements this too now; it used to be a no-op there while its own ring-full assert told the caller to
    // call it.
    // Every invocable after this one runs on the same context, so the default ring comes back whatever happens here.
    ctx->upload.set_inline_budget(64 * 1024);
    CC_DEFER
    {
        ctx->upload.set_inline_budget(sg::context_upload_scope::default_inline_budget_bytes);
        if (!ctx->is_device_lost()) // a lost device throws, and this runs in the unwind of that very throw
            ctx->advance_epoch();
    };
    ctx->advance_epoch();
    co_await ctx->idle_completion();

    // The fallback is the subject, so the warning it logs is the expected outcome.
    nx::expect_warning("did not fit the 65536-byte upload ring");

    // Comfortably past the ring, so no wait could ever produce the space.
    auto const count = isize(64 * 1024);
    auto const src = ctx->persistent.create_buffer<u32>(count, sg::buffer_usage::copy_dst | sg::buffer_usage::copy_src);

    auto values = cc::vector<u32>();
    values.resize_to_defaulted(count);
    for (auto i = isize(0); i < count; ++i)
        values[i] = u32(i);

    auto cmd = ctx->create_command_list();
    cmd->upload.data_to_buffer(src, cc::span<u32 const>(values));
    auto const back = cmd->download.data_from_buffer(src);
    (void)ctx->submit_command_list(cc::move(cmd));

    ctx->advance_epoch();
    co_await ctx->idle_completion();

    // Staged through a one-off allocation, and the bytes are the ones we wrote.
    auto const data = back.try_get_data();
    REQUIRE(data.has_value());
    REQUIRE(data.value().size() == count);
    CHECK(data.value()[0] == 0);
    CHECK(data.value()[count - 1] == u32(count - 1));
}

// A budget is applied at the next advance, so what a list staged before asking for it, or stages after, is untouched by it.
// A renderer sizing its rings while it records its first frame is the shape.
ASYNC_INVOCABLE_TEST("sg - a budget set while a list records leaves what the list staged alone",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);

    // Every invocable after this one runs on the same context, so the default rings come back whatever happens here.
    CC_DEFER
    {
        ctx->upload.set_inline_budget(sg::context_upload_scope::default_inline_budget_bytes);
        ctx->download.set_budget(isize(16) << 20); // what every backend starts with
        if (!ctx->is_device_lost()) // a lost device throws, and this runs in the unwind of that very throw
            ctx->advance_epoch();
    };

    auto const count = isize(1024);
    auto const create = [&]
    { return ctx->persistent.create_buffer<u32>(count, sg::buffer_usage::copy_dst | sg::buffer_usage::copy_src); };
    auto const values_from = [&](u32 first)
    {
        auto values = cc::vector<u32>();
        for (auto i = isize(0); i < count; ++i)
            values.push_back(first + u32(i));
        return values;
    };
    auto const before = create();
    auto const after = create();

    auto cmd = ctx->create_command_list();
    cmd->upload.data_to_buffer(before, cc::span<u32 const>(values_from(1)));
    auto const back_before = cmd->download.data_from_buffer(before);
    ctx->upload.set_inline_budget(isize(1) << 20);
    ctx->download.set_budget(isize(1) << 20);
    cmd->upload.data_to_buffer(after, cc::span<u32 const>(values_from(5000)));
    auto const back_after = cmd->download.data_from_buffer(after);
    (void)ctx->submit_command_list(cc::move(cmd));

    // the advance that resizes, with the copies above possibly still running
    ctx->advance_epoch();
    auto next = ctx->create_command_list();
    auto const back_next = next->download.data_from_buffer(before);
    (void)ctx->submit_command_list(cc::move(next));
    ctx->advance_epoch();

    auto const all_from = [&](cc::span<u32 const> got, u32 first)
    {
        auto wrong = 0;
        for (auto i = isize(0); i < got.size(); ++i)
            wrong += got[i] != first + u32(i) ? 1 : 0;
        return got.size() == count && wrong == 0;
    };
    CHECK(all_from(co_await back_before.data(), 1));
    CHECK(all_from(co_await back_after.data(), 5000));
    CHECK(all_from(co_await back_next.data(), 1));
}

// The other condition: each transfer fits the ring, but one epoch's worth of them does not, with nothing in flight to
// reclaim.
// Waiting cannot help there either — the space is held by the epoch still being recorded.
ASYNC_INVOCABLE_TEST("sg - one epoch's inline transfers may exceed the ring", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);

    // Every invocable after this one runs on the same context, so the default ring comes back whatever happens here.
    ctx->upload.set_inline_budget(64 * 1024);
    CC_DEFER
    {
        ctx->upload.set_inline_budget(sg::context_upload_scope::default_inline_budget_bytes);
        if (!ctx->is_device_lost()) // a lost device throws, and this runs in the unwind of that very throw
            ctx->advance_epoch();
    };
    ctx->advance_epoch();
    co_await ctx->idle_completion();

    nx::expect_warning("did not fit the 65536-byte upload ring");

    auto const chunk = isize(8 * 1024); // u32s: 32 KiB each, so three overrun a 64 KiB ring
    auto values = cc::vector<u32>();
    values.resize_to_defaulted(chunk);
    for (auto i = isize(0); i < chunk; ++i)
        values[i] = u32(i + 1);

    auto cmd = ctx->create_command_list();
    auto buffers = cc::vector<sg::buffer<u32>>();
    for (auto i = 0; i < 4; ++i)
    {
        buffers.push_back(
            ctx->persistent.create_buffer<u32>(chunk, sg::buffer_usage::copy_dst | sg::buffer_usage::copy_src));
        cmd->upload.data_to_buffer(buffers.back(), cc::span<u32 const>(values));
    }
    auto const back = cmd->download.data_from_buffer(buffers.back());
    (void)ctx->submit_command_list(cc::move(cmd));

    ctx->advance_epoch();
    co_await ctx->idle_completion();

    auto const data = back.try_get_data();
    REQUIRE(data.has_value());
    CHECK(data.value()[0] == 1);
    CHECK(data.value()[chunk - 1] == u32(chunk));
}
