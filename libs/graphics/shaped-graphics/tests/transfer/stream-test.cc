#include <clean-core/common/time.hh>
#include <clean-core/container/pinned_data.hh>
#include <clean-core/container/span.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/function/unique_function.hh>
#include <clean-core/fwd.hh> // cc::byte
#include <clean-core/string/format.hh>
#include <clean-core/thread/async.hh>
#include <clean-core/thread/async_coroutine.hh>
#include <clean-core/thread/mutex.hh>
#include <clean-core/thread/thread.hh>
#include <clean-core/thread/thread_pump.hh>
#include <nexus/async-test.hh>
#include <nexus/test.hh>
#include <nexus/tests/thorough.hh>
#include <shaped-graphics/bytes_future.hh>
#include <shaped-graphics/command_list/command_list.hh>
#include <shaped-graphics/context/context.hh>
#include <shaped-graphics/fwd.hh> // std::unique_ptr / std::shared_ptr
#include <shaped-graphics/resource/raw_buffer.hh>
#include <shaped-graphics/resource/raw_texture.hh>
#include <shaped-graphics/resource/texture_descriptions.hh>
#include <shaped-graphics/transfer/stream_sink.hh>
#include <shaped-graphics/transfer/stream_source.hh>
#include <shaped-graphics/types.hh>

#include <atomic>

using namespace cc::primitive_defines;

// The streaming transfer tier, against every backend compiled into this binary.
//
// What is worth pinning here is the CONTRACT rather than the scheduling: a streamed extent is the caller's alone
// until the handle settles, and the handle is the only thing that says when that is.
// Window sharing, priority ordering and aging are policy and are tested without a GPU in transfer_scheduler-test.cc.

namespace
{
[[nodiscard]] cc::vector<byte> pattern(isize n, int seed = 0)
{
    cc::vector<byte> v;
    v.reserve(n);
    for (isize i = 0; i < n; ++i)
        v.push_back(byte((i * 7 + seed) & 0xFF));
    return v;
}
} // namespace

ASYNC_INVOCABLE_TEST("sg stream - an upload round-trips once the handle settles", (sg::context_handle const& handle))
{
    REQUIRE(handle != nullptr);
    auto& c = *handle;

    auto const src = pattern(4096);
    auto buf = c.persistent.create_raw_buffer(4096, sg::buffer_usage::copy_src | sg::buffer_usage::copy_dst);
    REQUIRE(buf != nullptr);

    auto stream = c.stream.bytes_to_buffer(buf, cc::make_pinned_data(src));
    REQUIRE(stream.is_valid());

    // The contract's whole point: nothing may touch the extent until the handle says so, and blocking on the
    // completion node is the way to learn that without polling.
    REQUIRE((co_await cc::async_as_result(stream.completion())).has_value());
    CHECK(stream.is_complete());
    CHECK(stream.progress().bytes_done == 4096);
    REQUIRE(stream.progress().total_hint.has_value());
    CHECK(stream.progress().total_hint.value() == 4096);

    // Only NOW may a list that reads the streamed extent be submitted.
    auto const back = c.download.bytes_from_buffer(buf, 0, 4096);
    auto const bytes = co_await back.bytes();
    CHECK(bytes[0] == src[0]);
    CHECK(bytes[1234] == src[1234]);
    CHECK(bytes[4095] == src[4095]);
}

ASYNC_INVOCABLE_TEST("sg stream - idle_completion settles once a stream finishes, with nothing else to wake it",
                     (sg::context_handle const& handle))
{
    REQUIRE(handle != nullptr);
    auto& c = *handle;

    auto const src = pattern(4096);
    auto buf = c.persistent.create_raw_buffer(4096, sg::buffer_usage::copy_dst);
    REQUIRE(buf != nullptr);

    // No submit, no readback and no advance follow: the stream finishing is the only event there is.
    // A drain that re-checks only when the GPU or a readback reports would leave this waiting for good.
    auto stream = c.stream.bytes_to_buffer(buf, cc::make_pinned_data(src));
    co_await c.idle_completion();
    CHECK((co_await cc::async_as_result(stream.completion())).has_value());
}

ASYNC_INVOCABLE_TEST("sg stream - a download round-trips through its future", (sg::context_handle const& handle))
{
    REQUIRE(handle != nullptr);
    auto& c = *handle;

    auto const src = pattern(2048, 11);
    auto buf = c.persistent.create_raw_buffer(2048, sg::buffer_usage::copy_src | sg::buffer_usage::copy_dst);
    REQUIRE(buf != nullptr);

    auto up = c.create_command_list();
    REQUIRE(up != nullptr);
    up->upload.bytes_to_buffer(buf, cc::span<byte const>(src));
    c.submit_command_list(cc::move(up));

    auto stream = c.stream.bytes_from_buffer(buf, 0, 2048);
    REQUIRE(stream.is_valid());
    REQUIRE((co_await cc::async_as_result(stream.completion())).has_value());
    CHECK(stream.is_complete());

    auto const got = stream.future().try_get_bytes();
    REQUIRE(got.has_value());
    CHECK(got.value().size() == 2048);
    CHECK(got.value()[0] == src[0]);
    CHECK(got.value()[2047] == src[2047]);
}

INVOCABLE_TEST("sg stream - an empty transfer settles immediately", (sg::context_handle const& handle))
{
    REQUIRE(handle != nullptr);
    auto& c = *handle;

    auto buf = c.persistent.create_raw_buffer(256, sg::buffer_usage::copy_src | sg::buffer_usage::copy_dst);
    REQUIRE(buf != nullptr);

    auto const empty = c.stream.bytes_to_buffer(buf, cc::pinned_data<byte const>());
    CHECK(empty.is_settled());
    CHECK(empty.is_complete());

    auto const empty_read = c.stream.bytes_from_buffer(buf, 0, 0);
    CHECK(empty_read.is_settled());
    CHECK(empty_read.is_complete());
}

ASYNC_INVOCABLE_TEST("sg stream - a cancelled transfer settles as cancelled", (sg::context_handle const& handle))
{
    REQUIRE(handle != nullptr);
    auto& c = *handle;

    auto const src = pattern(1024, 3);
    auto buf = c.persistent.create_raw_buffer(1024, sg::buffer_usage::copy_src | sg::buffer_usage::copy_dst);
    REQUIRE(buf != nullptr);

    auto stream = c.stream.bytes_to_buffer(buf, cc::make_pinned_data(src));
    auto const completion = stream.completion();
    stream.cancel();

    // Cancellation SETTLES rather than abandoning: a transfer whose node nobody ever pushed would park every
    // dependent for the process's lifetime, so the actor must say so even when there is nothing left to do.
    // Whether it settles as delivered or cancelled is a race with the copy actor and deliberately not asserted;
    // that it settles at all is the invariant.
    auto const outcome = co_await cc::async_as_result(completion);
    CHECK(completion->is_ready());
    if (!outcome.has_value())
        CHECK(!stream.is_complete());
}

ASYNC_INVOCABLE_TEST("sg stream - dropping the handle cancels the transfer", (sg::context_handle const& handle))
{
    REQUIRE(handle != nullptr);
    auto& c = *handle;

    auto const src = pattern(512, 5);
    auto buf = c.persistent.create_raw_buffer(512, sg::buffer_usage::copy_src | sg::buffer_usage::copy_dst);
    REQUIRE(buf != nullptr);

    cc::shared_async<cc::unit const> completion;
    {
        auto stream = c.stream.bytes_to_buffer(buf, cc::make_pinned_data(src));
        completion = stream.completion();
    } // dropped: a stream always has an observer, so losing the observer ends the transfer

    // It must still settle — the node outlives the handle, and anything chained onto it has to be released.
    bool const settled = (co_await cc::async_as_result(completion)).has_value() || completion->has_error();
    CHECK(settled);
    CHECK(completion->is_ready());
}

