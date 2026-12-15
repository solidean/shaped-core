#include "metal-test-common.hh"

#include <clean-core/string/format.hh>
#include <nexus/async-test.hh>
#include <nexus/test.hh>

using namespace cc::primitive_defines;

// Bring-up tests for the metal backend: that a context comes up at all, what it reports about itself, and that the
// epoch timelines behave the way sg's contract says.
//
// Everything here builds its own context, because the context IS the subject — which is the rule
// libs/graphics/shaped-graphics/docs/testing.md sets for when that is allowed.

using namespace sg::backend::metal;

TEST("sg metal - a context comes up and describes its adapter")
{
    auto const ctx = test::make_context();
    if (ctx == nullptr)
        SKIP("no metal 4 device on this host");

    CHECK(ctx->backend() == sg::backend_kind::metal);
    CHECK(ctx->threading() == sg::thread_model::multi_threaded);
    CHECK(ctx->execution() == sg::execution_model::may_block);

    // Metal consumes compiled Metal libraries and nothing else.
    CHECK(ctx->accepts_shader_format(sg::shader_format::metal_lib));
    CHECK(!ctx->accepts_shader_format(sg::shader_format::spirv));
    CHECK(!ctx->accepts_shader_format(sg::shader_format::dxil));

    // Every device Metal hands out is real hardware; there is no software rasterizer to fall back to.
    CHECK(!ctx->metrics.adapter().is_software);
    CHECK(!ctx->metrics.adapter().name.empty());
}

TEST("sg metal - ray tracing is reported, and it is the device's answer")
{
    auto const ctx = test::make_context();
    if (ctx == nullptr)
        SKIP("no metal 4 device on this host");

    // Every device above this backend's Metal 4 floor can ray trace, so there is nothing to probe and nothing to gate.
    CHECK(ctx->supports(sg::feature::ray_query));
    CHECK(ctx->supports(sg::feature::raytracing_pipeline));

    // Metal has never had a geometry or tessellation stage, so these two are permanent rather than pending.
    CHECK(!ctx->supports(sg::feature::geometry_shader));
    CHECK(!ctx->supports(sg::feature::tessellation_shader));
}

ASYNC_TEST("sg metal - epochs advance and retire")
{
    auto const ctx = test::make_context();
    if (ctx == nullptr)
        SKIP("no metal 4 device on this host");

    auto const start = ctx->current_epoch();
    CHECK(start == sg::epoch::first);

    // Nothing has been submitted, so nothing has completed — and the answer is `first - 1` rather than 0, which is what
    // lets an ordinary `<=` comparison work from the first frame.
    CHECK(ctx->completed_epoch() == sg::epoch(u64(sg::epoch::first) - 1));
    CHECK(ctx->in_flight_epoch_count() == 0);

    ctx->advance_epoch();
    CHECK(ctx->current_epoch() == sg::epoch(u64(start) + 1));

    // An empty epoch has no GPU work in it, so the signal lands as soon as the queue reaches it.
    co_await ctx->idle_completion();
    CHECK(ctx->completed_epoch() >= start);
    CHECK(ctx->in_flight_epoch_count() == 0);
}

// A target lower than the armed one wakes the completion waiter from the host, and the waiter must park again after.
// A waiter that spins instead calls park in a loop while the GPU works, so the check is a bound on the park count.
ASYNC_TEST("sg metal - the completion waiter parks again after a host wake")
{
    auto const ctx = test::make_context();
    if (ctx == nullptr)
        SKIP("no metal 4 device on this host");

    // Neither target can settle before both are armed, since the lower one is the open epoch.
    auto const open = ctx->current_epoch();
    auto const later = ctx->epoch_completion(sg::epoch(u64(open) + 1));
    auto const sooner = ctx->epoch_completion(open);
    auto const parks_before = ctx->completion_park_count();

    // GPU round trips, each a host wake and a GPU signal: a few parks apiece, where a spin runs to thousands.
    constexpr int k_round_trips = 8;
    for (auto i = 0; i < k_round_trips; ++i)
        co_await ctx->submission_completion(ctx->submit_command_list(ctx->create_command_list()));

    ctx->advance_epoch();
    co_await sooner;
    ctx->advance_epoch();
    co_await later;

    auto const parks = ctx->completion_park_count() - parks_before;
    CHECK(parks <= 16 * k_round_trips).context(cc::format("the waiter parked {} times", parks));
}

ASYNC_TEST("sg metal - a command list can be opened and submitted empty")
{
    auto const ctx = test::make_context();
    if (ctx == nullptr)
        SKIP("no metal 4 device on this host");

    auto const token = ctx->submit_command_list(ctx->create_command_list());
    CHECK(token != sg::submission_token::invalid);
    CHECK(token != sg::submission_token::not_submitted);

    co_await ctx->idle_completion();
    CHECK(ctx->is_submission_complete(token));
}

ASYNC_TEST("sg metal - a command list can be opened and dropped")
{
    auto const ctx = test::make_context();
    if (ctx == nullptr)
        SKIP("no metal 4 device on this host");

    // A dropped list is never committed, so its allocator goes straight back rather than riding the epoch's GPU work.
    auto const before = ctx->current_epoch();
    ctx->drop_command_list(ctx->create_command_list());

    // Nothing was submitted, so dropping alone must not put an epoch in flight.
    CHECK(ctx->in_flight_epoch_count() == 0);

    ctx->advance_epoch();
    co_await ctx->idle_completion();

    CHECK(ctx->current_epoch() == sg::epoch(u64(before) + 1));
    CHECK(ctx->in_flight_epoch_count() == 0);
}

