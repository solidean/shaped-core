#include "execute.hh"

#include <clean-core/algorithm/sort.hh>
#include <clean-core/common/assert-handler.hh>
#include <clean-core/common/assert.hh>
#include <clean-core/common/hash.hh>
#include <clean-core/common/log.hh>
#include <clean-core/common/macros.hh> // CC_HAS_THREADS
#include <clean-core/common/time.hh>
#include <clean-core/common/utility.hh>
#include <clean-core/container/span.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/error/exception_base.hh>
#include <clean-core/math/random.hh>
#include <clean-core/memory/unique_ptr.hh>
#include <clean-core/platform/resource_limits.hh>
#include <clean-core/platform/stacktrace.hh> // the releases SC_ASYNC_AMBIENT_TRACE reports
#include <clean-core/record/async_scope.hh>
#include <clean-core/record/value.hh>
#include <clean-core/string/format.hh>
#include <clean-core/string/print.hh>
#include <clean-core/string/string.hh>
#include <clean-core/thread/async.hh>
#include <clean-core/thread/async_ambient.hh>
#include <clean-core/thread/async_mutex.hh>
#include <clean-core/thread/async_thread_pool.hh>
#include <clean-core/thread/atomic.hh>
#include <clean-core/thread/impl/async_parker.hh>
#include <clean-core/thread/impl/async_tls.hh>
#include <clean-core/thread/mutex.hh>
#include <clean-core/thread/thread.hh>
#include <clean-core/thread/thread_bound_scheduler.hh>
#include <clean-core/thread/thread_pump.hh>
#include <nexus/args/ambient.hh>
#include <nexus/async-test.hh> // the submit_test_async seam an ASYNC_TEST body reaches us through
#include <nexus/fwd.hh>        // also what puts the bare sized aliases in scope inside nx
#include <nexus/impl/rec_session.hh>
#include <nexus/impl/watchdog.hh>
#include <nexus/tests/check.hh>
#include <nexus/tests/check_divert.hh>
#include <nexus/tests/entry.hh>
#include <nexus/tests/export/runner_report.hh>
#include <nexus/tests/impl/test_ambient.hh>
#include <nexus/tests/invoke_tests.hh>
#include <nexus/tests/section.hh>
#include <nexus/tests/seed.hh>
#include <nexus/tests/thorough.hh>
#include <nexus/tests/thread_scope.hh>

#include <string>        // std::string: key type for the std::unordered_map below
#include <unordered_map> // std::unordered_map: cc::map has landed, this has not migrated yet

using namespace cc::primitive_defines;


/// The graph an ASYNC_TEST body hands back.
/// Opaque to every header, so only this file ever names an async type on the declaration path.
struct nx::impl::async_test_sink
{
    cc::shared_async<cc::unit> root;
    cc::shared_async<int> command_root; // an ASYNC_COMMAND's body, whose value is the exit status
};

namespace
{
// Defined beside execute_tests; declared here so a test's context can point at its phase's locks.
struct phase_locks;
} // namespace

// In nx::impl rather than an anonymous namespace only so section.hh's opener can name them.
struct nx::impl::test_section
{
    std::unordered_map<std::string, cc::unique_ptr<test_section>> subsections;
    cc::vector<test_section*> subsections_ordered;

    test_section* next_open_section = nullptr;
    bool is_done = false;
    int last_visited_in_exec = -1;
    cc::source_location location;
    cc::string name;

    // associated stats
    int executed_checks = 0;
    int failed_checks = 0;
    cc::vector<test_error> errors;
    double duration_seconds = 0.0;

    // accumulates stats for non-leaf sections
    // Adds errors for "no checks" and "unreachable subsections", computes is_considered_failing, and populates the result with both.
    // `require_checks` says whether an empty section — no CHECK/REQUIRE anywhere below it — counts as a failure.
    // True for a normal test, where no assertions is almost always a bug; false for a manual test or benchmark, which legitimately only prints.
    void finalize_section_to(test_execution::section& sec, bool require_checks) const
    {
        sec.name = name;
        sec.location = location;
        sec.is_considered_failing = false;
        sec.executed_checks = executed_checks;
        sec.failed_checks = failed_checks;
        sec.errors = errors;
        sec.duration_seconds = duration_seconds;

        // populate and aggregate subsections
        for (auto subsec : subsections_ordered)
        {
            auto& ssec = sec.subsections.emplace_back();
            subsec->finalize_section_to(ssec, require_checks);

            // accumulate
            sec.executed_checks += ssec.executed_checks;
            sec.failed_checks += ssec.failed_checks;
            sec.duration_seconds += ssec.duration_seconds;
            for (auto const& e : ssec.errors)
                sec.errors.push_back(e);
            sec.is_considered_failing |= ssec.is_considered_failing;

            // unreachable section
            if (is_done && !subsec->is_done)
            {
                sec.errors.push_back(test_error{
                    .expr = "unreachable section",
                    .location = subsec->location,
                    .extra_lines = {},
                    .expanded = cc::format("section \"{}\" was discovered but unreachable from parent", subsec->name),
                });
                sec.is_considered_failing = true;
            }
        }

        // we record missing CHECK/REQUIRE for _all_ sections, even intermediate ones
        if (require_checks && sec.executed_checks == 0)
        {
            sec.errors.push_back(test_error{
                .expr = "no CHECK/REQUIRE",
                .location = location,
                .extra_lines = {"This is often a bug and can be silenced via CHECK(true)"},
                .expanded = "test did not contain CHECK/REQUIRE",
            });
            sec.is_considered_failing = true;
        }

        // final checks
        sec.is_considered_failing |= sec.failed_checks > 0;
        sec.is_considered_failing |= !errors.empty();
    }
};

struct nx::impl::test_context
{
    nx::test_execution* execution = nullptr;

    // This test's entry in the in-flight table, or -1 when the table was full.
    int in_flight_slot = -1;
    // Started under no other test: neither a dispatched child nor a nested run's test, so it bounds the report's coverage.
    bool top_level = false;
    nx::test_schedule_config const* config = nullptr;
    cc::unique_ptr<test_section> root_section;
    cc::vector<test_section*> curr_section;

    // The effective set of allowed section paths for this context (an instance's grouped alias-fragment paths,
    // or the run-global config.section_filters as one scope). A section/dispatch runs if it matches ANY scope.
    // A dispatched child inherits the reduced subset consistent with its path (see invoke_tests). Spans point
    // into storage that outlives the run (the execution's instance, the config, or the dispatcher's locals).
    cc::span<cc::vector<cc::string> const> section_scopes;

    // How many leading scope segments this context's path already consumed (see run_test_body): a nested
    // dispatched child starts matching sections at scope[filter_offset].
    int filter_offset = 0;

    // What nx::test_seed() answers inside this test.
    u64 seed = 0;

    // current stats — the test thread's own, so plain and unsynchronized
    int executed_checks = 0;
    int failed_checks = 0;
    cc::vector<test_error> errors;

    // Failures across the WHOLE test, which failed_checks cannot answer: that one is exchanged into the leaf section
    // after every section-replay pass, so it counts the pass rather than the test.
    // This is what the failure cap is measured against, so a test with many sections gets one budget rather than one
    // per section.
    // Atomic because the side path counts against the same budget.
    cc::atomic<int> total_failed_checks = {0};

    // Set when the cap promoted a CHECK to a REQUIRE, so the replay loop stops instead of moving to the next section.
    // The throw alone would only end the current pass, which is not what "the test is over" means.
    cc::atomic<bool> aborted_by_failure_cap = {false};

    // Set by a duplicate section or a section closed out of order, before anything throws, and it ends the replay.
    // An async body's throw becomes its node's error, and this is what tells that error apart from a real failure.
    cc::atomic<bool> aborted_by_section_misuse = {false};

    // Checks and metrics reported from anywhere else: a pool worker driving this test's nodes, or a thread it started.
    // Counted on the side rather than in the plain counters above, and filed with them under the pass's leaf when the pass ends.
    // Splitting them this way is what keeps the thread's own path exactly as fast as it was.
    cc::atomic<int> off_thread_executed_checks = {0};
    cc::atomic<int> off_thread_failed_checks = {0};
    cc::mutex<cc::vector<test_error>> off_thread_errors;
    cc::mutex<cc::vector<nx::recorded_metric>> off_thread_metrics;

    // While set, every check reported for this test is tallied here instead — see scoped_test_check_divert.
    cc::atomic<nx::impl::async_check_capture_sink*> check_divert = {nullptr};

    // Set once the test's stats have been finalized, after which nothing more may be recorded here.
    // A check arriving later comes from work that outlived the test, and is reported as an orphan naming it.
    cc::atomic<bool> is_finished = {false};

    // True for an ASYNC_TEST body, which has no thread of its own: any strand of it may open a section.
    bool is_async_body = false;

    // Serializes the section tree, curr_section and leaf_section.
    // A sync body needs none of it, but an async body may reach them from several workers, and only a misuse from two at once.
    cc::mutex<cc::unit> section_guard;

    // Set by a SKIP or a failed REQUIRE that ended a poll by throwing.
    // The async system turns that throw into the node's error, and it propagates up the graph an ASYNC_TEST body awaited.
    // That error is the abort the check asked for, already recorded, so finish_async_pass must not report it again.
    // Per pass: cleared before each body runs.
    cc::atomic<bool> aborted_by_check_throw = {false};

    // Why a SKIP ended the body; the first one wins.
    // Behind a mutex because an async body may skip on any worker.
    cc::mutex<cc::string> skip_reason;

    // Whether this pass ended in a SKIP; per pass, cleared before each body runs.
    cc::atomic<bool> pass_skipped = {false};

    // The passes that ran a leaf without skipping, which decide whether the test as a whole is reported skipped.
    // A pass that only re-ran the root with every section done does not count: it is the replay looking for siblings.
    int unskipped_passes = 0;

    // The exclusion locks of the phase this test runs in, which an async invocation takes a child's tags from.
    // Null outside a phase that has them: a directly driven phase runs its bodies one at a time, so nothing contends.
    phase_locks* locks = nullptr;

    // Serializes appends to execution->nested: two async invocations from one body may finish on different threads.
    cc::mutex<cc::unit> nested_guard;

    // Where --verbose trace lines go: the top-level execution's buffer, shared with every context nested under it.
    // Never null while a body runs.
    cc::string* verbose_sink = nullptr;

    // the first section we close becomes the current "leaf" section
    // after a run, all checks & errors are associated to the current leaf
    test_section* leaf_section = nullptr;

    // The owner id the running pass is recorded under, and the nx::expect_* / nx::allow_* calls made in it.
    // Behind a mutex because an async body declares from whichever worker runs it.
    u64 pass_owner = 0;
    cc::mutex<cc::vector<impl::log_declaration>> log_declarations;

    int exec_count = 0;
};

namespace nx
{
namespace
{
using impl::test_context;
using impl::test_section;

/// How many `execute_tests` calls are on the stack, process-wide.
///
/// Greater than one means nexus is running nexus: a test built a registry of its own and executed it, so the inner
/// run's failures are that test's DATA rather than the run's.
/// Global rather than thread-local because an inner run dispatches its own bodies to whichever threads it likes, and
/// what is being asked is about the process, not about a thread.
cc::atomic<int> g_execution_depth = {0};

/// Whether a check failure reaching the report path belongs to a real run rather than to a simulated one.
[[nodiscard]] bool is_outermost_execution()
{
    return g_execution_depth.load(cc::memory_order_relaxed) <= 1;
}

struct scoped_execution_depth
{
    scoped_execution_depth() { g_execution_depth.fetch_add(1, cc::memory_order_relaxed); }
    ~scoped_execution_depth() { g_execution_depth.fetch_sub(1, cc::memory_order_relaxed); }

    scoped_execution_depth(scoped_execution_depth const&) = delete;
    scoped_execution_depth& operator=(scoped_execution_depth const&) = delete;
};

/// How many checks may fail in one test before the next failing CHECK behaves as a REQUIRE and ends it.
///
/// The point is a readable report rather than a resource limit: past a couple of dozen failures the output is a wall
/// nobody reads, and every further one costs a test_error and a log line to say what is already known.
/// Deliberately not configurable — a run whose verdict changes with a knob is worth less than one whose does not.
constexpr int max_reported_check_failures = 30;

/// The error the cap adds, once per test, at the check that reached it.
test_error too_many_failed_checks(cc::source_location location, int failed)
{
    return test_error{
        .expr = "too many failed checks",
        .location = location,
        .extra_lines = {},
        .expanded = cc::format("stopped after {} failed checks — the rest of this test did not run", failed),
    };
}

// Exception thrown when a REQUIRE fails
struct test_require_failed
{
};

// Exception thrown when a SKIP is encountered
struct test_skipped
{
};

// Exception thrown when a section is opened twice in one pass; the error is recorded before the throw
struct test_duplicate_section
{
};

// Contexts whose BODY this thread is currently inside, innermost last.
// Non-owning: ownership belongs to whoever runs the body, because a body that can suspend outlives any single stack frame.
// Entered once per body poll rather than once per test, so a body resuming on another thread is still recognized as its own there.
//
// This stack answers only "is this MY body".
// LOOKUP of which test a check belongs to goes through the ambient chain (current_context) instead.
// impl/test_ambient.hh has why a stack read is the wrong answer once work runs off the test's own thread.
thread_local cc::vector<test_context*> g_body_stack;

/// Marks the calling thread as running `ctx`'s body for as long as it lives.
struct scoped_body
{
    explicit scoped_body(test_context* ctx) { g_body_stack.push_back(ctx); }
    ~scoped_body() { g_body_stack.remove_back(); }

    scoped_body(scoped_body const&) = delete;
    scoped_body& operator=(scoped_body const&) = delete;
};

/// The test a check reported right here belongs to, or null if there is none.
/// Reads the ambient chain, so it is correct on a pool worker driving this test's nodes, and equally correct when this thread is driving some OTHER test's stolen node.
test_context* current_context()
{
    return static_cast<test_context*>(cc::async_ambient_lookup_ptr(nx::impl::test_ambient_tag()));
}

/// Is a report here part of `ctx`'s own test body — its control flow, its section path, its unsynchronized stats?
///
/// Finer than comparing threads, and deliberately so.
/// A test thread sitting in blocking_get steals and polls OTHER tests' nodes, and those are not its control flow even though they are its thread.
/// Being the innermost body this thread is inside is exactly the condition that excludes them.
bool is_own_test_body(test_context const* ctx)
{
    return !g_body_stack.empty() && g_body_stack.back() == ctx;
}

// What each thread is running right now: read by the crash-context hook report_running_test, and by a failing check to name what it ran beside.
//
// One slot per thread rather than one global: with tests in parallel a single slot names whichever test wrote last, which is exactly the wrong one to blame.
// A crash context may not allocate and may not lock, so the slots are a fixed array.
// A thread claims a free slot the first time it runs a test and frees it when it exits, so the table bounds the threads
// alive at once, not the threads a binary ever starts — a binary that stands up a pool per test starts hundreds.
// A thread that finds no free slot is simply not reported — losing a name in a crash report beats growing a table inside one.
//
// The slot holds the DECLARATION rather than a (pointer, length) pair, because the check reader runs while other threads are still writing.
// One word cannot tear, and a declaration's name outlives the run, so a racing reader sees the previous test or the next one — never a pointer with the wrong length.
constexpr int max_running_test_slots = 64;

struct running_test_slot
{
    cc::atomic<nx::test_declaration const*> declaration = {nullptr};
    cc::atomic<int> section = {0};
    cc::atomic<bool> is_claimed = {false};
};

running_test_slot g_running_tests[max_running_test_slots];

/// This thread's slot, released when the thread exits.
struct running_slot_claim
{
    /// -1 before the first claim, max_running_test_slots when every slot was taken.
    int index = -1;

    running_slot_claim() = default;
    running_slot_claim(running_slot_claim const&) = delete;
    running_slot_claim& operator=(running_slot_claim const&) = delete;
    ~running_slot_claim()
    {
        if (index < 0 || index >= max_running_test_slots)
            return;
        auto& slot = g_running_tests[index];
        slot.declaration.store(nullptr, cc::memory_order_relaxed);
        slot.section.store(0, cc::memory_order_relaxed);
        slot.is_claimed.store(false, cc::memory_order_release);
    }
};
thread_local running_slot_claim g_running_slot;

/// Every test that has begun and not yet ended, whether or not a thread is running it right now.
///
/// The running-test slots above name what each thread is executing, and an ASYNC_TEST that awaits holds no thread.
/// So a report about a run that stopped would name nothing for exactly the hang that is most common; this table is
/// what names it.
/// Claimed and released with one compare-exchange each, so it costs a test nothing it would notice.
constexpr int max_in_flight_tests = 256;
cc::atomic<nx::test_declaration const*> g_in_flight_tests[max_in_flight_tests] = {};

/// Claims a free entry for `decl`, or returns -1 once the table is full, which costs a name in a report and nothing else.
int claim_in_flight(nx::test_declaration const& decl)
{
    for (auto i = 0; i < max_in_flight_tests; ++i)
    {
        nx::test_declaration const* expected = nullptr;
        if (g_in_flight_tests[i].compare_exchange_strong(expected, &decl, cc::memory_order_relaxed))
            return i;
    }
    return -1;
}

/// This thread's crash-context slot, or null once the table is full.
running_test_slot* running_test_slot_for_this_thread()
{
    if (g_running_slot.index < 0)
    {
        g_running_slot.index = max_running_test_slots; // the "no slot" answer, unless a free one turns up below
        for (auto i = 0; i < max_running_test_slots; ++i)
        {
            auto expected = false;
            if (g_running_tests[i].is_claimed.compare_exchange_strong(expected, true, cc::memory_order_acquire))
            {
                g_running_slot.index = i;
                break;
            }
        }
    }
    if (g_running_slot.index >= max_running_test_slots)
        return nullptr;
    return &g_running_tests[g_running_slot.index];
}

/// Publishes what this thread is running, restoring the enclosing test's entry on the way out.
/// Restoring is what keeps a driver named after one of its dispatched children finishes.
struct scoped_running_test
{
    explicit scoped_running_test(running_test_slot* slot) : _slot(slot)
    {
        if (_slot != nullptr)
        {
            _saved_declaration = _slot->declaration.load(cc::memory_order_relaxed);
            _saved_section = _slot->section.load(cc::memory_order_relaxed);
        }
    }
    ~scoped_running_test()
    {
        if (_slot != nullptr)
        {
            _slot->section.store(_saved_section, cc::memory_order_relaxed);
            _slot->declaration.store(_saved_declaration, cc::memory_order_relaxed);
        }
    }