ASYNC_INVOCABLE_TEST("sg stream - a list touching a streamed buffer waits for it without being asked",
                     (sg::context_handle const& handle))
{
    REQUIRE(handle != nullptr);
    auto& c = *handle;

    auto const src = pattern(8192, 23);
    auto buf = c.persistent.create_raw_buffer(8192, sg::buffer_usage::copy_src | sg::buffer_usage::copy_dst);
    REQUIRE(buf != nullptr);

    auto stream = c.stream.bytes_to_buffer(buf, cc::make_pinned_data(src));
    REQUIRE(stream.is_valid());
    nx::allow_warnings("waiting on an in-flight streaming transfer");
    // A backend that cannot wait brings the rest of the stream forward at submit instead, which satisfies the same
    // contract by a different route and says so in its own words.
    nx::allow_warnings("a command list touches a resource a stream is still filling");

    // No promotion, and no explicit wait on the handle: a list recorded now still reads the whole streamed payload,
    // because a list touching a resource a stream is still filling waits for it at submit.
    // It also warns once that it did, since the stall is the caller's to know about — but only while the stream is still
    // in flight at submit, which is a race this test does not control.
    //
    // A command list rather than ctx.download: the wait lives in the list's submit, and the async tier reaches the
    // copy queue without one.
    auto cmd = c.create_command_list();
    REQUIRE(cmd != nullptr);
    auto back = cmd->download.bytes_from_buffer(buf, 0, 8192);
    c.submit_command_list(cc::move(cmd));

    auto const bytes = co_await back.bytes();
    CHECK(bytes[0] == src[0]);
    CHECK(bytes[8191] == src[8191]);

    // Awaited rather than read: the upload actor settles the handle on its own cycle, which can come after a list that
    // waited on the transfer has already delivered.
    CHECK((co_await cc::async_as_result(stream.completion())).has_value());
    CHECK(stream.is_complete());
}

ASYNC_INVOCABLE_TEST("sg stream - promote_to_async makes a later list wait on the transfer",
                     (sg::context_handle const& handle))
{
    REQUIRE(handle != nullptr);
    auto& c = *handle;

    auto const src = pattern(8192, 17);
    auto buf = c.persistent.create_raw_buffer(8192, sg::buffer_usage::copy_src | sg::buffer_usage::copy_dst);
    REQUIRE(buf != nullptr);

    auto stream = c.stream.bytes_to_buffer(buf, cc::make_pinned_data(src));
    REQUIRE(stream.is_valid());

    // Promotion is ADDITIVE: the handle keeps working, and the transfer additionally gains the automatic wait.
    // So a readback recorded after this sees the streamed bytes with no explicit synchronization at all — which is
    // what makes a low-priority stream a safe prewarm for something that turns out to be needed now.
    stream.promote_to_async();

    auto const back = c.download.bytes_from_buffer(buf, 0, 8192);
    auto const bytes = co_await back.bytes();
    CHECK(bytes[0] == src[0]);
    CHECK(bytes[8191] == src[8191]);

    // Still reporting, exactly as before the promotion.
    // Awaited rather than read: the upload actor settles the handle on its own cycle, which can come after the readback
    // that waited on the transfer has already delivered.
    CHECK((co_await cc::async_as_result(stream.completion())).has_value());
    CHECK(stream.is_complete());
}

ASYNC_INVOCABLE_TEST("sg stream - streaming makes progress while async work saturates the queue",
                     (sg::context_handle const& handle))
{
    REQUIRE(handle != nullptr);
    auto& c = *handle;

    auto const payload = pattern(64 * 1024, 23);
    auto target = c.persistent.create_raw_buffer(64 * 1024, sg::buffer_usage::copy_src | sg::buffer_usage::copy_dst);
    REQUIRE(target != nullptr);

    auto flood = c.persistent.create_raw_buffer(64 * 1024, sg::buffer_usage::copy_dst);
    REQUIRE(flood != nullptr);

    auto stream = c.stream.bytes_to_buffer(target, cc::make_pinned_data(payload));

    // Hammer the async tier while the stream is in flight.
    // The ratio is a floor on share, so the stream must still finish rather than being starved out by unbounded
    // higher-tier work.
    for (int i = 0; i < 32; ++i)
        c.upload.bytes_to_buffer(flood, cc::make_pinned_data(payload));

    REQUIRE((co_await cc::async_as_result(stream.completion())).has_value());
    CHECK(stream.is_complete());

    auto const back = c.download.bytes_from_buffer(target, 0, 64 * 1024);
    auto const bytes = co_await back.bytes();
    CHECK(bytes[65535] == payload[65535]);

    // The flood was never awaited, and a test settles what it started.
    co_await c.idle_completion();
}

namespace
{
/// A source that hands its payload over in fixed-size pieces, always ready.
/// The simplest thing above the resident default, and enough to pin that chunk offsets land where they say.
/// How many bytes of `bytes` differ from `expected`, which must be as long.
[[nodiscard]] isize count_mismatches(cc::span<byte const> bytes, cc::span<byte const> expected)
{
    isize n = 0;
    for (isize i = 0; i < expected.size(); ++i)
        if (bytes[i] != expected[i])
            ++n;
    return n;
}

class chunked_source final : public sg::stream_source
{
public:
    chunked_source(cc::span<byte const> bytes, isize chunk_bytes) : _bytes(bytes), _chunk(chunk_bytes) {}

    [[nodiscard]] sg::stream_poll try_next_chunk() override
    {
        if (_done == _bytes.size())
            return {.status = sg::stream_source_status::done};
        auto const n = cc::min(_chunk, _bytes.size() - _done);
        auto const offset = _done;
        _done += n;
        return {.status = sg::stream_source_status::ready,
                .chunk = {.data = cc::pinned_data<byte>::create_copy_of(_bytes.subspan(cc::offset_size{offset, n})),
                          .offset = offset}};
    }

    [[nodiscard]] i64 total_size_hint() const override { return i64(_bytes.size()); }

private:
    cc::span<byte const> _bytes;
    isize _chunk = 0;
    isize _done = 0;
};

/// Opened from the test's thread, and outliving the source: once opened, the actor may finish and destroy the source before release() has returned.
struct gate
{
    std::atomic<bool> open = false;
    cc::mutex<cc::unique_function<void()>> waker; // installed on the actor thread

    void release()
    {
        open.store(true, std::memory_order_release);
        waker.lock(
            [](cc::unique_function<void()>& w)
            {
                if (w)
                    w();
            });
    }
};

/// A source that withholds its payload until its gate opens, which then wakes the actor.
/// This is the shape a real loader has, and what the waker exists for.
class gated_source final : public sg::stream_source
{
public:
    gated_source(cc::span<byte const> bytes, std::shared_ptr<gate> g) : _bytes(bytes), _gate(cc::move(g)) {}

    [[nodiscard]] sg::stream_poll try_next_chunk() override
    {
        if (!_gate->open.load(std::memory_order_acquire))
            return {.status = sg::stream_source_status::not_yet};
        if (_handed_over)
            return {.status = sg::stream_source_status::done};
        _handed_over = true;
        return {.status = sg::stream_source_status::ready,
                .chunk = {.data = cc::pinned_data<byte>::create_copy_of(_bytes)}};
    }

    [[nodiscard]] i64 total_size_hint() const override { return i64(_bytes.size()); }

    void set_waker(cc::unique_function<void()> waker) override
    {
        _gate->waker.lock([&](cc::unique_function<void()>& w) { w = cc::move(waker); });
    }

private:
    cc::span<byte const> _bytes;
    std::shared_ptr<gate> _gate;
    bool _handed_over = false;
};

/// A source that gives up, which is the only way out for one that cannot deliver what it promised.
class failing_source final : public sg::stream_source
{
public:
    [[nodiscard]] sg::stream_poll try_next_chunk() override { return {.status = sg::stream_source_status::failed}; }
};
} // namespace

ASYNC_INVOCABLE_TEST("sg stream - a chunked source lands every chunk where it says", (sg::context_handle const& handle))
{
    REQUIRE(handle != nullptr);
    auto& c = *handle;

    auto const src = pattern(9000, 31);
    auto buf = c.persistent.create_raw_buffer(9000, sg::buffer_usage::copy_src | sg::buffer_usage::copy_dst);
    REQUIRE(buf != nullptr);

    // 700 is deliberately not a divisor of 9000, so the last chunk is short.
    auto stream = c.stream.from_source_to_buffer(buf, std::make_unique<chunked_source>(cc::span<byte const>(src), 700));
    REQUIRE((co_await cc::async_as_result(stream.completion())).has_value());
    CHECK(stream.is_complete());
    CHECK(stream.progress().bytes_done == 9000);

    auto const back = c.download.bytes_from_buffer(buf, 0, 9000);
    auto const bytes = co_await back.bytes();
    CHECK(bytes[0] == src[0]);
    CHECK(bytes[699] == src[699]);   // end of the first chunk
    CHECK(bytes[700] == src[700]);   // start of the second
    CHECK(bytes[8999] == src[8999]); // the short tail
}

