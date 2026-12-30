#include "metal-test-common.hh"

#include <clean-core/common/time.hh>
#include <clean-core/thread/async_coroutine.hh>
#include <nexus/async-test.hh>
#include <nexus/test.hh>
#include <shaped-graphics/all.hh>

// What the tier-1 query test cannot reach: what metal's timestamp path is built on.
// The round trip itself is backend-agnostic and lives in tests/query/query-test.cc.

namespace mtl = sg::backend::metal;
using namespace cc::primitive_defines;

ASYNC_TEST("sg metal - the seconds between two timestamps are the wall clock's")
{
    auto const ctx = mtl::test::make_context();
    if (ctx == nullptr)
        SKIP("no metal 4 device on this host");
    if (!ctx->queries().supports_timestamps())
        SKIP("this metal device hands out no counter heap");

    auto const stamp = [&]
    {
        auto cmd = ctx->create_command_list();
        auto const t = cmd->query.record_gpu_timestamp();
        ctx->submit_command_list(cc::move(cmd));
        return t;
    };

    // Each timestamp is taken between its submission and its landing, which bounds the time between the two from both sides.
    auto const first_submitted = cc::current_time_steady_secs();
    auto const first = stamp();
    (void)co_await first.ticks();
    auto const first_landed = cc::current_time_steady_secs();

    // A measured interval rather than a pause: long enough that a wrong unit leaves the bounds.
    while (cc::current_time_steady_secs() - first_landed < 0.005)
    {
    }

    auto const second_submitted = cc::current_time_steady_secs();
    auto const second = stamp();
    (void)co_await second.ticks();
    auto const second_landed = cc::current_time_steady_secs();

    REQUIRE(first.try_get_seconds().has_value());
    REQUIRE(second.try_get_seconds().has_value());
    auto const between = second.try_get_seconds().value() - first.try_get_seconds().value();
    CHECK(between > 0.99 * (second_submitted - first_landed));
    CHECK(between < 1.01 * (second_landed - first_submitted));
}

ASYNC_TEST("sg metal - no timestamp is lost while another list's range goes back")
{
    auto const ctx = mtl::test::make_context();
    if (ctx == nullptr)
        SKIP("no metal 4 device on this host");
    auto& queries = ctx->queries();
    if (!queries.supports_timestamps())
        SKIP("this metal device hands out no counter heap");

    // Lists share a heap, so one's range goes back while the GPU stamps another's.
    // Writing to a heap in use from the CPU, its other ranges included, loses the stamp being taken, which then reads 0.
    auto const buffer = ctx->persistent.create_buffer<u32>(1 << 20, sg::buffer_usage::copy_dst);
    auto lost = 0;
    auto backward = 0;
    for (auto i = 0; i < 200; ++i)
    {
        auto cmd = ctx->create_command_list();
        auto stamps = cc::vector<sg::gpu_timestamp>();
        for (auto k = 0; k < 3; ++k)
        {
            stamps.push_back(cmd->query.record_gpu_timestamp());
            cmd->copy.fill_buffer({.dst = buffer.raw(), .value = 0u});
        }
        ctx->submit_command_list(cc::move(cmd));
        while (!stamps.back().is_ready())
        {
            auto lease = queries.acquire_lease();
            CC_ASSERT(lease != nullptr, "the list's own range came from the same heap");
            lease->next_slot = 1;
            queries.release_lease(cc::move(lease));
        }
        ctx->advance_epoch();

        auto last = u64(0);
        for (auto const& t : stamps)
        {
            auto const tick = t.try_get_ticks().value_or(0);
            lost += tick == 0 ? 1 : 0;
            backward += tick < last ? 1 : 0;
            last = tick;
        }
    }
    CHECK(lost == 0);
    CHECK(backward == 0);
    co_await ctx->idle_completion();
}

TEST("sg metal - a counter heap range goes back to the free list and comes out unused")
{
    auto const ctx = mtl::test::make_context();
    if (ctx == nullptr)
        SKIP("no metal 4 device on this host");

    // Ranges are pooled, so the next list's slots and future must not be the last one's.
    auto& queries = ctx->queries();
    if (!queries.supports_timestamps())
        SKIP("this metal device hands out no counter heap");

    auto lease = queries.acquire_lease();
    REQUIRE(lease != nullptr);
    auto* const heap = lease->heap;
    auto const first = lease->first_slot;
    lease->next_slot = 3;

    queries.release_lease(cc::move(lease));

    auto again = queries.acquire_lease();
    REQUIRE(again != nullptr);
    CHECK(again->heap == heap); // pooled rather than remade
    CHECK(again->first_slot == first);
    CHECK(again->next_slot == 0);             // bump allocator reset
    CHECK(!again->shared_future->is_valid()); // and a fresh future, so the previous leaseholder's handles keep theirs
    queries.release_lease(cc::move(again));
}

TEST("sg metal - one counter heap serves many lists at once, in disjoint ranges")
{
    auto const ctx = mtl::test::make_context();
    if (ctx == nullptr)
        SKIP("no metal 4 device on this host");
    auto& queries = ctx->queries();
    if (!queries.supports_timestamps())
        SKIP("this metal device hands out no counter heap");

    // Metal grants a process 32 counter heaps whatever their size, measured on an M4 on 2026-11-10.
    // So a heap is shared: as many lists as it has ranges hold one at once, and only the next makes a second heap.
    auto constexpr ranges = mtl::metal_query_system::SlotsPerHeap / mtl::metal_query_system::SlotsPerLease;
    auto leases = cc::vector<cc::unique_ptr<mtl::metal_counter_heap_lease>>();
    for (auto i = 0; i < ranges; ++i)
    {
        leases.push_back(queries.acquire_lease());
        REQUIRE(leases.back() != nullptr);
        CHECK(leases.back()->heap == leases[0]->heap);
        CHECK(leases.back()->first_slot == i * mtl::metal_query_system::SlotsPerLease);
    }
    leases.push_back(queries.acquire_lease());
    REQUIRE(leases.back() != nullptr);
    CHECK(leases.back()->heap != leases[0]->heap);

    for (auto& lease : leases)
        queries.release_lease(cc::move(lease));
}
