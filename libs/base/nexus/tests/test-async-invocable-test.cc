#include <clean-core/common/time.hh>
#include <clean-core/common/utility.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/string/format.hh>
#include <clean-core/string/string.hh>
#include <clean-core/string/to_string.hh>
#include <clean-core/thread/async.hh>
#include <clean-core/thread/async_coroutine.hh>
#include <clean-core/thread/atomic.hh>
#include <clean-core/thread/mutex.hh>
#include <clean-core/thread/native_thread.hh>
#include <clean-core/thread/thread.hh>
#include <nexus/async-test.hh>
#include <nexus/test.hh>
#include <nexus/tests/execute.hh>
#include <nexus/tests/registry.hh>
#include <nexus/tests/schedule.hh>

// ASYNC_INVOCABLE_TEST and the two async invocations.
//
// Meta-tests, like test-invocable-test.cc: each builds a local registry, runs it nested, and reads the execution tree.
// Every child is a coroutine taking the probe by const&, which is also what pins the box lifetime: a child that
// suspends reads its argument after the invocation's own call returned.

using namespace cc::primitive_defines;

namespace
{
// Where one point of a child ran, `where` naming the point.
struct thread_note
{
    cc::string where;
    u64 thread = 0;
};

struct probe
{
    cc::mutex<cc::vector<cc::string>> order;
    cc::atomic<int> inside = {0};
    cc::atomic<int> most_inside = {0};
    cc::atomic<u64> thread = {0};
    cc::shared_async<int> latch = cc::make_async_manual<int>();
    cc::mutex<cc::vector<thread_note>> threads;
    nx::invocation_result result;
};

// The join key: a struct holding the probe, since a typed_value refuses a raw pointer on its own.
struct probe_key
{
    probe* p = nullptr;
};

void note(probe_key const& k, cc::string_view name)
{
    k.p->order.lock([&](cc::vector<cc::string>& o) { o.push_back(cc::string(name)); });
}

/// A dependency that finishes on the compute pool a little later, so whoever awaits it genuinely suspends.
cc::shared_async<int> a_moment_later()
{
    return cc::make_async_scheduled(
        []
        {
            cc::this_thread_sleep_secs(0.003);
            return 1;
        });
}

cc::shared_async<cc::unit> child_a(probe_key const& k)
{
    note(k, "a");
    CHECK(true);
    co_return;
}

cc::shared_async<cc::unit> child_c(probe_key const& k)
{
    (void)co_await a_moment_later();
    note(k, "c"); // read through the box after a suspend
    CHECK(true);
}

/// Counts how many children are inside at once.
cc::shared_async<cc::unit> child_counting(probe_key const& k)
{
    auto const now = k.p->inside.fetch_add(1) + 1;
    auto seen = k.p->most_inside.load();
    while (now > seen && !k.p->most_inside.compare_exchange_weak(seen, now))
    {
    }
    (void)co_await a_moment_later();
    k.p->inside.fetch_sub(1);
    CHECK(true);
}

cc::shared_async<cc::unit> child_waits(probe_key const& k)
{
    CHECK(co_await k.p->latch == 7); // resolved only by a sibling that is running at the same time
    note(k, "waited");
}

cc::shared_async<cc::unit> child_releases(probe_key const& k)
{
    (void)co_await a_moment_later();
    note(k, "released"); // before the push: the waiter can resume on another thread the moment it lands
    k.p->latch->push_value(7);
    CHECK(true);
}

cc::shared_async<cc::unit> child_records_thread(probe_key const& k)
{
    k.p->thread.store(u64(cc::current_thread_id()));
    CHECK(true);
    co_return;
}

void note_thread(probe_key const& k, cc::string_view where)
{
    k.p->threads.lock([&](cc::vector<thread_note>& t)
                      { t.push_back({.where = cc::string(where), .thread = u64(cc::current_thread_id())}); });
}

/// A cold helper of the kind a child's body awaits, suspending on the compute pool in the middle.
cc::shared_async<int> helper_notes_thread(probe_key const& k, cc::string_view child)
{
    note_thread(k, cc::string(child) + " helper");
    (void)co_await a_moment_later();
    note_thread(k, cc::string(child) + " helper, resumed");
    co_return 1;
}

/// Notes its thread in its own body and, through the helper, in a cold dependency it awaits.
cc::shared_async<cc::unit> child_plain_notes_threads(probe_key const& k)
{
    note_thread(k, "plain body");
    CHECK(co_await helper_notes_thread(k, "plain") == 1);
    note_thread(k, "plain body, resumed");
}

cc::shared_async<cc::unit> child_on_main_notes_threads(probe_key const& k)
{
    note_thread(k, "on-main body");
    CHECK(co_await helper_notes_thread(k, "on-main") == 1);
    note_thread(k, "on-main body, resumed");
}

cc::shared_async<cc::unit> drive_inheriting_in_sequence(probe_key k)
{
    k.p->result = co_await nx::async_invoke_tests_in_sequence("g", nx::invocation_options{.inherit_home = true}, k);
}

cc::shared_async<cc::unit> drive_inheriting_in_parallel(probe_key k)
{
    k.p->result = co_await nx::async_invoke_tests_in_parallel("g", nx::invocation_options{.inherit_home = true}, k);
}

cc::shared_async<cc::unit> drive_in_sequence(probe_key k)
{
    k.p->result = co_await nx::async_invoke_tests_in_sequence("g", k);
}

cc::shared_async<cc::unit> drive_in_parallel(probe_key k)
{
    k.p->result = co_await nx::async_invoke_tests_in_parallel("g", k);
}

/// Suspends before it notes, so a child that started before it resolved would be noted ahead of it.
cc::shared_async<cc::unit> note_after_each(probe_key k)
{
    (void)co_await a_moment_later();
    note(k, "after");
}

cc::shared_async<cc::unit> drive_with_after_each_in_sequence(probe_key k)
{
    k.p->result = co_await nx::async_invoke_tests_in_sequence(
        "g", nx::invocation_options{.after_each = [k] { return note_after_each(k); }}, k);
}

cc::shared_async<cc::unit> drive_with_after_each_in_parallel(probe_key k)
{
    k.p->result = co_await nx::async_invoke_tests_in_parallel(
        "g", nx::invocation_options{.after_each = [k] { return note_after_each(k); }}, k);
}

/// Suspends, then notes and checks what `pass` says, so a failure it reports reaches its child from another thread.
cc::shared_async<cc::unit> note_finish(probe_key k, bool pass)
{
    (void)co_await a_moment_later();
    note(k, "finish");
    CHECK(pass);
}

cc::shared_async<cc::unit> drive_finishing_in_sequence(probe_key k)
{
    k.p->result = co_await nx::async_invoke_tests_in_sequence(
        "g", nx::invocation_options{.finish_each = [k] { return note_finish(k, false); }}, k);
}

cc::shared_async<cc::unit> drive_finishing_in_parallel(probe_key k)
{
    k.p->result = co_await nx::async_invoke_tests_in_parallel(
        "g", nx::invocation_options{.finish_each = [k] { return note_finish(k, false); }}, k);
}

cc::shared_async<cc::unit> drive_finishing_cleanly(probe_key k)
{
    k.p->result = co_await nx::async_invoke_tests_in_sequence(
        "g", nx::invocation_options{.finish_each = [k] { return note_finish(k, true); }}, k);
}

cc::shared_async<cc::unit> child_requires(probe_key const& k)
{
    note(k, "requires");
    REQUIRE(false);
    co_return;
}

template <class F>
void add_async_child(nx::test_registry& reg, cc::string name, F* fn, nx::config::cfg cfg = {})
{
    reg.add_async_invocable_declaration(cc::move(name), cfg, cc::arg_types_of(cc::signature_of<F*>{}),
                                        nx::impl::make_async_test_invoker(fn));
}

template <class Fn>
void add_sync_child(nx::test_registry& reg, cc::string name, Fn fn, nx::config::cfg cfg = {})
{
    using sig = cc::signature_of<Fn>;
    reg.add_invocable_declaration(cc::move(name), cfg, cc::arg_types_of(sig{}),
                                  [fn = cc::move(fn)](cc::span<nx::typed_value*> in)
                                  { nx::impl::invoke_with_values(fn, in, sig{}); });
}

nx::test_schedule_execution run_driver(nx::test_registry& reg,
                                       probe& p,
                                       cc::shared_async<cc::unit> (*driver)(probe_key),
                                       int jobs,
                                       nx::config::cfg driver_cfg = {},
                                       cc::vector<cc::string> section_filters = {})
{
    reg.add_async_declaration("driver", driver_cfg, [&p, driver](nx::impl::async_test_sink& sink)
                              { nx::impl::submit_test_async(sink, driver(probe_key{&p})); });

    auto config = nx::test_schedule_config{};
    config.jobs = jobs;
    config.section_filters = cc::move(section_filters);
    auto const schedule = nx::test_schedule::create({}, reg);
    return nx::execute_tests(schedule, config);
}

bool any_error_mentions(nx::test_execution const& e, cc::string_view text)
{
    auto found = false;
    for (auto const& err : e.root.errors)
        found |= err.expr.contains(text) || err.expanded.contains(text);
    return found;
}
} // namespace

