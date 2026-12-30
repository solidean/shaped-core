#include "metal-test-common.hh"

#include <clean-core/common/time.hh>
#include <clean-core/record/log.hh>
#include <clean-core/string/format.hh>
#include <clean-core/thread/atomic.hh>
#include <clean-core/thread/native_thread.hh>
#include <nexus/async-test.hh>
#include <nexus/test.hh>
#include <shaped-graphics/backends/metal/metal_buffer.hh>
#include <shaped-graphics/backends/metal/metal_command_list.hh>
#include <shaped-graphics/command_list/command_list.hh>
#include <shaped-graphics/resource/raw_buffer.hh>

// Inline transfer, smallest case first.
// Split one-list from two-list deliberately: the second needs the cross-list queue barrier pair and the first does not.
// A failure then tells you which half is wrong rather than only that a round trip broke.

namespace mtl = sg::backend::metal;
using namespace cc::primitive_defines; // the sized aliases are vocabulary; a test file pulls them in once

namespace
{
constexpr auto k_copy_both = sg::buffer_usage::copy_src | sg::buffer_usage::copy_dst;

[[nodiscard]] cc::vector<byte> pattern_bytes(int seed, int count)
{
    auto out = cc::vector<byte>::create_uninitialized(count);
    for (auto i = 0; i < count; ++i)
        out[i] = byte(u8((seed + i * 7) & 0xFF));
    return out;
}
} // namespace

ASYNC_TEST("sg metal - an upload and a download in one list round-trip")
{
    auto const ctx = mtl::test::make_context();
    if (ctx == nullptr)
        SKIP("no metal 4 device on this host");

    auto const buffer = ctx->persistent.create_raw_buffer(256, k_copy_both);
    auto const source = pattern_bytes(1, 256);

    auto cmd = ctx->create_command_list();
    cmd->upload.bytes_to_buffer(buffer, source);
    auto future = cmd->download.bytes_from_buffer(buffer, 0, 256);
    ctx->submit_command_list(cc::move(cmd));

    co_await ctx->idle_completion();

    auto const bytes = future.try_get_bytes();
    REQUIRE(bytes.has_value());
    REQUIRE(bytes.value().size() == 256);

    auto mismatches = 0;
    for (auto i = 0; i < 256; ++i)
        if (bytes.value()[i] != source[i])
            ++mismatches;
    CHECK(mismatches == 0).context(cc::format("{} of 256 bytes differ", mismatches));
}

ASYNC_TEST("sg metal - an upload and a download in two lists round-trip")
{
    auto const ctx = mtl::test::make_context();
    if (ctx == nullptr)
        SKIP("no metal 4 device on this host");

    // The cross-list case: the write is in one command buffer and the read in the next, so the ordering rests entirely
    // on the queue barrier pair the encoder carries.
    // Metal has no implicit decay to fall back on.
    auto const buffer = ctx->persistent.create_raw_buffer(256, k_copy_both);
    auto const source = pattern_bytes(2, 256);

    auto up = ctx->create_command_list();
    up->upload.bytes_to_buffer(buffer, source);
    ctx->submit_command_list(cc::move(up));

    auto down = ctx->create_command_list();
    auto future = down->download.bytes_from_buffer(buffer, 0, 256);
    ctx->submit_command_list(cc::move(down));

    co_await ctx->idle_completion();

    auto const bytes = future.try_get_bytes();
    REQUIRE(bytes.has_value());

    auto mismatches = 0;
    for (auto i = 0; i < 256; ++i)
        if (bytes.value()[i] != source[i])
            ++mismatches;
    CHECK(mismatches == 0).context(cc::format("{} of 256 bytes differ", mismatches));
}

ASYNC_TEST("sg metal - a device-to-device copy moves the bytes")
{
    auto const ctx = mtl::test::make_context();
    if (ctx == nullptr)
        SKIP("no metal 4 device on this host");

    auto const src = ctx->persistent.create_raw_buffer(256, k_copy_both);
    auto const dst = ctx->persistent.create_raw_buffer(256, k_copy_both);
    auto const source = pattern_bytes(3, 256);

    auto cmd = ctx->create_command_list();
    cmd->upload.bytes_to_buffer(src, source);
    cmd->copy.buffer_bytes_region({.src = src, .dst = dst, .size_in_bytes = 256});
    auto future = cmd->download.bytes_from_buffer(dst, 0, 256);
    ctx->submit_command_list(cc::move(cmd));

    co_await ctx->idle_completion();

    auto const bytes = future.try_get_bytes();
    REQUIRE(bytes.has_value());

    auto mismatches = 0;
    for (auto i = 0; i < 256; ++i)
        if (bytes.value()[i] != source[i])
            ++mismatches;
    CHECK(mismatches == 0).context(cc::format("{} of 256 bytes differ", mismatches));
}

