#include <clean-core/common/utility.hh> // cc::move
#include <clean-core/container/span.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/fwd.hh> // cc::byte
#include <clean-core/string/format.hh>
#include <clean-core/thread/async_coroutine.hh>
#include <nexus/async-test.hh>
#include <nexus/test.hh>
#include <shaped-graphics/all.hh>
#include <shaped-graphics/binding/binding.hh>
#include <shaped-graphics/binding/binding_group.hh> // sg::named_view
#include <shaped-graphics/command_list/command_list.hh>
#include <shaped-graphics/context/context.hh>
#include <shaped-graphics/exceptions.hh>
#include <shaped-graphics/resource/buffer.hh>
#include <shaped-graphics/resource/raw_buffer.hh>
#include <shaped-graphics/types.hh>

using namespace cc::primitive_defines;

// Backend-agnostic tests for the transient lifetime scope (ctx->transient).
// Per-epoch scratch buffers, the shared bump-allocated heap and its deferred budget, and transient binding-group instantiation.
// Each is an INVOCABLE_TEST run against every available backend — see tests/context/context-test.cc for the mechanism.
// Per-backend transient internals live with the backend — the dx12 bump-heap placement granularity, and the CPU-fed descriptor ring recycling end to end.
// Those are backends/dx12/tests/dx12-transient-test.cc and dx12-compute-test.cc.
// See libs/graphics/shaped-graphics/docs/testing.md for the split.

namespace
{
auto pattern = [](int i) { return byte(i & 0xFF); };

sg::buffer_usages const copy_both = sg::buffer_usage::copy_src | sg::buffer_usage::copy_dst;

// Uploads 256 bytes of pattern(seed+i) into a fresh transient buffer, downloads them, and returns whether
// every byte matched — the round-trip that proves a transient buffer names live, distinct storage.
cc::shared_async<bool> transient_round_trip(sg::context_handle const& ctx, int seed)
{
    // A helper is an unhomed async: it moves to where the device lives before making bound calls.
    if (auto* const home = ctx->device_home())
        co_await cc::async_resume_on(*home);

    byte src[256];
    for (int i = 0; i < 256; ++i)
        src[i] = pattern(seed + i);

    auto down = ctx->create_command_list();
    if (!down)
        co_return false;
    auto buf = ctx->transient.create_buffer_from_bytes(*down, src, sg::buffer_usage::copy_src);
    if (!buf)
        co_return false;
    auto future = down->download.bytes_from_buffer(buf, 0, 256);
    ctx->submit_command_list(cc::move(down));

    auto const bytes = co_await future.bytes();
    if (bytes.size() != 256)
        co_return false;
    for (int i = 0; i < 256; ++i)
        if (bytes[i] != pattern(seed + i))
            co_return false;
    co_return true;
}

struct particle
{
    u32 a, b, c, d;
};
} // namespace

INVOCABLE_TEST("sg - transient buffer has the requested shape", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);

    auto buf = ctx->transient.create_raw_buffer(1024, sg::buffer_usage::constants_buffer);
    REQUIRE(buf != nullptr);
    CHECK(buf->size_in_bytes() == 1024);
    CHECK(buf->usage().has(sg::buffer_usage::constants_buffer));
    CHECK(buf->is_valid()); // fresh: created in the current epoch
}

INVOCABLE_TEST("sg - zero-size transient buffer allocates nothing", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);

    auto buf = ctx->transient.create_raw_buffer(0, {});
    REQUIRE(buf != nullptr);
    CHECK(buf->size_in_bytes() == 0);
    CHECK(buf->is_valid());
}

ASYNC_INVOCABLE_TEST("sg - transient buffer round-trips within its epoch", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    CHECK(co_await transient_round_trip(ctx, 0));
}

