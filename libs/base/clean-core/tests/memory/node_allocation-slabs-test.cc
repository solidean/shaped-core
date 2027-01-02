#include "node_allocation-test-types.hh"

#include <clean-core/container/vector.hh>
#include <clean-core/memory/node_allocation.hh>
#include <clean-core/thread/native_thread.hh>
#include <nexus/test.hh>


// Slab-lifecycle tests for the frontend split.
// These use a *private* node_allocator bound to the real default resource — a fresh slab_info, isolated from the process-wide default_node_allocator() other tests share.
// So they observe the real, shipped refill/ring/drain code from a clean slate.
// Slab lifecycle is asserted via distinct slab base addresses (node_slab_base_for_ptr): a new base means a new slab.

using namespace cc::primitive_defines;

namespace
{
// records `base` if not already present; returns true iff it was newly inserted
bool track_base(cc::vector<byte*>& seen, byte* base)
{
    for (auto* b : seen)
        if (b == base)
            return false;
    seen.push_back(base);
    return true;
}

template <class T>
byte* base_of(cc::node_allocation<T> const& n)
{
    return cc::node_slab_base_for_ptr(reinterpret_cast<byte*>(n.ptr), cc::node_class_index_for<T>());
}

// usable (non-metadata-blocked) slots per slab for T's class
template <class T>
int usable_slots()
{
    return cc::popcount(cc::node_seed_local_freemaps[isize(cc::node_class_index_for<T>())]);
}

// number of slabs currently in an allocator's ring for a class (walks the public slab_base ring)
int ring_len(cc::node_allocator& alloc, cc::node_class_index idx)
{
    byte* const head = alloc.slabs().slab_base[isize(idx)];
    if (head == nullptr)
        return 0;
    int n = 0;
    byte* cur = head;
    do
    {
        ++n;
        cur = cc::node_slab_next_for_base(cur);
    } while (cur != head);
    return n;
}
} // namespace

TEST("node_allocation - private allocator functional churn (both frontends)")
{
    cc::node_allocator alloc(cc::default_node_memory_resource);

    // churn a live set that spans several slabs; every value must round-trip through alloc+free cycles
    constexpr int live = 130;
    cc::vector<cc::node_allocation<T8B>> nodes;
    for (int i = 0; i < live; ++i)
        nodes.push_back({});

    for (int iter = 0; iter < 5000; ++iter)
    {
        int const i = iter % live;
        nodes[i] = cc::node_allocation<T8B>::create_from(alloc, u64(iter)); // frees the old slot i, then reallocs
        CHECK(nodes[i].is_valid());
        CHECK(nodes[i].ptr->value == u64(iter));
    }

    for (int i = 0; i < live; ++i)
        CHECK(nodes[i].is_valid());
}

TEST("node_allocation - bounded slab growth under churn (leak fix)")
{
    cc::node_allocator alloc(cc::default_node_memory_resource);
    auto const idx = cc::node_class_index_for<T8B>();
    int const usable = usable_slots<T8B>();

    // keep a live set spanning ~4 slabs and churn hard while counting distinct slabs ever touched.
    // the retaining ring keeps a handful of slabs and reuses them forever; the old leaky refill dropped
    // previous slabs and allocated a fresh one roughly every `usable` iterations -> hundreds of slabs.
    int const live = usable * 3 + 5;
    cc::vector<cc::node_allocation<T8B>> nodes;
    for (int i = 0; i < live; ++i)
        nodes.push_back({});
    cc::vector<byte*> seen;

    for (int iter = 0; iter < 20000; ++iter)
    {
        int const i = iter % live;
        nodes[i] = cc::node_allocation<T8B>::create_from(alloc, u64(iter));
        track_base(seen, cc::node_slab_base_for_ptr(reinterpret_cast<byte*>(nodes[i].ptr), idx));
    }

    CHECK(seen.size() <= 8);
}

