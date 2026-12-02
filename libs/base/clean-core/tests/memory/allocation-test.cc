#include <clean-core/common/utility.hh>
#include <clean-core/container/span.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/memory/allocation.hh>
#include <clean-core/platform/process_metrics.hh>
#include <clean-core/thread/atomic.hh>
#include <nexus/test.hh>

#include <vector>

using namespace cc::primitive_defines;

namespace
{
// Instrumented type that tracks construction and destruction
struct Tracked
{
    int value = 0;
    static inline thread_local int default_ctor_count = 0;
    static inline thread_local int copy_ctor_count = 0;
    static inline thread_local int move_ctor_count = 0;
    static inline thread_local int dtor_count = 0;
    static inline thread_local std::vector<int>* destruction_order = nullptr;

    static void reset_counters()
    {
        default_ctor_count = 0;
        copy_ctor_count = 0;
        move_ctor_count = 0;
        dtor_count = 0;
        destruction_order = nullptr;
    }

    Tracked() { ++default_ctor_count; }

    explicit Tracked(int v) : value(v) { ++default_ctor_count; }

    Tracked(Tracked const& rhs) : value(rhs.value) { ++copy_ctor_count; }

    Tracked(Tracked&& rhs) noexcept : value(rhs.value) { ++move_ctor_count; }

    Tracked& operator=(Tracked const& rhs) = default;

    Tracked& operator=(Tracked&& rhs) noexcept
    {
        value = rhs.value;
        return *this;
    }

    ~Tracked()
    {
        ++dtor_count;
        if (destruction_order)
            destruction_order->push_back(value);
    }
};
} // namespace

TEST("allocation - default construction")
{
    cc::allocation<int> alloc;

    CHECK(alloc.obj_start == nullptr);
    CHECK(alloc.obj_end == nullptr);
    CHECK(alloc.alloc_start == nullptr);
    CHECK(alloc.alloc_end == nullptr);
    CHECK(alloc.alignment == 0);
    CHECK(alloc.custom_resource == nullptr);
    CHECK(!alloc.is_valid());
    CHECK(alloc.obj_span().size() == 0);
    CHECK(alloc.alloc_size_bytes() == 0);
}

TEST("allocation - create_empty")
{
    auto alloc = cc::allocation<int>::create_empty(10, alignof(int), nullptr);

    CHECK(alloc.is_valid());
    CHECK(alloc.alloc_start != nullptr);
    CHECK(alloc.alloc_end > alloc.alloc_start);
    CHECK(alloc.alloc_size_bytes() >= 10 * sizeof(int));
    CHECK(alloc.obj_start == (int*)alloc.alloc_start);
    CHECK(alloc.obj_end == alloc.obj_start); // no live objects
    CHECK(alloc.obj_span().size() == 0);
    CHECK(alloc.custom_resource == nullptr);
    CHECK(alloc.alignment == alignof(int));
}

TEST("allocation - create_empty with zero size")
{
    auto alloc = cc::allocation<int>::create_empty(0, alignof(int), nullptr);

    CHECK(!alloc.is_valid());
    CHECK(alloc.alloc_start == nullptr);
    CHECK(alloc.alloc_end == nullptr);
    CHECK(alloc.obj_start == nullptr);
    CHECK(alloc.obj_end == nullptr);
    CHECK(alloc.alloc_size_bytes() == 0);
    CHECK(alloc.obj_span().size() == 0);
}

TEST("allocation - create_defaulted")
{
    Tracked::reset_counters();

    {
        auto alloc = cc::allocation<Tracked>::create_defaulted(5, nullptr);

        CHECK(alloc.is_valid());
        CHECK(alloc.obj_span().size() == 5);
        CHECK(alloc.alloc_size_bytes() >= 5 * sizeof(Tracked));
        CHECK(alloc.obj_start == (Tracked*)alloc.alloc_start);
        CHECK(alloc.obj_end == alloc.obj_start + 5);
        CHECK(Tracked::default_ctor_count == 5);

        // Check all objects were default-constructed (value == 0)
        for (auto const& obj : alloc.obj_span())
            CHECK(obj.value == 0);
    }

    // All objects should be destroyed
    CHECK(Tracked::dtor_count == 5);
}

TEST("allocation - create_filled")
{
    Tracked::reset_counters();

    {
        Tracked fill_value(42);
        Tracked::reset_counters(); // reset after creating fill_value

        auto alloc = cc::allocation<Tracked>::create_filled(7, fill_value, nullptr);

        CHECK(alloc.is_valid());
        CHECK(alloc.obj_span().size() == 7);
        CHECK(Tracked::copy_ctor_count == 7);

        // Check all objects have the fill value
        for (auto const& obj : alloc.obj_span())
            CHECK(obj.value == 42);
    }

    // fill value is destroyed as well
    CHECK(Tracked::dtor_count == 7 + 1);
}