ASYNC_INVOCABLE_TEST("sg - transient buffers in one epoch are independent", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);

    byte src_a[128];
    byte src_b[128];
    for (int i = 0; i < 128; ++i)
    {
        src_a[i] = byte(0xA0 + (i & 0xF));
        src_b[i] = byte(0xB0 + (i & 0xF));
    }

    auto down = ctx->create_command_list();
    REQUIRE(down != nullptr);
    auto a = ctx->transient.create_buffer_from_bytes(*down, src_a, sg::buffer_usage::copy_src);
    auto b = ctx->transient.create_buffer_from_bytes(*down, src_b, sg::buffer_usage::copy_src);
    REQUIRE(a != nullptr);
    REQUIRE(b != nullptr);
    auto future_a = down->download.bytes_from_buffer(a, 0, 128);
    auto future_b = down->download.bytes_from_buffer(b, 0, 128);
    ctx->submit_command_list(cc::move(down));

    auto const bytes_a = co_await future_a.bytes();
    auto const bytes_b = co_await future_b.bytes();
    bool ok = true;
    for (int i = 0; i < 128; ++i)
    {
        if (bytes_a[i] != byte(0xA0 + (i & 0xF)))
            ok = false;
        if (bytes_b[i] != byte(0xB0 + (i & 0xF)))
            ok = false;
    }
    CHECK(ok);
}

// The bump head ends wherever the last allocation ended, and a usage with a stricter alignment must not start there.
// Odd sizes across differently aligned usages, all in one epoch, is the order that used to hand a raytracing scratch
// buffer a misaligned offset — found when the test order became random.
INVOCABLE_TEST("sg - transient buffers of different usages in one epoch each land on their own alignment",
               (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);

    auto const usages = {
        sg::buffer_usages(sg::buffer_usage::copy_src),
        sg::buffer_usage::constants_buffer | sg::buffer_usage::copy_dst,
        sg::buffer_usage::readwrite_buffer | sg::buffer_usage::copy_src,
        sg::buffer_usage::vertex_buffer | sg::buffer_usage::copy_dst,
        sg::buffer_usage::index_buffer | sg::buffer_usage::copy_dst,
    };

    auto buffers = cc::vector<sg::raw_buffer_handle>();
    for (auto const size : {isize(1), isize(3), isize(17)})
        for (auto const usage : usages)
        {
            // An offset a usage does not accept is an assert inside the allocator, which fails this test here.
            buffers.push_back(ctx->transient.create_raw_buffer(size, usage));
            REQUIRE(buffers.back() != nullptr);
        }
    CHECK(buffers.size() == 15);
}

ASYNC_INVOCABLE_TEST("sg - transient buffer expires once its epoch passes", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);

    auto buf = ctx->transient.create_raw_buffer(256, copy_both);
    REQUIRE(buf != nullptr);
    CHECK(buf->is_valid());
    CHECK(!buf->is_expired());

    ctx->advance_epoch();
    co_await ctx->idle_completion(); // its epoch has passed -> auto-expired at advance
    CHECK(buf->is_expired());        // using it now (transfer / binding) would be a hard error
    CHECK(!buf->is_valid());
}

// The transient heap resets its bump head each epoch, so successive epochs alias the same storage.
// Every epoch's data must still round-trip while a couple of epochs stay in flight.
ASYNC_INVOCABLE_TEST("sg - transient buffer storage is reused across epochs", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);

    for (int e = 0; e < 8; ++e)
    {
        CHECK(co_await transient_round_trip(ctx, e * 7 + 1));
        ctx->advance_epoch();
        co_await ctx->epochs_in_flight_completion(2); // keep at most 2 epochs in flight
    }
}