TEST("async invocables - a disabled child is parked unless named, as a disabled test is", no_scheduler)
{
    for (auto const named : {false, true})
    {
        probe p;
        nx::test_registry reg;
        add_async_child(reg, "a", &child_a, nx::config::cfg{.enabled = false});
        add_async_child(reg, "c", &child_c);

        auto const exec = run_driver(reg, p, &drive_in_sequence, 1, {},
                                     named ? cc::vector<cc::string>{"g", "a"} : cc::vector<cc::string>{});

        CHECK(exec.count_failed_tests() == 0);
        auto const order = p.order.lock([](cc::vector<cc::string>& o) { return o; });
        if (named)
        {
            REQUIRE(order.size() == 1);
            CHECK(order[0] == "a");
        }
        else
        {
            REQUIRE(order.size() == 1);
            CHECK(order[0] == "c");
        }
    }
}

TEST("async invocables - in_sequence runs sync and async children in match order, nested under the driver", no_scheduler)
{
    for (auto const jobs : {1, 4})
    {
        probe p;
        nx::test_registry reg;
        add_async_child(reg, "a", &child_a);
        add_sync_child(reg, "b",
                       [](probe_key const& k)
                       {
                           note(k, "b");
                           CHECK(true);
                       });
        add_async_child(reg, "c", &child_c);

        auto const exec = run_driver(reg, p, &drive_in_sequence, jobs);

        CHECK(exec.count_failed_tests() == 0);
        CHECK(p.result.matched == 3);
        CHECK(p.result.executed == 3);

        auto const order = p.order.lock([](cc::vector<cc::string>& o) { return o; });
        REQUIRE(order.size() == 3);
        CHECK(order[0] == "a");
        CHECK(order[1] == "b");
        CHECK(order[2] == "c");

        REQUIRE(exec.executions.size() == 1);
        auto const& driver = exec.executions[0];
        REQUIRE(driver.nested.size() == 3);
        CHECK(driver.nested[0].instance.declaration->name == "a");
        CHECK(driver.nested[2].instance.declaration->name == "c");
        CHECK(driver.nested[2].invocation_group == "g");
        CHECK(!driver.root.is_considered_failing); // its checks live in its children
    }
}