TEST("node_allocation - multi-slab ring reuse")
{
    cc::node_allocator alloc(cc::default_node_memory_resource);
    int const usable = usable_slots<T8B>();

    // fill exactly 3 slabs; the head (3rd slab) ends up full
    cc::vector<cc::node_allocation<T8B>> nodes;
    for (int i = 0; i < usable * 3; ++i)
        nodes.push_back(cc::node_allocation<T8B>::create_from(alloc, u64(i)));

    cc::vector<byte*> seen;
    for (auto const& n : nodes)
        track_base(seen, base_of(n));
    REQUIRE(seen.size() == 3);

    // free every slot of the first (non-head) slab back into it, on the owner thread
    byte* const slab1 = base_of(nodes[0]);
    for (int i = 0; i < usable; ++i)
        nodes[i] = {};

    // the head is full, so the next `usable` allocations must walk the ring and reuse slab 1's freed slots
    for (int i = 0; i < usable; ++i)
    {
        auto n = cc::node_allocation<T8B>::create_from(alloc, u64(1000 + i));
        CHECK(base_of(n) == slab1); // reused slab 1, no new slab
    }
}

TEST("node_allocation - an owner free into a full slab is reused at the next exhaustion")
{
    cc::node_allocator alloc(cc::default_node_memory_resource);
    auto const idx = cc::node_class_index_for<T8B>();
    int const usable = usable_slots<T8B>();

    // a bulk phase: every slab full, the head included
    constexpr int slabs = 40;
    cc::vector<cc::node_allocation<T8B>> nodes;
    for (int i = 0; i < usable * slabs; ++i)
        nodes.push_back(cc::node_allocation<T8B>::create_from(alloc, u64(i)));
    REQUIRE(ring_len(alloc, idx) == slabs);

    // one owner free in the oldest slab lists it, so the very next allocation takes the slot instead of a new slab
    auto* const freed = nodes[0].ptr;
    nodes[0] = {};
    nodes[0] = cc::node_allocation<T8B>::create_from(alloc, u64(0));
    CHECK(nodes[0].ptr == freed);
    CHECK(ring_len(alloc, idx) == slabs);
}

#if CC_HAS_THREADS
TEST("node_allocation - a remote free into a full slab is reused within one lap")
{
    cc::node_allocator alloc(cc::default_node_memory_resource);
    auto const idx = cc::node_class_index_for<T8B>();
    int const usable = usable_slots<T8B>();

    constexpr int slabs = 40;
    cc::vector<cc::node_allocation<T8B>> nodes;
    for (int i = 0; i < usable * slabs; ++i)
        nodes.push_back(cc::node_allocation<T8B>::create_from(alloc, u64(i)));
    REQUIRE(ring_len(alloc, idx) == slabs);

    // one free in the oldest slab, from another thread: it lands in remote, which only the walk's hand finds
    auto* const freed = nodes[0].ptr;
    cc::native_thread::start([&nodes] { nodes[0] = {}; }).join();

    // a walk visits 8 slabs and leaves the hand there, so a lap takes slabs / 8 exhaustions plus the one in progress.
    // each exhaustion that finds nothing adds one slab: that is the memory a remote free can cost while it waits.
    int const lap_exhaustions = slabs / 8 + 2;
    bool reused = false;
    for (int i = 0; i < lap_exhaustions * usable && !reused; ++i)
    {
        nodes.push_back(cc::node_allocation<T8B>::create_from(alloc, u64(i)));
        reused = nodes.back().ptr == freed;
    }
    CHECK(reused);
    CHECK(ring_len(alloc, idx) <= slabs + lap_exhaustions);
}
#endif