ASYNC_TEST("sg metal - a copy between two lists sees the previous list's write")
{
    auto const ctx = mtl::test::make_context();
    if (ctx == nullptr)
        SKIP("no metal 4 device on this host");

    // Three lists, which is the shape the tier-1 copy suite uses: the middle one both reads what the first wrote and
    // writes what the third reads, so it needs the queue barrier pair on both sides.
    auto const src = ctx->persistent.create_raw_buffer(256, k_copy_both);
    auto const dst = ctx->persistent.create_raw_buffer(256, k_copy_both);
    auto const source = pattern_bytes(5, 256);

    auto up = ctx->create_command_list();
    up->upload.bytes_to_buffer(src, source);
    ctx->submit_command_list(cc::move(up));

    auto cp = ctx->create_command_list();
    cp->copy.buffer_bytes_region({.src = src, .dst = dst, .size_in_bytes = 256});
    ctx->submit_command_list(cc::move(cp));

    auto down = ctx->create_command_list();
    auto future = down->download.bytes_from_buffer(dst, 0, 256);
    ctx->submit_command_list(cc::move(down));

    co_await ctx->idle_completion();

    auto const bytes = future.try_get_bytes();
    REQUIRE(bytes.has_value());

    auto mismatches = 0;
    for (auto i = 0; i < 256; ++i)
        if (bytes.value()[i] != source[i])
            ++mismatches;
    CHECK(mismatches == 0).context(cc::format("{} of 256 bytes differ", mismatches));
}

ASYNC_TEST("sg metal - a copy within one buffer moves the bytes")
{
    auto const ctx = mtl::test::make_context();
    if (ctx == nullptr)
        SKIP("no metal 4 device on this host");

    // src and dst are the same buffer, at non-overlapping ranges — which sg allows and which declares both a read and
    // a write on one resource for a single op.
    auto const buffer = ctx->persistent.create_raw_buffer(256, k_copy_both);
    auto const source = pattern_bytes(6, 256);

    auto up = ctx->create_command_list();
    up->upload.bytes_to_buffer(buffer, source);
    ctx->submit_command_list(cc::move(up));

    auto cmd = ctx->create_command_list();
    cmd->copy.buffer_bytes_region(
        {.src = buffer, .dst = buffer, .size_in_bytes = 64, .src_offset_in_bytes = 0, .dst_offset_in_bytes = 128});
    auto future = cmd->download.bytes_from_buffer(buffer, 128, 64);
    ctx->submit_command_list(cc::move(cmd));

    co_await ctx->idle_completion();

    auto const bytes = future.try_get_bytes();
    REQUIRE(bytes.has_value());
    REQUIRE(bytes.value().size() == 64);

    auto mismatches = 0;
    for (auto i = 0; i < 64; ++i)
        if (bytes.value()[i] != source[i])
            ++mismatches;
    CHECK(mismatches == 0)
        .context(cc::format("{} of 64 bytes differ; first read back as {}, source[0]={}, source[128]={}", mismatches,
                            int(u8(bytes.value()[0])), int(u8(source[0])), int(u8(source[128]))));
}