TEST("async invocables - after_each is awaited after every child of a sequence, and never in parallel", no_scheduler)
{
    for (auto const jobs : {1, 4})
    {
        probe p;
        nx::test_registry reg;
        add_async_child(reg, "a", &child_a);
        add_async_child(reg, "c", &child_c);

        auto const exec = run_driver(reg, p, &drive_with_after_each_in_sequence, jobs);
        CHECK(exec.count_failed_tests() == 0);
        auto const order = p.order.lock([](cc::vector<cc::string>& o) { return o; });
        REQUIRE(order.size() == 4);
        CHECK(order[0] == "a");
        CHECK(order[1] == "after");
        CHECK(order[2] == "c");
        CHECK(order[3] == "after");
    }

    probe p;
    nx::test_registry reg;
    add_async_child(reg, "a", &child_a);
    add_async_child(reg, "c", &child_c);
    auto const exec = run_driver(reg, p, &drive_with_after_each_in_parallel, 4);
    CHECK(exec.count_failed_tests() == 0);
    auto const order = p.order.lock([](cc::vector<cc::string>& o) { return o; });
    CHECK(order.size() == 2);
}

TEST("async invocables - finish_each runs inside every child, after its body, a failed one too", no_scheduler)
{
    for (auto const driver : {&drive_finishing_in_sequence, &drive_finishing_in_parallel})
        for (auto const jobs : {1, 4})
        {
            probe p;
            nx::test_registry reg;
            add_async_child(reg, "a", &child_a);
            add_sync_child(reg, "b",
                           [](probe_key const& k)
                           {
                               note(k, "b");
                               CHECK(true);
                           });
            add_async_child(reg, "c", &child_requires);

            auto const exec = run_driver(reg, p, driver, jobs);

            // the failing check is the finisher's, and each child carries its own, the driver none
            REQUIRE(exec.executions.size() == 1);
            auto const& d = exec.executions[0];
            CHECK(!d.root.is_considered_failing);
            REQUIRE(d.nested.size() == 3);
            for (auto const& child : d.nested)
                CHECK(child.is_considered_failing()).context(child.instance.declaration->name);

            auto const order = p.order.lock([](cc::vector<cc::string>& o) { return o; });
            auto finishes = 0;
            for (auto const& o : order)
                finishes += o == "finish" ? 1 : 0;
            CHECK(finishes == 3);
            if (driver == &drive_finishing_in_sequence)
            {
                REQUIRE(order.size() == 6);
                CHECK(order[0] == "a");
                CHECK(order[1] == "finish");
                CHECK(order[2] == "b");
                CHECK(order[3] == "finish");
                CHECK(order[4] == "requires");
                CHECK(order[5] == "finish");
            }
        }

    probe p;
    nx::test_registry reg;
    add_async_child(reg, "a", &child_a);
    add_async_child(reg, "c", &child_c);
    auto const exec = run_driver(reg, p, &drive_finishing_cleanly, 4);
    CHECK(exec.count_failed_tests() == 0);
}