// set_budget is deferred: it records a pending budget the next advance_epoch applies by dropping the heap, without waiting for anything.
// Data must keep round-tripping across a shrink and a grow.
// The old heap's buffers are still in flight when it is dropped, so this also pins that a heap outlives the deferred deletion of every buffer placed in it.
// The vulkan driver's validation layer is what would report the reverse.
ASYNC_INVOCABLE_TEST("sg - transient budget change applies at the next epoch", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);

    CHECK(co_await transient_round_trip(ctx, 0)); // epoch 0 on the default budget (heap created here)

    ctx->transient.set_budget(isize(512) * 1024);
    // The context is shared with every later test under this driver, so the default goes back even past a failed REQUIRE.
    // set_budget is deferred, hence the advance that applies it; applying it waits for nothing.
    CC_DEFER
    {
        ctx->transient.set_budget(sg::context_transient_scope::default_budget_bytes);
        if (!ctx->is_device_lost()) // a lost device throws, and this runs in the unwind of that very throw
            ctx->advance_epoch();
    };
    for (int e = 1; e <= 4; ++e)
    {
        ctx->advance_epoch();
        co_await ctx->epochs_in_flight_completion(2); // the first advance adopts the pending 512 KiB
        CHECK(co_await transient_round_trip(ctx, e));
    }

    ctx->transient.set_budget(isize(2) * 1024 * 1024);
    for (int e = 5; e <= 8; ++e)
    {
        ctx->advance_epoch();
        co_await ctx->epochs_in_flight_completion(2);
        CHECK(co_await transient_round_trip(ctx, e));
    }
}

// What falls past the epoch's window is counted by its bytes, which an application grows its budget by; what fits counts nothing.
// A backend that cannot place such a buffer allocates it alone by design, which is no overflow.
ASYNC_INVOCABLE_TEST("sg - transient buffers past the budget count as overflow, and those within it do not",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    constexpr auto size = isize(128) * 1024;
    auto const usage = sg::buffer_usage::readwrite_buffer;
    auto const placeable
        = ctx->persistent.create_memory_heap(isize(4) * 1024 * 1024)->memory_requirements_for_buffer(size, usage).placeable;

    ctx->transient.set_budget(isize(256) * 1024);
    // The context is shared with every later test under this driver, so the default goes back even past a failed REQUIRE.
    CC_DEFER
    {
        ctx->transient.set_budget(sg::context_transient_scope::default_budget_bytes);
        if (!ctx->is_device_lost()) // a lost device throws, and this runs in the unwind of that very throw
            ctx->advance_epoch();
    };
    ctx->advance_epoch();
    co_await ctx->idle_completion();

    auto const overflow = [&] { return ctx->metrics.stats()[sg::stat::transient_buffer_overflow_bytes]; };
    auto before = overflow();
    {
        // three of them in one epoch cannot all fit a window of two
        auto const a = ctx->transient.create_raw_buffer(size, usage);
        auto const b = ctx->transient.create_raw_buffer(size, usage);
        auto const c = ctx->transient.create_raw_buffer(size, usage);
        if (placeable)
            CHECK(overflow() - before >= size);
        else
            CHECK(overflow() == before);
    }
    ctx->advance_epoch();
    co_await ctx->idle_completion();

    before = overflow();
    {
        auto const fits = ctx->transient.create_raw_buffer(size / 2, usage);
        CHECK(overflow() == before);
    }
}

// The setter is repeatable and touches no GPU state, so the last value before an advance wins.
// The old API asserted on a second call, or after first use — this pins the new, forgiving contract.
ASYNC_INVOCABLE_TEST("sg - transient budget setter is repeatable before an advance", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);

    ctx->transient.set_budget(isize(1) * 1024 * 1024);
    // The context is shared with every later test under this driver, so the default goes back even past a failed REQUIRE.
    // set_budget is deferred, hence the advance that applies it; applying it waits for nothing.
    CC_DEFER
    {
        ctx->transient.set_budget(sg::context_transient_scope::default_budget_bytes);
        if (!ctx->is_device_lost()) // a lost device throws, and this runs in the unwind of that very throw
            ctx->advance_epoch();
    };
    ctx->transient.set_budget(isize(256) * 1024);
    ctx->transient.set_budget(isize(768) * 1024); // last write wins at the next advance

    ctx->advance_epoch();
    co_await ctx->idle_completion();
    CHECK(co_await transient_round_trip(ctx, 3));
}