TEST("sg metal - an epoch that stages nothing does not free a later epoch's bytes")
{
    auto const ctx = mtl::test::make_context();
    if (ctx == nullptr)
        SKIP("no metal 4 device on this host");

    // The sequence the old head-and-tail ring got wrong.
    //
    // It rewound both cursors to zero inside reserve() whenever they met, and reclaimed by taking a caller-supplied
    // mark whenever that mark was larger than the tail.
    // An epoch that stages nothing captures the same mark as the epoch before it, so once the first retire made the
    // cursors meet and the next reservation rewound them, the second retire arrived carrying a pre-rewind mark, took
    // it, and left the tail past the head — after which the ring read as empty with a live reservation still in it.
    //
    // Cursors that only increase cannot express that, which is what this pins: the second retire frees nothing the
    // first did not, and a reservation taken in between stays reserved.
    auto& ring = ctx->upload_ring();

    auto const first = ring.reserve(1024);
    REQUIRE(first.is_valid());
    REQUIRE(first.owned == nullptr).context("the fixture must fit the ring, or it proves nothing about it");

    // Epoch A closes having staged those bytes; epoch B closes having staged none, so both checkpoints are recorded.
    auto const epoch_a = ctx->current_epoch();
    ring.on_epoch_advance(epoch_a);
    auto const epoch_b = sg::epoch(u64(epoch_a) + 1);
    ring.on_epoch_advance(epoch_b);

    auto const after_advances = ring.debug_cursor_state();
    CHECK(after_advances.checkpoints == 2);

    // Retired in separate sweeps, which is what the deferred callbacks do.
    ring.on_epochs_completed(epoch_a);
    auto const freed_by_a = ring.debug_cursor_state().freed_pos;
    CHECK(freed_by_a == after_advances.next_pos).context("epoch A owned everything staged so far");

    // A reservation between the two retires is exactly where the old shape rewound.
    auto const between = ring.reserve(1024);
    REQUIRE(between.is_valid());
    auto const next_after_between = ring.debug_cursor_state().next_pos;

    ring.on_epochs_completed(epoch_b);
    auto const after_b = ring.debug_cursor_state();

    // B staged nothing, so its checkpoint frees nothing beyond A's — and in particular not the reservation above.
    CHECK(after_b.freed_pos == freed_by_a);
    CHECK(after_b.next_pos == next_after_between);
    CHECK(after_b.freed_pos <= after_b.next_pos).context("the free watermark must never pass the bump cursor");
    CHECK(after_b.checkpoints == 0);

    // The live reservation's bytes are still spoken for, so the next one cannot be handed the same span.
    auto const after = ring.reserve(1024);
    REQUIRE(after.is_valid());
    CHECK(after.offset != between.offset).context("the ring handed the same bytes out twice");
}

TEST("sg metal - an outstanding copy out holds its epoch's staging past the retire")
{
    auto const ctx = mtl::test::make_context();
    if (ctx == nullptr)
        SKIP("no metal 4 device on this host");

    // The epoch fence says the GPU finished writing the staging bytes; it says nothing about the host having read
    // them back out.
    // That copy runs from the commit's feedback handler, on a queue Apple schedules, so the fence can pass first — and
    // if the ring frees the span on the fence alone, the next epoch stages over bytes a download still owes.
    auto& ring = ctx->download_ring();

    auto const staged = ring.reserve(1024);
    REQUIRE(staged.is_valid());
    REQUIRE(staged.owned == nullptr).context("the fixture must fit the ring, or it proves nothing about it");

    auto const copy = ring.account_pending_copy();

    auto const epoch = ctx->current_epoch();
    ring.on_epoch_advance(epoch);
    auto const staged_end = ring.debug_cursor_state().next_pos;

    ring.on_epochs_completed(epoch);
    CHECK(ring.debug_cursor_state().freed_pos < staged_end).context("the fence freed bytes a copy out still owes");
    CHECK(ring.debug_cursor_state().checkpoints == 1);

    // The copy runs, and the bytes come back without another retire — an epoch is told about its completion once, so
    // a checkpoint held back here would otherwise never be revisited.
    copy->fetch_sub(1, std::memory_order_acq_rel);
    auto const next = ring.reserve(1024);
    REQUIRE(next.is_valid());
    CHECK(ring.debug_cursor_state().freed_pos == staged_end);
    CHECK(ring.debug_cursor_state().checkpoints == 0);
}