TEST("async invocables - in_parallel starts every child before awaiting any, and reports in match order", no_scheduler)
{
    // Under a serial drive the first child would wait forever for a latch only the second child pushes.
    probe p;
    nx::test_registry reg;
    add_async_child(reg, "a - waits", &child_waits);
    add_async_child(reg, "b - releases", &child_releases);

    auto const exec = run_driver(reg, p, &drive_in_parallel, 4);

    CHECK(exec.count_failed_tests() == 0);
    CHECK(p.result.executed == 2);
    REQUIRE(exec.executions.size() == 1);
    REQUIRE(exec.executions[0].nested.size() == 2);
    CHECK(exec.executions[0].nested[0].instance.declaration->name == "a - waits");

    auto const order = p.order.lock([](cc::vector<cc::string>& o) { return o; });
    REQUIRE(order.size() == 2);
    CHECK(order[0] == "released"); // finished out of match order, reported in it
}

TEST("async invocables - in_parallel runs its children one at a time under -j1", no_scheduler)
{
    probe p;
    nx::test_registry reg;
    add_async_child(reg, "one", &child_counting);
    add_async_child(reg, "two", &child_counting);
    add_async_child(reg, "three", &child_counting);

    auto const exec = run_driver(reg, p, &drive_in_parallel, 1);
    CHECK(exec.count_failed_tests() == 0);
    CHECK(p.result.executed == 3);
    CHECK(p.most_inside.load() == 1);
}

