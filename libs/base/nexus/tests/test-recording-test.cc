#include <clean-core/common/log.hh>
#include <clean-core/common/profiling.hh>
#include <clean-core/record/listener.hh>
#include <clean-core/record/system.hh>
#include <clean-core/record/trace.hh>
#include <nexus/async-test.hh>
#include <nexus/impl/run_capture.hh>
#include <nexus/rec.hh>
#include <nexus/test.hh>
#include <nexus/tests/execute.hh>
#include <nexus/tests/registry.hh>
#include <nexus/tests/schedule.hh>

using namespace cc::primitive_defines;

// What a test can ask about its own recording.
//
// These run under the recorder nx::run stood up, so they exercise the real bucketing rather than a fixture's.
// A run started with --no-recording has no recorder, so every recorder here reports unattached.
// Those tests SKIP rather than fail: the flag exists to time the tests themselves, and it would be a poor flag that
// broke the suite it is meant to measure.

TEST("test recording - a test sees what it recorded, and nothing before it", nx::config::recorded)
{
    auto rec = nx::test_recording();
    if (!rec.is_attached())
        SKIP("the run has no recorder (--no-recording)");

    CC_RECORD_MARK("first-mark");
    rec.sync();

    CHECK(rec.all().count("first-mark") == 1);
    CHECK(rec.all().count("never-recorded") == 0);
}

TEST("test recording - sync returns the delta, all accumulates", nx::config::recorded)
{
    auto rec = nx::test_recording();
    if (!rec.is_attached())
        SKIP("the run has no recorder (--no-recording)");

    CC_RECORD_MARK("early");
    rec.sync();

    CC_RECORD_MARK("late");
    auto const since = rec.sync();

    // The delta is what arrived in between, which is what makes "did X happen in THIS window" answerable.
    CHECK(since.count("late") == 1);
    CHECK(since.count("early") == 0);

    // ... and the accumulation still holds both, so "did X ever happen" needs no bookkeeping of your own.
    CHECK(rec.all().count("early") == 1);
    CHECK(rec.all().count("late") == 1);
}

TEST("test recording - a log message and a value both land in the bucket", nx::config::recorded)
{
    auto rec = nx::test_recording();
    if (!rec.is_attached())
        SKIP("the run has no recorder (--no-recording)");

    CC_LOG_INFO("a message from the test");
    CC_RECORD("vertex_count", 1024);
    rec.sync();

    CHECK(rec.all().first_value("vertex_count").value() == 1024);
    CHECK(rec.all().messages().size() >= 1);
}

TEST("test recording - a syncing a second time with nothing new returns nothing", nx::config::recorded)
{
    auto rec = nx::test_recording();
    if (!rec.is_attached())
        SKIP("the run has no recorder (--no-recording)");

    CC_RECORD_MARK("once");
    rec.sync();

    auto const empty = rec.sync();
    CHECK(empty.count("once") == 0);
    CHECK(rec.all().count("once") == 1);
}

TEST("test recording - a test that did not opt in records into nothing")
{
    auto rec = nx::test_recording();

    // No trace is minted for it, so there is no bucket and nothing to attach to.
    CHECK(!rec.is_attached());

    CC_RECORD_MARK("goes-nowhere");
    CHECK(rec.sync().empty());
}

TEST("test recording - a nested test is its own bucket only if it opted in", no_scheduler, nx::config::recorded)
{
    auto rec = nx::test_recording();
    if (!rec.is_attached())
        SKIP("the run has no recorder (--no-recording)");

    CC_RECORD_MARK("outer-mark");

    auto bucketed = nx::config::cfg{};
    bucketed.recorded = true;

    nx::test_registry reg;
    reg.add_declaration("inner-bucketed", bucketed,
                        []
                        {
                            CC_RECORD_MARK("inner-bucketed-mark");
                            CHECK(true); // nexus fails a test that checks nothing
                        });
    reg.add_declaration("inner-plain", {},
                        []
                        {
                            CC_RECORD_MARK("inner-plain-mark");
                            CHECK(true);
                        });

    auto schedule = nx::test_schedule::create({}, reg);
    auto exec = nx::execute_tests(schedule, {});
    CHECK(exec.count_failed_tests() == 0);

    rec.sync();

    CHECK(rec.all().count("outer-mark") == 1);

    // The one that opted in minted its own trace, so its events are filed under that and not under this test.
    CHECK(rec.all().count("inner-bucketed-mark") == 0);

    // The one that did not mints nothing, so it stays under whatever context was already in effect — this test's.
    // That is the honest answer rather than a gap: the work really did run under this test.
    CHECK(rec.all().count("inner-plain-mark") == 1);
}