TEST("node_allocation - slab trim returns surplus fully-free slabs to backing")
{
    cc::node_allocator alloc(cc::default_node_memory_resource);
    auto const idx = cc::node_class_index_for<T8B>();
    int const usable = usable_slots<T8B>();

    // inflate to a high watermark (~6 slabs), then free everything so all those slabs become fully free.
    {
        cc::vector<cc::node_allocation<T8B>> peak;
        for (int i = 0; i < usable * 6; ++i)
            peak.push_back(cc::node_allocation<T8B>::create_from(alloc, u64(i)));
    }
    int const peak_ring = ring_len(alloc, idx);
    REQUIRE(peak_ring >= 6);

    // churn with small bursts that each spill just past one slab.
    // this drives the cold path enough for the gated trim sweep to run and hand the surplus fully-free slabs back to the backing resource.
    for (int round = 0; round < 1000; ++round)
    {
        cc::vector<cc::node_allocation<T8B>> burst;
        for (int i = 0; i < usable + 5; ++i)
            burst.push_back(cc::node_allocation<T8B>::create_from(alloc, u64(round * 100000 + i)));
        for (auto const& n : burst)
            CHECK(n.is_valid());
    }

    // the ring shrank back toward the live working set (a burst needs ~2 slabs) instead of staying at the peak
    int const trimmed_ring = ring_len(alloc, idx);
    CHECK(trimmed_ring < peak_ring);
    CHECK(trimmed_ring <= 3);
}

TEST("node_allocation - a trim gives back every slab without a node however many there are, and what lives stays")
{
    cc::node_allocator alloc(cc::default_node_memory_resource);
    auto const idx = cc::node_class_index_for<T8B>();
    int const usable = usable_slots<T8B>();

    auto peak = cc::vector<cc::node_allocation<T8B>>();
    for (int i = 0; i < usable * 200; ++i)
        peak.push_back(cc::node_allocation<T8B>::create_from(alloc, u64(i)));
    REQUIRE(ring_len(alloc, idx) == 200);
    auto const is_kept = [&](int i) { return i % (usable * 50) == 7; };
    auto kept = cc::vector<cc::node_allocation<T8B>>();
    for (int i = 0; i < int(peak.size()); ++i)
        if (is_kept(i))
            kept.push_back(cc::move(peak[i]));
    REQUIRE(kept.size() == 4);

    SECTION("freed by the thread that made them")
    {
        peak.clear();
    }
#if CC_HAS_THREADS
    SECTION("freed by another")
    {
        cc::native_thread::start([&peak] { peak.clear(); }).join();
    }
#endif
    alloc.trim();
    CHECK(ring_len(alloc, idx) == 5); // one of them is the spare
    for (int i = 0; i < int(kept.size()); ++i)
        CHECK(kept[i].ptr->value == u64(i * usable * 50 + 7));
    // what has room is found again before a slab is made
    for (int i = 0; i < usable * 5 - 4; ++i)
        kept.push_back(cc::node_allocation<T8B>::create_from(alloc, u64(i)));
    CHECK(ring_len(alloc, idx) == 5);
}

TEST("node_allocation - the slabs of a large phase go back as its thread allocates on")
{
    cc::node_allocator alloc(cc::default_node_memory_resource);
    auto const idx = cc::node_class_index_for<T8B>();
    int const usable = usable_slots<T8B>();
    {
        cc::vector<cc::node_allocation<T8B>> peak;
        for (int i = 0; i < usable * 500; ++i)
            peak.push_back(cc::node_allocation<T8B>::create_from(alloc, u64(i)));
    }
    REQUIRE(ring_len(alloc, idx) == 500);
    for (int round = 0; round < 1000; ++round)
    {
        cc::vector<cc::node_allocation<T8B>> burst;
        for (int i = 0; i < usable + 5; ++i)
            burst.push_back(cc::node_allocation<T8B>::create_from(alloc, u64(i)));
    }
    CHECK(ring_len(alloc, idx) <= 3);
}