ASYNC_INVOCABLE_TEST("sg stream - a stalled source does not block other transfers", (sg::context_handle const& handle))
{
    REQUIRE(handle != nullptr);
    auto& c = *handle;

    auto const gated_bytes = pattern(2048, 41);
    auto const ready_bytes = pattern(2048, 43);

    auto gated_buf = c.persistent.create_raw_buffer(2048, sg::buffer_usage::copy_src | sg::buffer_usage::copy_dst);
    auto ready_buf = c.persistent.create_raw_buffer(2048, sg::buffer_usage::copy_src | sg::buffer_usage::copy_dst);
    REQUIRE(gated_buf != nullptr);
    REQUIRE(ready_buf != nullptr);

    auto const opener = std::make_shared<gate>();
    auto blocked = c.stream.from_source_to_buffer(
        gated_buf, std::make_unique<gated_source>(cc::span<byte const>(gated_bytes), opener));

    // The stalled transfer must be passed over rather than queueing everything behind it.
    // That is the whole reason not_yet is a distinct answer instead of a blocking read.
    auto ready = c.stream.bytes_to_buffer(ready_buf, cc::make_pinned_data(ready_bytes));
    REQUIRE((co_await cc::async_as_result(ready.completion())).has_value());
    CHECK(!blocked.is_settled());

    opener->release(); // the waker is what turns this into progress rather than an indefinite wait
    REQUIRE((co_await cc::async_as_result(blocked.completion())).has_value());
    CHECK(blocked.is_complete());

    auto const back = c.download.bytes_from_buffer(gated_buf, 0, 2048);
    auto const bytes = co_await back.bytes();
    CHECK(bytes[2047] == gated_bytes[2047]);
}

ASYNC_INVOCABLE_TEST("sg stream - an async transfer behind a stalled stream is only delayed, not a fault",
                     (sg::context_handle const& handle))
{
    REQUIRE(handle != nullptr);
    auto& c = *handle;

    // Same destination, so the two share an ordering family and the async upload must stay behind the stream.
    // That is correct — they both write the buffer — but it means the actor can legitimately reach "nothing to pack"
    // holding a job that is not itself waiting on a source, only behind one that is.
    auto const streamed = pattern(2048, 51);
    auto const overwrite = pattern(2048, 53);

    auto buf = c.persistent.create_raw_buffer(2048, sg::buffer_usage::copy_src | sg::buffer_usage::copy_dst);
    REQUIRE(buf != nullptr);

    auto const opener = std::make_shared<gate>();
    auto blocked
        = c.stream.from_source_to_buffer(buf, std::make_unique<gated_source>(cc::span<byte const>(streamed), opener));

    c.upload.bytes_to_buffer(buf, cc::make_pinned_data(overwrite));

    // Drive the actor through a whole cycle while the source is still gated, which is the state that matters:
    // waiting on an unrelated transfer is what makes that deterministic rather than a race the test usually wins.
    auto other = c.persistent.create_raw_buffer(2048, sg::buffer_usage::copy_dst);
    REQUIRE(other != nullptr);
    auto unrelated = c.stream.bytes_to_buffer(other, cc::make_pinned_data(pattern(2048, 55)));
    REQUIRE((co_await cc::async_as_result(unrelated.completion())).has_value());

    // Nothing may be observable yet: the stream has no bytes, and the upload is behind it.
    CHECK(!blocked.is_settled());

    opener->release();
    REQUIRE((co_await cc::async_as_result(blocked.completion())).has_value());
    CHECK(blocked.is_complete());

    // The family order is what makes the outcome well-defined: the later upload wins.
    auto const back = c.download.bytes_from_buffer(buf, 0, 2048);
    auto const bytes = co_await back.bytes();
    CHECK(bytes[0] == overwrite[0]);
    CHECK(bytes[2047] == overwrite[2047]);
}

ASYNC_INVOCABLE_TEST("sg stream - an async readback behind a stalled stream reads what the stream wrote",
                     (sg::context_handle const& handle))
{
    REQUIRE(handle != nullptr);
    auto& c = *handle;

    // The readback is enqueued after the stream, so it must observe it, though the two run on different queues.
    auto const streamed = pattern(2048, 61);

    auto buf = c.persistent.create_raw_buffer(2048, sg::buffer_usage::copy_src | sg::buffer_usage::copy_dst);
    REQUIRE(buf != nullptr);

    auto const opener = std::make_shared<gate>();
    auto blocked
        = c.stream.from_source_to_buffer(buf, std::make_unique<gated_source>(cc::span<byte const>(streamed), opener));
    auto const back = c.download.bytes_from_buffer(buf, 0, 2048);

    // A whole actor cycle with the source still gated, so a readback that ignored the stream has had its chance.
    auto other = c.persistent.create_raw_buffer(2048, sg::buffer_usage::copy_dst);
    REQUIRE(other != nullptr);
    auto unrelated = c.stream.bytes_to_buffer(other, cc::make_pinned_data(pattern(2048, 63)));
    REQUIRE((co_await cc::async_as_result(unrelated.completion())).has_value());
    CHECK(!back.is_ready());

    opener->release();
    auto const bytes = co_await back.bytes();
    CHECK(bytes[0] == streamed[0]);
    CHECK(bytes[2047] == streamed[2047]);
}

ASYNC_INVOCABLE_TEST("sg stream - an async upload does not overwrite what an earlier readback still owes",
                     (sg::context_handle const& handle))
{
    REQUIRE(handle != nullptr);
    auto& c = *handle;

    // The readback waits on the gated stream, and the upload is enqueued after the readback.
    // So the upload must wait for the read, not only for the stream it shares a queue with.
    auto const streamed = pattern(2048, 71);
    auto const overwrite = pattern(2048, 73);

    auto buf = c.persistent.create_raw_buffer(2048, sg::buffer_usage::copy_src | sg::buffer_usage::copy_dst);
    REQUIRE(buf != nullptr);

    auto const opener = std::make_shared<gate>();
    auto blocked
        = c.stream.from_source_to_buffer(buf, std::make_unique<gated_source>(cc::span<byte const>(streamed), opener));
    auto const back = c.download.bytes_from_buffer(buf, 0, 2048);
    c.upload.bytes_to_buffer(buf, cc::make_pinned_data(overwrite));

    opener->release();
    auto const read = co_await back.bytes();
    CHECK(read[0] == streamed[0]);
    CHECK(read[2047] == streamed[2047]);

    auto const after = c.download.bytes_from_buffer(buf, 0, 2048);
    auto const final_bytes = co_await after.bytes();
    CHECK(final_bytes[0] == overwrite[0]);
    CHECK(final_bytes[2047] == overwrite[2047]);
}

ASYNC_INVOCABLE_TEST("sg stream - a list touching the rest of a buffer a region streams into does not wait for it",
                     (sg::context_handle const& handle))
{
    REQUIRE(handle != nullptr);
    auto& c = *handle;

    // The region is the caller's until the handle settles, and the rest of the buffer is not, so a list reading the
    // rest neither waits for the stream nor warns that it did.
    // The source is gated across the submit, which is where a list folds the wait and warns about it.
    auto const streamed = pattern(4096, 81);
    auto const resident = pattern(4096, 83);
    auto buf = c.persistent.create_raw_buffer(
        8192, sg::buffer_usage::copy_src | sg::buffer_usage::copy_dst | sg::buffer_usage::allow_region_stream);
    REQUIRE(buf != nullptr);
    auto filled = c.stream.bytes_to_buffer(buf, cc::make_pinned_data(resident), 4096);
    REQUIRE((co_await cc::async_as_result(filled.completion())).has_value());

    auto const opener = std::make_shared<gate>();
    auto blocked = c.stream.from_source_to_buffer(
        buf, std::make_unique<gated_source>(cc::span<byte const>(streamed), opener), 0, sg::stream_scope::region);

    auto cmd = c.create_command_list();
    REQUIRE(cmd != nullptr);
    auto back = cmd->download.bytes_from_buffer(buf, 4096, 4096);
    c.submit_command_list(cc::move(cmd));
    CHECK(!blocked.is_settled());
    opener->release();

    auto const bytes = co_await back.bytes();
    CHECK(bytes[0] == resident[0]);
    CHECK(bytes[4095] == resident[4095]);

    REQUIRE((co_await cc::async_as_result(blocked.completion())).has_value());
    auto const region = c.download.bytes_from_buffer(buf, 0, 4096);
    auto const landed = co_await region.bytes();
    CHECK(landed[0] == streamed[0]);
    CHECK(landed[4095] == streamed[4095]);
}

