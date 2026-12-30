#include <nexus/test.hh>
#include <shaped-graphics/barrier/resource_access.hh>
#include <shaped-graphics/barrier/resource_access_state.hh>

// Pure, backend-free unit tests for the three-timeline access-state machine.
// These pin the freebie / hazard logic — what makes barriers minimal — without needing a GPU.
// Buffers, so layout stays `general`, but for the one test that says otherwise.

using sg::access_flag;
using sg::pipeline_stage_flag;

namespace
{
constexpr auto compute = pipeline_stage_flag::compute;
constexpr auto copy = pipeline_stage_flag::copy;
constexpr auto fragment = pipeline_stage_flag::fragment;

constexpr auto shader_write = access_flag::shader_write;
constexpr auto shader_read = access_flag::shader_read;
constexpr auto copy_read = access_flag::copy_read;
constexpr auto copy_write = access_flag::copy_write;
} // namespace

TEST("sg access_state - is_unordered_write predicate")
{
    CHECK(sg::is_unordered_write(shader_write));
    CHECK(sg::is_unordered_write(copy_write));
    CHECK(!sg::is_unordered_write(shader_read));
    CHECK(!sg::is_unordered_write(copy_read));
    CHECK(!sg::is_unordered_write(access_flag::color_write)); // ROP-ordered, not an unordered write
}

TEST("sg access_state - first write is a freebie")
{
    sg::resource_access_state s;
    s.declare(compute, shader_write);
    CHECK(s.has_pending_declares());

    auto const b = s.flush();
    CHECK(!b.needed); // nothing in flight -> no barrier
    CHECK(!s.has_pending_declares());
    CHECK(s.has_inflight_writes());
}

TEST("sg access_state - a first access that both reads and writes is spelled out")
{
    // A copy whose source and destination are the same buffer.
    // The freebie above rests on the backend inferring the access at first use, and it can only infer one:
    // D3D12 promotes the buffer to COPY_DEST and then rejects the source read.
    sg::resource_access_state s;
    s.declare(copy, copy_read | copy_write);

    auto const b = s.flush();
    REQUIRE(b.needed);
    CHECK(b.dst_access.has_all(copy_read | copy_write));
    CHECK(b.dst_stages.has_all(copy));
    CHECK(!!b.src_access.is_empty()); // nothing was in flight, so there is nothing to wait for
}

TEST("sg access_state - a first read and write through one writable view is still a freebie")
{
    // A shader loading and storing the same `mut` buffer: one UAV access to the API, which it infers like any other.
    // Spelling it out would name SYNC_NONE after the entry barrier already touched the resource, which D3D12 rejects.
    sg::resource_access_state s;
    s.declare(compute, access_flag::storage_read | shader_write);
    CHECK(!s.flush().needed);
}

TEST("sg access_state - storage reads do not order against each other, and a write orders after them")
{
    sg::resource_access_state s;
    s.declare(compute, access_flag::storage_read);
    CHECK(!s.flush().needed);
    s.declare(compute, access_flag::storage_read);
    CHECK(!s.flush().needed);

    s.declare(compute, shader_write);
    auto const b = s.flush();
    REQUIRE(b.needed);
    CHECK(b.src_access.has(access_flag::storage_read));
}

TEST("sg access_state - read after write emits a RAW barrier")
{
    sg::resource_access_state s;
    s.declare(compute, shader_write);
    (void)s.flush();

    s.declare(copy, copy_read);
    auto const b = s.flush();
    REQUIRE(b.needed);
    CHECK(b.src_access.has_all(shader_write));
    CHECK(b.dst_access.has_all(copy_read));
    CHECK(b.src_stages.has_all(compute));
    CHECK(b.dst_stages.has_all(copy));
}

TEST("sg access_state - read after read is free, new stage syncs only the delta")
{
    sg::resource_access_state s;
    s.declare(compute, shader_write);
    (void)s.flush();

    s.declare(copy, copy_read);
    REQUIRE(s.flush().needed); // RAW

    // Same read again: already barriered -> no barrier.
    s.declare(copy, copy_read);
    CHECK(!s.flush().needed);

    // A new reader stage: only the delta needs syncing (still against the last write).
    s.declare(fragment, shader_read);
    auto const b = s.flush();
    REQUIRE(b.needed);
    CHECK(b.dst_stages.has_all(fragment));
    CHECK(!b.dst_stages.has_all(copy)); // copy read was already barriered
    CHECK(b.src_access.has_all(shader_write));
}