#if CC_HAS_THREADS
TEST("node_allocation - remote drain reclaims cross-thread frees")
{
    cc::node_allocator alloc(cc::default_node_memory_resource);

    constexpr int batch = 200;
    cc::vector<cc::node_allocation<T8B>> nodes;
    for (int i = 0; i < batch; ++i)
        nodes.push_back(cc::node_allocation<T8B>::create_from(alloc, u64(i)));

    cc::vector<byte*> seen;
    for (auto const& n : nodes)
        track_base(seen, base_of(n));

    // free the whole batch on ANOTHER thread -> each free routes into its slab's remote bitmap
    cc::native_thread::start([&nodes] { nodes.clear(); }).join();

    // owner reallocates the same batch: local is empty everywhere, so the cold path must drain the remote
    // bitmaps to reclaim the slots -- otherwise it would allocate brand-new slabs (new bases).
    for (int i = 0; i < batch; ++i)
    {
        auto n = cc::node_allocation<T8B>::create_from(alloc, u64(1000 + i));
        CHECK(n.ptr->value == u64(1000 + i));
        CHECK(track_base(seen, base_of(n)) == false); // base already seen -> no new slab, drain worked
    }
}

TEST("node_allocation - cross-thread free then reuse (basic)")
{
    cc::node_allocator alloc(cc::default_node_memory_resource);

    auto a = cc::node_allocation<T8B>::create_from(alloc, u64(11));
    auto b = cc::node_allocation<T16B>::create_from(alloc, u64(22));
    auto c = cc::node_allocation<T64B>::create_from(alloc, u64(33));
    CHECK(a.ptr->value == 11);
    CHECK(b.ptr->a == 22);
    CHECK(c.ptr->data[0] == 33);

    // free all three on another thread (remote path: differing owner token)
    cc::native_thread::start(
        [&]
        {
            a.reset();
            b.reset();
            c.reset();
        })
        .join();
    CHECK(!a.is_valid());
    CHECK(!b.is_valid());
    CHECK(!c.is_valid());

    // owner reallocates the same classes and they work
    auto a2 = cc::node_allocation<T8B>::create_from(alloc, u64(44));
    auto b2 = cc::node_allocation<T16B>::create_from(alloc, u64(55));
    CHECK(a2.ptr->value == 44);
    CHECK(b2.ptr->a == 55);
}

// The next two tests read cc::impl::node_orphan_slab_count(), and the orphan bins are process-global rather than per-resource.
// So ANY concurrently exiting thread that owned slabs moves the number, not just another reader — which is why this is a barrier and not a tag.
//
// **`exclusive()` serializes tests, and that is not the same as owning the bins.**
// The binary's own threads keep running under the barrier, and every refill they make pops an orphan
// (`pop_orphan` in node_allocation.cc), so the count drifts DOWN under a test as readily as a stray thread exit
// moves it up.
// An equality against a snapshot is therefore not a claim either test can make — it failed as `18 == 20` on the
// threaded wasm build, where the count fell because unrelated orphans were adopted mid-test.
// What each test asserts instead is the regression it exists to catch, with the slab's identity carrying the rest.

/// The slabs the worker below fills, and the number the bin would grow by if their reclamation regressed.
constexpr int k_worker_slabs = 3;

TEST("node_allocation - thread-exit reclaims fully-free slabs to backing", exclusive())
{
    auto const before = cc::impl::node_orphan_slab_count();

    // a thread allocates a multi-slab batch, frees it ALL on itself, then exits.
    // every slab is fully free at the allocator's teardown, so all of them go back to the backing resource and NOTHING is orphaned.
    cc::native_thread::start(
        []
        {
            cc::node_allocator worker(cc::default_node_memory_resource);
            cc::vector<cc::node_allocation<T8B>> nodes;
            for (int i = 0; i < usable_slots<T8B>() * k_worker_slabs; ++i)
                nodes.push_back(cc::node_allocation<T8B>::create_from(worker, u64(i)));
            nodes.clear(); // free everything on the owner thread before `worker` is destroyed
        })
        .join();

    // Orphaning a fully-free slab is a uniform path, so the regression orphans all `k_worker_slabs` at once rather
    // than one of them — which is what this rules out while leaving room for the bin's unrelated traffic.
    CHECK(cc::impl::node_orphan_slab_count() < before + k_worker_slabs);
}