ASYNC_INVOCABLE_TEST("sg stream - a failing source settles the transfer on its error channel",
                     (sg::context_handle const& handle))
{
    REQUIRE(handle != nullptr);
    auto& c = *handle;

    auto buf = c.persistent.create_raw_buffer(256, sg::buffer_usage::copy_dst);
    REQUIRE(buf != nullptr);

    auto stream = c.stream.from_source_to_buffer(buf, std::make_unique<failing_source>());

    // Without a failed answer, a source that cannot deliver would sit in the queue forever, and anything chained
    // onto its completion with it.
    CHECK(!(co_await cc::async_as_result(stream.completion())).has_value());
    CHECK(stream.is_settled());
    CHECK(!stream.is_complete());
}

ASYNC_INVOCABLE_TEST("sg stream - a chunked source fills a texture region", (sg::context_handle const& handle))
{
    REQUIRE(handle != nullptr);
    auto& c = *handle;

    sg::texture_description desc;
    desc.format = sg::pixel_format::rgba8_unorm;
    desc.dimension = sg::texture_dimension::d2;
    desc.width = 64;
    desc.height = 64;
    desc.usage = sg::texture_usage::copy_src | sg::texture_usage::copy_dst;
    auto tex = c.persistent.create_raw_texture(desc);
    REQUIRE(tex != nullptr);

    isize const row_bytes = 64 * 4;
    auto const src = pattern(row_bytes * 64, 53);

    // Eight rows at a time: a texture chunk must fall on row boundaries, a row being the smallest unit a copy can
    // place.
    auto stream = c.stream.from_source_to_texture(
        tex, std::make_unique<chunked_source>(cc::span<byte const>(src), row_bytes * 8));
    REQUIRE((co_await cc::async_as_result(stream.completion())).has_value());
    CHECK(stream.is_complete());

    auto const back = c.download.bytes_from_texture(tex);
    auto const bytes = co_await back.bytes();
    REQUIRE(bytes.size() == src.size());
    CHECK(bytes[0] == src[0]);
    CHECK(bytes[row_bytes * 8] == src[row_bytes * 8]); // the second chunk's first row
    CHECK(bytes[src.size() - 1] == src[src.size() - 1]);
}

// One stream per mip level, all into one texture and all in flight at once: each lands in its own level.
ASYNC_INVOCABLE_TEST("sg stream - every mip of a texture streams as its own transfer", (sg::context_handle const& handle))
{
    REQUIRE(handle != nullptr);
    auto& c = *handle;

    sg::texture_description desc;
    desc.format = sg::pixel_format::rgba8_unorm;
    desc.dimension = sg::texture_dimension::d2;
    desc.width = 8;
    desc.height = 8;
    desc.mip_levels = 4;
    desc.usage = sg::texture_usage::copy_src | sg::texture_usage::copy_dst;
    auto tex = c.persistent.create_raw_texture(desc);
    REQUIRE(tex != nullptr);

    auto levels = cc::vector<cc::vector<byte>>();
    auto streams = cc::vector<sg::stream_upload_handle>();
    for (auto mip = 0; mip < 4; ++mip)
    {
        auto const side = 8 >> mip;
        levels.push_back(pattern(side * side * 4, 11 * (mip + 1)));
        streams.push_back(c.stream.bytes_to_texture(tex, cc::make_pinned_data(levels.back()), {.mip_level = mip}));
    }
    for (auto& s : streams)
        REQUIRE((co_await cc::async_as_result(s.completion())).has_value());

    for (auto mip = 0; mip < 4; ++mip)
    {
        auto const back = c.download.bytes_from_texture(tex, {.mip_level = mip});
        auto const bytes = co_await back.bytes();
        REQUIRE(bytes.size() == levels[mip].size());
        CHECK(bytes[0] == levels[mip][0]);
        CHECK(bytes[bytes.size() - 1] == levels[mip][levels[mip].size() - 1]);
    }
}

// A streamed texture's rows are rows of BLOCKS, and its extent is slice-major.
//
// Both of those are invisible on an uncompressed 2D texture, where a block is one texel and there is one slice — so
// every texture stream test above passes on a backend that conflates them.
// A BC1 texture fills only its top quarter, and a 3D texture overruns its own height.

ASYNC_INVOCABLE_TEST("sg stream - a compressed texture streams whole block rows", (sg::context_handle const& handle))
{
    REQUIRE(handle != nullptr);
    auto& c = *handle;
    if (!c.supports(sg::feature::texture_compression_bc))
        SKIP("this device has no BC textures");

    // 16x16 BC1 is 4x4 blocks of 8 bytes: 32 bytes per block row, four block rows, one slice.
    sg::texture_description desc;
    desc.format = sg::pixel_format::bc1_rgba_unorm;
    desc.dimension = sg::texture_dimension::d2;
    desc.width = 16;
    desc.height = 16;
    desc.usage = sg::texture_usage::copy_src | sg::texture_usage::copy_dst;
    desc.initial_layout = sg::texture_layout::general; // the async-ready layout, so no fixup submit is owed
    auto tex = c.persistent.create_raw_texture(desc);
    REQUIRE(tex != nullptr);

    isize const block_row_bytes = 4 * 8;
    auto const src = pattern(block_row_bytes * 4, 71);

    auto stream = c.stream.bytes_to_texture(tex, cc::make_pinned_data(src));
    REQUIRE((co_await cc::async_as_result(stream.completion())).has_value());
    CHECK(stream.is_complete());

    auto const back = c.download.bytes_from_texture(tex);
    auto const bytes = co_await back.bytes();
    REQUIRE(bytes.size() == src.size());

    auto mismatches = 0;
    for (isize i = 0; i < src.size(); ++i)
        if (bytes[i] != src[i])
            ++mismatches;
    CHECK(mismatches == 0)
        .context(cc::format("{} of {} bytes differ; a backend counting block rows as texel rows fills the top quarter",
                            mismatches, src.size()));
}

ASYNC_INVOCABLE_TEST("sg stream - a 3D texture streams slice by slice", (sg::context_handle const& handle))
{
    REQUIRE(handle != nullptr);
    auto& c = *handle;

    sg::texture_description desc;
    desc.format = sg::pixel_format::rgba8_unorm;
    desc.dimension = sg::texture_dimension::d3;
    desc.width = 8;
    desc.height = 8;
    desc.depth = 4;
    desc.usage = sg::texture_usage::copy_src | sg::texture_usage::copy_dst;
    desc.initial_layout = sg::texture_layout::general; // the async-ready layout, so no fixup submit is owed
    auto tex = c.persistent.create_raw_texture(desc);
    REQUIRE(tex != nullptr);

    auto const src = pattern(8 * 8 * 4 * 4, 73);

    auto stream = c.stream.bytes_to_texture(tex, cc::make_pinned_data(src));
    REQUIRE((co_await cc::async_as_result(stream.completion())).has_value());
    CHECK(stream.is_complete());

    auto const back = c.download.bytes_from_texture(tex);
    auto const bytes = co_await back.bytes();
    REQUIRE(bytes.size() == src.size());

    auto mismatches = 0;
    for (isize i = 0; i < src.size(); ++i)
        if (bytes[i] != src[i])
            ++mismatches;
    CHECK(mismatches == 0)
        .context(cc::format("{} of {} bytes differ; a backend that never advances z writes every slice over the first",
                            mismatches, src.size()));
}