    scoped_running_test(scoped_running_test const&) = delete;
    scoped_running_test& operator=(scoped_running_test const&) = delete;

private:
    running_test_slot* _slot = nullptr;
    nx::test_declaration const* _saved_declaration = nullptr;
    int _saved_section = 0;
};

/// Publishes `decl` (and its section index) as what this thread is running.
void publish_running_test(running_test_slot* slot, nx::test_declaration const& decl, int section)
{
    nx::impl::watchdog_heartbeat();
    if (slot == nullptr)
        return;
    slot->section.store(section, cc::memory_order_relaxed);
    slot->declaration.store(&decl, cc::memory_order_relaxed);
}

/// The tests running on OTHER threads right now, as one annotation line, or empty when this test is alone.
///
/// A snapshot rather than a fact: a slot may change while this walks the table, so a name here means "was running around now".
/// That is the right resolution for the question it answers — which pair collided — and no lock could do better without changing what it measures.
cc::string other_running_tests()
{
    cc::string line;
    for (auto i = 0; i < max_running_test_slots; ++i)
    {
        if (i == g_running_slot.index)
            continue; // this thread's own slot names the failing test itself

        auto const* const decl = g_running_tests[i].declaration.load(cc::memory_order_relaxed);
        if (decl == nullptr || decl->name.empty())
            continue;

        line += line.empty() ? "also running: \"" : ", \"";
        line += decl->name;
        line += '"';
    }
    return line;
}

// Checks that found no test context at all — process-global, because by definition no test owns them.
//
// An unattributable check is an ERROR, not a silent drop: it proved nothing, and silence is exactly how a threaded test rots into a no-op nobody notices.
// It is surfaced twice on purpose.
// Printed the moment it happens, because the run may already be over by the time anything drains this, and drained into the run's result so the policy itself is testable and so the run fails.
cc::atomic<int> g_orphan_checks = {0};
cc::mutex<cc::vector<nx::test_error>> g_orphan_errors;

// Contexts of tests that ended with async work still carrying them.
//
// cc keeps the ambient LINK alive for that work, but the value in it is ours, and freeing it would leave the leaked work reporting into freed memory.
// So a leaking test's context is kept instead of destroyed — deliberately, and bounded by the number of tests that leak, each of which is already failing for it.
cc::mutex<cc::vector<cc::unique_ptr<test_context>>> g_leaked_contexts;

// When non-null, check results are tallied here instead of being recorded on the active test
// (see nx::impl::scoped_check_capture). Only the innermost installed sink is active.
thread_local nx::impl::check_capture_sink* g_check_capture = nullptr;
// The test that installed g_check_capture, or null where none runs; only its checks are captured.
thread_local void const* g_check_capture_owner = nullptr;

// Does one scope (a single filter path) permit `section_name` opening at the current section path?
bool scope_allows(cc::span<test_section* const> curr_section,
                  cc::string_view section_name,
                  cc::span<cc::string const> scope,
                  int filter_offset)
{
    // A dispatched child's path already consumed `filter_offset` leading segments — the dispatch group plus the child name — so its own sections match the remainder.
    // Consumed past the end means everything below is allowed.
    if (filter_offset >= scope.size())
        return true;
    auto const filter = scope.subspan(filter_offset);

    // index 0 is the root, which carries no filterable name
    auto const path = curr_section.subspan(1);

    auto const check_size = cc::min(path.size(), filter.size());
    for (isize i = 0; i < check_size; ++i)
    {
        if (path[i]->name != filter[i])
            return false;
    }

    // sections past the current path must match the next filter element
    if (path.size() < filter.size())
    {
        if (section_name != filter[path.size()])
            return false;
    }

    return true;
}

// A section is allowed if it matches ANY scope (OR semantics). No scopes ⇒ everything is allowed.
bool is_section_allowed(cc::span<test_section* const> curr_section,
                        cc::string_view section_name,
                        cc::span<cc::vector<cc::string> const> section_scopes,
                        int filter_offset)
{
    if (section_scopes.empty())
        return true;

    for (auto const& scope : section_scopes)
        if (scope_allows(curr_section, section_name, scope, filter_offset))
            return true;

    return false;
}

/// Build a context for one execution — the caller owns it, and installs it as the ambient, which is what makes it findable.
cc::unique_ptr<test_context> test_execute_begin(nx::test_execution& execution,
                                                nx::test_schedule_config const& config,
                                                cc::span<cc::vector<cc::string> const> section_scopes,
                                                int filter_offset)
{
    // Filled field by field rather than with a designated initializer: the off-thread spill makes test_context immovable, so it has to be built in place.
    auto owned = cc::make_unique<test_context>();
    auto& ctx = *owned;
    ctx.execution = &execution;
    ctx.config = &config;
    ctx.root_section = cc::make_unique<test_section>();
    ctx.section_scopes = section_scopes;
    ctx.filter_offset = filter_offset;
    ctx.root_section->location = execution.instance.declaration->location;
    ctx.curr_section.push_back(ctx.root_section.get());
    ctx.in_flight_slot = claim_in_flight(*execution.instance.declaration);

    // The ambient here is still the DISPATCHING test's context — this one is installed by the caller, just after us.
    // So a nested execution inherits its ancestor's sink, and only a top-level one owns a buffer.
    auto const* const parent = current_context();
    ctx.verbose_sink = parent != nullptr ? parent->verbose_sink : &execution.verbose_output;
    ctx.top_level = parent == nullptr && is_outermost_execution();
    if (ctx.top_level)
        nx::impl::note_coverage_begin(execution.instance.declaration);

    // Pinned when the declaration says so; otherwise from the name, never the position, so a filtered re-run reproduces it.
    // A dispatched child derives from its driver's seed and its group, since the same invocable may run under several drivers.
    auto const& decl = *execution.instance.declaration;
    auto const name_hash
        = [](u64 base, cc::string_view text) { return cc::make_hash_of_bytes(cc::as_bytes(text), base); };
    if (decl.test_config.seed != 0)
        ctx.seed = u64(decl.test_config.seed);
    else if (parent != nullptr && !execution.invocation_group.empty())
        ctx.seed = cc::hash_finalize(name_hash(name_hash(parent->seed, execution.invocation_group), decl.name));
    else
        ctx.seed = cc::hash_finalize(name_hash(config.seed, decl.name));

    return owned;
}

/// Finalize `owned` into its execution and drop it.
/// The ambient scope naming this context is already gone by the time we run, precisely so nothing can look it up while it is being destroyed.
///
/// `keep_alive` is set when async work outlived the test and still carries a link naming this context.
/// It is then kept rather than destroyed, so that work reports an orphan instead of writing into freed memory.
void test_execute_end(cc::unique_ptr<test_context> owned, bool keep_alive)
{
    CC_ASSERT(owned != nullptr, "should always have a context to finalize");

    auto& ctx = *owned;
    CC_ASSERT(ctx.execution != nullptr, "should always have a valid execution");

    // Every pass already filed its side reports under its leaf, so what is left here arrived after the last pass ended.
    // There is no pass left to blame it on, so it goes to the root.
    ctx.root_section->executed_checks += ctx.off_thread_executed_checks.exchange(0, cc::memory_order_acq_rel);
    ctx.root_section->failed_checks += ctx.off_thread_failed_checks.exchange(0, cc::memory_order_acq_rel);
    ctx.off_thread_errors.lock(
        [&](cc::vector<test_error>& errors)
        {
            ctx.root_section->errors.push_back_range(cc::move(errors));
            errors.clear(); // push_back_range moves the elements out but leaves the husks behind
        });
    ctx.off_thread_metrics.lock(
        [&](cc::vector<nx::recorded_metric>& metrics)
        {
            ctx.execution->metrics.push_back_range(cc::move(metrics));
            metrics.clear();
        });

    // Only a normal test must contain a CHECK/REQUIRE; a manual test, a benchmark or a PGO benchmark may legitimately have none.
    // A driver that dispatches parametrized tests (nested non-empty) is exempt too, since its assertions live in the dispatched children rather than its own body.
    bool const require_checks = ctx.execution->instance.declaration->test_config.bucket == config::test_bucket::normal
                             && ctx.execution->nested.empty();
    ctx.root_section->finalize_section_to(ctx.execution->root, require_checks);
    // A test is skipped when nothing in it ran but skips; one whose other sections ran passes or fails on them.
    auto reason = ctx.skip_reason.lock([](cc::string& r) { return cc::move(r); });
    ctx.execution->skip_reason = ctx.unskipped_passes == 0 ? cc::move(reason) : cc::string();

    ctx.is_finished.store(true, cc::memory_order_release);
    if (ctx.top_level)
        nx::impl::note_coverage_end();
    if (ctx.in_flight_slot >= 0)
        g_in_flight_tests[ctx.in_flight_slot].store(nullptr, cc::memory_order_relaxed);
    nx::impl::watchdog_heartbeat();

    if (keep_alive)
        g_leaked_contexts.lock([&](cc::vector<cc::unique_ptr<test_context>>& kept) { kept.push_back(cc::move(owned)); });
}

/// Reset what one section-replay pass tracks, before the body runs again.
/// Nothing of the test may be running while this does, which both drivers guarantee by calling it between passes.
void begin_pass(test_context& ctx)
{
    ctx.exec_count++;
    ctx.pass_owner = u64(nx::impl::new_pass_owner());
    // The scheduled test this pass counts for, as a file access's context does: a dispatched child counts for its driver.
    auto const* const exec = ctx.execution;
    nx::impl::note_pass_owner(ctx.pass_owner, exec != nullptr && exec->invocation_group.empty()
                                                  ? exec->instance.declaration
                                                  : nx::impl::current_slot_declaration());
    ctx.log_declarations.lock([](cc::vector<impl::log_declaration>& d) { d.clear(); });
    ctx.leaf_section = nullptr;
    ctx.root_section->next_open_section = nullptr;
    ctx.aborted_by_check_throw.store(false, cc::memory_order_release);
    ctx.pass_skipped.store(false, cc::memory_order_release);
}

/// Whether a passing test's recording must wait for the log rule, which may still fail it at the end of the run.
///
/// A test that opted in with `recorded` always waits: it asked for its events, and there are few of them.
/// Under `--record` only a test with a warning already kept waits, since holding every passing test's chunks until the
/// run ends would fill the pool; a record still in a thread's buffer at this point is the case that loses its dump.
[[nodiscard]] bool awaits_log_verdict(nx::test_execution const& execution)
{
    if (execution.instance.declaration->test_config.recorded)
        return true;

    auto owners = cc::vector<u64>();
    for (auto const& pass : execution.log_passes)
        owners.push_back(pass.owner);
    return nx::impl::has_log_records(owners);
}

/// The async work still carrying a test's context as a pass ends, and what the build could learn about who holds it.
struct leftover_work
{
    /// Holders beyond the test's own reference.
    i32 outstanding = 0;
    /// With CC_ASYNC_AMBIENT_TRACE, whether they let go within the wait, and the stack of each release from the count on.
    cc::vector<cc::string> detail;
};

#if CC_ASYNC_AMBIENT_TRACE
/// How long a pass with leftover work waits for it to let go, so the report names who held it.
/// A straggler lets go within microseconds; a real leak waits it out, and nexus' own tests hold several on purpose.
constexpr double leftover_watch_secs = 0.25;

/// The releases of a test's link from its count on, each with the stack it came from.
struct leftover_watch
{
    struct release
    {
        i32 left = 0;
        cc::stacktrace stack;
    };
    cc::mutex<cc::vector<release>> releases;
};

/// The watch's hook: captures the stack and nothing else, since it may run under an async node's lock.
/// Rendering waits for the unwatch, outside any release.
void record_leftover_release(void const*, i32 left, void* user)
{
    auto stack = cc::stacktrace::current(1);
    static_cast<leftover_watch*>(user)->releases.lock([&](cc::vector<leftover_watch::release>& r)
                                                      { r.push_back({.left = left, .stack = cc::move(stack)}); });
}
#endif

/// With CC_ASYNC_AMBIENT_TRACE, records every holder of a test's context while it lives, so a leftover names its holder.
struct holder_tracking
{
    explicit holder_tracking(void const* head) : _head(head) { (void)cc::async_ambient_track_holders(head); }
    ~holder_tracking() { cc::async_ambient_untrack_holders(_head); }