INVOCABLE_TEST("sg - transient binding group instantiates a persistent layout", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);

    sg::binding const b = {
        .name = "Data",
        .space = 0,
        .index = 0,
        .count = 1,
        .type = sg::binding_type::buffer,
        .access = sg::access_mode::read_write,
    };
    auto layout = ctx->cached.acquire_binding_group_layout(cc::span<sg::binding const>(&b, 1));
    REQUIRE(layout != nullptr);

    auto buf = ctx->persistent.create_raw_buffer(256, sg::buffer_usage::readwrite_buffer);
    REQUIRE(buf != nullptr);

    sg::named_view const nv = {.name = "Data", .view = sg::buffer<particle>::from_raw(buf).as_readwrite_buffer()};
    auto group = ctx->transient.create_binding_group(layout, cc::span<sg::named_view const>(&nv, 1));
    REQUIRE(group != nullptr);
    CHECK(group != nullptr);
}

INVOCABLE_TEST("sg - transient binding group rejects an unknown binding name", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);

    sg::binding const b = {
        .name = "Data",
        .space = 0,
        .index = 0,
        .count = 1,
        .type = sg::binding_type::buffer,
        .access = sg::access_mode::read_write,
    };
    auto layout = ctx->cached.acquire_binding_group_layout(cc::span<sg::binding const>(&b, 1));
    REQUIRE(layout != nullptr);

    auto buf = ctx->persistent.create_raw_buffer(256, sg::buffer_usage::readwrite_buffer);
    REQUIRE(buf != nullptr);

    // A view bound to a name the layout does not declare is rejected, not silently ignored.
    // It raises sg::binding_group_exception rather than returning an error: a binding that names nothing is a
    // programming mistake, and the one spelling says so at the call site (see tests/error-handling).
    sg::named_view const wrong = {.name = "Nope", .view = sg::buffer<particle>::from_raw(buf).as_readwrite_buffer()};
    CHECK_THROWS_AS(ctx->transient.create_binding_group(layout, cc::span<sg::named_view const>(&wrong, 1)),
                    sg::binding_group_exception);
}

// The transient create_buffer_from_* upload inline, so the list they were given sees the contents without a submit in between.
ASYNC_INVOCABLE_TEST("sg - transient create_buffer_from_* fill the buffer inline in the given list",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    u32 const in[3] = {1, 2, 3};

    auto cmd = ctx->create_command_list();
    REQUIRE(cmd != nullptr);
    auto const typed = ctx->transient.create_buffer_from_data(*cmd, in, sg::buffer_usage::copy_src);
    auto const raw
        = ctx->transient.create_buffer_from_bytes(*cmd, cc::span<u32 const>(in).as_bytes(), sg::buffer_usage::copy_src);
    auto const one = ctx->transient.create_buffer_from_pod(*cmd, u32(42), sg::buffer_usage::copy_src);
    CHECK(typed.raw()->scope() == sg::lifetime_scope::transient);
    CHECK(typed.raw()->usage().has(sg::buffer_usage::copy_dst));

    // Read back in the SAME list: only an inline upload is ordered before these.
    auto typed_future = cmd->download.data_from_buffer(typed);
    auto raw_future = cmd->download.data_from_buffer<u32>(raw, 0, 3);
    auto one_future = cmd->download.data_from_buffer(one);
    ctx->submit_command_list(cc::move(cmd));

    auto const typed_data = co_await typed_future.data();
    auto const raw_data = co_await raw_future.data();
    auto const one_data = co_await one_future.data();
    REQUIRE(typed_data.size() == 3);
    REQUIRE(raw_data.size() == 3);
    REQUIRE(one_data.size() == 1);
    CHECK(typed_data[2] == 3);
    CHECK(raw_data[1] == 2);
    CHECK(one_data[0] == 42);
}