// A texture created and streamed into straight away, with a command list reading it submitted before the transfer
// queue has run anything.
//
// The list's submit is the first submit to name the texture, while the stream is still only enqueued, so this is the
// order in which a layout claim made by the transfer could be seen late.
ASYNC_INVOCABLE_TEST("sg stream - a list reads a fresh streamed texture it was submitted ahead of",
                     (sg::context_handle const& handle))
{
    REQUIRE(handle != nullptr);
    auto& c = *handle;

    sg::texture_description desc;
    desc.format = sg::pixel_format::rgba8_unorm;
    desc.dimension = sg::texture_dimension::d2;
    desc.width = 16;
    desc.height = 16;
    desc.usage = sg::texture_usage::copy_src | sg::texture_usage::copy_dst;
    desc.initial_layout = sg::texture_layout::general;
    auto tex = c.persistent.create_raw_texture(desc);
    REQUIRE(tex != nullptr);

    auto const src = pattern(16 * 16 * 4, 79);
    auto stream = c.stream.bytes_to_texture(tex, cc::make_pinned_data(src));
    stream.promote_to_async(); // the list below waits on purpose

    auto cmd = c.create_command_list();
    REQUIRE(cmd != nullptr);
    auto back = cmd->download.bytes_from_texture(tex);
    c.submit_command_list(cc::move(cmd));

    auto const bytes = co_await back.bytes();
    REQUIRE(bytes.size() == src.size());
    auto mismatches = 0;
    for (isize i = 0; i < src.size(); ++i)
        if (bytes[i] != src[i])
            ++mismatches;
    CHECK(mismatches == 0);

    REQUIRE((co_await cc::async_as_result(stream.completion())).has_value());
}

// The same with a resting layout that is not the async-ready one: the transfer leaves the image async-ready, and the
// list after it moves it on from there rather than from where the texture would have rested.
ASYNC_INVOCABLE_TEST("sg stream - a fresh texture resting elsewhere is streamed and then read by a list",
                     (sg::context_handle const& handle))
{
    REQUIRE(handle != nullptr);
    auto& c = *handle;

    sg::texture_description desc;
    desc.format = sg::pixel_format::rgba8_unorm;
    desc.dimension = sg::texture_dimension::d2;
    desc.width = 16;
    desc.height = 16;
    desc.usage = sg::texture_usage::texture | sg::texture_usage::copy_src | sg::texture_usage::copy_dst;
    desc.initial_layout = sg::texture_layout::shader_texture;
    auto tex = c.persistent.create_raw_texture(desc);
    REQUIRE(tex != nullptr);

    auto const src = pattern(16 * 16 * 4, 83);
    auto stream = c.stream.bytes_to_texture(tex, cc::make_pinned_data(src));
    REQUIRE((co_await cc::async_as_result(stream.completion())).has_value());

    auto cmd = c.create_command_list();
    REQUIRE(cmd != nullptr);
    auto back = cmd->download.bytes_from_texture(tex);
    c.submit_command_list(cc::move(cmd));

    auto const bytes = co_await back.bytes();
    REQUIRE(bytes.size() == src.size());
    auto mismatches = 0;
    for (isize i = 0; i < src.size(); ++i)
        if (bytes[i] != src[i])
            ++mismatches;
    CHECK(mismatches == 0);
}

// A stream that claims a fresh texture's one-time transition and then never copies leaves the texture usable, since its
// enqueue submitted the transition before the source was ever asked for a chunk.
ASYNC_INVOCABLE_TEST("sg stream - a failed stream into a fresh texture still leaves it usable",
                     (sg::context_handle const& handle))
{
    REQUIRE(handle != nullptr);
    auto& c = *handle;

    sg::texture_description desc;
    desc.format = sg::pixel_format::rgba8_unorm;
    desc.dimension = sg::texture_dimension::d2;
    desc.width = 16;
    desc.height = 16;
    desc.usage = sg::texture_usage::copy_src | sg::texture_usage::copy_dst;
    auto tex = c.persistent.create_raw_texture(desc);
    REQUIRE(tex != nullptr);

    auto stream = c.stream.from_source_to_texture(tex, std::make_unique<failing_source>());
    CHECK(!(co_await cc::async_as_result(stream.completion())).has_value());

    // A failed stream settles its handle once its completion value is queued, not once it lands, so the list below may
    // still wait on it — which is what carries the transition the stream claimed, and so intended here.
    stream.promote_to_async();

    // Written by a list after the failure, then read back: both need the image out of UNDEFINED.
    auto const src = pattern(16 * 16 * 4, 89);
    auto cmd = c.create_command_list();
    REQUIRE(cmd != nullptr);
    cmd->upload.bytes_to_texture(tex, cc::span<byte const>(src));
    auto back = cmd->download.bytes_from_texture(tex);
    c.submit_command_list(cc::move(cmd));

    auto const bytes = co_await back.bytes();
    REQUIRE(bytes.size() == src.size());
    CHECK(bytes[0] == src[0]);
    CHECK(bytes[src.size() - 1] == src[src.size() - 1]);
}

// A BC texture whose height is not a multiple of its 4x4 blocks: its last block row covers two texel rows, and the copy
// placing it has to stop at the texture's edge rather than at the block's.
ASYNC_INVOCABLE_TEST("sg stream - a compressed texture with a partial last block row streams whole",
                     (sg::context_handle const& handle))
{
    REQUIRE(handle != nullptr);
    auto& c = *handle;
    if (!c.supports(sg::feature::texture_compression_bc))
        SKIP("this device has no BC textures");

    // 16x10 BC1 is 4x3 blocks of 8 bytes: 32 bytes per block row, three block rows, the last one half outside.
    sg::texture_description desc;
    desc.format = sg::pixel_format::bc1_rgba_unorm;
    desc.dimension = sg::texture_dimension::d2;
    desc.width = 16;
    desc.height = 10;
    desc.usage = sg::texture_usage::copy_src | sg::texture_usage::copy_dst;

    // WebGPU core has no such texture at all, so there sg refuses it by name rather than handing Dawn one to reject.
    // A loader asks the description first; creating one anyway throws.
    if (!c.supports(sg::feature::unaligned_block_compression))
    {
        CHECK(desc.unaligned_block_error(false).contains("unaligned_block_compression"));
        CHECK_THROWS(c.persistent.create_raw_texture(desc));
        co_return;
    }

    auto tex = c.persistent.create_raw_texture(desc);
    REQUIRE(tex != nullptr);

    auto const src = pattern(4 * 8 * 3, 97);
    auto stream = c.stream.bytes_to_texture(tex, cc::make_pinned_data(src));
    REQUIRE((co_await cc::async_as_result(stream.completion())).has_value());

    auto const back = c.download.bytes_from_texture(tex);
    auto const bytes = co_await back.bytes();
    REQUIRE(bytes.size() == src.size());
    CHECK(count_mismatches(bytes, src) == 0);
}

// A 3D texture streamed in chunks that cut through its slices, so bands start mid-slice and cross into the next one.
// The whole-texture tests above fit in one window, where a band always starts at row 0 of slice 0.
ASYNC_INVOCABLE_TEST("sg stream - a 3D texture streamed in chunks that cross slices", (sg::context_handle const& handle))
{
    REQUIRE(handle != nullptr);
    auto& c = *handle;

    sg::texture_description desc;
    desc.format = sg::pixel_format::rgba8_unorm;
    desc.dimension = sg::texture_dimension::d3;
    desc.width = 8;
    desc.height = 8;
    desc.depth = 4;
    desc.usage = sg::texture_usage::copy_src | sg::texture_usage::copy_dst;
    auto tex = c.persistent.create_raw_texture(desc);
    REQUIRE(tex != nullptr);

    // Five rows of 32 bytes per chunk against eight rows per slice.
    auto const src = pattern(8 * 8 * 4 * 4, 101);
    auto stream
        = c.stream.from_source_to_texture(tex, std::make_unique<chunked_source>(cc::span<byte const>(src), 5 * 32));
    REQUIRE((co_await cc::async_as_result(stream.completion())).has_value());

    auto const back = c.download.bytes_from_texture(tex);
    auto const bytes = co_await back.bytes();
    REQUIRE(bytes.size() == src.size());
    CHECK(count_mismatches(bytes, src) == 0);
}