    holder_tracking(holder_tracking const&) = delete;
    holder_tracking& operator=(holder_tracking const&) = delete;

private:
    void const* _head = nullptr;
};

/// When the run began, for --stop-after; execute_tests anchors it before any test starts.
double& run_started_at()
{
    static auto started = 0.0;
    return started;
}

/// Whether --stop-after's time is up, so no further test starts.
[[nodiscard]] bool is_past_stop_after(nx::test_schedule_config const& config)
{
    return config.stop_after_secs > 0.0 && cc::current_time_steady_secs() - run_started_at() >= config.stop_after_secs;
}

/// When the run's first check failed, in steady milliseconds, or 0 before one has; for --fail-grace.
cc::atomic<i64> g_first_failure_ms = 0;

void note_failure_for_fail_grace()
{
    auto expected = i64(0);
    auto const now = cc::max(i64(cc::current_time_steady_secs() * 1000.0), i64(1));
    (void)g_first_failure_ms.compare_exchange_strong(expected, now, cc::memory_order_relaxed);
}

/// Whether a check failed at least --fail-grace seconds ago, so no further test starts.
[[nodiscard]] bool is_past_fail_grace(nx::test_schedule_config const& config)
{
    auto const first = g_first_failure_ms.load(cc::memory_order_relaxed);
    return config.fail_grace_secs > 0.0 && first > 0
        && cc::current_time_steady_secs() - f64(first) / 1000.0 >= config.fail_grace_secs;
}

/// Counts the work still carrying `head` beyond its owner's reference.
/// With CC_ASYNC_AMBIENT_TRACE, leftover work is watched for leftover_watch_secs, and each release it makes is reported with its stack.
/// The wait does not change the verdict: work there at the count failed the pass, whether it let go a microsecond later or never.
[[nodiscard]] leftover_work count_leftover_work(void const* head)
{
    auto result = leftover_work();
#if CC_ASYNC_AMBIENT_TRACE
    // Armed before the count, so a release right after it is seen; one just before it may be reported too.
    auto watch = leftover_watch();
    auto const watching = cc::async_ambient_watch_releases(head, record_leftover_release, &watch);
    result.outstanding = cc::async_ambient_outstanding(head);
    if (!watching)
        return result;
    if (result.outstanding == 0)
    {
        cc::async_ambient_unwatch_releases(head);
        return result;
    }

    // Yielded rather than slept: what this catches mostly lets go within microseconds, and a sleep's tick is milliseconds.
    // Work homed on this very thread is pumped meanwhile, so it runs and lets go where it would; an unthreaded build homes
    // all of its work here, and without the pump a holder there would read as held with no stack to name it.
    auto const started = cc::current_time_steady_secs();
    while (cc::async_ambient_outstanding(head) > 0 && cc::current_time_steady_secs() - started < leftover_watch_secs)
    {
        cc::thread_pump_all();
        cc::this_thread_yield();
    }
    auto const waited_ms = (cc::current_time_steady_secs() - started) * 1000.0;
    auto const still_held = cc::async_ambient_outstanding(head);
    cc::async_ambient_unwatch_releases(head);

    if (still_held > 0)
        result.detail.push_back(
            cc::format("{} of them still held it after {:.0f} ms (SC_ASYNC_AMBIENT_TRACE)", still_held, waited_ms));
    else
        result.detail.push_back(cc::format("all of them let go within {:.3f} ms (SC_ASYNC_AMBIENT_TRACE)", waited_ms));
    for (auto const& stack : cc::async_ambient_tracked_holders(head))
    {
        result.detail.push_back("still held, by what took it here:");
        result.detail.push_back(stack);
    }
    watch.releases.lock(
        [&](cc::vector<leftover_watch::release>& releases)
        {
            for (auto const& r : releases)
            {
                result.detail.push_back(cc::format("released, {} holder(s) left, by:", r.left));
#if CC_HAS_STACKTRACE
                result.detail.push_back(cc::to_string(r.stack));
#else
                result.detail.push_back("  <no stack: this toolchain has no <stacktrace>>");
#endif
            }
        });
#else
    result.outstanding = cc::async_ambient_outstanding(head);
#endif
    return result;
}

/// Record that a test ended a pass with async work still carrying its context.
///
/// That work will run during a LATER pass or test and report there, so it is interference rather than cleanup someone else will do.
/// Reported as a failure naming this test, which is the policy cc deliberately leaves to us.
void note_leaked_async_work(test_context& ctx, nx::test_declaration const& decl, leftover_work const& leftover)
{
    auto const outstanding = leftover.outstanding;
    // Said on the console as well, as a failed check is: the run's summary names only the test, not why it failed.
    // The detail too, since a failure's report shows its expanded line alone; SC_ASYNC_AMBIENT_TRACE's stacks are read here.
    if (is_outermost_execution())
    {
        CC_LOG_ERROR("\"{}\" left async work running — {} async item(s) still carry its context; await or cancel them",
                     decl.name, outstanding);
        for (auto const& line : leftover.detail)
            CC_LOG_ERROR("  {}", line);
    }
    ctx.off_thread_failed_checks.fetch_add(1, cc::memory_order_relaxed);
    ctx.off_thread_errors.lock(
        [&](cc::vector<test_error>& errors)
        {
            auto lines = cc::vector<cc::string>{"the work carries this test's context and would report into its next "
                                                "section or the next test's run — await or cancel it"};
            for (auto const& line : leftover.detail)
                lines.push_back(line);
            errors.push_back(test_error{
                .expr = cc::format("\"{}\" left async work running", decl.name),
                .location = decl.location,
                .extra_lines = cc::move(lines),
                .expanded = cc::format("{} async item(s) still carry this test's context", outstanding),
            });
        });
}

/// Appends the indices leading from `at` to `target` through `subsections_ordered`, which is the order the finalized tree keeps.
bool find_section_path(test_section const& at, test_section const& target, cc::vector<int>& path)
{
    if (&at == &target)
        return true;
    for (auto i = 0; i < int(at.subsections_ordered.size()); ++i)
    {
        path.push_back(i);
        if (find_section_path(*at.subsections_ordered[i], target, path))
            return true;
        path.remove_back();
    }
    return false;
}

/// File the pass that just ended under its leaf, and say whether another one runs.
///
/// Everything the pass reported belongs to it, whoever reported it: the body's own plain counters and the side path both.
/// `leftover` is the async work still carrying the test's link now that the pass's body is gone; any at all
/// fails this pass and ends the test, since that work would otherwise report into the next pass's leaf.
[[nodiscard]] bool end_pass(test_context& ctx,
                            nx::test_declaration const& decl,
                            double pass_started_at,
                            leftover_work const& leftover)
{
    if (leftover.outstanding > 0)
        note_leaked_async_work(ctx, decl, leftover);

    auto* const sec = ctx.leaf_section != nullptr ? ctx.leaf_section : ctx.root_section.get();
    sec->duration_seconds = cc::current_time_steady_secs() - pass_started_at;
    sec->executed_checks
        = cc::exchange(ctx.executed_checks, 0) + ctx.off_thread_executed_checks.exchange(0, cc::memory_order_acq_rel);
    sec->failed_checks
        = cc::exchange(ctx.failed_checks, 0) + ctx.off_thread_failed_checks.exchange(0, cc::memory_order_acq_rel);
    sec->errors = cc::exchange(ctx.errors, {});
    ctx.off_thread_errors.lock(
        [&](cc::vector<test_error>& errors)
        {
            sec->errors.push_back_range(cc::move(errors));
            errors.clear(); // push_back_range moves the elements out but leaves the husks behind
        });

    // The leaf's path, as the finalized tree will index it, so the run can file a log verdict there later.
    auto pass = impl::log_pass{.owner = ctx.pass_owner};
    find_section_path(*ctx.root_section, *sec, pass.section_path);
    pass.declarations
        = ctx.log_declarations.lock([](cc::vector<impl::log_declaration>& d) { return cc::exchange(d, {}); });
    ctx.execution->log_passes.push_back(cc::move(pass));

    // A SKIP inside a section ends that section alone, and it closed as done on the way out.
    // The sections after it were never reached, so nothing knows of them yet: one more pass runs past it to find them.
    // That pass ends the replay itself if it finds none, since its leaf is then the root.
    auto const skipped = ctx.pass_skipped.load(cc::memory_order_acquire);
    auto const in_section = sec != ctx.root_section.get();
    auto const only_replayed_root = !in_section && !ctx.root_section->subsections_ordered.empty();
    if (!skipped && !only_replayed_root)
        ++ctx.unskipped_passes;

    // no new sections to execute? then the root is done, which is also what keeps it from reporting itself unreachable
    auto const explored = ctx.root_section->next_open_section == nullptr && !(skipped && in_section);
    if (explored)
        ctx.root_section->is_done = true;

    // The cap and a section misuse end the TEST, not just the pass that hit them.
    // A bare throw would unwind this pass and the replay would go on to the next section.
    auto const stopped = leftover.outstanding > 0 || ctx.aborted_by_failure_cap.load(cc::memory_order_acquire)
                      || ctx.aborted_by_section_misuse.load(cc::memory_order_acquire);
    return !explored && !stopped;
}

// Operator to string conversion
char const* op_to_string(impl::cmp_op op)
{
    using namespace impl;
    switch (op)
    {
    case cmp_op::none:
        return "";
    case cmp_op::less:
        return "<";
    case cmp_op::less_equal:
        return "<=";
    case cmp_op::greater:
        return ">";
    case cmp_op::greater_equal:
        return ">=";
    case cmp_op::equal:
        return "==";
    case cmp_op::not_equal:
        return "!=";
    case cmp_op::throws:
        return "throws";
    case cmp_op::throws_as:
        return "throws_as";
    case cmp_op::assert_fail:
        return "assert_fail";
    case cmp_op::asserts:
        return "asserts";
    case cmp_op::skip:
        return "skip";
    }
    return "?";
}

// The one-line failure text: what the op has to say, then every user annotation appended.
// Both report_check_result paths (capture sink and real test context) go through this, so the two cannot
// drift apart again — appending here is also what carries annotations into the JUnit body and the Catch2
// <Expanded> element without either exporter knowing about them.
cc::string render_expanded(impl::check_result const& r)
{
    using namespace impl;

    cc::string expanded;
    switch (r.op)
    {
    case cmp_op::none:
        expanded = cc::format("'{}' failed", r.expr);
        break;

    case cmp_op::less:
    case cmp_op::less_equal:
    case cmp_op::greater:
    case cmp_op::greater_equal:
    case cmp_op::equal:
    case cmp_op::not_equal:
        if (r.operands_captured)
            expanded = cc::format("{} {} {}", r.lhs, op_to_string(r.op), r.rhs);
        else
            expanded = "(could not capture expressions)";
        break;

    case cmp_op::throws:
        expanded = r.diagnostic.empty() ? cc::string("expression did not throw an exception (but should have)")
                                        : r.diagnostic;
        break;

    case cmp_op::throws_as:
        expanded = r.diagnostic.empty()
                     ? cc::string("expression did not throw an exception (but should have) or threw the wrong type")
                     : r.diagnostic;
        break;

    case cmp_op::assert_fail:
        expanded = r.diagnostic.empty() ? cc::string("assertion failed during test") : r.diagnostic;
        break;

    case cmp_op::asserts:
        expanded = r.diagnostic.empty() ? cc::string("assertion should have failed (but did not)") : r.diagnostic;
        break;

    case cmp_op::skip:
        CC_UNREACHABLE("skip should not produce a test error");
    }

    for (auto const& line : r.extra_lines)
        if (!line.empty())
        {
            expanded += " | ";
            expanded += line;
        }

    return expanded;
}

/// Records why a SKIP ended the test, read off the note `SKIP("…")` attaches; a bare SKIP() has no reason to give.
void record_skip_reason(test_context& ctx, impl::check_result const& result)
{
    auto reason = cc::string("skipped");
    for (auto const& line : result.extra_lines)
    {
        if (line.starts_with("note: ") && line != "note: test succeeded")
        {
            reason = cc::string(line.subview({.start = 6, .end = line.size()}));
            break;
        }
    }
    ctx.skip_reason.lock(
        [&](cc::string& r)
        {
            if (r.empty())
                r = cc::move(reason);
        });
    ctx.pass_skipped.store(true, cc::memory_order_release);
}

/// Tally a check that did not come from `ctx`'s own test body, and decide whether it may abort by throwing.
///
/// The counters are the easy half.
/// The hard half is REQUIRE/SKIP, which abort by throwing: inside a poll that throw is contained and correctly terminates the node,
/// but on a thread the test merely started there is no handler between here and the thread function, so it would terminate the process instead.
/// There it degrades to a recorded failure — the only choice that does not trade a reported failure for a dead run.
void report_off_thread_check_result(test_context& ctx, impl::check_result result)
{
    ctx.off_thread_executed_checks.fetch_add(1, cc::memory_order_relaxed);

    bool const is_skip = result.op == impl::cmp_op::skip;
    auto const is_failure = !is_skip && !result.passed;
    auto const location = result.location;
    auto total_failed = 0;
    if (is_failure)
    {
        ctx.off_thread_failed_checks.fetch_add(1, cc::memory_order_relaxed);
        total_failed = ctx.total_failed_checks.fetch_add(1, cc::memory_order_relaxed) + 1;

        auto expanded = render_expanded(result);
        ctx.off_thread_errors.lock(
            [&](cc::vector<test_error>& errors)
            {
                errors.push_back(test_error{
                    .expr = cc::move(result.expr),
                    .location = result.location,
                    .extra_lines = cc::move(result.extra_lines),
                    .expanded = cc::move(expanded),
                });
            });
    }

    if (!cc::async_is_polling())
        return; // nothing would catch the throw, so neither a REQUIRE nor the failure cap may abort here

    // The same whole-test budget the own-body path spends; see report_check_result.
    auto const capped
        = is_failure && result.kind != impl::check_kind::require && total_failed >= max_reported_check_failures;
    if (capped && !ctx.aborted_by_failure_cap.exchange(true, cc::memory_order_acq_rel))
        ctx.off_thread_errors.lock([&](cc::vector<test_error>& errors)
                                   { errors.push_back(too_many_failed_checks(location, total_failed)); });

    auto const aborts = is_skip || (is_failure && result.kind == impl::check_kind::require) || capped;
    if (!aborts)
        return;

    // Marked BEFORE the throw: the node's error it becomes is how the abort reaches the test's root, and finish_async_pass reads this to tell it apart from a real failure.
    ctx.aborted_by_check_throw.store(true, cc::memory_order_release);
    if (is_skip)
    {
        record_skip_reason(ctx, result);
        throw test_skipped{};
    }
    throw test_require_failed{};
}

/// Record a check that belongs to no test, and say so on stderr right away.
/// Never throws: there is no test to abort, and no handler to abort into.
/// `why` explains which flavour of unattributable this is, since "no test at all" and "a test that already ended" are different mistakes.
void report_orphan_check(impl::check_result result, cc::string_view why)
{
    g_orphan_checks.fetch_add(1, cc::memory_order_relaxed);

    auto expanded = render_expanded(result);
    cc::eprintln("nexus: unattributed check at {}: {} ({})", nx::impl::site_text(result.location), expanded, why);

    g_orphan_errors.lock(
        [&](cc::vector<nx::test_error>& errors)
        {
            errors.push_back(nx::test_error{
                .expr = cc::move(result.expr),
                .location = result.location,
                .extra_lines = {cc::string(why)},
                .expanded = cc::move(expanded),
            });
        });
}

/// A failing CC_ASSERT reports exactly as a failing REQUIRE does.
/// Attribution is the ambient context's, not the thread's, so this is correct on a pool worker as well as on the test's own thread.
void report_assert_as_check(cc::impl::assertion_info const& info)
{
    nx::impl::report_check_result({
        .kind = impl::check_kind::require,
        .op = impl::cmp_op::assert_fail,
        .expr = info.expression,
        .passed = false,
        .diagnostic = info.message,
        .location = info.location,
    });
}

/// Install that handler on the thread running a test body.
auto scoped_test_assertion_handler()
{
    return cc::impl::scoped_assertion_handler(&report_assert_as_check);
}

/// Run one scheduled instance's body to completion, resolving its effective section scopes first.
///
/// Effective scopes: the instance's own grouped set (alias-expanded), else the run-global -c path presented as a single scope, else none (run everything).
/// The storage is built here rather than at schedule time, so it lives exactly as long as the body call it feeds.
void run_scheduled_instance(nx::test_execution& execution, nx::test_schedule_config const& config)
{
    cc::vector<cc::vector<cc::string>> global_scope;
    cc::span<cc::vector<cc::string> const> section_scopes;
    if (!execution.instance.section_scopes.empty())
        section_scopes = execution.instance.section_scopes;
    else if (!config.section_filters.empty())
    {
        global_scope.push_back(config.section_filters);
        section_scopes = global_scope;
    }

    nx::impl::run_test_body(
        execution, config, [&] { execution.instance.declaration->function(); }, section_scopes,
        /*filter_offset=*/0);
}

/// What one ASYNC_TEST carries across the polls of its wrapper node.
/// Names the pass about to run under its owner, so a recording can say which test an owner and its "nx.test" scope are.
///
/// The scope installs no links: a test may check that no async scope is in effect, and the pass owner attributes
/// everything the pass records already.
void record_test_name(nx::test_declaration const& decl)
{
    CC_RECORD("nx.test.name", cc::string_view(decl.name));
}

struct async_test_state
{
    nx::test_execution* execution = nullptr;
    nx::test_schedule_config const* config = nullptr;

    // Set for a dispatched async child: the boxed arguments its body receives, the scopes it descends with, and how many path segments are already consumed.
    // A top-level test leaves all three empty and derives its scopes itself.
    cc::span<nx::typed_value*> values;
    cc::span<cc::vector<cc::string> const> section_scopes;
    int filter_offset = 0;
    bool is_dispatched = false;

    // The phase's exclusion locks, handed to the test's context for the async invocations its body makes.
    phase_locks* locks = nullptr;

    // For a dispatched child whose invocation asked to inherit the driver's home: where its body is placed.
    cc::thread_bound_scheduler* inherited_home = nullptr;

    // For a dispatched child: the invocation's finish_each, owned by the invocation's frame, which outlives every child.
    cc::unique_function<cc::shared_async<cc::unit>()> const* finish_each = nullptr;
    // This pass's finish_each node, and whether it is still to be started: due only for a pass whose body was scheduled.
    cc::shared_async<cc::unit> finishing;
    bool finish_due = false;

    // Storage for a top-level test's own scopes: its instance's alias fragments, or the run's -c path as one scope.
    cc::vector<cc::vector<cc::string>> owned_scopes;

    cc::unique_ptr<test_context> ctx;

    // The ONE ambient link naming this test, made in the first poll and kept alive here for the rest of the node's life.
    // One link, not one per poll, because the leak check counts what still holds it.
    cc::async_ambient_handle ambient;

    // The running pass's owner link, kept alive while its body runs and released before the leak check counts.
    cc::async_ambient_handle pass_ambient;

    // The running pass's "nx.test" scope, opened as it starts and closed once it is filed.
    cc::rec::open_async_scope pass_scope;

    // The running pass's body; both null between passes.
    cc::shared_async<cc::unit> root;
    cc::shared_async<int> command_root; // set instead of `root` for an ASYNC_COMMAND
    bool started = false;

    // The section replay, as run_test_body keeps it on its stack: one fresh body per pass, all inside this one node.
    int pass = 0;
    double pass_started_at = 0.0;
    bool leaked = false; // set by the pass that ended the test with work still carrying its link

    // The trace this test's recording is bucketed under, minted alongside the ambient link above.
    cc::rec::trace_id record_trace = cc::rec::trace_id::none;

