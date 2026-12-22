#include <clean-core/container/vector.hh>
#include <clean-core/memory/allocation.hh>
#include <clean-core/string/format.hh>
#include <clean-core/string/string.hh>
#include <clean-core/thread/atomic.hh>
#include <clean-core/thread/native_thread.hh>
#include <clean-core/thread/spin.hh>
#include <nexus/test.hh>

using namespace cc::primitive_defines;

// The live bytes are the whole process's, so each test runs alone and allocates far more than background threads do:
// what a recorder, a sampler or a thread's own start allocates meanwhile, and what mimalloc has yet to merge, stays within `noise`.
// Without mimalloc the default resource reports nothing, which is all there is to test.

namespace
{
constexpr auto block = i64(64) << 20;
constexpr auto noise = i64(8) << 20; // a thread started takes some 4 MB of its own

[[nodiscard]] i64 live()
{
    return cc::query_default_memory_usage().live_bytes;
}

[[nodiscard]] bool near(i64 a, i64 b)
{
    return a - b <= noise && b - a <= noise;
}
} // namespace

#if CC_HAS_MIMALLOC
TEST("allocation - the live bytes count a block from when it is handed out until it is taken back",
     main_thread,
     exclusive())
{
    auto const before = live();
    {
        auto bytes = cc::vector<byte>();
        bytes.reserve(block);
        auto const during = live() - before;
        CHECK(during >= block); // the block as handed out, which a size class may round up
        CHECK(near(during, block));
    }
    CHECK(near(live(), before));
}

TEST("allocation - a block outlives the thread that allocated it, and counts until another thread frees it",
     main_thread,
     exclusive())
{
    // As below: another thread's publish can move the live bytes mid-attempt, so an attempt runs again until both steps hold.
    struct offsets
    {
        i64 outlived = 0; // the allocating thread ended, the block still held
        i64 freed = 0;    // freed by another thread than the one that allocated it
    };
    auto const attempt = [&]
    {
        auto out = offsets();
        auto const before = live();
        auto bytes = cc::vector<byte>();
        cc::native_thread::start(
            [&]
            {
                auto made = cc::vector<byte>();
                made.reserve(block);
                bytes = cc::move(made);
            })
            .join();
        out.outlived = live() - before;
        bytes = {};
        out.freed = live() - before;
        return out;
    };
    auto const holds = [&](offsets const& o) { return near(o.outlived, block) && near(o.freed, 0); };

    constexpr auto attempts = 5;
    auto seen = cc::vector<offsets>();
    do
        seen.push_back(attempt());
    while (!holds(seen.back()) && seen.size() < attempts);
    auto const& last = seen.back();
    auto const all = [&]
    {
        auto text = cc::string();
        for (auto const& o : seen)
            text += cc::format("[{} {}] ", o.outlived, o.freed);
        return text;
    }();
    CHECK(near(last.outlived, block)).dump("attempts", all);
    CHECK(near(last.freed, 0)).dump("attempts", all);
}

#if CC_HAS_THREADS // the thread runs alongside the test, which a build without threads cannot do
TEST("allocation - a thread still running counts toward the live bytes once it publishes its counts",
     main_thread,
     exclusive())
{
    // small blocks, which mimalloc counts per thread, unlike a huge block
    constexpr auto count = 64 << 10;
    constexpr auto size = 1 << 10;
    // The live bytes move whenever any thread publishes, and exclusive() keeps out other tests, not a thread that publishes meanwhile:
    // A broken publish fails every attempt; such a neighbor fails one, so an attempt runs again, up to `attempts`, until both steps hold.
    struct offsets
    {
        i64 published = 0; // the thread's blocks allocated and its counts published
        i64 freed = 0;     // freed and published again
    };
    auto const attempt = [&]
    {
        auto out = offsets();
        auto stage = cc::atomic<int>(0);
        auto const wait_for = [&](int s)
        {
            while (stage.load(cc::memory_order_acquire) != s)
                cc::spin_pause();
        };
        auto const before = live();
        auto thread = cc::native_thread::start(
            [&]
            {
                auto blocks = cc::vector<cc::vector<byte>>();
                blocks.reserve(count);
                for (auto i = 0; i < count; ++i)
                    blocks.emplace_back().reserve(size);
                stage.store(1, cc::memory_order_release);
                wait_for(2);
                cc::publish_thread_memory_usage();
                stage.store(3, cc::memory_order_release);
                wait_for(4);
                blocks = {};
                cc::publish_thread_memory_usage();
                stage.store(5, cc::memory_order_release);
                wait_for(6);
            });
        wait_for(1);
        stage.store(2, cc::memory_order_release);
        wait_for(3);
        out.published = live() - before;
        stage.store(4, cc::memory_order_release);
        wait_for(5);
        out.freed = live() - before;
        stage.store(6, cc::memory_order_release);
        thread.join();
        return out;
    };
    auto const holds = [&](offsets const& o) { return o.published >= i64(count) * size && near(o.freed, 0); };

    constexpr auto attempts = 5;
    auto seen = cc::vector<offsets>();
    do
        seen.push_back(attempt());
    while (!holds(seen.back()) && seen.size() < attempts);
    auto const& last = seen.back();
    auto const all = [&]
    {
        auto text = cc::string();
        for (auto const& o : seen)
            text += cc::format("[{} {}] ", o.published, o.freed);
        return text;
    }();
    CHECK(last.published >= i64(count) * size).dump("attempts", all);
    CHECK(near(last.freed, 0)).dump("attempts", all);
}

#endif
#endif

TEST("allocation - what the allocator behind the default resource holds covers what it handed out",
     main_thread,
     exclusive())
{
    auto bytes = cc::vector<byte>();
    bytes.reserve(block);
    auto const usage = cc::query_default_memory_usage();
#if CC_HAS_MIMALLOC
    CHECK(usage.committed_bytes >= block);
    CHECK(usage.live_bytes >= block);
    CHECK(usage.committed_bytes >= usage.live_bytes);
#else
    CHECK(usage.committed_bytes == -1);
    CHECK(usage.live_bytes == -1);
#endif
}