// A 3D texture whose slice is not a multiple of 4 bytes, streamed in chunks that cross slices.
// A copy after the first in a band starts on a slice boundary, and a transfer-only queue needs that buffer offset
// 4-aligned, so a band may not cross a slice here; the validation layer says so if one does.
ASYNC_INVOCABLE_TEST("sg stream - a 3D texture with unaligned slices streams across them",
                     (sg::context_handle const& handle))
{
    REQUIRE(handle != nullptr);
    auto& c = *handle;

    // r8 5x5x2: 5-byte rows, 25-byte slices.
    sg::texture_description desc;
    desc.format = sg::pixel_format::r8_unorm;
    desc.dimension = sg::texture_dimension::d3;
    desc.width = 5;
    desc.height = 5;
    desc.depth = 2;
    desc.usage = sg::texture_usage::copy_src | sg::texture_usage::copy_dst;
    auto tex = c.persistent.create_raw_texture(desc);
    REQUIRE(tex != nullptr);

    // Three rows per chunk, so the second chunk runs from row 3 of slice 0 into slice 1.
    auto const src = pattern(5 * 5 * 2, 103);
    auto stream
        = c.stream.from_source_to_texture(tex, std::make_unique<chunked_source>(cc::span<byte const>(src), 3 * 5));
    REQUIRE((co_await cc::async_as_result(stream.completion())).has_value());

    auto const back = c.download.bytes_from_texture(tex);
    auto const bytes = co_await back.bytes();
    REQUIRE(bytes.size() == src.size());
    CHECK(count_mismatches(bytes, src) == 0);
}

// A list recorded while the texture is fresh and submitted after an upload claimed its transition.
// Recording made it a candidate to run the transition itself; at submit it has lost that to the upload, and has to wait
// on the upload's transition instead of running its own.
ASYNC_INVOCABLE_TEST("sg stream - a list recorded before a fresh texture's upload and submitted after it",
                     (sg::context_handle const& handle))
{
    REQUIRE(handle != nullptr);
    auto& c = *handle;

    sg::texture_description desc;
    desc.format = sg::pixel_format::rgba8_unorm;
    desc.dimension = sg::texture_dimension::d2;
    desc.width = 16;
    desc.height = 16;
    desc.usage = sg::texture_usage::copy_src | sg::texture_usage::copy_dst;
    auto tex = c.persistent.create_raw_texture(desc);
    REQUIRE(tex != nullptr);

    auto cmd = c.create_command_list();
    REQUIRE(cmd != nullptr);
    auto back = cmd->download.bytes_from_texture(tex);

    auto const src = pattern(16 * 16 * 4, 107);
    auto stream = c.stream.bytes_to_texture(tex, cc::make_pinned_data(src));
    stream.promote_to_async(); // the list below waits on purpose
    c.submit_command_list(cc::move(cmd));

    auto const bytes = co_await back.bytes();
    REQUIRE(bytes.size() == src.size());
    CHECK(count_mismatches(bytes, src) == 0);
    REQUIRE((co_await cc::async_as_result(stream.completion())).has_value());
}

// A stream into a fresh texture cancelled before its first window still leaves the texture usable.
// Its enqueue already ran the texture's one-time transition, so a list after it finds the image where the tracker says.
ASYNC_INVOCABLE_TEST("sg stream - a stream cancelled before its first window leaves a fresh texture usable",
                     (sg::context_handle const& handle))
{
    REQUIRE(handle != nullptr);
    auto& c = *handle;

    sg::texture_description desc;
    desc.format = sg::pixel_format::rgba8_unorm;
    desc.dimension = sg::texture_dimension::d2;
    desc.width = 16;
    desc.height = 16;
    desc.usage = sg::texture_usage::copy_src | sg::texture_usage::copy_dst;
    auto tex = c.persistent.create_raw_texture(desc);
    REQUIRE(tex != nullptr);

    auto stream = c.stream.bytes_to_texture(tex, cc::make_pinned_data(pattern(16 * 16 * 4, 109)));
    stream.cancel();
    (void)co_await cc::async_as_result(stream.completion());
    stream.promote_to_async(); // the list below may still wait on the cancelled transfer's value, on purpose

    auto const src = pattern(16 * 16 * 4, 113);
    auto cmd = c.create_command_list();
    REQUIRE(cmd != nullptr);
    cmd->upload.bytes_to_texture(tex, cc::span<byte const>(src));
    auto back = cmd->download.bytes_from_texture(tex);
    c.submit_command_list(cc::move(cmd));

    auto const bytes = co_await back.bytes();
    REQUIRE(bytes.size() == src.size());
    CHECK(count_mismatches(bytes, src) == 0);
}

ASYNC_INVOCABLE_TEST("sg stream - a download sink receives every chunk in order", (sg::context_handle const& handle))
{
    REQUIRE(handle != nullptr);
    auto& c = *handle;

    auto const src = pattern(6000, 61);
    auto buf = c.persistent.create_raw_buffer(6000, sg::buffer_usage::copy_src | sg::buffer_usage::copy_dst);
    REQUIRE(buf != nullptr);

    auto up = c.create_command_list();
    REQUIRE(up != nullptr);
    up->upload.bytes_to_buffer(buf, cc::span<byte const>(src));
    c.submit_command_list(cc::move(up));

    // The sink appends, which is only sound because chunks of one transfer arrive in order.
    cc::vector<byte> got;
    isize next_expected_offset = 0;
    bool in_order = true;
    auto stream = c.stream.to_sink_from_buffer(
        buf,
        [&](cc::span<byte const> bytes, isize offset)
        {
            in_order = in_order && offset == next_expected_offset;
            next_expected_offset = offset + bytes.size();
            for (auto b : bytes)
                got.push_back(b);
            return true;
        },
        0, 6000);

    REQUIRE((co_await cc::async_as_result(stream.completion())).has_value());
    CHECK(stream.is_complete());
    CHECK(in_order);
    REQUIRE(got.size() == 6000);
    CHECK(got[0] == src[0]);
    CHECK(got[2999] == src[2999]);
    CHECK(got[5999] == src[5999]);

    // The sink IS the delivery channel, so there is deliberately no future beside it to wait on.
    CHECK(!stream.future().is_valid());
}

ASYNC_INVOCABLE_TEST("sg stream - a sink that refuses fails the transfer", (sg::context_handle const& handle))
{
    REQUIRE(handle != nullptr);
    auto& c = *handle;

    auto buf = c.persistent.create_raw_buffer(4096, sg::buffer_usage::copy_src | sg::buffer_usage::copy_dst);
    REQUIRE(buf != nullptr);

    int calls = 0;
    auto stream = c.stream.to_sink_from_buffer(
        buf,
        [&](cc::span<byte const>, isize)
        {
            ++calls;
            return false; // disk full, decoder rejected the data, …
        },
        0, 4096);

    // A refusing sink settles the transfer on its error channel rather than leaving it pending, and is not called
    // again to be told the same thing twice.
    CHECK(!(co_await cc::async_as_result(stream.completion())).has_value());
    CHECK(stream.is_settled());
    CHECK(!stream.is_complete());
    CHECK(calls == 1);
}

// A streamed read observes an async upload that is still in flight.
//
// The two are different queues on some backends, with no relationship of their own, so the read has to be told —
// otherwise it copies out bytes the upload has not written yet, which reads as zeroes rather than as an error.
//
// **This states the contract rather than forcing the race.** A quiet machine lands the upload first whatever the
// backend does; what actually caught the missing wait was the concurrent tier-1 sweep, and no amount of flooding from
// inside one test reproduces it on demand.
ASYNC_INVOCABLE_TEST("sg stream - a read waits on a pending async upload", (sg::context_handle const& handle))
{
    REQUIRE(handle != nullptr);
    auto& c = *handle;

    constexpr isize size = 64 * 1024;
    auto buf = c.persistent.create_raw_buffer(size, sg::buffer_usage::copy_src | sg::buffer_usage::copy_dst);
    REQUIRE(buf != nullptr);

    auto mismatches = 0;
    for (auto iteration = 0; iteration < 16; ++iteration)
    {
        auto const src = pattern(size, 31 + iteration);
        c.upload.bytes_to_buffer(buf, cc::make_pinned_data(src));

        auto got = cc::vector<byte>();
        for (isize i = 0; i < size; ++i)
            got.push_back(byte(0));

        auto stream = c.stream.to_sink_from_buffer(
            buf,
            [&](cc::span<byte const> bytes, isize offset)
            {
                for (isize i = 0; i < isize(bytes.size()); ++i)
                    got[offset + i] = bytes[i];
                return true;
            },
            0, size);

        REQUIRE((co_await cc::async_as_result(stream.completion())).has_value());
        for (isize i = 0; i < size; ++i)
            if (got[i] != src[i])
                ++mismatches;
    }

    CHECK(mismatches == 0);
}