    // Held for the whole test rather than for one poll, unlike its counterpart in the synchronous path.
    // An async body spans many polls and the recorder has to stay handed over across all of them, so this outlives the
    // frame that made it and comes back in finish_async_test.
    // Null for every test that did not ask, which is nearly all of them.
    cc::unique_ptr<nx::impl::recorder_handover_scope> record_handover;
};

/// Run an ASYNC_TEST body to its return under `ctx`, and take the graph it handed back.
/// Null if the body threw before producing one.
nx::impl::async_test_sink run_async_prologue(test_context& ctx,
                                             nx::test_declaration const& decl,
                                             cc::span<nx::typed_value*> values,
                                             int pass)
{
    auto* const crash_slot = running_test_slot_for_this_thread();
    scoped_running_test const published(crash_slot);
    publish_running_test(crash_slot, decl, pass);

    scoped_body const own_body(&ctx);

    // Unbound exactly as a synchronous body is: whatever the body schedules for itself stays its own business.
    // Only the root it RETURNS is handed to the run's scheduler, and that happens after this returns.
    cc::async_no_worker_scope const unbound;

    nx::impl::async_test_sink sink;
    try
    {
        auto _ = scoped_test_assertion_handler();
        if (decl.test_config.thorough_only && !ctx.config->thorough)
            SKIP("runs only under --thorough");
        else if (is_past_stop_after(*ctx.config))
            SKIP("the run had reached its --stop-after time");
        else if (is_past_fail_grace(*ctx.config))
            SKIP("a check failed, and --fail-grace ended the run");
        else if (decl.is_invocable())
            decl.async_invocable_function(values, sink);
        else
            decl.async_function(sink);
    }
    catch (test_require_failed const&) // NOLINT(bugprone-empty-catch)
    {
        // already recorded by report_check_result; the throw only aborts the body
    }
    catch (test_skipped const&) // NOLINT(bugprone-empty-catch)
    {
        // already counted as a passing check; the throw only aborts the body
    }
    catch (std::exception const& e)
    {
        if (is_outermost_execution())
            CC_LOG_ERROR("uncaught exception: {} at {}", e.what(), nx::impl::site_text(decl.location));
        ctx.errors.push_back(test_error{
            .expr = cc::format("uncaught exception: {}", e.what()),
            .location = decl.location,
            .extra_lines = {},
            .expanded = cc::format("uncaught exception: {}", e.what()),
        });
    }
    catch (cc::exception const& e)
    {
        if (is_outermost_execution())
            CC_LOG_ERROR("uncaught exception: {} at {}", e.message(), nx::impl::site_text(decl.location));
        ctx.errors.push_back(test_error{
            .expr = cc::format("uncaught exception: {}", e.message()),
            .location = decl.location,
            .extra_lines = {},
            .expanded = cc::format("uncaught exception: {}", e.message()),
        });
    }
    catch (...)
    {
        ctx.errors.push_back(test_error{
            .expr = "uncaught unknown exception",
            .location = decl.location,
            .extra_lines = {},
            .expanded = "uncaught unknown exception",
        });
    }
    return sink;
}

/// Obtain this pass's body from the declaration, then place and schedule it.
///
/// The caller installs the test's ambient link first: scheduling a COLD node stamps the calling thread's ambient onto
/// it as its resume token, and that single stamp is what makes every check the pass reports find this test.
/// Leaves both roots null when there is nothing to wait on — the prologue threw or skipped, or the body is not a coroutine.
void start_async_pass(async_test_state& state)
{
    auto& ctx = *state.ctx;
    auto const& decl = *state.execution->instance.declaration;

    begin_pass(ctx);
    if (state.config->verbose)
    {
        if (state.pass == 0)
            *ctx.verbose_sink += cc::format("  - start \"{}\"\n", decl.name);
        else
            *ctx.verbose_sink += cc::format("  - start \"{}\" section {}\n", decl.name, state.pass);
    }
    state.pass_started_at = cc::current_time_steady_secs();

    // Above the test's own link, so the scheduled body carries both; the handle keeps it alive past this poll.
    cc::rec::owner_scope const pass_owner(cc::rec::trace_id(ctx.pass_owner));
    state.pass_scope = CC_RECORD_ASYNC_SCOPE_OPEN("nx.test");
    record_test_name(decl);
    state.pass_ambient = cc::async_ambient_handle();

    {
        auto sink = run_async_prologue(ctx, decl, state.values, state.pass);
        state.root = cc::move(sink.root);
        state.command_root = cc::move(sink.command_root);
    }
    state.pass++;

    // Whichever the body handed back, placed and scheduled the same way.
    state.finish_due = false;
    auto* body = static_cast<cc::async_node_base*>(nullptr);
    if (state.root != nullptr)
        body = state.root.get();
    else if (state.command_root != nullptr)
        body = state.command_root.get();

    // The stamp also reaches the cold nodes the graph drives inline, since those inherit their driver's context.
    // Only a coroutine can be placed on a home before it starts, which is what main_thread and the scheduler modes need.
    // A raw frame is a hot-path tool with no place in a test body, so it is refused outright rather than accepted wherever placement happens not to matter.
    if (body != nullptr && !body->reserves_home_word())
    {
        ctx.errors.push_back(test_error{
            .expr = "an async test body must be a coroutine",
            .location = decl.location,
            .extra_lines = {"write the body with co_await / co_return rather than returning a graph built another "
                            "way",
                            "e.g.  ASYNC_TEST(\"...\") { auto const v = co_await work(); CHECK(v == 42); }"},
            .expanded = "the body handed back a graph that is not a coroutine",
        });
        state.root = {};
        state.command_root = {};
        body = nullptr;
    }

    if (body != nullptr)
    {
        CC_ASSERT(body->is_cold(), "an async test body must hand back its coroutine unstarted");

        // main_thread means what cc::make_async_lazy_on_main means: every segment on main, until the body hops away itself.
        // An inherited home is the invocation's ask, and applies only to a child that asked for nothing itself.
        auto const inherited = !decl.test_config.main_thread && state.inherited_home != nullptr;
        auto* const home = inherited ? state.inherited_home
                                     : (decl.test_config.main_thread ? &cc::main_thread_scheduler() : nullptr);
        if (home != nullptr)
        {
            auto const homed = body->try_home_cold(*home);
            CC_ASSERT(homed, "a cold coroutine always takes a home");
        }
        body->schedule();
        state.finish_due = state.finish_each != nullptr;
    }
}

/// Start the invocation's finish_each for the pass whose body just resolved, under that pass's link and placed as its body was.
void start_async_finish(async_test_state& state)
{
    auto const& decl = *state.execution->instance.declaration;
    state.finish_due = false;

    // The pass's own link, so whatever the step logs or checks is this test's, on whichever thread it runs.
    cc::async_ambient_install_scope const installed(state.pass_ambient);
    state.finishing = (*state.finish_each)();
    if (state.finishing == nullptr || !state.finishing->is_cold())
        return;

    auto const inherited = !decl.test_config.main_thread && state.inherited_home != nullptr;
    auto* const home
        = inherited ? state.inherited_home : (decl.test_config.main_thread ? &cc::main_thread_scheduler() : nullptr);
    if (home != nullptr && state.finishing->reserves_home_word())
        (void)state.finishing->try_home_cold(*home);
    state.finishing->schedule();
}

/// File the pass whose body just resolved, and say whether another one runs.
[[nodiscard]] bool finish_async_pass(async_test_state& state)
{
    state.pass_scope.close();
    auto& ctx = *state.ctx;
    auto const& decl = *state.execution->instance.declaration;

    // The graph's failure channel is a TEST failure, never an error we pass on — see execute_tests on why a test node must resolve to a value.
    // A SKIP, a REQUIRE or a section misuse that ended the graph by throwing has already said what happened, and its error is that abort rather than a second failure.
    auto const aborted = ctx.aborted_by_check_throw.load(cc::memory_order_acquire)
                      || ctx.aborted_by_section_misuse.load(cc::memory_order_acquire);
    if (state.command_root != nullptr)
    {
        // Every pass that returns a status overwrites the last, as a synchronous COMMAND's report_exit_code does.
        if (auto const* const code = state.command_root->try_value(); code != nullptr)
            state.execution->exit_code = *code;
        else if (auto const* const err = state.command_root->try_error(); err != nullptr && !aborted)
        {
            auto const what = err->is_cancelled() ? cc::string("cancelled") : err->underlying().to_string();
            // Logged as a failed check is, since the summary names only the test, and a page has no results file.
            if (is_outermost_execution())
                CC_LOG_ERROR("the command's async graph failed: {} at {}", what, nx::impl::site_text(decl.location));
            ctx.errors.push_back(test_error{
                .expr = cc::format("the command's async graph failed: {}", what),
                .location = decl.location,
                .extra_lines = {},
                .expanded = "the command resolved to an error instead of an exit status",
            });
        }
    }

    if (state.root != nullptr && !aborted)
    {
        if (auto const* const err = state.root->try_error(); err != nullptr)
        {
            auto const what = err->is_cancelled() ? cc::string("cancelled") : err->underlying().to_string();
            if (is_outermost_execution())
                CC_LOG_ERROR("the test's async graph failed: {} at {}", what, nx::impl::site_text(decl.location));
            ctx.errors.push_back(test_error{
                .expr = cc::format("the test's async graph failed: {}", what),
                .location = decl.location,
                .extra_lines = {},
                .expanded = cc::format("async graph resolved to an error: {}", what),
            });
        }
    }

    if (state.finishing != nullptr && !aborted)
    {
        if (auto const* const err = state.finishing->try_error(); err != nullptr)
        {
            auto const what = err->is_cancelled() ? cc::string("cancelled") : err->underlying().to_string();
            ctx.errors.push_back(test_error{
                .expr = cc::format("the invocation's finish_each failed: {}", what),
                .location = decl.location,
                .extra_lines = {},
                .expanded = cc::format("finish_each resolved to an error: {}", what),
            });
        }
    }

    // Drop the roots before counting: a ready node carries no context, but whatever it left behind still does.
    state.root = {};
    state.command_root = {};
    state.finishing = {};
    state.pass_ambient = {};

    // `ambient` holds exactly one reference; anything beyond it is work that outlived the pass still naming the test.
    auto const leftover = count_leftover_work(state.ambient.head());
    state.leaked = leftover.outstanding > 0;
    return end_pass(ctx, decl, state.pass_started_at, leftover);
}

/// Fold an async test's outcome into its execution and drop its context.
void finish_async_test(async_test_state& state)
{
    cc::async_ambient_untrack_holders(state.ambient.head());
    test_execute_end(cc::move(state.ctx), state.leaked);
    state.execution->finished_at_steady_s = cc::current_time_steady_secs();

    // The run's recorder comes back BEFORE the bucket is closed against it, which is the order the synchronous path
    // gets from scoping alone.
    state.record_handover = {};
    state.execution->record_trace = u64(state.record_trace);
    nx::impl::close_test_bucket(state.record_trace, state.execution->is_considered_failing(),
                                state.record_trace != cc::rec::trace_id::none && awaits_log_verdict(*state.execution));
}

/// Drive one poll of an async test's wrapper node.
/// Waiting while a pass's body is still running; resolved once the last pass has been filed and the test finalized.
cc::async_step_status step_async_test(async_test_state& state, cc::async_context<cc::unit>& actx)
{
    if (!state.started)
    {
        state.started = true;
        state.execution->started_at_steady_s = cc::current_time_steady_secs();
        state.execution->thread = u64(cc::current_thread_id());
        if (!state.is_dispatched)
        {
            // Resolved exactly as run_scheduled_instance resolves a synchronous test's: the instance's alias fragments, else the run's -c path.
            if (!state.execution->instance.section_scopes.empty())
                state.section_scopes = state.execution->instance.section_scopes;
            else if (!state.config->section_filters.empty())
            {
                state.owned_scopes.push_back(state.config->section_filters);
                state.section_scopes = state.owned_scopes;
            }
        }
        state.ctx = test_execute_begin(*state.execution, *state.config, state.section_scopes, state.filter_offset);
        state.ctx->locks = state.locks;
        state.ctx->is_async_body = true;

        auto const& decl = *state.execution->instance.declaration;

        state.record_trace = nx::impl::new_test_trace(decl.test_config.recorded || state.config->record_all);
        nx::impl::open_test_bucket(state.record_trace, decl.name);

        // Beneath the test's own link, so the handle taken below keeps both alive — a link's parent reference is
        // strong, so capturing the head captures the chain.
        cc::rec::impl::trace_link_scope const record_link(state.record_trace);

        if (decl.test_config.owns_recorder)
            state.record_handover = cc::make_unique<nx::impl::recorder_handover_scope>(true);

        // The link this test is known by.
        // Pushed and popped inside this one poll, which is the only shape async_ambient_scope allows, and kept alive past it by `ambient`.
        cc::async_ambient_scope const scope(nx::impl::test_ambient_tag(), state.ctx.get());
        state.ambient = cc::async_ambient_handle();
        (void)cc::async_ambient_track_holders(state.ambient.head());

        start_async_pass(state);
    }

    while (true)
    {
        if (state.root != nullptr && !actx.require(state.root))
            return actx.wait_for_dependencies();
        if (state.command_root != nullptr && !actx.require(state.command_root))
            return actx.wait_for_dependencies();

        if (state.finish_due)
            start_async_finish(state);
        if (state.finishing != nullptr && !actx.require(state.finishing))
            return actx.wait_for_dependencies();

        if (!finish_async_pass(state))
            break;

        // The same link the first pass was scheduled under, re-installed from the handle that kept it alive.
        cc::async_ambient_install_scope const installed(state.ambient);
        start_async_pass(state);
    }

    finish_async_test(state);
    return actx.resolve_to_value(cc::unit{}); // terminal: nothing may follow it
}

/// Drives `node` on `driver` from the run thread until it is ready or nothing here can progress, without parking.
/// True once the node is ready.
///
/// A single-threaded scheduler alone completes only what it can reach, and two things it cannot reach are exactly what an async test waits on.
/// A segment homed to main runs only when the main home is pumped, and an unthreaded semantic thread delivers only when the pump registry is swept.
/// So between drives this services both — the main home only on the main thread, which owns it.
[[nodiscard]] bool drive_until_stalled(cc::singlethreaded_scheduler& driver, cc::async_node_base& node)
{
    auto const on_main = cc::current_thread_id() == cc::thread_id::main;
    while (!node.is_ready())
    {
        driver.participate_until_ready(node);
        if (node.is_ready())
            break;

        auto const progressed = on_main ? cc::pump_main_thread() : cc::thread_pump_all();
        if (!progressed)
            return false;
    }
    return true;
}

/// Drive `node` to completion on `driver` from the run thread, one node at a time, parking whenever nothing can progress.
void drive_serially(cc::singlethreaded_scheduler& driver, cc::async_node_base& node)
{
    if (node.is_ready())
        return;

    // Built once, since its latch on the node outlives any one park.
    auto* const home = cc::impl::async_tls().home;
    // It drives pumps: a serial drive is the only loop running here, so a component the test pumps cannot be raced.
    auto parker = cc::impl::async_parker(node, home != nullptr && home->is_inside_own_body() ? nullptr : home, true);

    while (!drive_until_stalled(driver, node))
    {
#if !CC_HAS_THREADS
        // Nothing else exists to deliver what the node waits on.
        CC_ASSERT(false, "a serially driven test cannot progress: it waits on something no scheduler or pump here will "
                         "run");
#endif
        // Until the node resolves, a pump signals, or the home gets work: never on a clock.
        parker.park();
    }
}

/// Take everything the sink holds, leaving it empty for whatever runs next.
/// Taking rather than reading is what makes nesting work: an inner execute_tests claims what it produced, so the outer run does not report it twice.
void drain_orphan_checks(nx::test_schedule_execution& into)
{
    into.orphan_checks += g_orphan_checks.exchange(0, cc::memory_order_acq_rel);
    g_orphan_errors.lock(
        [&](cc::vector<nx::test_error>& errors)
        {
            into.orphan_errors.push_back_range(cc::move(errors));
            errors.clear(); // push_back_range moves the elements out but leaves the husks behind
        });
}
} // namespace
} // namespace nx


nx::impl::raii_section_opener nx::impl::test_open_section(cc::string name, cc::source_location location)
{
    auto* const ctx_ptr = current_context();
    CC_ASSERT(ctx_ptr != nullptr, "SECTION must be used inside a running test");
    auto& ctx = *ctx_ptr;

    // A synchronous body's sections are replayed by the test's own thread, so one opened elsewhere is a framework misuse rather than something to serialize.
    // An async body has no thread of its own: any strand of it may open one, and the guard below serializes them.
    if (!ctx.is_async_body && !is_own_test_body(&ctx))
    {
        ctx.off_thread_failed_checks.fetch_add(1, cc::memory_order_relaxed);
        ctx.off_thread_errors.lock(
            [&](cc::vector<test_error>& errors)
            {
                errors.push_back(test_error{
                    .expr = cc::format("SECTION \"{}\" outside the test's own thread", name),
                    .location = location,
                    .extra_lines = {"sections are replayed by the test body, so only the test's own thread may open "
                                    "one"},
                    .expanded = cc::format("SECTION \"{}\" outside the test's own thread", name),
                });
            });
        return raii_section_opener();
    }

    auto duplicate = false;
    auto* const entered = ctx.section_guard.lock(
        [&](cc::unit&) -> test_section*
        {
            auto& curr_sec = *ctx.curr_section.back();

            // check section filter if provided; so early that the subsection is not even created
            if (!is_section_allowed(ctx.curr_section, name, ctx.section_scopes, ctx.filter_offset))
                return nullptr;

            // new subsection? (std::unordered_map is keyed by std::string, so bridge the name)
            auto& subsec = curr_sec.subsections[std::string(name.data(), name.size())];
            if (subsec == nullptr)
            {
                subsec = cc::make_unique<test_section>();
                subsec->name = name;
                subsec->location = location;
                curr_sec.subsections_ordered.push_back(subsec.get());
            }

            // section opened twice in the same pass
            if (subsec->last_visited_in_exec == ctx.exec_count)
            {
                duplicate = true;
                return nullptr;
            }
            subsec->last_visited_in_exec = ctx.exec_count;

            // don't execute more sections if a leaf was already executed, but note down that the parent could continue here
            if (ctx.leaf_section != nullptr)
            {
                curr_sec.next_open_section = subsec.get();
                return nullptr;
            }

            // don't execute sections that are fully done
            if (subsec->is_done)
                return nullptr;

            ctx.curr_section.push_back(subsec.get());
            subsec->next_open_section = nullptr;
            return subsec.get();
        });

    if (duplicate)
    {
        // Recorded here rather than where the throw lands: in an async body it lands as a node error, far from the name.
        // The flag is what ends the replay, and what tells that node error apart from a real failure.
        ctx.off_thread_errors.lock(
            [&](cc::vector<test_error>& errors)
            {
                errors.push_back(test_error{
                    .expr = cc::format("duplicate section: \"{}\"", name),
                    .location = location,
                    .extra_lines = {},
                    .expanded = cc::format("duplicate section: \"{}\"", name),
                });
            });
        ctx.aborted_by_section_misuse.store(true, cc::memory_order_release);
        throw test_duplicate_section{};
    }

    if (entered == nullptr)
        return raii_section_opener();
    return raii_section_opener(ctx, *entered);
}

nx::impl::raii_section_opener::~raii_section_opener()
{
    if (_entered == nullptr)
        return;

    auto& ctx = *_ctx;
    auto& subsec = *_entered;

    // Sections close last-in, first-out on one strand.
    // Closing one that is not on top means concurrent work opened a section while this one was open.
    // The stack is repaired either way, and the test fails and stops replaying.
    auto const in_order = ctx.section_guard.lock(
        [&](cc::unit&)
        {
            auto index = ctx.curr_section.size() - 1;
            while (index > 0 && ctx.curr_section[index] != &subsec)
                --index;
            CC_ASSERT(index >= 1, "a section that was entered is on the stack until it closes");

            // if after the section we have no subsecs => found & executed a leaf!
            // (no next open, might have unreachable still)
            // also applies to our way back up
            if (subsec.next_open_section == nullptr)
            {
                if (ctx.leaf_section == nullptr)
                    ctx.leaf_section = &subsec;
                subsec.is_done = true;
            }
            else
            {
                // make sure parent knows that children have open sections
                ctx.curr_section[index - 1]->next_open_section = subsec.next_open_section;
            }

            auto const was_top = index == ctx.curr_section.size() - 1;
            ctx.curr_section.remove_at(index);
            return was_top;
        });

    if (!in_order)
    {
        ctx.off_thread_failed_checks.fetch_add(1, cc::memory_order_relaxed);
        ctx.off_thread_errors.lock(
            [&](cc::vector<test_error>& errors)
            {
                errors.push_back(test_error{
                    .expr = cc::format("SECTION \"{}\" opened by concurrent work", subsec.name),
                    .location = subsec.location,
                    .extra_lines = {"another section was opened while this one was open, and closed after it — open "
                                    "sections from the body or from work it awaits one at a time"},
                    .expanded = cc::format("SECTION \"{}\" closed while a later section was still open", subsec.name),
                });
            });
        ctx.aborted_by_section_misuse.store(true, cc::memory_order_release);
    }
}

nx::impl::scoped_check_capture::scoped_check_capture(check_capture_sink& sink)
  : _previous_sink(g_check_capture), _previous_owner(g_check_capture_owner)
{
    g_check_capture = &sink;
    g_check_capture_owner = current_context();
}

