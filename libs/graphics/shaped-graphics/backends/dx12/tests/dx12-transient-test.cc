#include "dx12-test-common.hh"

#include <clean-core/common/utility.hh> // CC_DEFER
#include <clean-core/thread/async_coroutine.hh>
#include <nexus/async-test.hh>
#include <nexus/test.hh>

using namespace cc::primitive_defines;

// dx12-specific transient-buffer invariant: the bump heap's 64 KiB placement granularity.
// The generic transient contract — round-trips, independence, expiry, storage reuse, the deferred set_budget — is pinned backend-agnostically in tests/transient/transient-test.cc.
// That suite runs here too, via the dx12 driver.
// This file keeps only what is specific to the dx12 placement math.
// It runs on every adapter the entry drivers bring up, WARP included.
// See libs/graphics/shaped-graphics/docs/testing.md and libs/graphics/shaped-graphics/docs/concepts/memory.md.

namespace
{
namespace dx12 = sg::backend::dx12;
} // namespace

// A pool holds what it was given for a take of the same heap, offset, description and creation state alone, once,
// and lets go of what lies untaken.
// The state tells acceleration-structure storage from a plain buffer of the same size, whose descriptions match without the Agility SDK.
INVOCABLE_TEST("sg dx12 - the placed pool gives a resource back for its own place, description and creation state "
               "alone, once, and lets one lie untaken too long go",
               (dx12::dx12_context_handle const& handle))
{
    REQUIRE(handle != nullptr);
    auto& c = *handle;
    auto const buffer = c.create_dx12_buffer(256, sg::buffer_usage::copy_dst, sg::allocation_info{});
    REQUIRE(buffer.has_value());
    auto const resource = buffer.value()->_resource;
    auto const key = dx12::dx12_placed_pool::key{.heap = reinterpret_cast<ID3D12Heap*>(uintptr_t(0x1000)),
                                                 .offset = 65536,
                                                 .desc = resource->GetDesc()};

    auto pool = dx12::dx12_placed_pool();
    pool.release_idle(1);
    pool.give(key, resource, nullptr);
    auto elsewhere = key;
    elsewhere.offset = 0;
    auto wider = key;
    wider.desc.Width *= 2;
    auto structure = key;
    structure.state = D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE;
    CHECK(pool.take(elsewhere) == nullptr);
    CHECK(pool.take(wider) == nullptr);
    CHECK(pool.take(structure) == nullptr);
    CHECK(pool.take(key).Get() == resource.Get());
    CHECK(pool.take(key) == nullptr);
    CHECK(pool.taken() == 1);

    // given back in epoch 1, it is kept through epoch 1 + max_idle_epochs and let go after
    pool.give(key, resource, nullptr);
    pool.release_idle(1 + dx12::dx12_placed_pool::max_idle_epochs);
    CHECK(pool.size() == 1);
    pool.release_idle(2 + dx12::dx12_placed_pool::max_idle_epochs);
    CHECK(pool.size() == 0);
}