ASYNC_INVOCABLE_TEST("sg stream - a texture sink receives whole tightly-packed rows", (sg::context_handle const& handle))
{
    REQUIRE(handle != nullptr);
    auto& c = *handle;

    sg::texture_description desc;
    desc.format = sg::pixel_format::rgba8_unorm;
    desc.dimension = sg::texture_dimension::d2;
    desc.width = 32;
    desc.height = 32;
    desc.usage = sg::texture_usage::copy_src | sg::texture_usage::copy_dst;
    auto tex = c.persistent.create_raw_texture(desc);
    REQUIRE(tex != nullptr);

    isize const row_bytes = 32 * 4;
    auto const src = pattern(row_bytes * 32, 67);

    // Seeded through the COPY queue, not an inline list: a copy queue cannot run layout barriers, so it requires
    // the texture in COMMON, and an inline upload would leave it in COPY_DEST.
    // The readback below still observes this write — its window waits on the upload completion fence.
    c.upload.bytes_to_texture(tex, cc::make_pinned_data(src));

    // The contract is a **run of whole rows** per call, not one row per call.
    //
    // How long a run is depends on how the backend stages: dx12 pads staged rows to 256 while the sink's bytes are
    // tightly packed, so a row is the largest run it can hand over without first assembling one — the copy a sink
    // exists to avoid.
    // Vulkan stages tightly packed and hands over as many rows as the window holds.
    // Both satisfy what a sink can actually rely on, which is what this checks: whole rows, row-aligned offsets, and
    // every row exactly once.
    cc::vector<byte> got;
    for (isize i = 0; i < src.size(); ++i)
        got.push_back(byte(0));
    isize rows_seen = 0;
    bool whole_rows = true;
    auto stream = c.stream.to_sink_from_texture(tex,
                                                [&](cc::span<byte const> bytes, isize offset)
                                                {
                                                    whole_rows = whole_rows && bytes.size() % row_bytes == 0
                                                              && bytes.size() > 0 && offset % row_bytes == 0;
                                                    rows_seen += bytes.size() / row_bytes;
                                                    for (isize i = 0; i < bytes.size(); ++i)
                                                        got[offset + i] = bytes[i];
                                                    return true;
                                                });

    REQUIRE((co_await cc::async_as_result(stream.completion())).has_value());
    CHECK(stream.is_complete());
    CHECK(whole_rows);
    CHECK(rows_seen == 32);
    CHECK(got[0] == src[0]);
    CHECK(got[src.size() - 1] == src[src.size() - 1]);
}

// Two streams and one command list that touches both of their resources — the shape a queue-wide wait deadlocks on.
//
// A backend that orders a stream behind a command list by parking its whole streaming queue closes a cycle here:
// list L waits for stream J2 (it touches Y), stream J1 parks the streaming queue on L (it was admitted after L), and
// J2's remaining chunks queue behind that park.
// J2 never finishes, so L never runs, so J1 never starts.
// It needs three resources and a stream that spans several batches, which is why no single-stream test reaches it.
//
// On metal the park does not hang forever: something breaks the tie after about four seconds and the two then run in
// the wrong order, which is what the copy-window check below catches — a hundredfold slowdown and stale bytes rather
// than a clean stop.
ASYNC_INVOCABLE_TEST("sg stream - two streams and a list that touches both do not deadlock",
                     (sg::context_handle const& handle))
{
    REQUIRE(handle != nullptr);
    auto& c = *handle;

    constexpr isize size = 64 * 1024;
    auto const usage = sg::buffer_usage::copy_src | sg::buffer_usage::copy_dst;
    auto x = c.persistent.create_raw_buffer(size, usage);
    auto y = c.persistent.create_raw_buffer(size, usage);
    REQUIRE(x != nullptr);
    REQUIRE(y != nullptr);

    auto const into_y = pattern(size, 37);
    auto const into_x = pattern(size, 41);

    // J2 first, in small chunks so it spans many cycles: one chunk per job per cycle is what makes it several
    // batches rather than one.
    auto j2 = c.stream.from_source_to_buffer(y, std::make_unique<chunked_source>(cc::span<byte const>(into_y), 4096));
    REQUIRE(j2.is_valid());
    j2.promote_to_async(); // the wait below is the point of the test, so it is not also a warning

    // L touches both, so it waits on J2 and stamps X with its own submission.
    auto l = c.create_command_list();
    REQUIRE(l != nullptr);
    l->copy.buffer_data_region<u32>({.src = y, .dst = y, .count = 8, .src_offset = 0, .dst_offset = 16});
    l->copy.buffer_data_region<u32>({.src = x, .dst = x, .count = 8, .src_offset = 0, .dst_offset = 16});
    c.submit_command_list(cc::move(l));

    // J1 is admitted after L, so its direct-queue dependency is L — the park that closes the cycle.
    auto j1 = c.stream.bytes_to_buffer(x, cc::make_pinned_data(into_x));
    REQUIRE(j1.is_valid());

    REQUIRE((co_await cc::async_as_result(j2.completion())).has_value());
    REQUIRE((co_await cc::async_as_result(j1.completion())).has_value());
    CHECK(j1.is_complete());
    CHECK(j2.is_complete());

    // And both landed, so nothing was skipped to break the cycle.
    auto const back_y = c.download.bytes_from_buffer(y, 0, size);
    auto const bytes_y = co_await back_y.bytes();
    CHECK(bytes_y[size - 1] == into_y[size - 1]);

    auto const back_x = c.download.bytes_from_buffer(x, 0, size);
    auto const bytes_x = co_await back_x.bytes();
    CHECK(bytes_x[size - 1] == into_x[size - 1]);

    // L copied X[0,32) over X[64,96) BEFORE J1 streamed, so J1's bytes are what is there — if the two ran in the
    // other order, that window would hold J1's own first 32 bytes instead.
    auto mismatches = 0;
    for (isize i = 64; i < 96; ++i)
        if (bytes_x[i] != into_x[i])
            ++mismatches;
    CHECK(mismatches == 0).context(cc::format("{} of 32 bytes in L's copy window differ", mismatches));
}

// The same cycle closed through async uploads instead of a command list.
//
// The upload into `a` waits for the stalled stream, and the upload into `b` may queue behind it.
// A backend that parks its streaming queue on that second upload, for the stream into `b`, parks every later stream too:
// the unrelated one, and the stalled one's own chunks once its source has them.
// On metal the GPU's watchdog breaks the tie after four seconds, so the time is what tells.
ASYNC_INVOCABLE_TEST("sg stream - a stream behind an async upload that a stalled stream holds back parks no other "
                     "stream",
                     (sg::context_handle const& handle))
{
    REQUIRE(handle != nullptr);
    auto& c = *handle;

    constexpr isize size = 2048;
    auto const usage = sg::buffer_usage::copy_src | sg::buffer_usage::copy_dst;
    auto const a = c.persistent.create_raw_buffer(size, usage);
    auto const b = c.persistent.create_raw_buffer(size, usage);
    auto const other = c.persistent.create_raw_buffer(size, usage);

    auto const stalled_bytes = pattern(size, 81);
    auto const over_a = pattern(size, 83);
    auto const over_b = pattern(size, 87);

    auto const start = cc::current_time_steady_secs();

    auto const opener = std::make_shared<gate>();
    auto stalled
        = c.stream.from_source_to_buffer(a, std::make_unique<gated_source>(cc::span<byte const>(stalled_bytes), opener));
    c.upload.bytes_to_buffer(a, cc::make_pinned_data(over_a));
    c.upload.bytes_to_buffer(b, cc::make_pinned_data(pattern(size, 85)));
    auto behind = c.stream.bytes_to_buffer(b, cc::make_pinned_data(over_b));

    auto unrelated = c.stream.bytes_to_buffer(other, cc::make_pinned_data(pattern(size, 89)));
    REQUIRE((co_await cc::async_as_result(unrelated.completion())).has_value());
    CHECK(!stalled.is_settled());

    opener->release();
    REQUIRE((co_await cc::async_as_result(stalled.completion())).has_value());
    REQUIRE((co_await cc::async_as_result(behind.completion())).has_value());

    // Each buffer holds what was issued last.
    auto const back_a = c.download.bytes_from_buffer(a, 0, size);
    auto const back_b = c.download.bytes_from_buffer(b, 0, size);
    auto const bytes_a = co_await back_a.bytes();
    auto const bytes_b = co_await back_b.bytes();
    CHECK(bytes_a[0] == over_a[0]);
    CHECK(bytes_a[size - 1] == over_a[size - 1]);
    CHECK(bytes_b[0] == over_b[0]);
    CHECK(bytes_b[size - 1] == over_b[size - 1]);

    auto const took = cc::current_time_steady_secs() - start;
    CHECK(took < 3.0).context(cc::format("the streams took {:.1f} s", took));
}

