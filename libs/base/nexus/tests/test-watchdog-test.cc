#include <clean-core/common/time.hh>
#include <clean-core/record/scope.hh>
#include <clean-core/thread/async.hh>
#include <clean-core/thread/async_coroutine.hh>
#include <clean-core/thread/mutex.hh>
#include <clean-core/thread/thread.hh>
#include <nexus/async-test.hh>
#include <nexus/impl/watchdog.hh>
#include <nexus/test.hh>

// The heartbeat is process-wide, so these run alone: a sibling test starting or finishing would reset the watchdog.

namespace
{
cc::mutex<int> g_reports = cc::mutex<int>(0);
cc::mutex<int> g_deadlines = cc::mutex<int>(0);

void count_report(nx::impl::watchdog_reason reason, double)
{
    if (reason == nx::impl::watchdog_reason::deadline)
        g_deadlines.lock([](int& n) { ++n; });
    else
        g_reports.lock([](int& n) { ++n; });
}
} // namespace

TEST("watchdog - reports a run that stops making progress, and keeps reporting", exclusive())
{
    g_reports.lock([](int& n) { n = 0; });
    auto watchdog = nx::impl::run_watchdog(0.01, 0.0, &count_report);

    // Driven by poll() as well as by its own thread, because under wasm there is no thread: the host loop polls.
    // Polling beside a watching thread is harmless, so this one loop covers both.
    // Waits on the reports, never on the clock; the bound only keeps a broken watchdog from hanging the run.
    auto const deadline = cc::current_time_steady_secs() + 60.0;
    while (g_reports.lock([](int const& n) { return n; }) < 2 && cc::current_time_steady_secs() < deadline)
    {
        watchdog.poll();
        cc::this_thread_sleep_secs(0.005);
    }
    CHECK(g_reports.lock([](int const& n) { return n; }) >= 2);
}

TEST("watchdog - a zero budget watches nothing", exclusive())
{
    // No thread is started, so the destructor has nothing to join: this returning at all is the check.
    auto const watchdog = nx::impl::run_watchdog(0.0, 0.0, &count_report);
    SUCCEED();
}

TEST("watchdog - reports a run reaching its deadline, however steadily it makes progress, and once", exclusive())
{
    g_deadlines.lock([](int& n) { n = 0; });
    auto watchdog = nx::impl::run_watchdog(0.0, 0.01, &count_report);

    // a heartbeat on every poll, so only the deadline can fire; waits on the report, the bound keeping a broken one from hanging
    auto const given_up = cc::current_time_steady_secs() + 60.0;
    while (g_deadlines.lock([](int const& n) { return n; }) < 1 && cc::current_time_steady_secs() < given_up)
    {
        nx::impl::watchdog_heartbeat();
        watchdog.poll();
        cc::this_thread_sleep_secs(0.005);
    }
    // and not again, polled further past it
    for (auto i = 0; i < 4; ++i)
        watchdog.poll();
    CHECK(g_deadlines.lock([](int const& n) { return n; }) == 1);
}

// The end-to-end paths, which no automatic run may take: neither returns, and the report ends the process.
//
// `nx::config::manual` keeps them out of every sweep, so they run only when named exactly.
// Drive one by hand with a short budget to read the report the watchdog actually prints:
//
//     uv run dev.py test "watchdog - a waiting test is reported" --watchdog 2
//
// The deadline's report is the same with its own headline: `-- --deadline 2` in place of `--watchdog 2`.
//
// They are tests rather than a doc paragraph because the report is the deliverable, and the only way to check that
// what it prints is worth reading is to read it.

TEST("watchdog - a waiting test is reported", nx::config::manual)
{
    CC_RECORD_SCOPE("a-scope-the-report-should-name");

    // A thread that waits and never comes back, which is native-only: a stepped wasm run never regains control.
    // A sleep rather than an empty spin, since an infinite loop with no side effects is undefined behaviour.
    for (;;)
        cc::this_thread_sleep_secs(0.01);
}

ASYNC_TEST("watchdog - an awaiting async test is reported", nx::config::manual)
{
    // Holds no thread while it waits, so no running-test slot names it; only the missing heartbeat does.
    // This is the shape a stepped wasm run catches as well.
    auto const never = cc::make_async_manual<int>();
    co_await never;
}