ASYNC_TEST("sg metal - a list destroyed without submit or drop hands its slot back clean")
{
    auto const ctx = mtl::test::make_context();
    if (ctx == nullptr)
        SKIP("no metal 4 device on this host");

    // The per-resource access state is keyed on the command-list slot, and a slot handed back still marked as having
    // recorded this buffer makes the next list on it skip the buffer entirely — never finalized, never stamped, and so
    // never ordered against the list that wrote it.
    auto buffer = ctx->persistent.create_raw_buffer(1024, sg::buffer_usage::copy_src | sg::buffer_usage::copy_dst);
    REQUIRE(buffer != nullptr);

    nx::expect_warning("destroyed without submit or drop", nx::exactly(1));

    {
        auto abandoned = ctx->create_command_list();
        abandoned->copy.buffer_data_region<u32>(
            {.src = buffer, .dst = buffer, .count = 8, .src_offset = 0, .dst_offset = 16});
        // abandoned leaves scope here, neither submitted nor dropped
    }

    auto next = ctx->create_command_list();
    next->copy.buffer_data_region<u32>({.src = buffer, .dst = buffer, .count = 8, .src_offset = 0, .dst_offset = 32});

    auto const& mtl_buffer = static_cast<mtl::metal_buffer const&>(*buffer);
    CHECK(static_cast<mtl::metal_command_list&>(*next).touched_buffers().size() == 1);

    auto const before = mtl_buffer.submission().get();
    ctx->submit_command_list(cc::move(next));
    CHECK(mtl_buffer.submission().get() > before).context("the next list never stamped the buffer it touched");

    co_await ctx->idle_completion();
}

ASYNC_TEST("sg metal - concurrent submits on one buffer see each other's writes")
{
    auto const ctx = mtl::test::make_context();
    if (ctx == nullptr)
        SKIP("no metal 4 device on this host");

    // Submission is thread-safe, and what makes a token mean anything is that its order is the order the queue
    // signalled in: out-of-order signals move the shared event backwards and break is_submission_complete.
    //
    // Each thread uploads its own value into its own slot of one buffer, so the reads below fail if any list's work
    // was reported complete before it ran.
    constexpr auto k_threads = 8;
    auto const buffer = ctx->persistent.create_raw_buffer(k_threads * isize(sizeof(u32)),
                                                          k_copy_both | sg::buffer_usage::readwrite_buffer);

    auto threads = cc::vector<cc::native_thread>::create_with_capacity(k_threads);
    for (auto i = 0; i < k_threads; ++i)
        threads.push_back(cc::native_thread::start(
            [&, i]
            {
                auto const value = u32(i + 1);
                auto cmd = ctx->create_command_list();
                cmd->upload.bytes_to_buffer(buffer, cc::as_bytes(cc::span<u32 const>(&value, 1)), i * isize(sizeof(u32)));
                // No CHECK on a spawned thread: it would not be attributed to the running test, and what is proven is
                // the aggregate read back below.
                ctx->submit_command_list(cc::move(cmd));
            }));

    for (auto& t : threads)
        t.join();

    co_await ctx->idle_completion();

    auto read = ctx->create_command_list();
    auto future = read->download.bytes_from_buffer(buffer, 0, buffer->size_in_bytes());
    ctx->submit_command_list(cc::move(read));
    co_await ctx->idle_completion();

    auto const bytes = future.try_get_bytes();
    REQUIRE(bytes.has_value());
    auto const* const values = reinterpret_cast<u32 const*>(bytes.value().data());

    auto wrong = 0;
    for (auto i = 0; i < k_threads; ++i)
        if (values[i] != u32(i + 1))
            ++wrong;
    CHECK(wrong == 0).context(cc::format("{} of {} slots did not carry their thread's write", wrong, k_threads));
}

// Off-frame uploads back to back, so the feedback handlers of the first run while later ones commit.
// Each handler takes its staging buffer out of the residency set and releases it, on a queue Apple owns.
// Metal's GPU validation layer reads that set inside every commit, which is where a staging buffer released mid-read
// crashed it; see ../readme.md's "Running under Metal's GPU validation".
// One buffer per upload, since uploads to one resource queue behind each other and would leave little to overlap.
ASYNC_TEST("sg metal - async uploads commit while earlier ones settle")
{
    auto const ctx = mtl::test::make_context();
    if (ctx == nullptr)
        SKIP("no metal 4 device on this host");

    constexpr int k_uploads = 256;
    auto buffers = cc::vector<sg::raw_buffer_handle>();
    for (auto i = 0; i < k_uploads; ++i)
    {
        buffers.push_back(ctx->persistent.create_raw_buffer(isize(sizeof(u32)), k_copy_both));
        auto value = cc::vector<u32>();
        value.push_back(u32(i));
        ctx->upload.data_to_buffer(buffers.back(), cc::pinned_data<u32 const>(cc::make_pinned_data(cc::move(value))));
    }
    co_await ctx->idle_completion();

    auto down = ctx->create_command_list();
    auto futures = cc::vector<sg::bytes_future>();
    for (auto const& b : buffers)
        futures.push_back(down->download.bytes_from_buffer(b, 0, isize(sizeof(u32))));
    ctx->submit_command_list(cc::move(down));
    co_await ctx->idle_completion();

    auto mismatches = 0;
    for (auto i = 0; i < k_uploads; ++i)
    {
        auto const bytes = futures[i].try_get_bytes();
        REQUIRE(bytes.has_value());
        if (*reinterpret_cast<u32 const*>(bytes.value().data()) != u32(i))
            ++mismatches;
    }
    CHECK(mismatches == 0).context(cc::format("{} of {} uploads landed wrong", mismatches, k_uploads));
}

