#include <clean-core/common/macros.hh> // CC_HAS_THREADS
#include <clean-core/container/set.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/thread/async.hh>
#include <clean-core/thread/async_thread_pool.hh>
#include <clean-core/thread/atomic.hh>
#include <clean-core/thread/thread.hh>
#include <nexus/test.hh>

using namespace cc::primitive_defines;

// Sticky nodes: bound to one worker of the pool they are homed on, which runs every segment of their frame.
// Each test owns its pool, never installed: what runs where is the subject.

#if CC_HAS_THREADS

namespace
{
u64 thread_id_now()
{
    return u64(cc::current_thread_id());
}
} // namespace

TEST("async sticky - every segment runs on the worker it was bound to, whichever thread wakes it",
     nx::config::no_scheduler)
{
    cc::async_thread_pool pool(4);
    auto constexpr segments = 8;
    auto gates = cc::vector<cc::shared_async<cc::unit>>();
    for (auto i = 0; i < segments; ++i)
        gates.push_back(cc::make_async_manual<cc::unit>());
    auto ids = cc::vector<u64>();
    auto reached = cc::atomic<int>(0);
    auto node = cc::make_async_lazy_on<cc::unit>(
        pool, cc::async_home_options{.sticky = true},
        [&, step = 0](cc::async_context<cc::unit>& ctx) mutable -> cc::async_step_status
        {
            while (true)
            {
                ids.push_back(thread_id_now());
                reached.store(step + 1);
                if (step == segments)
                    return ctx.success(cc::unit{});
                if (!ctx.require(gates[step++]))
                    return ctx.wait_for_dependencies();
            }
        });
    node->schedule();
    // Each gate pushed from this thread, a foreign one, once the segment before it waits on it.
    for (auto i = 0; i < segments; ++i)
    {
        while (reached.load() <= i)
            cc::this_thread_yield();
        gates[i]->push_value(cc::unit{});
    }
    cc::async_wait_passively(node);
    REQUIRE(ids.size() == segments + 1);
    for (auto const id : ids)
        CHECK(id == ids[0]);
    CHECK(ids[0] != thread_id_now());
}

TEST("async sticky - a node is homed on one worker's own home as it is made, each next node on the next worker",
     nx::config::no_scheduler)
{
    cc::async_thread_pool pool(2);
    auto const made = [&]
    { return cc::make_async_lazy_on(pool, cc::async_home_options{.sticky = true}, [] { return cc::unit{}; }); };
    auto const a = made();
    auto const b = made();
    auto const c = made();
    auto const plain = cc::make_async_lazy_on(pool, [] { return cc::unit{}; });
    CHECK(a->home_or_null() != &pool);
    CHECK(a->home_or_null() != b->home_or_null());
    CHECK(c->home_or_null() == a->home_or_null());
    CHECK(plain->home_or_null() == &pool);
}

TEST("async sticky - nodes are bound to the pool's workers in turn", nx::config::no_scheduler)
{
    cc::async_thread_pool pool(4);
    auto ids = cc::vector<cc::atomic<u64>>::create_defaulted(8);
    auto nodes = cc::vector<cc::shared_async<cc::unit>>();
    for (auto i = 0; i < 8; ++i)
    {
        nodes.push_back(cc::make_async_lazy_on(pool, cc::async_home_options{.sticky = true},
                                               [&ids, i]
                                               {
                                                   ids[i].store(thread_id_now());
                                                   return cc::unit{};
                                               }));
        nodes.back()->schedule();
    }
    for (auto const& n : nodes)
        cc::async_wait_passively(n);
    auto distinct = cc::set<u64>();
    for (auto const& id : ids)
        distinct.insert(id.load());
    CHECK(distinct.size() == 4);
}

TEST("async sticky - a thread that participates in the pool never runs a node stuck to a worker", nx::config::no_scheduler)
{
    // A participant borrows a slot only while it waits, so a node stuck to it would be stranded once it left.
    cc::async_thread_pool pool(2);
    for (auto round = 0; round < 8; ++round)
    {
        auto ran_on = cc::atomic<u64>(0);
        auto node = cc::make_async_lazy_on(pool, cc::async_home_options{.sticky = true},
                                           [&ran_on]
                                           {
                                               ran_on.store(thread_id_now());
                                               return cc::unit{};
                                           });
        (void)cc::async_blocking_get_on(pool, node);
        CHECK(ran_on.load() != thread_id_now());
    }
}

#endif
