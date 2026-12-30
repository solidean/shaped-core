#include <clean-core/common/macros.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/string/format.hh>
#include <nexus/args/ambient.hh>
#include <nexus/bench/bench.hh>
#include <nexus/test.hh>

using namespace cc::primitive_defines;

// Verifies the nexus/bench hardware-counter API end to end.
//
// It must pass on the virtualized GitHub-hosted CI runners, where the PMU is hidden and only the baseline is produced, AND genuinely check real values on hardware.
// So the baseline — elapsed time, and reference cycles on x86 — is always asserted.
// The full PMU counters are asserted only when the machine reports them available, and otherwise noted as skipped.
//
// The PMU is one CPU-wide resource, not a per-test one: two measurements at once and one of them reads zero.
// So every test here that measures holds `exclusive("nx-hw-counters")`.
// It only bites where the counters are actually readable, which is why it survived a parallel sweep on a host where they are hidden and showed up first on an ARM runner.

namespace
{
// A sink the workload writes through so the optimizer cannot delete the measured loop.
u64 volatile s_bench_sink = 0;

// A small, data-dependent workload with branches and memory traffic — enough to move every counter.
void run_workload(u64 iterations)
{
    auto state = u64(0x1234'5678'9abc'def0);
    for (auto i = u64(0); i < iterations; ++i)
    {
        state = state * 6364136223846793005ull + 1442695040888963407ull;
        if ((state & 0x3f) == 0) // a hard-to-predict branch
            state ^= i;
    }
    s_bench_sink = state;
}
} // namespace

TEST("nexus bench - hardware counters query and measure", exclusive("nx-hw-counters"), thorough_only)
{
    using nx::bench::hw_counter;

    // --- query ---
    auto const available = nx::bench::available_hw_counters();
    REQUIRE(!available.empty()); // the baseline is always reported

    auto is_available = [&](hw_counter c)
    {
        for (auto const& info : available)
            if (info.id == c)
                return info.available;
        return false;
    };

    // The baseline must always be measurable.
    CHECK(is_available(hw_counter::elapsed_nanoseconds));

    nx::bench::print_hw_counters(); // smoke: must not crash

    // --- measure (body invoked exactly once) ---
    auto const m = nx::bench::measure_hw_counters([] { run_workload(2'000'000); });

    // Elapsed time is always valid and non-zero for a workload this size.
    auto const elapsed = m.value_of(hw_counter::elapsed_nanoseconds);
    REQUIRE(elapsed.has_value());
    CHECK(elapsed.value() > 0);

#if defined(CC_ARCH_X64) || defined(CC_ARCH_X86)
    // On x86 the rdtsc reference-cycle baseline is always available and must advance.
    auto const cycles = m.value_of(hw_counter::reference_cycles);
    REQUIRE(cycles.has_value());
    CHECK(cycles.value() > 0);
#endif

    // Full PMU counters: assert plausibility when the counter actually flowed, and otherwise note the skip.
    // Gating on the measured value rather than on enumeration availability keeps this honest everywhere.
    // A real value is checked on a Linux or Windows machine that can read the PMU, and a machine where it cannot flow takes the skip instead of failing.
    auto const instructions = m.value_of(hw_counter::instructions_retired);
    if (instructions.has_value())
    {
        CHECK(instructions.value() > 0);
        // A 2M-iteration loop retires well over a million instructions; a very loose sanity floor.
        CHECK(instructions.value() >= 1'000'000);
    }
    else
    {
        SUCCEED("PMU counters did not flow on this machine (baseline-only run) — expected on virtualized CI or "
                "without the one-time PMU setup");
    }
}

TEST("nexus bench - default counter set is non-empty and starts with the baseline", exclusive("nx-hw-counters"))
{
    using nx::bench::hw_counter;

    auto const set = nx::bench::default_hw_counter_set();
    REQUIRE(set.size() >= 2);
    CHECK(set[0] == hw_counter::elapsed_nanoseconds);
    CHECK(set[1] == hw_counter::reference_cycles);
}

// Manual: print the hardware counters this machine can measure right now (and, when a PMU is present but not
// readable, the setup hint). Driven by `dev.py profiling counters`; run directly with the exact test name.
TEST("nexus bench - list hardware counters", nx::config::manual)
{
    nx::bench::print_hw_counters();
}

TEST("nexus bench - an explicit counter set is honored and the body runs once", exclusive("nx-hw-counters"), thorough_only)
{
    using nx::bench::hw_counter;

    auto call_count = 0;
    auto const m = nx::bench::measure_hw_counters(
        [&] { ++call_count; },
        {.counters = cc::vector<hw_counter>{hw_counter::elapsed_nanoseconds, hw_counter::instructions_retired}});

    CHECK(call_count == 1);       // one pass -> invoked exactly once
    CHECK(m.samples.size() == 2); // one sample per requested counter
    CHECK(m.samples[0].id == hw_counter::elapsed_nanoseconds);
    CHECK(m.samples[1].id == hw_counter::instructions_retired);
}

TEST("nexus bench - measure_all gathers every available counter across passes", exclusive("nx-hw-counters"), thorough_only)
{
    using nx::bench::hw_counter;

    // The default set has more PMU counters than fit the hardware budget at once.
    // With measure_all the body is re-run over subsets, so every counter the machine can read comes back valid, with none left behind.
    auto call_count = 0;
    auto const m = nx::bench::measure_hw_counters(
        [&]
        {
            ++call_count;
            run_workload(200'000);
        },
        {.measure_all = true});

    CHECK(call_count >= 1); // at least one pass (more when counters need several)
    auto const in_default_set = [](hw_counter c)
    {
        for (auto const d : nx::bench::default_hw_counter_set())
            if (d == c)
                return true;
        return false;
    };
    for (auto const& info : nx::bench::available_hw_counters())
        if (info.available && in_default_set(info.id))
            CHECK(m.value_of(info.id).has_value()); // every measurable counter of the set got a value
}

TEST("nexus bench - every available counter counts a workload that moves it", exclusive("nx-hw-counters"), thorough_only)
{
    // Pins that available means counting: a source that programs and runs but never counts is not offered.
    // On a Zen 5 under Windows, DcacheMisses and CacheMisses read 0 through any workload, and were once reported as L1D and LLC misses.
    // The workload misses every cache level and branches on random data, so every real counter moves.
    auto constexpr words = isize(8) << 20; // 64 MiB
    auto data = cc::vector<u64>::create_uninitialized(words);
    auto x = u64(0x9E37'79B9'7F4A'7C15ull);
    auto const next = [&]
    {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        return x;
    };
    for (auto& w : data)
        w = next(); // touched, so loads do not all hit the shared zero page

    auto requested = cc::vector<nx::bench::hw_counter>();
    for (auto const& info : nx::bench::available_hw_counters())
        if (info.available)
            requested.push_back(info.id);

    auto const m = nx::bench::measure_hw_counters(
        [&]
        {
            auto sum = u64(0);
            for (auto i = 0; i < (1 << 20); ++i)
            {
                auto const v = data[isize(next() % u64(words))];
                if (v & 1)
                    sum += v;
                else
                    sum ^= v >> 3;
            }
            s_bench_sink = sum;
        },
        {.counters = requested, .measure_all = true});

    for (auto const c : requested)
    {
        auto const v = m.value_of(c);
        REQUIRE(v.has_value());
        CHECK(v.value() > 0);
    }
}

// A child for the process counting below: it spins a million iterations for each byte of its first argument.
COMMAND("nexus/spin")
{
    auto const args = nx::test_args();
    run_workload(u64(args.empty() ? 0 : args[0].size()) * 1'000'000);
    return 7;
}

#if defined(CC_OS_WINDOWS)
#include <clean-core/platform/win32_sanitized.hh>

TEST("nexus bench - a child process is counted over its whole run", exclusive("nx-hw-counters"), thorough_only)
{
    using nx::bench::hw_counter;
    char self[1024] = {};
    REQUIRE(::GetModuleFileNameA(nullptr, self, sizeof(self)) > 0);
    auto const config
        = nx::bench::hw_measure_config{.counters = cc::vector<hw_counter>{hw_counter::instructions_retired}};
    auto const run = [&](cc::string_view spins)
    {
        auto m = nx::bench::measure_process_hw_counters(cc::format("\"{}\" nexus/spin {}", self, spins), {}, config);
        REQUIRE(m.has_value()).dump("why", m.has_error() ? m.error().to_string() : cc::string());
        CHECK(m.value().exit_code == 7); // it ran the command, to its end
        return m.value().counts.value_of(hw_counter::instructions_retired);
    };
    auto const short_run = run("x");
    auto const long_run = run("xxxxxxxxx");
    if (!short_run.has_value() || !long_run.has_value())
    {
        CHECK(true); // the PMU is not readable here: only the run itself is checked
        return;
    }
    // Eight million iterations more retire well over eight million instructions more, wherever the process's threads ran.
    CHECK(long_run.value() > short_run.value() + 8'000'000).dump("short", short_run.value()).dump("long", long_run.value());
}
#endif

TEST("nexus bench - measurements of one session count as those of their own do", exclusive("nx-hw-counters"), thorough_only)
{
    using nx::bench::hw_counter;
    auto const instructions = [](u64 iterations)
    {
        return nx::bench::measure_hw_counters([&] { run_workload(iterations); },
                                              {.counters = cc::vector<hw_counter>{hw_counter::instructions_retired}})
            .value_of(hw_counter::instructions_retired);
    };
    auto const alone = instructions(2'000'000);
    if (!alone.has_value())
    {
        SUCCEED("PMU counters did not flow on this machine");
        return;
    }
    auto const session = nx::bench::hw_counter_session();
    // Of several lengths in turn, so that a reading that kept something of the one before shows; the last runs through many quanta.
    for (auto const times : {1, 4, 1, 100, 1, 2})
    {
        auto const n = instructions(2'000'000 * u64(times));
        REQUIRE(n.has_value());
        auto const ratio = f64(n.value()) / f64(alone.value()) / times;
        CHECK(ratio > 0.97).context(cc::format("{} times", times));
        CHECK(ratio < 1.03).context(cc::format("{} times", times));
    }
    // Other counters take the session's place, and it goes on with those.
    auto const m = nx::bench::measure_hw_counters([] { run_workload(2'000'000); },
                                                  {.counters = cc::vector<hw_counter>{hw_counter::core_cycles}});
    CHECK(m.value_of(hw_counter::core_cycles).has_value());
    CHECK(instructions(2'000'000).has_value());
}