// A queue that parks on the stalled stream parks the second upload too, though it shares nothing with the first.
ASYNC_INVOCABLE_TEST("sg stream - an async upload behind a stalled stream holds back no other upload",
                     (sg::context_handle const& handle))
{
    REQUIRE(handle != nullptr);
    auto& c = *handle;

    constexpr isize size = 2048;
    auto const usage = sg::buffer_usage::copy_src | sg::buffer_usage::copy_dst;
    auto const a = c.persistent.create_raw_buffer(size, usage);
    auto const other = c.persistent.create_raw_buffer(size, usage);

    auto const stalled_bytes = pattern(size, 91);
    auto const over_a = pattern(size, 93);
    auto const into_other = pattern(size, 95);

    auto const start = cc::current_time_steady_secs();

    auto const opener = std::make_shared<gate>();
    auto stalled
        = c.stream.from_source_to_buffer(a, std::make_unique<gated_source>(cc::span<byte const>(stalled_bytes), opener));
    c.upload.bytes_to_buffer(a, cc::make_pinned_data(over_a));
    c.upload.bytes_to_buffer(other, cc::make_pinned_data(into_other));

    auto const back_other = c.download.bytes_from_buffer(other, 0, size);
    auto const bytes_other = co_await back_other.bytes();
    CHECK(count_mismatches(bytes_other, into_other) == 0);
    CHECK(!stalled.is_settled());
    auto const took = cc::current_time_steady_secs() - start;
    CHECK(took < 3.0).context(cc::format("the unrelated upload took {:.1f} s", took));

    opener->release();
    REQUIRE((co_await cc::async_as_result(stalled.completion())).has_value());
    auto const back_a = c.download.bytes_from_buffer(a, 0, size);
    auto const bytes_a = co_await back_a.bytes();
    CHECK(count_mismatches(bytes_a, over_a) == 0);
}

// What waits for a stream waits as long as its source takes.
// A GPU may end a wait of its own after some seconds and run the waiting work early, so a thorough run outlasts that.
ASYNC_INVOCABLE_TEST("sg stream - work behind a stalled stream runs after it, however long it stalls",
                     (sg::context_handle const& handle))
{
    REQUIRE(handle != nullptr);
    auto& c = *handle;
    nx::allow_warnings("waiting on an in-flight streaming transfer");
    nx::allow_warnings("a command list touches a resource a stream is still filling");

    constexpr isize size = 2048;
    auto const usage = sg::buffer_usage::copy_src | sg::buffer_usage::copy_dst;
    auto const uploaded = c.persistent.create_raw_buffer(size, usage);
    auto const read = c.persistent.create_raw_buffer(size, usage);
    auto const copied = c.persistent.create_raw_buffer(size, usage);
    auto const bytes = pattern(size, 97);
    auto const over = pattern(size, 99);

    auto const opener = std::make_shared<gate>();
    auto const stall = [&](sg::raw_buffer_handle const& buffer)
    {
        return c.stream.from_source_to_buffer(buffer,
                                              std::make_unique<gated_source>(cc::span<byte const>(bytes), opener));
    };
    auto into_uploaded = stall(uploaded);
    auto into_read = stall(read);
    auto into_copied = stall(copied);

    c.upload.bytes_to_buffer(uploaded, cc::make_pinned_data(over));
    auto const back_read = c.download.bytes_from_buffer(read, 0, size);

    // webgpu brings the rest of the stream forward at submit instead, for which the gate would have to be open.
    auto back_copied = sg::bytes_future();
    auto token = sg::submission_token::invalid;
    auto const list_waits = c.backend() != sg::backend_kind::webgpu;
    if (list_waits)
    {
        auto list = c.create_command_list();
        back_copied = list->download.bytes_from_buffer(copied, 0, size);
        token = c.submit_command_list(cc::move(list));
    }

    auto const hold_for = nx::is_thorough() ? 6.0 : 0.0;
    auto const start = cc::current_time_steady_secs();
    while (cc::current_time_steady_secs() - start < hold_for)
        if (!cc::thread_pump_all())
            cc::this_thread_yield();

    CHECK(!back_read.is_ready());
    if (list_waits)
        CHECK(!c.is_submission_complete(token));

    opener->release();
    auto const got_read = co_await back_read.bytes();
    CHECK(count_mismatches(got_read, bytes) == 0);
    auto const back_uploaded = c.download.bytes_from_buffer(uploaded, 0, size);
    auto const got_uploaded = co_await back_uploaded.bytes();
    CHECK(count_mismatches(got_uploaded, over) == 0);
    if (list_waits)
    {
        auto const got_copied = co_await back_copied.bytes();
        CHECK(count_mismatches(got_copied, bytes) == 0);
    }

    REQUIRE((co_await cc::async_as_result(into_uploaded.completion())).has_value());
    REQUIRE((co_await cc::async_as_result(into_read.completion())).has_value());
    REQUIRE((co_await cc::async_as_result(into_copied.completion())).has_value());
}

ASYNC_INVOCABLE_TEST("sg stream - cancelling a stream queued behind a stalled one releases nothing early",
                     (sg::context_handle const& handle))
{
    REQUIRE(handle != nullptr);
    auto& c = *handle;

    constexpr isize size = 2048;
    auto const buf = c.persistent.create_raw_buffer(size, sg::buffer_usage::copy_src | sg::buffer_usage::copy_dst);
    auto const bytes = pattern(size, 101);

    auto const opener = std::make_shared<gate>();
    auto stalled
        = c.stream.from_source_to_buffer(buf, std::make_unique<gated_source>(cc::span<byte const>(bytes), opener));
    {
        auto queued = c.stream.bytes_to_buffer(buf, cc::make_pinned_data(pattern(size, 103)));
        auto const completion = queued.completion();
        queued.cancel();
        (void)co_await cc::async_as_result(completion);
    }

    auto const back = c.download.bytes_from_buffer(buf, 0, size);

    // a whole actor cycle, so a readback let go too early has had its chance
    auto const other = c.persistent.create_raw_buffer(size, sg::buffer_usage::copy_dst);
    auto unrelated = c.stream.bytes_to_buffer(other, cc::make_pinned_data(bytes));
    REQUIRE((co_await cc::async_as_result(unrelated.completion())).has_value());
    CHECK(!back.is_ready());

    opener->release();
    auto const got = co_await back.bytes();
    CHECK(count_mismatches(got, bytes) == 0);
    REQUIRE((co_await cc::async_as_result(stalled.completion())).has_value());
}

ASYNC_INVOCABLE_TEST("sg stream - promote_to_async makes a later writer wait on a download",
                     (sg::context_handle const& handle))
{
    REQUIRE(handle != nullptr);
    auto& c = *handle;

    auto const seeded = pattern(4096, 71);
    auto buf = c.persistent.create_raw_buffer(4096, sg::buffer_usage::copy_src | sg::buffer_usage::copy_dst);
    REQUIRE(buf != nullptr);

    auto up = c.create_command_list();
    REQUIRE(up != nullptr);
    up->upload.bytes_to_buffer(buf, cc::span<byte const>(seeded));
    c.submit_command_list(cc::move(up));

    auto stream = c.stream.bytes_from_buffer(buf, 0, 4096);
    REQUIRE(stream.is_valid());

    // The mirror of the upload case, with the direction flipped: promotion makes a list that WRITES the source wait
    // for the read, so overwriting it immediately afterwards cannot race the readback.
    // Without the hook installed this call flips a flag and does nothing, and the overwrite below is a data race the
    // test would only lose intermittently — which is exactly why it is pinned here.
    stream.promote_to_async();

    auto const overwrite = pattern(4096, 99);
    auto over = c.create_command_list();
    REQUIRE(over != nullptr);
    over->upload.bytes_to_buffer(buf, cc::span<byte const>(overwrite));
    c.submit_command_list(cc::move(over));

    REQUIRE((co_await cc::async_as_result(stream.completion())).has_value());
    auto const got = stream.future().try_get_bytes();
    REQUIRE(got.has_value());

    // The read saw the seeded bytes, not the overwrite that was submitted after the promotion.
    CHECK(got.value()[0] == seeded[0]);
    CHECK(got.value()[4095] == seeded[4095]);
}