TEST("async invocables - parallel siblings sharing a tag take turns through the phase lock", no_scheduler)
{
    probe p;
    nx::test_registry reg;
    auto const tagged = nx::impl::merge_config(nx::config::exclusive("async-invocables-shared"));
    add_async_child(reg, "one", &child_counting, tagged);
    add_async_child(reg, "two", &child_counting, tagged);
    add_async_child(reg, "three", &child_counting, tagged);

    auto const exec = run_driver(reg, p, &drive_in_parallel, 4);
    CHECK(exec.count_failed_tests() == 0);
    CHECK(p.result.executed == 3);
    CHECK(p.most_inside.load() == 1);
}

#if CC_HAS_THREADS
namespace
{
/// Drivers that hold their slots of --jobs until a thread of the test's own has let the pool look at every other test.
struct held_drivers
{
    cc::atomic<int> open = {0};
    cc::shared_async<cc::unit> gate = cc::make_async_manual<cc::unit>();
};

cc::shared_async<cc::unit> drive_once_let_go(held_drivers* h, probe_key k)
{
    h->open.fetch_add(1);
    co_await h->gate;
    auto const r = co_await nx::async_invoke_tests_in_sequence("g", k);
    CHECK(r.executed == 1);
}

// Tests of their own rather than children, so they take the key by value: no invocation keeps a box alive for them.
cc::shared_async<cc::unit> wait_for_latch(probe_key k)
{
    CHECK(co_await k.p->latch == 7);
}

cc::shared_async<cc::unit> release_latch(probe_key k)
{
    (void)co_await a_moment_later();
    k.p->latch->push_value(7);
    CHECK(true);
}
} // namespace

TEST("async invocables - drivers holding every slot of --jobs get a tag that a test waiting for a slot wants too",
     no_scheduler)
{
    // The test took the tag and then waited for a slot, while the drivers' children waited for the tag: no one moved again.
    // Which of the three is polled last is the scheduler's choice, so the tagged one is declared at each place in turn.
    auto const tagged = nx::impl::merge_config(nx::config::exclusive("async-invocables-slots"));
    for (auto place = 0; place < 3; ++place)
    {
        probe p;
        held_drivers h;
        nx::test_registry reg;
        add_async_child(reg, "child", &child_counting, tagged);
        for (auto i = 0; i < 3; ++i)
            if (i == place)
                reg.add_declaration("tagged", tagged, [] { CHECK(true); });
            else
                reg.add_async_declaration(cc::format("driver {}", i), {}, [&](nx::impl::async_test_sink& sink)
                                          { nx::impl::submit_test_async(sink, drive_once_let_go(&h, probe_key{&p})); });

        auto opener = cc::native_thread::start(
            [&]
            {
                while (h.open.load() < 2)
                    cc::this_thread_yield();
                // Queued behind the tagged test, so it has asked for its locks by the time the last of these ran.
                for (auto i = 0; i < 50; ++i)
                {
                    auto const passed = cc::make_async_scheduled_on(cc::compute_scheduler(), [] { return 1; });
                    while (!passed->is_ready())
                        cc::this_thread_yield();
                }
                h.gate->push_value(cc::unit{});
            });

        auto config = nx::test_schedule_config{};
        config.jobs = 2;
        auto const schedule = nx::test_schedule::create({}, reg);
        auto const exec = nx::execute_tests(schedule, config);
        opener.join();
        CHECK(exec.count_total_tests() == 5); // each driver ran the child once
        CHECK(exec.count_failed_tests() == 0);
        CHECK(p.most_inside.load() == 1);
    }
}