nx::impl::scoped_check_capture::~scoped_check_capture()
{
    g_check_capture = _previous_sink;
    g_check_capture_owner = _previous_owner;
}

nx::impl::scoped_test_check_divert::scoped_test_check_divert(async_check_capture_sink& sink) : _ctx(current_context())
{
    CC_ASSERT(_ctx != nullptr, "a check divert needs a running test");
    auto* const previous = _ctx->check_divert.exchange(&sink, cc::memory_order_acq_rel);
    CC_ASSERT(previous == nullptr, "nested check diverts are not supported");
}

nx::impl::scoped_test_check_divert::~scoped_test_check_divert()
{
    _ctx->check_divert.store(nullptr, cc::memory_order_release);
}

void nx::impl::submit_test_async(async_test_sink& sink, cc::shared_async<cc::unit> root)
{
    CC_ASSERT(root != nullptr, "an ASYNC_TEST body must return a valid async");
    CC_ASSERT(sink.root == nullptr && sink.command_root == nullptr, "an ASYNC_TEST body must hand back exactly one "
                                                                    "graph");
    sink.root = cc::move(root);
}

void nx::impl::submit_command_async(async_test_sink& sink, cc::shared_async<int> root)
{
    CC_ASSERT(root != nullptr, "an ASYNC_COMMAND body must return a valid async");
    CC_ASSERT(sink.root == nullptr && sink.command_root == nullptr, "an ASYNC_COMMAND body must hand back exactly one "
                                                                    "graph");
    sink.command_root = cc::move(root);
}

void nx::impl::report_exit_code(int code)
{
    auto* const execution = current_execution();
    CC_ASSERT(execution != nullptr, "a command's exit status is reported from inside its running body");
    execution->exit_code = code;
}

int nx::run_command(cc::string_view name, cc::vector<cc::string> args)
{
    auto* const parent = impl::current_execution();
    auto const* const config = impl::current_config();
    CC_ASSERT(parent != nullptr && config != nullptr, "nx::run_command must be called from within a running test");

    auto const* registry = impl::active_registry();
    if (registry == nullptr)
        registry = &get_static_test_registry();

    auto const* command = static_cast<test_declaration const*>(nullptr);
    for (auto const& decl : registry->declarations)
        if (decl.test_config.bucket == config::test_bucket::command && cc::string_view(decl.name) == name)
            command = &decl;
    CC_ASSERTS(command != nullptr, cc::format("nx::run_command: this binary holds no COMMAND named \"{}\"", name));
    CC_ASSERTS(!command->is_async(),
               cc::format("nx::run_command: \"{}\" is an ASYNC_COMMAND, which a synchronous call cannot run", name));

    if (auto const* const slot = impl::current_slot_declaration(); slot != nullptr)
    {
        auto const unhonoured = impl::find_unhonoured_dispatch_config(command->test_config, slot->test_config);
        CC_ASSERTS(unhonoured.empty(), cc::format("nx::run_command: \"{}\" declares {}, but \"{}\" does not hold it — "
                                                  "a command runs in "
                                                  "the schedule slot of the test that runs it, so add {} there",
                                                  name, unhonoured, slot->name, unhonoured));
    }

    test_execution child;
    child.instance.declaration = command;
    child.instance.registry = registry;
    child.instance.args = cc::move(args);
    child.instance.rebuild_arg_views();
    child.invocation_group = "run_command";

    impl::run_test_body(child, *config, [&] { command->function(); }, {}, impl::current_filter_consumed() + 2);

    auto code = child.exit_code.value_or(0);
    if (child.is_considered_failing() && code == 0)
        code = 1;

    parent->nested.push_back(cc::move(child));
    return code;
}

nx::test_registry const* nx::impl::active_registry()
{
    auto const* const ctx = current_context();
    if (ctx == nullptr || ctx->execution == nullptr)
        return nullptr;
    return ctx->execution->instance.registry;
}

cc::span<cc::string_view const> nx::impl::current_test_args()
{
    // Read off the running instance through the ambient chain, exactly as active_registry is, and for the
    // same reason: tests run concurrently, so "the current test" cannot live in a thread-local, and a
    // dispatched invocable has to inherit the arguments of the test that drove it.
    auto const* const ctx = current_context();
    if (ctx == nullptr || ctx->execution == nullptr)
        return {};

    return ctx->execution->instance.arg_views;
}

bool nx::impl::is_declaration_active(nx::test_declaration const* decl)
{
    // The ambient chain, not this thread's stack: it holds the same enclosing tests, and holds them for work running anywhere.
    for (auto const* l = static_cast<cc::async_ambient_link const*>(cc::async_current_ambient()); l != nullptr;
         l = l->parent)
    {
        if (l->tag != test_ambient_tag())
            continue;
        auto const* const ctx = reinterpret_cast<test_context const*>(l->value);
        if (ctx != nullptr && ctx->execution != nullptr && ctx->execution->instance.declaration == decl)
            return true;
    }
    return false;
}

nx::test_declaration const* nx::impl::current_slot_declaration()
{
    // A dispatched child is the only execution with an invocation group, so the first one without is what was scheduled.
    // A nested nx::execute_tests stops the walk at its own top-level test, which is the slot that run gave it.
    for (auto const* l = static_cast<cc::async_ambient_link const*>(cc::async_current_ambient()); l != nullptr;
         l = l->parent)
    {
        if (l->tag != test_ambient_tag())
            continue;
        auto const* const ctx = reinterpret_cast<test_context const*>(l->value);
        if (ctx != nullptr && ctx->execution != nullptr && ctx->execution->invocation_group.empty())
            return ctx->execution->instance.declaration;
    }
    return nullptr;
}

void nx::impl::report_invocation_cycle(nx::test_declaration const* decl)
{
    auto* const ctx = current_context();
    CC_ASSERT(ctx != nullptr, "must be called within a running test");
    auto const name = decl != nullptr ? cc::string_view(decl->name) : cc::string_view("<null>");
    ctx->errors.push_back(nx::test_error{
        .expr = cc::format("nx::invoke_tests cycle: \"{}\" is already running", name),
        .location = decl != nullptr ? decl->location : cc::source_location::current(),
        .extra_lines = {"an invocable must not (transitively) invoke itself"},
        .expanded = cc::format("invocation cycle: \"{}\" would recurse into itself", name),
    });
}

bool nx::impl::has_current_test()
{
    return current_context() != nullptr;
}

bool nx::impl::is_parked(nx::test_declaration const& decl,
                         nx::test_schedule_config const& config,
                         cc::span<cc::vector<cc::string> const> child_scopes,
                         int consumed)
{
    if (decl.test_config.enabled || config.run_disabled_tests)
        return false;
    for (auto const& s : child_scopes)
        if (consumed + 1 < int(s.size()) && cc::string_view(s[consumed + 1]) == decl.name)
            return false;
    return true;
}

nx::test_execution* nx::impl::current_execution()
{
    auto const* const ctx = current_context();
    if (ctx == nullptr)
        return nullptr;
    return ctx->execution;
}

nx::test_schedule_config const* nx::impl::current_config()
{
    auto const* const ctx = current_context();
    if (ctx == nullptr)
        return nullptr;
    return ctx->config;
}

bool nx::is_thorough()
{
    auto const* const config = nx::impl::current_config();
    return config != nullptr && config->thorough;
}

bool nx::is_smoke()
{
    auto const* const config = nx::impl::current_config();
    return config != nullptr && config->smoke && !config->thorough;
}

int nx::impl::current_filter_consumed()
{
    auto* const ctx = current_context();
    if (ctx == nullptr)
        return 0;
    // curr_section always holds at least the root (which carries no filterable name)
    return ctx->filter_offset + ctx->section_guard.lock([&](cc::unit&) { return int(ctx->curr_section.size()) - 1; });
}

cc::span<cc::vector<cc::string> const> nx::impl::current_section_scopes()
{
    auto const* const ctx = current_context();
    if (ctx == nullptr)
        return {};
    return ctx->section_scopes;
}

void nx::impl::report_running_test() noexcept
{
    // Every running test, not just this thread's: under -jN the faulting thread is often not the interesting one.
    auto reported = 0;
    for (auto i = 0; i < max_running_test_slots; ++i)
    {
        auto const* const decl = g_running_tests[i].declaration.load(cc::memory_order_relaxed);
        if (decl == nullptr || decl->name.empty())
            continue;

        // cc::eprint takes a string_view straight to one fwrite, so every line here stays allocation-free —
        // which is the whole constraint on this function: it runs from a crash handler.
        cc::eprint(reported == 0 ? "running test: \"" : "   also running: \"");
        cc::eprint(decl->name);
        cc::eprint("\"");
        if (auto const section = g_running_tests[i].section.load(cc::memory_order_relaxed); section > 0)
        {
            // format_to writes into THIS buffer rather than returning a string, so the number costs no heap.
            char buffer[32] = {};
            auto const written = cc::format_to(cc::span<char>(buffer), " (section {})", section);
            cc::eprint(cc::string_view(buffer, written));
        }
        cc::eprint("\n");
        ++reported;
    }

    if (reported == 0)
        cc::eprint("running test: <none>\n");

    // Begun and not ended, but on no thread: an ASYNC_TEST between polls, which is what an awaiting hang looks like.
    // A test that IS on a thread appears above as well, and is skipped here rather than named twice.
    for (auto const& entry : g_in_flight_tests)
    {
        auto const* const decl = entry.load(cc::memory_order_relaxed);
        if (decl == nullptr || decl->name.empty())
            continue;

        auto on_a_thread = false;
        for (auto i = 0; i < max_running_test_slots && !on_a_thread; ++i)
            on_a_thread = g_running_tests[i].declaration.load(cc::memory_order_relaxed) == decl;
        if (on_a_thread)
            continue;

        cc::eprint("   awaiting: \"");
        cc::eprint(decl->name);
        cc::eprint("\"\n");
    }

    // The console holds back attributed warnings until the run judges them, so a crash would otherwise lose them.
    nx::impl::report_withheld_log_records();
}

bool nx::recorded_metric::higher_is_better() const
{
    return unit != nullptr && unit->higher_is_better;
}

cc::string_view nx::recorded_metric::unit_symbol() const
{
    return unit != nullptr ? cc::string_view(unit->symbol) : cc::string_view();
}

void nx::impl::add_log_declaration(impl::log_declaration declaration)
{
    auto* const ctx = current_context();
    CC_ASSERT(ctx != nullptr, "nx::expect_* and nx::allow_* declare for the running test, so they must be called "
                              "inside one");
    ctx->log_declarations.lock([&](cc::vector<impl::log_declaration>& d) { d.push_back(cc::move(declaration)); });
}

void nx::impl::record_metric(cc::string_view name, double value, cc::rec::unit const& unit)
{
    auto* const ctx = current_context();
    if (ctx == nullptr)
        return; // no active test — recording is a no-op outside a test body

    auto* const execution = ctx->execution;
    if (execution == nullptr)
        return;

    auto metric = nx::recorded_metric{cc::string(name), value, &unit};
    if (is_own_test_body(ctx))
        execution->metrics.push_back(cc::move(metric));
    else
        ctx->off_thread_metrics.lock([&](cc::vector<nx::recorded_metric>& out) { out.push_back(cc::move(metric)); });
}

void nx::impl::record_benchmark_result(bench::result result)
{
    auto* const ctx = current_context();
    if (ctx == nullptr)
        return; // no active test — nx::bench::run outside a benchmark just hands its result back

    auto* const execution = ctx->execution;
    if (execution == nullptr)
        return;

    // Only a BENCHMARK collects and reports.
    //
    // A PGO benchmark, or a plain test, may use nx::bench::run perfectly well — and then it wants the result handed
    // back rather than a comparison table it never asked for printed underneath it.
    auto const* const decl = execution->instance.declaration;
    if (decl == nullptr || decl->test_config.bucket != config::test_bucket::benchmark)
        return;

    // An error-severity warning means the number is meaningless rather than merely imprecise, so the benchmark has
    // failed.
    // Reported as a check, so it lands in the JUnit report and the console summary like any other failure.
    for (auto const& w : result.warnings)
    {
        if (w.severity != bench::warning_severity::error)
            continue;

        auto failure = check_result{};
        failure.kind = check_kind::check;
        failure.expr = cc::format("nx::bench::run(\"{}\")", result.name);
        failure.passed = false;
        failure.diagnostic = w.detail;
        failure.location = decl->location;
        report_check_result(cc::move(failure));
    }

    // Recorded on the body's own thread only: a benchmark is exclusive and main-thread, so there is no off-thread path
    // to bucket for, unlike a metric.
    execution->benchmarks.push_back(cc::move(result));
}

void nx::impl::report_check_result(check_result result)
{
    // Capture mode: a tool such as the fuzz engine is driving user code that is expected to fail often.
    // Tally the outcome and suppress both the host-test side effects and the control-flow throws (REQUIRE/SKIP).
    // One failing operation then neither aborts nor pollutes the host test.
    // Only the capturing test's own checks: another test's body polled on this thread while it blocks is not its to swallow.
    if (g_check_capture != nullptr && current_context() == g_check_capture_owner)
    {
        auto& sink = *g_check_capture;
        ++sink.executed;
        if (result.op == cmp_op::skip)
            return;
        if (!result.passed)
        {
            ++sink.failed;
            if (result.kind == check_kind::require || result.op == cmp_op::assert_fail)
                sink.require_failed = true;
            if (sink.first_message.empty())
                sink.first_message = cc::format("{} | {}", result.expr, render_expanded(result));
        }
        return;
    }

    // A failure at -jN is often about what it ran BESIDE, and the report otherwise names only the test that failed.
    // The crash hook already knows the answer; a failing check is the other place that needs it.
    if (!result.passed && result.op != cmp_op::skip)
        if (auto beside = other_running_tests(); !beside.empty())
            result.extra_lines.push_back(cc::move(beside));

    // An unattributable check fails the RUN — see g_orphan_checks for why silence is not an option here.
    auto* const ctx_ptr = current_context();
    if (ctx_ptr == nullptr)
    {
        report_orphan_check(cc::move(result), "no running test — start the thread with nx::attributed_to_current_test, "
                                              "or check on the test's own thread");
        return;
    }

    auto& ctx = *ctx_ptr;
    if (ctx.is_finished.load(cc::memory_order_acquire))
    {
        report_orphan_check(cc::move(result), cc::format("\"{}\" had already finished — its async work outlived it",
                                                         ctx.execution->instance.declaration->name));
        return;
    }

    // Diverted: a tool such as the fuzz engine is awaiting code expected to fail often, on whichever thread runs it.
    // Tallied before anything is logged, counted or thrown, so a diverted failure leaves no trace on the test.
    // A failing CC_ASSERT still has to stop the code that asserted, so it throws — into that code's async node, as its error.
    // Outside a poll nothing would catch that throw, and the assert aborts the process next; it is reported as usual instead, so the abort is explained.
    auto* const divert = ctx.check_divert.load(cc::memory_order_acquire);
    if (divert != nullptr && (result.op != cmp_op::assert_fail || cc::async_is_polling()))
    {
        divert->executed.fetch_add(1, cc::memory_order_relaxed);
        if (result.op == cmp_op::skip || result.passed)
            return;
        divert->failed.fetch_add(1, cc::memory_order_relaxed);
        if (result.kind == check_kind::require || result.op == cmp_op::assert_fail)
            divert->require_failed.store(true, cc::memory_order_relaxed);
        auto message = cc::format("{} | {}", result.expr, render_expanded(result));
        divert->first_message.lock(
            [&](cc::string& first)
            {
                if (first.empty())
                    first = message;
            });
        if (result.op == cmp_op::assert_fail)
            throw captured_assertion(cc::move(message));
        return;
    }

    if (!result.passed && result.op != cmp_op::skip)
        note_failure_for_fail_grace();

    // Reported from somewhere other than the test's own body: a pool worker driving its nodes, or a thread it started.
    // Counted on the side, and filed under the running pass's leaf when the pass ends.
    if (!is_own_test_body(&ctx))
    {
        // Recorded before the divert, so an off-thread failure reaches the test's `.ccrec` like any other.
        if (!result.passed && result.op != cmp_op::skip && is_outermost_execution())
            CC_LOG_ERROR("check failed off-thread: {} — {} at {}", result.expr, render_expanded(result),
                         nx::impl::site_text(result.location));

        report_off_thread_check_result(ctx, cc::move(result));
        return;
    }

    // Increment executed checks
    ++ctx.executed_checks;

    // If this is a SKIP, throw to abort test execution (counts as success, and keeps its reason for the summary)
    if (result.op == cmp_op::skip)
    {
        record_skip_reason(ctx, result);
        throw test_skipped{};
    }

    // If the check failed, record it
    if (!result.passed)
    {
        ++ctx.failed_checks;
        auto const total_failed = ctx.total_failed_checks.fetch_add(1, cc::memory_order_relaxed) + 1;

        auto expanded = render_expanded(result);

        // Recorded as well as reported, so the failure sits in the test's own recording next to everything the code
        // under test recorded around it — which is what a failing run's .ccrec is for.
        //
        // Only FAILURES reach here: a passing check returns above, and the fuzz engine's capture sink diverts long
        // before this, so a fuzz test evaluating tens of millions of them never pays for it.
        // A nested run is excluded too — see g_execution_depth.
        if (is_outermost_execution())
            CC_LOG_ERROR("check failed: {} — {} at {}", result.expr, expanded, nx::impl::site_text(result.location));

        // Add test error
        ctx.errors.push_back(test_error{
            .expr = std::move(result.expr),
            .location = result.location,
            .extra_lines = std::move(result.extra_lines),
            .expanded = std::move(expanded),
        });

        // Past the cap a CHECK behaves as a REQUIRE.
        //
        // A test that fails thousands of checks has said what it has to say by the thirtieth: the rest is a wall of
        // output nobody reads, one test_error each, and a long wait for a verdict already decided.
        // Counted per TEST rather than per section-replay pass, so a test with many sections gets one budget.
        if (total_failed >= max_reported_check_failures && result.kind != check_kind::require)
        {
            if (!ctx.aborted_by_failure_cap.exchange(true, cc::memory_order_acq_rel))
                ctx.errors.push_back(too_many_failed_checks(result.location, total_failed));
            throw test_require_failed{};
        }

        // If this was a REQUIRE, throw exception to abort test execution
        if (result.kind == check_kind::require)
            throw test_require_failed{};
    }
}

