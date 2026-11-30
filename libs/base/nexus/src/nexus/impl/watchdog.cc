#include "watchdog.hh"

#include <clean-core/common/macros.hh> // CC_HAS_THREADS
#include <clean-core/common/time.hh>
#include <clean-core/common/utility.hh>
#include <clean-core/container/span.hh>
#include <clean-core/error/crash_handler.hh>
#include <clean-core/fwd.hh>
#include <clean-core/record/crash_dump.hh>
#include <clean-core/string/format.hh>
#include <clean-core/thread/async_backlog.hh>
#include <clean-core/thread/atomic.hh>
#include <clean-core/thread/mutex.hh>
#include <clean-core/thread/native_thread.hh>
#include <clean-core/thread/thread.hh>

#include <cstdio>  // stderr, because the report path must stay as small as the crash path it borrows
#include <cstdlib> // std::_Exit: a hung test cannot be unwound, so the run ends here

using namespace cc::primitive_defines;

namespace
{
cc::atomic<u64> g_heartbeat = {0};

// How often the watching thread looks, and so how late past the budget it may fire.
constexpr double poll_secs = 1.0;
} // namespace

struct nx::impl::run_watchdog::state
{
    double quiet_secs = 0;
    double deadline_secs = 0;
    /// when the watchdog was made, on the steady clock, which the deadline counts from; and whether it fired for it
    double started_secs = 0;
    bool deadline_reported = false;
    void (*report)(watchdog_reason reason, double secs) = nullptr;

    /// The heartbeat last seen, and when it was last seen to change, on the steady clock.
    struct progress
    {
        u64 seen = 0;
        double changed_secs = 0;
    };
    cc::mutex<progress> last;

#if CC_HAS_THREADS && !defined(__EMSCRIPTEN__)
    cc::mutex<bool> stop = cc::mutex<bool>(false);
    std::condition_variable wake;
    cc::native_thread thread;
#endif
};

void nx::impl::watchdog_heartbeat()
{
    g_heartbeat.fetch_add(1, cc::memory_order_relaxed);
}

void nx::impl::report_hung_run(watchdog_reason reason, double secs)
{
    char buffer[160] = {};
    auto const written
        = reason == watchdog_reason::deadline
            ? cc::format_to(cc::span<char>(buffer),
                            "the run has taken {:.1f} s, its deadline, which its runner kills it past", secs)
            : cc::format_to(cc::span<char>(buffer), "no test has started or finished for {:.1f} s", secs);

    std::fputs("\n===================== hung run =====================\n", stderr);
    std::fputs("[nexus watchdog] ", stderr);
    std::fwrite(buffer, 1, size_t(written), stderr);
    std::fputc('\n', stderr);

#if defined(__EMSCRIPTEN__)
    // A spin cannot reach this code at all here, so a report that arrived means the run was WAITING.
    std::fputs("this is a stepped wasm run, so the run was waiting rather than spinning\n", stderr);
#endif

    auto const why = reason == watchdog_reason::deadline ? "run deadline reached" : "no test progress";

    // What work is still outstanding, which for a hang that is a WAIT is usually the whole answer.
    cc::report_async_backlogs(why);

    // The running tests, every thread's stack, then every thread's open scopes.
    // report_stacks prints all three — the first through nexus's own crash-context hook — and runs the other hooks too,
    // one of which writes a constrained dump to the installed path.
    // An ASYNC_TEST that awaits forever holds no thread, so "running test: <none>" there is the usual shape of this report.
    cc::report_all_thread_stacks(reason == watchdog_reason::deadline ? "[nexus watchdog] run deadline reached"
                                                                     : "[nexus watchdog] no test progress");

    // **The recording last**, so it replaces the constrained dump the hooks above just wrote.
    // Quiescent where the consumer yields, which closes the chunk-recycling race; a consumer that does not yield in
    // time gets the constrained dump instead, and the line below says which one landed.
    if (cc::rec::is_crash_dump_installed())
    {
        auto const taken = cc::rec::write_dump_now(cc::rec::dump_mode::quiescent);
        auto const path = cc::rec::crash_dump_path();

        if (!taken.has_value())
            std::fputs("\nrecording could NOT be written to ", stderr);
        else if (taken.value() == cc::rec::dump_mode::constrained)
            std::fputs("\nrecording written without pausing the consumer, which did not yield, to ", stderr);
        else
            std::fputs("\nrecording written to ", stderr);

        if (path.empty())
            std::fputs("<the installed sink>", stderr);
        else
            std::fwrite(path.data(), 1, size_t(path.size()), stderr);
        std::fputc('\n', stderr);
    }

    std::fputs("====================================================\n", stderr);
    std::fflush(stderr);

    // _Exit rather than exit: running static destructors would mean joining the threads that are stuck.
    std::_Exit(4);
}

nx::impl::run_watchdog::run_watchdog(double quiet_secs,
                                     double deadline_secs,
                                     void (*report)(watchdog_reason reason, double secs))
{
    if (quiet_secs <= 0 && deadline_secs <= 0)
        return;

    _state = cc::make_unique<state>();
    _state->quiet_secs = quiet_secs;
    _state->deadline_secs = deadline_secs;
    _state->started_secs = cc::current_time_steady_secs();
    _state->report = report != nullptr ? report : &report_hung_run;
    _state->last.lock(
        [](state::progress& p)
        {
            p.seen = g_heartbeat.load(cc::memory_order_relaxed);
            p.changed_secs = cc::current_time_steady_secs();
        });

#if CC_HAS_THREADS && !defined(__EMSCRIPTEN__)
    // Not started under wasm even with threads: the run is stepped from the host loop, which calls poll() instead.
    _state->thread = cc::native_thread::start(
        [this]
        {
            cc::set_current_thread_name("nexus watchdog");

            // as often as the shorter of the two budgets asks, and never less than a poll a second
            auto poll_interval = poll_secs;
            for (auto const budget : {_state->quiet_secs, _state->deadline_secs})
                if (budget > 0)
                    poll_interval = cc::min(poll_interval, budget);
            while (!_state->stop.wait_for(_state->wake, poll_interval, [](bool const& stop) { return stop; }))
                poll();
        });
#endif
}

nx::impl::run_watchdog::~run_watchdog()
{
    if (_state == nullptr)
        return;

#if CC_HAS_THREADS && !defined(__EMSCRIPTEN__)
    _state->stop.lock([](bool& stop) { stop = true; });
    _state->wake.notify_all();
    _state->thread.join();
#endif
}

void nx::impl::run_watchdog::poll()
{
    if (_state == nullptr)
        return;

    auto const now = cc::current_time_steady_secs();

    // the deadline first: a run still making progress reaches it too, and gets its report while it can still write one
    if (_state->deadline_secs > 0 && !_state->deadline_reported && now - _state->started_secs >= _state->deadline_secs)
    {
        _state->deadline_reported = true;
        _state->report(watchdog_reason::deadline, now - _state->started_secs);
        return;
    }
    if (_state->quiet_secs <= 0)
        return;

    auto const beat = g_heartbeat.load(cc::memory_order_relaxed);

    auto quiet = 0.0;
    auto const due = _state->last.lock(
        [&](state::progress& p)
        {
            if (beat != p.seen)
            {
                p.seen = beat;
                p.changed_secs = now;
                return false;
            }

            quiet = now - p.changed_secs;
            if (quiet < _state->quiet_secs)
                return false;

            // The next report comes after another full budget, not on every poll.
            p.changed_secs = now;
            return true;
        });

    if (due)
        _state->report(watchdog_reason::quiet, quiet);
}