TEST("allocation - create_uninitialized")
{
    auto alloc = cc::allocation<int>::create_uninitialized(8, nullptr);

    CHECK(alloc.is_valid());
    CHECK(alloc.obj_span().size() == 8);
    CHECK(alloc.alloc_size_bytes() >= 8 * sizeof(int));

    // obj_end should be set to the end (uninitialized but marked as live)
    CHECK(alloc.obj_end == alloc.obj_start + 8);

    // Initialize the memory manually
    for (int i = 0; i < 8; ++i)
        alloc.obj_start[i] = i * 10;

    // Verify we can read back what we wrote
    for (int i = 0; i < 8; ++i)
        CHECK(alloc.obj_start[i] == i * 10);
}

TEST("allocation - create_copy_of span")
{
    Tracked::reset_counters();

    {
        // Create source data
        Tracked source[3] = {Tracked(10), Tracked(20), Tracked(30)};
        Tracked::reset_counters(); // reset after creating source

        cc::span<Tracked const> source_span(source, 3);
        auto alloc = cc::allocation<Tracked>::create_copy_of(source_span, nullptr);

        CHECK(alloc.is_valid());
        CHECK(alloc.obj_span().size() == 3);
        CHECK(Tracked::copy_ctor_count == 3);

        // Verify copied values
        CHECK(alloc.obj_start[0].value == 10);
        CHECK(alloc.obj_start[1].value == 20);
        CHECK(alloc.obj_start[2].value == 30);
    }

    // sources are destroyed as well
    CHECK(Tracked::dtor_count == 3 + 3);
}

TEST("allocation - create_copy_of allocation")
{
    Tracked::reset_counters();

    {
        auto src = cc::allocation<Tracked>::create_filled(4, Tracked(99), nullptr);
        Tracked::reset_counters(); // reset after creating source

        auto copy = cc::allocation<Tracked>::create_copy_of(src, nullptr);

        CHECK(copy.is_valid());
        CHECK(copy.obj_span().size() == 4);
        CHECK(Tracked::copy_ctor_count == 4);

        // Verify copied values
        for (auto const& obj : copy.obj_span())
            CHECK(obj.value == 99);

        // Verify independent allocation
        CHECK(copy.alloc_start != src.alloc_start);
    }
}

TEST("allocation - move construction")
{
    Tracked::reset_counters();

    auto src = cc::allocation<Tracked>::create_filled(3, Tracked(42), nullptr);
    auto const* original_start = src.alloc_start;
    auto const* original_obj_start = src.obj_start;

    Tracked::reset_counters(); // reset after creation

    auto dst = cc::move(src);

    // Verify dst took ownership
    CHECK(dst.alloc_start == original_start);
    CHECK(dst.obj_start == original_obj_start);
    CHECK(dst.obj_span().size() == 3);

    // Verify src is cleared
    CHECK(src.alloc_start == nullptr);
    CHECK(src.obj_start == nullptr);
    CHECK(src.obj_end == nullptr);
    CHECK(!src.is_valid());

    // No objects should be copied or destroyed during move
    CHECK(Tracked::copy_ctor_count == 0);
    CHECK(Tracked::move_ctor_count == 0);
    CHECK(Tracked::dtor_count == 0);
}

TEST("allocation - move assignment")
{
    Tracked::reset_counters();

    auto dst = cc::allocation<Tracked>::create_filled(2, Tracked(10), nullptr);
    auto src = cc::allocation<Tracked>::create_filled(3, Tracked(42), nullptr);

    auto const* src_original_start = src.alloc_start;

    Tracked::reset_counters(); // reset after creation

    dst = cc::move(src);

    // dst should now own src's allocation
    CHECK(dst.alloc_start == src_original_start);
    CHECK(dst.obj_span().size() == 3);
    for (auto const& obj : dst.obj_span())
        CHECK(obj.value == 42);

    // src should be cleared
    CHECK(src.alloc_start == nullptr);
    CHECK(!src.is_valid());

    // The old dst objects (2 of them) should be destroyed
    CHECK(Tracked::dtor_count == 2);
}