// A frame asks for its scratch in the same order each epoch, so each lands where the last epoch's did, and takes what that one placed.
// A taken one is in whatever state its last epoch left it, and must still round-trip, a texture's first barrier discarding from any layout.
// How many it takes is not counted here: the tests share the context, and another's allocations in an epoch move the places.
ASYNC_INVOCABLE_TEST("sg dx12 - transient buffers and textures asked for in the same order each epoch still "
                     "round-trip, "
                     "taken again or made anew",
                     (dx12::dx12_context_handle const& handle))
{
    REQUIRE(handle != nullptr);
    auto& c = *handle;

    constexpr int W = 8, H = 8, N = W * H;
    auto const texture_desc = sg::texture_description{.format = sg::pixel_format::r32_float,
                                                      .dimension = sg::texture_dimension::d2,
                                                      .width = W,
                                                      .height = H,
                                                      .usage = sg::texture_usage::copy_dst | sg::texture_usage::copy_src};
    constexpr int epochs = 6;
    for (int e = 0; e < epochs; ++e)
    {
        auto buf = c.transient.create_raw_buffer(256, sg::buffer_usage::copy_src | sg::buffer_usage::copy_dst);
        auto tex = c.transient.create_raw_texture(texture_desc);
        REQUIRE(buf != nullptr);
        REQUIRE(tex != nullptr);

        byte bytes[256];
        for (int i = 0; i < 256; ++i)
            bytes[i] = byte((i + e) & 0xFF);
        float texels[N];
        for (int i = 0; i < N; ++i)
            texels[i] = float(i + e) + 0.5f;

        auto cmd = c.create_command_list();
        REQUIRE(cmd != nullptr);
        cmd->upload.bytes_to_buffer(buf, cc::span<byte const>(bytes, 256));
        cmd->upload.bytes_to_texture(tex, cc::as_bytes(cc::span<float const>(texels, N)));
        auto buffer_future = cmd->download.bytes_from_buffer(buf, 0, 256);
        auto texture_future = cmd->download.bytes_from_texture(tex);
        c.submit_command_list(cc::move(cmd));

        auto const got_bytes = co_await buffer_future.bytes();
        auto const got_texels = co_await texture_future.bytes();
        REQUIRE(got_bytes.size() == 256);
        REQUIRE(got_texels.size() == isize(sizeof(texels)));
        auto same = true;
        for (int i = 0; i < 256; ++i)
            same = same && got_bytes[i] == bytes[i];
        auto const* t = reinterpret_cast<float const*>(got_texels.data());
        for (int i = 0; i < N; ++i)
            same = same && t[i] == texels[i];
        CHECK(same);

        // the epoch retired, so what it placed is in the pool before the next one asks
        c.advance_epoch();
        co_await c.idle_completion();
    }
}

// Allocate one transient buffer per epoch for many epochs on a small budget.
// Each 256-byte buffer occupies a 64 KiB placement (D3D12's default resource alignment), so a 512 KiB budget fits only a handful.
// Yet the bump head resets every epoch, so successive epochs alias the same storage and every epoch's data still round-trips.
// The 512 KiB budget is set deferred and takes effect from the second epoch on.
ASYNC_INVOCABLE_TEST("sg dx12 - transient buffer storage reused across many epochs",
                     (dx12::dx12_context_handle const& handle))
{
    REQUIRE(handle != nullptr);
    auto& c = *handle;
    c.transient.set_budget(isize(512) * 1024); // applied at the next advance_epoch (see set_budget)
    // The context is shared with every later test under this driver, so the default goes back even past a failed REQUIRE.
    // set_budget is deferred, hence the advance that applies it.
    CC_DEFER
    {
        c.transient.set_budget(sg::context_transient_scope::default_budget_bytes);
        if (!c.is_device_lost()) // a lost device throws, and this runs in the unwind of that very throw
            c.advance_epoch();
    };

    auto const usage = sg::buffer_usage::copy_src | sg::buffer_usage::copy_dst;

    for (int e = 0; e < 30; ++e)
    {
        auto buf = c.transient.create_raw_buffer(256, usage);
        REQUIRE(buf != nullptr);

        byte src[256];
        for (int i = 0; i < 256; ++i)
            src[i] = byte((i + e) & 0xFF);

        auto up = c.create_command_list();
        REQUIRE(up != nullptr);
        up->upload.bytes_to_buffer(buf, cc::span<byte const>(src, 256));
        c.submit_command_list(cc::move(up));

        auto down = c.create_command_list();
        REQUIRE(down != nullptr);
        auto future = down->download.bytes_from_buffer(buf, 0, 256);
        c.submit_command_list(cc::move(down));

        co_await c.idle_completion();
        auto const bytes = future.try_get_bytes();
        REQUIRE(bytes.has_value());
        bool matches = true;
        for (int i = 0; i < 256; ++i)
            if (bytes.value()[i] != byte((i + e) & 0xFF))
                matches = false;
        CHECK(matches);

        c.advance_epoch();
        co_await c.epochs_in_flight_completion(2); // keep at most 2 epochs in flight → the bump head resets, aliasing storage
    }
}