bool nx::test_execution::is_considered_failing() const
{
    if (root.is_considered_failing)
        return true;
    for (auto const& child : nested)
        if (child.is_considered_failing())
            return true;
    return false;
}

namespace nx
{
namespace
{
int total_tests_of(nx::test_execution const& exec)
{
    int n = 1;
    for (auto const& child : exec.nested)
        n += total_tests_of(child);
    return n;
}
int failed_tests_of(nx::test_execution const& exec)
{
    // A dispatched child counts as its own test; the driver counts only if its own tree fails.
    int n = exec.root.is_considered_failing ? 1 : 0;
    for (auto const& child : exec.nested)
        n += failed_tests_of(child);
    return n;
}
int total_checks_of(nx::test_execution const& exec)
{
    int n = exec.root.executed_checks;
    for (auto const& child : exec.nested)
        n += total_checks_of(child);
    return n;
}
int failed_checks_of(nx::test_execution const& exec)
{
    int n = exec.root.failed_checks;
    for (auto const& child : exec.nested)
        n += failed_checks_of(child);
    return n;
}
} // namespace
} // namespace nx

int nx::test_schedule_execution::count_total_tests() const
{
    int total = 0;
    for (auto const& exec : executions)
        total += total_tests_of(exec);
    return total;
}

cc::vector<nx::skipped_test> nx::test_schedule_execution::skipped_tests() const
{
    auto out = cc::vector<nx::skipped_test>();
    auto const collect = [&](auto const& self, nx::test_execution const& exec, cc::string_view prefix) -> void
    {
        auto name = cc::string(prefix);
        if (!exec.invocation_group.empty())
            name += exec.invocation_group + " / ";
        if (exec.instance.declaration != nullptr)
            name += exec.instance.declaration->name;
        if (!exec.skip_reason.empty() && !exec.root.is_considered_failing)
            out.push_back({.name = name, .reason = exec.skip_reason});
        for (auto const& child : exec.nested)
            self(self, child, name + " / ");
    };
    for (auto const& exec : executions)
        collect(collect, exec, "");
    return out;
}

int nx::test_schedule_execution::count_failed_tests() const
{
    int failed = 0;
    for (auto const& exec : executions)
        failed += failed_tests_of(exec);
    return failed;
}

int nx::test_schedule_execution::count_total_checks() const
{
    int total = 0;
    for (auto const& exec : executions)
        total += total_checks_of(exec);
    return total;
}

int nx::test_schedule_execution::count_failed_checks() const
{
    int failed = 0;
    for (auto const& exec : executions)
        failed += failed_checks_of(exec);
    return failed;
}

nx::test_serial_time nx::test_schedule_execution::serial_time() const
{
    struct group
    {
        cc::string_view name;
        double seconds = 0;
    };
    struct phase_span
    {
        nx::config::scheduler_mode mode;
        nx::config::ambient_mode ambient;
        int threads = 0;
        double start = 0;
        double end = 0;
    };

    auto result = nx::test_serial_time();
    auto groups = cc::vector<group>();
    auto spans = cc::vector<phase_span>();

    auto const add_to_group = [&](cc::string_view name, double seconds)
    {
        for (auto& g : groups)
            if (g.name == name)
            {
                g.seconds += seconds;
                return;
            }
        groups.push_back({.name = name, .seconds = seconds});
    };

    // Top-level executions only: a dispatched child runs inside its driver's interval and under its driver's locks.
    for (auto const& exec : executions)
    {
        if (exec.started_at_steady_s <= 0 || exec.finished_at_steady_s < exec.started_at_steady_s)
            continue;
        CC_ASSERT(exec.instance.declaration != nullptr, "instances must be valid");
        auto const& cfg = exec.instance.declaration->test_config;

        // A span rather than a sum: an own_pool phase overlaps its own tests.
        if (cfg.scheduler != nx::config::scheduler_mode::shared)
        {
            auto* span = static_cast<phase_span*>(nullptr);
            for (auto& s : spans)
                if (s.mode == cfg.scheduler && s.ambient == cfg.ambient && s.threads == cfg.scheduler_threads)
                    span = &s;
            if (span == nullptr)
            {
                spans.push_back({.mode = cfg.scheduler,
                                 .ambient = cfg.ambient,
                                 .threads = cfg.scheduler_threads,
                                 .start = exec.started_at_steady_s,
                                 .end = exec.finished_at_steady_s});
                continue;
            }
            span->start = cc::min(span->start, exec.started_at_steady_s);
            span->end = cc::max(span->end, exec.finished_at_steady_s);
            continue;
        }

        auto const seconds = exec.finished_at_steady_s - exec.started_at_steady_s;
        if (cfg.exclusive_global)
        {
            result.alone_s += seconds;
            continue;
        }

        // An async body gives the main thread back at every suspend, so only a synchronous one holds it for its whole interval.
        if (cfg.main_thread && !exec.instance.declaration->is_async())
            add_to_group("main_thread", seconds);
        auto const tag_count = cc::min(cfg.exclusion_tag_count, nx::config::max_exclusion_tags);
        for (auto t = 0; t < tag_count; ++t)
        {
            // A tag repeated on one test is still one lock.
            auto const tag = cc::string_view(cfg.exclusion_tags[t]);
            auto repeated = false;
            for (auto u = 0; u < t; ++u)
                repeated |= cc::string_view(cfg.exclusion_tags[u]) == tag;
            if (!repeated)
                add_to_group(tag, seconds);
        }
    }

    for (auto const& s : spans)
        result.alone_s += s.end - s.start;
    for (auto const& g : groups)
        if (g.seconds > result.largest_group_s)
        {
            result.largest_group = g.name;
            result.largest_group_s = g.seconds;
        }
    return result;
}

void nx::impl::run_test_body(nx::test_execution& execution,
                             nx::test_schedule_config const& config,
                             cc::function_ref<void()> body,
                             cc::span<cc::vector<cc::string> const> section_scopes,
                             int filter_offset)
{
    CC_ASSERT(execution.instance.declaration != nullptr, "instances must be valid");
    auto const& decl = *execution.instance.declaration;
    execution.started_at_steady_s = cc::current_time_steady_secs();
    execution.thread = u64(cc::current_thread_id());
    auto const skip_as_not_thorough = decl.test_config.thorough_only && !config.thorough;
    auto const skip_as_stopped = is_past_stop_after(config);
    auto const skip_as_failed_before = is_past_fail_grace(config);

    // Set up test context for check reporting
    auto owned_ctx = test_execute_begin(execution, config, section_scopes, filter_offset);
    auto& ctx = *owned_ctx;

    // Installing the context as the ambient is what makes a check find this test, from this thread or any other.
    // The scope closes before test_execute_end, so nothing can look the context up while it is being destroyed.
    auto leaked_async_work = false;
    auto const record_trace = nx::impl::new_test_trace(decl.test_config.recorded || config.record_all);
    nx::impl::open_test_bucket(record_trace, decl.name);
    {
        // Under the test's own ambient link, so every event this test records — on any worker — carries the id that
        // buckets it.
        // A test that opted out mints `none`, and this installs nothing at all.
        cc::rec::impl::trace_link_scope const record_link(record_trace);
        nx::impl::recorder_handover_scope const handover(decl.test_config.owns_recorder);

        cc::async_ambient_scope const test_ambient(nx::impl::test_ambient_tag(), &ctx);
        holder_tracking const tracking(test_ambient.link());
        scoped_body const own_body(&ctx); // this thread is inside ctx's body from here until the replay loop ends

        auto* const crash_slot = running_test_slot_for_this_thread();
        scoped_running_test const published(crash_slot);

        // Execute the test body, re-running it once per section-exploration pass
        auto section_num = 0;
        auto should_continue = true;
        while (should_continue)
        {
            // CAUTION: a test is allowed to run nested tests, thus growing the body stack here
            begin_pass(ctx);

            // publish the running test for the crash-context hook (points a fatal fault at this test)
            publish_running_test(crash_slot, decl, section_num);

            if (config.verbose)
            {
                if (section_num == 0)
                    *ctx.verbose_sink += cc::format("  - start \"{}\"\n", decl.name);
                else
                    *ctx.verbose_sink += cc::format("  - start \"{}\" section {}\n", decl.name, section_num);
            }
            section_num++;
            auto const t_section_start = cc::current_time_steady_secs();

            // Scoped to end before the leak check below, which would otherwise count the pass's own owner link as work left running.
            {
                cc::rec::owner_scope const pass_owner(cc::rec::trace_id(ctx.pass_owner));
                // An async scope even here: a plain one keeps a depth on the thread, which a test restarting the
                // recorder resets under it.
                auto pass_scope = CC_RECORD_ASYNC_SCOPE_OPEN("nx.test");
                record_test_name(decl);

                try
                {
                    auto _ = scoped_test_assertion_handler(); // a failing CC_ASSERT aborts the body like a REQUIRE
                    if (skip_as_not_thorough)
                        SKIP("runs only under --thorough");
                    else if (skip_as_stopped)
                        SKIP("the run had reached its --stop-after time");
                    else if (skip_as_failed_before)
                        SKIP("a check failed, and --fail-grace ended the run");
                    else
                        body();
                }
                catch (test_require_failed const&) // NOLINT(bugprone-empty-catch)
                {
                    // REQUIRE failure already logged in report_check_result, this catch
                    // only serves to abort test execution without treating it as a further error
                }
                catch (test_skipped const&) // NOLINT(bugprone-empty-catch)
                {
                    // SKIP already counted as a successful check in report_check_result, this catch
                    // only serves to abort test execution
                }
                catch (test_duplicate_section const&) // NOLINT(bugprone-empty-catch)
                {
                    // already recorded by test_open_section, whose flag also ends the replay
                }
                catch (std::exception const& e)
                {
                    ctx.errors.push_back(test_error{
                        .expr = cc::format("uncaught exception: {}", e.what()),
                        .location = decl.location,
                        .extra_lines = {},
                        .expanded = cc::format("uncaught exception: {}", e.what()),
                    });
                }
                catch (cc::exception const& e)
                {
                    ctx.errors.push_back(test_error{
                        .expr = cc::format("uncaught exception: {}", e.message()),
                        .location = decl.location,
                        .extra_lines = {},
                        .expanded = cc::format("uncaught exception: {}", e.message()),
                    });
                }
                catch (...)
                {
                    ctx.errors.push_back(test_error{
                        .expr = "uncaught unknown exception",
                        .location = decl.location,
                        .extra_lines = {},
                        .expanded = "uncaught unknown exception",
                    });
                }
            }

            auto const leftover = count_leftover_work(test_ambient.link());
            leaked_async_work = leftover.outstanding > 0;
            should_continue = end_pass(ctx, decl, t_section_start, leftover);
        }
    }

    // test_execute_end drops (or parks) the context, so take the sink while it is still ours to read.
    auto* const verbose_sink = ctx.verbose_sink;

    // Clean up test context (finalizes execution.root)
    test_execute_end(cc::move(owned_ctx), leaked_async_work);
    execution.finished_at_steady_s = cc::current_time_steady_secs();

    // After the link is gone and the verdict is in.
    // A passing test's events are dropped here, which is what returns their chunks to the pool.
    execution.record_trace = u64(record_trace);
    nx::impl::close_test_bucket(record_trace, execution.is_considered_failing(),
                                record_trace != cc::rec::trace_id::none && awaits_log_verdict(execution));

    if (config.verbose)
    {
        double const duration_ms = execution.root.duration_seconds * 1000.0;
        *verbose_sink
            += cc::format("    ... in {:.2f} ms ({} checks, {} failed checks, {} errors)\n", duration_ms,
                          execution.root.executed_checks, execution.root.failed_checks, execution.root.errors.size());
    }
}

namespace
{
/// Swaps the process-wide ambient scheduler for one phase, restoring the run's own afterwards.
/// A null `next` is the phase that wants none at all.
struct scoped_ambient_override
{
    explicit scoped_ambient_override(cc::async_scheduler* next) : _previous(cc::async_scheduler::compute_or_null())
    {
        if (_previous != nullptr)
            cc::uninstall_compute_async_scheduler(*_previous);
        if (next != nullptr)
            cc::install_compute_async_scheduler(*next);
        _installed = next;
    }

    ~scoped_ambient_override()
    {
        if (_installed != nullptr)
            cc::uninstall_compute_async_scheduler(*_installed);
        if (_previous != nullptr)
            cc::install_compute_async_scheduler(*_previous);
    }

    scoped_ambient_override(scoped_ambient_override const&) = delete;
    scoped_ambient_override& operator=(scoped_ambient_override const&) = delete;

private:
    cc::async_scheduler* _previous = nullptr;
    cc::async_scheduler* _installed = nullptr;
};

/// The run thread as a main loop: main_thread bodies handed over by test nodes running elsewhere.
///
/// A body runs here, at loop level, rather than as a node homed to the main thread.
/// That is the difference that matters: inside a homed body the main home is never re-entered, so a main_thread test
/// that blocks on a graph with a main-homed step would deadlock, while at loop level its wait runs that step.
struct main_body_queue
{
    struct pending
    {
        nx::test_execution* execution = nullptr;
        cc::shared_async<cc::unit> done;
    };

    void submit(nx::test_execution* execution, cc::shared_async<cc::unit> done)
    {
        _pending.lock([&](cc::vector<pending>& q)
                      { q.push_back(pending{.execution = execution, .done = cc::move(done)}); });
        // A wake, not a no-op homed to main: a homed node counts against main's homed_node_count until main pumps it,
        // which a main_thread test running meanwhile would read as its own.
        // A wake a running body's wait consumes is not lost, since the loop looks for a pending body before it parks.
        cc::main_thread_scheduler().wake();
    }

    /// Runs one pending body on the calling (main) thread; false when none was pending.
    bool run_one(nx::test_schedule_config const& config)
    {
        auto next = pending();
        auto const taken = _pending.lock(
            [&](cc::vector<pending>& q)
            {
                if (q.empty())
                    return false;
                next = cc::move(q.front());
                q.remove_at(0);
                return true;
            });
        if (!taken)
            return false;

        nx::run_scheduled_instance(*next.execution, config);
        next.done->push_value(cc::unit{});
        return true;
    }

private:
    cc::mutex<cc::vector<pending>> _pending;
};

/// One lock per exclusion tag, plus the phase-wide shared lock every test holds and exclusive() holds alone.
/// Beside them the slots of --jobs, one for each test that has begun and not ended.
struct phase_locks
{
    explicit phase_locks(int jobs) : slots(jobs) {}

    struct tag_lock
    {
        explicit tag_lock(cc::string_view t) : tag(t) {}

        cc::string_view tag;

        // Where scheduled tests of this tag queue, ahead of their slot: only the front one takes a slot and then waits for `mutex`.
        // A child of an async invocation takes `mutex` alone, under its driver's slot.
        cc::async_mutex<cc::unit> turn;
        cc::async_mutex<cc::unit> mutex;
    };

    cc::async_shared_mutex<cc::unit> global;

    // A test that awaits gives its worker back but keeps its slot.
    // Without it that worker would begin the next test, and a phase of async tests would have all of them begun at once.
    cc::async_semaphore slots;

    // Looked up from any thread, since an async invocation takes a child's tags while the phase runs.
    // Each lock is boxed, so a reference handed out stays valid as the list grows.
    cc::mutex<cc::vector<cc::unique_ptr<tag_lock>>> tags;

    tag_lock& for_tag(cc::string_view tag)
    {
        return *tags.lock(
            [&](cc::vector<cc::unique_ptr<tag_lock>>& all) -> tag_lock*
            {
                for (auto const& t : all)
                    if (t->tag == tag)
                        return t.get();
                all.push_back(cc::make_unique<tag_lock>(tag));
                return all.back().get();
            });
    }
};
} // namespace