TEST("async invocables - tests waiting for a tag leave the slots of --jobs to tests that could run", no_scheduler)
{
    // The holder of the tag finishes only once the untagged test ran, which a second tagged test in the other slot would prevent.
    auto const tagged = nx::impl::merge_config(nx::config::exclusive("async-invocables-turns"));
    probe p;
    nx::test_registry reg;
    for (auto const* const name : {"tagged one", "tagged two", "tagged three"})
        reg.add_async_declaration(name, tagged, [&p](nx::impl::async_test_sink& sink)
                                  { nx::impl::submit_test_async(sink, wait_for_latch(probe_key{&p})); });
    reg.add_async_declaration("untagged", {}, [&p](nx::impl::async_test_sink& sink)
                              { nx::impl::submit_test_async(sink, release_latch(probe_key{&p})); });

    auto config = nx::test_schedule_config{};
    config.jobs = 2;
    auto const schedule = nx::test_schedule::create({}, reg);
    auto const exec = nx::execute_tests(schedule, config);
    CHECK(exec.count_failed_tests() == 0);
}
#endif

TEST("async invocables - a child asking for main_thread runs on main under a driver that does not", no_scheduler)
{
    REQUIRE(cc::current_thread_id() == cc::thread_id::main);
    auto const on_main = nx::impl::merge_config(nx::config::main_thread);

    {
        probe p;
        nx::test_registry reg;
        add_async_child(reg, "async on main", &child_records_thread, on_main);
        auto const exec = run_driver(reg, p, &drive_in_sequence, 4);
        CHECK(exec.count_failed_tests() == 0);
        CHECK(p.thread.load() == u64(cc::thread_id::main));
    }
    {
        probe p;
        nx::test_registry reg;
        add_sync_child(
            reg, "sync on main",
            [](probe_key const& k)
            {
                k.p->thread.store(u64(cc::current_thread_id()));
                CHECK(true);
            },
            on_main);
        auto const exec = run_driver(reg, p, &drive_in_parallel, 4);
        CHECK(exec.count_failed_tests() == 0);
        CHECK(p.thread.load() == u64(cc::thread_id::main));
    }
}

TEST("async invocables - inherit_home homes a child's body and nothing else", no_scheduler)
{
    REQUIRE(cc::current_thread_id() == cc::thread_id::main);
    auto const on_main = nx::impl::merge_config(nx::config::main_thread);

    for (auto const driver : {&drive_inheriting_in_sequence, &drive_inheriting_in_parallel})
    {
        probe p;
        nx::test_registry reg;
        add_async_child(reg, "plain", &child_plain_notes_threads);
        add_async_child(reg, "asks for main itself", &child_on_main_notes_threads, on_main);

        // Four jobs, so a child that escaped the driver's home would have pool workers to land on.
        auto const exec = run_driver(reg, p, driver, 4, on_main);
        CHECK(exec.count_failed_tests() == 0);
        CHECK(p.result.executed == 2);

        // Pinned on main: both children's bodies, across their suspends.
        // Not pinned: either helper, which is an unhomed async and goes to compute like any homed body's.
        auto const notes = p.threads.lock([](cc::vector<thread_note>& t) { return t; });
        CHECK(notes.size() == 8);
        auto const is_pinned = [](cc::string_view where)
        {
            for (auto const pinned : {"plain body", "plain body, resumed", "on-main body", "on-main body, resumed"})
                if (where == pinned)
                    return true;
            return false;
        };
        auto const main = cc::to_string(u64(cc::thread_id::main));
        auto seen = 0;
        for (auto const& n : notes)
        {
            if (!is_pinned(n.where))
                continue;
            ++seen;
            CHECK(n.where + " on " + cc::to_string(n.thread) == n.where + " on " + main); // names the point that escaped
        }
        CHECK(seen == 4);
    }
}

