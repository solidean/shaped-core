#pragma once

#include <clean-core/container/span.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/error/optional.hh>
#include <clean-core/error/result.hh>
#include <clean-core/function/function_ref.hh>
#include <clean-core/string/string.hh>
#include <nexus/bench/fwd.hh>

namespace nx::bench
{
struct hw_measure_config;
class hw_counter_session;
} // namespace nx::bench

// Hardware performance counters, miniperf-style.
//
// measure_hw_counters(body) invokes `body` once with the requested counters running, and returns the deltas.
// hw_measure_config::measure_all is the exception: it re-runs `body` once per counter subset.
// For repetition within a single measurement, loop inside `body` yourself — nexus does not loop for you.
//
// Best-effort and never fails as a whole: the result always carries elapsed time, and on x86 a reference-cycle count.
// A counter the machine cannot read this run comes back with `valid == false` rather than erroring, so gate on validity and never on a machine assumption.
// available_hw_counters() is the runtime source of truth for what THIS machine can measure right now.
// NX_BENCH_HAS_HW_COUNTERS (1/0) only says a real PMU backend was compiled in, which is the weaker claim.
//
// docs/guides/profiling.md has the per-platform availability rules and the one-time non-admin grant Windows needs.

/// A counter this machine can measure right now, with its native name and our best-effort description.
struct nx::bench::hw_counter_info
{
    hw_counter id;
    cc::string name;        ///< native/platform name (may be cryptic, e.g. "BranchMispredictions")
    cc::string description; ///< our best-effort explanation of what it counts
    bool available = false; ///< whether this counter is measurable right now (PMU + privilege permitting)
};

/// One counter value measured across a single run.
struct nx::bench::hw_counter_sample
{
    hw_counter id;
    cc::string name;
    u64 value = 0;
    bool valid = false; ///< false if this counter could not be read this run (then `value` is meaningless)
};

/// The result of one measure_hw_counters() call: one sample per requested counter, in request order.
struct nx::bench::hw_measurement
{
    cc::vector<hw_counter_sample> samples;

    /// The measured value for `c`, or nullopt if it was not requested or came back invalid.
    [[nodiscard]] cc::optional<u64> value_of(hw_counter c) const;
};

namespace nx::bench
{

/// The hardware counters this machine reports as measurable right now, in a stable order.
///
/// Always includes the baseline (elapsed_nanoseconds, and reference_cycles where a cheap counter exists).
/// PMU counters appear with available == false when the CPU exposes them but the current process cannot read them (privilege/sandbox).
/// Call it after any setup step to see the effect.
[[nodiscard]] cc::vector<hw_counter_info> available_hw_counters();

/// The sensible default counter set used when measure_hw_counters() is called without an explicit list.
[[nodiscard]] cc::span<hw_counter const> default_hw_counter_set();

/// Print the available counters and their descriptions to stdout (human-readable, for quick discovery).
void print_hw_counters();

} // namespace nx::bench

/// Options for measure_hw_counters().
struct nx::bench::hw_measure_config
{
    /// Which counters to measure; absent (nullopt) means default_hw_counter_set().
    /// Order matters when the requested set exceeds the hardware's simultaneous-counter budget, and put the ones you care about first.
    /// What the excess costs is per-backend: Windows keeps the earliest-requested counters and drops the rest, while Linux refuses the whole group at read time and returns nothing.
    /// Set measure_all rather than relying on either.
    cc::optional<cc::vector<hw_counter>> counters;

    /// Measure EVERY requested counter, by re-invoking `body` over subsets until each one has a value.
    /// The budget is never the reason a counter comes back invalid with this set: too wide a subset is narrowed and retried, however small the machine's real budget turns out to be.
    /// A counter can still come back invalid because this machine cannot deliver it at all: an event the PMU does not implement, or no PMU access.
    /// One pass carrying that counter alone is what establishes it, so the loop gives up on it rather than on the ones behind it.
    /// The budget cannot be queried up front and is not the PMU's nominal counter count, so it is discovered by narrowing rather than assumed.
    /// The body must be repeatable and deterministic for the combined values to be comparable.
    /// It runs once per pass, so a slow body costs proportionally more.
    /// The always-on baseline (elapsed/cycles) is taken from the first pass.
    /// No effect when the requested counters already fit in one pass.
    bool measure_all = false;
};

/// While one lives, measure_hw_counters() keeps what it opened for the next measurement of the same counters.
/// On Windows that is the trace session, whose end takes the system some 0.5 s: one costs that for all measurements, and each some 50 ms.
/// Elsewhere it changes nothing.
///
/// **The machine has one such session**, so while one lives no other process can measure: keep it for a run of measurements and not for a program.
/// **It ends before `main` does**, so none is a global: what ends it waits for a thread.
/// Measurements within it are made one at a time, and one made meanwhile by another thread is a precondition violated.
class nx::bench::hw_counter_session
{
public:
    hw_counter_session();
    ~hw_counter_session();

    hw_counter_session(hw_counter_session const&) = delete;
    hw_counter_session& operator=(hw_counter_session const&) = delete;
};

/// What measure_process_hw_counters() saw of a child process run to its end.
struct nx::bench::hw_process_measurement
{
    hw_measurement counts;
    int exit_code = -1;
};

namespace nx::bench
{

/// Runs `command_line` as a child process to its end, in `directory` unless empty, counting over every thread it runs:
/// a program's instructions and cycles, which other load on the machine leaves alike, where its wall time does not.
/// The counters are `config`'s; `measure_all` is ignored, as the process runs once.
/// An error where it cannot be started, or where this platform cannot count another process: Windows only so far.
/// A counter the machine cannot read comes back invalid, as with measure_hw_counters().
[[nodiscard]] cc::result<hw_process_measurement> measure_process_hw_counters(cc::string_view command_line,
                                                                             cc::string_view directory = {},
                                                                             hw_measure_config const& config = {});

/// Measure counters across invocation(s) of `body`.
/// With the default config `body` runs exactly once and the result is whatever one call could get: counters that did not fit the hardware budget come back invalid.
/// hw_measure_config::measure_all trades passes for completeness — it keeps going until the budget is no longer what is missing, so only unavailability leaves a counter invalid.
/// See hw_measure_config to override the counter set, or to measure everything across multiple passes.
[[nodiscard]] hw_measurement measure_hw_counters(cc::function_ref<void()> body, hw_measure_config const& config = {});
} // namespace nx::bench