ASYNC_TEST("sg metal - an upload racing a submission on one buffer never waits for the list that waits for it")
{
    // The upload claims its timeline value and reads the buffer's last submission; a list reads the value and stamps the buffer.
    // Interleaved, each waits for the other until the GPU's watchdog ends the list, 4 s later.
    // That loses the device where the list is long, and passes without an error where it is as short as here.
    auto const ctx = mtl::test::make_context();
    if (ctx == nullptr)
        SKIP("no metal 4 device on this host");

    constexpr auto k_uploads = 2000;
    auto const buffer = ctx->persistent.create_raw_buffer(256, k_copy_both);
    auto const source = pattern_bytes(1, 256);

    cc::atomic<bool> is_done = false;
    auto uploader = cc::native_thread::start(
        [&]
        {
            for (auto i = 0; i < k_uploads; ++i)
                ctx->upload.bytes_to_buffer(buffer, cc::make_pinned_data(pattern_bytes(1, 256)));
            is_done.store(true);
        });
    auto longest_wait = 0.0;
    while (!is_done.load() && !ctx->is_device_lost())
    {
        auto cmd = ctx->create_command_list();
        cmd->upload.bytes_to_buffer(buffer, source);
        ctx->submit_command_list(cc::move(cmd));
        auto const start = cc::current_time_steady_secs();
        co_await ctx->epochs_in_flight_completion(2);
        longest_wait = cc::max(longest_wait, cc::current_time_steady_secs() - start);
        ctx->advance_epoch();
    }
    uploader.join();

    auto const start = cc::current_time_steady_secs();
    co_await ctx->idle_completion();
    longest_wait = cc::max(longest_wait, cc::current_time_steady_secs() - start);

    CHECK(!ctx->is_device_lost());
    CHECK(longest_wait < 3.0).context(cc::format("the GPU stood still for {:.1f} s", longest_wait));
}

ASYNC_TEST("sg metal - advancing reclaims no staging, and a frame loop bounded at two in flight stays inside the ring")
{
    // Only a sweep frees an epoch's ring bytes, so a loop that only advances keeps every epoch the GPU already finished.
    // The same loop awaiting two in flight before each advance sweeps as it goes, which is what a frame loop must do.
    constexpr auto epochs = 100;
    constexpr auto upload_size = 65536;
    for (auto const bounded : {false, true})
    {
        auto const ctx = mtl::test::make_context();
        if (ctx == nullptr)
            SKIP("no metal 4 device on this host");
        auto const buffer = ctx->persistent.create_raw_buffer(upload_size, k_copy_both);
        auto const source = pattern_bytes(1, upload_size);
        REQUIRE(epochs * upload_size < ctx->upload_ring().capacity()).context("the unbounded loop must fit the ring");

        auto most_held = u64(0);
        for (auto i = 0; i < epochs; ++i)
        {
            auto cmd = ctx->create_command_list();
            cmd->upload.bytes_to_buffer(buffer, source);
            ctx->submit_command_list(cc::move(cmd));
            if (bounded)
                co_await ctx->epochs_in_flight_completion(2);
            ctx->advance_epoch();
            auto const c = ctx->upload_ring().debug_cursor_state();
            most_held = cc::max(most_held, c.next_pos - c.freed_pos);
        }

        auto const cursors = ctx->upload_ring().debug_cursor_state();
        if (bounded)
            // three epochs in flight past the bound's sweep, and the open one
            CHECK(most_held <= u64(4 * upload_size)).context(cc::format("held {} bytes", most_held));
        else
            CHECK(cursors.checkpoints >= epochs).context("every epoch of the loop is still held");
        CHECK(ctx->metrics.stats()[sg::stat::bytes_inline_overflow] == 0);
        co_await ctx->idle_completion();
    }
}