TEST("test recording - --record buckets a test that never asked", no_scheduler)
{
    // The flag is a run-level override of the per-test default, so this drives the real CLI path rather than setting
    // the field by hand.
    char a0[] = "nexus-test";
    char a1[] = "--record";
    char* argv[] = {a0, a1};
    auto config = nx::test_schedule_config::create_from_args(2, argv);
    CHECK(config.record_all);

    // --record buckets into the RUN's recorder, so it has nothing to do when the run was started without one.
    if (!nx::test_recording().is_attached() && !cc::rec::is_initialized())
        SKIP("the run has no recorder (--no-recording)");

    nx::test_registry reg;
    reg.add_declaration("inner-unasked", {},
                        []
                        {
                            // No nx::config::recorded on this one, and it still gets a bucket.
                            auto inner = nx::test_recording();
                            CHECK(inner.is_attached());

                            CC_RECORD_MARK("forced-mark");
                            inner.sync();
                            CHECK(inner.all().count("forced-mark") == 1);
                        });

    auto schedule = nx::test_schedule::create(config, reg);
    auto exec = nx::execute_tests(schedule, config);
    CHECK(exec.count_failed_tests() == 0);
    CHECK(exec.count_failed_checks() == 0);
}

// nx::config::owns_recorder hands the cc::rec singleton to the test, and the handover has to reach BOTH ways a test
// body is driven — the straight-line one and the coroutine one.
// It reached only the first, so an ASYNC_TEST asking for the recorder was handed one that was still running, and the
// initialize() it then made asserted.

// No --no-recording guard on either, deliberately: with a run recorder the handover has torn it down, and without one
// there was never anything up, so "no recorder is initialized right now" is the same assertion both ways.
// A guard here would have to ask whether the run HAD a recorder, and the handover has already erased the evidence.

TEST("test recording - owns_recorder hands a sync test the whole singleton",
     nx::config::exclusive(),
     nx::config::owns_recorder)
{
    // The run's recorder is gone for the duration, which is what makes initialize() legal here.
    CHECK(!cc::rec::is_initialized());

    cc::rec::initialize();
    CHECK(cc::rec::is_initialized());
    cc::rec::shutdown();
}

ASYNC_TEST("test recording - owns_recorder hands an async test the whole singleton",
           nx::config::exclusive(),
           nx::config::owns_recorder)
{
    // The same contract as the sync test above, and the one that used to be silently skipped.
    CHECK(!cc::rec::is_initialized());

    cc::rec::initialize();
    CHECK(cc::rec::is_initialized());
    cc::rec::shutdown();
    co_return;
}

TEST("test recording - a capture compacting as it goes outlasts the recorder's budget under backpressure",
     nx::config::exclusive(),
     nx::config::owns_recorder)
{
    // A mark is neither folded nor dropped by compaction, so the recording kept grows past the whole budget.
    // Under backpressure a chunk never released is a wait that never ends.
    if (!CC_HAS_THREADS)
        SKIP("this build has no threads (SC_THREADS=OFF), so no consumer frees a chunk the producer waits for");

    constexpr auto budget_bytes = isize(1) << 20;
    cc::rec::initialize(
        {.chunk_bytes = 16 << 10, .budget_bytes = budget_bytes, .overflow = cc::rec::overflow_policy::backpressure});

    auto capture = nx::impl::run_capture();
    capture.start(true, budget_bytes);
    auto const handle = cc::rec::register_listener(capture);

    constexpr auto count = 150'000;
    for (auto i = 0; i < count; ++i)
        CC_RECORD_MARK("kept");

    cc::rec::flush_blocking();
    auto const allocated_bytes = cc::rec::stats().allocated_bytes;
    cc::rec::unregister_listener(handle);

    // The recording refers to the recorder's chunks, so it goes before the recorder does.
    {
        auto const recording = capture.take();
        CHECK(recording.total_bytes() > 2 * budget_bytes);
        CHECK(recording.count("kept") == count);
        CHECK(allocated_bytes <= budget_bytes);
        // A chunk arrives in a slice a pass, and compaction folds nothing across blocks, so its slices are one block again.
        CHECK(recording.block_count() <= recording.total_bytes() / (8 << 10) + 2);
    }
    cc::rec::shutdown();
}