TEST("allocation - destruction order")
{
    std::vector<int> order;
    Tracked::reset_counters();
    Tracked::destruction_order = &order;

    {
        auto alloc = cc::allocation<Tracked>::create_defaulted(5, nullptr);

        // Set distinct values
        for (int i = 0; i < 5; ++i)
            alloc.obj_start[i].value = i;
    }

    // Objects should be destroyed in reverse order
    REQUIRE(order.size() == 5);
    CHECK(order[0] == 4);
    CHECK(order[1] == 3);
    CHECK(order[2] == 2);
    CHECK(order[3] == 1);
    CHECK(order[4] == 0);

    Tracked::destruction_order = nullptr;
}

TEST("allocation - resource resolution")
{
    auto alloc = cc::allocation<int>::create_empty(10, alignof(int), nullptr);

    // custom_resource is nullptr, so resource() should return default_memory_resource
    CHECK(alloc.custom_resource == nullptr);
    CHECK(&alloc.resource() == cc::default_memory_resource);
}

TEST("allocation - obj_span provides correct view")
{
    auto alloc = cc::allocation<int>::create_defaulted(6, nullptr);

    // Modify objects
    for (int i = 0; i < 6; ++i)
        alloc.obj_start[i] = i * 100;

    auto span = alloc.obj_span();

    CHECK(span.size() == 6);
    CHECK(span.data() == alloc.obj_start);

    // Verify span content
    for (int i = 0; i < 6; ++i)
        CHECK(span[i] == i * 100);
}

TEST("allocation - alloc_size_bytes")
{
    auto alloc = cc::allocation<int>::create_empty(15, alignof(int), nullptr);

    // alloc_size_bytes should be at least the requested byte count
    CHECK(alloc.alloc_size_bytes() >= 15 * sizeof(int));
    CHECK(alloc.alloc_size_bytes() == alloc.alloc_end - alloc.alloc_start);
}

TEST("allocation - is_valid semantic")
{
    cc::allocation<int> empty_default;
    CHECK(!empty_default.is_valid());

    auto empty_zero = cc::allocation<int>::create_empty(0, alignof(int), nullptr);
    CHECK(!empty_zero.is_valid());

    auto valid = cc::allocation<int>::create_empty(1, alignof(int), nullptr);
    CHECK(valid.is_valid());
}

TEST("allocation - alignment stored correctly")
{
    auto alloc = cc::allocation<int>::create_empty(10, 64, nullptr);

    CHECK(alloc.alignment == 64);
    CHECK(cc::is_aligned(alloc.alloc_start, 64));
}

TEST("memory_resource - the system resource is reachable as a custom resource")
{
    // Whether it is also the default depends on SC_MIMALLOC, which is the next test's question.
    // Allocating through it as a custom resource round-trips cleanly either way.
    auto alloc = cc::allocation<int>::create_empty(8, alignof(int), &cc::system_memory_resource);
    CHECK(alloc.is_valid());
    CHECK(alloc.custom_resource == &cc::system_memory_resource);
    CHECK(&alloc.resource() == &cc::system_memory_resource);
}

TEST("memory_resource - SC_MIMALLOC decides what the default resource is")
{
    // With mimalloc in the build the system resource is the explicit opt-out from it, so the two are distinct objects.
    // With SC_MIMALLOC=OFF there is nothing to opt out of and the default IS the system resource — the same object,
    // which is what the sanitizer presets build so a leak checker can see through our allocations.
#if CC_HAS_MIMALLOC
    CHECK(cc::default_memory_resource != &cc::system_memory_resource);
#else
    CHECK(cc::default_memory_resource == &cc::system_memory_resource);
#endif
}

TEST("memory_resource - only mimalloc resizes in place")
{
    auto const& res = *cc::default_memory_resource;

    REQUIRE(res.try_resize_bytes_in_place != nullptr);

    // The system resource offers the entry point and always declines, because malloc cannot grow a block without moving it — and moving is exactly what this member exists to avoid.
    // So a caller must handle -1 rather than assume the default resource can ever resize in place.
#if !CC_HAS_MIMALLOC
    byte* q = nullptr;
    REQUIRE(res.allocate_bytes(&q, 64, 64, 16, res.userdata) == 64);
    CHECK(res.try_resize_bytes_in_place(q, 64, 65, 128, 16, res.userdata) == -1);
    CHECK(res.try_resize_bytes_in_place(q, 64, 1, 8, 16, res.userdata) == -1);
    res.deallocate_bytes(q, 64, 16, res.userdata);
    return;
#endif

    // Allocate with a generous max so the reported size reveals mimalloc's usable capacity.
    byte* p = nullptr;
    isize const usable = res.allocate_bytes(&p, 64, isize(1) << 20, 16, res.userdata);
    REQUIRE(p != nullptr);
    CHECK(usable >= 64);

    // Resizing to exactly the usable size must stay in place (the previous malloc-based stub
    // always failed with -1). Both grow-into-slack and shrink succeed without moving.
    isize const grown = res.try_resize_bytes_in_place(p, 64, usable, usable, 16, res.userdata);
    CHECK(grown == usable);

    isize const shrunk = res.try_resize_bytes_in_place(p, usable, 1, 8, 16, res.userdata);
    CHECK(shrunk >= 1);
    CHECK(shrunk <= 8);

    res.deallocate_bytes(p, usable, 16, res.userdata);
}