TEST("node_allocation - abandoned slab is adopted by a later thread", exclusive())
{
    int const usable = usable_slots<T8B>();

    // producer thread fills exactly one slab, hands every (live) node to a shared vector, then exits.
    // its slab still holds live nodes -> not fully free -> orphaned to the global bin on teardown.
    cc::vector<cc::node_allocation<T8B>> shared;
    byte* producer_base = nullptr;
    cc::native_thread::start(
        [&]
        {
            cc::node_allocator producer(cc::default_node_memory_resource);
            for (int i = 0; i < usable; ++i)
                shared.push_back(cc::node_allocation<T8B>::create_from(producer, u64(i)));
            producer_base = base_of(shared[0]);
        })
        .join();

    // the handed-off nodes are still valid after the producer thread is gone, and all in the one slab
    for (int i = 0; i < usable; ++i)
    {
        CHECK(base_of(shared[i]) == producer_base);
        CHECK(shared[i].ptr->value == u64(i));
    }
    // The bin's own count says nothing here — see the note above the previous test — so what stands for "orphaned
    // rather than returned to backing" is the slab itself: its nodes are still live and still readable above, which
    // a slab handed back to the backing resource would not guarantee.

    // free the whole batch on the consumer (main) thread -> routes to the orphaned slab's remote bitmap
    // (the owner token is the dead producer's, never this thread's)
    for (auto& n : shared)
        n = {};

    // a fresh consumer allocator refills: it must ADOPT the orphan (draining its remote frees) and reuse
    // the producer's slab rather than mallocing a new one.
    cc::node_allocator consumer(cc::default_node_memory_resource);
    cc::vector<cc::node_allocation<T8B>> consumer_nodes;
    for (int i = 0; i < usable; ++i)
    {
        consumer_nodes.push_back(cc::node_allocation<T8B>::create_from(consumer, u64(7000 + i)));
        CHECK(base_of(consumer_nodes.back()) == producer_base); // adopted slab, no new slab
    }
    for (int i = 0; i < usable; ++i)
        CHECK(consumer_nodes[i].ptr->value == u64(7000 + i));

    // **Adoption is proven by the base, not by the count.** Every allocation above came from `producer_base`, so the
    // consumer's refill took the producer's slab out of the orphan bin rather than mallocing a fresh one — which is
    // the whole property, and the one claim the process-global bin cannot invalidate.
    CHECK(base_of(consumer_nodes[0]) == producer_base);
}
#endif

#if CC_HAS_THREADS
namespace
{
// constructed on its thread before that thread's first allocation, so destroyed after the thread's allocator
struct late_free_holder
{
    cc::node_allocation<T8B> node;
};

// outlives the thread, so the slab it shares with the holder's node stays orphaned instead of going back to backing
cc::node_allocation<T8B> s_orphan_keeper;
} // namespace

TEST("node_allocation - a free after its thread's allocator is gone routes to remote", exclusive())
{
    auto const idx = cc::node_class_index_for<T8B>();
    byte* base = nullptr;
    u64 late_bit = 0;
    bool same_slab = false;

    cc::native_thread::start(
        [&]
        {
            thread_local late_free_holder holder;
            holder.node = cc::node_allocation<T8B>::create_from(cc::default_node_allocator(), u64(1));
            s_orphan_keeper = cc::node_allocation<T8B>::create_from(cc::default_node_allocator(), u64(2));
            base = base_of(holder.node);
            same_slab = base_of(s_orphan_keeper) == base;
            late_bit = u64(1) << cc::node_slot_index_for_ptr(reinterpret_cast<byte*>(holder.node.ptr), base, idx);
        })
        .join();
    REQUIRE(same_slab);

    // the allocator orphaned the slab under a stamp no thread holds, so the holder's later free took the remote path.
    // a plain write to local there would have raced whichever thread adopts the slab.
    CHECK(*cc::node_slab_owner_for_base(base) == cc::node_orphan_owner);
    CHECK((*cc::node_slab_remote_for_base(base, idx) & late_bit) != 0);

    s_orphan_keeper = {};
}
#endif