namespace
{
constexpr int k_texture_extent = 16;

/// A transient rgba8 texture uploaded with `pattern(seed + i)` and read back in one list: whether every byte came back.
cc::shared_async<bool> transient_texture_round_trip(sg::context_handle const& ctx, int seed)
{
    if (auto* const home = ctx->device_home())
        co_await cc::async_resume_on(*home);

    auto bytes = cc::vector<byte>();
    for (int i = 0; i < k_texture_extent * k_texture_extent * 4; ++i)
        bytes.push_back(pattern(seed + i));

    auto cmd = ctx->create_command_list();
    if (!cmd)
        co_return false;
    auto const texture
        = ctx->transient.create_texture_2d({.format = sg::pixel_format::rgba8_unorm,
                                            .width = k_texture_extent,
                                            .height = k_texture_extent,
                                            .usage = sg::texture_usage::copy_src | sg::texture_usage::copy_dst});
    cmd->upload.bytes_to_texture(texture.raw(), bytes);
    auto future = cmd->download.bytes_from_texture(texture.raw());
    ctx->submit_command_list(cc::move(cmd));

    auto const back = co_await future.bytes();
    if (back.size() != bytes.size())
        co_return false;
    for (auto i = isize(0); i < bytes.size(); ++i)
        if (back[i] != bytes[i])
            co_return false;
    co_return true;
}
} // namespace

// Transient textures are placed in a per-epoch window of their own heap, as buffers are, so two in one epoch must not
// overlap and each epoch's must survive the next epoch reusing the same memory while it is still in flight.
ASYNC_INVOCABLE_TEST("sg - transient textures are independent within an epoch and reused across epochs",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);

    for (int e = 0; e < 6; ++e)
    {
        CHECK(co_await transient_texture_round_trip(ctx, e * 31 + 1));
        CHECK(co_await transient_texture_round_trip(ctx, e * 31 + 17));
        ctx->advance_epoch();
        co_await ctx->epochs_in_flight_completion(2);
    }
}

// A render target placed where an earlier epoch's texture lived must be initialized before it is drawn: D3D12 requires
// a placed render target's first use to discard, clear or copy it.
// So each epoch clears a fresh one to its own color over the last one's memory, and reads back exactly that color.
ASYNC_INVOCABLE_TEST("sg - a transient render target clears to its color over an earlier epoch's",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);

    for (int e = 0; e < 4; ++e)
    {
        auto const value = u8(0x30 + 0x20 * e);
        auto cmd = ctx->create_command_list();
        REQUIRE(cmd != nullptr);
        auto const target
            = ctx->transient.create_texture_2d({.format = sg::pixel_format::rgba8_unorm,
                                                .width = k_texture_extent,
                                                .height = k_texture_extent,
                                                .usage = sg::texture_usage::render_target | sg::texture_usage::copy_src});
        {
            auto const c = float(value) / 255.0f;
            auto pass = cmd->raster.render_to(
                {.color_targets = {target.as_render_target_view().cleared(tg::vec4f(c, c, c, 1))}});
        }
        auto future = cmd->download.bytes_from_texture(target.raw());
        ctx->submit_command_list(cc::move(cmd));

        auto const pixels = co_await future.bytes();
        REQUIRE(pixels.size() == isize(k_texture_extent) * k_texture_extent * 4);
        auto wrong = 0;
        auto const* const p = reinterpret_cast<u8 const*>(pixels.data());
        for (auto i = isize(0); i < pixels.size(); i += 4)
            if (p[i] != value || p[i + 1] != value || p[i + 2] != value || p[i + 3] != 255)
                ++wrong;
        CHECK(wrong == 0).context(cc::format("epoch {}", e));

        ctx->advance_epoch();
        co_await ctx->epochs_in_flight_completion(1);
    }
}