TEST("sg access_state - a new access at a stage already barriered names that stage")
{
    // Written, read through the writable view, then read through a readonly view, all in compute:
    // the last read's stage was barriered, its access was not, and a barrier with no stage after it forbids the read.
    sg::resource_access_state s;
    s.declare(compute, shader_write);
    (void)s.flush();

    s.declare(compute, access_flag::storage_read);
    REQUIRE(s.flush().needed);

    s.declare(compute, shader_read);
    auto const b = s.flush();
    REQUIRE(b.needed);
    CHECK(b.dst_stages.has_all(compute));
    CHECK(b.dst_access.has_all(shader_read));

    // A new stage reading with an access already barriered names that access.
    s.declare(fragment, shader_read);
    auto const c = s.flush();
    REQUIRE(c.needed);
    CHECK(c.dst_stages.has_all(fragment));
    CHECK(c.dst_access.has_all(shader_read));
}

TEST("sg access_state - a read in the layout a transition was made for needs no second barrier")
{
    // The one test here with layouts: a transition counts as a write, and the read it carried must not be lost with it.
    sg::resource_access_state s;
    s.begin_entry(sg::texture_layout::copy_dst);
    s.declare(copy, copy_write, sg::texture_layout::copy_dst);
    (void)s.flush();

    s.declare(fragment, shader_read, sg::texture_layout::shader_texture);
    auto const transition = s.flush();
    REQUIRE(transition.needed);
    CHECK(transition.dst_layout == sg::texture_layout::shader_texture);

    // The same read again, as a draw after the one that moved it: already synced.
    s.declare(fragment, shader_read, sg::texture_layout::shader_texture);
    CHECK(!s.flush().needed);

    // A read at a stage the transition did not reach still waits on it.
    s.declare(compute, shader_read, sg::texture_layout::shader_texture);
    auto const later = s.flush();
    REQUIRE(later.needed);
    CHECK(later.dst_stages.has_all(compute));
}

TEST("sg access_state - write after write serializes")
{
    sg::resource_access_state s;
    s.declare(compute, shader_write);
    (void)s.flush();

    s.declare(compute, shader_write);
    auto const b = s.flush();
    REQUIRE(b.needed);
    CHECK(b.src_access.has_all(shader_write));
    CHECK(b.dst_access.has_all(shader_write));
}

TEST("sg access_state - write after read serializes (WAR)")
{
    sg::resource_access_state s;
    s.declare(fragment, shader_read);
    CHECK(!s.flush().needed); // read with no writer in flight is free

    s.declare(compute, shader_write);
    auto const b = s.flush();
    REQUIRE(b.needed);
    CHECK(b.src_access.has_all(shader_read));
    CHECK(b.dst_access.has_all(shader_write));
}

TEST("sg access_state - a read after an op that read and wrote waits on that write")
{
    // One op reading and writing a resource through two bindings declares the two halves apart, so the read lands in the read bucket.
    // That read was synced against the write before the op, never against the op's own write: marking it barriered let
    // the next pure read through with no barrier, and it raced the write it reads.
    sg::resource_access_state s;
    s.declare(compute, shader_write);
    (void)s.flush();

    s.declare(compute, access_flag::storage_read);
    s.declare(compute, shader_write);
    REQUIRE(s.flush().needed); // WAW

    s.declare(compute, access_flag::storage_read);
    auto const b = s.flush();
    REQUIRE(b.needed);
    CHECK(b.src_access.has(shader_write));
    CHECK(b.dst_access.has(access_flag::storage_read));
}

TEST("sg access_state - reset_keep_layout clears timelines")
{
    sg::resource_access_state s;
    s.declare(compute, shader_write);
    (void)s.flush();
    CHECK(s.has_inflight_writes());

    s.reset_keep_layout();
    CHECK(!s.has_inflight_writes());
    CHECK(!s.has_any_inflight_access());
    CHECK(s.curr_layout == sg::texture_layout::general);
}

TEST("sg access_state - appends order against no other append, and against everything else as a write")
{
    constexpr auto append = access_flag::shader_append;
    sg::resource_access_state s;
    s.declare(compute, append);
    CHECK(!s.flush().needed); // the first write takes ownership
    s.declare(compute, append);
    CHECK(!s.flush().needed); // a second dispatch's records need no barrier against the first's
    s.declare(fragment, append);
    CHECK(!s.flush().needed);

    // what reads the records back waits for every append in flight
    s.declare(copy, copy_read);
    auto const read_back = s.flush();
    REQUIRE(read_back.needed);
    CHECK(read_back.src_access.has(append));
    CHECK(read_back.src_stages.has(compute));
    CHECK(read_back.src_stages.has(fragment));

    // and an append after the reset waits for it
    s.declare(copy, copy_write);
    CHECK(s.flush().needed);
    s.declare(compute, append);
    CHECK(s.flush().needed);
}

TEST("sg access_state - an append after an ordinary write still waits for it")
{
    sg::resource_access_state s;
    s.declare(compute, shader_write);
    (void)s.flush();
    s.declare(compute, access_flag::shader_append);
    CHECK(s.flush().needed);
}