namespace nx
{
namespace
{
/// Tests sharing one scheduler mode, ambient mode and thread count, run as one phase.
struct run_phase
{
    nx::config::scheduler_mode mode = nx::config::scheduler_mode::shared;
    nx::config::ambient_mode ambient = nx::config::ambient_mode::multi_threaded;
    int threads = 0;
    cc::vector<isize> indices;
};

/// Refuses a schedule no run can execute, before the fallback assertion handler would turn a refusal into a check.
void validate_schedule(nx::test_schedule const& schedule)
{
    // A run stands up its own scheduler, and schedulers do not nest: one bound here would be an st scheduler inside whatever is already driving.
    // So a test that runs its own execute_tests — nexus' own meta-tests — must ask for nx::no_scheduler.
    CC_ASSERT(cc::async_scheduler::current_or_null() == nullptr, "execute_tests may not run under a scheduler; a test "
                                                                 "that nests a run must declare nx::no_scheduler");

    // Validated BEFORE the fallback handler below goes up.
    // Past that point report_assert_as_check records a check and RETURNS, so a CC_ASSERT here would become an orphan check and the run would continue —
    // which for a misplaced main_thread test means falling straight into the abort the flag exists to prevent.
    auto any_main_thread = false;
    for (auto const& instance : schedule.instances)
    {
        CC_ASSERT(instance.declaration != nullptr, "instances must be valid");
        if (!instance.declaration->test_config.main_thread)
            continue;

        any_main_thread = true;
        CC_ASSERT(instance.declaration->test_config.scheduler != nx::config::scheduler_mode::own_pool,
                  "nx::main_thread cannot be combined with own_pool: a private pool's worker is never the main "
                  "thread. BENCHMARK bakes main_thread in, so a benchmark of thread scaling has to be a plain TEST "
                  "with nx::config::benchmark instead");
    }
    CC_ASSERT(!any_main_thread || cc::current_thread_id() == cc::thread_id::main,
              "a test asked for nx::main_thread, but execute_tests is not running on the main thread; a binary running "
              "tests without nx::run must call cc::mark_current_thread_as_main() from main()");
}

/// Sizes `result` to the schedule and partitions its instances into phases, in the run order.
cc::vector<run_phase> plan_phases(nx::test_schedule_execution& result,
                                  nx::test_schedule const& schedule,
                                  nx::test_schedule_config const& config)
{
    // Pre-sized and written by index, never appended to.
    // Report order is then the SCHEDULE's, whatever order the tests actually ran in, and the slot a running test writes into cannot be reallocated out from under it.
    result.executions.resize_to_defaulted(schedule.instances.size());

    // Partition by scheduler mode, in first-appearance order.
    // Each partition is one graph under one scheduler, run as its own phase — schedulers do not nest, so they cannot overlap.
    // Phases being sequential is also what makes exclusivity ACROSS modes free: a lock is only ever contended within its phase.
    auto phases = cc::vector<run_phase>();

    // The order tests are handed to their phases in: the schedule's, or shuffled by the run seed.
    // Slots stay indexed by schedule position, so the report order never changes with it.
    auto run_order = cc::vector<isize>();
    run_order.reserve(schedule.instances.size());
    for (isize i = 0; i < schedule.instances.size(); ++i)
        run_order.push_back(i);
    if (config.shuffle)
    {
        auto rng = cc::random(config.seed);
        rng.shuffle(run_order);
    }

    for (auto const i : run_order)
    {
        auto const& instance = schedule.instances[i];
        CC_ASSERT(instance.declaration != nullptr, "instances must be valid");
        CC_ASSERT(instance.declaration->function.is_valid() || instance.declaration->is_async(),
                  "ordinary instances must have a nullary or an async body");
        CC_ASSERT(!instance.declaration->is_async()
                      || instance.declaration->test_config.ambient != nx::config::ambient_mode::none,
                  "an async test cannot use no_scheduler: nothing would drive its body");
        auto& execution = result.executions[i];
        execution.instance = instance;

        // After the copy, never before: arg_views would otherwise point into the SCHEDULE's strings, which
        // is a live view into a different object for as long as the run lasts.
        execution.instance.rebuild_arg_views();

        if (execution.instance.registry == nullptr)
            execution.instance.registry = schedule.registry; // a hand-built schedule may only name the registry once

        // main_thread no longer picks a phase: a main_thread test is a node like any other, and its body is handed to the run thread, which the pre-pass proved is main.
        // That is what lets main-thread tests overlap the shared phase; exclusion, including exclusive(), is the phase's locks.
        auto const mode = instance.declaration->test_config.scheduler;

        // The ambient scheduler is the phase's too: it is installed process-wide for the phase, so tests wanting different ones cannot share it.
        // Only a directly driven body may ask for anything but a pool — a body running as a node on one already has it bound.
        auto const ambient = instance.declaration->test_config.ambient;
        CC_ASSERT(mode == nx::config::scheduler_mode::none || ambient == nx::config::ambient_mode::multi_threaded,
                  "nx::no_scheduler and nx::singlethreaded drive the body directly, so they cannot be combined with a "
                  "scheduler mode that runs it as a node");

        auto const threads = instance.declaration->test_config.scheduler_threads;
        auto* phase = static_cast<run_phase*>(nullptr);
        for (auto& p : phases)
            if (p.mode == mode && p.ambient == ambient && p.threads == threads)
            {
                phase = &p;
                break;
            }
        if (phase == nullptr)
        {
            phases.push_back(run_phase{.mode = mode, .ambient = ambient, .threads = threads, .indices = {}});
            phase = &phases.back();
        }
        phase->indices.push_back(i);
    }

    return phases;
}

/// The node that runs one test of a graph phase: its locks, then its body, however it is run.
cc::shared_async<cc::unit> make_test_node(nx::test_execution* execution,
                                          nx::test_schedule_config const& config,
                                          phase_locks& locks,
                                          main_body_queue& main_bodies)
{
    auto const& test_config = execution->instance.declaration->test_config;
    CC_ASSERT(test_config.exclusion_tag_count <= nx::config::max_exclusion_tags,
              "a test asked for more exclusion tags than nx::config::max_exclusion_tags holds");
    CC_ASSERT(test_config.rerun_on_count <= nx::config::max_rerun_on_globs, "a test asked for more rerun_on globs than "
                                                                            "nx::config::max_rerun_on_globs holds");

    cc::vector<phase_locks::tag_lock*> tag_locks;
    {
        auto tag_names = cc::vector<cc::string_view>();
        for (auto t = 0; t < test_config.exclusion_tag_count; ++t)
        {
            auto const tag = cc::string_view(test_config.exclusion_tags[t]);
            auto seen = false;
            for (auto const& n : tag_names)
                seen |= n == tag;
            if (!seen)
                tag_names.push_back(tag);
        }
        cc::sort(tag_names);
        for (auto const& tag : tag_names)
            tag_locks.push_back(&locks.for_tag(tag));
    }

    return cc::make_async_lazy<cc::unit>(
        [execution, &config, &locks, &main_bodies, tag_locks = cc::move(tag_locks),
         exclusive = test_config.exclusive_global || config.one_at_a_time, main_thread = test_config.main_thread,
         pending_exclusive = cc::shared_async<cc::async_mutex_guard<cc::unit>>(),
         pending_shared = cc::shared_async<cc::async_shared_guard<cc::unit>>(),
         pending_tag = cc::shared_async<cc::async_mutex_guard<cc::unit>>(),
         held_exclusive = cc::optional<cc::async_mutex_guard<cc::unit>>(),
         held_shared = cc::optional<cc::async_shared_guard<cc::unit>>(),
         held_turns = cc::vector<cc::async_mutex_guard<cc::unit>>(),
         held_tags = cc::vector<cc::async_mutex_guard<cc::unit>>(),
         pending_slot = cc::shared_async<cc::async_semaphore_permit>(),
         held_slot = cc::optional<cc::async_semaphore_permit>(), main_done = cc::shared_async<cc::unit>(),
         async_state = cc::unique_ptr<async_test_state>()](cc::async_context<cc::unit>& actx) mutable -> cc::async_step_status
        {
            // The locks, one at a time and in a fixed order: the phase lock, a turn at each tag, a slot of --jobs, then each tag.
            // The tags come after the slot, since an async invocation's child waits for its tags while its driver holds a slot.
            // The other way round, a test holding a tag waits for the slots of drivers whose children wait for that tag.
            // A frame is re-polled after every park, so each step picks up where the last one parked.
            if (exclusive && !held_exclusive.has_value())
            {
                if (pending_exclusive == nullptr)
                    pending_exclusive = locks.global.lock_async();
                if (!actx.require(pending_exclusive))
                    return actx.wait_for_dependencies();
                held_exclusive = pending_exclusive->take_value();
                pending_exclusive = nullptr;
            }
            if (!exclusive && !held_shared.has_value())
            {
                if (pending_shared == nullptr)
                    pending_shared = locks.global.lock_shared_async();
                if (!actx.require(pending_shared))
                    return actx.wait_for_dependencies();
                held_shared = pending_shared->take_value();
                pending_shared = nullptr;
            }
            // Tests sharing a tag queue here, so at most one of them keeps a slot from a test that could run.
            while (held_turns.size() < tag_locks.size())
            {
                if (pending_tag == nullptr)
                    pending_tag = tag_locks[held_turns.size()]->turn.lock_async();
                if (!actx.require(pending_tag))
                    return actx.wait_for_dependencies();
                held_turns.push_back(pending_tag->take_value());
                pending_tag = nullptr;
            }

            if (!held_slot.has_value())
            {
                if (pending_slot == nullptr)
                    pending_slot = locks.slots.acquire_async();
                if (!actx.require(pending_slot))
                    return actx.wait_for_dependencies();
                held_slot = pending_slot->take_value();
                pending_slot = nullptr;
            }

            while (held_tags.size() < tag_locks.size())
            {
                if (pending_tag == nullptr)
                    pending_tag = tag_locks[held_tags.size()]->mutex.lock_async();
                if (!actx.require(pending_tag))
                    return actx.wait_for_dependencies();
                held_tags.push_back(pending_tag->take_value());
                pending_tag = nullptr;
            }

            // An async test suspends, so it needs state across polls and a finalize that runs on whichever poll finishes it.
            // Its locks stay held across those suspends, and are released by the resolve that destroys this frame.
            if (execution->instance.declaration->is_async())
            {
                if (async_state == nullptr)
                    async_state = cc::make_unique<async_test_state>(
                        async_test_state{.execution = execution, .config = &config, .locks = &locks});
                return step_async_test(*async_state, actx);
            }

            // A main_thread body runs on main: here if this node already is there, otherwise handed to the run thread's loop.
            if (main_thread && cc::current_thread_id() != cc::thread_id::main)
            {
                if (main_done == nullptr)
                {
                    main_done = cc::make_async_manual<cc::unit>();
                    main_bodies.submit(execution, main_done);
                }
                if (!actx.require(main_done))
                    return actx.wait_for_dependencies();
                return actx.resolve_to_value(cc::unit{}); // terminal: releases the locks with the frame
            }

            // The run's scheduler drives TESTS, never the work inside one.
            // Left bound, a node the body schedules would land in our queue, and we would run it after the test — outside the lifetime of everything it captured.
            // Unbound, a test sees exactly the thread it always saw: nothing above it, and its own graphs driven by its own scheduler.
            {
                cc::async_no_worker_scope const unbound;
                run_scheduled_instance(*execution, config);
            }
            return actx.resolve_to_value(cc::unit{}); // terminal: nothing may follow it, and the locks go with the frame
        });
}

/// What every run does once its last test finished.
void finish_run(nx::test_schedule_execution& result, nx::test_schedule_config const& config)
{
    // Flush the buffered per-test traces in schedule order, so --verbose reads the same however the tests ran.
    if (config.verbose)
    {
        for (auto const& execution : result.executions)
            cc::print(execution.verbose_output);
    }

    // Deferred at_home teardowns a test's nodes queued on main after the last pump would otherwise outlive the run.
    if (cc::current_thread_id() == cc::thread_id::main)
        cc::main_thread_scheduler().drain();

    nx::impl::judge_logs(result, is_outermost_execution());
    drain_orphan_checks(result);

    // A registered pump outliving the run means a semantic thread was never torn down.
    // Nothing fails yet — the run's own result is already computed — but it is silent otherwise, and the next run
    // inherits a pump into freed memory.
    if (auto const leaked = cc::registered_thread_pump_count(); leaked > 0)
        cc::print("[nexus] warning: {} thread pump(s) still registered after the run - a semantic thread outlived it\n",
                  leaked);
}
} // namespace
} // namespace nx

nx::test_schedule_execution nx::execute_tests(test_schedule const& schedule, test_schedule_config const& config)
{
    scoped_execution_depth const depth_guard;
    run_started_at() = cc::current_time_steady_secs();

    test_schedule_execution result;

    if (config.verbose)
    {
        cc::println("executing {} tests", schedule.instances.size());
    }

    validate_schedule(schedule);

    // The per-body handler covers the thread the body runs on; this covers every OTHER thread the run reaches — pool workers driving an ASYNC_TEST's graph, and threads a test started itself.
    // Without it a CC_ASSERT there aborts the process instead of failing a test.
    cc::impl::scoped_fallback_assertion_handler const assert_fallback(&report_assert_as_check);

    auto const phases = plan_phases(result, schedule, config);

    // ONE ambient scheduler for the whole run, and deliberately not one per phase.
    // Work a test left running outlives its phase — an actor thread completing a node is the usual shape — and a completion with nothing installed has nowhere to route.
    // It is not the scheduler driving the tests, but a parallel phase installs its own pool over it, so a body that blocks may still run other tests on its stack.
    cc::async_thread_pool run_ambient(config.jobs > 0 ? cc::max(config.jobs - 1, 1)
                                                      : cc::async_thread_pool::default_worker_count());
    cc::scoped_compute_async_scheduler const run_ambient_installed(run_ambient);

    for (auto const& phase : phases)
    {
        // Bodies driven directly: no graph, since with nothing to schedule a node would only wrap a call.
        if (phase.mode == nx::config::scheduler_mode::none)
        {
            auto const run_bodies = [&]
            {
                for (auto const i : phase.indices)
                {
                    auto& execution = result.executions[i];
                    if (!execution.instance.declaration->is_async())
                    {
                        run_scheduled_instance(execution, config);
                        continue;
                    }

                    // Only singlethreaded reaches here: the scheduler bound below is the one that drives the body, inline and in order.
                    auto* const bound = cc::async_scheduler::current_or_null();
                    CC_ASSERT(bound != nullptr, "an async test in a directly driven phase needs the phase's bound "
                                                "scheduler");
                    auto state = async_test_state{.execution = &execution, .config = &config};
                    auto const wrapper = cc::make_async_lazy<cc::unit>(
                        [&state](cc::async_context<cc::unit>& actx) -> cc::async_step_status
                        { return step_async_test(state, actx); });
                    drive_serially(static_cast<cc::singlethreaded_scheduler&>(*bound), *wrapper);
                }
            };

            switch (phase.ambient)
            {
            case nx::config::ambient_mode::multi_threaded:
                run_bodies(); // the run's own, which is what every other phase gets too
                break;

            case nx::config::ambient_mode::none:
            {
                // The one mode that leaves the thread unbound and installs nothing, so a test nesting its own run finds nothing above it.
                scoped_ambient_override const overridden(nullptr);
                run_bodies();
                break;
            }

            case nx::config::ambient_mode::single_threaded:
            {
                // Bound as well as installed: binding is what makes every graph run inline on this thread, in order, which is what the mode is for.
                cc::singlethreaded_scheduler scheduler;
                cc::async_worker_scope const scope(scheduler);
                scoped_ambient_override const overridden(&scheduler);
                run_bodies();
                break;
            }
            }
            continue;
        }

        // own_pool names its own width; everything else is capped by the run's --jobs, where 0 means cc::recommended_worker_count() —
        // the machine narrowed by the affinity mask and the cgroup quota, which inside a container is far below its core count.
        // Resolved here rather than at argument parsing, so a hand-built config means the same thing as a command line.
        auto const jobs = phase.mode == nx::config::scheduler_mode::own_pool ? phase.threads
                        : config.jobs <= 0                                   ? cc::recommended_worker_count()
                                                                             : config.jobs;

        // One node per test — the graph IS the phase, and which thread picks up which test is the scheduler's business.
        // A test node ALWAYS resolves to a value, never to an error: an error would say nothing a test_execution does not already, and it would propagate into whatever joins the phase.
        // run_test_body already contains everything a body can throw.
        //
        // Exclusion is LOCKS, taken by the node before its body and released when it resolves.
        // Every test holds the phase's shared lock, exclusive() holds it alone, and each tag is a mutex of its own.
        // Tags are taken in name order, one at a time, which is what rules out a lock-order deadlock between two multi-tag tests.
        // Holders are served in arrival order, so -jN no longer fixes their order; -j1 still runs each batch in schedule order.
        // Declared ahead of the nodes, which must all have released before the locks go away.
        //
        // exclusive() tests run as a second batch, once every other test of the phase has finished.
        // Interleaved, each one would split the phase into waves as long as their slowest test.
        // The lock is writer-preferring, so a waiting exclusive() holds back every test arriving after it.
        phase_locks locks(cc::max(jobs, 1));
        main_body_queue main_bodies;
        auto phase_has_main_thread = false;

        cc::vector<cc::shared_async<cc::unit>> shared_nodes;
        cc::vector<cc::shared_async<cc::unit>> exclusive_nodes;
        shared_nodes.reserve(phase.indices.size());

        for (auto const i : phase.indices)
        {
            auto* const execution = &result.executions[i];
            auto const& test_config = execution->instance.declaration->test_config;
            phase_has_main_thread |= test_config.main_thread;
            (test_config.exclusive_global ? exclusive_nodes : shared_nodes)
                .push_back(make_test_node(execution, config, locks, main_bodies));
        }

        if (jobs <= 1)
        {
            // Serial: drive one node at a time, so the run order IS the schedule order within each batch.
            // Not a fan-out join with an st scheduler — a join picks whichever pending dependency it likes, and a chain of edges
            // would drive the whole schedule depth-first past the inline depth cap.
            //
            // The driver is bound but never ambient: its queue holds THE REMAINING TEST NODES, and a body that
            // blocked on it would run other tests, bodies and all, nested inside itself.
            cc::singlethreaded_scheduler driver;
            cc::async_worker_scope const scope(driver);
            for (auto const* const batch : {&shared_nodes, &exclusive_nodes})
                for (auto const& node : *batch)
                    drive_serially(driver, *node);
            continue;
        }

        // One fewer worker than the job count: the thread driving here participates as one, or runs main_thread bodies.
        // It is the phase's ambient scheduler too, so a body's own async work belongs to the pool already running it —
        // the run's own stays installed around the phase, for work that outlives it.
        cc::async_thread_pool pool(jobs - 1);
        scoped_ambient_override const overridden(&pool);

        for (auto* const batch : {&shared_nodes, &exclusive_nodes})
        {
            if (batch->empty())
                continue;

            // Parallel: one join requiring every node of the batch, driven on the pool.
            // Requires everything again on each poll rather than assuming a wake means all-ready — idempotent, and it costs one pass over a vector we already hold.
            auto const join = cc::make_async_lazy<cc::unit>(
                [nodes = cc::move(*batch)](cc::async_context<cc::unit>& actx) -> cc::async_step_status
                {
                    auto all_ready = true;
                    for (auto const& n : nodes)
                        all_ready
                            = actx.require(n) && all_ready; // never short-circuit: every dependency must be registered
                    if (!all_ready)
                        return actx.wait_for_dependencies();
                    return actx.resolve_to_value(cc::unit{});
                });

            if (!phase_has_main_thread)
            {
                (void)cc::async_blocking_get_on(pool, join);
                continue;
            }

            // The run thread as a main loop: it runs handed-over main_thread bodies and pumps the main thread, and the pool runs the rest.
            // A main_thread body therefore runs at loop level, where its own waits still service the main home.
            join->schedule_on(pool);
            auto& main_home = cc::main_thread_scheduler();
            // The main thread's loop drives pumps, which is what a main_thread async test awaiting an unthreaded component
            // relies on; a handed-over body wakes the main home too.
            auto parker = cc::impl::async_parker(*join, &main_home, true);
            while (!join->is_ready())
            {
                if (main_bodies.run_one(config))
                    continue;
                if (cc::pump_main_thread())
                    continue;
#if !CC_HAS_THREADS
                // This thread is the only one there is, and it just found nothing to run: whatever the join waits on can never arrive.
                CC_ASSERT(false,
                          "a main_thread phase cannot progress: every test still pending waits on something no pump "
                          "will run");
#endif
                parker.park();
            }
        }
    }

    finish_run(result, config);
    return result;
}