#if CC_HAS_64BIT_POINTERS
namespace
{
struct allocation_refused
{
    isize min_bytes = 0;
};

void throw_refused(isize min_bytes, isize, isize)
{
    throw allocation_refused{.min_bytes = min_bytes};
}
} // namespace

// a request no 64-bit system grants, so the infallible allocation fails through the handler, in every build ASan does not own
TEST("allocation - a failed allocate_bytes calls the installed handler, which may throw")
{
    if constexpr (CC_HAS_ADDRESS_SANITIZER != 0)
        SKIP("ASan's allocator aborts on a request it cannot grant, before the handler is reached");

    auto constexpr huge = isize(1) << 60;
    cc::set_allocation_failure_handler(throw_refused);
    for (auto const* resource : {cc::default_memory_resource, &cc::system_memory_resource})
    {
        byte* p = nullptr;
        auto refused = isize(0);
        try
        {
            (void)resource->allocate_bytes(&p, huge, huge, 64, resource->userdata);
        }
        catch (allocation_refused const& e)
        {
            refused = e.min_bytes;
        }
        CHECK(refused == huge);
        CHECK(p == nullptr);
    }
    cc::set_allocation_failure_handler(nullptr);
}
#endif

#if CC_HAS_MIMALLOC && (defined(CC_OS_WINDOWS) || defined(CC_OS_LINUX))
// Exclusive: it reads the process's resident size, which another test allocating beside it would move.
TEST("allocation - trim_thread_memory gives a freed phase's pages back to the OS", nx::config::exclusive())
{
    constexpr auto block_bytes = isize(256) << 10;
    constexpr auto block_count = 256; // 64 MiB in blocks mimalloc keeps in pages of its own, not one huge block
    auto blocks = cc::vector<cc::vector<byte>>();
    for (auto i = 0; i < block_count; ++i)
        blocks.push_back(cc::vector<byte>::create_filled(block_bytes, byte(1))); // touched, so resident
    blocks = {};
    auto const kept = cc::query_process_usage().value().resident_bytes;
    cc::trim_thread_memory();
    auto const trimmed = cc::query_process_usage().value().resident_bytes;
    // most of the 64 MiB goes; what mimalloc holds of its own and what others allocated meanwhile may stay
    CHECK(kept - trimmed >= block_count * block_bytes / 2);
}
#endif

namespace
{
/// A resource forwarding to the default it replaced, noting whether one block of interest passes through it.
/// Other threads of the process allocate meanwhile too, so it watches for that block rather than counting.
cc::memory_resource const* s_replaced = nullptr;
cc::atomic<byte*> s_watched = nullptr;
cc::atomic<bool> s_watched_freed = false;
cc::atomic<bool> s_allocated_after = false;

isize forward_allocate(byte** out, isize min_bytes, isize max_bytes, isize alignment, void*)
{
    s_allocated_after.store(true);
    return s_replaced->allocate_bytes(out, min_bytes, max_bytes, alignment, s_replaced->userdata);
}

void forward_deallocate(byte* p, isize bytes, isize alignment, void*)
{
    if (p == s_watched.load())
        s_watched_freed.store(true);
    s_replaced->deallocate_bytes(p, bytes, alignment, s_replaced->userdata);
}

constinit cc::memory_resource const forwarding_resource = {
    .allocate_bytes = forward_allocate,
    .deallocate_bytes = forward_deallocate,
};
} // namespace

TEST("allocation - a replaced default serves new blocks and frees the blocks from before too", nx::config::exclusive())
{
    s_replaced = cc::default_memory_resource;
    auto before = cc::vector<int>::create_filled(64, 1);
    s_watched.store(reinterpret_cast<byte*>(before.data()));

    cc::set_default_memory_resource(&forwarding_resource);
    auto const after = cc::vector<int>::create_filled(64, 2);
    CHECK(s_allocated_after.load());
    // a block from the default stores no resource, so the new default frees it, and must route it
    before = {};
    CHECK(s_watched_freed.load());
    cc::set_default_memory_resource(s_replaced);
}