TEST("async invocables - -c addresses one async child under its invocation group", no_scheduler)
{
    probe p;
    nx::test_registry reg;
    add_async_child(reg, "a", &child_a);
    add_async_child(reg, "c", &child_c);

    auto const exec = run_driver(reg, p, &drive_in_sequence, 1, {}, {"g", "c"});
    CHECK(exec.count_failed_tests() == 0);
    CHECK(p.result.matched == 2);
    CHECK(p.result.executed == 1);

    auto const order = p.order.lock([](cc::vector<cc::string>& o) { return o; });
    REQUIRE(order.size() == 1);
    CHECK(order[0] == "c");
}

TEST("async invocables - an async invocation's asks: never both tags, and no exclusive() among parallel siblings")
{
    using nx::config::exclusive;
    using nx::config::main_thread;
    using nx::config::singlethreaded;
    auto const make = [](auto&&... items) { return nx::impl::merge_config(items...); };
    auto const why = [](nx::config::cfg const& child, nx::config::cfg const& slot, bool held, bool parallel)
    { return nx::impl::find_unhonoured_async_dispatch_config(child, slot, held, parallel); };

    // Arranged by the invocation rather than inherited.
    CHECK(why(make(main_thread), make(), false, false).empty());
    CHECK(why(make(exclusive("gpu")), make(), false, true).empty());

    // A tag on each side of the chain is the out-of-order acquisition that deadlocks.
    CHECK(why(make(exclusive("gpu")), make(exclusive("net")), true, false).contains("never both"));

    // exclusive() still needs an exclusive() driver, and alone among siblings is not something a fan-out can give.
    CHECK(!why(make(exclusive()), make(), false, false).empty());
    CHECK(why(make(exclusive()), make(exclusive()), false, false).empty());
    CHECK(!why(make(exclusive()), make(exclusive()), false, true).empty());

    // Scheduler modes stay the driver's to share.
    CHECK(why(make(singlethreaded), make(), false, false).contains("singlethreaded"));
    CHECK(why(make(singlethreaded), make(singlethreaded), false, false).empty());
}

#if CC_ASSERT_ENABLED
TEST("async invocables - a tagged child under a tag-holding driver fails the driver without running", no_scheduler)
{
    probe p;
    nx::test_registry reg;
    add_async_child(reg, "tagged", &child_a, nx::impl::merge_config(nx::config::exclusive("child-tag")));

    auto const exec
        = run_driver(reg, p, &drive_in_sequence, 1, nx::impl::merge_config(nx::config::exclusive("driver-tag")));
    REQUIRE(exec.executions.size() == 1);
    CHECK(exec.executions[0].is_considered_failing());
    CHECK(any_error_mentions(exec.executions[0], "never both"));
    CHECK(p.order.lock([](cc::vector<cc::string>& o) { return o.size(); }) == 0);
}

TEST("async invocables - a synchronous invoke_tests refuses a matched async invocable", no_scheduler)
{
    auto sync_ran = 0;
    probe p;
    nx::test_registry reg;
    add_async_child(reg, "async", &child_a);
    add_sync_child(reg, "sync",
                   [&](probe_key const&)
                   {
                       ++sync_ran;
                       CHECK(true);
                   });
    reg.add_declaration("sync driver", {}, [&] { nx::invoke_tests("g", probe_key{&p}); });

    auto const schedule = nx::test_schedule::create({}, reg);
    auto const exec = nx::execute_tests(schedule, {});
    REQUIRE(exec.executions.size() == 1);
    CHECK(exec.executions[0].is_considered_failing());
    CHECK(sync_ran == 0); // refused on the matched set, before any child runs
}
#endif

// The macro end to end, in the static registry: the driver below is what keeps the child from being an orphan.
namespace
{
struct macro_key
{
    int value = 0;
};
} // namespace

ASYNC_INVOCABLE_TEST("async invocables - a macro-declared coroutine child reads its argument after a suspend",
                     (macro_key const& k))
{
    (void)co_await a_moment_later();
    CHECK(k.value == 42);
}

ASYNC_TEST("async invocables - an ASYNC_TEST drives the macro-declared child")
{
    auto const r = co_await nx::async_invoke_tests_in_sequence("macro", macro_key{42});
    CHECK(r.executed == 1);
}