struct nx::impl::test_run::state
{
    state(test_schedule const& s, test_schedule_config const& c) : schedule(s), config(c) {}

    test_schedule const& schedule;
    test_schedule_config const& config;

    // Declared in the order they are set up, so destruction releases them in reverse — the order execute_tests' scopes do.
    scoped_execution_depth depth_guard;
    test_schedule_execution result;
    cc::unique_ptr<cc::impl::scoped_fallback_assertion_handler> assert_fallback;
    cc::vector<run_phase> phases;
    cc::unique_ptr<cc::async_thread_pool> run_ambient;
    cc::unique_ptr<cc::scoped_compute_async_scheduler> run_ambient_installed;

    isize phase_index = 0;
    bool is_phase_open = false;
    isize item = 0;
    bool is_finished = false;

    // The open phase: a graph phase's nodes and the locks they reference, or a directly driven phase's scopes.
    cc::unique_ptr<cc::singlethreaded_scheduler> scheduler;
    cc::unique_ptr<cc::async_worker_scope> worker_scope;
    cc::unique_ptr<scoped_ambient_override> ambient_override;
    cc::unique_ptr<phase_locks> locks;
    cc::unique_ptr<main_body_queue> main_bodies;
    cc::vector<cc::shared_async<cc::unit>> nodes;
    cc::unique_ptr<async_test_state> async_state;
    cc::shared_async<cc::unit> wrapper;

    void open_phase(run_phase const& phase)
    {
        is_phase_open = true;
        item = 0;

        if (phase.mode == nx::config::scheduler_mode::none)
        {
            switch (phase.ambient)
            {
            case nx::config::ambient_mode::multi_threaded:
                break;
            case nx::config::ambient_mode::none:
                ambient_override = cc::make_unique<scoped_ambient_override>(nullptr);
                break;
            case nx::config::ambient_mode::single_threaded:
                scheduler = cc::make_unique<cc::singlethreaded_scheduler>();
                worker_scope = cc::make_unique<cc::async_worker_scope>(*scheduler);
                ambient_override = cc::make_unique<scoped_ambient_override>(scheduler.get());
                break;
            }
            return;
        }

        // A graph phase runs one node at a time here whatever --jobs says, which is what a -j1 run does.
        locks = cc::make_unique<phase_locks>(1);
        main_bodies = cc::make_unique<main_body_queue>();
        auto exclusive_nodes = cc::vector<cc::shared_async<cc::unit>>();
        for (auto const i : phase.indices)
        {
            auto* const execution = &result.executions[i];
            auto node = make_test_node(execution, config, *locks, *main_bodies);
            (execution->instance.declaration->test_config.exclusive_global ? exclusive_nodes : nodes)
                .push_back(cc::move(node));
        }
        for (auto& node : exclusive_nodes)
            nodes.push_back(cc::move(node));

        scheduler = cc::make_unique<cc::singlethreaded_scheduler>();
        worker_scope = cc::make_unique<cc::async_worker_scope>(*scheduler);
    }

    void close_phase()
    {
        wrapper = nullptr;
        async_state = nullptr;
        nodes.clear();
        main_bodies = nullptr;
        locks = nullptr;
        ambient_override = nullptr;
        worker_scope = nullptr;
        scheduler = nullptr;
        is_phase_open = false;
    }
};

nx::impl::test_run::test_run(test_schedule const& schedule, test_schedule_config const& config)
  : _state(cc::make_unique<state>(schedule, config))
{
    auto& s = *_state;
    if (config.verbose)
        cc::println("executing {} tests", schedule.instances.size());

    validate_schedule(schedule);
    s.assert_fallback = cc::make_unique<cc::impl::scoped_fallback_assertion_handler>(&report_assert_as_check);
    s.phases = plan_phases(s.result, schedule, config);
    s.run_ambient = cc::make_unique<cc::async_thread_pool>(
        config.jobs > 0 ? cc::max(config.jobs - 1, 1) : cc::async_thread_pool::default_worker_count());
    s.run_ambient_installed = cc::make_unique<cc::scoped_compute_async_scheduler>(*s.run_ambient);
}

nx::impl::test_run::~test_run() = default;

bool nx::impl::test_run::step()
{
    auto& s = *_state;
    if (s.is_finished)
        return true;

    while (s.phase_index < s.phases.size())
    {
        auto const& phase = s.phases[s.phase_index];
        if (!s.is_phase_open)
            s.open_phase(phase);

        if (phase.mode == nx::config::scheduler_mode::none)
        {
            if (s.item == phase.indices.size())
            {
                s.close_phase();
                ++s.phase_index;
                continue;
            }

            auto& execution = s.result.executions[phase.indices[s.item]];
            if (!execution.instance.declaration->is_async())
            {
                run_scheduled_instance(execution, s.config);
                ++s.item;
                continue;
            }

            if (s.wrapper == nullptr)
            {
                CC_ASSERT(s.scheduler != nullptr, "an async test in a directly driven phase needs the phase's bound "
                                                  "scheduler");
                s.async_state
                    = cc::make_unique<async_test_state>(async_test_state{.execution = &execution, .config = &s.config});
                s.wrapper = cc::make_async_lazy<cc::unit>(
                    [state = s.async_state.get()](cc::async_context<cc::unit>& actx) -> cc::async_step_status
                    { return step_async_test(*state, actx); });
            }
            if (!drive_until_stalled(*s.scheduler, *s.wrapper))
                return false;

            s.wrapper = nullptr;
            s.async_state = nullptr;
            ++s.item;
            continue;
        }

        if (s.item == s.nodes.size())
        {
            s.close_phase();
            ++s.phase_index;
            continue;
        }
        if (!drive_until_stalled(*s.scheduler, *s.nodes[s.item]))
            return false;
        ++s.item;
    }

    finish_run(s.result, s.config);
    s.run_ambient_installed = nullptr;
    s.run_ambient = nullptr;
    s.assert_fallback = nullptr;
    s.is_finished = true;
    return true;
}

nx::test_schedule_execution nx::impl::test_run::take_result()
{
    CC_ASSERT(_state->is_finished, "a test_run's result exists only once step() has returned true");
    return cc::move(_state->result);
}

namespace
{
/// Whether any test on the ambient chain here — the scheduled test, or an invocable dispatched below it — declares an exclusion tag.
/// A declared tag on that chain is a held one.
/// The scheduled test took its tags before its body, a synchronously dispatched child's are its driver's, and an asynchronously dispatched child took its own.
bool chain_holds_exclusion_tags()
{
    for (auto const* l = static_cast<cc::async_ambient_link const*>(cc::async_current_ambient()); l != nullptr;
         l = l->parent)
    {
        if (l->tag != nx::impl::test_ambient_tag())
            continue;
        auto const* const ctx = reinterpret_cast<nx::test_context const*>(l->value);
        if (ctx != nullptr && ctx->execution != nullptr
            && ctx->execution->instance.declaration->test_config.exclusion_tag_count > 0)
            return true;
    }
    return false;
}

/// Run one invoked child: wait for a concurrency permit when there is a cap, take the child's exclusion tags from the
/// phase in name order, then await the child itself.
/// A coroutine with pointer parameters rather than a lambda, so everything it names lives in its own frame.
cc::shared_async<cc::unit> run_invoked_child(cc::shared_async<cc::unit> child,
                                             nx::config::cfg const* child_config,
                                             phase_locks* locks,
                                             cc::async_semaphore* permits)
{
    auto permit = cc::optional<cc::async_semaphore_permit>();
    if (permits != nullptr)
        permit = co_await permits->acquire();

    auto held = cc::vector<cc::async_mutex_guard<cc::unit>>();
    if (locks != nullptr && child_config->exclusion_tag_count > 0)
    {
        auto names = cc::vector<cc::string_view>();
        for (auto t = 0; t < child_config->exclusion_tag_count && t < nx::config::max_exclusion_tags; ++t)
        {
            auto const tag = cc::string_view(child_config->exclusion_tags[t]);
            auto seen = false;
            for (auto const& n : names)
                seen |= n == tag;
            if (!seen)
                names.push_back(tag);
        }
        cc::sort(names); // the same order a top-level test takes them in, which is what keeps acquisition acyclic
        for (auto const& name : names)
            held.push_back(co_await locks->for_tag(name).mutex.lock());
    }

    co_await child;
}

/// What one child of an async invocation needs for as long as it runs.
struct planned_child
{
    nx::test_declaration const* decl = nullptr;
    cc::vector<cc::vector<cc::string>> scopes;
};
} // namespace

cc::shared_async<nx::invocation_result> nx::impl::async_invoke_tests_impl(
    cc::string name,
    cc::vector<std::type_index> signature,
    cc::vector<nx::typed_value> boxes,
    bool in_parallel,
    isize max_concurrent,
    cc::thread_bound_scheduler* home,
    cc::unique_function<cc::shared_async<cc::unit>()> after_each,
    cc::unique_function<cc::shared_async<cc::unit>()> finish_each)
{
    // Everything below runs on first poll, which inherits the awaiting body's ambient — so this is the driver's context.
    auto* const parent_ctx = current_context();
    CC_ASSERT(parent_ctx != nullptr && parent_ctx->execution != nullptr, "nx::async_invoke_tests_* must be awaited "
                                                                         "from inside a running test");
    CC_ASSERT(parent_ctx->is_async_body, "nx::async_invoke_tests_* must be awaited from an async test body; a "
                                         "synchronous body uses nx::invoke_tests");

    auto result = invocation_result{};
    auto* const parent = parent_ctx->execution;
    auto const& config = *parent_ctx->config;

    // The boxes live in this frame until the last child resolves, which is what lets a child take them by const&.
    auto values = cc::vector<nx::typed_value*>();
    values.reserve(boxes.size());
    for (auto& b : boxes)
        values.push_back(&b);

    int const consumed = current_filter_consumed();
    auto const scopes = current_section_scopes();
    auto const permits_segment = [](cc::span<cc::string const> sc, int idx, cc::string_view seg)
    { return idx >= int(sc.size()) || cc::string_view(sc[idx]) == seg; };

    if (!scopes.empty())
    {
        auto any_group = false;
        for (auto const& sc : scopes)
            any_group |= permits_segment(sc, consumed, name);
        if (!any_group)
            co_return result;
    }

    auto const* registry = active_registry();
    if (registry == nullptr)
        registry = &get_static_test_registry();

    auto matches = cc::vector<test_declaration const*>();
    for (auto const& decl : registry->declarations)
        if (decl.is_invocable() && signatures_equal(decl.signature, signature))
            matches.push_back(&decl);
    cc::sort(matches, cc::compare_by([](test_declaration const* d) { return cc::string_view(d->name); },
                                     [](test_declaration const* d) { return cc::string_view(d->file); },
                                     [](test_declaration const* d) { return d->location.line(); }));

    // Shuffled before -c scoping, by the driver's seed, so narrowing to one child never changes the order the others ran in.
    if (config.shuffle)
    {
        auto rng = cc::random(parent_ctx->seed);
        rng.shuffle(matches);
    }

    // -j1 is the reproducible mode, so a parallel invocation runs its children one at a time there too.
    in_parallel = in_parallel && config.jobs != 1;

    auto const* const slot = current_slot_declaration();
    auto const chain_holds_tags = chain_holds_exclusion_tags();
    auto* const locks = [&]() -> phase_locks*
    {
        for (auto const* l = static_cast<cc::async_ambient_link const*>(cc::async_current_ambient()); l != nullptr;
             l = l->parent)
        {
            if (l->tag != test_ambient_tag())
                continue;
            auto* const ctx = reinterpret_cast<test_context*>(l->value);
            if (ctx != nullptr && ctx->locks != nullptr)
                return ctx->locks;
        }
        return nullptr;
    }();

    auto plan = cc::vector<planned_child>();
    for (auto const* decl : matches)
    {
        ++result.matched;

        auto child_scopes = cc::vector<cc::vector<cc::string>>();
        if (!scopes.empty())
        {
            for (auto const& sc : scopes)
                if (permits_segment(sc, consumed, name) && permits_segment(sc, consumed + 1, decl->name))
                    child_scopes.push_back(sc);
            if (child_scopes.empty())
                continue;
        }

        if (is_parked(*decl, config, child_scopes, consumed))
            continue;

        // --shard: a driver that runs in every shard dispatches only this shard's children
        if (parent->instance.shards_children
            && !config.in_shard(cc::format("{} / {} / {}", parent->instance.declaration->name, name, decl->name)))
            continue;

        if (is_declaration_active(decl))
        {
            report_invocation_cycle(decl);
            continue;
        }

        if (slot != nullptr)
        {
            auto const why = find_unhonoured_async_dispatch_config(decl->test_config, slot->test_config,
                                                                   chain_holds_tags, in_parallel);
            CC_ASSERTS(why.empty(), cc::format("nx::async_invoke_tests_{}: \"{}\" declares {} — it runs under \"{}\"",
                                               in_parallel ? "in_parallel" : "in_sequence", decl->name, why, slot->name));
        }

        plan.push_back(planned_child{.decl = decl, .scopes = cc::move(child_scopes)});
    }

    // Pre-sized and never resized while a child runs, so the execution each context points at stays where it is.
    auto executions = cc::vector<test_execution>();
    executions.resize_to_defaulted(plan.size());

    auto runs = cc::vector<cc::shared_async<cc::unit>>();
    runs.reserve(plan.size());
    auto permits = cc::unique_ptr<cc::async_semaphore>();
    if (in_parallel && max_concurrent > 0)
        permits = cc::make_unique<cc::async_semaphore>(max_concurrent);

    for (isize i = 0; i < plan.size(); ++i)
    {
        auto& child = plan[i];
        auto& execution = executions[i];
        execution.instance.declaration = child.decl;
        execution.instance.registry = registry;
        execution.invocation_group = name;

        auto node = cc::shared_async<cc::unit>();
        if (child.decl->is_async())
        {
            // The same node an ASYNC_TEST gets, so the child's asks — main_thread included — are honoured the same way.
            auto state = cc::make_unique<async_test_state>(async_test_state{
                .execution = &execution,
                .config = &config,
                .values = values,
                .section_scopes = child.scopes,
                .filter_offset = consumed + 2,
                .is_dispatched = true,
                .locks = locks,
                .inherited_home = home,
                .finish_each = finish_each.is_valid() ? &finish_each : nullptr,
            });
            node = cc::make_async_lazy<cc::unit>([state = cc::move(state)](cc::async_context<cc::unit>& actx) mutable
                                                 { return step_async_test(*state, actx); });
        }
        else
        {
            // A synchronous child runs start to finish in one poll, on main when it asks for main.
            auto const run
                = [&execution, &config, &child, &finish_each, consumed, vals = cc::span<nx::typed_value*>(values)]
            {
                cc::async_no_worker_scope const unbound; // as for any test body: what it schedules is its own business
                run_test_body(
                    execution, config,
                    [&]
                    {
                        if (!finish_each.is_valid())
                        {
                            child.decl->invocable_function(vals);
                            return;
                        }
                        // Inside the body, so the step is billed to this child; after a throw too, which it then rethrows.
                        auto const finish = [&]
                        {
                            auto const done = cc::try_async_blocking_get(finish_each());
                            if (!done.has_value())
                                FAIL(cc::format("the invocation's finish_each failed: {}",
                                                done.error().is_cancelled() ? cc::string("cancelled")
                                                                            : done.error().underlying().to_string()));
                        };
                        try
                        {
                            child.decl->invocable_function(vals);
                        }
                        catch (...)
                        {
                            finish();
                            throw;
                        }
                        finish();
                    },
                    child.scopes, consumed + 2);
                return cc::unit{};
            };
            if (child.decl->test_config.main_thread)
                node = cc::make_async_lazy_on_main(run);
            else if (home != nullptr)
                node = cc::make_async_lazy_on(*home, run);
            else
                node = cc::make_async_lazy(run);
        }

        runs.push_back(run_invoked_child(cc::move(node), &child.decl->test_config, locks, permits.get()));
        if (!in_parallel)
        {
            co_await runs.back();
            if (after_each.is_valid())
                co_await after_each();
        }
    }

    if (in_parallel && !runs.empty())
        co_await cc::async_all(cc::span<cc::shared_async<cc::unit> const>(runs));

    result.executed = int(plan.size());
    parent_ctx->nested_guard.lock([&](cc::unit&) { parent->nested.push_back_range(cc::move(executions)); });
    co_return result;
}

cc::thread_bound_scheduler* nx::impl::invoking_home()
{
    auto* const home = invoking_home_if_any();
    CC_ASSERT(home != nullptr, "invocation_options::inherit_home needs the invoking body to run in a home; give the "
                               "driver main_thread");
    return home;
}

cc::thread_bound_scheduler* nx::impl::invoking_home_if_any()
{
    auto* const home = cc::impl::async_tls().home;
    return home != nullptr && home->is_inside_own_body() ? home : nullptr;
}

u64 nx::test_seed()
{
    auto const* const ctx = current_context();
    return ctx != nullptr ? ctx->seed : 0;
}

cc::random nx::test_random()
{
    return cc::random(nx::test_seed());
}

cc::string nx::impl::site_text(cc::source_location const& location)
{
    if constexpr (CC_SOURCE_SITES == 2)
        return cc::format("{}:{}", location.file_name(), location.line());
    else
        return cc::describe_site(location);
}