ASYNC_TEST("sg metal - an allocator is recycled across epochs")
{
    auto const ctx = test::make_context();
    if (ctx == nullptr)
        SKIP("no metal 4 device on this host");

    // The point of the epoch payload: an allocator submitted in epoch N is reset and handed back once N retires, so a
    // loop of frames creates a bounded number of them rather than one per list.
    for (auto i = 0; i < 8; ++i)
    {
        (void)ctx->submit_command_list(ctx->create_command_list());
        ctx->advance_epoch();
        co_await ctx->epochs_in_flight_completion(1);
    }

    co_await ctx->idle_completion();
    CHECK(ctx->in_flight_epoch_count() == 0);
}

// An allocator keeps its largest recording's memory across a reset, so one pool for both grows every allocator a burst
// of uploads made to the size of a frame's list.
TEST("sg metal - command lists and transfers recycle their allocators apart")
{
    auto const ctx = test::make_context();
    if (ctx == nullptr)
        SKIP("no metal 4 device on this host");
    auto& epochs = static_cast<metal_context&>(*ctx).epochs();

    auto* const transfer = epochs.lease_transfer_allocator();
    REQUIRE(transfer != nullptr);
    epochs.return_allocator_from_callback(transfer);

    auto* const list = epochs.lease_allocator();
    REQUIRE(list != nullptr);
    CHECK(list != transfer);
    epochs.retire_allocator_with_epoch(list);

    CHECK(epochs.lease_transfer_allocator() == transfer);
    epochs.return_allocator_from_callback(transfer);
}

TEST("sg metal - a heap's buffer requirements keep a bump allocator aligned")
{
    auto const ctx = test::make_context();
    if (ctx == nullptr)
        SKIP("no metal 4 device on this host");

    auto const heap = ctx->persistent.create_memory_heap(4 * 1024 * 1024);

    // The invariant sg::context_transient_scope's bump allocator rests on: it advances its head by the reported size
    // and never re-aligns, so a reported size that is not a multiple of the reported alignment misaligns every
    // placement after the first.
    // Metal reports the two independently, so this is the backend's job rather than something the query guarantees.
    for (auto const size : {1, 3, 16, 17, 100, 256, 257, 4096, 65'537})
    {
        auto const reqs = heap->memory_requirements_for_buffer(size, sg::buffer_usage::copy_dst);
        CHECK(reqs.alignment_in_bytes > 0).context(cc::format("size {}", size));
        CHECK(reqs.size_in_bytes >= size).context(cc::format("size {}", size));
        CHECK(reqs.size_in_bytes % reqs.alignment_in_bytes == 0)
            .context(cc::format("size {} -> {} bytes at alignment {}", size, reqs.size_in_bytes, reqs.alignment_in_bytes));
    }
}

// Placed back to back the way ctx.transient's bump allocator does: a head advanced by each reported size and never
// re-aligned, so every texture's offset must already sit on its own alignment, and the heap must accept each one.
TEST("sg metal - a textures heap places textures back to back at their reported sizes")
{
    auto const ctx = test::make_context();
    if (ctx == nullptr)
        SKIP("no metal 4 device on this host");

    auto const heap = ctx->persistent.create_memory_heap(64 * 1024 * 1024, sg::memory_heap_contents::textures);
    CHECK(heap->contents() == sg::memory_heap_contents::textures);

    auto const descs = cc::vector<sg::texture_description>{
        sg::texture_2d_description{.format = sg::pixel_format::rgba8_unorm,
                                   .width = 3,
                                   .height = 5,
                                   .usage = sg::texture_usage::copy_dst}
            .to_texture_description(),
        sg::texture_2d_description{.format = sg::pixel_format::rgba16_float,
                                   .width = 257,
                                   .height = 129,
                                   .mip_levels = 4,
                                   .usage = sg::texture_usage::render_target | sg::texture_usage::texture}
            .to_texture_description(),
        sg::texture_2d_description{.format = sg::pixel_format::depth32_float,
                                   .width = 640,
                                   .height = 360,
                                   .usage = sg::texture_usage::depth_stencil}
            .to_texture_description(),
        sg::texture_2d_ms_description{.format = sg::pixel_format::rgba8_unorm,
                                      .width = 64,
                                      .height = 64,
                                      .sample_count = 4,
                                      .usage = sg::texture_usage::render_target}
            .to_texture_description(),
        sg::texture_2d_description{.format = sg::pixel_format::r32_uint,
                                   .width = 1,
                                   .height = 1,
                                   .usage = sg::texture_usage::image}
            .to_texture_description(),
    };

    auto head = isize(0);
    auto textures = cc::vector<sg::backend::metal::metal_texture_handle>();
    for (auto i = isize(0); i < descs.size(); ++i)
    {
        auto const& desc = descs[i];
        auto const reqs = heap->memory_requirements_for_texture(desc);
        REQUIRE(reqs.placeable).context(cc::format("texture {}", i));
        CHECK(reqs.alignment_in_bytes > 0).context(cc::format("texture {}", i));
        CHECK(reqs.size_in_bytes % reqs.alignment_in_bytes == 0)
            .context(cc::format("texture {}: {} bytes at alignment {}", i, reqs.size_in_bytes, reqs.alignment_in_bytes));
        CHECK(head % reqs.alignment_in_bytes == 0).context(cc::format("texture {} at {}", i, head));

        auto const alloc = heap->acquire_allocation_for_texture(desc, head);
        CHECK(alloc.is_placed());
        auto created = ctx->create_metal_texture(desc, alloc);
        REQUIRE(created.has_value()).context(cc::format("texture {}", i));
        textures.push_back(created.value());
        head += reqs.size_in_bytes;
    }
    CHECK(head <= heap->size_in_bytes());
}
